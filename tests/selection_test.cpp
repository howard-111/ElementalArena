#include "SelectionMessages.h"
#include "Protocol.h"
#include "Framing.h"

#include <iostream>
#include <stdexcept>

void require(bool condition, const char* detail)
{
    if (!condition) throw std::runtime_error(detail);
}

// 走過實際 framing、共用解析器與 Server 訊息處理，不需要開 socket。
std::optional<nlohmann::json> send(Room& room, int player, const char* type,
                                  const nlohmann::json& payload)
{
    auto bytes = encode(make_message(type, payload).dump());
    std::string body;
    require(try_extract(bytes, body), "frame extraction failed");
    return handle_selection_message(room, player, parse_message(body));
}

int main()
{
    try
    {
        Room room{1};
        const auto choose = nlohmann::json{{"first", "FIRE"}, {"second", "WIND"}};
        const auto empty = nlohmann::json::object();
        auto rejected = [&](int player, const char* type, const nlohmann::json& payload,
                            const char* code) {
            const auto result = send(room, player, type, payload);
            require(result && result->at("type") == "ERROR" &&
                    result->at("payload").at("code") == code, "unexpected error response");
        };
        require(room.add_player(12), "first join failed");
        rejected(12, "SELECT_ELEMENTS", choose, "INVALID_STATE");
        require(room.add_player(35), "second join failed");
        require(room.state == RoomState::SELECTING, "selection did not start");
        require(!room.game, "game initialized before confirmation");
        require(!room.add_player(99), "full room accepted player");
        rejected(99, "SELECT_ELEMENTS", choose, "NOT_IN_ROOM");
        rejected(12, "CONFIRM_SELECTION", empty, "CONFIRM_REJECTED");
        rejected(12, "SELECT_ELEMENTS", empty, "INVALID_PAYLOAD");
        rejected(12, "SELECT_ELEMENTS", {{"first", 42}, {"second", "WIND"}}, "INVALID_ELEMENTS");
        rejected(12, "SELECT_ELEMENTS", {{"first", "NONE"}, {"second", "WIND"}}, "INVALID_ELEMENTS");
        rejected(12, "SELECT_ELEMENTS", {{"first", "fire"}, {"second", "WIND"}}, "INVALID_ELEMENTS");
        rejected(12, "SELECT_ELEMENTS", {{"first", "FIRE"}, {"second", "FIRE"}}, "INVALID_ELEMENTS");
        rejected(12, "SELECT_ELEMENTS", {{"first", "FIRE"}, {"second", "WIND"}, {"player_id", 35}}, "INVALID_PAYLOAD");
        require(!send(room, 12, "SELECT_ELEMENTS", choose), "valid selection rejected");
        rejected(12, "SELECT_ELEMENTS", {{"first", "WATER"}, {"second", "WATER"}}, "INVALID_ELEMENTS");
        require(room.selections.at(12).first == Element::FIRE, "failed input mutated selection");
        require(room.selections.at(35).first == Element::NONE, "changed other player's selection");
        rejected(12, "CONFIRM_SELECTION", {{"player_id", 35}}, "INVALID_PAYLOAD");
        require(!send(room, 12, "CONFIRM_SELECTION", empty), "confirmation failed");
        require(room.state == RoomState::SELECTING, "started before both confirmed");
        rejected(12, "SELECT_ELEMENTS", choose, "SELECTION_LOCKED");
        rejected(12, "CONFIRM_SELECTION", empty, "CONFIRM_REJECTED");
        require(room.remove_player(35), "leave failed");
        require(room.state == RoomState::WAITING && room.selections.count(35) == 0,
                "leave did not clean room");
        require(!room.selections.at(12).confirmed &&
                room.selections.at(12).first == Element::NONE, "remaining selection not reset");
        require(room.add_player(99), "replacement failed");
        require(!send(room, 12, "SELECT_ELEMENTS", choose), "reselection failed");
        require(!send(room, 99, "SELECT_ELEMENTS", {{"first", "WATER"}, {"second", "EARTH"}}), "second selection failed");
        require(!send(room, 12, "CONFIRM_SELECTION", empty), "first confirm failed");
        require(!room.game, "game initialized after only one confirmation");
        require(!send(room, 99, "CONFIRM_SELECTION", empty), "second confirm failed");
        require(room.state == RoomState::PLAYING, "both confirmed but not playing");
        rejected(99, "SELECT_ELEMENTS", choose, "INVALID_STATE");
        rejected(99, "CONFIRM_SELECTION", empty, "INVALID_STATE");
        require(room.game.has_value(), "PLAYING without initialized game");
        const auto& initial = room.game->players();
        require(initial[0].player_id == 12 && initial[1].player_id == 99, "wrong game player IDs");
        require(initial[0].position.x == 320 && initial[1].position.x == 960 &&
                initial[0].position.y == 360 && initial[1].position.y == 360, "wrong spawn positions");
        require(initial[0].aim.x == 1 && initial[1].aim.x == -1 &&
                initial[0].aim.y == 0 && initial[1].aim.y == 0, "wrong initial aim");
        require(initial[0].first == Element::FIRE && initial[0].second == Element::WIND &&
                initial[1].first == Element::WATER && initial[1].second == Element::EARTH, "loadout not copied");
        for (const auto& player : initial)
        {
            require(player.hp == 100 && player.max_hp == 100, "wrong initial HP");
            for (float cooldown : player.cooldowns)
                require(cooldown == 0, "initial cooldown not ready");
        }
        require(room.game->tick() == 0, "initial tick is not zero");
        Room independent{2};
        require(!independent.game, "game shared across rooms");
        require(room.remove_player(99) && room.state == RoomState::FINISHED, "disconnect did not finish game");
        require(!room.add_player(100), "new player entered initialized match");
        require(room.remove_player(12) && room.state == RoomState::WAITING && !room.game,
                "empty room retained old game");
        require(room.add_player(100) && room.add_player(101), "empty room not reusable");
        require(room.select_elements(100, Element::EARTH, Element::FIRE) &&
                room.select_elements(101, Element::WIND, Element::WATER), "new game selection failed");
        require(room.confirm_selection(100) && room.confirm_selection(101), "new game confirmation failed");
        require(room.game->players()[0].player_id == 100 && room.game->tick() == 0,
                "new game inherited old state");
        std::cout << "PASS: selection protocol and room lifecycle\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
