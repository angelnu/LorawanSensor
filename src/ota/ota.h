/*
 * App-side delta OTA staging (envs *_ota).
 *
 * Transport (lorawan downlink commands):
 *   0x08  stage chunk   payload = [offset u32 LE][data...]
 *                       offset and len must be 8-byte multiples; a write at
 *                       offset 0 first erases the whole staging region.
 *                       Re-sending an identical, already-staged dword is ok
 *                       (idempotent for retries); an overlapping write with
 *                       DIFFERENT bytes is rejected.
 *   0x09  commit        payload = [patch_len u32][patch_crc u32]
 *                       [new_size u32][new_crc u32]  (16 bytes, all LE)
 *                       verifies the staged payload against patch_crc, writes
 *                       the header (own flash page) and the caller resets the
 *                       MCU - the bootloader applies the delta at next boot.
 *
 * crc32 = zlib polynomial (same as tools/delta_ota.py and the bootloader).
 */
#ifndef OTA_STAGING_H
#define OTA_STAGING_H

#include <stdint.h>
#include <stddef.h>

bool ota_stage_write(uint32_t offset, const uint8_t *data, uint32_t len);
uint32_t ota_stage_payload_crc(uint32_t len);
bool ota_commit(uint32_t patch_len, uint32_t patch_crc,
                uint32_t new_size, uint32_t new_crc);

#endif /* OTA_STAGING_H */
