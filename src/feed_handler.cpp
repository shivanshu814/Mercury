#include "mercury/feed_handler.hpp"

#include "mercury/clock.hpp"

namespace mercury {

FeedHandler::FeedHandler(const FeedHandlerOptions& opts)
    : udp_(opts.udp),
      recovery_(opts.recovery),
      book_(opts.expected_orders),
      sink_(book_, opts.digest),
      sequencer_(opts.sequencer, sink_, recovery_) {}

std::size_t FeedHandler::poll_once(std::uint64_t now) {
    const std::uint64_t before = sequencer_.stats().delivered;
    std::size_t n = udp_.poll([&](std::span<const std::byte> d) { sequencer_.on_packet(d.data(), d.size(), now); });
    // A UDP batch can take long enough for a request made in it to be answered: re-read the clock
    // so the reply is not stamped with the time the request was sent.
    if (n > 0) now = now_ns();
    const std::size_t replies = recovery_.poll(now, [&](std::span<const std::byte> p) {
        sequencer_.on_packet(p.data(), p.size(), now, Source::Recovery);
    });
    if (replies > 0) now = now_ns();
    n += replies;
    sequencer_.poll(now);
    if (n > 0 && first_packet_ns_ == 0) first_packet_ns_ = now;
    if (sequencer_.stats().delivered != before) last_delivery_ns_ = now;
    return n;
}

bool FeedHandler::run(const std::atomic<bool>& stop, std::uint64_t idle_timeout_ns) {
    std::uint64_t last_activity = now_ns();
    for (std::uint32_t spins = 0; !sequencer_.done(); ++spins) {
        const std::uint64_t now = now_ns();
        if (poll_once(now) > 0) {
            last_activity = now;
        } else if (now - last_activity > idle_timeout_ns) {
            return false;
        }
        if ((spins & 1023) == 0 && stop.load(std::memory_order_relaxed)) return false;
    }
    return true;
}

}  // namespace mercury
