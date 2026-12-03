#include <gtest/gtest.h>

#include <cstdint>
#include <span>
#include <vector>

#include "mercury/net/udp.hpp"
#include "spin.hpp"

namespace {

using namespace mercury;
using mercury::testing::spin_until;

TEST(Udp, LoopbackDatagramsArriveIntact) {
    net::UdpReceiver rx({.bind_address = "127.0.0.1"});
    net::UdpSender tx("127.0.0.1", rx.port());

    std::vector<std::vector<std::byte>> got;
    for (std::uint8_t i = 1; i <= 100; ++i) {
        std::vector<std::byte> d(i, std::byte{i});
        ASSERT_TRUE(tx.send(d));
    }
    ASSERT_TRUE(spin_until([&] {
        rx.poll([&](std::span<const std::byte> d) { got.emplace_back(d.begin(), d.end()); });
        return got.size() == 100;
    }));
    for (std::size_t i = 0; i < got.size(); ++i) {
        ASSERT_EQ(got[i].size(), i + 1);
        EXPECT_EQ(got[i].front(), std::byte(i + 1));
    }
}

}  // namespace
