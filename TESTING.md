# Testing ESPresense firmware

What the automated gates on this repo check, how to run them yourself, and what they don't catch.

This document covers testing only. For which chips are supported and at what tier, see
[PLATFORM_ROADMAP.md](PLATFORM_ROADMAP.md). For board buying and compatibility advice, see the
board matrix at [espresense.com/nodes](https://espresense.com/nodes). Build commands live in
[BUILDING.md](BUILDING.md).

## Running the tests locally

```sh
. ~/esp/esp-idf/export.sh    # test/run.sh refuses to start without IDF_PATH
./test/run.sh                # host unit tests, no hardware needed
cd ui && npm install && npm run check && npm run test:unit
npx playwright install --with-deps chromium   # the only browser the config uses
npm test                                      # Playwright, builds and serves the UI itself
```

`./test/run.sh` compiles each `test/test_native_*/` directory against the real headers in `main/`
and runs it on your machine. It needs an ESP-IDF environment only because it borrows Unity and
ArduinoJson from the IDF tree and the managed components — nothing is cross-compiled or flashed.

Hardware-in-the-loop (HIL) runs on the project's board rack. The four-board run and its BLE
flood need the rack, but the per-board check does not: flash your own board with
`tools/flash.sh <env> <port> [seconds]` (which also captures the serial log), then run
`improv_wifi.py` and `hil_monitor.py` against it as described under "Running by hand" in the
[firmware-tester README](https://github.com/ESPresense/firmware-tester#running-by-hand).

### QMP6988 hardware smoke test

On 2026-12-16, an M5Stack AtomS3 Lite with an M5Stack ENV III was flashed over USB with the `esp32s3-cdc` factory image built from `7c4f277`. The flash hash was verified and the node rebooted successfully.

- I²C bus 1 used SDA GPIO2 and SCL GPIO1. The serial log reported the QMP6988 at `0x70` and `[QMP6988] Initialized`.
- The node connected to Wi-Fi and published sensor readings to MQTT. FHEM received 997.64 hPa from `espresense/rooms/<room>/qmp6988_pressure` and 22.32 °C from `espresense/rooms/<room>/qmp6988_temperature`.
- The SHT30 reported 22.36 °C and 61.05% relative humidity at the same observed timestamp. The temperature difference was 0.04 °C.
- BLE advertisements were observed after startup. The QMP6988 driver is configured to measure every 60 seconds.

This is a single-board smoke test. Long-term stability, measurement accuracy against a reference instrument, and OTA updates were not validated by this test.

## The gates

| Gate | Workflow | Runs on | What it asserts |
|---|---|---|---|
| Firmware build | `build.yml` | every PR, push to `main`, `v*` tag, published release | Every env compiles, and each `espresense.bin` fits the 1920 KB OTA partition |
| Host unit tests | `build.yml` (`native-tests`) | same as the build | `./test/run.sh` — every suite under `test/test_native_*/` |
| HIL | `.crow/hil.yml` | every PR (a fork PR waits for a maintainer to approve the pipeline), push to `main`, nightly cron | Four real boards boot, provision, scan, serve `/json`, and stay up under a BLE flood |
| UI unit | `ui-tests.yml` | PR / push to `main` touching `ui/` | `svelte-check` type pass, then the vitest specs under `ui/src` in jsdom |
| UI end-to-end | `ui-tests.yml` | PR / push to `main` touching `ui/` | The Playwright specs in `ui/tests`, in Chromium against a real production build on `:4173` |
| HA discovery docs | `ha-discovery.yml` | every PR, push to `main` | Firmware's discovery entities match the published docs — checks out `ESPresense.com` and diffs against it |
| Project lint rules | `ast-grep.yml` | PR / push to `main` touching `*.cpp`, `*.h`, `*.ino` or the rules | `ast-grep scan` over `main/` and `components/` using `.ast-grep/rules/` |
| Stack usage | `stack-usage.yml` | every PR, push to `main` | Builds `esp32s3`, then `tools/check_stack_allocations.py` reads the ELF's DWARF and fails on any project-code stack array over 512 bytes |
| Security scan | `flawfinder-analysis.yml` | PR to `main`, push to `main` | flawfinder results uploaded to the Security tab |

Not every red check blocks a merge. The `main` ruleset requires the seven non-`-verbose` builds,
`native-tests`, HIL, and code-owner approval. The `-verbose` builds, the `ui-tests` job, HA discovery,
the lint rules and the stack check go red without blocking. Flawfinder runs without
`--error-level`, so its findings never fail the job; only a scanner or upload error does.

### Host unit tests

Pure logic, no MCU.

| Suite | Covers |
|---|---|
| `test_native_rssi_distance` | `rssiToDistance()` — the log-distance path that replaced `pow(10, x)` for the FPU-less C3 |
| `test_native_rssi_ref` | 1 m reference handling as `rssi1m_t`, and keeping `NO_RSSI` outside the sum range |
| `test_native_rssi_filter` | Stationary distance jitter, movement response, stale observations, window changes, and fingerprint copies |
| `test_native_rssi_bias` | The filter maths behind keeping raw RSSI in the window: a constant shift moves the fenced mean and leaves the variances unchanged |
| `test_native_median_iqr` | `getMedianIQR()` on its shared static buffer (#2309 heap churn) |
| `test_native_close` | Close/left hysteresis (`nextClose`) on normalized RSSI |
| `test_native_migration` | First-boot v4 → v5 settings conversion (`SettingsMigration.h`) |
| `test_native_template` | Board template parsing (#2529) — only registered settings, validated values |
| `test_native_watchdog` | Low-heap watchdog trip decision: debounce, and which floor is reported |
| `test_native_tele` | `/json/tele` body builder: escaping, and refuse-rather-than-truncate |
| `test_native_output` | Relay power-on state, pin polarity, MQTT payload parsing |
| `test_native_improv` | Improv Wi-Fi serial provisioning frames |
| `test_native_ibeacon` | iBeacon parser keying a second fingerprint per UUID on one MAC (#2492) |
| `test_native_ble_axis_disabled` | BLE_AXIS=0 removes axis storage while retaining sensor and battery parsing |
| `test_native_ksensor` | KKM/Blue Charm KSensor voltage, temperature, humidity and signed XYZ; native System percentage, legacy versions and malformed packets |
| `test_native_teltonika_eye` | Teltonika EYE manufacturer data (#2592) |
| `test_native_ble_sensor` | BLE sensor parser dispatch: truncated or invalid frames give no partial reading, and nothing carries over between adverts (#2695) |
| `test_native_bthome` | BTHome v1 and v2 object decoding; bad and encrypted frames rejected (#2695) |
| `test_native_govee_h5105` | Govee H5105 temperature, humidity and battery from captured packets (#2695) |
| `test_native_cse7766` | CSE7766 frame decoding (Athom plugs) |
| `test_native_mqtt_availability` | Home Assistant sensor availability JSON, including single-topic and multi-topic configurations |
| `test_native_qmp6988` | QMP6988 calibration decoding, temperature and pressure compensation, unit conversion, invalid measurements and MQTT availability lifecycle |
| `test_native_ahtx0` | AHT20 calibration status after a NACK (#2680) — the driver compiled against host stubs |

### KSensor beacon check

For a Blue Charm BC04P, keep the existing iBeacon slot enabled and configure an unused slot
as KSensor with Legacy advertising and "Trigger only advertisement" disabled. Save, upload,
and disconnect from KBeacon Pro so the beacon resumes broadcasting. Start with a one-second
sensor interval for verification, then increase it if less frequent telemetry is sufficient.

Check the receiving node's `/json/devices` or MQTT device reports for `mV`, `temp` and `rh`,
and on a `BLE_AXIS` build `accelX`/`accelY`/`accelZ`, when present in the sensor packet. Acceleration is signed
milligravity (mg): an axis aligned with gravity reads about 1000 mg, and zero is a valid value.
The three axes are emitted together. Each reading keeps its last value until a newer one
arrives or the fingerprint expires, so interleaved iBeacon or System packets do not remove
it from reports; no freshness is implied. If axes are
missing, check the beacon's accelerometer settings; KKM motion-trigger mode can disable XYZ broadcasting.

For native battery percentage, if the beacon supports the modern System format, enable
System in another Legacy slot, disable trigger-only advertising, then upload and disconnect. A slower interval such as 40 seconds is sufficient
for battery reporting; allow several intervals when verifying it. Modern System packets report
`batt` from 0 to 100. Older ten-byte System packets have no battery field; their firmware
version is never interpreted as a percentage. The KKM battery extension (`0x2080`) is
not decoded: its only check is one byte at or below 100, and some firmware sends it only in
the scan response, which passive scanning never requests. Native percentage is not guaranteed
for every beacon/firmware combination. KSensor's `mV` remains voltage and is never converted
to a guessed percentage. The percentage is kept between packets like every other reading.
A beacon with nothing better to go on is identified as `ksensor:<mac>`. An iBeacon
identity, name, public MAC or configured alias takes precedence.

Supported formats are plaintext legacy KSensor service data (`0xFEAA`, frame `0x21`),
including the older version-tagged layout, plaintext KSensor v2 manufacturer data
(company `0x0A53`, frame `0x24`) and KKM System service data (`0xFEAA`, frame `0x22`).
Other optional measurements are validated but not published. Encrypted KSensor frames are
unsupported. The v2 CPU-temperature header is not reported as an ambient temperature.
Names remain separate BLE metadata; a friendly name can be assigned in ESPresense configuration.

Acceleration is compiled out by default on every target: axis storage, decoding and output
are absent while packet validation remains. Build with CMake `-DBLE_AXIS=ON` to enable it.
The values are a snapshot from the last sensor packet, which shows orientation; they are
not a motion measurement. The host runner tests both `BLE_AXIS=1` and `BLE_AXIS=0`.
Enabling it adds eight bytes per fingerprint, so the default tracking limits drop to keep the
same memory budget: ESP32 45 to 42, C3 100 to 95, C6 200 to 190, and S3 150 to 143. Explicit
user-configured limits remain unchanged.

### RSSI and distance replay

`test/benchmark_rssi.py` compares the default firmware filter with the v5.0.1 Tukey-fenced mean at the recorded advertisement times. It uses the [position-annotated indoor BLE dataset by Daniş et al.](https://github.com/philotuxo/Position-Annotated-BLE-RSSI-Dataset/tree/77474b69dc7d73fc5b07b74d7b4b65f3235a663e). To reproduce the benchmark, install NumPy and a host C++ compiler, then run the following from the firmware repo with the v5.0.1 tag available.

```sh
git clone --filter=blob:none --no-checkout https://github.com/philotuxo/Position-Annotated-BLE-RSSI-Dataset ../ble-traces
git -C ../ble-traces sparse-checkout set --no-cone /hst/set_1/tetam_multi_rssi.hst /hst/set_2/ /trk/
git -C ../ble-traces checkout --detach 77474b69dc7d73fc5b07b74d7b4b65f3235a663e
python3 test/benchmark_rssi.py ../ble-traces
```

Both filters start fresh for each receiver and trace. Set 1 supplies a common log-distance calibration per receiver. Set 2 supplies the stationary packet streams and known distances. The replay drops the first minute of each stationary trace before measuring RSSI and distance standard deviations. It scores the complete moving tracks against their timestamped 3-D positions, including startup and reversals. Each receiver trace has equal weight in the range error metric. Companion reports can establish field jitter and map error, but their `rawRssi` field is already smoothed by the installed firmware.

### HIL

Each of the four base envs (`esp32`, `esp32c3`, `esp32c6`, `esp32s3`) is flashed to a real board,
provisioned over Improv, and then monitored by `hil_monitor.py` from
[ESPresense/firmware-tester](https://github.com/ESPresense/firmware-tester), while a BLE load
generator floods the area, rotating its address 40 times a second, mostly through a
1024-address pool. A board is held under `flock`, so runs queue rather than collide. The steps are pinned to the rack's hardware
agent (`labels:` in `.crow/hil.yml`); without the pin the scheduler can hand them to an agent
with no boards, where every step fails instantly with no useful log.

Run length depends on the event:

| Event | Duration per device |
|---|---|
| Pull request | 180 s |
| Push to `main` | 1 h |
| Nightly cron | 4 h |
| `soak/*` branch, or `[soak]` in the PR title | 4 h |

A memory or stability change needs the long run to prove anything, so ask for one: open the PR
from a `soak/<name>` branch, or put `[soak]` in the PR title and push any commit. Either way it
takes an open PR: the only branch whose pushes start HIL is `main`, so pushing a `soak/*` branch
on its own runs nothing. On a `pull_request` event the message CI reads is the PR title, not the
head commit subject.

When a HIL step fails, its exit code says which check tripped:

| Exit | Meaning |
|---|---|
| 1 | Crash — `Guru Meditation Error`, `abort()`, `Backtrace:`, `TWDT`, or `Task watchdog got triggered` |
| 2 | Boot timeout — no `IP address:` within 90 s. This is also what a silent boot loop trips |
| 3 | Serial error |
| 4 | No scan results seen — the node came up but never reported an advert |
| 5 | Firmware gave up reconnecting to MQTT and restarted itself |
| 6 | `/json` misbehaved under 3 concurrent keep-alive workers × 12 requests |
| 7 | Node restarted mid-run — after boot was confirmed, either `Pre-Setup Free Mem:` appeared again or the low-heap watchdog logged `Out of memory for` (#2309) |
| 8 | Free heap fell more than 25% between the first and last five `/json/tele` samples |

## Known coverage boundaries

- **Leak detection does not run on an ordinary PR.** `hil_monitor.py` ignores the first 120 s,
  samples `/json/tele` once a minute, needs five samples at each end, and skips the verdict
  entirely below a 1800 s run. The default 180 s PR run therefore says nothing about heap slope:
  without a soak, a leak lands on `main` and the best case is that the 1 h run on the push to
  `main` or the nightly cron catches it afterwards. Even those only fail on a median drop of more
  than 25%, so a slow leak can pass both. A soaked PR runs 4 h and can fail on exit 8 like any
  other long run.
- **`-cdc` variants are never flashed.** All three compile and are size-checked in CI, and no
  board in the rack runs them. A USB-console-only regression would ship.
- **`-verbose` variants get no automatic HIL.** `.crow/hil-verbose.yml` is `event: manual`
  only, because of the log volume. `esp32c6-verbose` is additionally `failure: ignore`.
- **One board per chip.** HIL proves "this chip family boots," not "your board boots." #2244 was
  specific to ESP32-C3 silicon revision v1.1; the project's bench C3 is revision v0.3 and there is
  no v1.1 board, so HIL could not have caught it. If you hit a boot problem, include
  `esptool.py chip_id` output.
- **Positioning accuracy is not tested here.** The firmware reports per-node RSSI and distance;
  trilateration and room assignment happen in
  [ESPresense-companion](https://github.com/ESPresense/ESPresense-companion). A distance-calc
  regression is catchable by `test_native_rssi_*`: the companion's locators consume the `distance`
  this firmware publishes, they do not re-derive it from RSSI, so a distance regression propagates
  straight into positioning. A wrong-room bug such as #2220 is companion-side and not catchable
  here.
- **M5Stick/M5Atom and Macchina A0 have no build of their own to test.** They are board templates
  on the `esp32` build; see [PLATFORM_ROADMAP.md](PLATFORM_ROADMAP.md). `test_native_template`
  covers template parsing, not any particular board's pin map.
- **No test covers OTA update or the web installer.** The firmware side of OTA is
  `main/Updater.cpp` and `main/EspOta.cpp` in this repo, and nothing exercises it — HIL flashes
  over serial. The web installer and its firmware manifests live in
  [ESPresense.com](https://github.com/ESPresense/ESPresense.com), which has its own manifest probe.

## Adding a test

A host test is a `.cpp` file in a new `test/test_native_<name>/` directory. `test/run.sh` globs
`test/test_native_*/*.cpp`, so the build needs no CMake entry and no workflow edit. Write Unity
`RUN_TEST` cases, run `./test/run.sh`, and add a row to the suite table above. Copy the closest
existing suite for the shape; there are three:

- **Header-only logic.** `main/` and the suite's own directory are on the include path, so
  include the header by name.
- **A self-contained `.cpp`.** `#include` it into the test by relative path, as
  `test_native_improv` does with `main/SerialImprovPackets.cpp` and `test_native_median_iqr` does
  with `components/filtering/AdaptivePercentileRSSI.cpp`. No `test/run.sh` edit is needed.
- **A driver `.cpp` that needs host stubs to win over the real headers.** This needs a case in
  `test/run.sh`: `test_native_ahtx0` is special-cased there to copy `main/AHTX0.cpp` out of
  `main/`, add it to the sources, and pass `-DSENSORS` plus its `stubs/` include path. Copying
  that suite without adding a matching case will not build.
