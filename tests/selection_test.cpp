#include "SelectionMessages.h"
#include "Protocol.h"
#include "Framing.h"

#include <array> // std::array
#include <algorithm> // std::min_element
#include <cmath> // std::abs, std::hypot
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

        const std::array<Vec2, 2> opponentLeft{{{}, {-1.f, 0.f}}};
        const std::array<Vec2, 2> forward{{{1.f, 0.f}, {}}};
        const std::array<std::optional<Vec2>, 2> incoming{{std::nullopt, Vec2{-1.f, 0.f}}};
        std::array<SkillCasts, 2> firstSkill{};
        firstSkill[0][0] = Vec2{1.f, 0.f};
        std::array<SkillCasts, 2> secondSkill{};
        secondSkill[0][1] = Vec2{1.f, 0.f};

        Game wind({{{12, Element::WIND, Element::FIRE}, {99, Element::WATER, Element::FIRE}}});
        require(wind.advance({}, {}, {}, firstSkill) && wind.projectiles().size() == 1 &&
                wind.projectiles().front().is_wind_blade() && wind.projectiles().front().position.x == 385.f &&
                wind.players()[0].cooldowns[0] == 2.f && wind.players()[0].cooldowns[1] == 0.f,
                "wind did not launch a fast blade on its own slot");
        for (int tick = 0; tick < 39; ++tick)
            wind.advance({}, {}, {}, firstSkill);
        require(wind.players()[1].hp == 70 && wind.projectiles().empty(),
                "wind blade did not hit exactly once or an early recast bypassed cooldown");
        require(wind.advance({}, {}, {}, firstSkill) && wind.projectiles().size() == 1,
                "wind blade could not be recast when ready");

        Game fire({{{12, Element::WIND, Element::FIRE}, {99, Element::WATER, Element::EARTH}}});
        for (int tick = 0; tick < 44; ++tick)
            fire.advance(opponentLeft, {});
        require(fire.advance({}, {}, {}, secondSkill) && fire.projectiles().empty() &&
                fire.players()[0].flame && fire.players()[0].cooldowns[0] == 0.f &&
                fire.players()[0].cooldowns[1] == 3.f && fire.players()[1].hp == 100,
                "fire did not start on E or damaged an opponent too far away");
        const auto fireStart = fire.tick();
        for (int tick = 0; tick < 4; ++tick)
            fire.advance(forward, {}, {}, secondSkill);
        require(fire.players()[0].position.x == 360.f && fire.players()[1].hp == 94 &&
                fire.players()[0].flame->startTick == fireStart,
                "fire did not follow its moving caster or was restarted during its duration");
        const std::array<std::optional<Vec2>, 2> lookUp{{Vec2{0.f, -1.f}, std::nullopt}};
        fire.advance({}, lookUp);
        while (fire.tick() < fireStart + 8)
            fire.advance({}, {});
        require(fire.players()[0].flame->direction.y == -1.f && fire.players()[1].hp == 94,
                "fire continued to damage the old target after turning away");
        const std::array<std::optional<Vec2>, 2> lookRight{{Vec2{1.f, 0.f}, std::nullopt}};
        fire.advance({}, lookRight);
        while (fire.tick() < fireStart + Game::flame_ticks - 1)
            fire.advance({}, {});
        require(fire.players()[1].hp == 76 && fire.players()[0].hp == 100 && fire.players()[0].flame,
                "fire pulse interval or duration is wrong");
        require(fire.advance({}, {}) && !fire.players()[0].flame &&
                fire.players()[0].cooldowns[1] == 3.f && fire.players()[1].hp == 76,
                "fire did not expire into its cooldown");

        Game water({{{12, Element::WATER, Element::FIRE}, {99, Element::EARTH, Element::WIND}}});
        require(!water.advance({}, {}, {}, firstSkill) && water.players()[0].cooldowns[0] == 0.f,
                "healing at full HP used its cooldown");
        const auto takeBasicHit = [&] {
            water.advance({}, {}, incoming);
            for (int tick = 0; tick < 11; ++tick)
                water.advance({}, {});
        };
        takeBasicHit();
        require(water.players()[0].hp == 80 && water.advance({}, {}, {}, firstSkill) &&
                water.players()[0].hp == 100 && water.players()[1].hp == 100 &&
                water.projectiles().empty() && water.players()[0].healEffectTicks == Game::heal_effect_ticks &&
                water.players()[0].cooldowns[0] == 8.f,
                "heal exceeded max HP, had no effect, or spawned a projectile");
        const auto healTick = water.tick();
        takeBasicHit();
        water.advance({}, {}, {}, firstSkill);
        require(water.players()[0].hp == 80 && water.players()[0].healEffectTicks == 0,
                "healing was allowed during cooldown or its effect did not fade");
        takeBasicHit();
        while (water.tick() < healTick + 159)
            water.advance({}, {});
        water.advance({}, {}, {}, firstSkill);
        require(water.players()[0].hp == 85 && water.players()[0].cooldowns[0] == 8.f,
                "the second heal did not restore 25 HP when its cooldown expired");

        Game sand({{{12, Element::WIND, Element::EARTH}, {99, Element::WIND, Element::EARTH}}});
        std::array<SkillCasts, 2> sandCasts{};
        sandCasts[0][2] = Vec2{1.f, 0.f};
        require(sand.advance({}, {}, {}, sandCasts) && sand.sand_walls().size() == 1 &&
                sand.projectiles().empty(), "reverse sand combo did not create a wall");
        const auto& wall = sand.sand_walls().front();
        require(std::abs(wall.apex.x - 420.f) < 0.01f && wall.apex.y == 360.f &&
                wall.normal.x == 1.f && wall.expireTick == sand.tick() + 60 &&
                Game::sand_wall_width() > 300.f,
                "sand wall placement, span or lifespan is wrong");

        const std::array<std::optional<Vec2>, 2> opposedShots{{Vec2{1.f, 0.f}, Vec2{-1.f, 0.f}}};
        sandCasts[0][0] = Vec2{1.f, 0.f};
        sandCasts[1][0] = Vec2{-1.f, 0.f};
        sand.advance({}, {}, opposedShots, sandCasts);
        for (int tick = 0; tick < 18; ++tick)
            sand.advance({}, {});
        require(sand.sand_walls().size() == 1 && sand.projectiles().empty() &&
                sand.players()[0].hp == Game::initial_hp && sand.players()[1].hp == 50,
                "sand wall did not block incoming basics and wind blades while letting outgoing shots pass");

        const std::array<Vec2, 2> backward{{{-1.f, 0.f}, {}}};
        for (int tick = 0; tick < 13; ++tick)
            sand.advance(forward, {});
        const float insideWall = wall.apex.x - Game::sand_wall_thickness / 2.f - Game::player_radius;
        const float outsideWall = wall.apex.x + Game::sand_wall_thickness / 2.f + Game::player_radius;
        require(std::abs(sand.players()[0].position.x - insideWall) < 0.02f,
                "wall caster crossed the inside face of the wall");
        for (int tick = 0; tick < 13; ++tick)
            sand.advance(backward, {});
        std::array<SkillCasts, 2> wallOnly{};
        wallOnly[0][2] = Vec2{1.f, 0.f};
        while (sand.tick() < 60)
            sand.advance({}, {}, {}, wallOnly);
        require(sand.sand_walls().size() == 1, "sand wall expired early or could be recast");
        require(sand.advance({}, {}, incoming) && sand.sand_walls().empty(),
                "sand wall did not vanish when its lifetime ended");
        for (int tick = 0; tick < 12; ++tick)
            sand.advance({}, {});
        require(sand.players()[0].hp == 80, "expired sand wall still blocked incoming shots");

        const std::array<Vec2, 2> down{{{0.f, 1.f}, {}}};
        const std::array<Vec2, 2> up{{{0.f, -1.f}, {}}};
        const auto goAroundSandWall = [&](Game& game) {
            for (int tick = 0; tick < 2; ++tick)
                game.advance(backward, {});
            for (int tick = 0; tick < 18; ++tick)
                game.advance(down, {});
            for (int tick = 0; tick < 15; ++tick)
                game.advance(forward, {});
            for (int tick = 0; tick < 18; ++tick)
                game.advance(up, {});
            require(game.players()[0].position.x == 450.f && game.players()[0].position.y == 360.f,
                    "the sand wall blocked movement past its end");
        };

        Game sandFront({{{12, Element::EARTH, Element::WIND}, {99, Element::FIRE, Element::WATER}}});
        for (int tick = 0; tick < 42; ++tick)
            sandFront.advance(opponentLeft, {});
        sandFront.advance({}, {}, {}, wallOnly);
        goAroundSandWall(sandFront);
        sandFront.advance({}, {}, incoming);
        sandFront.advance({}, {});
        require(sandFront.players()[0].hp == 80 && sandFront.sand_walls().size() == 1,
                "a target in front of the active wall could not be hit");

        Game sandEdge({{{12, Element::EARTH, Element::WIND}, {99, Element::FIRE, Element::WATER}}});
        sandEdge.advance({}, {}, {}, wallOnly);
        for (int tick = 0; tick < 2; ++tick)
            sandEdge.advance(backward, {});
        const std::array<Vec2, 2> alongEdge{{{0.f, 1.f}, {0.f, 1.f}}};
        for (int tick = 0; tick < 14; ++tick)
            sandEdge.advance(alongEdge, {});
        // y = 500 lies outside the old flat wall, but within the longer curve.
        sandEdge.advance({}, {}, incoming);
        for (int tick = 0; tick < 12; ++tick)
            sandEdge.advance({}, {});
        require(sandEdge.players()[0].hp == 100 && sandEdge.projectiles().empty(),
                "the new curved edge did not stop an off-center shot");

        Game sandCrossed({{{12, Element::EARTH, Element::WIND}, {99, Element::FIRE, Element::WATER}}});
        for (int tick = 0; tick < 58; ++tick)
            sandCrossed.advance(opponentLeft, {});
        sandCrossed.advance({}, {}, {}, wallOnly);
        goAroundSandWall(sandCrossed);
        const std::array<std::optional<Vec2>, 2> opponentOutgoing{{std::nullopt, Vec2{1.f, 0.f}}};
        sandCrossed.advance({}, {}, opponentOutgoing);
        sandCrossed.advance({}, {});
        require(sandCrossed.players()[0].hp == 80,
                "one-way wall used ownership instead of shot direction");

        Game sandSurf({{{12, Element::EARTH, Element::WIND}, {99, Element::WATER, Element::WIND}}});
        for (int tick = 0; tick < 49; ++tick)
            sandSurf.advance(opponentLeft, {});
        sandSurf.advance({}, {}, {}, wallOnly);
        for (int tick = 0; tick < 4; ++tick)
            sandSurf.advance(opponentLeft, {});
        require(std::abs(sandSurf.players()[1].position.x - outsideWall) < 0.02f,
                "an opponent walked through the front of the wall");
        const std::array<Vec2, 2> opponentRight{{{}, {1.f, 0.f}}};
        for (int tick = 0; tick < 3; ++tick)
            sandSurf.advance(opponentRight, {});
        std::array<SkillCasts, 2> surfIntoWall{};
        surfIntoWall[1][2] = Vec2{-1.f, 0.f};
        sandSurf.advance({}, {}, {}, surfIntoWall);
        for (int tick = 0; tick < 4; ++tick)
            sandSurf.advance({}, {});
        require(std::abs(sandSurf.players()[1].position.x - outsideWall) < 0.02f &&
                sandSurf.players()[1].surfing && sandSurf.players()[0].hp == 100,
                "the surf dash crossed the wall");

        Game sandKnockback({{{12, Element::EARTH, Element::WIND}, {99, Element::FIRE, Element::WATER}}});
        for (int tick = 0; tick < 58; ++tick)
            sandKnockback.advance(opponentLeft, {});
        sandKnockback.advance({}, {}, {}, wallOnly);
        std::array<SkillCasts, 2> knockIntoWall{};
        knockIntoWall[0][0] = Vec2{1.f, 0.f};
        sandKnockback.advance({}, {}, {}, knockIntoWall);
        for (int tick = 0; tick < 7; ++tick)
            sandKnockback.advance({}, {});
        require(sandKnockback.players()[1].hp == 75 &&
                std::abs(sandKnockback.players()[1].position.x - insideWall) < 0.02f,
                "earth spike knockback went through the wall");

        Game sandOverlap({{{12, Element::EARTH, Element::WIND}, {99, Element::FIRE, Element::WATER}}});
        for (int tick = 0; tick < 53; ++tick)
            sandOverlap.advance(opponentLeft, {});
        sandOverlap.advance({}, {}, {}, wallOnly);
        sandOverlap.advance(opponentLeft, {});
        require(sandOverlap.players()[1].position.x == 430.f,
                "movement crossed deeper into a wall that spawned overlapping a player");
        for (int tick = 0; tick < 3; ++tick)
            sandOverlap.advance(opponentRight, {});
        require(sandOverlap.players()[1].position.x == 460.f,
                "a wall that spawned overlapping an opponent trapped them");

        Game earth({{{12, Element::WATER, Element::EARTH}, {99, Element::FIRE, Element::WIND}}});
        for (int tick = 0; tick < 49; ++tick)
            earth.advance(opponentLeft, {});

        std::array<SkillCasts, 2> spikeCast{};
        spikeCast[0][1] = Vec2{1.f, 0.f};
        require(earth.advance({}, {}, {}, spikeCast) && earth.projectiles().empty() &&
                earth.earth_spikes().size() == 1 && earth.earth_spikes().front().position.x == 320.f &&
                earth.earth_spikes().front().position.y == 360.f &&
                earth.players()[0].cooldowns[0] == 0.f && earth.players()[0].cooldowns[1] == 2.f,
                "E did not start the earth spikes at the caster with its own cooldown");
        const auto castTick = earth.tick();
        const auto firstImpact = earth.earth_spikes().front().impactTick;
        earth.advance({}, {});
        earth.advance({}, {});
        const auto earlySpikes = earth.earth_spikes();
        require(earlySpikes.size() == 2 && earlySpikes[1].position.x == 364.f &&
                firstImpact == castTick + 4 && earlySpikes[1].impactTick == firstImpact + 2,
                "earth spike previews did not advance outwards before their scheduled impacts");
        for (int tick = 0; tick < 7; ++tick)
            earth.advance({}, {});
        require(earth.players()[1].hp == 100,
                "earth spikes damaged the opponent before reaching them");
        earth.advance({}, {});
        require(earth.players()[1].hp == 75 && earth.players()[1].position.x == 515.f &&
                earth.players()[0].hp == Game::initial_hp,
                "earth spikes did not push and damage only the opponent");
        for (int tick = 0; tick < 4; ++tick)
            earth.advance({}, {});
        require(earth.earth_spikes().back().position.x == 540.f && earth.players()[1].hp == 75 &&
                earth.players()[1].position.x == 515.f,
                "earth spikes exceeded their range or hit the same opponent more than once");
        for (int tick = 0; tick < 6; ++tick)
            earth.advance({}, {});
        require(earth.earth_spikes().empty(), "earth spikes remained after the last impact expired");

        Game earthEdge({{{12, Element::EARTH, Element::FIRE}, {99, Element::WIND, Element::WATER}}});
        for (int tick = 0; tick < 95; ++tick)
            earthEdge.advance(forward, {});
        spikeCast = {};
        spikeCast[0][0] = Vec2{1.f, 0.f};
        earthEdge.advance({}, {}, {}, spikeCast);
        require(earthEdge.earth_spikes().size() == 1 &&
                earthEdge.earth_spikes().front().position.x == Game::width - Game::player_radius,
                "an outward cast at the edge failed to start at the caster");
        for (int tick = 0; tick < 10; ++tick)
        {
            earthEdge.advance({}, {});
            const auto spikes = earthEdge.earth_spikes();
            require(spikes.empty() || (spikes.size() == 1 &&
                    spikes.front().position.x == Game::width - Game::player_radius),
                    "the earth spike chain extended past the arena boundary");
        }

        Game steamImpact({{{12, Element::FIRE, Element::WATER}, {99, Element::EARTH, Element::WIND}}});
        const std::array<Vec2, 2> approach{{{}, {-1.f, 0.f}}};
        for (int tick = 0; tick < 21; ++tick)
            steamImpact.advance(approach, {});

        std::array<SkillCasts, 2> forwardR{};
        forwardR[0][2] = Vec2{1.f, 0.f};
        steamImpact.advance({}, {}, {}, forwardR);
        for (int tick = 0; tick < 10; ++tick)
            steamImpact.advance({}, {});
        require(steamImpact.projectiles().empty() && steamImpact.steam_clouds().size() == 1,
                "steam impact did not make a cloud");
        require(steamImpact.vision_obscured(1) && steamImpact.players()[1].hp == Game::initial_hp,
                "steam impact failed to obscure without dealing damage");

        Game steamRange({{{12, Element::WATER, Element::FIRE}, {99, Element::EARTH, Element::WIND}}});
        const std::array<Vec2, 2> retreat{{{}, {1.f, 0.f}}};
        for (int tick = 0; tick < 3; ++tick)
            steamRange.advance(retreat, {});
        steamRange.advance({}, {}, {}, forwardR);
        for (int tick = 0; tick < 11; ++tick)
            steamRange.advance({}, {});
        require(steamRange.steam_clouds().size() == 1 &&
                steamRange.steam_clouds().front().position.x == 800.f &&
                !steamRange.vision_obscured(1), "range-end steam did not use the reversed element pair");
        steamRange.advance(approach, {});
        require(steamRange.vision_obscured(1), "entering cloud did not obscure opponent");
        const std::array<Vec2, 2> leaveCloud{{{1.f, 0.f}, {1.f, 0.f}}};
        for (int tick = 0; tick < 37; ++tick)
            steamRange.advance(leaveCloud, {});
        require(!steamRange.vision_obscured(1) && !steamRange.vision_obscured(0) &&
                steamRange.players()[0].position.x == 690.f,
                "leaving steam did not restore vision or the caster was obscured");
        for (int tick = 0; tick < 41; ++tick)
            steamRange.advance({}, {});
        require(!steamRange.steam_clouds().empty(), "steam expired too early");
        require(steamRange.advance({}, {}) && steamRange.steam_clouds().empty(),
                "steam did not expire or stationary expiry did not produce a snapshot");

        // At x=540, y=510 the opponent is far from the center line but inside the arc.
        Game waveHit({{{12, Element::FIRE, Element::WIND}, {99, Element::EARTH, Element::WATER}}});
        for (int tick = 0; tick < 42; ++tick)
            waveHit.advance(approach, {});
        const std::array<Vec2, 2> moveDown{{{}, {0.f, 1.f}}};
        for (int tick = 0; tick < 15; ++tick)
            waveHit.advance(moveDown, {});

        require(waveHit.advance({}, {}, {}, forwardR) && waveHit.fire_waves().size() == 1 &&
                waveHit.projectiles().empty() && waveHit.fire_waves().front().radius == 45.f,
                "fire and wind did not launch a forward arc");
        for (int tick = 0; tick < 7; ++tick)
            waveHit.advance({}, {});
        require(waveHit.players()[1].hp == 45 && waveHit.players()[0].hp == Game::initial_hp,
                "fire wave did not hit the off-center opponent exactly once");
        require(waveHit.fire_waves().front().radius == 360.f &&
                waveHit.advance({}, {}) && waveHit.fire_waves().empty(),
                "fire wave range or removal was not synchronized");

        Game waveMiss({{{12, Element::WIND, Element::FIRE}, {99, Element::EARTH, Element::WATER}}});
        for (int tick = 0; tick < 46; ++tick)
            waveMiss.advance(approach, {});
        for (int tick = 0; tick < 24; ++tick)
            waveMiss.advance(moveDown, {});
        require(waveMiss.advance({}, {}, {}, forwardR) && waveMiss.fire_waves().size() == 1,
                "wind and fire did not launch the same arc");
        for (int tick = 0; tick < 8; ++tick)
            waveMiss.advance({}, {});
        require(waveMiss.players()[1].hp == Game::initial_hp,
                "fire wave hit a player beyond the side of the arc");

        Game meteor({{{12, Element::EARTH, Element::FIRE}, {99, Element::WIND, Element::WATER}}});
        require(meteor.advance({}, {}, {}, forwardR) && meteor.meteor_zones().size() == 5 &&
                meteor.projectiles().empty(), "earth and fire did not create five meteor warnings");

        const auto radius = Game::meteor_radius();
        constexpr float pi = 3.141592654f;
        const auto coverage = 5 * pi * radius * radius / (Game::width * Game::height);
        require(std::abs(coverage - 0.25f) < 0.001f, "meteors did not cover one quarter of the arena");
        const auto distance = [](Vec2 a, Vec2 b) {
            return std::hypot(a.x - b.x, a.y - b.y);
        };
        const auto& zones = meteor.meteor_zones();
        const auto impact = zones.front().impactTick;
        const auto expiry = zones.front().expireTick;
        require(impact - meteor.tick() == 20 && expiry - impact == 80,
                "unexpected meteor warning or burning duration");

        for (std::size_t i = 0; i < zones.size(); ++i)
        {
            const auto center = zones[i].position;
            require(center.x >= radius && center.x <= Game::width - radius &&
                    center.y >= radius && center.y <= Game::height - radius,
                    "meteor zone crossed the arena boundary");
            for (std::size_t j = 0; j < i; ++j)
                require(distance(center, zones[j].position) >= 2 * radius, "meteor zones overlap");
        }

        std::array<Vec2, 2> destinations{};
        for (std::size_t i = 0; i < destinations.size(); ++i)
        {
            const auto position = meteor.players()[i].position;
            const auto nearest = std::min_element(zones.begin(), zones.end(),
                [&](const auto& a, const auto& b) {
                    return distance(a.position, position) < distance(b.position, position);
                });
            destinations[i] = nearest->position;
        }

        std::optional<std::uint64_t> firstBurnTick;
        while (meteor.tick() + 1 < expiry)
        {
            std::array<Vec2, 2> move{};
            for (std::size_t i = 0; i < move.size(); ++i)
            {
                const auto position = meteor.players()[i].position;
                const auto center = destinations[i];
                if (distance(center, position) > radius - 5.f)
                    move[i] = {center.x - position.x, center.y - position.y};
            }
            meteor.advance(move, {});
            if (!firstBurnTick && meteor.tick() >= impact &&
                distance(destinations[1], meteor.players()[1].position) <= radius)
                firstBurnTick = meteor.tick();

            const auto intervals = firstBurnTick
                ? (meteor.tick() - *firstBurnTick + (*firstBurnTick == impact ? 0 : 1)) / 20
                    + (*firstBurnTick == impact ? 1 : 0)
                : 0;
            require(meteor.players()[1].hp == Game::initial_hp - static_cast<int>(intervals) * 5,
                    "meteor damage did not tick once per second of exposure");
            require(meteor.players()[0].hp == Game::initial_hp, "meteor damaged its caster");
        }
        require(firstBurnTick && meteor.players()[1].hp < Game::initial_hp &&
                distance(destinations[0], meteor.players()[0].position) <= radius,
                "players did not reach the zones");
        require(meteor.advance({}, {}) && meteor.meteor_zones().empty(),
                "burning zones did not disappear after their lifetime");

        Game surf({{{12, Element::WIND, Element::WATER}, {99, Element::FIRE, Element::EARTH}}});
        const std::array<Vec2, 2> steerLeft{{{-1.f, 0.f}, {}}};
        require(surf.advance(steerLeft, {}, {}, forwardR) && surf.players()[0].surfing &&
                surf.players()[0].position.x == 345.f,
                "surf did not start toward the aim while ignoring WASD");
        std::array<SkillCasts, 2> surfSkill{};
        surfSkill[0][0] = Vec2{0.f, -1.f};
        const std::array<std::optional<Vec2>, 2> shootUp{{Vec2{0.f, -1.f}, std::nullopt}};
        surf.advance(steerLeft, shootUp, shootUp, surfSkill);
        require(surf.players()[0].position.x == 345.f && surf.players()[0].position.y == 335.f &&
                surf.projectiles().size() == 2,
                "surf did not steer toward new aim or blocked a basic attack or skill");

        const std::array<std::optional<Vec2>, 2> aimRight{{Vec2{1.f, 0.f}, std::nullopt}};
        surf.advance(steerLeft, aimRight);
        for (int tick = 0; tick < 27; ++tick)
            surf.advance(steerLeft, {});
        require(surf.players()[0].position.x > surf.players()[1].position.x &&
                surf.players()[1].hp == 70, "surf did not register contact damage");

        const std::array<std::optional<Vec2>, 2> aimLeft{{Vec2{-1.f, 0.f}, std::nullopt}};
        surf.advance({}, aimLeft);
        while (surf.tick() < 60)
            surf.advance({}, {});
        require(surf.players()[0].surfing && surf.players()[1].hp == 70,
                "surf ended early or damaged the same opponent twice");
        const auto endX = surf.players()[0].position.x;
        surf.advance(steerLeft, {}, {}, forwardR);
        require(!surf.players()[0].surfing && surf.players()[0].position.x == endX - 10.f &&
                surf.players()[0].cooldowns[2] == 2.f,
                "surf did not end, restore WASD, or start cooldown after 60 ticks");
        while (surf.tick() < 100)
            surf.advance({}, {});
        surf.advance({}, {}, {}, forwardR);
        require(surf.players()[0].surfing, "surf could not restart after cooldown");

        Game mud({{{12, Element::WATER, Element::EARTH}, {99, Element::FIRE, Element::WIND}}});
        const std::array<Vec2, 2> bothDown{{{0.f, 1.f}, {0.f, 1.f}}};
        require(mud.advance(bothDown, {}, {}, forwardR) && mud.projectiles().empty() &&
                mud.players()[0].mudSlowTicks == 0 && mud.players()[1].mudSlowTicks == 100 &&
                mud.players()[0].position.y == 370.f && mud.players()[1].position.y == 365.f,
                "mud was not global, did not start immediately, or affected its caster");
        mud.advance({}, {}, {}, forwardR);
        require(mud.players()[1].mudSlowTicks == 99, "mud could be refreshed during cooldown");
        while (mud.tick() < 100)
            mud.advance({}, {});
        require(mud.players()[1].mudSlowTicks == 1 && mud.players()[1].hp == Game::initial_hp,
                "mud did not last 100 ticks or dealt damage");
        require(mud.advance(bothDown, {}) && mud.players()[1].mudSlowTicks == 0 &&
                mud.players()[0].position.y == 380.f && mud.players()[1].position.y == 375.f,
                "walking speed did not recover when mud expired");
        while (mud.tick() < 140)
            mud.advance({}, {});
        require(mud.advance({}, {}, {}, forwardR) && mud.players()[1].mudSlowTicks == 100,
                "mud could not be cast again after cooldown");

        Game mudAndSurf({{{12, Element::EARTH, Element::WATER}, {99, Element::WIND, Element::WATER}}});
        auto simultaneous = forwardR;
        simultaneous[1][2] = Vec2{-1.f, 0.f};
        mudAndSurf.advance({}, {}, {}, simultaneous);
        require(mudAndSurf.players()[1].surfing && mudAndSurf.players()[1].position.x == 947.5f &&
                mudAndSurf.players()[1].mudSlowTicks == 100 && mudAndSurf.players()[0].mudSlowTicks == 0,
                "reversed mud pair did not affect surfing on the same tick");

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
