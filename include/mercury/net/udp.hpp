#pragma once

#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "mercury/config.hpp"
#include "mercury/net/socket.hpp"

namespace mercury::net {

struct UdpReceiverOptions {
    std::string bind_address = "0.0.0.0";
    std::uint16_t port = 0;
    std::string multicast_group;
    std::string interface_address = "0.0.0.0";
    int receive_buffer = 16 << 20;
};

// Non-blocking receiver drained in batches: recvmmsg() on Linux (one syscall per batch), recv() in
// a loop elsewhere. poll() never blocks, so the caller owns the spin/sleep policy.
class UdpReceiver {
public:
    static constexpr std::size_t kBatch = 64;
    static constexpr std::size_t kBufferSize = 2048;

    explicit UdpReceiver(const UdpReceiverOptions& opts);

    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }
    [[nodiscard]] int fd() const noexcept { return fd_.get(); }
    [[nodiscard]] int receive_buffer() const noexcept { return rcvbuf_; }

    template <class Fn>
    std::size_t poll(Fn&& on_datagram) {
#if defined(__linux__)
        const int n = ::recvmmsg(fd_.get(), msgs_.data(), kBatch, MSG_DONTWAIT, nullptr);
        if (n <= 0) return 0;
        for (int i = 0; i < n; ++i) {
            const auto k = static_cast<std::size_t>(i);
            on_datagram(std::span<const std::byte>(buffers_[k].data(), msgs_[k].msg_len));
        }
        return static_cast<std::size_t>(n);
#else
        std::size_t n = 0;
        while (n < kBatch) {
            const ssize_t len = ::recv(fd_.get(), buffers_[0].data(), kBufferSize, MSG_DONTWAIT);
            if (len < 0) break;
            on_datagram(std::span<const std::byte>(buffers_[0].data(), static_cast<std::size_t>(len)));
            ++n;
        }
        return n;
#endif
    }

private:
    Fd fd_;
    std::uint16_t port_ = 0;
    int rcvbuf_ = 0;
    alignas(kCacheLine) std::array<std::array<std::byte, kBufferSize>, kBatch> buffers_{};
#if defined(__linux__)
    std::array<iovec, kBatch> iov_{};
    std::array<mmsghdr, kBatch> msgs_{};
#endif
};

// A connected UDP socket. send() reports whether the kernel took the datagram; a full socket
// buffer is a drop, exactly as it would be on the wire.
class UdpSender {
public:
    UdpSender(const std::string& host, std::uint16_t port, int send_buffer = 4 << 20, int multicast_ttl = 1);

    bool send(std::span<const std::byte> datagram) noexcept {
        return ::send(fd_.get(), datagram.data(), datagram.size(), 0) == static_cast<ssize_t>(datagram.size());
    }

private:
    Fd fd_;
};

}  // namespace mercury::net
