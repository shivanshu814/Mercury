#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace mercury {

// Order-sensitive 64-bit hash of a message stream: two streams match only if they carry the same
// messages with the same sequence numbers in the same order.
class Digest {
public:
    void add(std::uint64_t seq, const std::byte* p, std::size_t len) noexcept {
        h_ = mix(h_ ^ seq, kSeed ^ len);
        while (len >= 8) {
            std::uint64_t w;
            std::memcpy(&w, p, 8);
            h_ = mix(h_ ^ w, kPrime);
            p += 8;
            len -= 8;
        }
        if (len > 0) {
            std::uint64_t w = 0;
            std::memcpy(&w, p, len);
            h_ = mix(h_ ^ w, kPrime ^ len);
        }
    }

    [[nodiscard]] std::uint64_t value() const noexcept { return h_; }

private:
    __extension__ using u128 = unsigned __int128;

    static std::uint64_t mix(std::uint64_t a, std::uint64_t b) noexcept {
        const u128 r = static_cast<u128>(a ^ 0xA0761D6478BD642FULL) * (b ^ 0xE7037ED1A0B428DBULL);
        return static_cast<std::uint64_t>(r) ^ static_cast<std::uint64_t>(r >> 64);
    }

    static constexpr std::uint64_t kSeed = 0x8EBC6AF09C88C6E3ULL;
    static constexpr std::uint64_t kPrime = 0x589965CC75374CC3ULL;
    std::uint64_t h_ = kSeed;
};

}  // namespace mercury
