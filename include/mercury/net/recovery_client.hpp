#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "mercury/net/socket.hpp"
#include "mercury/protocol.hpp"

namespace mercury::net {

struct RecoveryClientOptions {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    std::uint32_t session = 1;
    int connect_timeout_ms = 200;
    std::uint64_t reconnect_interval_ns = 10'000'000;
};

struct RecoveryClientStats {
    std::uint64_t requests = 0;
    std::uint64_t packets = 0;
    std::uint64_t bytes = 0;
    std::uint64_t connects = 0;
    std::uint64_t disconnects = 0;
    std::uint64_t protocol_errors = 0;
};

// Non-blocking TCP client for the recovery server. Requests queue in an outbound buffer, so the
// feed thread never waits on the network; replies are u16-length-framed packets handed to poll()'s
// callback, which feeds them back into the Sequencer as Source::Recovery.
class RecoveryClient {
public:
    explicit RecoveryClient(RecoveryClientOptions opts);

    // Reconnects first if needed (rate-limited); false means still down, and the Sequencer will retry.
    bool request(std::uint64_t seq, std::uint32_t count);

    template <class Fn>
    std::size_t poll(std::uint64_t now_ns, Fn&& on_packet) {
        if (!fd_ && !reconnect(now_ns)) return 0;
        flush();
        if (!fd_ || !read_some()) return 0;
        std::size_t n = 0;
        std::size_t off = 0;
        while (in_len_ - off >= 2) {
            const auto len = load<std::uint16_t>(in_.data() + off);
            if (len < sizeof(PacketHeader) || len > kMaxDatagram) [[unlikely]] {
                ++stats_.protocol_errors;
                disconnect();
                return n;
            }
            if (in_len_ - off < 2u + len) break;
            on_packet(std::span<const std::byte>(in_.data() + off + 2, len));
            off += 2u + len;
            ++n;
        }
        if (off > 0) {
            std::memmove(in_.data(), in_.data() + off, in_len_ - off);
            in_len_ -= off;
        }
        stats_.packets += n;
        return n;
    }

    [[nodiscard]] bool connected() const noexcept { return static_cast<bool>(fd_); }
    [[nodiscard]] const RecoveryClientStats& stats() const noexcept { return stats_; }

private:
    bool reconnect(std::uint64_t now_ns);
    bool connect_now();
    void flush();
    bool read_some();
    void disconnect();

    RecoveryClientOptions opts_;
    Fd fd_;
    std::uint64_t last_attempt_ns_ = 0;
    std::vector<std::byte> out_;
    std::vector<std::byte> in_;
    std::size_t in_len_ = 0;
    RecoveryClientStats stats_;
};

}  // namespace mercury::net
