#pragma once
// The Home Assistant discovery topics this node announced since connecting, as 32-bit hashes
// in a fixed array, for the stale-discovery prune (Mqtt::PruneStaleDiscovery).
//
// The prune only asks "did we just announce this topic?", so a hash answers it: 4 bytes per
// entity instead of a std::set node and a std::string each, held right when every retained
// device config arrives. A collision can only keep one stale topic alive until the next
// prune; it can't delete a live one unless that topic's own hash is also erased.
//
// Past N topics it stops tracking and complete() turns false; the caller then skips the prune
// rather than delete a config it announced but couldn't record.
#include <cstddef>
#include <cstdint>
#include <string_view>

template <size_t N>
class TopicHashSet {
   public:
    // FNV-1a.
    static uint32_t hash(std::string_view s) {
        uint32_t h = 2166136261u;
        for (unsigned char c : s) {
            h ^= c;
            h *= 16777619u;
        }
        return h;
    }

    void insert(std::string_view topic) {
        uint32_t const h = hash(topic);
        if (indexOf(h) != npos) return;
        if (n_ >= N) {
            overflow_ = true;
            return;
        }
        h_[n_++] = h;
    }

    void erase(std::string_view topic) {
        size_t const i = indexOf(hash(topic));
        if (i == npos) return;
        h_[i] = h_[--n_];
    }

    bool contains(std::string_view topic) const { return indexOf(hash(topic)) != npos; }
    bool complete() const { return !overflow_; }
    size_t size() const { return n_; }
    static constexpr size_t capacity() { return N; }

    void clear() {
        n_ = 0;
        overflow_ = false;
    }

   private:
    static constexpr size_t npos = static_cast<size_t>(-1);
    size_t indexOf(uint32_t h) const {
        for (size_t i = 0; i < n_; ++i)
            if (h_[i] == h) return i;
        return npos;
    }

    uint32_t h_[N] = {};
    size_t n_ = 0;
    bool overflow_ = false;
};
