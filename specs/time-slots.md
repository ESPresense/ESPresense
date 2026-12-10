# Device reporting time slots

Receivers that hear the same BLE device should have a regular opportunity to report it at the same time. Devices with different IDs share the MQTT load across the reporting period. An individual receiver may report early when its estimated range changes. Other receivers can join that opportunity if they independently have something to report.

## Regular reports

For a positive reporting period `P` (`skip_ms`, in integer milliseconds), the regular boundaries are `k × P + phase` milliseconds since the Unix epoch. Use the exact UTF-8 bytes of the resolved device ID as published, including case and any prefix. Interpret each byte as an unsigned value from 0 to 255, including on hosts where plain `char` is signed. Starting at 5381, update the unsigned 32-bit hash for each byte with `h = 33 × h + byte`, wrapping at 32 bits. The slot number is `h % 64` and the phase is `slot × floor(P / 64)`. An empty ID has slot zero. Keep this mapping stable across firmware versions. For example, with a 5000 ms period, `watch:alice` has slot 20 and phase 1560 ms.

* At a regular boundary selected for processing, report once if the preceding regular period contains an observation newer than the last one reported for the device. A receiver that heard nothing new can stay silent. An immediate discovery report is unscheduled.
* Processing a boundary consumes it, including at the exact millisecond it falls due. The next regular boundary is strictly in the future. Boot time, discovery order, and the actual time of a publish cannot shift the device's phase.
* A zero period disables slot throttling. After boot, use best-effort reporting until SNTP confirms a successful synchronization. Once synchronized, join the grid with new observations. After a wall-clock step, discard observations whose slot assignment is ambiguous and resume on the corrected grid. A backward correction cannot reopen a consumed boundary for the same device and schedule.

## Early reports

A change in range is local to one receiver. A person can walk toward one node while staying at nearly constant range from another. Receivers with the same period and subdivision count share intermediate boundaries. Each receiver decides whether to send at those boundaries.

* For coordinated opportunities, configure the participating nodes with the same `skip_ms` and `max_divisor` through their existing settings. Matching periods align regular slots regardless of divisor. Matching divisors align all intermediate slots too. With different divisors, only coincident boundaries align. With different periods, each node follows its own grid. After a settings or resolved-ID change, drop pending opportunities on the old grid and use new observations on the new one. Nodes can be updated at different times.
* Divide each regular period into `D` parts, where `D` is the configured `max_divisor`, capped at the number of whole milliseconds in the period. After regular boundary `R`, the intermediate boundaries are `R + floor(j × P / D)` for `j = 1 … D − 1`. The next regular boundary is still `R + P`.
* A positive `skip_dist` enables an early report when a fresh estimate differs from the last reported range by at least that distance. Evaluate at the intermediate boundary. Threshold crossings between boundaries do not create more opportunities. A nonpositive threshold disables early reports. Even with noise on every advert, each receiver can emit at most `D − 1` early reports per device per regular period.
* An early report leaves the next regular boundary in place. If a receiver hears another advert before that boundary, it can report there. Receivers that stay quiet during an intermediate opportunity can still join the next regular one.

## Late reports and measurement age

A boundary is eligible if at least one fresh advert reached the BLE callback in the interval ending there. Use the preceding regular period for a regular report and the preceding subdivision for an early report. Include the start and exclude the end. For the payload and the early threshold check, use the filtered estimate as of the last eligible advert before the boundary. A newer advert cannot overwrite that snapshot or disqualify the report while the loop is late. Publishing it consumes only observations through that snapshot; later adverts remain available for the next opportunity.

A late pass considers the most recent elapsed regular boundary if it missed a regular one, otherwise the most recent elapsed intermediate boundary. It sends at most one eligible snapshot and skips missed opportunities. An advert that falls only in a skipped period expires for reporting. It cannot qualify a later interval by itself; the RSSI filter may still retain its history.

The MQTT device topic and payload can be used as they are. Companion batches old and new firmware reports alike using its own monotonic receive time. It assumes no bound on the difference between node clocks. A delayed publish, an early-then-regular pair, or unsynchronized reporting can land in different batches. Companion defines how many receivers it needs for each solve. [Companion live-tracking batches](https://github.com/ESPresense/ESPresense-companion/pull/1934)

For a timing trace, record the scheduled boundary and kind (or “unscheduled”), the latest advert's callback time, the filter's motion weight, and when the node attempted to publish. Record successful SNTP sync and clock corrections in the same trace. The latest advert time measures input freshness. With the default filter, the settled baseline has a 60 s time constant and blends with a recent estimate targeting 7.5 s. The motion weight records how strongly the filter followed recent readings. The oldest advert still in the buffer cannot date the baseline. Compare node traces to subscriber receipt times when diagnosing skew. [Filter implementation](https://github.com/ESPresense/ESPresense/blob/b3e164b88a13e3e9d7322515e27e6fd6eb4832ed/components/filtering/AdaptivePercentileRSSI.cpp#L149-L195)

## Acceptance examples

For `watch:alice`, use a 5000 ms period and two subdivisions. Regular boundaries fall at 1.560, 6.560 and 11.560 s. The first intermediate boundary after 1.560 s is 4.060 s.

| Event | Expected firmware behavior |
| --- | --- |
| Two nodes boot at different times and reach the same resolved ID through different preliminary IDs. | Both use the same regular and intermediate boundaries. |
| A sends exactly at 1.560 s and hears the next advert at 1.580 s with early reporting disabled. | Its next regular report is due at 6.560 s. |
| A crosses the early threshold repeatedly, B crosses once, and C stays below it. All hear a new advert before 4.060 s and again before 6.560 s. | A and B can each send once at 4.060 s. C stays silent there. All three can send at 6.560 s. |
| A misses 6.560 and 11.560 s, then resumes at 12.000 s. Its pending observation was captured at 11.500 s. | Send once for the 11.560 s regular boundary. A capture at 11.560 s instead stays pending for a later opportunity. |
| After a report at 1.560 s, the only advert arrives at 2.000 s. The loop resumes at 12.000 s. | Skip 6.560 s. The regular interval ending at 11.560 s contains no advert, so send nothing. |
| A receives adverts every 100 ms from 6.510 through 6.810 s. The loop handles the 6.560 s boundary at 6.850 s. | Report the estimate from 6.510 s once. The three later adverts remain available to the next opportunity. |
| The fingerprint table fills, a device is evicted, and the node later resolves the same ID again. | The same ID and settings produce the same phase after rediscovery. Slot assignment gives no device priority for retention. [Fingerprint eviction policy](https://github.com/ESPresense/ESPresense/blob/b3e164b8/main/BleFingerprintCollection.cpp#L57-L86) |
| A and B use the same period but B changes to three subdivisions. | Both keep 6.560 s as a regular boundary. After 1.560 s, B's early opportunities are 3.226 and 4.893 s. A keeps 4.060 s. |
| The clock steps backward past a boundary that already produced a report. | New adverts cannot generate another report for that consumed boundary. |

Use these rows as controlled-clock host tests when implementing the scheduler. Cover a zero period, a disabled early threshold, and a period shorter than the configured divisor. Check that an ID or settings change cannot replay an old opportunity. The recurring phase and exact-boundary behavior already shipped. [Firmware PR #2713](https://github.com/ESPresense/ESPresense/pull/2713)

## Choosing a period and an early threshold

The default regular period is 5 s. A shorter period gives more opportunities to report motion and increases MQTT traffic. At 1 s, 100 eligible fingerprints with fresh adverts every period can generate 100 regular publishes per second on one node, before early reports. If a shorter period is needed only during live tracking, evaluate a per-tracked-device override before shortening the whole node's period.

In a household vacuum run, 11 of 15 updated house receivers had their most frequent MQTT arrival phase in the same 250 ms bin. Four peaked 250–750 ms later. On moving links with a threefold or larger change in true range, median lag against the recorded trajectory was 4 s on main and 8 s on an earlier build over a different route. These are subscriber and trajectory measurements. They do not isolate clock offset, loop and publish delay, or filter lag. Replay the arrival trace to measure how often enough receivers actually land together. [Household review and measurements](https://github.com/ESPresense/ESPresense/pull/2712#issuecomment-7597084096)

A fixed range change requires a different signal change on near and far links. At absorption 2.7, a move from 1 to 1.5 m corresponds to about 4.75 dB, versus 0.57 dB from 10 to 10.5 m. The household comparison found 31% early reports on stationary links with v5.0.1 and 7% with the newer filter. Evaluate an opt-in threshold in dB on the change in **filtered RSSI since the last report**, comparing stationary false triggers and delay on repeated walks. Use a separately named setting if adopted. Existing `skip_dist` values are metres. [Household measurements](https://github.com/ESPresense/ESPresense/pull/2712#issuecomment-7597084096)
