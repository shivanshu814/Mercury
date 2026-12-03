#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include "mercury/net/socket.hpp"
#include "mercury/sim/journal.hpp"

namespace mercury::sim {

struct RecoveryServerOptions {
    std::string bind_address = "127.0.0.1";
    std::uint16_t port = 0;
    std::uint32_t session = 1;
    std::uint64_t retain = 0;
    std::uint32_t max_count = 1u << 20;
};

struct RecoveryServerStats {
    std::atomic<std::uint64_t> requests{0};
    std::atomic<std::uint64_t> served{0};
    std::atomic<std::uint64_t> unavailable{0};
    std::atomic<std::uint64_t> clients{0};
};

// The exchange's retransmission service. Serves [seq, seq + count) out of the journal on its own
// thread, but only what has been published; anything older than `retain` messages (0 = keep all)
// comes back as UNAVAILABLE.
class RecoveryServer {
public:
    RecoveryServer(const Journal& journal, const std::atomic<std::uint64_t>& published,
                   const RecoveryServerOptions& opts);
    ~RecoveryServer();
    RecoveryServer(const RecoveryServer&) = delete;
    RecoveryServer& operator=(const RecoveryServer&) = delete;

    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }
    [[nodiscard]] const RecoveryServerStats& stats() const noexcept { return stats_; }
    void stop();

private:
    void run();
    bool serve(int fd, std::uint64_t seq, std::uint32_t count);

    const Journal& journal_;
    const std::atomic<std::uint64_t>& published_;
    RecoveryServerOptions opts_;
    net::Fd listener_;
    std::uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    RecoveryServerStats stats_;
    std::thread thread_;
};

}  // namespace mercury::sim
