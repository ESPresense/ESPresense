#pragma once
// Counts adverts or fingerprints the BLE path had to skip, and logs the count at most once per
// interval. The advert path can't throw or abort, so a failure there is skipped and counted
// instead; the limit keeps a 40-adverts-a-second flood of the same failure out of the log.
#include <atomic>
#include <cstdint>

#include "Logger.h"
#include "util.h"

class DropCounter {
   public:
    explicit constexpr DropCounter(const char *what, uint32_t intervalMs = 10000) : what(what), intervalMs(intervalMs) {}

    // Count one drop; log if the last line was at least intervalMs ago. Log.printf formats on
    // the stack, so this allocates nothing either.
    void hit() { hit(millis()); }

    void hit(unsigned long now) {
        uint32_t t = ++total;
        ++pending;
        unsigned long last = lastLogMs.load(std::memory_order_relaxed);
        if (t != 1 && now - last < intervalMs) return;
        if (!lastLogMs.compare_exchange_strong(last, now, std::memory_order_relaxed)) return;  // another task logged it
        Log.printf("Drop   | %s: %u (%u total)\n", what, (unsigned)pending.exchange(0), (unsigned)t);
    }

    uint32_t count() const { return total.load(std::memory_order_relaxed); }

   private:
    const char *what;
    uint32_t intervalMs;
    std::atomic<uint32_t> total{0}, pending{0};
    std::atomic<unsigned long> lastLogMs{0};
};
