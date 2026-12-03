#include "mercury/net/udp.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cstring>

namespace mercury::net {

UdpReceiver::UdpReceiver(const UdpReceiverOptions& opts) : fd_(::socket(AF_INET, SOCK_DGRAM, 0)) {
    if (!fd_) throw_errno("socket(UDP)");
    set_int_option(fd_.get(), SOL_SOCKET, SO_REUSEADDR, 1);
#if defined(SO_REUSEPORT)
    set_int_option(fd_.get(), SOL_SOCKET, SO_REUSEPORT, 1);
#endif
    // macOS rejects sizes above kern.ipc.maxsockbuf outright (Linux clamps to rmem_max), so step
    // down until one is accepted, then report what the kernel actually gave us.
    for (int size = opts.receive_buffer; size >= (64 << 10); size /= 2)
        if (::setsockopt(fd_.get(), SOL_SOCKET, SO_RCVBUF, &size, sizeof size) == 0) break;
    socklen_t len = sizeof rcvbuf_;
    ::getsockopt(fd_.get(), SOL_SOCKET, SO_RCVBUF, &rcvbuf_, &len);

    const std::string bind_to = opts.multicast_group.empty() ? opts.bind_address : "0.0.0.0";
    const sockaddr_in addr = make_address(bind_to, opts.port);
    if (::bind(fd_.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) throw_errno("bind(UDP)");
    port_ = local_port(fd_.get());

    if (!opts.multicast_group.empty()) {
        ip_mreq mreq{};
        mreq.imr_multiaddr = make_address(opts.multicast_group, 0).sin_addr;
        mreq.imr_interface = make_address(opts.interface_address, 0).sin_addr;
        if (::setsockopt(fd_.get(), IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof mreq) != 0)
            throw_errno("IP_ADD_MEMBERSHIP " + opts.multicast_group);
    }
    set_nonblocking(fd_.get());

#if defined(__linux__)
    for (std::size_t i = 0; i < kBatch; ++i) {
        iov_[i] = {buffers_[i].data(), kBufferSize};
        msgs_[i].msg_hdr.msg_iov = &iov_[i];
        msgs_[i].msg_hdr.msg_iovlen = 1;
    }
#endif
}

UdpSender::UdpSender(const std::string& host, std::uint16_t port, int send_buffer, int multicast_ttl)
    : fd_(::socket(AF_INET, SOCK_DGRAM, 0)) {
    if (!fd_) throw_errno("socket(UDP)");
    ::setsockopt(fd_.get(), SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof send_buffer);
    const sockaddr_in addr = make_address(host, port);
    if (IN_MULTICAST(ntohl(addr.sin_addr.s_addr))) {
        const auto ttl = static_cast<unsigned char>(multicast_ttl);
        ::setsockopt(fd_.get(), IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    }
    if (::connect(fd_.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) throw_errno("connect(UDP)");
}

}  // namespace mercury::net
