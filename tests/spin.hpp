#pragma once

#include <chrono>
#include <thread>

namespace mercury::testing {

template <class Pred>
inline bool spin_until(Pred&& done, std::chrono::milliseconds limit = std::chrono::seconds(5)) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    return true;
}

}  // namespace mercury::testing
