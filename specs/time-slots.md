# Device reporting time slots

Receivers that hear the same BLE device should have a regular opportunity to report it at the same time. Devices with different IDs share the MQTT load across the reporting period. An individual receiver may report early when its estimated range changes. Other receivers can join that opportunity if they independently have something to report.

## Regular reports

For a positive reporting period `P` (`skip_ms`, in integer milliseconds), the regular boundaries are `k × P + phase` milliseconds since the Unix epoch. Use the exact UTF-8 bytes of the resolved device ID as published, including case and any prefix. Starting at 5381, update the unsigned 32-bit hash for each byte with `h = 33 × h + byte`, wrapping at 32 bits. The slot number is `h % 64` and the phase is `slot × floor(P / 64)`. An empty ID has slot zero. Keep this mapping stable across firmware versions. For example, with a 5000 ms period, `watch:alice` has slot 20 and phase 1560 ms.

* At a regular boundary, report once if the receiver has a fresh observation since its previous report for the device. A receiver that heard nothing new can stay silent. An immediate discovery report is unscheduled.
* Processing a boundary consumes it, including at the exact millisecond it falls due. The next regular boundary is strictly in the future. Boot time, discovery order, and the actual time of a publish cannot shift the device's phase.
* A zero period disables slot throttling. A node awaiting clock sync may report without a slot. After clock sync, or an ID or schedule change, join the shared grid with new observations. A backward clock correction cannot reopen a consumed boundary.

## Early reports

A change in range is local to one receiver. A person can walk toward one node while staying at nearly constant range from another. Every receiver uses the same intermediate boundaries. Only the decision to send at one of them is local.

* Divide each regular period into `D` parts, where `D` is the configured `max_divisor`, capped at the number of whole milliseconds in the period. After regular boundary `R`, the intermediate boundaries are `R + floor(j × P / D)` for `j = 1 … D − 1`. The next regular boundary is still `R + P`.
* A positive `skip_dist` enables an early report when a fresh estimate differs from the last reported range by at least that distance. Evaluate at the intermediate boundary. Threshold crossings between boundaries do not create more opportunities. A nonpositive threshold disables early reports. Even with noise on every advert, each receiver can emit at most `D − 1` early reports per device per regular period.
* An early report leaves the next regular boundary in place. If a receiver hears another advert before that boundary, it can report there. Receivers that stay quiet during an intermediate opportunity can still join the next regular one.

## Timing on the report

Publish the scheduled UTC boundary, its regular or early designation, and the first and last capture times contributing to the estimate. Also identify the schedule (period and subdivision count) so a consumer can distinguish a settings change. Capture time is when the node received the advert. A filter that includes older adverts retains their actual capture span. For a single advert the two capture times coincide. Existing device topics and measurement fields remain usable by legacy subscribers. Discovery, unsynchronized and unthrottled reports carry no scheduled boundary.

The latest contributing advert must fall in the interval ending at the reported boundary, start inclusive and end exclusive. A regular report covers the preceding regular period. An early report covers the preceding subdivision. An advert captured exactly at a boundary belongs to the following interval. If the loop missed multiple regular boundaries, consider only the most recent elapsed regular one for catch-up. Send at most once, using an observation eligible for that boundary and its original times. Leave subsequent observations for their own opportunity. A retry keeps the original boundary and capture times.

## Acceptance examples

For `watch:alice`, use a 5000 ms period and two subdivisions. Regular boundaries fall at 1.560, 6.560 and 11.560 s. The first intermediate boundary after 1.560 s is 4.060 s.

| Event | Expected firmware behavior |
| --- | --- |
| Two nodes boot at different times and reach the same resolved ID through different preliminary IDs. | Both use the same regular and intermediate boundaries. |
| A sends exactly at 1.560 s and hears the next advert at 1.580 s with early reporting disabled. | Its next regular report is due at 6.560 s. |
| A crosses the early threshold repeatedly, B crosses once, and C stays below it. All hear a new advert before 4.060 s and again before 6.560 s. | A and B can each send once at 4.060 s. C stays silent there. All three can send at 6.560 s. |
| A misses 6.560 and 11.560 s, then resumes at 12.000 s. Its pending observation was captured at 11.500 s. | Send one late regular report labeled 11.560 s with its original capture time. A capture at 11.560 s instead would belong to the next interval. |

Companion groups reports by its own MQTT receive time. Its [live-tracking batch specification](https://github.com/ESPresense/ESPresense-companion/pull/1934) defines the collection window and receiver minimum and works with existing device payloads.
