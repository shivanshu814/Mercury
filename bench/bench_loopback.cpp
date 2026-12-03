// The exchange and the feed handler over real loopback sockets: throughput and recovery when the
// kernel, not the simulator, decides what is lost.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <thread>

#include "mercury/feed_handler.hpp"
#include "mercury/sim/generator.hpp"
#include "mercury/sim/packetizer.hpp"
#include "mercury/sim/publisher.hpp"
#include "mercury/sim/recovery_server.hpp"

namespace {

using namespace mercury;

constexpr std::uint32_t kSession = 3;

struct Case {
    const char* name;
    double pps;
    std::uint32_t burst;
    sim::Impairment impairment;
};

void run(const Case& c, const sim::Journal& j, const sim::PacketStream& ps, std::uint64_t digest) {
    std::atomic<std::uint64_t> published{1};
    sim::RecoveryServer server(j, published, {.session = kSession});
    FeedHandler feed({.udp = {.bind_address = "127.0.0.1"},
                      .recovery = {.port = server.port(), .session = kSession},
                      .sequencer = {.session = kSession},
                      .expected_orders = 1 << 16,
                      .digest = true});

    std::atomic<bool> stop{false};
    sim::PublisherStats sent;
    std::thread exchange([&] {
        sim::Publisher pub(j, ps, published,
                           {.port = feed.udp_port(), .session = kSession, .packets_per_second = c.pps,
                            .burst = c.burst, .impairment = c.impairment});
        sent = pub.run(stop);
    });
    const bool complete = feed.run(stop, 10'000'000'000);
    stop = true;
    exchange.join();

    const auto& s = feed.stats();
    const double secs = static_cast<double>(feed.last_delivery_ns() - feed.first_packet_ns()) / 1e9;
    const double live_pct = 100.0 * static_cast<double>(s.packets) / static_cast<double>(sent.datagrams);
    const bool exact = complete && s.lost == 0 && feed.sink().digest() == digest;
    std::printf("| %-34s | %5.0f | %5.2f | %5.1f%% | %8llu | %6llu | %4llu | %6.1f | %s |\n", c.name,
                static_cast<double>(sent.packets) / (static_cast<double>(sent.elapsed_ns) / 1e9) / 1e3,
                static_cast<double>(j.size()) / secs / 1e6, live_pct, static_cast<unsigned long long>(s.recovered),
                static_cast<unsigned long long>(s.requests), static_cast<unsigned long long>(s.lost),
                static_cast<double>(feed.srtt_ns()) / 1e3, exact ? "exact" : "MISMATCH");
}

}  // namespace

int main() {
    const auto j = sim::generate({.seed = 5, .messages = 2'000'000});
    const auto ps = sim::packetize(j, {.session = kSession});
    const auto digest = j.digest();

    std::printf("loopback: 2M messages (%zu packets, %.1f msg/pkt), one feed thread busy-polling\n\n", ps.size(),
                static_cast<double>(j.size()) / static_cast<double>(ps.size()));
    std::printf("| case                               | sent k pkt/s | feed M msg/s | live pkts seen | recovered | requests | lost | srtt us | stream |\n");
    std::printf("|------------------------------------|------|------|-------|---------|------|-----|------|-------|\n");
    const Case cases[] = {
        {"100k pkt/s clean", 100'000, 1, {}},
        {"100k pkt/s 1% loss", 100'000, 1, {.loss = 0.01}},
        {"100k pkt/s burst loss", 100'000, 1, {.burst_enter = 0.001, .burst_exit = 0.05}},
        {"100k pkt/s in 256-pkt bursts, 1% loss", 100'000, 256, {.loss = 0.01}},
        {"200k pkt/s 1% loss + dup + reorder", 200'000, 1, {.loss = 0.01, .duplicate = 0.01, .reorder = 0.01}},
        {"unpaced (kernel drops)", 0, 1, {}},
    };
    for (const auto& c : cases) run(c, j, ps, digest);
}
