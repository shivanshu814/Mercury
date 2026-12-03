#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace mercury::bench {

template <class T>
inline void keep(const T& v) {
    asm volatile("" : : "r,m"(v) : "memory");
}

// Log-linear histogram: 32 buckets per power of two, so a reported percentile is at most ~3% high.
class Histogram {
public:
    void record(std::uint64_t v) noexcept {
        ++counts_[index(v)];
        ++total_;
        max_ = std::max(max_, v);
    }

    std::uint64_t percentile(double q) const noexcept {
        if (total_ == 0) return 0;
        const auto target = static_cast<std::uint64_t>(std::ceil(q * static_cast<double>(total_)));
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < kBuckets; ++i) {
            seen += counts_[i];
            if (seen >= target) return std::min(upper(i), max_);
        }
        return max_;
    }

    std::uint64_t max() const noexcept { return max_; }
    std::uint64_t count() const noexcept { return total_; }

private:
    static constexpr unsigned kSubBits = 5;
    static constexpr std::size_t kSub = std::size_t{1} << kSubBits;
    static constexpr std::size_t kBuckets = 2 * kSub + (64 - kSubBits - 1) * kSub;

    static constexpr std::size_t index(std::uint64_t v) noexcept {
        if (v < 2 * kSub) return static_cast<std::size_t>(v);
        const unsigned e = static_cast<unsigned>(std::bit_width(v)) - (kSubBits + 1);
        return 2 * kSub + (e - 1) * kSub + static_cast<std::size_t>((v >> e) - kSub);
    }

    static constexpr std::uint64_t upper(std::size_t i) noexcept {
        if (i < 2 * kSub) return i;
        const std::size_t j = i - 2 * kSub;
        const auto e = static_cast<unsigned>(j / kSub + 1);
        const std::uint64_t m = j % kSub + kSub;
        return ((m + 1) << e) - 1;
    }

    std::array<std::uint64_t, kBuckets> counts_{};
    std::uint64_t total_ = 0;
    std::uint64_t max_ = 0;
};

inline double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

inline std::string fmt(double v, int decimals = 1) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", decimals, v);
    return buf;
}

}  // namespace mercury::bench
