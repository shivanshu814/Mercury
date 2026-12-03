#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "mercury/protocol.hpp"

namespace mercury {

class PacketWriter {
public:
    PacketWriter(std::byte* buf, std::size_t capacity) noexcept : buf_(buf), cap_(capacity) {
        assert(capacity >= sizeof(PacketHeader));
    }

    void begin(std::uint32_t session, std::uint64_t seq) noexcept {
        session_ = session;
        seq_ = seq;
        count_ = 0;
        len_ = sizeof(PacketHeader);
    }

    template <WireMessage M>
    bool append(const M& m) noexcept {
        if (kWireSize<M> > cap_ - len_ || count_ == kEndOfSession - 1) return false;
        encode(m, buf_ + len_);
        len_ += kWireSize<M>;
        ++count_;
        return true;
    }

    bool append_raw(const std::byte* msg, std::size_t len) noexcept {
        if (len > cap_ - len_ || count_ == kEndOfSession - 1) return false;
        std::memcpy(buf_ + len_, msg, len);
        len_ += len;
        ++count_;
        return true;
    }

    std::size_t finish(std::uint8_t flags = kFlagNone) noexcept {
        store(buf_, PacketHeader{seq_, session_, count_, kProtocolVersion, flags});
        return len_;
    }

    [[nodiscard]] std::uint16_t count() const noexcept { return count_; }
    [[nodiscard]] std::size_t size() const noexcept { return len_; }
    [[nodiscard]] std::size_t room() const noexcept { return cap_ - len_; }

private:
    std::byte* buf_;
    std::size_t cap_;
    std::size_t len_ = sizeof(PacketHeader);
    std::uint64_t seq_ = 0;
    std::uint32_t session_ = 0;
    std::uint16_t count_ = 0;
};

inline std::size_t write_control(std::byte* buf, std::uint32_t session, std::uint64_t seq,
                                 std::uint16_t count, std::uint8_t flags = kFlagNone) noexcept {
    store(buf, PacketHeader{seq, session, count, kProtocolVersion, flags});
    return sizeof(PacketHeader);
}

inline std::size_t write_heartbeat(std::byte* buf, std::uint32_t session, std::uint64_t next_seq) noexcept {
    return write_control(buf, session, next_seq, 0);
}

inline std::size_t write_end_of_session(std::byte* buf, std::uint32_t session, std::uint64_t next_seq) noexcept {
    return write_control(buf, session, next_seq, kEndOfSession);
}

inline std::size_t write_unavailable(std::byte* buf, std::uint32_t session, std::uint64_t seq,
                                     std::uint16_t count) noexcept {
    return write_control(buf, session, seq, count, kFlagUnavailable);
}

}  // namespace mercury
