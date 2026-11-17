#pragma once

#include "Element.h"
#include <array>
#include <cstdint>

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct PlayerSetup {
    int player_id = -1;
    Element first = Element::NONE;
    Element second = Element::NONE;
};

struct GamePlayer {
    int player_id = -1;
    Vec2 position;
    Vec2 aim;
    int hp = 0;
    int max_hp = 0;
    Element first = Element::NONE;
    Element second = Element::NONE;
    // Q、E、R 的剩餘冷卻秒數；0 表示就緒，尚未實作技能效果。
    std::array<float, 3> cooldowns{};
};

class Game {
public:
    // TODO(與組員確認)：暫定 1280×720 世界單位、左上原點、x 向右 y 向下。
    // 暫定 HP 100、左右出生點；這些是初始展示值，並非定稿平衡數值。
    static constexpr float width = 1280.0f;
    static constexpr float height = 720.0f;
    static constexpr int initial_hp = 100;

    explicit Game(const std::array<PlayerSetup, 2>& setup);
    const std::array<GamePlayer, 2>& players() const { return players_; }
    std::uint64_t tick() const { return tick_; }
    bool advance(const std::array<Vec2, 2>& directions);

private:
    std::array<GamePlayer, 2> players_{};
    std::uint64_t tick_ = 0;
};
