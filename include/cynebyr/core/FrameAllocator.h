#pragma once

// Pre-allocated memory helpers for the zero-allocation hot loop:
//  * AlignedArray<T>  : fixed-capacity 64-byte aligned array (SoA streams, scratch buffers);
//  * FrameAllocator   : linear bump allocator reset once per frame.

#include "cynebyr/core/Types.h"

#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

namespace cynebyr {

inline constexpr std::size_t kSimdAlignment = 64;

[[nodiscard]] inline void* alignedAlloc(std::size_t bytes, std::size_t alignment = kSimdAlignment) {
    if (bytes == 0) {
        bytes = alignment;
    }
    return ::operator new(bytes, std::align_val_t{alignment});
}
inline void alignedFree(void* p, std::size_t alignment = kSimdAlignment) noexcept {
    if (p != nullptr) {
        ::operator delete(p, std::align_val_t{alignment});
    }
}

[[nodiscard]] constexpr std::size_t alignUp(std::size_t v, std::size_t a) noexcept { return (v + a - 1) / a * a; }

template <class T>
class AlignedArray {
    static_assert(std::is_trivially_copyable_v<T>, "AlignedArray holds trivially copyable POD only");

public:
    AlignedArray() noexcept = default;
    explicit AlignedArray(std::size_t count) { resize(count); }
    ~AlignedArray() { alignedFree(data_); }

    AlignedArray(const AlignedArray& o) {
        resize(o.size_);
        if (size_ != 0) {
            std::memcpy(data_, o.data_, size_ * sizeof(T));
        }
    }
    AlignedArray& operator=(const AlignedArray& o) {
        if (this != &o) {
            resize(o.size_);
            if (size_ != 0) {
                std::memcpy(data_, o.data_, size_ * sizeof(T));
            }
        }
        return *this;
    }
    AlignedArray(AlignedArray&& o) noexcept
        : data_(std::exchange(o.data_, nullptr)), size_(std::exchange(o.size_, 0)), capacity_(std::exchange(o.capacity_, 0)) {}
    AlignedArray& operator=(AlignedArray&& o) noexcept {
        if (this != &o) {
            alignedFree(data_);
            data_ = std::exchange(o.data_, nullptr);
            size_ = std::exchange(o.size_, 0);
            capacity_ = std::exchange(o.capacity_, 0);
        }
        return *this;
    }

    // (Re)allocates and zero-fills. Never call from a hot loop.
    void resize(std::size_t count) {
        alignedFree(data_);
        data_ = nullptr;
        size_ = 0;
        capacity_ = 0;
        reuse(count);
        if (count != 0) {
            std::memset(static_cast<void*>(data_), 0, count * sizeof(T));
        }
    }
    // The same without filling, in the memory it already has when that is enough: the elements hold anything.
    void reuse(std::size_t count) {
        if (count > capacity_) {
            alignedFree(data_);
            data_ = nullptr; // (alignedAlloc may throw)
            size_ = 0;
            capacity_ = 0;
            data_ = static_cast<T*>(alignedAlloc(alignUp(count * sizeof(T), kSimdAlignment)));
            capacity_ = count;
        }
        size_ = count;
    }
    [[nodiscard]] std::size_t memoryBytes() const noexcept { return capacity_ * sizeof(T); }
    void fill(const T& value) noexcept {
        for (std::size_t i = 0; i < size_; ++i) {
            data_[i] = value;
        }
    }

    [[nodiscard]] T* data() noexcept { return data_; }
    [[nodiscard]] const T* data() const noexcept { return data_; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] T& operator[](std::size_t i) noexcept { return data_[i]; }
    [[nodiscard]] const T& operator[](std::size_t i) const noexcept { return data_[i]; }
    [[nodiscard]] T* begin() noexcept { return data_; }
    [[nodiscard]] T* end() noexcept { return data_ + size_; }
    [[nodiscard]] const T* begin() const noexcept { return data_; }
    [[nodiscard]] const T* end() const noexcept { return data_ + size_; }

private:
    T* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t capacity_ = 0;
};

// Linear per-frame arena. allocate() never touches the heap after construction.
class FrameAllocator {
public:
    explicit FrameAllocator(std::size_t capacityBytes = 0) { reserve(capacityBytes); }
    ~FrameAllocator() { alignedFree(base_); }
    FrameAllocator(const FrameAllocator&) = delete;
    FrameAllocator& operator=(const FrameAllocator&) = delete;

    void reserve(std::size_t capacityBytes) {
        alignedFree(base_);
        base_ = nullptr;
        capacity_ = alignUp(capacityBytes, kSimdAlignment);
        used_ = 0;
        highWater_ = 0;
        if (capacity_ != 0) {
            base_ = static_cast<std::byte*>(alignedAlloc(capacity_));
        }
    }

    // Returns nullptr when the arena is exhausted (callers must degrade gracefully).
    [[nodiscard]] void* allocate(std::size_t bytes, std::size_t alignment = kSimdAlignment) noexcept {
        const std::size_t offset = alignUp(used_, alignment);
        if (offset + bytes > capacity_) {
            ++failedAllocations_;
            return nullptr;
        }
        used_ = offset + bytes;
        highWater_ = used_ > highWater_ ? used_ : highWater_;
        return base_ + offset;
    }
    template <class T>
    [[nodiscard]] T* allocateArray(std::size_t count) noexcept {
        static_assert(std::is_trivially_default_constructible_v<T>);
        return static_cast<T*>(allocate(count * sizeof(T), alignof(T) > kSimdAlignment ? alignof(T) : kSimdAlignment));
    }

    void reset() noexcept { used_ = 0; }
    [[nodiscard]] std::size_t used() const noexcept { return used_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::size_t highWater() const noexcept { return highWater_; }
    [[nodiscard]] cysokl::u64 failedAllocations() const noexcept { return failedAllocations_; }

private:
    std::byte* base_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t used_ = 0;
    std::size_t highWater_ = 0;
    cysokl::u64 failedAllocations_ = 0;
};

} // namespace cynebyr
