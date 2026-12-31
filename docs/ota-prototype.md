# Delta OTA prototype

Stage-1 bootloader + compressed-free delta patching for the STM32L412KB
devices, sized so it fits the 128 KB flash **without a second full image**
(2 x 60 KB would not fit). Status: builds and host-verified; not yet tested
on hardware.

## Flash map

| Region | Address | Size | Defined by |
|---|---|---|---|
| Bootloader | `0x08000000` | 8 K | `ldscripts/boot_l412.ld`, `env:bootloader` |
| Application | `0x08002000` | 96 K | `ldscripts/app_ota_l412.ld`, `env:*_ota` (link error if oversized) |
| Staging header | `0x08019800` | 2 K | `ota_header_t`, own page (commit erases it alone) |
| Patch payload | `0x0801A000` | 22 K | streamed delta |
| Device keys | `0x0801F800` | 2 K | existing pseudo-EEPROM, untouched |

Shared constants/format: `include/delta_ota_layout.h` (C/C++) mirrored by
`tools/delta_ota.py`.

Current sizes: bootloader 2,856 B (capped at 8 K by the linker),
`distance_v1_ota` 61,100 B (+1.2 KB over `distance_v1`).

## Patch format

Sequential block stream (LEB128 varints) covering the new image in order:

- `LOG  len bytes` - literal bytes
- `COPY old_off len` - copy from the running image
- `END`

Encoder guarantees (needed for the bootloader's backward page-by-page
apply into the same flash region):

- one `COPY` never crosses a 2 K page boundary
- `page(old_off) <= page(output)`, likewise for the last source byte
  (reads always hit pages that are either being built - read occurs
  before erase - or still untouched)
- `COPY >= 16` bytes

## Update flow

1. Host: build app v2 (`pio run -e distance_v1_ota`), then
   `python3 tools/delta_ota.py make --old v1.bin --new v2.bin --out patch.bin`
   - prints the four values needed for the commit command
   - `--staging img.bin` also emits a full 24 K image for bench flashing
     at `0x08019800` (bypasses the radio to test the boot path)
2. Deliver `patch.bin` to the device as downlink chunks (cmd `0x08`):
   `[offset u32 LE][data...]`, offset/len 8-byte multiples, first chunk at
   offset 0 erases the staging region; identical retransmits are idempotent
3. Commit (cmd `0x09`): `[patch_len][patch_crc][new_size][new_crc]` (16 B,
   all LE) - verifies the staged payload CRC, writes the header page and
   reboots
4. Bootloader: validates patch CRC, applies backward (read-before-erase,
   power loss = retry next boot: application region is rewritten up to the
   final image CRC), erases header page, verifies image CRC + vectors,
   jumps to `0x08002000`

## Persistent data vs OTA (audit)

Device identity and settings live on the **last flash page** and are
outside every OTA write path:

| Data | Backing | Address |
|---|---|---|
| LoRaWAN keys (appkey/deveui/appeui, 32 B) | raw flash written by `tools/init_lorawan_keys.py` | `0x0801F800` (EEPROM offset `0x0`) |
| `device_config` settings | Arduino `EEPROM.put` (emulated in the **same, single** page - `stm32_eeprom.c`: `FLASH_BASE_ADDRESS` = last page) | `0x0801F820` (offset `0x20`) |

Why they are safe:

- bootloader apply writes `[0x08002000, +new_size)`, max `0x080197FF`
- staging erase stops at `0x0801F7FF` (pages 51-62), header erase touches
  only page 51 - the 24 K bench image ends exactly at `0x0801F800`
- `init_lorawan_keys.py` skips the keys write when unchanged and, when it
  writes, merges over the old page so bytes from offset 32 on (settings)
  are preserved
- compile-time `static_assert`s in `delta_ota_layout.h` pin
  app->staging->keys boundaries, so a layout edit that would overreach
  fails the build

Operational cautions:

- never flash the staging image with a whole-chip erase (`-e all`) - use
  `staging.bin` (exactly 24 K) at `0x08019800` only
- bumping `DEVICE_CONFIG_VERSION` in a release resets settings to
  defaults (pre-existing behaviour, unchanged by OTA - keys are never
  affected by it)

## Host verification (done)

`python3 tools/delta_ota.py selftest` proves on a real `distance_v1`
image: encoder round-trip, every COPY constraint, and a single-live-array
backward page-apply simulation (catches read-after-overwrite rule breaks).
Synthetic realistic change: 726 B patch = 1% of the new image.

## Not done / limitations

- On-hardware end-to-end test (flash boot + ota app, stage via bench
  image, commit, observe switch to v2)
- Radio transport: commands are wired, but confirmed sequencing/retry of
  0x08 chunks is left to the sender; LoRa Alliance FUOTA
  (multicast + fragmentation + clock sync) is the production path, this
  prototype covers flash layout + bootloader + delta core
- Region CRC protects integrity, not authenticity: add a MAC/signature
  before using over untrusted networks
- Downlink throughput: 22 K worst-case patch at ~25-30 B per confirmed
  chunk is hours of air time; real patches are ~1 % of image (see
  selftest)
