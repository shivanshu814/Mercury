// Parse throughput and per-packet latency: validate_packet() + decode() of every message.
#include <cstdint>
#include <cstdio>
#include <vector>

#include "common.hpp"
#include "mercury/clock.hpp"
#include "mercury/parser.hpp"
#include "mercury/sim/generator.hpp"
#include "mercury/sim/packetizer.hpp"

namespace {

using namespace mercury;

struct Fold {
    std::uint64_t x = 0;
    void on(const AddOrder& m) { x += m.order_id ^ m.qty ^ static_cast<std::uint64_t>(m.price); }
    void on(const OrderExecuted& m) { x += m.order_id ^ m.qty; }
    void on(const OrderCancel& m) { x += m.order_id ^ m.qty; }
    void on(const OrderDelete& m) { x += m.order_id; }
    void on(const OrderReplace& m) { x += m.new_order_id ^ static_cast<std::uint64_t>(m.price); }
    void on(const Trade& m) { x += m.match_id; }
};

MERCURY_ALWAYS_INLINE std::size_t parse(std::span<const std::byte> pkt, Fold& f) {
    PacketView v;
    if (validate_packet(pkt.data(), pkt.size(), v) != PacketStatus::Ok) return 0;
    for_each_message(v, [&](std::uint64_t, const std::byte* p, std::uint16_t len) { (void)decode(p, len, f); });
    return v.header.count;
}

void run(const char* name, const sim::Journal& j, const sim::PacketStream& ps) {
    std::vector<double> rates;
    Fold f;
    for (int r = 0; r < 7; ++r) {
        const auto t0 = now_ns();
        std::size_t n = 0;
        for (std::size_t i = 0; i < ps.size(); ++i) n += parse(ps[i], f);
        const auto dt = static_cast<double>(now_ns() - t0);
        if (n != j.size()) std::printf("parse error\n");
        rates.push_back(static_cast<double>(n) / dt * 1e3);
    }
    bench::keep(f.x);

    bench::Histogram h;
    for (std::size_t i = 0; i < ps.size(); ++i) {
        const auto t0 = now_ns();
        parse(ps[i], f);
        h.record(now_ns() - t0);
    }
    bench::keep(f.x);

    const double mps = bench::median(rates);
    const double avg_msgs = static_cast<double>(j.size()) / static_cast<double>(ps.size());
    std::printf("| %-22s | %5.1f | %6.0f | %5.2f | %5.1f | %4llu | %4llu | %5llu |\n", name, avg_msgs, mps,
                1e3 / mps, mps * 1e6 * static_cast<double>(ps.bytes()) / static_cast<double>(j.size()) / 1e9,
                static_cast<unsigned long long>(h.percentile(0.5)), static_cast<unsigned long long>(h.percentile(0.99)),
                static_cast<unsigned long long>(h.percentile(0.9999)));
}

}  // namespace

int main() {
    const auto j = sim::generate({.seed = 1, .messages = 10'000'000});
    std::uint64_t clock_cost = now_ns();
    for (int i = 0; i < 1'000'000; ++i) bench::keep(now_ns());
    clock_cost = (now_ns() - clock_cost) / 1'000'000;

    std::printf("parse: validate_packet + decode, 10M messages, median of 7 runs; clock read ~%llu ns\n\n",
                static_cast<unsigned long long>(clock_cost));
    std::printf("| packets                | msgs/pkt | M msg/s | ns/msg | GB/s | p50 ns/pkt | p99 | p99.99 |\n");
    std::printf("|------------------------|------|--------|-------|------|------|------|-------|\n");
    run("1 message", j, sim::packetize(j, {.max_messages = 1, .random_batches = false}));
    run("random 1-32 messages", j, sim::packetize(j, {}));
    run("full (MTU) packets", j, sim::packetize(j, {.max_messages = 1000, .random_batches = false}));
}
