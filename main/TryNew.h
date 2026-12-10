#pragma once
#include <cstdlib>
#include <memory>
#include <new>
#include <utility>

// With C++ exceptions off, ESP-IDF's libstdc++ implements new(std::nothrow) as the throwing
// operator new inside a try/catch, and the throw itself is wrapped to abort(). So on a full heap
// new(std::nothrow) aborts exactly like plain new. tryNew allocates with malloc, which really
// does return NULL, and constructs in place; the result frees with free().
struct FreeDelete {
    template <class T>
    void operator()(T *p) const {
        if (!p) return;
        p->~T();
        std::free(p);
    }
};

template <class T>
using FreeUnique = std::unique_ptr<T, FreeDelete>;

// nullptr if malloc fails. Anything T's constructor allocates with plain new can still abort.
template <class T, class... Args>
FreeUnique<T> tryNew(Args &&...args) {
    // The ESP-IDF heap only guarantees pointer alignment (4 bytes) from malloc.
    static_assert(alignof(T) <= sizeof(void *), "use heap_caps_aligned_alloc for this type");
    void *p = std::malloc(sizeof(T));
    if (!p) return FreeUnique<T>();
    return FreeUnique<T>(new (p) T(std::forward<Args>(args)...));
}
