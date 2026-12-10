# Time slots for live tracking

When a person walks from the hall into the kitchen, Companion should estimate their position once for each observation window that has enough evidence. A hall report arriving first should never move the dot using a kitchen reading from a previous window. The window length bounds how far apart in time the contributing observations can be.

## A shared observation window

* All receivers tracking the same device use the same period and phase. The phase is a deterministic function of the resolved device ID and the common schedule. This spreads different devices across the period while keeping observations of one device together. Boot time, discovery order, receiver identity and previous send time have no effect.
* Windows repeat on a shared UTC grid. For a period `P` and device phase `φ`, window `k` contains capture times from `φ + kP` inclusive to `φ + (k+1)P` exclusive, in milliseconds since the Unix epoch. Capture time is when the receiver gets the BLE advert. An advert captured exactly at the end belongs to the following window. A window can be identified by its UTC end and period. Firmware and Companion must share test vectors for device ID encoding, phase and boundaries before rollout.
* The cadence is fixed for the device during live tracking. An individual receiver's RSSI, estimated distance or apparent movement must never open an extra slot, delay a slot or trigger an extra position update. Someone can walk around one receiver at constant range while moving directly toward another.

## What each receiver reports

* Scan passively. For each completed window, publish one tracking observation if the receiver heard the device. Use only adverts captured in that window for the range estimate used by the live solver. Record the last contributing capture time. Different receivers may hear different adverts, and a receiver that heard none contributes nothing.
* The tracking report must identify the device, receiver, window end and period, and carry the last contributing capture time and the range or RSSI estimate. A retry retains the original window and observation. A delayed report never acquires a newer timestamp because it was sent later.
* A receiver needs a trustworthy shared clock to assign samples to windows. At startup, after losing clock validity, or across a clock step that makes an assignment ambiguous, discard the ambiguous partial window and resume at the next complete synchronized window. Reconnecting or changing identity or schedule must never relabel buffered samples. A backward clock correction must never reopen a closed window. A receiver may continue to provide ordinary presence information in the meantime.

## When Companion solves

* Collect by device and window, with at most one contribution per receiver. Accept only the device's active schedule and captures inside the stated window. Allow a bounded delivery grace period measured from the **end of the window**. A message must reach Companion before that deadline to qualify, even if Companion processes its queue later. The first arrival does not start a solve or extend the deadline. At the deadline, freeze the eligible observations and give the same set to every location algorithm for that update.
* Produce at most one live position update per device per window. Use the available receivers if they provide enough evidence for the configured locator. Date the fix by its window end. If evidence is insufficient, keep the last fix with its original timestamp. Silence, duplicates, arrivals at or after the deadline and older windows must never manufacture a fresh fix or revise a closed live update.
* Keep the presence timeout independent of the solve window. A device can still be present when its most recent window has too little information for a position. Enable windowed tracking per device. Once enabled, only windowed solves may move its live position. Reports lacking valid window metadata can still update presence. Devices on legacy tracking retain that mode until switched.

## Acceptance examples

Use a one-second period and a 250 ms delivery grace in these examples. They are test values. Select deployment defaults from walk latency, receiver coverage and MQTT volume.

| Case | Expected result |
| --- | --- |
| Two receivers hear the device at 12.120 s and 12.980 s in the window ending at 13.000 s. Their messages arrive at 13.010 s and 13.190 s. | At 13.250 s Companion closes the window. Both observations enter the same solve. Swapping arrival order gives the same inputs. |
| A third receiver's last advert was at 11.990 s. It sends at 13.020 s. Another receiver first hears the device at exactly 13.000 s. | Neither contributes to the window ending at 13.000 s. The first advert belongs to an earlier window and the second starts the next one. |
| A stationary device's estimated range jumps by four metres at one receiver. Later the person walks directly toward another receiver. | Both receivers keep the same phase and cadence throughout. Each contributes at most once per window, regardless of how many adverts it hears. |
| One receiver goes offline. A duplicate arrives before the deadline and a missing report arrives after it. | Close on time using the distinct, eligible receivers. The late report creates no second live solve. Insufficient observations leave the last fix aging. |
| Two receivers boot several seconds apart, discover the device under different preliminary IDs, then resolve the same ID. | Once synchronized, their complete windows for the resolved ID have identical boundaries. No sample crosses an identity or clock reset. |

Replay both a walk through a doorway and a stationary dwell. For each window, record receiver count, the spread of the receivers' last capture times, close time, and number of live updates. The walk should show which windows had enough observations to follow the crossing and the delay to the first new-room fix. The dwell should show whether RSSI noise moved the estimated position while the reporting cadence stayed fixed. Measure reports per second across devices when choosing the tracking period.
