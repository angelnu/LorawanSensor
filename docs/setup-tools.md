# Tooling setup

What you need to build, flash, provision and measure the devices, where to
get it, and which parts are optional. There are three classes:

| Class | Tool | Needed for |
|---|---|---|
- Python version: CI is green on **Python 3.15.3** with PlatformIO 6.2.0 (2026-12-31 Renovate bump, 19/19 envs in the daily cron). Some local packagings still reject 3.15 with `Python version must be 3.10...3.14` (Homebrew did) - if yours does, use the project `.venv` below (tested with Python 3.13).
| required | OpenOCD | provisioning keys in CI/pipeline (no login to download) |
| optional | STM32CubeProgrammer (STM32CubeProgrammer CLI + GUI) | one-time option-byte board prep, local flashing; **cannot be fetched by CI** (ST account login) |
| optional | Nordic Power Profiler II (+ udev rules) | power/current measurements |

Note on redistribution: the ST and Nordic installers are covered by their
vendors' licenses and must **not** be published in this repository. The team
keeps internal copies in Nextcloud; always prefer the official vendor links
below when possible.

## Required: PlatformIO Core

- Install: `pip install platformio` into a virtualenv, or use the project
  venv: `.venv/bin/pio` (create with `uv venv --python 3.13 .venv && uv
  pip install --python .venv/bin/python platformio`).
- PlatformIO Core currently supports Python 3.10-3.14 only (not 3.15 yet).
- Docs: https://docs.platformio.org/en/latest/core/installation.html
- Everything else (frameworks, toolchains, libraries, pinned versions) is
  downloaded from the PlatformIO Registry **without any login** - that is
  why `platformio.ini` pins are pipeline-safe.

## Required for pipelines: OpenOCD

Used by `tools/init_lorawan_keys.py` to read the device UID/flash size and
to write the LoRaWAN keys page when STM32CubeProgrammer is not available.

- **PlatformIO Registry (recommended, no login):**

  ```bash
  pio pkg install -g -t platformio/tool-openocd
  ```

  The script also finds a project-local copy under
  `~/.platformio/packages/tool-openocd*` automatically.
- **Linux distro:** `apt install openocd` (or your package manager).
- Docs: https://openocd.org

Backend selection of `tools/init_lorawan_keys.py`:

- `--programmer auto` (default): use `STM32_Programmer_CLI` when it is on
  PATH, otherwise OpenOCD.
- `--programmer openocd`: force OpenOCD.
- `--programmer st`: force STM32CubeProgrammer (errors when missing).
- OpenOCD **cannot set option bytes** (deliberate): it skips them with a
  warning; pass `--require-optionbytes` to make that a hard error instead.
  Option bytes are a one-time, per-board step - do that prep once on a
  workstation (see below), afterwards every upload skips them anyway.

## Optional: STM32CubeProgrammer (ST)

- Official download (free ST account, **manual login required**):
  https://www.st.com/en/development-tools/stm32cubeprog.html
- Linux: unzip `SetupSTM32CubeProgrammer_<ver>_linux-x86_64.zip`, run the
  bundled installer; default install `~/STMicroelectronics/STM32Cube/`.
  Add to PATH:

  ```bash
  # ~/.bashrc
  export PATH="$HOME/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin:$PATH"
  # fish
  set -gx PATH "$HOME/STMicroelectronics/STM32Cube/STM32CubeProgrammer/bin" $PATH
  ```
- What it is still used for:
  - the option-byte step (IWDG_STOP) of board prep, done once per board;
  - the default `upload_command` in `platformio.ini`
    (`STM32_Programmer_CLI -c port=swd ...`) for local flashing;
  - the GUI for inspecting flash/option bytes.
- Internal copy: team Nextcloud (Tools/Lora) - do not re-upload it anywhere
  public (ST license).

## Optional: Nordic Power Profiler II (PPK2)

- Official product/software page (free download, no account):
  https://www.nordicsemi.com/Products/Development-tools/Power-Profiler-II
- Linux udev rules - use Nordic's official **nrf-udev** package:
  https://github.com/NordicSemiconductor/nrf-udev

  Either install its `.deb`, or copy the two rules files to
  `/etc/udev/rules.d/`:

  ```
  # 71-nrf.rules (PPK2 and nRF boards use vendor id 1915)
  SUBSYSTEM=="usb", ATTRS{idVendor}=="1915", MODE="0666"
  KERNEL=="ttyACM[0-9]*", SUBSYSTEM=="tty", SUBSYSTEMS=="usb", ATTRS{idVendor}=="1915", MODE="0666", ENV{NRF_CDC_ACM}="1"
  ```

  plus `99-mm-nrf-blacklist.rules` from the same repository - it stops
  ModemManager from opening the CDC-ACM port (otherwise the PPK2 tooling
  gets flaky/port busy), and the ModemManager blacklist must be installed
  together with the permission rule.

  ```bash
  sudo cp 71-nrf.rules 99-mm-nrf-blacklist.rules /etc/udev/rules.d/
  sudo udevadm control --reload-rules && sudo udevadm trigger
  # then unplug/replug the PPK2
  ```

- The PPK2 shows up as two `ttyACM` serial interfaces (measurement data +
  control) plus a HID interface; permission rule 71-nrf.rules covers both.

### Installing ppk2-cli

The measurement tool used in this repo is the Go CLI of
[bearsh/ppk2-go](https://github.com/bearsh/ppk2-go) (GPLv2, derived from
IRNAS' ppk2-api-python). The udev rules above are a prerequisite so the
two `ttyACM` ports of the PPK2 appear with the right permissions.

- **Requirement**: a recent Go toolchain on PATH (`go version`;
  developed/tested with go 1.27).
- **Install (latest)** - exactly what upstream documents:

  ```bash
  go install github.com/bearsh/ppk2-go/cmd/ppk2-cli@latest
  ```

- **Install pinned** (reproduces the version documented in this repo;
  `ppk2-cli --version` must print `v0.0.0-20261111110000-d1a08f37cdac`):

  ```bash
  go install github.com/bearsh/ppk2-go/cmd/ppk2-cli@d1a08f37cdac
  ```

- The binary lands in `$GOBIN`, default `~/go/bin` - make sure it is on
  PATH:

  ```bash
  # bash
  export PATH="$HOME/go/bin:$PATH"
  # fish
  set -gx PATH "$HOME/go/bin" $PATH
  ```

- Verify:

  ```bash
  ppk2-cli --version    # pinned: v0.0.0-20261111110000-d1a08f37cdac
  ppk2-cli --list       # lists both ttyACM ports of the one PPK2 (same SN)
  ```

- From here on, measurements follow the invocation rule below
  (`--source=false`, stall watchdog).

## Invocation rule for the PPK2 (important)

**Always start measurements with `--source=false`.** The rig feeds the
board in *ammeter/pass-through* mode from an external supply; the PPK2's
internal source output is **not wired to the board**, so source mode
leaves the target unpowered:

```bash
/home/angel/go/bin/ppk2-cli --source=false --time 300 > capture.raw
```

Known tool quirk (v0.0.0): the stream can soft-stall silently (no
samples, no stderr, exit later). A wrapper that counts lines and
restarts the CLI after >10 s of silence avoids lost sessions — each
restart is a benign power-on reset of the target (the flash setup
survives it).

## Quick sanity checks

```bash
pio --version                          # PlatformIO Core (python 3.10-3.14)
openocd --version                      # or: ls ~/.platformio/packages/tool-openocd*
STM32_Programmer_CLI --version         # optional, workstation only
python3 tools/init_lorawan_keys.py --help
```

## Programming harness (ST-LINK V3 mini breakboard)

Wiring used for flashing, keys provisioning and the serial console
(SWDIO, SWCLK, RX, TX):

![ST-LINK V3 mini breakboard](STLink-v3mini-breakboard.svg)

## Provisioning a board that went to sleep

The firmware builds with `NO_DEBUG_DURING_SLEEP`, so in Stop mode the debug
port is gated: any flasher (STM32CubeProgrammer or OpenOCD) fails to attach
until the board is reset. Two ways, in order of preference:

1. **Wire NRST** from the SWD header to the ST-LINK and nothing more is
   needed - `tools/init_lorawan_keys.py` passes
   `reset_config connect_assert_srst` to OpenOCD, which holds the board in
   reset during connect and wakes it automatically.
2. **Press RESET on the board** immediately before starting the
   programming command; the 5 s startup delay of the firmware gives the
   tool a window to attach before it sleeps again.

Note: an SWD hookup with only GND/SWDIO/SWCLK (no VDD sense) makes
OpenOCD print `target voltage may be too low` even on a powered board -
connect the VDD/VREF pin to silence it.
