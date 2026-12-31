/*
 * Shared flash layout + staging format for the delta OTA prototype.
 * Used by: env:bootloader (C), envs *_ota (C++), tools/delta_ota.py (format mirror).
 *
 * Flash map (STM32L412KB, 128K):
 *   0x08000000 .. 0x08001FFF   bootloader    8K   (env:bootloader, ldscripts/boot_l412.ld)
 *   0x08002000 .. 0x080197FF   application  96K   (envs *_ota, ldscripts/app_ota_l412.ld)
 *   0x08019800 .. 0x08019FFF   staging hdr    2K   (ota_header_t at base, own page:
 *                                                     ota_commit erases this page alone)
 *   0x0801A000 .. 0x0801F7FF   patch payload 22K   (11 pages)
 *   0x0801F800 .. 0x0801FFFF   device keys   2K   (existing pseudo-EEPROM, untouched)
 */
#ifndef DELTA_OTA_LAYOUT_H
#define DELTA_OTA_LAYOUT_H

#include <stdint.h>
#include <stddef.h>
#include <assert.h>

#define OTA_BOOT_BASE       0x08000000U
#define OTA_APP_BASE        0x08002000U
#define OTA_APP_MAX_SIZE    0x00017800U   /* 96256 B, ends exactly at staging */
#define OTA_STAGING_BASE    0x08019800U
#define OTA_STAGING_SIZE    0x00006000U   /* 24576 B = 12 pages */
#define OTA_PAGE_SIZE       0x00000800U   /* 2048 B flash page on L412 */
#define OTA_KEYS_PAGE       0x0801F800U

#define OTA_HDR_MAGIC       0x41544F4CU    /* 'LOTA' little-endian */
#define OTA_HDR_VERSION     1U
#define OTA_HDR_SIZE        64U
#define OTA_PAYLOAD_BASE    (OTA_STAGING_BASE + OTA_PAGE_SIZE)  /* header owns page 0 */
#define OTA_PAYLOAD_MAX     (OTA_STAGING_SIZE - OTA_PAGE_SIZE)

/* Patch block stream: LEB128 varints, sequential forward output.
 *   END  -> terminal marker (stream may also stop at patch_len)
 *   COPY -> varint old_offset (relative to OTA_APP_BASE), varint len
 *   LOG  -> varint len, len literal bytes
 * Encoder guarantees for every COPY (required by the bootloader's
 * backward page-by-page application order):
 *   - output of one COPY never crosses a page boundary
 *   - page(old_offset) <= page(output start)  and
 *     page(old_offset + len - 1) <= page(output start)
 *   - len >= OTA_MIN_COPY
 */
#define OTA_TAG_END         0U
#define OTA_TAG_COPY        1U
#define OTA_TAG_LOG         2U
#define OTA_MIN_COPY        16U

typedef struct __attribute__((packed)) {
    uint32_t magic;        /* OTA_HDR_MAGIC when committed */
    uint16_t version;      /* OTA_HDR_VERSION */
    uint16_t flags;        /* reserved, 0 */
    uint32_t patch_len;    /* bytes of block stream following the header */
    uint32_t patch_crc;    /* crc32 (zlib polynomial) of the block stream */
    uint32_t new_size;     /* size of the new application image (.bin) */
    uint32_t new_crc;      /* crc32 (zlib) of the new application image */
    uint32_t reserved[10]; /* pad to OTA_HDR_SIZE */
} ota_header_t;

static_assert(sizeof(ota_header_t) == OTA_HDR_SIZE, "ota_header_t must be 64 bytes");

/*
 * Region-boundary guards: nothing the OTA writes or erases may ever reach
 * the keys+settings page (device keys at offset 0x0, device_config at 0x20,
 * both backed by the EEPROM emulation on the LAST flash page).
 */
static_assert(OTA_APP_BASE + OTA_APP_MAX_SIZE == OTA_STAGING_BASE,
              "app region must end exactly at staging");
static_assert(OTA_STAGING_BASE + OTA_STAGING_SIZE == OTA_KEYS_PAGE,
              "staging region must end exactly at the keys page");
static_assert(OTA_KEYS_PAGE + OTA_PAGE_SIZE == 0x08020000u,
              "keys page must be the last 2K flash page");

#endif /* DELTA_OTA_LAYOUT_H */
