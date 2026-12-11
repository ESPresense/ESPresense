#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#define MALLOC_CAP_INTERNAL (1 << 11)
#define MALLOC_CAP_8BIT (1 << 2)
inline size_t heap_caps_get_largest_free_block(uint32_t) { return 100000; }
// Through aligned_alloc, which the test's counting allocator wraps (and can make fail).
inline void *heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t) {
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
}
