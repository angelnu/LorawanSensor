/*
 * delta OTA prototype - stage 1 bootloader (env:bootloader, framework stm32cube)
 *
 * Boot flow: *   1. reset clocks to HSI defaults (flash ops must not run with a foreign
 *      PLL setup left by the application)
 *   2. if a committed staging header (magic+version+CRCs) is present:
 *        verify patch crc -> apply delta block stream backward, page by page,
 *        erase header page, verify new image crc
 *   3. validate application vectors (SP in RAM, reset vector in app range)
 *   4. jump to the application
 *   5. otherwise: fail loop (optional LED blink, -DBOOT_LED)
 *
 * Backward application order + the encoder constraints of
 * delta_ota_layout.h guarantee that a COPY source is always read from a
 * page that is either the page being built (read before erase) or a lower,
 * not-yet-touched page. Power loss mid-apply => invalid image, next boot:
 * staging header already erased? no - header is erased only after a
 * successful apply, so an interrupted apply is retried from scratch
 * (patch read-only, app region is rewritten from scratch each attempt).
 */

/* Compiled only for env:bootloader (non-Arduino frameworks); every Arduino
 * env builds this file as an empty translation unit. */
#ifndef ARDUINO

#include <string.h>
#include "stm32l4xx_hal.h"
#include "delta_ota_layout.h"

#ifndef BOOT_LED
#define led_on()  ((void)0)
#define led_off() ((void)0)
#else
static void led_raw(int on) {
    RCC->AHB2ENR |= RCC_AHB2ENR_GPIOBEN;
    (void)RCC->AHB2ENR;
    GPIOB->MODER = (GPIOB->MODER & ~(3U << (1 * 2))) | (1U << (1 * 2));
    GPIOB->OTYPER &= ~(1U << 1);
    GPIOB->PUPDR &= ~(3U << (1 * 2));
    if (on) GPIOB->BSRR = (1U << 1);
    else    GPIOB->BRR  = (1U << 1);
}
#define led_on()  led_raw(1)
#define led_off() led_raw(0)
#endif

/* ---- crc32, zlib polynomial (must match tools/delta_ota.py) ---- */
static uint32_t crc32_calc(const uint8_t *p, uint32_t n) {
    uint32_t c = 0xFFFFFFFFU;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U)));
    }
    return ~c;
}

/* ---- clocks back to defaults for safe flash handling ---- */
static void clock_to_defaults(void) {
    RCC_OscInitTypeDef osc = {0};
    osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    osc.HSIState = RCC_HSI_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    osc.PLL.PLLState = RCC_PLL_NONE;
    HAL_RCC_OscConfig(&osc);

    RCC_ClkInitTypeDef clk = {0};
    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                    RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV1;
    clk.APB2CLKDivider = RCC_HCLK_DIV1;
    HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_0);
}

/* ---- flash primitives ---- */
static uint32_t page_of(uint32_t addr) {
    return (addr - OTA_BOOT_BASE) / OTA_PAGE_SIZE;
}

static int flash_erase(uint32_t addr, uint32_t n_pages) {
    FLASH_EraseInitTypeDef e = {0};
    e.TypeErase = FLASH_TYPEERASE_PAGES;
    e.Banks = FLASH_BANK_1;
    e.Page = page_of(addr);
    e.NbPages = n_pages;
    uint32_t page_error = 0;
    HAL_FLASH_Unlock();
    if (HAL_FLASHEx_Erase(&e, &page_error) != HAL_OK || page_error != 0xFFFFFFFFU) {
        HAL_FLASH_Lock();
        return -1;
    }
    return 0; /* caller locks after programming */
}

static int flash_program(uint32_t addr, const uint8_t *buf, uint32_t n) {
    /* n and addr are 8-byte aligned in this prototype (patch_len padded) */
    for (uint32_t i = 0; i < n; i += 8) {
        uint64_t dword;
        memcpy(&dword, buf + i, 8);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD, addr + i, dword) != HAL_OK)
            return -1;
    }
    return 0;
}

/* ---- varint (LEB128) reader ---- */
static uint32_t rd_vint(const uint8_t **pp, const uint8_t *end) {
    uint32_t v = 0;
    unsigned sh = 0;
    const uint8_t *p = *pp;
    uint8_t b;
    do {
        if (p >= end || sh > 28) { *pp = end; return 0; }
        b = *p++;
        v |= (uint32_t)(b & 0x7FU) << sh;
        sh += 7;
    } while (b & 0x80U);
    *pp = p;
    return v;
}

/* ---- patch application: output pages high -> low ---- */
static int apply_patch(const ota_header_t *h) {
    static uint8_t pagebuf[OTA_PAGE_SIZE];
    const uint8_t *payload = (const uint8_t *)OTA_PAYLOAD_BASE;
    const uint8_t *pend = payload + h->patch_len;
    const uint32_t page_count = OTA_APP_MAX_SIZE / OTA_PAGE_SIZE;
    const uint32_t new_size = h->new_size;
    int rc = 0;

    if (flash_erase(OTA_STAGING_BASE, 1) != 0)  /* header page -> invalid state */
        return -1;

    HAL_FLASH_Unlock();
    for (int32_t p = (int32_t)page_count - 1; p >= 0; p--) {
        const uint32_t win_start = (uint32_t)p * OTA_PAGE_SIZE;
        const uint32_t win_end = win_start + OTA_PAGE_SIZE;
        if (win_start >= new_size)
            continue;                       /* beyond the new image: leave as-is */

        memset(pagebuf, 0xFF, OTA_PAGE_SIZE);
        const uint8_t *rd = payload;
        uint32_t out = 0;
        int bad = 0;

        while (rd < pend && out < win_end) {
            uint32_t tag = rd_vint(&rd, pend);
            if (rd > pend) { bad = 1; break; }
            if (tag == OTA_TAG_END)
                break;
            uint32_t s0, len;
            if (tag == OTA_TAG_LOG) {
                len = rd_vint(&rd, pend);
                s0 = out;
                if (rd + len > pend || out + len > new_size) { bad = 1; break; }
                /* copy slice of [s0, s0+len) that intersects the window */
                uint32_t a = s0 > win_start ? s0 : win_start;
                uint32_t b = (s0 + len) < win_end ? (s0 + len) : win_end;
                if (b > a)
                    memcpy(pagebuf + (a - win_start), rd + (a - s0), b - a);
                out += len;
                rd += len;
            } else if (tag == OTA_TAG_COPY) {
                uint32_t src = rd_vint(&rd, pend);
                len = rd_vint(&rd, pend);
                s0 = out;
                if (out + len > new_size || len == 0) { bad = 1; break; }
                uint32_t a = s0 > win_start ? s0 : win_start;
                uint32_t b = (s0 + len) < win_end ? (s0 + len) : win_end;
                if (b > a)
                    memcpy(pagebuf + (a - win_start),
                           (const uint8_t *)OTA_APP_BASE + src + (a - s0), b - a);
                out += len;
            } else {
                bad = 1;
                break;
            }
        }
        if (!bad) {
            /* the stream must cover every output byte up to new_size */
            uint32_t need = (new_size < win_end) ? new_size : win_end;
            if (out < need)
                bad = 1;
        }
        if (bad) { rc = -2; break; }

        /* all reads for this page (including its own old contents) are done -
         * now erase and program */
        if (flash_erase(OTA_APP_BASE + win_start, 1) != 0) { rc = -3; break; }
        if (flash_program(OTA_APP_BASE + win_start, pagebuf, OTA_PAGE_SIZE) != 0) {
            HAL_FLASH_Lock();
            return -4;
        }
    }
    HAL_FLASH_Lock();
    return rc;
}

/* ---- application sanity check ---- */
static int app_valid(void) {
    uint32_t sp = *(volatile uint32_t *)OTA_APP_BASE;
    uint32_t rv = *(volatile uint32_t *)(OTA_APP_BASE + 4U);
    if (sp < 0x20000000U || sp > 0x20000000U + 40U * 1024U)
        return 0;
    if ((rv & 1U) == 0)                       /* thumb bit */
        return 0;
    if (rv < OTA_APP_BASE + 1U || rv >= OTA_APP_BASE + OTA_APP_MAX_SIZE)
        return 0;
    return 1;
}

static void jump_to_app(void) {
    __disable_irq();
    SysTick->CTRL = 0;
    SysTick->LOAD = 0;
    SysTick->VAL = 0;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
    HAL_FLASH_Lock();
    uint32_t sp = *(volatile uint32_t *)OTA_APP_BASE;
    void (*reset)(void) = (void (*)(void))(*(volatile uint32_t *)(OTA_APP_BASE + 4U));
    __set_MSP(sp);
    reset();
    for (;;) { }
}

static void fail_loop(void) {
    for (;;) {
#ifdef BOOT_LED
        led_on();
        for (volatile uint32_t i = 0; i < 400000; i++) { }
        led_off();
        for (volatile uint32_t i = 0; i < 400000; i++) { }
#endif
    }
}

int main(void) {
    HAL_Init();
    clock_to_defaults();

    ota_header_t h;
    memcpy(&h, (const void *)OTA_STAGING_BASE, sizeof h);

    int staged = (h.magic == OTA_HDR_MAGIC) &&
                 (h.version == OTA_HDR_VERSION) &&
                 (h.patch_len <= OTA_PAYLOAD_MAX) &&
                 (h.new_size <= OTA_APP_MAX_SIZE) &&
                 (crc32_calc((const uint8_t *)OTA_PAYLOAD_BASE, h.patch_len) == h.patch_crc);

    if (staged) {
        led_on();
        int ok = apply_patch(&h);
        led_off();
        /* header page is erased by apply_patch; image now complete or failed */
        if (ok == 0 &&
            crc32_calc((const uint8_t *)OTA_APP_BASE, h.new_size) == h.new_crc &&
            app_valid()) {
            jump_to_app();
        }
        /* staged but unusable: header gone => next state is plain boot attempt */
    }

    if (app_valid())
        jump_to_app();

    fail_loop();
    return 0;
}

#endif /* !ARDUINO */
