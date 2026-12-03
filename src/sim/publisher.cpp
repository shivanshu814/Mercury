#include "mercury/sim/publisher.hpp"

#include <array>
#include <chrono>
#include <thread>

#include "mercury/clock.hpp"
#include "mercury/packet_writer.hpp"

namespace mercury::sim {

Publisher::Publisher(const Journal& journal, const PacketStream& stream, std::atomic<std::uint64_t>& published,
                     PublisherOptions opts)
    : journal_(journal), stream_(stream), opts_(std::move(opts)), published_(published), sender_(opts_.host, opts_.port) {}

PublisherStats Publisher::run(const std::atomic<bool>& stop) {
    PublisherStats st;
    Impairer impairer(opts_.impairment);
    const std::uint64_t start = now_ns();
    const std::uint64_t interval =
        opts_.packets_per_second > 0 ? static_cast<std::uint64_t>(1e9 * opts_.burst / opts_.packets_per_second) : 0;
    std::uint64_t due = start;

    auto emit = [&](std::size_t i) {
        ++st.datagrams;
        if (!sender_.send(stream_[i])) ++st.kernel_drops;
    };

    for (std::size_t i = 0; i < stream_.size() && !stop.load(std::memory_order_relaxed); ++i) {
        if (interval > 0 && i % opts_.burst == 0) {
            due += interval;
            while (now_ns() < due) {
            }
        }
        const auto& ref = stream_.ref(i);
        published_.store(ref.seq + ref.count, std::memory_order_release);
        impairer.push(i, emit);
        ++st.packets;
    }
    impairer.flush(emit);
    st.elapsed_ns = now_ns() - start;
    st.impairment = impairer.stats();

    std::array<std::byte, sizeof(PacketHeader)> eos{};
    write_end_of_session(eos.data(), opts_.session, journal_.end_seq());
    while (!stop.load(std::memory_order_relaxed)) {
        sender_.send(eos);
        ++st.heartbeats;
        std::this_thread::sleep_for(std::chrono::nanoseconds(opts_.heartbeat_interval_ns));
    }
    return st;
}

}  // namespace mercury::sim
