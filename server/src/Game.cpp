#include "Game.h"
#include <stdexcept>
#include <algorithm> 
#include <cmath>     

namespace {
bool valid_element(Element element)
{
    return element == Element::FIRE || element == Element::WATER ||
           element == Element::EARTH || element == Element::WIND;
}
}

Game::Game(const std::array<PlayerSetup, 2>& setup)
{
    if (setup[0].player_id == setup[1].player_id)
        throw std::invalid_argument("Game requires two distinct player IDs");

    for (std::size_t i = 0; i < setup.size(); ++i)
    {
        const auto& source = setup[i];
        if (source.player_id < 0 || !valid_element(source.first) ||
            !valid_element(source.second) || source.first == source.second)
            throw std::invalid_argument("Invalid player setup");

        auto& player = players_[i];
        player.player_id = source.player_id;
        // 出生位置依房間成員順序分配，不以全域 player_id 當陣列索引。
        player.position = {i == 0 ? width * 0.25f : width * 0.75f, height * 0.5f};
        player.aim = {i == 0 ? 1.0f : -1.0f, 0.0f};
        player.hp = initial_hp;
        player.max_hp = initial_hp;
        player.first = source.first;
        player.second = source.second;
        player.cooldowns.fill(0.0f);
    }
}

bool Game::advance(const std::array<Vec2, 2>& directions)
{
    constexpr float step = 10.0f;
    ++tick_;

    bool moved = false;
    for (std::size_t i = 0; i < players_.size(); ++i)
    {
        const auto& direction = directions[i];
        const float length = std::hypot(direction.x, direction.y); // 算斜邊長 （a^2 + b^2 = c^2）
        if (length == 0.0f)
            continue;

        auto& position = players_[i].position;
        const float x = std::clamp(position.x + step * direction.x / length, 0.0f, width);
        const float y = std::clamp(position.y + step * direction.y / length, 0.0f, height);

        moved = moved || x != position.x || y != position.y;
        position = {x, y};
    }

    return moved; // 只有當玩家移動時才需要更新狀態
}