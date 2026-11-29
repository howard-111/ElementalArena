#include "Room.h"

#include <algorithm>

Room::Room(int room_id) : id(room_id) {}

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
    if(state==RoomState::WAITING&&member[0]!=-1&&member[1]!=-1){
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
    // TODO(與組員確認)：對局中斷線暫以 FINISHED 中止，不判勝負；空房才重設。
    if (state == RoomState::PLAYING)
        state = RoomState::FINISHED;

    if (member[0] == -1 && member[1] == -1)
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

    // 檢查房間裡的兩位玩家是否都已確認。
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

    // TODO(與 Client 組員確認)：目前雙方確認後直接開始，尚無倒數／取消確認。
    // 先建立完整遊戲資料，才對外公布 PLAYING。
    std::array<PlayerSetup, 2> setup{};
    for (std::size_t i = 0; i < member.size(); ++i)
    {
        const auto& chosen = selections.at(member[i]);
        setup[i] = {member[i], chosen.first, chosen.second};
    }
    game.emplace(setup);
    state = RoomState::PLAYING;
    return true;
}

bool Room::can_rematch() const
{
    return state == RoomState::FINISHED && game && game->finished()
        && member[0] >= 0 && member[1] >= 0;
}

bool Room::request_rematch(int player_id)
{
    if (!can_rematch())
        return false;

    const auto player = selections.find(player_id);
    if (player == selections.end())
        return false;

    player->second.rematchReady = true;
    if (!selections.at(member[0]).rematchReady || !selections.at(member[1]).rematchReady)
        return true;

    for (const int id : member)
        selections.at(id) = PlayerSelection{};
    game.reset();
    state = RoomState::SELECTING;
    return true;
}
