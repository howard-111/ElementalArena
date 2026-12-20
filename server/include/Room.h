#pragma once

#include "Game.h"
#include <optional>
#include <array>
#include <unordered_map>
#include <map> // std::map
#include <cstddef> // std::size_t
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
    GameMode mode;
    // 儲存 Server 分配的玩家 ID；-1 表示空位。
    std::vector<int> member;
    RoomState state = RoomState::WAITING;
    std::optional<Game> game; // 所有玩家確認並成功初始化後才有值。

    explicit Room(int room_id, std::size_t playerCount = 2, GameMode mode = GameMode::FFA);

    bool can_join() const;
    bool empty() const;

    // 無效 ID、重複加入或滿房時回傳 false。
    bool add_player(int player_id);
    bool remove_player(int player_id);
    bool select_elements(int player_id, Element first, Element second);
    bool confirm_selection(int player_id);
    bool can_rematch() const;
    bool request_rematch(int player_id);
    std::unordered_map<int, PlayerSelection> selections;
};

class RoomManager {
public:
    explicit RoomManager(std::size_t maxRooms) : maxRooms_(maxRooms) {}

    // 配對依房號由小到大進行。容量不足或玩家 ID 無效時回傳 nullptr。
    Room* join_player(int player_id, std::size_t playerCount = 2, GameMode mode = GameMode::FFA);
    Room* find_room(int room_id);
    Room* find_waiting_room(std::size_t playerCount = 2, GameMode mode = GameMode::FFA);
    // 建立已滿員的配對，所有玩家同時進入 SELECTING。
    Room* create_match(const std::vector<int>& playerIds, GameMode mode = GameMode::FFA);

    // 最後一位玩家離開時移除房間；仍有人留下時回傳該房間以供廣播。
    Room* remove_player(int room_id, int player_id);

    std::size_t size() const { return rooms_.size(); }
    auto begin() { return rooms_.begin(); }
    auto end() { return rooms_.end(); }

private:
    std::map<int, Room> rooms_;
    std::size_t maxRooms_;
    int nextRoomId_ = 1;
};

const char* room_state_name(RoomState state);
const char* element_name(Element element);
