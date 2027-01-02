# ESPresense platform-support roadmap — v5.0.0

This is a public stance, not a forecast. It tells you what we test, what we accept PRs for, and what we don't intend to chase. It will be revised as the project changes.

Tier definitions are below; the build system, per-chip tiers, and per-issue answers follow.

## Tiers

- **Tier 1 (flagship).** Builds, OTA, UI, and standard sensor wiring are all expected to work out of the box. Regressions block a release.
- **Tier 2 (supported, known caveats).** Builds are produced and shipped. Specific known issues are tracked publicly. Regressions don't block a release if the caveat is documented. No chip is in this tier as of v5.0.0 — it's here for the day one needs it, not because anything currently qualifies.
- **`help wanted`.** The build env exists or is in progress as a draft PR. The maintainers don't have the hardware (or the PR hasn't been rebased onto current `main`) to validate it. We will review and merge PRs that come with a reproduction or hardware reports.
- **Not on roadmap.** No builds, no plans. PRs that add it will be reviewed on the merits, but expect a high bar — they must not destabilize the supported targets.

## Build system

v5.0.0 drops `platformio.ini` entirely. The firmware is now a plain [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) (v5.4) project, built with `./build.sh <env>` — no PlatformIO toolchain, no Arduino layer.

Current envs, all built and size-checked in CI: `esp32`, `esp32-verbose`, `esp32c3`, `esp32c3-cdc`, `esp32c3-verbose`, `esp32c6`, `esp32c6-cdc`, `esp32c6-shelly`, `esp32c6-verbose`, `esp32s3`, `esp32s3-cdc`, `esp32s3-verbose`. `-cdc` routes the console over native USB instead of an external UART; `-verbose` turns on debug logging.

Hardware testing isn't uniform across that list, and that matters for what "tier 1" actually enforces: the four base envs (`esp32`, `esp32c3`, `esp32c6`, `esp32s3`) each get a hardware-in-the-loop (HIL) run on real boards on every PR, every push to `main`, and a nightly cron soak. The `-cdc` and `-shelly` variants are compiled and size-checked in CI but never flashed to real hardware. `-verbose` variants only get HIL on a manual trigger — not on PRs, pushes, or cron — and even then, the manual `esp32c6-verbose` run is explicitly soft-fail (`failure: ignore`), unlike every other HIL step. "Tier 1" below is about the base envs; the PR-triggered HIL run on those is a required check on `main`, which is the actual release gate — the push and cron soak runs are regression-catchers, not something the release process reads.

v5 also drops the old board-specific PlatformIO environments for the M5Stick/M5Atom family (`m5stickc`, `m5stickc-plus`, `m5atom`) and for Macchina A0 — none of them exist as separate firmware builds anymore. M5Stick/M5Atom nodes still auto-update: CI publishes the plain `esp32` build under those old binary names too, so a node tracking (for example) `m5stickc.bin` updates onto `esp32` on its own. But the generic `esp32` build has no way to know which physical board it's on, so right after that update you need to apply that board's [template](https://espresense.com/configuration/templates) by hand to get LEDs, buttons, and I2C pins back — see [Upgrading from v4 to v5](https://espresense.com/upgrading-to-v5) for the exact steps per board. Macchina A0 is different: there's no `macchina-a0` binary alias, so a Macchina A0 node on v4 does **not** auto-update. Install the plain `esp32` build by hand via the [browser installer](https://espresense.com/firmware), then apply the [Macchina A0 template](https://espresense.com/nodes/macchina-a0). It's supported — just not over the air.

For board buying/compatibility advice (which board to get, what's flaky, what to avoid), see the pinned **[Boards — what works, what's flaky, what to avoid](https://github.com/ESPresense/ESPresense/discussions/2334)** discussion. This roadmap covers chip/build support only and intentionally doesn't duplicate that list.

## ESP32 chip variants

### ESP32 (original) — Tier 1

The flagship target, and still where most installs in the wild run. M5Stick/M5Atom boards build on top of this (see above).

### ESP32-S3 — Tier 1

Builds, HIL-tested on real hardware alongside the rest of the matrix. `-cdc` and `-verbose` variants build in the standard CI matrix.

### ESP32-C3 — Tier 1

[#2244](https://github.com/ESPresense/ESPresense/issues/2244) (boot loop on ESP32-C3-DevKitM-1-N4X after app entry) is closed and fixed, with a real root cause rather than a config workaround: C3 silicon revision v1.1 moved functions in ROM ([Espressif advisory AR2024-009](https://documentation.espressif.com/ar2024-009_en.html)), so firmware built on ESP-IDF older than 4.4.7 can't run on it — and on top of that, the web installer's static C3 bootloader predated that requirement and carried an invalid SHA-256 besides. The fix shipped in two places: the installer's C3 bootloader was rebuilt on ESP-IDF 5.4.4 ([ESPresense.com#411](https://github.com/ESPresense/ESPresense.com/pull/411)), and v5.0.0 builds C3 on IDF 5.4.4 directly; anyone staying on the v4 line gets a C3 build on IDF 4.4.7 as of [v4.0.8](https://github.com/ESPresense/ESPresense/releases/tag/v4.0.8). If you're on an affected board and haven't updated: install v4.0.8 or later, or v5.0.0, from [espresense.com/firmware](https://espresense.com/firmware/) and choose **Erase device**. C3 gets the same HIL treatment as every other tier-1 chip — real hardware, on every PR. If you hit a new C3 boot/connect problem, open a fresh issue with your chip revision (`esptool.py chip_id`); don't assume it's the old one.

### ESP32-C6 — Tier 1

The pure ESP-IDF rewrite added native C6 support directly — the earlier community PR attempting this ([#2042](https://github.com/ESPresense/ESPresense/pull/2042)) is closed, superseded by that rewrite, along with the C6 requests it was meant to answer ([#1270](https://github.com/ESPresense/ESPresense/issues/1270), [#1283](https://github.com/ESPresense/ESPresense/issues/1283), [#1354](https://github.com/ESPresense/ESPresense/issues/1354)). C6 runs in the same `hil.yml` pipeline as ESP32, C3, and S3, with no `failure: ignore` on its base env — the PR-triggered run of that pipeline is a required check on `main`, the same release gate every other tier-1 chip clears. That's the bar, and that's why it's the tier.

### ESP32-C2 / ESP32-H2 — Not on roadmap

Both chips have radios — this isn't a "missing hardware" story. **ESP32-C2** has Wi-Fi 4 and Bluetooth 5 (LE), but only 272 KB of SRAM and no native USB peripheral — noticeably less headroom than the ESP32-C3 we already ship as tier-1, for no offsetting benefit. **ESP32-H2** has Bluetooth LE 5.3 and 802.15.4 (Zigbee/Thread), but no Wi-Fi radio at all — ESPresense nodes talk MQTT over Wi-Fi, so H2 has no path to a broker without a separate gateway device. Adding either is out of scope. If your use case genuinely needs one — most likely H2 for an 802.15.4/Thread transport — open a discussion before a PR.

### ESP32-P4 — Not on roadmap (yet)

No Wi-Fi or Bluetooth radio on the SoC at all; it's built to pair with a separate network co-processor (for example a C6) over SPI/SDIO. Reconsider if we ever support that kind of companion-radio split. Not a near-term priority.

### New silicon in progress — `help wanted`, nothing shipped yet

None of the following are in a release. Don't plan around them yet.

- **ESP32-C5** — still wanted, but there is no open PR for it. The earlier attempt ([#2450](https://github.com/ESPresense/ESPresense/pull/2450)) added `esp32c5`/`esp32c5-cdc`/`esp32c5-verbose` envs and was tested by its author on an ESP32-C5-DevKitC-1; it was closed on 2026-11-03 because it was built against the PlatformIO/Arduino tree that the pure ESP-IDF port ([#2497](https://github.com/ESPresense/ESPresense/pull/2497)) deleted. Redoing it means an `envs.cmake` entry plus `sdkconfig.defaults.esp32c5`, not a rebase. Two things still gate it beyond that: the C5 needs ESP-IDF ≥5.5 and current `main` is pinned to v5.4.4, so it comes after the IDF upgrade below; and the firmware currently needs far more memory than the C5 has, which takes major memory reduction work before C5 is viable at all. (See also [discussion #2501](https://github.com/ESPresense/ESPresense/discussions/2501) on C5 boards with an external antenna connector — same "no ESPresense build target yet" answer applies.) If you've got C5 hardware and want to help, start with memory reduction; the HIL wiring and DevKitC-1 testing notes on #2450 are still useful reference when someone picks this back up.
- **ESP-IDF v6.1 migration** — a draft PR ([#2570](https://github.com/ESPresense/ESPresense/pull/2570)) moves every chip from IDF v5.4.4 to v6.1. It's groundwork, not chip-specific, and still a draft.
- **ESP32-S31** (Espressif's ESP-Mosaico board) — a draft PR ([#2571](https://github.com/ESPresense/ESPresense/pull/2571)) stacked on the IDF v6.1 migration above adds S31 support as an IDF 6 preview target. It can't land before that base migration does.

None of these are committed work. The IDF v6.1 migration and ESP32-S31 are open drafts that just need a clean rebase against `main` plus hardware to validate against. ESP32-C5 has no open PR at all: it needs a fresh implementation against the ESP-IDF build, after that IDF bump, plus major memory reduction before it can even target current `main`. We'll fast-track review on each as soon as it clears that bar.

## Recurring quality complaints — public position

These are not promises of timelines. They are the position the project holds today.

### Wrong room despite stable XYZ — [#2220](https://github.com/ESPresense/ESPresense/issues/2220)

Canonical thread for "device coordinates look stable but the room assignment flips," most commonly in vertically-stacked rooms. The companion fix we originally pointed to for this never merged — it went stale and was closed unmerged without a rebase. Since then, companion's `multi_floor` locator strategy — which solves across every node in 3D and takes the floor from that result, instead of solving each floor separately and picking whichever floor scores best — has shipped, with several correctness fixes landed on top of it ([#1803](https://github.com/ESPresense/ESPresense-companion/pull/1803) and follow-ups). A brand-new install gets it automatically: companion writes out its bundled example config, with `multi_floor` already on, the first time it starts with no `config.yaml` on disk. An existing install keeps whatever `config.yaml` it already has, so if you deployed before this changed, you need to opt in by hand.

If you're hitting this: update companion to [v2.6.3](https://github.com/ESPresense/ESPresense-companion/releases/tag/v2.6.3) or later. On a new install, `multi_floor` is already on — nothing to do. On an existing install, open your `config.yaml` and set `locators.multi_floor.enabled: true`, then turn off your per-floor locator (for example `locators.nadaraya_watson.enabled: false`). Leave `nearest_node` as the bundled config has it; that pair — `multi_floor` plus `nearest_node`, no per-floor locator — is the configuration we measured below. Adding a per-floor locator back alongside `multi_floor` makes it worse, not better. If that pair still flips for you, try `multi_floor` entirely on its own — that is what the original reporter ended up preferring on their own hardware, and it is the one half of their field test we have not replayed (see below). Either way, say which one you ran when you report back.

**We have now re-verified this against the original report, and it is still not "closed" — for a sharper reason than before. `multi_floor` substantially reduces the flipping on the reporter's four stacked beacons but does not eliminate it: Green drops from 269 room changes to 4 (right room on 99.8% of publishes — the 4 that remain are still wrong assignments), Orange from 119 to 3, Blue trades the flip for a different symptom, and Yellow is not fixed.** We measured that by replaying `plackettsj1`'s own MQTT captures from [#2220](https://github.com/ESPresense/ESPresense/issues/2220) through the production locator stack on companion `main` at `041cb49`, paced in real time, reading the room back off the value that actually goes out on `espresense/companion/<id>`. On the November 2026 capture — a calibrated install, 681 s, four beacons hung in the same vertical stack:

| reporter's beacon | baseline (`nadaraya_watson` + `nearest_node`) | `multi_floor` + `nearest_node` |
|---|---|---|
| Green — stated to be in the Sitting Room for the whole capture | 269 room changes, right room on 25.0% of publishes | **4 changes, 99.8%** |
| Orange | 119 changes | **3 changes** |
| Blue | 151 changes | 41 changes — but see below |
| Yellow | 135 changes | **101 changes across 11 labels — not fixed** |

The baseline arm is checkable rather than taken on trust: that capture carries companion's own published output alongside the node readings, and the replay reproduces what 2.6.8 actually did — 269 replayed room changes against 324 recorded, four of five rooms identical. The bug reproduces before the harness is asked to grade a fix. On the earlier May trace that first scoped this bug, the same swap takes Green from 153 room changes to **zero**, naming the right room on all 1208 publishes.

**Two things the fix does not do.**

- **Yellow doesn't get fixed.** 101 room changes across 11 labels on the November capture, 24 on the May one. This is the result worth stopping on: the reporter had independently named Yellow as the beacon that went wrong when they ran `multi_floor` on their own hardware months earlier, and a replay driven by a capture taken under their *non*-`multi_floor` config picks out the same beacon. It reproduces on hardware and in replay, so it is real and not noise. We do not yet know why.
- **Blue trades the flip for a different symptom.** The solve lands on the right floor but inside no room, so there is no room to publish and it emits a bare floor name — `Ground Floor` on 77% of its reports. Better than flipping; still not an answer.

**Why it flips at all.** In a config where every node lists every floor — which is correct, since a node really does hear through a ceiling — each per-floor scenario sees the same nodes with the same weights and therefore computes the same position. The scenarios differ only in which floor's polygons they look that one position up in. Over 1177 passes of one beacon, the three per-floor scenarios reported identical confidence on 1177 of 1177, sat at identical x/y/z on 943, and the smoothed probability that decides between them differed by a median of exactly zero (p90 1 × 10⁻⁶). `ScenarioFusion` runs them in parallel and each one's Kalman filter stamps itself from `DateTime.UtcNow`, so microseconds order them — which is why the room walks the vertical stack, and why the baseline gives a different room split on every run while `multi_floor`, a single 3-D solve that takes the floor from its own answer, is reproducible. The stack it walks is `{Dining Room, Kitchen, Bathroom}` — exactly the rooms #2220 names. The issue's own framing, stable coordinates and a wrong label, was right all along.

**What these numbers are and are not.** They are one house, one reporter, four beacons — the install #2220 was filed against, which is the point, but n=1. Only Green has a stated truth room, so the other three are reported on change count alone, which can show instability but not wrongness. The May trace needed the tags' `rssi@1m` corrected first: it was mis-set by 13–18 dB, which made every range in a 10 m house 2–3× too long — that barely moves a distance-weighted average of node positions but wrecks a 3-D least-squares fit that needs absolute range, so uncorrected, `multi_floor` scores *worse* than the baseline there. That arm measures the calibration, not the locator. The correction was fitted against surveyed positions, so Green's "right room" on the May trace partly restates the fit and shouldn't be leaned on; its *stability* half wasn't fitted, and the November 99.8% owes nothing to it, because there the truth room is the reporter's own statement. Their field test had two halves, and our replay covers only one: they found `multi_floor` entirely alone "by far the best" and said turning `nearest_node` back on "simply re-introduces the rapid room-flipping". The pair half is consistent with our replay — it is not clean: Green and Orange settle, but Yellow still changes rooms 101 times and Blue 41. The alone half we have not replayed, so "by far the best" is their result on their hardware, not a measurement of ours. That is why the advice above offers `multi_floor` on its own as the fallback. Finally, the flip rates quoted elsewhere for the *scale* of this bug — about 1,862 room/floor changes an hour across ~20 devices (the `main` column of the 2.0 h evening soak in [this companion#1830 comment](https://github.com/ESPresense/ESPresense-companion/pull/1830#issuecomment-6646511606)), and the **228 changes in 4.5 minutes across 17 devices** on [companion#1827](https://github.com/ESPresense/ESPresense-companion/issues/1827) — come from a different and larger install on earlier companion builds, and both were measured on the same `multi_floor` + `nearest_node` pair recommended above rather than with a per-floor locator on. On that install none of the 228 was a scenario handover: every one was `multi_floor` itself moving the position across a wall or out of every room. Read them as the scale of the symptom in that house — not as a per-beacon result, and not as something the advice above has already removed.

**Where the remainder is tracked.** [companion#1827](https://github.com/ESPresense/ESPresense-companion/issues/1827) — sticky floor and room — is open and is the public owner of this symptom. Roughly half of what a floor/room hold still leaves behind is **floor** flips on stationary devices whose solved z wanders across a floor boundary, and when the floor flips the room goes with it. The narrow piece that would address that is a z margin around the floor boundary, the direct analogue of the room margin; the shape of it is written out on that issue, and PRs are welcome. There is also an open, approved PR for the hold itself ([companion#1830](https://github.com/ESPresense/ESPresense-companion/pull/1830)) — as of 2026-11-29 it is unmerged, in no release, and parked behind a maintainer hold, and we are not putting a date on it. Don't plan around it. The harness that produced the measurements above, and the full write-up with every arm, limit and raw count, are on [companion#1923](https://github.com/ESPresense/ESPresense-companion/pull/1923) — also unmerged as of 2026-11-29, so read it there rather than expecting it in a release.

[#2220](https://github.com/ESPresense/ESPresense/issues/2220) stays open and is still the right place to report back if `multi_floor` doesn't settle your layout. Floor plans, surveyed coordinates and an MQTT capture are what move it: the 2026-11-25 capture above is the fixture input for a room-allocation regression test in [companion#1921](https://github.com/ESPresense/ESPresense-companion/pull/1921) (open, unmerged as of 2026-12-01), which no description of the symptom could be.

*Re-verified 2026-11-28 against firmware v5.0.0 and companion `main` at `041cb49` (after v2.6.9-beta.5), by real-time replay of the reporter's own captures. At that point companion's current release was v2.6.8, and neither it nor `main` contained a floor/room hold. Locator classification checked against companion `main`: `nearest_node` and `multi_floor` each run as a single scenario, while `nelder_mead`, `bfgs`, `mle` and `nadaraya_watson` are instantiated once per floor (`src/Models/ScenarioFactory.cs`).*

### ESP32-C3 boot loop

Closed — see the [C3 tier section](#esp32-c3--tier-1) above for the root cause and fix.

### "Failed to download manifest" in web flasher

Closed. The manifest route used to list release assets through the live, unauthenticated GitHub API, and failed whenever that call was rate-limited or GitHub had a hiccup — that's [#2225](https://github.com/ESPresense/ESPresense/issues/2225). The actual fix ([ESPresense.com#385](https://github.com/ESPresense/ESPresense.com/pull/385)) stopped depending on the GitHub API at request time and added a cache layer that serves the last good manifest if a lookup fails. [ESPresense.com#355](https://github.com/ESPresense/ESPresense.com/pull/355) added a probe that watches those endpoints going forward — that's monitoring for a regression, not the fix itself.

## What this means for contributors

- If you have an open feature request against C2 / H2 / P4 — we will close as `not planned` with a pointer to this discussion. No prejudice; the policy is just clear now.
- If you want to help land the ESP-IDF v6.1 migration or ESP32-S31 support — the open draft PRs above are the place to start. Rebase onto current `main`, bring hardware to validate against. ESP32-C5 is a fresh start rather than a rebase, and needs memory reduction first, on top of the IDF bump, before the same treatment applies.
- If you're debugging an issue on a `help wanted` target, please attach the bootlog, chip variant, flash size, and which build env you used.

This roadmap will be revised as the targets shift.
