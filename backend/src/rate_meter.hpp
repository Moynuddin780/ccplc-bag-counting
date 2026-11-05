// Events per second over a sliding two-second window, safe to tick from several threads.
// Drops to zero two seconds after events stop.
#pragma once

#include <chrono>
#include <deque>
#include <mutex>

namespace ccplc {

class RateMeter {
public:
    void tick() {
        const auto now = Clock::now();
        std::lock_guard<std::mutex> lock(mu_);
        events_.push_back(now);
        trim(now);
    }

    double rate() const {
        std::lock_guard<std::mutex> lock(mu_);
        trim(Clock::now());
        return static_cast<double>(events_.size()) / kWindowSec;
    }

    void reset() {
        std::lock_guard<std::mutex> lock(mu_);
        events_.clear();
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr double kWindowSec = 2.0;

    void trim(Clock::time_point now) const {
        while (!events_.empty() && std::chrono::duration<double>(now - events_.front()).count() > kWindowSec) {
            events_.pop_front();
        }
    }

    mutable std::mutex mu_;
    mutable std::deque<Clock::time_point> events_;
};

}  // namespace ccplc
