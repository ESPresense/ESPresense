# Memory: things already tried

Heap ideas that have been tried and dropped. Read this before proposing a memory change, and
don't re-propose one listed here unless you have new evidence (say what changed).

## Smaller WiFi dynamic RX/TX buffer counts: no gain (PR #2708, closed 2026-12)

**Tried:** `CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM` 16 → 10, `DYNAMIC_TX_BUFFER_NUM` 16 → 8,
`CONFIG_LWIP_TCP_OOSEQ_MAX_PBUFS` 4 → 2. Goal: shrink the short-lived heap dips during traffic
bursts so the classic ESP32 fingerprint cap could go up.

**Why it doesn't help:**
- These counts are caps, not allocations. Idle heap is the same, so no fingerprints are freed.
  The 4 h HIL soak (#2165 vs nightly #2156) showed no change on any chip beyond noise.
- The cap is rarely reached. TCP_WND = SND_BUF = 5760 (4 × MSS) already limits each socket to
  about 4 frames in flight. OTA holds about 5 buffers. The MQTT retained burst is small frames.
  So "16 × 1.6 KB" is a theoretical worst case, not the real dip.
- The bigger transients are elsewhere: lwIP send buffers (up to 5.7 KB per open TCP socket) and
  mbedTLS (about 17 KB contiguous per TLS session).
- Lowering the counts adds risk: when the RX pool is full, ACKs are dropped and TCP waits for a
  retransmit timeout (1.5 s, 4.5 s, 10.5 s; the third is past the 10 s MQTT timeout).

**Also ruled out in the same analysis:**
- Static TX buffers: 1.6 KB each, allocated at boot and never freed.
- `OOSEQ_MAX_PBUFS=0`: means unlimited, not none.
- `ESP_WIFI_RX_BA_WIN`: does nothing while AMPDU RX is off.

**Untested:** static RX 6 → 4 (saves 3.2 KB fixed, allowed with AMPDU off). It shrinks the
hardware RX ring, so it would need its own soak.

**Before trying a burst-heap fix again:** measure the dip first. HIL samples heap once a
minute and can't see bursts. Add `esp_get_minimum_free_heap_size()` to `/json/tele`, then
compare soaks.
