#pragma once

#include <SFML/System/Vector2.hpp> // sf::Vector2f
#include <algorithm> // std::clamp, std::max
#include <chrono> // steady_clock
#include <cmath> // atan2, cos, sin, remainder
#include <cstdint> // std::uint64_t
#include <cstddef> // std::size_t
#include <deque> // std::deque
#include <map> // std::map
#include <utility> // std::move

struct RenderPose {
    std::map<int, sf::Vector2f> positions;
    std::map<int, sf::Vector2f> aims;
    std::map<std::uint64_t, sf::Vector2f> projectiles;
};

class SnapshotInterpolator {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr double tickMilliseconds = 50.0;
    static constexpr double delayTicks = 2.0;

    void reset()
    {
        samples_.clear();
        renderTick_ = 0.0;
    }

    bool empty() const { return samples_.empty(); }

    void push(std::uint64_t tick, RenderPose pose, Clock::time_point received)
    {
        if (!samples_.empty() && tick < samples_.back().tick)
            reset();

        if (samples_.empty())
            renderTick_ = static_cast<double>(tick);
        else
        {
            // Remove tracks immediately when an entity disappears or becomes hidden.
            forget_missing(&RenderPose::positions, pose.positions);
            forget_missing(&RenderPose::aims, pose.aims);
            forget_missing(&RenderPose::projectiles, pose.projectiles);

            if (tick == samples_.back().tick)
            {
                samples_.back().pose = std::move(pose);
                return;
            }
        }
        samples_.push_back({tick, received, std::move(pose)});
        constexpr std::size_t maxSamples = 32;
        if (samples_.size() > maxSamples)
            samples_.pop_front();
    }

    RenderPose render(Clock::time_point now)
    {
        if (samples_.empty())
            return {};

        const auto& latest = samples_.back();
        const double elapsed = std::chrono::duration<double, std::milli>(now - latest.received).count();
        const double target = static_cast<double>(latest.tick) +
            std::max(0.0, elapsed) / tickMilliseconds - delayTicks;

        // Arrival jitter may change the estimated server time, but never move
        // the rendered timeline backwards or predict beyond available snapshots.
        renderTick_ = std::clamp(std::max(renderTick_, target),
            static_cast<double>(samples_.front().tick), static_cast<double>(latest.tick));

        while (samples_.size() > 2 && static_cast<double>(samples_[1].tick) <= renderTick_)
            samples_.pop_front();

        const auto& before = samples_.front();
        const auto& after = samples_.size() > 1 ? samples_[1] : before;
        const float fraction = after.tick == before.tick ? 1.f :
            static_cast<float>((renderTick_ - static_cast<double>(before.tick)) /
                               static_cast<double>(after.tick - before.tick));

        return {
            blend_visible(&RenderPose::positions, before, after, fraction, linear),
            blend_visible(&RenderPose::aims, before, after, fraction, angular),
            blend_visible(&RenderPose::projectiles, before, after, fraction, linear),
        };
    }

private:
    struct Sample {
        std::uint64_t tick;
        Clock::time_point received;
        RenderPose pose;
    };

    static sf::Vector2f linear(sf::Vector2f from, sf::Vector2f to, float t)
    {
        return from + (to - from) * t;
    }

    static sf::Vector2f angular(sf::Vector2f from, sf::Vector2f to, float t)
    {
        constexpr float fullCircle = 6.283185307f;
        const float start = std::atan2(from.y, from.x);
        const float end = std::atan2(to.y, to.x);
        const float angle = start + std::remainder(end - start, fullCircle) * t;
        return {std::cos(angle), std::sin(angle)};
    }

    template<typename Map>
    void forget_missing(Map RenderPose::*member, const Map& visible)
    {
        // Discard missing IDs from every sample so they cannot reappear from history.
        for (auto& sample : samples_)
        {
            auto& tracks = sample.pose.*member;
            for (auto it = tracks.begin(); it != tracks.end();)
            {
                if (visible.count(it->first) == 0)
                    it = tracks.erase(it);
                else
                    ++it;
            }
        }
    }

    template<typename Map>
    Map blend_visible(Map RenderPose::*member, const Sample& before, const Sample& after,
                      float fraction, sf::Vector2f (*blend)(sf::Vector2f, sf::Vector2f, float)) const
    {
        Map result;
        const auto& visible = samples_.back().pose.*member;
        const auto& start = before.pose.*member;
        const auto& end = after.pose.*member;
        for (const auto& [id, latest] : visible)
        {
            const auto first = start.find(id);
            const auto second = end.find(id);
            if (first != start.end() && second != end.end())
            {
                result.emplace(id, blend(first->second, second->second, fraction));
                continue;
            }
            // Newly visible entities start at their first known position. Hold
            // that position until the delayed render timeline reaches them.
            auto value = latest;
            for (const auto& sample : samples_)
            {
                const auto& tracks = sample.pose.*member;
                const auto found = tracks.find(id);
                if (found != tracks.end())
                {
                    value = found->second;
                    break;
                }
            }
            result.emplace(id, value);
        }
        return result;
    }

    std::deque<Sample> samples_;
    double renderTick_ = 0.0;
};
