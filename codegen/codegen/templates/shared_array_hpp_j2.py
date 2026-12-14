TEMPLATE = """
#pragma once
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <new>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace {{schema.namespace}}
{
    /// @brief An immutable, reference-counted array of numbers, one pointer
    /// wide: copying it (or the object holding it) shares the elements, so
    /// a table many objects use, or one an extension keeps after its view
    /// closes, lives once in memory. Its elements never change: an update
    /// stores a new array, and every copy of the old one still sees the old
    /// values. Copies may be made and dropped on any thread. For list
    /// fields with shared_array=True.
    template <class T>
    class SharedArray
    {
        static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>, "SharedArray holds plain numbers");

    public:
        using value_type = T;
        using size_type = std::size_t;
        using difference_type = std::ptrdiff_t;
        using reference = const T &;
        using const_reference = const T &;
        using pointer = const T *;
        using const_pointer = const T *;
        using iterator = const T *;
        using const_iterator = const T *;
        using reverse_iterator = std::reverse_iterator<const_iterator>;
        using const_reverse_iterator = std::reverse_iterator<const_iterator>;

        SharedArray() noexcept = default;
        SharedArray(std::initializer_list<T> values) : SharedArray(values.begin(), values.end()) {}
        template <std::input_iterator It>
        SharedArray(It first, It last)
        {
            const std::vector<T> values(first, last);
            make(values.data(), values.size());
        }
        SharedArray(std::span<const T> values) { make(values.data(), values.size()); }
        SharedArray(const std::vector<T> &values) { make(values.data(), values.size()); }
        SharedArray(const SharedArray &other) noexcept : block_(other.block_) { retain(); }
        SharedArray(SharedArray &&other) noexcept : block_(std::exchange(other.block_, nullptr)) {}
        ~SharedArray() { release(); }

        SharedArray &operator=(const SharedArray &other) noexcept
        {
            if (block_ != other.block_)
            {
                other.retain();
                release();
                block_ = other.block_;
            }
            return *this;
        }
        SharedArray &operator=(SharedArray &&other) noexcept
        {
            if (this != &other)
            {
                release();
                block_ = std::exchange(other.block_, nullptr);
            }
            return *this;
        }
        SharedArray &operator=(const std::vector<T> &values) { return *this = SharedArray(values); }
        SharedArray &operator=(std::initializer_list<T> values) { return *this = SharedArray(values); }

        std::vector<T> to_vector() const { return std::vector<T>(begin(), end()); }
        operator std::span<const T>() const noexcept { return {data(), size()}; }

        size_type size() const noexcept { return block_ ? block_->size : 0; }
        bool empty() const noexcept { return size() == 0; }
        static constexpr size_type max_size() noexcept { return std::numeric_limits<uint32_t>::max(); }

        const T *data() const noexcept { return block_ ? elements(block_) : nullptr; }
        const_iterator begin() const noexcept { return data(); }
        const_iterator end() const noexcept { return data() + size(); }
        const_iterator cbegin() const noexcept { return begin(); }
        const_iterator cend() const noexcept { return end(); }
        const_reverse_iterator rbegin() const noexcept { return const_reverse_iterator(end()); }
        const_reverse_iterator rend() const noexcept { return const_reverse_iterator(begin()); }
        const T &operator[](size_type i) const noexcept { return data()[i]; }
        const T &front() const noexcept { return data()[0]; }
        const T &back() const noexcept { return data()[size() - 1]; }

        /// @brief Whether `other` shares these very elements (not just equal ones).
        bool shares(const SharedArray &other) const noexcept { return block_ == other.block_; }
        /// @brief How many SharedArrays share these elements; 0 when empty.
        size_t use_count() const noexcept { return block_ ? block_->refs.load(std::memory_order_relaxed) : 0; }

        friend bool operator==(const SharedArray &a, const SharedArray &b) noexcept
        {
            return a.block_ == b.block_ || std::equal(a.begin(), a.end(), b.begin(), b.end());
        }
        friend bool operator==(const SharedArray &a, const std::vector<T> &b) noexcept { return std::equal(a.begin(), a.end(), b.begin(), b.end()); }

    private:
        struct Block
        {
            std::atomic<uint32_t> refs;
            uint32_t size;
        };
        static constexpr size_t kAlign = alignof(Block) > alignof(T) ? alignof(Block) : alignof(T);
        static constexpr size_t kOffset = (sizeof(Block) + alignof(T) - 1) / alignof(T) * alignof(T);

        static T *elements(Block *block) noexcept { return reinterpret_cast<T *>(reinterpret_cast<std::byte *>(block) + kOffset); }

        void make(const T *values, size_t n)
        {
            if (n == 0)
                return;
            if (n > max_size())
                throw std::length_error("SharedArray: too many elements");
            void *memory = ::operator new(kOffset + n * sizeof(T), std::align_val_t{kAlign});
            block_ = ::new (memory) Block{1, static_cast<uint32_t>(n)};
            std::copy_n(values, n, elements(block_));
        }

        void retain() const noexcept
        {
            if (block_)
                block_->refs.fetch_add(1, std::memory_order_relaxed);
        }

        void release() noexcept
        {
            if (block_ && block_->refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
            {
                block_->~Block();
                ::operator delete(static_cast<void *>(block_), std::align_val_t{kAlign});
            }
            block_ = nullptr;
        }

        Block *block_ = nullptr;
    };
}
"""
