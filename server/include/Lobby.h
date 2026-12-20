#pragma once

#include "Game.h" // maxRoomPlayers
#include <algorithm> // std::find
#include <array> // std::array
#include <cstddef> // std::size_t
#include <deque> // std::deque

// Independent FIFO queues for each FFA room size and for 2v2.
class LobbyQueue {
public:
    bool enqueue(int playerId, std::size_t playerCount = 2, GameMode mode = GameMode::FFA)
    {
        if (playerId < 0 || playerCount < 2 || playerCount > maxRoomPlayers ||
            (mode == GameMode::Team && playerCount != 4))
            return false;
        for (const auto& queue : queues_)
        {
            if (std::find(queue.begin(), queue.end(), playerId) != queue.end())
                return false;
        }
        if (std::find(teamQueue_.begin(), teamQueue_.end(), playerId) != teamQueue_.end())
            return false;
        for_size(playerCount, mode).push_back(playerId);
        return true;
    }

    void remove(int playerId)
    {
        for (auto& queue : queues_)
        {
            const auto found = std::find(queue.begin(), queue.end(), playerId);
            if (found != queue.end())
                queue.erase(found);
        }
        const auto found = std::find(teamQueue_.begin(), teamQueue_.end(), playerId);
        if (found != teamQueue_.end())
            teamQueue_.erase(found);
    }

    std::deque<int>& for_size(std::size_t playerCount, GameMode mode = GameMode::FFA)
    {
        return mode == GameMode::Team ? teamQueue_ : queues_.at(playerCount);
    }

private:
    std::array<std::deque<int>, maxRoomPlayers + 1> queues_;
    std::deque<int> teamQueue_;
};
