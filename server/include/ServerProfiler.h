#pragma once

#include <array> // std::array
#include <chrono> // steady_clock, system_clock, duration
#include <cstddef> // std::size_t
#include <cstdint> // std::uint64_t, std::int64_t
#include <fstream> // std::ofstream
#include <iomanip> // std::fixed, std::setprecision
#include <iostream> // std::cerr

class ServerProfiler {
public:
    using Clock = std::chrono::steady_clock;

    enum class Phase {
        Cleanup,
        SocketSetup,
        SelectWait,
        ReceiveDispatch,
        Send,
        Accept,
        SessionLookup,
        GameSimulation,
        SnapshotBuild,
        Serialization,
        QueueFrame,
        SnapshotCleanup,
        RoomState,
        Count
    };

    class Timer {
    public:
        Timer(ServerProfiler& profiler, Phase phase, bool startNow)
            : profiler_(profiler.enabled_ ? &profiler : nullptr), phase_(phase)
        {
            if (startNow)
                start();
        }

        Timer(const Timer&) = delete;
        Timer& operator=(const Timer&) = delete;
        ~Timer() { stop(); }

        void start()
        {
            if (profiler_ && !running_)
            {
                started_ = Clock::now();
                running_ = true;
            }
        }

        void stop()
        {
            if (!running_)
                return;

            profiler_->times_[static_cast<std::size_t>(phase_)] += Clock::now() - started_;
            running_ = false;
        }

    private:
        ServerProfiler* profiler_;
        Phase phase_;
        Clock::time_point started_{};
        bool running_ = false;
    };

    bool open(const char* path)
    {
        output_.open(path);
        if (!output_)
            return false;

        output_ << "tick,cycle_start_unix_ns,cycle_end_unix_ns,cycle_ms,tick_interval_ms,"
                   "tick_late_ms,tick_work_ms,playing_rooms,players,simulation_calls,"
                   "snapshot_frames,recv_bytes,sent_bytes,simulation_steps,skipped_deadlines";
        for (const auto* name : phaseNames_)
            output_ << ',' << name;
        output_ << '\n';
        output_.flush();
        enabled_ = static_cast<bool>(output_);
        return enabled_;
    }

    Timer measure(Phase phase, bool startNow = true)
    {
        return Timer(*this, phase, startNow);
    }

    void record_room(std::size_t players)
    {
        if (enabled_)
        {
            ++playingRooms_;
            players_ += players;
        }
    }

    void record_simulation()
    {
        if (enabled_)
            ++simulationCalls_;
    }

    void record_snapshot()
    {
        if (enabled_)
            ++snapshotFrames_;
    }

    void record_received(std::size_t bytes)
    {
        if (enabled_)
            recvBytes_ += bytes;
    }

    void record_sent(std::size_t bytes)
    {
        if (enabled_)
            sentBytes_ += bytes;
    }

    // One row covers I/O since the previous batch and this simulation/publication batch.
    // Unix timestamps are used only to align the client benchmark.
    void finish_batch(Clock::time_point started, Clock::time_point deadline,
                      std::size_t steps, std::size_t skipped)
    {
        if (!enabled_)
            return;

        const auto ended = Clock::now();
        const auto wallEnd = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const auto interval = tick_ == 0 ? Clock::duration::zero() : started - previousStart_;
        const auto cycle = tick_ == 0 ? Clock::duration::zero() : ended - previousEnd_;

        output_ << std::fixed << std::setprecision(6)
                << ++tick_ << ',' << previousWallEnd_ << ',' << wallEnd << ','
                << milliseconds(cycle) << ',' << milliseconds(interval) << ','
                << milliseconds(started - deadline) << ',' << milliseconds(ended - started) << ','
                << playingRooms_ << ',' << players_ << ',' << simulationCalls_ << ','
                << snapshotFrames_ << ',' << recvBytes_ << ',' << sentBytes_
                << ',' << steps << ',' << skipped;
        for (const auto duration : times_)
            output_ << ',' << milliseconds(duration);
        output_ << '\n';

        previousStart_ = started;
        previousEnd_ = ended;
        previousWallEnd_ = wallEnd;
        times_.fill(Clock::duration::zero());
        playingRooms_ = players_ = simulationCalls_ = snapshotFrames_ = 0;
        recvBytes_ = sentBytes_ = 0;

        // Batch the writes. The load driver leaves an idle interval at the end
        // of each stage so the final measured rows are flushed before shutdown.
        if (ended - lastFlush_ >= std::chrono::milliseconds(250))
        {
            output_.flush();
            lastFlush_ = ended;
        }
        if (!output_)
        {
            std::cerr << "Server profiler could not write its CSV output\n";
            enabled_ = false;
        }
    }

private:
    static double milliseconds(Clock::duration duration)
    {
        return std::chrono::duration<double, std::milli>(duration).count();
    }

    static constexpr auto phaseCount_ = static_cast<std::size_t>(Phase::Count);
    static constexpr std::array<const char*, phaseCount_> phaseNames_{
        "cleanup_ms", "socket_setup_ms", "select_wait_ms", "recv_dispatch_ms",
        "send_ms", "accept_ms", "session_lookup_ms", "game_simulation_ms",
        "snapshot_build_ms", "serialization_ms", "queue_frame_ms",
        "snapshot_cleanup_ms", "room_state_ms",
    };

    bool enabled_ = false;
    std::ofstream output_;
    std::array<Clock::duration, phaseCount_> times_{};
    Clock::time_point previousStart_{};
    Clock::time_point previousEnd_{};
    Clock::time_point lastFlush_{};
    std::int64_t previousWallEnd_ = 0;
    std::uint64_t tick_ = 0;
    std::uint64_t playingRooms_ = 0;
    std::uint64_t players_ = 0;
    std::uint64_t simulationCalls_ = 0;
    std::uint64_t snapshotFrames_ = 0;
    std::uint64_t recvBytes_ = 0;
    std::uint64_t sentBytes_ = 0;
};
