#include <atomic>
#include <csignal>
#include <cstdio>
#include <exception>

#include "args.hpp"
#include "mercury/clock.hpp"
#include "mercury/feed_handler.hpp"

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int) { g_stop = true; }

}  // namespace

int main(int argc, char** argv) try {
    using namespace mercury;
    apps::Args args(argc, argv, "mercury_feed: receives the UDP feed, recovers gaps over TCP and builds the books.");
    FeedHandlerOptions o;
    o.udp.bind_address = args.get("bind", "0.0.0.0", "UDP bind address");
    o.udp.port = static_cast<std::uint16_t>(args.num("port", 30001, "UDP port"));
    o.udp.multicast_group = args.get("group", "", "multicast group to join");
    o.udp.interface_address = args.get("interface", "0.0.0.0", "interface for the multicast join");
    o.recovery.host = args.get("recovery-host", "127.0.0.1", "recovery server host");
    o.recovery.port = static_cast<std::uint16_t>(args.num("recovery-port", 30002, "recovery server port"));
    o.recovery.session = o.sequencer.session = static_cast<std::uint32_t>(args.num("session", 1, "session id"));
    o.sequencer.window = static_cast<std::size_t>(args.num("window", 65536, "reorder ring slots (power of two)"));
    o.sequencer.gap_timeout_ns = static_cast<std::uint64_t>(args.num("gap-timeout-us", 100, "wait before requesting a hole") * 1e3);
    o.sequencer.request_timeout_ns = static_cast<std::uint64_t>(args.num("request-timeout-ms", 10, "wait before retrying a request") * 1e6);
    o.digest = args.get("digest", "1", "hash the delivered stream (1/0)") == "1";
    const double idle = args.num("idle-timeout", 10, "seconds without traffic before giving up");
    args.finish();

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    FeedHandler feed(o);
    std::printf("listening on udp port %u (receive buffer %d bytes)\n", feed.udp_port(), feed.receive_buffer());
    const bool complete = feed.run(g_stop, static_cast<std::uint64_t>(idle * 1e9));

    const auto& s = feed.stats();
    const double secs = static_cast<double>(feed.last_delivery_ns() - feed.first_packet_ns()) / 1e9;
    std::printf("%s: %llu messages in %.3f s (%.2f M msg/s)\n", complete ? "session complete" : "stopped early",
                static_cast<unsigned long long>(s.delivered), secs, static_cast<double>(s.delivered) / secs / 1e6);
    std::printf("packets %llu live + %llu recovery, %llu duplicates, %llu buffered, %llu overflow\n",
                static_cast<unsigned long long>(s.packets), static_cast<unsigned long long>(s.recovery_packets),
                static_cast<unsigned long long>(s.duplicates), static_cast<unsigned long long>(s.buffered),
                static_cast<unsigned long long>(s.overflow));
    std::printf("gaps %llu, requests %llu, retries %llu, recovered %llu, lost %llu, max depth %llu\n",
                static_cast<unsigned long long>(s.gaps), static_cast<unsigned long long>(s.requests),
                static_cast<unsigned long long>(s.retries), static_cast<unsigned long long>(s.recovered),
                static_cast<unsigned long long>(s.lost), static_cast<unsigned long long>(s.max_depth));
    std::printf("book: %zu live orders, checksum %016llx; unknown-order messages %llu\n", feed.book().live_orders(),
                static_cast<unsigned long long>(feed.book().checksum()),
                static_cast<unsigned long long>(feed.book().stats().unknown_orders));
    if (o.digest) std::printf("digest %016llx\n", static_cast<unsigned long long>(feed.sink().digest()));
    return complete && s.lost == 0 ? 0 : 2;
} catch (const std::exception& e) {
    std::fprintf(stderr, "mercury_feed: %s\n", e.what());
    return 1;
}
