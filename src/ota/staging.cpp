#include "ota/ota.h"
#include "delta_ota_layout.h"
#include "config.h"

#if defined(ARDUINO_ARCH_STM32)

#include "stm32l4xx_hal.h"

static_assert(OTA_HDR_SIZE == sizeof(ota_header_t), "header size");

uint32_t ota_crc32(const uint8_t *p, uint32_t n) {
    uint32_t c = 0xFFFFFFFFU;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U)));
    }
    return ~c;
}

static uint32_t page_of(uint32_t addr) {
    return (addr - OTA_BOOT_BASE) / OTA_PAGE_SIZE;
}

static bool erase_pages(uint32_t addr, uint32_t n_pages) {
    FLASH_EraseInitTypeDef e = {};
    e.TypeErase = FLASH_TYPEERASE_PAGES;
    e.Banks = FLASH_BANK_1;
    e.Page = page_of(addr);
    e.NbPages = n_pages;
    uint32_t page_error = 0;
    HAL_FLASH_Unlock();
    HAL_StatusTypeDef st = HAL_FLASHEx_Erase(&e, &page_error);
    HAL_FLASH_Lock();
    return st == HAL_OK && page_error == 0xFFFFFFFFU;
}

bool ota_stage_write(uint32_t offset, const uint8_t *data, uint32_t len) {
    if (len == 0)
        return false;
    if ((offset & 7U) || (len & 7U)) {
        log_error_ln(F("OTA: offset/len not 8-byte aligned"));
        return false;
    }
    if (offset + len > OTA_PAYLOAD_MAX) {
        log_error_ln(F("OTA: chunk outside staging region"));
        return false;
    }

    if (offset == 0) {
        /* fresh session: wipe header page + payload pages */
        if (!erase_pages(OTA_STAGING_BASE, OTA_STAGING_SIZE / OTA_PAGE_SIZE)) {
            log_error_ln(F("OTA: staging erase failed"));
            return false;
        }
    }

    const uint32_t base = OTA_PAYLOAD_BASE + offset;
    HAL_FLASH_Unlock();
    for (uint32_t i = 0; i < len; i += 8) {
        uint64_t want;
        memcpy(&want, data + i, 8);
        volatile uint64_t *dst = (volatile uint64_t *)(base + i);
        uint64_t have = *dst;
        if (have == 0xFFFFFFFFFFFFFFFFULL)
            ;                                   /* fresh: program below */
        else if (have == want)
            continue;                           /* identical retry: idempotent */
        else {
            HAL_FLASH_Lock();
            log_error(F("OTA: overlap with different data at "));
            log_error_ln(base + i);
            return false;
        }
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD, base + i, want) != HAL_OK) {
            HAL_FLASH_Lock();
            log_error(F("OTA: program failed at "));
            log_error_ln(base + i);
            return false;
        }
    }
    HAL_FLASH_Lock();
    return true;
}

uint32_t ota_stage_payload_crc(uint32_t len) {
    if (len > OTA_PAYLOAD_MAX)
        return 0;
    return ota_crc32((const uint8_t *)OTA_PAYLOAD_BASE, len);
}

bool ota_commit(uint32_t patch_len, uint32_t patch_crc,
                uint32_t new_size, uint32_t new_crc) {
    if (patch_len == 0 || patch_len > OTA_PAYLOAD_MAX ||
        new_size == 0 || new_size > OTA_APP_MAX_SIZE) {
        log_error_ln(F("OTA: commit values out of range"));
        return false;
    }
    if (ota_stage_payload_crc(patch_len) != patch_crc) {
        log_error(F("OTA: staged payload CRC mismatch, got "));
        log_error_ln(ota_stage_payload_crc(patch_len));
        return false;
    }

    ota_header_t h = {};
    h.magic = OTA_HDR_MAGIC;
    h.version = OTA_HDR_VERSION;
    h.flags = 0;
    h.patch_len = patch_len;
    h.patch_crc = patch_crc;
    h.new_size = new_size;
    h.new_crc = new_crc;

    /* header lives alone in staging page 0 - erase it and program the
     * 64 bytes; the patch payload (page 1+) is untouched */
    if (!erase_pages(OTA_STAGING_BASE, 1)) {
        log_error_ln(F("OTA: header erase failed"));
        return false;
    }
    const uint8_t *raw = (const uint8_t *)&h;
    HAL_FLASH_Unlock();
    for (uint32_t i = 0; i < OTA_HDR_SIZE; i += 8) {
        uint64_t dword;
        memcpy(&dword, raw + i, 8);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,
                              OTA_STAGING_BASE + i, dword) != HAL_OK) {
            HAL_FLASH_Lock();
            log_error_ln(F("OTA: header program failed"));
            return false;
        }
    }
    HAL_FLASH_Lock();

    if (memcmp((const void *)OTA_STAGING_BASE, raw, OTA_HDR_SIZE) != 0) {
        log_error_ln(F("OTA: header verify failed"));
        return false;
    }
    return true;
}

#endif /* ARDUINO_ARCH_STM32 */
