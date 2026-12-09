# Testing ESPresense firmware

What the automated gates on this repo actually check, how to run them yourself, and — the part
that usually matters more — what they **don't** catch.

This document covers testing only. For which chips are supported and at what tier, see
[PLATFORM_ROADMAP.md](PLATFORM_ROADMAP.md). For board buying and compatibility advice, see the
pinned [Boards — what works, what's flaky, what to avoid](https://github.com/ESPresense/ESPresense/discussions/2334)
discussion. Build commands live in [BUILDING.md](BUILDING.md).

**A PR that comes with a test gets reviewed and merged faster.** Adding one is deliberately cheap
— see [Adding a test](#adding-a-test). If you are reporting a bug, a failing test is worth more
than a description, and we will take it even with no fix attached.

## Running the tests locally

```sh
. ~/esp/esp-idf/export.sh    # test/run.sh refuses to start without IDF_PATH
./test/run.sh                # host unit tests, no hardware needed, seconds
cd ui && npm install && npm run check && npm run test:unit
npx playwright install --with-deps chromium   # again after a Playwright update; see ui/tests/README.md
npm test                                      # Playwright, builds and serves the UI itself
```

`./test/run.sh` compiles each `test/test_native_*/` directory against the real headers in `main/`
and runs it on your machine. It needs an ESP-IDF environment only because it borrows Unity and
ArduinoJson from the IDF tree and the managed components — nothing is cross-compiled or flashed.

Hardware-in-the-loop (HIL) runs on the project's board rack and cannot be reproduced locally
without one. To test on your own board, flash it:
`tools/flash.sh <env> <port> [seconds]` flashes and then captures the serial log.

## The gates

| Gate | Workflow | Runs on | What it asserts |
|---|---|---|---|
| Firmware build | `build.yml` | every PR, push to `main`, tag | All 11 envs compile, and each `espresense.bin` fits the 1920 KB OTA partition |
| Host unit tests | `build.yml` (`native-tests`) | every PR, push to `main`, tag | `./test/run.sh` — 15 suites, 125 test cases |
| HIL | `.crow/hil.yml` | every PR, push to `main`, nightly cron | Four real boards boot, provision, scan, serve `/json`, and stay up under a BLE flood |
| UI unit | `ui-tests.yml` | PR / push to `main` touching `ui/` | `svelte-check` type pass, then 4 vitest specs under `ui/src` in jsdom |
| UI end-to-end | `ui-tests.yml` | PR / push to `main` touching `ui/` | 11 Playwright specs in Chromium against a real production build on `:4173` |
| HA discovery docs | `ha-discovery.yml` | every PR, push to `main` | Firmware's discovery entities match the published docs — checks out `ESPresense.com` and diffs against it |
| Project lint rules | `ast-grep.yml` | PR / push to `main` touching `*.cpp`, `*.h`, `*.ino` or the rules | `ast-grep scan` over `main/` and `components/` using `.ast-grep/rules/` |
| Stack usage | `stack-usage.yml` | every PR, push to `main` | Builds `esp32s3`, then `tools/check_stack_allocations.py` reads the ELF's DWARF and fails on any project-code stack array over 512 bytes |
| Security scan | `flawfinder-analysis.yml` | every PR, push to `main` | flawfinder results uploaded to the Security tab; findings are advisory |

All of the above are ordinary failing checks, with two exceptions. Flawfinder runs without
`--error-level`, so its findings land in the Security tab and never fail the job; only a scanner
or upload error does. And the manual `esp32c6-verbose` HIL step carries `failure: ignore`.

### Host unit tests

Pure logic, no MCU. These are the cheapest place to pin a regression, and where a bug report with
a reproducer should usually land.

| Suite | Covers |
|---|---|
| `test_native_rssi_distance` | `rssiToDistance()` — the log-distance path that replaced `pow(10, x)` for the FPU-less C3 |
| `test_native_rssi_ref` | 1 m reference handling as `rssi1m_t`, and keeping `NO_RSSI` outside the sum range |
| `test_native_rssi_bias` | Raw RSSI in the filter window, receiver adjustment applied on the way out |
| `test_native_median_iqr` | `getMedianIQR()` on its shared static buffer (#2309 heap churn) |
| `test_native_close` | Close/left hysteresis (`nextClose`) on normalized RSSI |
| `test_native_migration` | First-boot v4 → v5 settings conversion (`SettingsMigration.h`) |
| `test_native_template` | Board template parsing (#2529) — only registered settings, validated values |
| `test_native_watchdog` | Low-heap watchdog trip decision: debounce, and which floor is reported |
| `test_native_tele` | `/json/tele` body builder: escaping, and refuse-rather-than-truncate |
| `test_native_output` | Relay power-on state, pin polarity, MQTT payload parsing |
| `test_native_improv` | Improv Wi-Fi serial provisioning frames |
| `test_native_ibeacon` | iBeacon parser keying a second fingerprint per UUID on one MAC (#2492) |
| `test_native_teltonika_eye` | Teltonika EYE manufacturer data (#2490) |
| `test_native_cse7766` | CSE7766 frame decoding (Athom plugs) |
| `test_native_ahtx0` | AHT20 calibration status after a NACK (#2680) — the driver compiled against host stubs |

### HIL

Each of the four base envs (`esp32`, `esp32c3`, `esp32c6`, `esp32s3`) is flashed to a real board,
provisioned over Improv, and then monitored by `hil_monitor.py` from
[ESPresense/firmware-tester](https://github.com/ESPresense/firmware-tester), while a BLE load
generator floods the area at 40 adverts/s from a 1024-address pool. A board is held under `flock`,
so runs queue rather than collide. The steps are pinned to the rack's hardware agent (`labels:`
in `.crow/hil.yml`); without the pin the scheduler can hand them to an agent with no boards,
where every step fails instantly with no useful log.

Run length depends on the event:

| Event | Duration per device |
|---|---|
| Pull request | 180 s |
| Push to `main` | 1 h |
| Nightly cron | 4 h |
| `soak/*` branch, or `[soak]` in the PR title | 4 h |

A memory or stability change needs the long run to prove anything, so ask for one: open the PR
from a `soak/<name>` branch, or put `[soak]` in the PR title and push any commit. Either way it
takes an open PR — HIL only starts on pushes to `main`, so pushing a `soak/*` branch on its own
runs nothing. On a `pull_request` event the message CI reads is the PR title, not the head commit
subject.

When a HIL step fails, its exit code says which check tripped:

| Exit | Meaning |
|---|---|
| 1 | Crash — `Guru Meditation Error`, `abort()`, `Backtrace:`, `TWDT`, or `Task watchdog got triggered` |
| 2 | Boot timeout — no `IP address:` within 90 s. This is also what a silent boot loop trips |
| 3 | Serial error |
| 4 | No scan results seen — the node came up but never reported an advert |
| 5 | Firmware gave up reconnecting to MQTT and restarted itself |
| 6 | `/json` misbehaved under 3 concurrent keep-alive workers × 12 requests |
| 7 | Node restarted mid-run — `Pre-Setup Free Mem:` seen again after boot was confirmed (#2309) |
| 8 | Free heap fell more than 25% between the first and last five `/json/tele` samples |

## Known coverage boundaries

Being explicit about these is the point of this document. None of them are hidden; all are
checkable in the files cited.

- **Leak detection does not run on an ordinary PR.** `hil_monitor.py` ignores the first 120 s,
  samples `/json/tele` once a minute, needs five samples at each end, and skips the verdict
  entirely below a 1800 s run. The default 180 s PR run therefore says nothing about heap slope:
  without a soak, a leak lands on `main` and the best case is that the 1 h run on the push to
  `main` or the nightly cron catches it afterwards. Even those only fail on a median drop of more
  than 25%, so a slow leak can pass both. This is the lever — a PR that could plausibly leak should be soaked (`soak/*` branch
  or `[soak]` in the title), which runs 4 h and can fail on exit 8 like any other long run.
- **`-cdc` variants are never flashed.** All three compile and are size-checked in CI, and no
  board in the rack runs them. A USB-console-only regression would ship.
- **`-verbose` variants get no automatic HIL.** `.crow/hil-verbose.yml` is `event: manual`
  only, by design — the log volume stalled the agent once. `esp32c6-verbose` is additionally
  `failure: ignore`.
- **One board per chip, and the silicon revision is not recorded.** HIL proves "this chip family
  boots," not "your board boots." #2244 was specific to ESP32-C3 silicon revision v1.1; nobody has
  published which revision the rack C3 is, so no one can claim HIL would have caught it. If you
  hit a boot problem, include `esptool.py chip_id` output.
- **Positioning accuracy is not tested here.** The firmware reports per-node RSSI and distance;
  trilateration and room assignment happen in
  [ESPresense-companion](https://github.com/ESPresense/ESPresense-companion). A distance-calc
  regression is catchable by `test_native_rssi_*` and matters more than it looks: the companion's
  locators consume the `distance` this firmware publishes, they do not re-derive it from RSSI, so a
  distance regression propagates straight into positioning. A wrong-room regression (#2220) is not
  catchable here at all — a replay harness for it is in review companion-side
  ([#1923](https://github.com/ESPresense/ESPresense-companion/pull/1923)); nothing in this repo
  guards it.
- **M5Stick/M5Atom and Macchina A0 have no build of their own to test.** They are board templates
  on the `esp32` build; see [PLATFORM_ROADMAP.md](PLATFORM_ROADMAP.md). `test_native_template`
  covers template parsing, not any particular board's pin map.
- **No test covers OTA update or the web installer.** The firmware side of OTA is
  `main/Updater.cpp` and `main/EspOta.cpp` in this repo, and nothing exercises it — HIL flashes
  over serial. The web installer and its firmware manifests live in
  [ESPresense.com](https://github.com/ESPresense/ESPresense.com), which has its own manifest probe.

## Adding a test

A host test is one `.cpp` file in a new `test/test_native_<name>/` directory. `test/run.sh` globs
the directory, so there is nothing to register — no CMake entry, no workflow edit. Include the
header you are testing from `main/` directly, write Unity `RUN_TEST` cases, and run
`./test/run.sh`. Copy the closest existing suite for the shape.

That holds for header-only logic. A test that compiles a driver `.cpp` from `main/` needs a case
in `test/run.sh` as well: `test_native_ahtx0` is special-cased there to copy `main/AHTX0.cpp` out
of `main/`, add it to the sources, and pass `-DSENSORS` plus its `stubs/` include path. Copying
that suite without adding a matching case to `test/run.sh` will not build.

If the logic you want to pin is tangled up with hardware, say so on the PR. Pulling a pure
function out so it can be tested on the host is a change we will take on its own.
