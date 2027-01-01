# Root cause: the `distance_v1_short` (TB20) stall

Closed 2027-01-01 at code level. Symptom it explains: after flashing
`distance_v1_short`, the device could sit **silent for minutes after
`... Sending 26 bytes...`** with **no `FAULT`, no reset and no debug output**
(the 0-FAULT/165 s diagnostic window) — which made it look like a TB20-specific
sensor hang. It was not: nothing in the 20 ms timing-budget path ever faulted,
and the guards added for init/data-ready never fired.

## The mechanism

`lorawan_send()` waits for TX/join completion with:

```c
while (LMIC.opmode & (OP_POLL|OP_TXDATA|OP_JOINING|OP_TXRXPEND)) {
    os_sleep(); os_runloop_once();
}
```

and `os_sleep()` had:

```c
if (! os_queryTimeCriticalJobs([next 60 s])) return;   // "nothing to do"
```

Two facts collide:

1. The EU868 join ladder spacing is `LMICeu868_nextJoinTime()` = wait until
   `bands[BAND_MILLI].avail` (band duty on the join channel): after a missed
   join accept the *next* retry job lies **minutes out** (~2.5 min at 1 %
   centi duty for an SF12 frame, ~25 min if the milli band applies).
2. Any job further than the next 60 s makes `os_queryTimeCriticalJobs()` say
   "nothing to do" → the early `return` fired on **every** iteration →
   neither branch ever slept → **the wait loop busy-spun at full CPU** for
   the whole spacing. Worse: if the flags are ever set with *zero* jobs
   scheduled, the old code spun **forever**.

Observed from outside: mA burn, `TX_COMPLETE` never printed within the
capture, `log_debug`(`Waiting..`) compiled out in release, and none of the
sensor/MAC guards touch this loop → **0 FAULT, indistinguishable from a TB20
hang**. Why the TB20 sessions kept meeting it: every flash resets the RAM
OTAA session, so each TB20 bench iteration re-joins from scratch (3 banners in
`serial_short.raw`), and a single missed join accept on a PPK2-wired bench is
enough to enter the long retry spacing.

## Evidence trail

| Check | Result |
|---|---|
| Driver path for Short+20 ms (`SetTimingBudgetInMs` case 20) | present, applied after `setDistanceModeShort()` ✓ |
| All `*_debug` captures: any `log_debug`/`EV_` line? | **0** — release builds, visibility gap found |
| `FAULT:` / `Reset from watchdog` in every `.raw` capture | **0** — guards never fired |
| `os_sleep()` early return (jobs beyond 60 s) | **busy spin, structurally proven** |
| EU868 join spacing after a missed accept | `bands[BAND_MILLI].avail` >> 60 s ✓ |
| banner `0x03` `0x08` **`0xFF 0xFF`** in *every* capture | `is_debug=0xFF` never persisted ⇒ read mismatch **every boot** ⇒ defaults rewritten **every boot**, `Settings written` ×N / `Settings unchanged` ×0 across all raws (README documents `Settings unchanged` as the healthy line) |

## Fixes (all in this change)

1. `os_sleep()`: when no job falls in the next 60 s, **nap in
   `SLEEP_MODE_PRECISE`** (WFI keeps `millis()`/osticks ticking) instead of
   returning instantly — the wait loop can no longer spin.
2. `lorawan_send()` wait loop: **60 s heartbeat** (`TX-ladder opmode=0x..`,
   release-visible `log_info`) + **hard cap** (`TX_WAIT_MAX_MS`, default
   60 min, `-D` overridable) that dumps `LMIC.opmode` and parks via
   `enter_fault_hold()`. A future stall now names itself on serial.
3. **`is_debug` written to the wrong struct** (`config.cpp`): the flag was
   stored on the old copy, so `read_device_config()` rejected EEPROM on every
   single boot — all captures show `Settings written` and **never**
   `Settings unchanged` (which the README documents as normal), and every
   reboot silently reverted downlink config (`0x02`) to compile defaults.
   Fixed to write `device_config_new`; first boot after this fix rewrites
   once, then validates.
4. **`Vref` stability loop capped** (16 spins → warning) — last unbounded
   loop in a measurement cycle.
5. **New env `distance_v1_short_debug`**: TB20 + `DEBUG`, so the next bench
   session sees `EV_JOINING/EV_JOINED/...` and every `log_debug` line while
   reproducing on the 20 ms build (release captures had none).

## How to confirm on the bench (next session)

1. `pio run -t upload -e distance_v1_debug` (or the new
   `distance_v1_short_debug`), join once, then flash-through a couple of times
   to force re-joins like the TB20 sessions did.
2. A healthy ladder now prints `NNNNN TX-ladder opmode=0xNN` once a minute
   while a retry is spaced far out, then `TX_COMPLETE` — with **μA during the
   nap** instead of the old busy-spin.
3. If a wait ever exceeds `TX_WAIT_MAX_MS`, serial shows
   `TX/join wait exceeded cap, opmode=0x..` followed by
   `FAULT: TTN: TX/join wait timeout` — that dump is the definitive
   classification, not a silent window.
