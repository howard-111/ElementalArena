#pragma once

#include "Game.h"
#include <optional>
#include <array>
#include <unordered_map>
enum class RoomState {
    WAITING,
    SELECTING,
    PLAYING,
    FINISHED
};
struct PlayerSelection{
    Element first  = Element::NONE;
    Element second = Element::NONE;
    bool confirmed = false;
    bool rematchReady = false;
};
struct Room {
    int id;
    // 儲存 Server 分配的玩家 ID；-1 表示空位。
    std::array<int, 2> member{-1, -1};
    RoomState state = RoomState::WAITING;
    std::optional<Game> game; // 雙方確認並成功初始化後才有值。

    explicit Room(int room_id);

    // 無效 ID、重複加入或滿房時回傳 false。
    bool add_player(int player_id);
    bool remove_player(int player_id);
    bool select_elements(int player_id, Element first, Element second);
    bool confirm_selection(int player_id);
    bool can_rematch() const;
    bool request_rematch(int player_id);
    std::unordered_map<int, PlayerSelection> selections;
};

const char* room_state_name(RoomState state);
const char* element_name(Element element);
