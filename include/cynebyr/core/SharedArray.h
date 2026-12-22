#pragma once

// SharedArray<T>: a std::vector shared by its copies until one of them is changed (copy on write). For the large
// arrays an effect holds (vector fields, meshes): each instance has the effect of its own to modify, and copying
// it costs nothing.
//
// Any access that could write (data(), [], begin()... on a non-const array) first makes the array its own: read
// through a const reference. Pointers and iterators obtained that way are for immediate use: writing through them
// after the array was copied would change the copy too.
// As any container: one thread at a time on an array that is changed. Other copies are free of it.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace cynebyr {

template <class T>
class SharedArray {
public:
    using value_type = T;
    using size_type = std::size_t;
    using iterator = T*;
    using const_iterator = const T*;

    SharedArray() noexcept = default;
    SharedArray(std::vector<T> values) // NOLINT(google-explicit-constructor)
        : values_(values.empty() ? nullptr : std::make_shared<std::vector<T>>(std::move(values))) {}
    SharedArray(std::initializer_list<T> values) : SharedArray(std::vector<T>(values)) {}

    [[nodiscard]] std::size_t size() const noexcept { return values_ != nullptr ? values_->size() : 0; }
    [[nodiscard]] bool empty() const noexcept { return size() == 0; }
    [[nodiscard]] const T* data() const noexcept { return values_ != nullptr ? values_->data() : nullptr; }
    [[nodiscard]] const T& operator[](std::size_t i) const noexcept { return (*values_)[i]; }
    [[nodiscard]] const T* begin() const noexcept { return data(); }
    [[nodiscard]] const T* end() const noexcept { return data() + size(); }
    operator std::span<const T>() const noexcept { return {data(), size()}; } // NOLINT(google-explicit-constructor)

    [[nodiscard]] T* data() { return empty() ? nullptr : own().data(); }
    [[nodiscard]] T& operator[](std::size_t i) { return own()[i]; }
    [[nodiscard]] T* begin() { return data(); }
    [[nodiscard]] T* end() { return data() + size(); }
    void push_back(const T& value) { own().push_back(value); }
    void reserve(std::size_t count) { own().reserve(count); }
    void resize(std::size_t count) { own().resize(count); }
    void resize(std::size_t count, const T& value) { own().resize(count, value); }
    void assign(std::size_t count, const T& value) { *this = std::vector<T>(count, value); }
    template <class It>
        requires(!std::is_integral_v<It>)
    void assign(It first, It last) {
        *this = std::vector<T>(first, last);
    }
    void clear() noexcept { values_.reset(); }

    // The same memory (or both empty): equal without looking at the values.
    [[nodiscard]] bool sharesWith(const SharedArray& other) const noexcept { return values_ == other.values_; }
    [[nodiscard]] friend bool operator==(const SharedArray& a, const SharedArray& b) {
        return a.sharesWith(b) || std::equal(a.begin(), a.end(), b.begin(), b.end());
    }

private:
    std::vector<T>& own() {
        if (values_ == nullptr) {
            values_ = std::make_shared<std::vector<T>>();
        } else if (values_.use_count() != 1) {
            values_ = std::make_shared<std::vector<T>>(*values_);
        } else {
            std::atomic_thread_fence(std::memory_order_acquire); // what the last other copy read, it read before
        }
        return *values_;
    }

    std::shared_ptr<std::vector<T>> values_;
};

} // namespace cynebyr
