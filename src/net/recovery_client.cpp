#include "mercury/net/recovery_client.hpp"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

#include "mercury/clock.hpp"

namespace mercury::net {

namespace {

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

}  // namespace

RecoveryClient::RecoveryClient(RecoveryClientOptions opts) : opts_(std::move(opts)), in_(1 << 20) {
    out_.reserve(64 * sizeof(RecoveryRequest));
    connect_now();
    last_attempt_ns_ = now_ns();
}

bool RecoveryClient::connect_now() {
    Fd fd(::socket(AF_INET, SOCK_STREAM, 0));
    if (!fd) return false;
    set_nonblocking(fd.get());
    set_int_option(fd.get(), IPPROTO_TCP, TCP_NODELAY, 1);
#if defined(SO_NOSIGPIPE)
    set_int_option(fd.get(), SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
    const sockaddr_in addr = make_address(opts_.host, opts_.port);
    if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
        if (errno != EINPROGRESS) return false;
        pollfd p{fd.get(), POLLOUT, 0};
        if (::poll(&p, 1, opts_.connect_timeout_ms) != 1) return false;
        int err = 0;
        socklen_t len = sizeof err;
        if (::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0) return false;
    }
    fd_ = std::move(fd);
    in_len_ = 0;
    ++stats_.connects;
    return true;
}

bool RecoveryClient::reconnect(std::uint64_t now) {
    if (now - last_attempt_ns_ < opts_.reconnect_interval_ns) return false;
    last_attempt_ns_ = now;
    return connect_now();
}

bool RecoveryClient::request(std::uint64_t seq, std::uint32_t count) {
    if (!fd_ && !reconnect(now_ns())) return false;
    const RecoveryRequest r{opts_.session, count, seq};
    const auto* p = reinterpret_cast<const std::byte*>(&r);
    out_.insert(out_.end(), p, p + sizeof r);
    ++stats_.requests;
    flush();
    return static_cast<bool>(fd_);
}

void RecoveryClient::flush() {
    std::size_t sent = 0;
    while (fd_ && sent < out_.size()) {
        const ssize_t n = ::send(fd_.get(), out_.data() + sent, out_.size() - sent, kSendFlags);
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            break;
        } else {
            disconnect();
        }
    }
    out_.erase(out_.begin(), out_.begin() + static_cast<std::ptrdiff_t>(sent));
}

bool RecoveryClient::read_some() {
    bool any = false;
    while (in_len_ < in_.size()) {
        const ssize_t n = ::recv(fd_.get(), in_.data() + in_len_, in_.size() - in_len_, 0);
        if (n > 0) {
            in_len_ += static_cast<std::size_t>(n);
            stats_.bytes += static_cast<std::uint64_t>(n);
            any = true;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            break;
        } else {
            disconnect();
            return false;
        }
    }
    return any;
}

void RecoveryClient::disconnect() {
    fd_.reset();
    out_.clear();
    in_len_ = 0;
    ++stats_.disconnects;
}

}  // namespace mercury::net
