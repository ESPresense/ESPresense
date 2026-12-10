# Device reporting time slots

Nodes that hear the same BLE device should have regular opportunities to report it at the same time. Different devices should be spread across the reporting period so a node can send their observations without one large MQTT burst.

## Regular reports

* Use a repeating UTC schedule. Every node with the same reporting period and resolved device ID derives the same phase. Boot time, receiver identity, discovery order and the actual time of the previous publish do not affect that phase.
* At each regular slot, a node with a new observation can report the device once. A node that heard nothing new can stay silent. A sighting may be reported immediately on discovery. Subsequent regular reports follow the device's phase.
* Processing a slot consumes it, including when the clock is exactly on the boundary. A late pass through the reporting loop may send once. It must advance to a future slot without replaying missed opportunities. After a clock correction, ID change or period change, recalculate eligibility on the applicable grid.
* A zero reporting period disables slot throttling. For positive periods, slot alignment requires a synchronized clock. A node awaiting clock sync may continue best-effort reporting and must join the shared grid once its clock is valid.

## Early reports

A node may send a fresh observation before the next regular slot when its local estimated range changes enough to meet the configured threshold. This is a hint from one receiver. A person can walk toward one node while remaining at nearly constant range from another.

* An early report uses an intermediate opportunity on the same device's grid. The configured limit bounds how often the node can report early. Even when RSSI fluctuates on every advert, each intermediate opportunity permits at most one report per node and device.
* An early report leaves the next regular boundary in place. If the node hears another advert before that boundary, the regular report is still due. Disabling early reporting leaves the regular schedule intact.
* A scheduling boundary describes when a report is due. A receiver may hear its last advert earlier, its RSSI filter may include older adverts, and MQTT delivery may be later. Consumers that group observations need the scheduled UTC boundary, regular or early designation, and the actual capture times supporting the estimate (first and last for a filtered value). A retry retains the original times.

## Acceptance examples

Consider a device whose regular slot falls at 1.200 s and repeats every five seconds. In this example, 3.700 s is an enabled intermediate opportunity.

| Event | Expected firmware behavior |
| --- | --- |
| Two nodes boot at different times and resolve the same ID through different preliminary fingerprints. | With matching settings and synchronized clocks, both have regular slots at 1.200, 6.200 and 11.200 s. |
| A emits a regular report exactly at 1.200 s and hears the next advert at 1.220 s. Early reporting is disabled. | The next regular report is due at 6.200 s. |
| Only A crosses the early threshold. It reports at 3.700 s. Both A and B hear the device again before 6.200 s. | B can stay silent at 3.700 s. Both nodes remain eligible for the 6.200 s regular slot. |
| A stationary device's estimated range fluctuates several times around one early opportunity. | A node emits at most one report for that opportunity. |
| A node misses two regular boundaries and resumes mid-period. | It may publish its pending observation once, then returns to the device's phase. |
