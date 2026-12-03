#pragma once

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "mercury/config.hpp"

namespace mercury {

// Open addressing with linear probing and backward-shift deletion (no tombstones), keyed by a
// non-zero 64-bit id. Fibonacci hashing spreads the mostly sequential ids an exchange assigns.
template <class V>
class OrderMap {
public:
    explicit OrderMap(std::size_t expected = 1024) { rehash(std::bit_ceil(std::max<std::size_t>(16, expected * 2))); }

    [[nodiscard]] MERCURY_ALWAYS_INLINE V* find(std::uint64_t key) noexcept {
        assert(key != 0);
        for (std::size_t i = slot(key);; i = (i + 1) & mask_) {
            Entry& e = entries_[i];
            if (e.key == key) return &e.value;
            if (e.key == 0) return nullptr;
        }
    }

    // Returns false if the key is already present.
    bool insert(std::uint64_t key, const V& value) {
        assert(key != 0);
        if ((size_ + 1) * 2 > entries_.size()) rehash(entries_.size() * 2);
        for (std::size_t i = slot(key);; i = (i + 1) & mask_) {
            Entry& e = entries_[i];
            if (e.key == key) return false;
            if (e.key == 0) {
                e = {key, value};
                ++size_;
                return true;
            }
        }
    }

    bool erase(std::uint64_t key) noexcept {
        std::size_t i = slot(key);
        for (;; i = (i + 1) & mask_) {
            if (entries_[i].key == key) break;
            if (entries_[i].key == 0) return false;
        }
        // Pull later entries of the probe run back so lookups never need tombstones.
        for (std::size_t j = (i + 1) & mask_;; j = (j + 1) & mask_) {
            Entry& e = entries_[j];
            if (e.key == 0) break;
            const std::size_t home = slot(e.key);
            if (((j - home) & mask_) >= ((j - i) & mask_)) {
                entries_[i] = e;
                i = j;
            }
        }
        entries_[i].key = 0;
        --size_;
        return true;
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return entries_.size(); }

    template <class Fn>
    void for_each(Fn&& fn) const {
        for (const auto& e : entries_)
            if (e.key != 0) fn(e.key, e.value);
    }

private:
    struct Entry {
        std::uint64_t key = 0;
        V value{};
    };

    [[nodiscard]] MERCURY_ALWAYS_INLINE std::size_t slot(std::uint64_t key) const noexcept {
        return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ULL) >> shift_);
    }

    void rehash(std::size_t capacity) {
        std::vector<Entry> old = std::move(entries_);
        entries_.assign(capacity, Entry{});
        mask_ = capacity - 1;
        shift_ = static_cast<unsigned>(64 - std::countr_zero(capacity));
        size_ = 0;
        for (const auto& e : old)
            if (e.key != 0) insert(e.key, e.value);
    }

    std::vector<Entry> entries_;
    std::size_t mask_ = 0;
    unsigned shift_ = 64;
    std::size_t size_ = 0;
};

}  // namespace mercury
