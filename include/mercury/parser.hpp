#pragma once

#include <cstddef>
#include <cstdint>

#include "mercury/config.hpp"
#include "mercury/protocol.hpp"

namespace mercury {

enum class PacketStatus : std::uint8_t {
    Ok,
    TooShort,
    BadVersion,
    Truncated,
    BadMessageLength,
    TrailingBytes,
};

enum class DecodeStatus : std::uint8_t {
    Ok,
    BadLength,
    UnknownType,
};

struct PacketView {
    PacketHeader header;
    const std::byte* payload;
    std::size_t payload_len;

    [[nodiscard]] bool is_heartbeat() const noexcept { return header.count == 0; }
    [[nodiscard]] bool is_end_of_session() const noexcept { return header.count == kEndOfSession; }
    [[nodiscard]] bool is_unavailable() const noexcept { return (header.flags & kFlagUnavailable) != 0; }
    [[nodiscard]] bool carries_messages() const noexcept {
        return !is_heartbeat() && !is_end_of_session() && !is_unavailable();
    }
};

// Checks the header and the framing of every message, so later stages can walk the payload unchecked.
[[nodiscard]] inline PacketStatus validate_packet(const std::byte* data, std::size_t len,
                                                  PacketView& out) noexcept {
    if (len < sizeof(PacketHeader)) [[unlikely]]
        return PacketStatus::TooShort;
    out.header = load<PacketHeader>(data);
    if (out.header.version != kProtocolVersion) [[unlikely]]
        return PacketStatus::BadVersion;
    out.payload = data + sizeof(PacketHeader);
    out.payload_len = len - sizeof(PacketHeader);

    const std::size_t n = out.carries_messages() ? out.header.count : 0;
    std::size_t off = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (out.payload_len - off < kMessageHeaderSize) [[unlikely]]
            return PacketStatus::Truncated;
        const auto mlen = load<std::uint16_t>(out.payload + off);
        if (mlen < kMessageHeaderSize || mlen > kMaxMessageSize) [[unlikely]]
            return PacketStatus::BadMessageLength;
        if (mlen > out.payload_len - off) [[unlikely]]
            return PacketStatus::Truncated;
        off += mlen;
    }
    if (off != out.payload_len) [[unlikely]]
        return PacketStatus::TrailingBytes;
    return PacketStatus::Ok;
}

template <class Fn>
MERCURY_ALWAYS_INLINE void for_each_message(const PacketView& v, Fn&& fn) {
    const std::byte* p = v.payload;
    for (std::uint16_t i = 0; i < v.header.count; ++i) {
        const auto mlen = load<std::uint16_t>(p);
        fn(v.header.seq + i, p, mlen);
        p += mlen;
    }
}

template <class H>
concept MessageHandler = requires(H& h) {
    h.on(AddOrder{});
    h.on(OrderExecuted{});
    h.on(OrderCancel{});
    h.on(OrderDelete{});
    h.on(OrderReplace{});
    h.on(Trade{});
};

namespace detail {

template <WireMessage M, class H>
MERCURY_ALWAYS_INLINE DecodeStatus dispatch(const std::byte* p, std::uint16_t len, H& h) {
    // Longer is allowed: a newer protocol version may append fields.
    if (len < kWireSize<M>) [[unlikely]]
        return DecodeStatus::BadLength;
    h.on(decode_body<M>(p));
    return DecodeStatus::Ok;
}

}  // namespace detail

// len must be at least kMessageHeaderSize, which validate_packet guarantees.
template <MessageHandler H>
MERCURY_ALWAYS_INLINE DecodeStatus decode(const std::byte* p, std::uint16_t len, H& h) {
    switch (static_cast<char>(p[kMessageTypeOffset])) {
        case AddOrder::kType: return detail::dispatch<AddOrder>(p, len, h);
        case OrderExecuted::kType: return detail::dispatch<OrderExecuted>(p, len, h);
        case OrderCancel::kType: return detail::dispatch<OrderCancel>(p, len, h);
        case OrderDelete::kType: return detail::dispatch<OrderDelete>(p, len, h);
        case OrderReplace::kType: return detail::dispatch<OrderReplace>(p, len, h);
        case Trade::kType: return detail::dispatch<Trade>(p, len, h);
        default: return DecodeStatus::UnknownType;
    }
}

}  // namespace mercury
