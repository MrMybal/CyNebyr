#pragma once

// Replaces the global operator new / delete of the test executable that includes it (once): counts the
// allocations (zero in the hot loops) and tells when a given block is released.

// GCC sees free() on what it takes for a built-in new (-Wmismatched-new-delete), a false positive.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <new>

namespace cyntest {
inline std::atomic<bool> gCountAllocs{false};
inline std::atomic<std::uint64_t> gAllocs{0};
inline std::atomic<std::uint64_t> gAllocBytes{0};
inline std::atomic<const void*> gWatched{nullptr}; // a block whose release is recorded
inline std::atomic<bool> gWatchedReleased{false};

inline void noteAlloc(std::size_t bytes) noexcept {
    if (gCountAllocs.load(std::memory_order_relaxed)) {
        gAllocs.fetch_add(1, std::memory_order_relaxed);
        gAllocBytes.fetch_add(bytes, std::memory_order_relaxed);
    }
}
// Counts while it lives (nothing is counted otherwise).
class AllocCount {
public:
    AllocCount() noexcept : before_(gAllocs.load()) { gCountAllocs = true; }
    ~AllocCount() { gCountAllocs = false; }
    AllocCount(const AllocCount&) = delete;
    AllocCount& operator=(const AllocCount&) = delete;
    [[nodiscard]] std::uint64_t count() const noexcept { return gAllocs.load() - before_; }

private:
    std::uint64_t before_;
};
inline void noteRelease(const void* p) noexcept {
    if (p != nullptr && p == gWatched.load(std::memory_order_relaxed)) {
        gWatchedReleased.store(true, std::memory_order_relaxed);
    }
}
} // namespace cyntest

void* operator new(std::size_t n) {
    cyntest::noteAlloc(n);
    if (void* p = std::malloc(n == 0 ? 1 : n)) {
        return p;
    }
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return operator new(n); }
// Those of the standard library call the one above, those of the address sanitizer do not.
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    cyntest::noteAlloc(n);
    return std::malloc(n == 0 ? 1 : n);
}
void* operator new[](std::size_t n, const std::nothrow_t& t) noexcept { return operator new(n, t); }
void* operator new(std::size_t n, std::align_val_t a) {
    cyntest::noteAlloc(n);
    const std::size_t al = static_cast<std::size_t>(a);
#if defined(_MSC_VER)
    if (void* p = _aligned_malloc(n == 0 ? al : n, al)) {
        return p;
    }
#else
    if (void* p = std::aligned_alloc(al, (n + al - 1) / al * al)) {
        return p;
    }
#endif
    throw std::bad_alloc();
}
void* operator new[](std::size_t n, std::align_val_t a) { return operator new(n, a); }
void operator delete(void* p) noexcept {
    cyntest::noteRelease(p);
    std::free(p);
}
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { operator delete(p); }
void operator delete(void* p, std::align_val_t) noexcept {
    cyntest::noteRelease(p);
#if defined(_MSC_VER)
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete[](void* p, std::align_val_t a) noexcept { operator delete(p, a); }
void operator delete(void* p, std::size_t, std::align_val_t a) noexcept { operator delete(p, a); }
void operator delete[](void* p, std::size_t, std::align_val_t a) noexcept { operator delete(p, a); }
