#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "mercury/digest.hpp"
#include "mercury/net/recovery_client.hpp"
#include "mercury/net/udp.hpp"
#include "mercury/order_book.hpp"
#include "mercury/parser.hpp"
#include "mercury/sequencer.hpp"

namespace mercury {

struct FeedHandlerOptions {
    net::UdpReceiverOptions udp;
    net::RecoveryClientOptions recovery;
    SequencerConfig sequencer;
    std::size_t expected_orders = 1 << 20;
    bool digest = false;
};

// Applies delivered messages to the book, optionally hashing the stream for verification.
class FeedSink {
public:
    FeedSink(MarketBook& book, bool digest) noexcept : book_(book), digest_on_(digest) {}

    MERCURY_ALWAYS_INLINE void on_message(std::uint64_t seq, const std::byte* p, std::uint16_t len) {
        if (digest_on_) digest_.add(seq, p, len);
        if (decode(p, len, book_) != DecodeStatus::Ok) [[unlikely]]
            ++decode_errors_;
    }
    void on_loss(std::uint64_t lo, std::uint64_t hi) noexcept { lost_ += hi - lo; }

    [[nodiscard]] std::uint64_t digest() const noexcept { return digest_.value(); }
    [[nodiscard]] std::uint64_t decode_errors() const noexcept { return decode_errors_; }
    [[nodiscard]] std::uint64_t lost() const noexcept { return lost_; }

private:
    MarketBook& book_;
    bool digest_on_;
    Digest digest_;
    std::uint64_t decode_errors_ = 0;
    std::uint64_t lost_ = 0;
};

// One thread, busy-polling: UDP batch, recovery replies, then the sequencer's timers.
class FeedHandler {
public:
    explicit FeedHandler(const FeedHandlerOptions& opts);

    [[nodiscard]] std::uint16_t udp_port() const noexcept { return udp_.port(); }
    [[nodiscard]] int receive_buffer() const noexcept { return udp_.receive_buffer(); }

    // Returns true once the session ended with every message accounted for; false on stop or idle timeout.
    bool run(const std::atomic<bool>& stop, std::uint64_t idle_timeout_ns);

    // One iteration of the loop; returns datagrams and recovery packets handled.
    std::size_t poll_once(std::uint64_t now);

    [[nodiscard]] bool done() const noexcept { return sequencer_.done(); }
    [[nodiscard]] const MarketBook& book() const noexcept { return book_; }
    [[nodiscard]] const FeedSink& sink() const noexcept { return sink_; }
    [[nodiscard]] const SequencerStats& stats() const noexcept { return sequencer_.stats(); }
    [[nodiscard]] std::uint64_t srtt_ns() const noexcept { return sequencer_.srtt_ns(); }
    [[nodiscard]] const net::RecoveryClientStats& recovery_stats() const noexcept { return recovery_.stats(); }
    [[nodiscard]] std::uint64_t first_packet_ns() const noexcept { return first_packet_ns_; }
    [[nodiscard]] std::uint64_t last_delivery_ns() const noexcept { return last_delivery_ns_; }

private:
    net::UdpReceiver udp_;
    net::RecoveryClient recovery_;
    MarketBook book_;
    FeedSink sink_;
    Sequencer<FeedSink, net::RecoveryClient> sequencer_;
    std::uint64_t first_packet_ns_ = 0;
    std::uint64_t last_delivery_ns_ = 0;
};

}  // namespace mercury
