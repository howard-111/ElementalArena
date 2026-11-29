#include "SelectionMessages.h"
#include "Protocol.h"
#include "Framing.h"

#include <array> // std::array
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
        const std::array<Vec2, 2> towardCorners{{{-1.f, -1.f}, {1.f, 1.f}}};
        for (int tick = 0; tick < 100; ++tick)
            room.game->advance(towardCorners, {});
        const auto& left = room.game->players()[0].position;
        const auto& right = room.game->players()[1].position;
        require(left.x == Game::player_radius && left.y == Game::player_radius,
                "left or top wall clipped player hitbox");
        require(right.x == Game::width - Game::player_radius &&
                right.y == Game::height - Game::player_radius,
                "right or bottom wall clipped player hitbox");
        require(!room.game->advance(towardCorners, {}),
                "pushing into both corners changed positions");

        Game combat({{{12, Element::FIRE, Element::WIND}, {99, Element::WATER, Element::EARTH}}});
        const std::array<std::optional<Vec2>, 2> rightShot{{Vec2{1.f, 0.f}, std::nullopt}};
        const std::array<std::optional<Vec2>, 2> miss{{Vec2{0.f, -1.f}, std::nullopt}};
        require(combat.advance({}, {}, miss), "firing did not change the snapshot");
        combat.advance({}, {}, rightShot);
        require(combat.projectiles().size() == 1, "cooldown allowed a second shot");
        for (int tick = 0; tick < 10; ++tick)
            combat.advance({}, {});
        require(combat.projectiles().empty() && combat.players()[1].hp == Game::initial_hp,
                "miss did not expire cleanly");

        for (int shot = 1; shot <= 5; ++shot)
        {
            combat.advance({}, {}, rightShot);
            for (int tick = 0; tick < 11; ++tick)
                combat.advance({}, {});
            require(combat.players()[1].hp == Game::initial_hp - shot * 20,
                    "projectile did not inflict exactly one hit");
        }
        require(combat.players()[0].hp == Game::initial_hp, "projectile hit its owner");
        require(combat.finished() && combat.winner() == 12, "lethal hit did not end the match");
        require(!combat.advance({}, {}, rightShot), "combat continued after match ended");

        Game skills({{{12, Element::WIND, Element::FIRE}, {99, Element::WATER, Element::EARTH}}});
        std::array<SkillDirections, 2> casts{};
        casts[0][0] = Vec2{1.f, 0.f};
        require(skills.advance({}, {}, {}, casts), "Q did not create a projectile");
        require(skills.players()[0].cooldowns[0] == 2.f && skills.players()[0].cooldowns[1] == 0.f,
                "Q also put E on cooldown");

        casts[0][1] = Vec2{1.f, 0.f};
        casts[1][0] = Vec2{0.f, -1.f};
        casts[1][1] = Vec2{0.f, -1.f};
        skills.advance({}, {}, {}, casts);
        const auto& spawned = skills.projectiles();
        require(spawned.size() == 4 && spawned[0].element == Element::WIND &&
                spawned[1].element == Element::FIRE && spawned[2].element == Element::WATER &&
                spawned[3].element == Element::EARTH,
                "cast did not use selected slot or cooldown rejected the wrong cast");
        skills.advance({}, {}, {}, casts);
        require(skills.projectiles().size() == 4, "cooldown allowed duplicate casts");

        for (int tick = 0; tick < 39; ++tick)
            skills.advance({}, {});
        require(skills.players()[1].hp == 30 && skills.projectiles().empty(),
                "two skill hits did not inflict 35 HP each");
        require(skills.players()[0].hp == 100, "skill misses caused damage");
        require(skills.players()[0].cooldowns[0] == 0.f && skills.players()[0].cooldowns[1] == 0.f,
                "skill cooldowns did not expire");
        require(skills.advance({}, {}, {}, casts) && skills.projectiles().size() == 4,
                "skills could not be reused after cooldown");

        Game combo({{{12, Element::WIND, Element::FIRE}, {99, Element::WATER, Element::EARTH}}});
        std::array<SkillDirections, 2> comboCasts{};
        comboCasts[0][2] = Vec2{1.f, 0.f};
        require(combo.advance({}, {}, {}, comboCasts), "R did not create a projectile");
        const auto& combined = combo.projectiles().front();
        require(combined.element == Element::WIND && combined.secondElement == Element::FIRE,
                "R did not use both equipped elements");
        require(combo.players()[0].cooldowns[0] == 0.f &&
                combo.players()[0].cooldowns[1] == 0.f && combo.players()[0].cooldowns[2] == 2.f,
                "R did not start its own cooldown");
        comboCasts[0][0] = Vec2{0.f, -1.f};
        comboCasts[0][1] = Vec2{0.f, -1.f};
        combo.advance({}, {}, {}, comboCasts);
        require(combo.projectiles().size() == 3 && combo.projectiles()[1].secondElement == Element::NONE &&
                combo.projectiles()[2].secondElement == Element::NONE,
                "R cooldown affected Q or E or allowed another R");
        for (int tick = 0; tick < 39; ++tick)
            combo.advance({}, {});
        require(combo.players()[1].hp == 65 && combo.players()[0].cooldowns[2] == 0.f,
                "combo did not hit once or its cooldown did not expire");

        Room rematch{2};
        require(rematch.add_player(12) && rematch.add_player(99), "rematch room setup failed");
        require(!rematch.request_rematch(12), "rematch allowed before combat");
        rematch.game = combat;
        rematch.state = RoomState::FINISHED;
        require(rematch.can_rematch() && !rematch.request_rematch(7), "rematch eligibility failed");
        require(rematch.request_rematch(12) && rematch.request_rematch(12) &&
                rematch.state == RoomState::FINISHED && rematch.game->finished(),
                "one player started a rematch");
        require(rematch.request_rematch(99) && rematch.state == RoomState::SELECTING &&
                !rematch.game && rematch.member[0] == 12 && rematch.member[1] == 99,
                "both votes did not reopen character selection");
        require(!rematch.selections.at(12).rematchReady &&
                rematch.selections.at(12).first == Element::NONE,
                "rematch retained a vote or selection");
        require(rematch.select_elements(12, Element::FIRE, Element::WATER) &&
                rematch.select_elements(99, Element::WIND, Element::EARTH) &&
                rematch.confirm_selection(12) && rematch.confirm_selection(99),
                "rematch could not start a new game");
        require(rematch.game->tick() == 0 && rematch.game->players()[1].hp == Game::initial_hp,
                "rematch retained tick or HP");
        rematch.remove_player(99);
        require(!rematch.can_rematch() && !rematch.request_rematch(12),
                "rematch was available after disconnect");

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
