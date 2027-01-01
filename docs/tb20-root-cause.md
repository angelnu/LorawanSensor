# Root cause: the `distance_v1_short` (TB20) stall

Revised 2027-01-01 after the join-failure incident, which **overturned the
first hypothesis**. This file now records the corrected chain and the failed
first fix, because the wrong diagnosis matters as much as the right one.

## The corrected mechanism (what actually happens)

The device transmits a JOIN REQUEST and then has to *hear* the join-accept:

1. Transmit → radio raises **TXDONE** → `os_runloop_once()` observes it and
   arms **RX1/RX2** → network's accept arrives ~5 s later in RX1 → `EV_JOINED`.
2. **Without `LMIC_USE_INTERRUPTS` the radio is serviced by polling inside
   `os_runloop_once()` at ~1 kHz** (the loop's `hal_sleep()` wakes on systick).
   The polling spin is therefore load-bearing, not a defect.

If polling stops after `EV_TXSTART`, the chain freezes exactly where we
observed: `TXRXPEND` stuck (`opmode=0x88C`), no `EV_TXCOMPLETE` ever, zero
frames decoded, while the PPK2 shows the board emitting joins normally.

## Round 1 (wrong): "busy-spin = the bug"

First analysis called the no-job `return` in `os_sleep()` a power bug and
replaced it with a 59.8 s PRECISE nap. **That broke receiving**: TXDONE's ISR
fired during WFI, but its chain only continued at wake-end — RX1/RX2 were long
over, the network's accept was missed, the device re-joined forever.

Evidence that convicted the nap (and exonerated everything else):

| Test | Result |
|---|---|
| TTN Live Data export (18:26–18:37): join request heard | ✅ RSSI −66 dBm / SNR +11, MIC valid (`js.join.accept`) |
| TTN sent the accept | ✅ `ns.down.transmission.success` @18:37:00 (5 accepts in 11 min sent while device stayed deaf) |
| TTN downlink params vs firmware | RX1 = 5 s/868.3/SF8 = same as uplink, device listens correctly; **RX2 = 869.525/SF12 but firmware expects 868.525/SF9** (`EU_863_870_TTN` vs classic EU.. RX2 fallback doubly mismatched — unrelated to the primary failure but means the fallback can never rescue an RX1 miss) |
| DEBUG build trace | `EV_JOINING → EV_TXSTART → silence` — no RX processing at all |
| **A/B, clean PPK window** | **pre-fix (2f6699f): TX_COMPLETE in 21.3 s** ✅ · napping build: never joins in 6 windows ✗ |
| keys/devNonce/timing diff vs previous day | all exonerated (keys byte-identical, devNonce random per POR, 0 TTN-timing lines touched) |

Earlier A/B results were void: one window had a PPK2 soft-stall (+160/2400
lines) and another had its serial stolen by a parallel monitor — lesson
recorded: run exactly one serial reader and verify PPK line count per block.

## Fixes kept from round 1 (all verified, none touch scheduling)

- `lorawan_send()`: 60 s release-visible heartbeat (`TX-ladder opmode=…`) +
  hard cap (`TX_WAIT_MAX_MS`, default 60 min) → opmode dump + fault park.
  A future stall now names itself on serial instead of freezing silently.
- `config.cpp`: `is_debug` written to the persisted struct — boards converge
  (`Settings unchanged`) instead of rewriting EEPROM every boot and silently
  reverting downlink `0x02` config.
- `common_stm32`: temperature trigger set to 255 (max score is 160 ⇒ can
  never transmit on temperature alone; value still in the payload), Vref
  settle loop capped at 16 spins.
- `devices.h`: distance config schema 3 → 4 so defaults reach converged
  units (banner `0x0408…`, `min_t=0xFF` confirmed on hardware).
- `distance_v1_short_debug` env (TB20 + DEBUG) to close the visibility gap.

## Open (debt, deliberately NOT fixed)

- **Power of the poll spin** (~2.4 mA while waiting): real measurement cost,
  but receiving depends on it. The principled fix for a future session is
  enabling `LMIC_USE_INTERRUPTS` (EXTI-driven radio → true sleep while
  waiting) or re-testing the nap **only after** RX is armed — bench
  A/B protocol below must gate any attempt.
- RX2 mismatch vs `EU_863_870_TTN`: firmware listens 868.525/SF9, TTN plan
  sends 869.525/SF12 on the fallback window. Harmless while RX1 works;
  would blind every fallback. Verify the intended plan and align
  `dn2Dr`/RX2 freq if joins should ever ride RX2.

## Bench protocol (mandatory before any wait/sleep change near the TX path)

1. Single serial reader; PPK line count checked in per-80 s blocks
   (~800 lines/block = tool healthy, a stall voids the window).
2. Reset → window ≥120 s → **`TX_COMPLETE` within ~25 s = green**; three
   `TX-ladder` heartbeats = red (device deaf since `EV_TXSTART`).
3. Cross-check TTN Live Data: `ns.up.join.process` + downlink
   `transmission.success` prove the network did its half; absence of
   `EV_JOINED` locally then implicates the RX chain.
