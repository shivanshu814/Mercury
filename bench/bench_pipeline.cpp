// Sequencer + book throughput, and recovery correctness, on a simulated clock (no sockets).
#include <cstdint>
#include <cstdio>
#include <vector>

#include "common.hpp"
#include "mercury/clock.hpp"
#include "mercury/feed_handler.hpp"
#include "mercury/order_book.hpp"
#include "mercury/sequencer.hpp"
#include "mercury/sim/generator.hpp"
#include "mercury/sim/packetizer.hpp"
#include "mercury/sim/replay.hpp"

namespace {

using namespace mercury;

struct NoRecovery {
    bool request(std::uint64_t, std::uint32_t) { return true; }
};

struct NullSink {
    std::uint64_t x = 0;
    void on_message(std::uint64_t seq, const std::byte* p, std::uint16_t) { x += seq ^ static_cast<std::uint8_t>(p[2]); }
    void on_loss(std::uint64_t, std::uint64_t) {}
};

template <class Sink, class Make>
void hot_path(const char* name, const sim::Journal& j, const sim::PacketStream& ps, Make make) {
    std::vector<double> rates;
    bench::Histogram h;
    for (int r = 0; r < 5; ++r) {
        auto [sink, keepalive] = make();
        NoRecovery rec;
        Sequencer<Sink, NoRecovery> seq({}, *sink, rec);
        const auto t0 = now_ns();
        for (std::size_t i = 0; i < ps.size(); ++i) seq.on_packet(ps[i].data(), ps[i].size(), 0);
        rates.push_back(static_cast<double>(j.size()) / static_cast<double>(now_ns() - t0) * 1e3);
        bench::keep(seq.stats().delivered);
    }
    {
        auto [sink, keepalive] = make();
        NoRecovery rec;
        Sequencer<Sink, NoRecovery> seq({}, *sink, rec);
        for (std::size_t i = 0; i < ps.size(); ++i) {
            const auto t0 = now_ns();
            seq.on_packet(ps[i].data(), ps[i].size(), 0);
            h.record(now_ns() - t0);
        }
    }
    const double mps = bench::median(rates);
    std::printf("| %-28s | %6.1f | %5.2f | %5llu | %5llu | %6llu |\n", name, mps, 1e3 / mps,
                static_cast<unsigned long long>(h.percentile(0.5)), static_cast<unsigned long long>(h.percentile(0.99)),
                static_cast<unsigned long long>(h.percentile(0.9999)));
}

struct Profile {
    const char* name;
    sim::Impairment impairment;
    sim::ArrivalModel arrival;
    sim::RecoveryModel recovery;
};

void recovery_row(const Profile& p, const sim::Journal& j, const sim::PacketStream& ps, std::uint64_t digest,
                  std::uint64_t checksum) {
    MarketBook book(1 << 16);
    FeedSink sink(book, true);
    sim::ReplayConfig cfg;
    cfg.impairment = p.impairment;
    cfg.arrival = p.arrival;
    cfg.recovery = p.recovery;
    const auto t0 = now_ns();
    const auto r = sim::replay(j, ps, cfg, sink);
    const double wall = static_cast<double>(now_ns() - t0) / 1e9;
    const bool exact = r.complete && sink.digest() == digest && book.checksum() == checksum && r.sequencer.lost == 0;
    std::printf("| %-20s | %5.2f%% | %6llu | %6llu | %8llu | %6llu | %5llu | %4llu | %5.1f | %s |\n", p.name,
                100.0 * static_cast<double>(r.impairment.dropped) / static_cast<double>(ps.size()),
                static_cast<unsigned long long>(r.impairment.reordered + r.impairment.duplicated),
                static_cast<unsigned long long>(r.sequencer.gaps), static_cast<unsigned long long>(r.sequencer.recovered),
                static_cast<unsigned long long>(r.sequencer.requests), static_cast<unsigned long long>(r.sequencer.retries),
                static_cast<unsigned long long>(r.sequencer.lost), static_cast<double>(j.size()) / wall / 1e6,
                exact ? "exact" : "MISMATCH");
}

}  // namespace

int main() {
    const auto j = sim::generate({.seed = 1, .messages = 5'000'000});
    const auto ps = sim::packetize(j, {});

    std::printf("hot path: in-order packets (1-32 msgs), 5M messages, median of 5 runs\n\n");
    std::printf("| stage                        | M msg/s | ns/msg | p50 ns/pkt | p99 | p99.99 |\n");
    std::printf("|------------------------------|--------|-------|------|------|-------|\n");
    hot_path<NullSink>("sequencer", j, ps, [] {
        auto s = std::make_shared<NullSink>();
        return std::pair{s.get(), s};
    });
    hot_path<FeedSink>("sequencer + decode + book", j, ps, [] {
        auto b = std::make_shared<MarketBook>(1 << 16);
        auto s = std::make_shared<FeedSink>(*b, false);
        return std::pair{s.get(), std::pair{b, s}};
    });

    MarketBook clean(1 << 16);
    for (std::uint64_t s = 1; s <= j.size(); ++s) decode(j.data(s), j.length(s), clean);
    const auto digest = j.digest();
    const auto checksum = clean.checksum();

    std::printf("\nrecovery: 5M messages through sequencer + book, simulated clock, 30 us recovery RTT\n\n");
    std::printf("| profile              | pkts lost | reord+dup | holes | recovered | requests | retries | lost | M msg/s | stream & book |\n");
    std::printf("|----------------------|------|------|------|---------|------|-----|-----|------|-------|\n");
    const Profile profiles[] = {
        {"clean", {}, {}, {}},
        {"1% loss", {.loss = 0.01}, {}, {}},
        {"10% loss", {.loss = 0.10}, {}, {}},
        {"burst loss", {.burst_enter = 0.001, .burst_exit = 0.05}, {}, {}},
        {"20% duplicates", {.duplicate = 0.2}, {}, {}},
        {"20% reordered", {.reorder = 0.2, .reorder_depth = 32}, {}, {}},
        {"traffic bursts + loss", {.loss = 0.01}, {.burst_start = 0.01, .burst_packets = 4096, .burst_interval_ns = 20}, {}},
        {"lossy recovery link", {.loss = 0.02}, {}, {.drop_request = 0.3}},
        {"everything", {.loss = 0.02, .burst_enter = 0.0005, .burst_exit = 0.05, .duplicate = 0.05, .reorder = 0.1}, {.burst_start = 0.005}, {.drop_request = 0.1}},
    };
    for (const auto& p : profiles) recovery_row(p, j, ps, digest, checksum);
}
