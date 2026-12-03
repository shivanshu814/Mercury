#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <exception>
#include <thread>

#include "args.hpp"
#include "mercury/sim/generator.hpp"
#include "mercury/sim/packetizer.hpp"
#include "mercury/sim/publisher.hpp"
#include "mercury/sim/recovery_server.hpp"

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int) { g_stop = true; }

}  // namespace

int main(int argc, char** argv) try {
    using namespace mercury;
    apps::Args args(argc, argv,
                    "mercury_exchange: publishes a simulated order flow over UDP and serves retransmissions over TCP.\n"
                    "Start mercury_feed first; it must be listening before the first packet leaves.");
    const std::string host = args.get("host", "127.0.0.1", "UDP destination (unicast or multicast group)");
    const auto port = static_cast<std::uint16_t>(args.num("port", 30001, "UDP destination port"));
    const auto recovery_port = static_cast<std::uint16_t>(args.num("recovery-port", 30002, "TCP recovery port"));
    const auto session = static_cast<std::uint32_t>(args.num("session", 1, "session id"));
    const auto messages = static_cast<std::uint64_t>(args.num("messages", 5e6, "messages to publish"));
    const auto seed = static_cast<std::uint64_t>(args.num("seed", 1, "order-flow seed"));
    const auto instruments = static_cast<std::uint32_t>(args.num("instruments", 64, "instruments"));
    const double rate = args.num("rate", 0, "packets per second (0 = as fast as possible)");
    const auto burst = static_cast<std::uint32_t>(args.num("burst", 1, "packets sent back to back per pacing tick"));
    const auto batch = static_cast<std::size_t>(args.num("batch", 32, "max messages per packet (sizes drawn from [1, batch])"));
    const auto retain = static_cast<std::uint64_t>(args.num("retain", 0, "messages the recovery server keeps (0 = all)"));
    const double linger = args.num("linger", 3, "seconds to keep serving recovery after the last packet");
    sim::Impairment imp;
    imp.loss = args.num("loss", 0, "independent packet loss probability");
    imp.burst_enter = args.num("burst-loss", 0, "probability of entering a loss burst");
    imp.burst_exit = args.num("burst-exit", 0.25, "probability of leaving a loss burst");
    imp.duplicate = args.num("dup", 0, "duplicate probability");
    imp.reorder = args.num("reorder", 0, "reorder probability");
    imp.reorder_depth = static_cast<std::uint32_t>(args.num("reorder-depth", 16, "max packets a reordered one is held"));
    args.finish();

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    std::printf("generating %llu messages...\n", static_cast<unsigned long long>(messages));
    const auto journal = sim::generate({.seed = seed, .messages = messages, .instruments = instruments});
    const auto stream = sim::packetize(journal, {.session = session, .max_messages = batch});
    std::printf("%zu packets, %.1f MB, digest %016llx\n", stream.size(), static_cast<double>(stream.bytes()) / 1e6,
                static_cast<unsigned long long>(journal.digest()));

    std::atomic<std::uint64_t> published{1};
    sim::RecoveryServer server(journal, published, {.port = recovery_port, .session = session, .retain = retain});
    std::printf("recovery on tcp://127.0.0.1:%u, publishing to udp://%s:%u\n", server.port(), host.c_str(), port);

    std::atomic<bool> stop_heartbeats{false};
    sim::PublisherStats st;
    std::thread pub_thread([&] {
        sim::Publisher pub(journal, stream, published,
                           {.host = host, .port = port, .session = session, .packets_per_second = rate,
                            .burst = burst, .impairment = imp});
        st = pub.run(stop_heartbeats);
    });

    while (!g_stop && published.load() < journal.end_seq()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(linger);
    while (!g_stop && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    stop_heartbeats = true;
    pub_thread.join();
    server.stop();

    const double secs = static_cast<double>(st.elapsed_ns) / 1e9;
    std::printf("sent %llu packets in %.3f s (%.0f pkt/s, %.0f msg/s)\n", static_cast<unsigned long long>(st.packets),
                secs, static_cast<double>(st.packets) / secs, static_cast<double>(messages) / secs);
    std::printf("impairment: dropped %llu, duplicated %llu, reordered %llu; kernel refused %llu\n",
                static_cast<unsigned long long>(st.impairment.dropped),
                static_cast<unsigned long long>(st.impairment.duplicated),
                static_cast<unsigned long long>(st.impairment.reordered),
                static_cast<unsigned long long>(st.kernel_drops));
    std::printf("recovery: %llu requests, %llu messages served, %llu unavailable\n",
                static_cast<unsigned long long>(server.stats().requests.load()),
                static_cast<unsigned long long>(server.stats().served.load()),
                static_cast<unsigned long long>(server.stats().unavailable.load()));
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "mercury_exchange: %s\n", e.what());
    return 1;
}
