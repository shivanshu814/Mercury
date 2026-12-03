#include "mercury/sim/recovery_server.hpp"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <vector>

#include "mercury/packet_writer.hpp"
#include "mercury/sim/packetizer.hpp"

namespace mercury::sim {

namespace {

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

struct Client {
    net::Fd fd;
    std::array<std::byte, sizeof(RecoveryRequest)> partial{};
    std::size_t have = 0;
};

bool send_all(int fd, const std::byte* p, std::size_t n) {
    while (n > 0) {
        const ssize_t k = ::send(fd, p, n, kSendFlags);
        if (k < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                pollfd pf{fd, POLLOUT, 0};
                ::poll(&pf, 1, 100);
                continue;
            }
            return false;
        }
        p += k;
        n -= static_cast<std::size_t>(k);
    }
    return true;
}

}  // namespace

RecoveryServer::RecoveryServer(const Journal& journal, const std::atomic<std::uint64_t>& published,
                               const RecoveryServerOptions& opts)
    : journal_(journal), published_(published), opts_(opts), listener_(::socket(AF_INET, SOCK_STREAM, 0)) {
    if (!listener_) net::throw_errno("socket(TCP)");
    net::set_int_option(listener_.get(), SOL_SOCKET, SO_REUSEADDR, 1);
    const sockaddr_in addr = net::make_address(opts_.bind_address, opts_.port);
    if (::bind(listener_.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0)
        net::throw_errno("bind(TCP)");
    if (::listen(listener_.get(), 16) != 0) net::throw_errno("listen");
    net::set_nonblocking(listener_.get());
    port_ = net::local_port(listener_.get());
    thread_ = std::thread([this] { run(); });
}

RecoveryServer::~RecoveryServer() { stop(); }

void RecoveryServer::stop() {
    stop_.store(true, std::memory_order_relaxed);
    if (thread_.joinable()) thread_.join();
}

void RecoveryServer::run() {
    std::vector<Client> clients;
    std::vector<pollfd> fds;
    while (!stop_.load(std::memory_order_relaxed)) {
        fds.assign(1, pollfd{listener_.get(), POLLIN, 0});
        for (const auto& c : clients) fds.push_back({c.fd.get(), POLLIN, 0});
        if (::poll(fds.data(), static_cast<nfds_t>(fds.size()), 20) <= 0) continue;

        if (fds[0].revents & POLLIN) {
            const int fd = ::accept(listener_.get(), nullptr, nullptr);
            if (fd >= 0) {
                net::set_int_option(fd, IPPROTO_TCP, TCP_NODELAY, 1);
#if defined(SO_NOSIGPIPE)
                net::set_int_option(fd, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
                clients.push_back({net::Fd(fd)});
                stats_.clients.fetch_add(1, std::memory_order_relaxed);
            }
        }
        for (std::size_t i = 1; i < fds.size(); ++i) {
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            Client& c = clients[i - 1];
            const ssize_t n = ::recv(c.fd.get(), c.partial.data() + c.have, c.partial.size() - c.have, 0);
            if (n <= 0) {
                c.fd.reset();
                continue;
            }
            c.have += static_cast<std::size_t>(n);
            if (c.have < c.partial.size()) continue;
            c.have = 0;
            const auto req = load<RecoveryRequest>(c.partial.data());
            stats_.requests.fetch_add(1, std::memory_order_relaxed);
            if (req.session != opts_.session) continue;
            if (!serve(c.fd.get(), req.seq, std::min(req.count, opts_.max_count))) c.fd.reset();
        }
        std::erase_if(clients, [](const Client& c) { return !c.fd; });
    }
}

bool RecoveryServer::serve(int fd, std::uint64_t seq, std::uint32_t count) {
    const std::uint64_t published = published_.load(std::memory_order_acquire);
    const std::uint64_t oldest = opts_.retain == 0 || published <= opts_.retain ? 1 : published - opts_.retain;
    const std::uint64_t lo = std::max<std::uint64_t>(seq, 1);
    const std::uint64_t hi = std::min({seq + count, published, journal_.end_seq()});
    if (lo >= hi) return true;

    std::vector<std::byte> out;
    out.reserve(64 * 1024);
    std::array<std::byte, kMaxDatagram> pkt{};
    auto frame = [&](std::size_t len) {
        std::array<std::byte, 2> prefix{};
        store(prefix.data(), static_cast<std::uint16_t>(len));
        out.insert(out.end(), prefix.begin(), prefix.end());
        out.insert(out.end(), pkt.begin(), pkt.begin() + static_cast<std::ptrdiff_t>(len));
    };

    std::uint64_t s = lo;
    for (; s < std::min(hi, oldest); s += kEndOfSession - 1) {
        const auto n = static_cast<std::uint16_t>(std::min<std::uint64_t>(std::min(hi, oldest) - s, kEndOfSession - 1));
        frame(write_unavailable(pkt.data(), opts_.session, s, n));
        stats_.unavailable.fetch_add(n, std::memory_order_relaxed);
    }
    s = std::max(lo, oldest);
    while (s < hi) {
        std::uint64_t next = s;
        frame(write_packet(journal_, opts_.session, s, hi, kEndOfSession - 1, pkt.data(), pkt.size(), &next));
        stats_.served.fetch_add(next - s, std::memory_order_relaxed);
        s = next;
        if (out.size() >= 60 * 1024) {
            if (!send_all(fd, out.data(), out.size())) return false;
            out.clear();
        }
    }
    return send_all(fd, out.data(), out.size());
}

}  // namespace mercury::sim
