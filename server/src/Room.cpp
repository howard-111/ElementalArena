#include "Room.h"

#include <algorithm>
#include <limits> // std::numeric_limits
#include <utility> // std::move
#include <stdexcept> // std::invalid_argument

Room::Room(int room_id, std::size_t playerCount, GameMode mode) : id(room_id), mode(mode)
{
    if (playerCount < 2 || playerCount > maxRoomPlayers || (mode == GameMode::Team && playerCount != 4))
        throw std::invalid_argument("Invalid room size");
    member.assign(playerCount, -1);
}

const char* element_name(Element element)
{
    switch (element)
    {
        case Element::NONE:  return "NONE";
        case Element::FIRE:  return "FIRE";
        case Element::WATER: return "WATER";
        case Element::EARTH: return "EARTH";
        case Element::WIND:  return "WIND";
    }

    return "UNKNOWN";
}

const char* room_state_name(RoomState state){
    switch(state){
        case RoomState::WAITING: return "WAITING";
        case RoomState::SELECTING: return "SELECTING";
        case RoomState::PLAYING:   return "PLAYING";
        case RoomState::FINISHED:  return "FINISHED";
    }
    return "UNKNOWN";
}

bool Room::can_join() const
{
    return state == RoomState::WAITING &&
           std::find(member.begin(), member.end(), -1) != member.end();
}

bool Room::empty() const
{
    return std::all_of(member.begin(), member.end(), [](int id) { return id == -1; });
}

bool Room::add_player(int player_id)
{
    if (state != RoomState::WAITING)
        return false;

    if (player_id < 0 ||
        std::find(member.begin(), member.end(), player_id) != member.end())
    {
        return false;
    }

    const auto slot = std::find(member.begin(), member.end(), -1);
    if (slot == member.end()){
        return false;
    }
    selections.emplace(player_id, PlayerSelection{});
    *slot = player_id;
    if (!can_join()) {
        state=RoomState::SELECTING;
    }
    
    return true;
}

bool Room::remove_player(int player_id)
{
    if (player_id < 0)
        return false;

    const auto slot = std::find(member.begin(), member.end(), player_id);
    if (slot == member.end())
        return false;

    *slot = -1;
    selections.erase(player_id);
    // 多人混戰中離房視為淘汰，雙人房延用斷線終止流程。
    if (state == RoomState::PLAYING)
    {
        if (member.size() == 2)
            state = RoomState::FINISHED; // Preserve the existing 1v1 disconnect flow.
        else if (game)
        {
            game->eliminate_player(player_id);
            if (game->finished())
                state = RoomState::FINISHED;
        }
    }

    if (empty())
    {
        game.reset();
        state = RoomState::WAITING;
    }
    if(state==RoomState::SELECTING){
        state=RoomState::WAITING;
        for(auto&entry:selections){
            entry.second=PlayerSelection{};
        }
    }
    return true;
}
bool Room::select_elements(int player_id,Element first,Element second){
    if(state!=RoomState::SELECTING){
        return false;
    }
    if (std::find(member.begin(), member.end(), player_id) == member.end()){
        return false;
    }
    const auto it = selections.find(player_id);
    if (it == selections.end() || it->second.confirmed)
        return false;
    const auto valid_element = [](Element element) {
        return element == Element::FIRE ||
               element == Element::WATER ||
               element == Element::EARTH ||
               element == Element::WIND;
    };

    if (!valid_element(first) ||
        !valid_element(second) ||
        first == second)
    {
        return false;
    }

    it->second.first = first;
    it->second.second = second;
    return true;
}
bool Room::confirm_selection(int player_id)
{
    if (state != RoomState::SELECTING)
        return false;

    if (std::find(member.begin(), member.end(), player_id) == member.end())
        return false;

    const auto it = selections.find(player_id);
    if (it == selections.end())
        return false;

    auto& selection = it->second;

    // 尚未選好兩個不同元素，不能確認。
    if (selection.first == Element::NONE ||
        selection.second == Element::NONE ||
        selection.first == selection.second ||
        selection.confirmed)
    {
        return false;
    }

    selection.confirmed = true;

    // 檢查房間內所有玩家是否都已確認。
    for (const int member_id : member)
    {
        const auto other = selections.find(member_id);

        if (member_id < 0 ||
            other == selections.end() ||
            !other->second.confirmed)
        {
            return true;
        }
    }

    // 所有人確認後直接開始，尚無倒數／取消確認。
    // 先建立完整遊戲資料，才對外公布 PLAYING。
    PlayerArray<PlayerSetup> setup{};
    for (std::size_t i = 0; i < member.size(); ++i)
    {
        const auto& chosen = selections.at(member[i]);
        setup[i] = {member[i], chosen.first, chosen.second};
    }
    game.emplace(setup, member.size(), mode);
    state = RoomState::PLAYING;
    return true;
}

bool Room::can_rematch() const
{
    return state == RoomState::FINISHED && game && game->finished()
        && std::all_of(member.begin(), member.end(), [](int id) { return id >= 0; });
}

bool Room::request_rematch(int player_id)
{
    if (!can_rematch())
        return false;

    const auto player = selections.find(player_id);
    if (player == selections.end())
        return false;

    player->second.rematchReady = true;
    for (const int id : member)
    {
        if (!selections.at(id).rematchReady)
            return true;
    }

    for (const int id : member)
        selections.at(id) = PlayerSelection{};
    game.reset();
    state = RoomState::SELECTING;
    return true;
}

Room* RoomManager::join_player(int player_id, std::size_t playerCount, GameMode mode)
{
    if (player_id < 0 || playerCount < 2 || playerCount > maxRoomPlayers || (mode == GameMode::Team && playerCount != 4))
        return nullptr;

    Room* available = nullptr;
    for (auto& entry : rooms_)
    {
        auto& room = entry.second;
        if (room.selections.count(player_id) != 0)
            return nullptr;
        if (!available && room.member.size() == playerCount && room.mode == mode && room.can_join())
            available = &room;
    }

    if (available)
        return available->add_player(player_id) ? available : nullptr;

    if (rooms_.size() >= maxRooms_ || nextRoomId_ == std::numeric_limits<int>::max())
        return nullptr;

    // 先完成玩家加入，房間建立成功後才發送新的房號。
    Room room(nextRoomId_, playerCount, mode);
    if (!room.add_player(player_id))
        return nullptr;
    auto inserted = rooms_.emplace(nextRoomId_, std::move(room));
    ++nextRoomId_;
    return &inserted.first->second;
}

Room* RoomManager::find_waiting_room(std::size_t playerCount, GameMode mode)
{
    for (auto& entry : rooms_)
    {
        if (entry.second.member.size() == playerCount && entry.second.mode == mode && entry.second.can_join())
            return &entry.second;
    }
    return nullptr;
}

Room* RoomManager::create_match(const std::vector<int>& playerIds, GameMode mode)
{
    if (playerIds.size() < 2 || playerIds.size() > maxRoomPlayers ||
        (mode == GameMode::Team && playerIds.size() != 4) ||
        rooms_.size() >= maxRooms_ || nextRoomId_ == std::numeric_limits<int>::max())
        return nullptr;

    for (const auto& entry : rooms_)
    {
        for (const int playerId : playerIds)
        {
            if (entry.second.selections.count(playerId))
                return nullptr;
        }
    }

    Room room(nextRoomId_, playerIds.size(), mode);
    for (const int playerId : playerIds)
    {
        if (!room.add_player(playerId))
            return nullptr;
    }
    auto inserted = rooms_.emplace(nextRoomId_, std::move(room));
    ++nextRoomId_;
    return &inserted.first->second;
}

Room* RoomManager::find_room(int room_id)
{
    const auto found = rooms_.find(room_id);
    return found == rooms_.end() ? nullptr : &found->second;
}

Room* RoomManager::remove_player(int room_id, int player_id)
{
    const auto found = rooms_.find(room_id);
    if (found == rooms_.end() || !found->second.remove_player(player_id))
        return nullptr;

    if (found->second.empty())
    {
        rooms_.erase(found);
        return nullptr;
    }
    return &found->second;
}
