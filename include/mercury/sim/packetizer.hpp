#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "mercury/packet_writer.hpp"
#include "mercury/protocol.hpp"
#include "mercury/sim/journal.hpp"
#include "mercury/sim/rng.hpp"

namespace mercury::sim {

// Writes one packet starting at seq with up to max_messages messages from [seq, end). Returns its
// size; *next receives the first sequence number it did not include.
inline std::size_t write_packet(const Journal& j, std::uint32_t session, std::uint64_t seq,
                                std::uint64_t end, std::size_t max_messages, std::byte* out,
                                std::size_t capacity, std::uint64_t* next) {
    PacketWriter w(out, capacity);
    w.begin(session, seq);
    std::uint64_t s = seq;
    while (s < end && w.count() < max_messages && w.append_raw(j.data(s), j.length(s))) ++s;
    *next = s;
    return w.finish();
}

struct PacketizerConfig {
    std::uint32_t session = 1;
    std::size_t max_bytes = kMaxDatagram;
    std::size_t max_messages = 32;
    bool random_batches = true;
    std::uint64_t seed = 2;
};

class PacketStream {
public:
    struct Ref {
        std::uint64_t offset;
        std::uint32_t length;
        std::uint16_t count;
        std::uint64_t seq;
    };

    [[nodiscard]] std::size_t size() const noexcept { return refs_.size(); }
    [[nodiscard]] const Ref& ref(std::size_t i) const noexcept { return refs_[i]; }
    [[nodiscard]] std::span<const std::byte> operator[](std::size_t i) const noexcept {
        return {bytes_.data() + refs_[i].offset, refs_[i].length};
    }
    [[nodiscard]] std::size_t bytes() const noexcept { return bytes_.size(); }

private:
    friend PacketStream packetize(const Journal&, const PacketizerConfig&);
    std::vector<std::byte> bytes_;
    std::vector<Ref> refs_;
};

// A matching engine flushes a packet per event batch, so most packets are small and a few are full;
// random_batches draws each packet's message limit uniformly from [1, max_messages].
inline PacketStream packetize(const Journal& j, const PacketizerConfig& cfg) {
    PacketStream ps;
    Rng rng(cfg.seed);
    ps.bytes_.reserve(j.bytes() + (j.size() / std::max<std::size_t>(1, cfg.max_messages / 2) + 1) *
                                      sizeof(PacketHeader));
    std::vector<std::byte> scratch(cfg.max_bytes);
    std::uint64_t seq = 1;
    while (seq < j.end_seq()) {
        const std::size_t limit =
            cfg.random_batches ? 1 + static_cast<std::size_t>(rng.below(cfg.max_messages)) : cfg.max_messages;
        std::uint64_t next = seq;
        const auto len =
            write_packet(j, cfg.session, seq, j.end_seq(), limit, scratch.data(), scratch.size(), &next);
        const auto at = ps.bytes_.size();
        ps.bytes_.insert(ps.bytes_.end(), scratch.begin(), scratch.begin() + static_cast<std::ptrdiff_t>(len));
        ps.refs_.push_back({at, static_cast<std::uint32_t>(len), static_cast<std::uint16_t>(next - seq), seq});
        seq = next;
    }
    return ps;
}

}  // namespace mercury::sim
