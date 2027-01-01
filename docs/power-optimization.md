# Power optimization investigation — distance_v1

Date: 2026-07-22 · Method: PPK2 (`ppk2-cli`, field in µA, validated by two
anchors: stop floor ≈ datasheet Stop+RTC band, TX peaks ≈ 63 mA ≈ RFM95) ·
Images: `release.bin` 4d6fe62b / `debugsleep.bin` b7ad6b89.

## 1. What the measurements actually said

| Quantity | Value | Note |
|---|---|---|
| Stop floor, release (`NO_DEBUG_DURING_SLEEP`) | **3.22 µA** | p05 3.18, matches ST Stop+RTC (0.7-6.7 µA) |
| Stop floor, debug-in-stop flag ON | **314.19 µA** | Δ = **+311 µA** (flag should stay OFF in release) |
| TX peak (radio) | ≈ 63 mA | RFM95 at high power |
| Bench window average (78 s post-POR, release) | **568 µA** | see join-storm caveat below |
| Window energy decomposition | reposo 3.2 µA (44 % of samples) · MCU-activo ≈ 1.0 mA median, 44 % of samples, 34.6 mAs · radio 9.6 mAs | |

**Caveak — rejoin-per-POR windows:** post-flash windows showed 44 % of
samples active because *every power cycle (flash/POR) discards the RAM
session and performs a fresh OTAA join*, and a successful join costs
~18-28 s of radio activity (measured EV trace: EV_JOINING → EV_JOINED →
EV_TXCOMPLETE in 28.1 s — **joins work**; gateway and EUI/key triple
verified end-to-end). A field device that boots once looks nothing like
those windows: any future "average consumption" figure must be measured
in a window **without intervening flashes/power cycles**.

## 2. Engineering model already in the repo (GenericSensor README)

| Phase | Energy | Amortized |
|---|---|---|
| Measurement | 1.5 mA × 120 ms @ 1/min | **≈ 3 µA avg** |
| Transmission | 120 mA × 50 ms @ 1/h | ≈ 1.7 µA avg |
| Idle blip | 300 µA × 2 s @ 1/h | ≈ 0.2 µA avg |
| Deep sleep floor | 2 µA | 2 µA (measured 3.2 µA) |
| **Model total (joined, stable distance)** | | **≈ 7 µA avg** → battery limited by self-discharge, years |

So in the *intended* steady state the measurement step is only ~3 of ~7 µA.
Reducing measurement time has a hard ceiling of ~3 µA total (and only if the
measurement vanishes entirely).

## 3. Option A — shorten the measurement itself

Facts (VL53L1X DS12385 + UM2510):

- Timing budget (TB) is the driver of both duration and current:
  **20 ms min (short mode only), 33 ms min for all modes**, ULD presets
  15/20/33/50/100/200/500 ms. Ranging average **16-18 mA** (VCSEL peak 40 mA).
- Current code: `setTimingBudgetInMs` never called by `Sensor_lidar::init` →
  driver default in use; README already measures the whole event at
  1.5 mA × 120 ms (board average incl. boot, I²C init, poll loop).
- Sensor is **hard power-gated** (`PB5` = module VIN, driven low in
  `Sensors::sleep()`), so between cycles the sensor draws ~0 µA — the
  sequencing is already near-optimal.

Estimated gains:

| Action | Saves |
|---|---|
| TB 50 → 33 ms + `setMeasurementBudget` explicit | ≈ 1 µA avg |
| TB → 20 ms + Short distance mode (max range 1.3 m) | ≈ 1.5-2 µA avg — **conflicts with parking-lot range needs** |
| Kill `while(VRef…)` potential spin, fewer ADC averages | ≤ 0.5 µA avg |
| **Total realistic** | **≤ 3 µA of the ~7 µA model** |

Verdict: worth doing opportunistically (low risk, `setTimingBudgetInMs(33)`
is one line), not a game changer.

## 4. Option B — "sensor runs, interrupt on change" (the proposal)

Hardware-blocked as-is, and the power math argues against it anyway.

**Hardware (decisive):** `devices/GenericSensor/README.md` lists exactly four
wires to the sensor — `PB7 SDA`, `PB6 SCL`, `PB5 VIN`, `GND`. **The module's
GPIO1/INT pin is not routed to the MCU** (the kicad schematics contain no
VL53 symbol: the module is an off-board breakout). The MCU has free
EXTI-capable pins (candidate: **PA1** — currently unused on distance builds),
so a bodge wire INT→PA1 would be needed first — feasible only if the
Melopero/compatible breakout breaks GPIO1 out on a header (verify on the
bench; datasheet says "leave GPIO1 unconnected if not used", so most
breakouts either expose it or not — check the module).

**Firmware (ready):** the installed SparkFun lib already exports
`setDistanceThreshold(low, high, window)` (below/above/inside/outside),
interrupt polarity, signal/sigma thresholds — no new library needed.

**Power math (decisive against):**

| Mode | Sensor cost | Reference |
|---|---|---|
| Plain autonomous continuous, 1 Hz / 20 ms TB | **0.9-1.4 mW ≈ 320-500 µA avg** | DS12385 Table 16 |
| ST ULP driver tuned (threshold+INT, macroperiod tricks) | **65 µA at 1 Hz** | AN5776 |
| Autonomous inter-measurement floor (timed waiting) | ~20 µA ordered | DS12385 (timed-ranging rows) |
| **Your polling design, sensor OFF between cycles** | **0 µA between polls + ≈3 µA amortized** | PB5 gating |

Verdict: an always-ranging sensor pays a floor of **≥20 µA, realistically
65-500 µA**, i.e. **3-15× the total consumption of the whole current
design** — in exchange for sub-second reaction latency, which a parking-lot
distance sensor does not need (a door open/close has human timescales;
60-300 s is plenty).

**Conclusion:** interrupts are the *wrong trade* here — polling wins
because the poll interval is long and the sensor costs ~0 between polls.
Interrupts become interesting only for reaction-critical uses (obstacle
alarm, occupancy lighting) where you already accept ~70-100 µA averages.

## 5. Recommended levers, ranked by µA per unit of risk

1. **Measure joined-and-untouched first** — join itself is fine (EV trace
   verified), but every rejoin costs ~18-28 s of radio (~50+ mAs). The
   bench numbers before this correction were rejoin-amplified (568 µA
   window). Protocol: one flash/power-on → wait for EV_JOINED → capture
   300 s with zero further disturbance.
NOTE: the shipped default is now TX_INTERVAL=300 s (5 min), so this
   lever is already the baseline: the ~3 µA measurement share drops to
   ~0,6 µA. Rows/tables below keep 60 s as reference math.
2. **Raise `measure_interval_s`** (further) (downlink cmd 0x02 already supports it):
   the 3 µA measurement share scales 1/interval — 60 s → 5 min = 3 → 0.6 µA.
   Trade: reaction latency only.
3. **`setTimingBudgetInMs(33)`** explicitly (all distance modes legal,
   ~30 % shorter event): ≈ 1 µA. One line, low risk.
4. Keep `NO_DEBUG_DURING_SLEEP` in release — measured worth: **311 µA**.
5. Consider TX policy: `min_percentage_distance_2_send` default 5 % already
   suppresses noise TX; raising it + larger `max_skiped_measurements`
   reduces radio share (radio amortized is small once joined).

Expected joint result (joined, stable): **~4-7 µA average ≈ self-discharge
limited life**, i.e. the README's multi-decade theoretical target becomes
real again.

## 6. Measured: 1-hour run @ 300 s (joined, untouched)

Protocol: `ppk2-cli --source=false`, single power-on, zero flashes,
3 555 s usable (451 s of boot+join discarded), 0 stream stalls.

| Metric | Value |
|---|---:|
| **Mean** | **18.6 uA** |
| Median / p05 / p95 | 3.16 / 3.12 / 3.20 uA (95 % of time at the floor) |
| Max (radio peak) | 84.2 mA |
| Wake cycles | 11 in 59 min; spacings min = med = max = **300.0 s** (cadence exact) |
| TX (>10 mA) | 2.2 s -> 2 uplinks; serial and PPK agreement (tx=2) |
| Window energy | 66.0 mAs |
| Autonomy 1400 mAh | 8.6 years |

Decomposition (closes to 1 %): floor 3.2 + 11 wakes x 3.34 mAs (10.3 uA)
+ 2 uplinks (5.1 uA) = 18.6 uA. The 14 uA projection assumed zero TX.

**Trigger attribution** (serial log, the "what triggered transmission"
lines): `common_stm32` (battery/temp) requested sending in **3 cycles**
vs 2 for the lidar, while the thermal band is 10 degC/h (unrealistic at
night) => the 1 % battery threshold (33 mV) tripped on rail/noise.
Action: default raised to **3 %** (99 mV band; per-device still tunable
via downlink 0x02).

### Lever re-pricing at the 300 s default

| Lever | @300 s | Decision |
|---|---:|---|
| Battery threshold 1 % -> 3 % | up to -5 uA | **DONE** (evidence above) |
| Explicit TB 50 ms on `distance_v1_long` | ~-1.5 uA | **DONE** (range still far beyond the 1 m spec; plain `distance_v1` untouched) |
| Sensor SW-standby instead of power-gating | init = 168 ms x 9.8 mA / 300 s = **5.5 uA** vs standby floor ~6 uA | **SKIPPED - the trade inverted at 300 s**: the hard power-gate (0 uA between cycles) is now *cheaper* than SW-standby. (At 60 s it would have won: 27 > 6.) |
| `measure_average` 5 -> 2 | -0.35 uA | SKIPPED: extra Vref noise feeds false battery triggers |
| Threshold hysteresis | guards future noise | DEFERRED; revisit if 3 % still trips |

Battery ladder (1400 mAh): 60 s measured **58.8 uA = 2.7 y** -> 300 s
measured **18.6 uA = 8.6 y** -> 300 s without spurious TX
**~14 uA = ~11 y** (self-discharge then dominates).

## 7. Re-measurement protocol (for the next bench session)

1. Power in ammeter mode with the internal source disconnected:
   `ppk2-cli --source=false …` (rule documented in setup-tools.md),
   flash `release.bin`, **join TTN successfully once**.
2. Let it run ≥ 5 min joined, then `ppk2-cli --time 300`.
3. Compute stationarity (median of successive 60 s blocks) before quoting
   any "average" number.
4. Units anchor sanity: floor ≈ 3-6 µA, TX spikes ≈ 60 mA.
