#pragma once

#include <algorithm> // std::clamp
#include <chrono> // std::chrono::steady_clock, milliseconds
#include <cstddef> // std::size_t

class TickScheduler {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto interval = std::chrono::milliseconds(50);
    static constexpr std::size_t maxCatchUpTicks = 3;

    explicit TickScheduler(Clock::time_point now) : nextTick_(now + interval) {}

    Clock::time_point deadline() const { return nextTick_; }
    bool due(Clock::time_point now) const { return now >= nextTick_; }

    void advance() { nextTick_ += interval; }

    // Keep a bounded I/O opportunity even when simulation is overdue.
    Clock::time_point network_deadline(Clock::time_point now) const
    {
        // Give ready sockets a useful service window even near a tick deadline.
        // Otherwise publishing at 20 Hz can consume the CPU needed to drain INPUT.
        const auto minimum = Clock::duration(std::chrono::milliseconds(20));
        const auto maximum = Clock::duration(std::chrono::milliseconds(75));
        if (!due(now))
            return std::max(nextTick_, now + minimum);

        return now + std::clamp(minimum + now - nextTick_, minimum, maximum);
    }

    // Discard scheduling debt only. The room's simulation tick never jumps.
    std::size_t skip_overdue(Clock::time_point now)
    {
        if (!due(now))
            return 0;

        const auto skipped = (now - nextTick_) / interval + 1;
        nextTick_ += skipped * interval;
        return static_cast<std::size_t>(skipped);
    }

private:
    Clock::time_point nextTick_;
};
