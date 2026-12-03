#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "mercury/digest.hpp"
#include "mercury/packet_writer.hpp"
#include "mercury/sequencer.hpp"
#include "mercury/sim/impairment.hpp"
#include "mercury/sim/journal.hpp"
#include "mercury/sim/packetizer.hpp"
#include "mercury/sim/rng.hpp"

namespace mercury::sim {

struct RecoveryModel {
    std::uint64_t latency_ns = 30'000;
    double drop_request = 0.0;
    std::uint64_t retained_from = 1;
    bool connected = true;
    std::uint64_t seed = 11;
};

// The TCP recovery server, in process: answers after latency_ns of simulated time, can lose
// requests, and reports anything before retained_from as unavailable.
class MemoryRecovery {
public:
    MemoryRecovery(const Journal& j, std::uint32_t session, const RecoveryModel& m)
        : journal_(j), session_(session), model_(m), rng_(m.seed) {}

    bool request(std::uint64_t seq, std::uint32_t count) {
        ++requests_;
        if (!model_.connected) return false;
        if (rng_.chance(model_.drop_request)) return true;
        pending_.push_back({now_ + model_.latency_ns, seq, count});
        return true;
    }

    void set_now(std::uint64_t now_ns) noexcept { now_ = now_ns; }

    template <class Deliver>
    void pump(std::uint64_t now_ns, Deliver&& deliver) {
        now_ = now_ns;
        if (pending_.empty()) return;
        std::vector<Pending> due;
        std::erase_if(pending_, [&](const Pending& p) {
            if (p.due > now_ns) return false;
            due.push_back(p);
            return true;
        });
        for (const auto& p : due) serve(p.seq, p.seq + p.count, deliver);
    }

    [[nodiscard]] std::uint64_t requests() const noexcept { return requests_; }

private:
    struct Pending {
        std::uint64_t due;
        std::uint64_t seq;
        std::uint32_t count;
    };

    template <class Deliver>
    void serve(std::uint64_t lo, std::uint64_t hi, Deliver& deliver) {
        std::array<std::byte, kMaxDatagram> buf{};
        auto unavailable = [&](std::uint64_t a, std::uint64_t b) {
            while (a < b) {
                const auto n = static_cast<std::uint16_t>(std::min<std::uint64_t>(b - a, kEndOfSession - 1));
                deliver(std::span<const std::byte>(buf.data(), write_unavailable(buf.data(), session_, a, n)));
                a += n;
            }
        };
        const std::uint64_t kept = std::clamp(model_.retained_from, lo, hi);
        unavailable(lo, kept);
        const std::uint64_t end = std::min(hi, journal_.end_seq());
        for (std::uint64_t s = kept; s < end;) {
            std::uint64_t next = s;
            const auto len = write_packet(journal_, session_, s, end, kEndOfSession - 1, buf.data(), buf.size(), &next);
            deliver(std::span<const std::byte>(buf.data(), len));
            s = next;
        }
        unavailable(std::max(kept, end), hi);
    }

    const Journal& journal_;
    std::uint32_t session_;
    RecoveryModel model_;
    Rng rng_;
    std::vector<Pending> pending_;
    std::uint64_t now_ = 0;
    std::uint64_t requests_ = 0;
};

struct ArrivalModel {
    std::uint64_t interval_ns = 2'000;
    double burst_start = 0.0;
    std::uint32_t burst_packets = 1024;
    std::uint64_t burst_interval_ns = 50;
    std::uint64_t seed = 13;
};

struct ReplayConfig {
    std::uint32_t session = 1;
    Impairment impairment;
    ArrivalModel arrival;
    RecoveryModel recovery;
    SequencerConfig sequencer;
    std::uint64_t drain_step_ns = 100'000;
    std::uint64_t drain_limit_ns = 60'000'000'000;
};

struct ReplayResult {
    SequencerStats sequencer;
    ImpairmentStats impairment;
    std::uint64_t recovery_requests = 0;
    std::uint64_t sim_ns = 0;
    bool complete = false;
};

class DigestSink {
public:
    void on_message(std::uint64_t seq, const std::byte* p, std::uint16_t len) noexcept {
        digest_.add(seq, p, len);
        ++messages_;
    }
    void on_loss(std::uint64_t lo, std::uint64_t hi) { losses_.emplace_back(lo, hi); }

    [[nodiscard]] std::uint64_t digest() const noexcept { return digest_.value(); }
    [[nodiscard]] std::uint64_t messages() const noexcept { return messages_; }
    [[nodiscard]] const std::vector<std::pair<std::uint64_t, std::uint64_t>>& losses() const noexcept {
        return losses_;
    }

private:
    Digest digest_;
    std::uint64_t messages_ = 0;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> losses_;
};

// Digest of the journal with the given [lo, hi) ranges removed: what a handler that reported
// exactly those losses must have delivered.
inline std::uint64_t expected_digest(const Journal& j,
                                     const std::vector<std::pair<std::uint64_t, std::uint64_t>>& losses) {
    Digest d;
    std::size_t k = 0;
    for (std::uint64_t s = 1; s <= j.size(); ++s) {
        while (k < losses.size() && losses[k].second <= s) ++k;
        if (k < losses.size() && s >= losses[k].first) continue;
        d.add(s, j.data(s), j.length(s));
    }
    return d.value();
}

// Drives a Sequencer through an impaired copy of the stream on a simulated clock, so runs are
// deterministic and independent of the host's speed.
template <SequencerSink Sink>
ReplayResult replay(const Journal& j, const PacketStream& ps, const ReplayConfig& cfg, Sink& sink) {
    MemoryRecovery recovery(j, cfg.session, cfg.recovery);
    SequencerConfig scfg = cfg.sequencer;
    scfg.session = cfg.session;
    Sequencer<Sink, MemoryRecovery> seq(scfg, sink, recovery);
    Impairer impairer(cfg.impairment);
    Rng arrival(cfg.arrival.seed);

    std::uint64_t now = 0;
    std::uint32_t burst_left = 0;

    auto from_recovery = [&](std::span<const std::byte> pkt) {
        seq.on_packet(pkt.data(), pkt.size(), now, Source::Recovery);
    };
    auto tick = [&](std::uint64_t dt) {
        now += dt;
        recovery.pump(now, from_recovery);
        seq.poll(now);
    };
    auto live = [&](std::size_t i) {
        if (burst_left == 0 && arrival.chance(cfg.arrival.burst_start)) burst_left = cfg.arrival.burst_packets;
        const std::uint64_t dt = burst_left > 0 ? cfg.arrival.burst_interval_ns : cfg.arrival.interval_ns;
        if (burst_left > 0) --burst_left;
        now += dt;
        recovery.pump(now, from_recovery);
        const auto pkt = ps[i];
        seq.on_packet(pkt.data(), pkt.size(), now);
        seq.poll(now);
    };

    for (std::size_t i = 0; i < ps.size(); ++i) impairer.push(i, live);
    impairer.flush(live);

    std::array<std::byte, sizeof(PacketHeader)> eos{};
    write_end_of_session(eos.data(), cfg.session, j.end_seq());
    seq.on_packet(eos.data(), eos.size(), now);

    const std::uint64_t deadline = now + cfg.drain_limit_ns;
    while (!seq.done() && now < deadline) tick(cfg.drain_step_ns);

    return {seq.stats(), impairer.stats(), recovery.requests(), now, seq.done()};
}

}  // namespace mercury::sim
