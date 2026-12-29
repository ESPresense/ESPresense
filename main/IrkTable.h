#pragma once
// Identity resolving keys, in a fixed table.
//
// The BLE host task walks the keys for every random-address advert while the MQTT task adds
// the key of each new irk: config. A growing std::vector there could reallocate under the
// reader. Here the keys never move: a writer fills the next row, then publishes it by bumping
// the count, and a reader only looks at rows below the count it loaded. Keys are only added
// (a deleted irk: config keeps its key until restart, as before), and an add of a key already
// in the table is a no-op, so deleting and re-adding a config doesn't use a row.
//
// One writer at a time (the caller serializes adds); any number of readers.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

template <size_t N>
class IrkTable {
   public:
    static constexpr size_t kKeyBytes = 16;
    enum class Add : uint8_t { Added, Present, Full };

    // Yields uint8_t* (the 16-byte key), like the std::vector<uint8_t*> this replaced.
    class iterator {
       public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = uint8_t*;
        using difference_type = std::ptrdiff_t;
        using pointer = uint8_t**;
        using reference = uint8_t*;

        // n: the count begin() saw. end() is a sentinel equal to any iterator at or past it, so
        // a caller that calls end() twice (find_if(begin(), end()) then != end()) can't step
        // onto a key added in between.
        iterator(const IrkTable* t, size_t i, size_t n) : t_(t), i_(i), n_(n) {}
        uint8_t* operator*() const { return const_cast<uint8_t*>(t_->keys_[i_]); }
        iterator& operator++() {
            ++i_;
            return *this;
        }
        iterator operator++(int) {
            iterator old = *this;
            ++i_;
            return old;
        }
        bool operator==(const iterator& o) const { return atEnd() ? o.atEnd() : !o.atEnd() && i_ == o.i_; }
        bool operator!=(const iterator& o) const { return !(*this == o); }

       private:
        bool atEnd() const { return i_ >= n_; }
        const IrkTable* t_;
        size_t i_, n_;
    };

    // Visits the keys present when begin() is called; keys added later aren't visited.
    iterator begin() const { return iterator(this, 0, size()); }
    iterator end() const { return iterator(this, 0, 0); }
    size_t size() const { return n_.load(std::memory_order_acquire); }
    static constexpr size_t capacity() { return N; }

    Add add(const uint8_t* key) {
        size_t const n = n_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < n; ++i)
            if (std::memcmp(keys_[i], key, kKeyBytes) == 0) return Add::Present;
        if (n >= N) return Add::Full;
        std::memcpy(keys_[n], key, kKeyBytes);
        n_.store(n + 1, std::memory_order_release);
        return Add::Added;
    }

   private:
    uint8_t keys_[N][kKeyBytes] = {};
    std::atomic<size_t> n_{0};
};
