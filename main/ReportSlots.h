#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace ReportSlots {
inline unsigned slot(std::string_view id) {
    if (id.empty()) return 0;
    uint32_t hash = 5381;
    for (unsigned char byte : id) hash = 33 * hash + byte;
    return hash % 64;
}

struct Opportunity {
    int64_t start;
    int64_t end;
    bool regular;
};

// Select the latest crossed regular boundary in preference to intermediate ones.
// Negative grid origins occur on a boot-relative clock before its first full period.
inline Opportunity crossed(int64_t previous, int64_t now, int period, int divisions, int phase) {
    if (period <= 0 || now <= previous) return {};
    const int64_t base = now - (now % period) + phase;
    const int64_t regular = base > now ? base - period : base;
    if (regular > previous) return {regular - period, regular, true};
    const int d = std::clamp(divisions, 1, period);
    const int64_t elapsed = now - regular;
    const int64_t j = ((elapsed + 1) * d - 1) / period;
    const int64_t end = regular + j * period / d;
    if (j && end > previous) return {regular + (j - 1) * period / d, end, false};
    return {};
}

enum class Selection { Keep, Discard, Capture };

inline Selection select(Opportunity due, int64_t captured, bool reported,
                        bool waitingRegular, bool changedEnough) {
    if (!due.end || (waitingRegular && !due.regular)) return Selection::Keep;
    if (reported || captured < due.start || captured >= due.end) return Selection::Discard;
    return due.regular || changedEnough ? Selection::Capture : Selection::Discard;
}
}
