#pragma once

#include <cstdint>
#include <string>
#include <utility>

struct sockaddr_in;

namespace mercury::net {

class Fd {
public:
    Fd() noexcept = default;
    explicit Fd(int fd) noexcept : fd_(fd) {}
    Fd(Fd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    Fd& operator=(Fd&& o) noexcept {
        if (this != &o) reset(std::exchange(o.fd_, -1));
        return *this;
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { reset(); }

    [[nodiscard]] int get() const noexcept { return fd_; }
    [[nodiscard]] explicit operator bool() const noexcept { return fd_ >= 0; }
    void reset(int fd = -1) noexcept;

private:
    int fd_ = -1;
};

// Throws std::system_error on failure, naming what was being attempted.
[[noreturn]] void throw_errno(const std::string& what);
sockaddr_in make_address(const std::string& host, std::uint16_t port);
std::uint16_t local_port(int fd);
void set_nonblocking(int fd);
void set_int_option(int fd, int level, int name, int value);

}  // namespace mercury::net
