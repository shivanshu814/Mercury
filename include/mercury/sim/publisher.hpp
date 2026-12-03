#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "mercury/net/udp.hpp"
#include "mercury/sim/impairment.hpp"
#include "mercury/sim/journal.hpp"
#include "mercury/sim/packetizer.hpp"

namespace mercury::sim {

struct PublisherOptions {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    std::uint32_t session = 1;
    double packets_per_second = 0;
    std::uint32_t burst = 1;
    Impairment impairment;
    std::uint64_t heartbeat_interval_ns = 1'000'000;
};

struct PublisherStats {
    std::uint64_t packets = 0;
    std::uint64_t datagrams = 0;
    std::uint64_t kernel_drops = 0;
    std::uint64_t heartbeats = 0;
    ImpairmentStats impairment;
    std::uint64_t elapsed_ns = 0;
};

// The exchange's multicast side: sends a pre-built packet stream over UDP through an Impairer,
// paced at packets_per_second in bursts of `burst` back-to-back datagrams (0 = as fast as the
// kernel takes them). `published` (shared with the RecoveryServer) moves before each packet
// leaves, so the server can always serve whatever a client has seen.
class Publisher {
public:
    Publisher(const Journal& journal, const PacketStream& stream, std::atomic<std::uint64_t>& published,
              PublisherOptions opts);

    // Sends the stream, then end-of-session every heartbeat interval until stop is set.
    PublisherStats run(const std::atomic<bool>& stop);

private:
    const Journal& journal_;
    const PacketStream& stream_;
    PublisherOptions opts_;
    std::atomic<std::uint64_t>& published_;
    net::UdpSender sender_;
};

}  // namespace mercury::sim
