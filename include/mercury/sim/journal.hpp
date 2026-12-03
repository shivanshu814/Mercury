#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "mercury/digest.hpp"
#include "mercury/protocol.hpp"

namespace mercury::sim {

// Everything the exchange has published, addressable by sequence number (first = 1).
class Journal {
public:
    void reserve(std::size_t messages) {
        offsets_.reserve(messages + 1);
        bytes_.reserve(messages * 32);
    }

    template <WireMessage M>
    std::uint64_t append(const M& m) {
        const auto at = bytes_.size();
        bytes_.resize(at + kWireSize<M>);
        encode(m, bytes_.data() + at);
        offsets_.push_back(bytes_.size());
        return last_seq();
    }

    [[nodiscard]] std::uint64_t size() const noexcept { return offsets_.size() - 1; }
    [[nodiscard]] std::uint64_t last_seq() const noexcept { return size(); }
    [[nodiscard]] std::uint64_t end_seq() const noexcept { return size() + 1; }
    [[nodiscard]] bool contains(std::uint64_t seq) const noexcept { return seq >= 1 && seq <= size(); }

    [[nodiscard]] const std::byte* data(std::uint64_t seq) const noexcept {
        assert(contains(seq));
        return bytes_.data() + offsets_[seq - 1];
    }

    [[nodiscard]] std::uint16_t length(std::uint64_t seq) const noexcept {
        assert(contains(seq));
        return static_cast<std::uint16_t>(offsets_[seq] - offsets_[seq - 1]);
    }

    [[nodiscard]] std::size_t bytes() const noexcept { return bytes_.size(); }

    [[nodiscard]] std::uint64_t digest() const noexcept {
        Digest d;
        for (std::uint64_t s = 1; s <= size(); ++s) d.add(s, data(s), length(s));
        return d.value();
    }

private:
    std::vector<std::byte> bytes_;
    std::vector<std::uint64_t> offsets_{0};
};

}  // namespace mercury::sim
