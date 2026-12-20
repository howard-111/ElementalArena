#include "ArenaWindow.h"
#include "SnapshotInterpolator.h" // RenderPose, SnapshotInterpolator

#include "Framing.h" // encode, try_extract
#include "Protocol.h" // make_message, parse_message

#include <SFML/Graphics.hpp> // RenderWindow, shapes, view, events, mouse
#include <cstdint> // std::uint8_t
#include <algorithm> // std::clamp, std::find, std::max, std::min
#include <vector> // std::vector
#include <array> // std::array
#include <cerrno> // errno, EINTR, EAGAIN, EWOULDBLOCK
#include <cmath> // std::atan2, std::cos, std::hypot, std::sin
#include <filesystem> // std::filesystem::exists
#include <system_error> // std::error_code
#include <map> // std::map
#include <set> // std::set
#include <optional> // std::optional
#include <stdexcept> // std::runtime_error
#include <string> // std::string
#include <sys/socket.h> // recv, MSG_DONTWAIT
#include <unistd.h> // close
#include <chrono> // steady_clock, seconds, milliseconds

bool send_frame(int fd, const std::vector<unsigned char>& frame);

namespace {

using Key = sf::Keyboard::Key;
using Json = nlohmann::json;

constexpr std::array<const char*, 4> elements{"FIRE", "WATER", "EARTH", "WIND"};
const std::array<sf::Color, 4> elementColors{
    sf::Color(230, 91, 72), sf::Color(75, 146, 236),
    sf::Color(203, 155, 86), sf::Color(92, 198, 149)
};

constexpr float hudHeight = 84.f;

sf::Color element_color(const std::string& element, sf::Color fallback)
{
    const auto match = std::find(elements.begin(), elements.end(), element);
    return match == elements.end() ? fallback : elementColors[match - elements.begin()];
}

bool load_interface_font(sf::Font& font)
{
    constexpr std::array<const char*, 4> paths{
        "/System/Library/Fonts/Supplemental/Arial.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
    };
    for (const auto* path : paths)
    {
        std::error_code error;
        if (std::filesystem::exists(path, error) && font.openFromFile(path))
            return true;
    }
    return false;
}

struct VisibleWindBlade {
    sf::Vector2f direction;
    float radius;
};

struct RenderedProjectile {
    sf::Vector2f position;
    bool skill;
    sf::Color color;
    std::optional<sf::Color> outline;
    std::optional<VisibleWindBlade> blade;
    std::optional<std::uint64_t> id;
    int ownerId = -1;
    std::uint64_t shotId = 0;
    sf::Vector2f direction{};
};

struct LocalShotPrediction {
    std::uint64_t shotId;
    sf::Vector2f origin;
    sf::Vector2f direction;
    SnapshotInterpolator::Clock::time_point firedAt;
    std::optional<SnapshotInterpolator::Clock::time_point> correctionAt;
    sf::Vector2f correction{};
};

struct VisibleSteam {
    sf::Vector2f position;
    float radius;
};

struct VisibleFireWave {
    sf::Vector2f origin;
    sf::Vector2f direction;
    float radius;
    float halfAngle;
    float thickness;
};

struct VisibleFlame {
    sf::Vector2f direction;
    float range;
    float halfAngle;
    unsigned age;
};

struct VisibleMeteor {
    sf::Vector2f position;
    float radius;
    unsigned impactIn;
    unsigned burnAge;
};

struct VisibleSandWall {
    sf::Vector2f apex;
    sf::Vector2f normal;
    float width;
    float thickness;
    float radius;
    float halfAngle;
};

struct VisibleEarthSpike {
    sf::Vector2f position;
    float radius;
    unsigned impactIn;
};

struct ArenaState {
    std::string phase = "CONNECTING";
    bool lobbyEnabled = false;
    bool lobbyActionPending = false;
    std::string error;
    int roomId = 0;
    std::size_t roomPlayers = 0;
    std::size_t offlinePlayers = 0;
    int reconnectSeconds = 0;
    std::size_t roomCapacity = 2;
    int matchSize = 2;
    bool teamMode = false;
    int localTeam = -1;
    bool confirmed = false;
    std::size_t confirmedPlayers = 0;
    bool confirmationPending = false;
    int first = -1;
    int second = -1;
    sf::Vector2f arenaSize{1280.f, 720.f};
    float playerRadius = 15.f;
    float projectileRadius = 4.f;
    float fireballRadius = 8.f;
    std::array<std::string, 3> skillElements{};
    std::array<float, 3> skillCooldowns{};
    bool combatEnded = false;
    bool rematchAvailable = false;
    bool rematchReady = false;
    std::optional<int> winner;
    std::optional<int> winnerTeam;
    std::map<int, int> teams;
    std::map<int, int> hp;
    std::map<int, int> maxHp;
    std::vector<RenderedProjectile> projectiles;
    std::vector<LocalShotPrediction> localShots;
    std::uint64_t processedShotId = 0;
    SnapshotInterpolator::Clock::time_point nextPredictedFire{};
    SnapshotInterpolator::Clock::time_point lastSnapshotReceived{};
    std::vector<VisibleSteam> steamClouds;
    std::vector<VisibleFireWave> fireWaves;
    std::map<int, VisibleFlame> flames;
    std::map<int, float> healingEffects;
    std::vector<VisibleMeteor> meteors;
    std::vector<VisibleSandWall> sandWalls;
    std::vector<VisibleEarthSpike> earthSpikes;
    bool visionObscured = false;
    unsigned mudSlowTicks = 0;
    std::map<int, sf::Vector2f> positions;
    std::map<int, sf::Vector2f> aims;
    std::set<int> surfingPlayers;
};

RenderPose capture_pose(const ArenaState& state)
{
    RenderPose pose;
    pose.positions = state.positions;
    for (const auto& [id, aim] : state.aims)
    {
        if (state.positions.count(id) != 0)
            pose.aims.emplace(id, aim);
    }
    for (const auto& projectile : state.projectiles)
    {
        if (projectile.id)
            pose.projectiles.emplace(*projectile.id, projectile.position);
    }
    return pose;
}

constexpr float basicProjectileSpeed = 1200.f; // 60 world units per 50 ms server tick

sf::Vector2f predicted_shot_position(const LocalShotPrediction& shot,
                                    SnapshotInterpolator::Clock::time_point now)
{
    const float elapsed = std::chrono::duration<float>(now - shot.firedAt).count();
    return shot.origin + shot.direction * (basicProjectileSpeed * elapsed);
}

std::vector<sf::Vector2f> reconcile_local_shots(ArenaState& state, RenderPose& pose,
                                               int localId, SnapshotInterpolator::Clock::time_point now)
{
    std::vector<sf::Vector2f> pending;
    if (state.phase != "PLAYING" || state.visionObscured)
    {
        state.localShots.clear();
        return pending;
    }

    // Local basic projectiles use the newest server position plus at most one
    // tick of visual travel, instead of the remote-entity interpolation delay.
    const float sinceSnapshot = std::clamp(
        std::chrono::duration<float>(now - state.lastSnapshotReceived).count(), 0.f, .05f);
    for (const auto& shot : state.projectiles)
    {
        if (shot.ownerId != localId || shot.shotId == 0 || !shot.id)
            continue;

        const auto authoritative = shot.position + shot.direction * (basicProjectileSpeed * sinceSnapshot);
        auto position = authoritative;
        const auto found = std::find_if(state.localShots.begin(), state.localShots.end(),
            [&](const LocalShotPrediction& prediction) { return prediction.shotId == shot.shotId; });
        if (found != state.localShots.end())
        {
            if (!found->correctionAt)
            {
                found->correction = predicted_shot_position(*found, now) - authoritative;
                found->correctionAt = now;
            }
            const float fraction = std::clamp(
                std::chrono::duration<float>(now - *found->correctionAt).count() / .08f, 0.f, 1.f);
            position += found->correction * (1.f - fraction);
        }
        pose.projectiles[*shot.id] = position;
    }

    for (auto it = state.localShots.begin(); it != state.localShots.end();)
    {
        const bool confirmed = std::any_of(state.projectiles.begin(), state.projectiles.end(),
            [&](const RenderedProjectile& shot) {
                return shot.ownerId == localId && shot.shotId == it->shotId;
            });
        if (!confirmed && (it->shotId <= state.processedShotId ||
                          now - it->firedAt > std::chrono::milliseconds(350)))
        {
            it = state.localShots.erase(it);
            continue;
        }
        if (!confirmed)
        {
            const auto position = predicted_shot_position(*it, now);
            if (position.x >= 0.f && position.x <= state.arenaSize.x &&
                position.y >= 0.f && position.y <= state.arenaSize.y)
                pending.push_back(position);
        }
        ++it;
    }
    return pending;
}

struct MovementKeys {
    bool up = false;
    bool left = false;
    bool down = false;
    bool right = false;

    void set(Key key, bool held)
    {
        switch (key)
        {
            case Key::W: up = held; break;
            case Key::A: left = held; break;
            case Key::S: down = held; break;
            case Key::D: right = held; break;
            default: break;
        }
    }

    sf::Vector2i direction() const
    {
        return {static_cast<int>(right) - static_cast<int>(left),
                static_cast<int>(down) - static_cast<int>(up)};
    }
};

class ConnectionLost : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

void send_message(int fd, const std::string& type, const Json& payload)
{
    if (!send_frame(fd, encode(make_message(type, payload).dump())))
        throw ConnectionLost("Could not send " + type);
}

void apply_room_state(ArenaState& state, const Json& payload, int localId)
{
    const auto previousPhase = state.phase;
    const int previousRoom = state.roomId;
    state.phase = payload.at("state").get<std::string>();
    state.roomId = payload.at("room_id").get<int>();
    const auto& players = payload.at("players");
    state.roomPlayers = players.size();
    state.offlinePlayers = 0;
    state.roomCapacity = payload.value("player_count", std::size_t{2});
    state.teamMode = payload.value("mode", "FFA") == "TEAM";
    state.teams.clear();
    state.localTeam = -1;
    state.confirmed = false;
    state.confirmedPlayers = 0;
    state.rematchAvailable = payload.value("rematch_available", false);
    state.rematchReady = false;
    for (const auto& player : players)
    {
        const bool confirmed = player.at("confirmed").get<bool>();
        if (!player.value("connected", true))
            ++state.offlinePlayers;
        const int id = player.at("id").get<int>();
        const int team = player.value("team", -1);
        state.teams[id] = team;
        state.confirmedPlayers += confirmed ? 1 : 0;
        if (id == localId)
        {
            state.localTeam = team;
            state.confirmed = confirmed;
            state.rematchReady = player.value("rematch_ready", false);
        }
    }

    if (state.phase != previousPhase || state.roomId != previousRoom)
    {
        state.localShots.clear();
        state.processedShotId = 0;
        state.nextPredictedFire = {};
        state.error.clear();
        state.lobbyActionPending = false;
    }

    if (state.phase == "WAITING" ||
        (state.phase == "SELECTING" && previousPhase == "FINISHED"))
    {
        state.first = -1;
        state.second = -1;
        state.confirmationPending = false;
    }
    if (state.confirmed)
        state.confirmationPending = false;

    state.positions.clear();
    state.hp.clear();
    state.maxHp.clear();
    state.projectiles.clear();
    state.steamClouds.clear();
    state.fireWaves.clear();
    state.flames.clear();
    state.healingEffects.clear();
    state.meteors.clear();
    state.sandWalls.clear();
    state.earthSpikes.clear();
    state.visionObscured = false;
    state.mudSlowTicks = 0;
    state.skillElements = {};
    state.skillCooldowns = {};
    state.combatEnded = false;
    state.winner.reset();
    state.winnerTeam.reset();
    state.aims.clear();
    state.surfingPlayers.clear();
    const auto& game = payload.at("game");
    if (game.is_null())
        return;
    state.combatEnded = game.value("combat_ended", false);
    if (state.phase != "PLAYING" && !state.combatEnded)
        return;

    if (game.contains("winner_id") && !game.at("winner_id").is_null())
        state.winner = game.at("winner_id").get<int>();
    if (game.contains("winner_team") && !game.at("winner_team").is_null())
        state.winnerTeam = game.at("winner_team").get<int>();
    const auto& arena = game.at("arena");
    state.arenaSize = {arena.at("width").get<float>(), arena.at("height").get<float>()};
    state.playerRadius = arena.value("player_radius", 15.f);
    state.projectileRadius = arena.value("projectile_radius", 4.f);
    state.fireballRadius = arena.value("fireball_radius", 8.f);
    for (const auto& player : game.at("players"))
    {
        const auto& position = player.at("position");
        const int id = player.at("id").get<int>();
        if (player.value("surfing", false))
            state.surfingPlayers.insert(id);
        state.hp[id] = player.at("hp").get<int>();
        state.teams[id] = player.value("team", -1);
        if (id == localId)
            state.localTeam = state.teams[id];
        state.maxHp[id] = player.at("max_hp").get<int>();
        if (id == localId)
        {
            state.processedShotId = player.value("processed_shot_id", std::uint64_t{0});
            const auto first = player.at("first").get<std::string>();
            const auto second = player.at("second").get<std::string>();
            const bool steam = (first == "FIRE" && second == "WATER")
                || (first == "WATER" && second == "FIRE");
            const bool fireWind = (first == "FIRE" && second == "WIND")
                || (first == "WIND" && second == "FIRE");
            const bool fireEarth = (first == "FIRE" && second == "EARTH")
                || (first == "EARTH" && second == "FIRE");
            const bool surf = (first == "WATER" && second == "WIND")
                || (first == "WIND" && second == "WATER");
            const bool mud = (first == "WATER" && second == "EARTH")
                || (first == "EARTH" && second == "WATER");
            state.mudSlowTicks = player.value("mud_slow_ticks", 0u);
            const bool sandWall = (first == "EARTH" && second == "WIND")
                || (first == "WIND" && second == "EARTH");
            std::string comboName = first + "+" + second;
            if (steam)
                comboName = "STEAM";
            else if (fireWind)
                comboName = "FIRE WAVE";
            else if (fireEarth)
                comboName = "METEOR";
            else if (surf)
                comboName = "SURF";
            else if (mud)
                comboName = "MUD FIELD";
            else if (sandWall)
                comboName = "SAND WALL";
            state.skillElements = {first, second, comboName};
        }
        state.positions[id] = {position.at("x").get<float>(), position.at("y").get<float>()};
        const auto& aim = player.at("aim");
        state.aims[id] = {aim.at("x").get<float>(), aim.at("y").get<float>()};
    }
}

bool receive_updates(int fd, std::vector<unsigned char>& buffer,
                     ArenaState& state, SnapshotInterpolator& interpolation,
                     int localId, bool& gotPong)
{
    unsigned char chunk[4096];
    const auto count = recv(fd, chunk, sizeof(chunk), MSG_DONTWAIT);
    if (count == 0)
        return false;
    if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
        return false;
    if (count > 0)
        buffer.insert(buffer.end(), chunk, chunk + count);

    std::string text;
    while (try_extract(buffer, text))
    {
        const auto message = parse_message(text);
        const auto& type = message.at("type");
        const auto& payload = message.at("payload");

        if (type == "PONG")
            gotPong = true;
        else if (type == "LOBBY_STATE")
        {
            const auto lobbyState = payload.at("state").get<std::string>();
            if (lobbyState != "IDLE" && lobbyState != "QUEUED")
                throw std::runtime_error("Unknown lobby state");

            // Discard the previous room's rendering, selections and skill state.
            state = ArenaState{};
            interpolation.reset();
            state.lobbyEnabled = true;
            state.matchSize = std::clamp(payload.value("player_count", 2), 2, 4);
            state.teamMode = payload.value("mode", "FFA") == "TEAM";
            state.phase = lobbyState == "IDLE" ? "LOBBY" : "QUEUED";
            if (payload.value("reason", "") == "OPPONENT_LEFT")
                state.error = "Opponent left the match";
        }
        else if (type == "ROOM_STATE")
        {
            const bool wasPlaying = state.phase == "PLAYING";
            const int previousRoom = state.roomId;
            apply_room_state(state, payload, localId);
            if (state.phase != "PLAYING" || !wasPlaying || previousRoom != state.roomId)
                interpolation.reset();
            if (state.phase == "PLAYING" && !payload.at("game").is_null())
                interpolation.push(payload.at("game").at("tick").get<std::uint64_t>(),
                                   capture_pose(state), SnapshotInterpolator::Clock::now());
        }
        else if (type == "GAME_SNAPSHOT" && state.phase == "PLAYING")
        {
            state.visionObscured = payload.value("vision_obscured", false);
            state.earthSpikes.clear();
            if (payload.contains("earth_spikes"))
            {
                for (const auto& spike : payload.at("earth_spikes"))
                    state.earthSpikes.push_back({
                        {spike.at("x").get<float>(), spike.at("y").get<float>()},
                        spike.at("radius").get<float>(),
                        spike.at("impact_in").get<unsigned>(),
                    });
            }
            state.sandWalls.clear();
            if (payload.contains("sand_walls"))
            {
                for (const auto& wall : payload.at("sand_walls"))
                {
                    const auto& normal = wall.at("normal");
                    state.sandWalls.push_back({
                        {wall.at("x").get<float>(), wall.at("y").get<float>()},
                        {normal.at("x").get<float>(), normal.at("y").get<float>()},
                        wall.at("width").get<float>(), wall.at("thickness").get<float>(),
                        wall.value("radius", 0.f), wall.value("half_angle", 0.f),
                    });
                }
            }
            state.fireWaves.clear();
            if (payload.contains("fire_waves"))
            {
                for (const auto& wave : payload.at("fire_waves"))
                {
                    const auto& aim = wave.at("aim");
                    state.fireWaves.push_back({
                        {wave.at("x").get<float>(), wave.at("y").get<float>()},
                        {aim.at("x").get<float>(), aim.at("y").get<float>()},
                        wave.at("radius").get<float>(),
                        wave.at("half_angle").get<float>(),
                        wave.at("thickness").get<float>(),
                    });
                }
            }
            state.positions.clear();
            state.aims.clear();
            state.flames.clear();
            state.healingEffects.clear();
            state.surfingPlayers.clear();
            state.mudSlowTicks = 0;
            state.meteors.clear();
            if (payload.contains("meteor_zones"))
            {
                for (const auto& zone : payload.at("meteor_zones"))
                    state.meteors.push_back({
                        {zone.at("x").get<float>(), zone.at("y").get<float>()},
                        zone.at("radius").get<float>(),
                        zone.at("impact_in").get<unsigned>(),
                        zone.at("burn_age").get<unsigned>(),
                    });
            }
            state.steamClouds.clear();
            if (payload.contains("steam_clouds"))
            {
                for (const auto& cloud : payload.at("steam_clouds"))
                    state.steamClouds.push_back({
                        {cloud.at("x").get<float>(), cloud.at("y").get<float>()},
                        cloud.at("radius").get<float>(),
                    });
            }

            for (const auto& player : payload.at("players"))
            {
                const int id = player.at("id").get<int>();
                state.positions[id] = {player.at("x").get<float>(), player.at("y").get<float>()};
                if (player.contains("team"))
                    state.teams[id] = player.at("team").get<int>();
                if (id == localId)
                {
                    state.mudSlowTicks = player.value("mud_slow_ticks", 0u);
                    state.processedShotId = player.value("processed_shot_id", std::uint64_t{0});
                }
                if (id == localId && player.contains("cooldowns"))
                {
                    const auto& cooldowns = player.at("cooldowns");
                    state.skillCooldowns = {cooldowns.at("q").get<float>(),
                                            cooldowns.at("e").get<float>(),
                                            cooldowns.value("r", 0.f)};
                }
                if (player.value("surfing", false))
                    state.surfingPlayers.insert(id);
                if (player.contains("flame"))
                {
                    const auto& flame = player.at("flame");
                    const auto& aim = flame.at("aim");
                    state.flames[id] = {
                        {aim.at("x").get<float>(), aim.at("y").get<float>()},
                        flame.at("range").get<float>(),
                        flame.at("half_angle").get<float>(),
                        flame.at("age").get<unsigned>(),
                    };
                }
                if (player.contains("heal_effect"))
                    state.healingEffects[id] = player.at("heal_effect").get<float>();
                if (player.contains("hp"))
                    state.hp[id] = player.at("hp").get<int>();
                if (player.contains("aim"))
                {
                    const auto& aim = player.at("aim");
                    state.aims[id] = {aim.at("x").get<float>(), aim.at("y").get<float>()};
                }
            }
            state.projectiles.clear();
            if (payload.contains("projectiles"))
            {
                for (const auto& projectile : payload.at("projectiles"))
                {
                    const auto kind = projectile.value("kind", "BASIC");
                    const auto element = projectile.value("element", kind == "FIREBALL" ? "FIRE" : "NONE");
                    const auto color = element_color(element, sf::Color(255, 234, 136));
                    std::optional<sf::Color> outline;
                    if (kind == "COMBO")
                    {
                        const auto second = projectile.value("second_element", "NONE");
                        const auto secondMatch = std::find(elements.begin(), elements.end(), second);
                        if (secondMatch != elements.end())
                            outline = elementColors[secondMatch - elements.begin()];
                    }
                    std::optional<VisibleWindBlade> blade;
                    if (kind == "WIND_BLADE")
                    {
                        const auto& aim = projectile.at("aim");
                        blade = VisibleWindBlade{{aim.at("x").get<float>(), aim.at("y").get<float>()},
                                                 projectile.at("radius").get<float>()};
                    }
                    sf::Vector2f direction{};
                    if (projectile.contains("aim"))
                        direction = {projectile.at("aim").at("x").get<float>(),
                                     projectile.at("aim").at("y").get<float>()};
                    state.projectiles.push_back({
                        {projectile.at("x").get<float>(), projectile.at("y").get<float>()},
                        kind != "BASIC",
                        color,
                        outline,
                        blade,
                        projectile.contains("id")
                            ? std::optional{projectile.at("id").get<std::uint64_t>()} : std::nullopt,
                        projectile.value("owner_id", -1),
                        projectile.value("shot_id", std::uint64_t{0}),
                        direction,
                    });
                }
            }
            state.lastSnapshotReceived = SnapshotInterpolator::Clock::now();
            interpolation.push(payload.at("tick").get<std::uint64_t>(), capture_pose(state),
                               state.lastSnapshotReceived);
        }
        else if (type == "ERROR")
        {
            state.confirmationPending = false;
            state.lobbyActionPending = false;
            state.error = payload.at("message").get<std::string>();
        }
    }
    return true;
}

bool can_confirm_selection(const ArenaState& state)
{
    return !state.confirmed && !state.confirmationPending && state.first >= 0 && state.second >= 0;
}

void choose_element(ArenaState& state, int element)
{
    if (state.confirmed || state.confirmationPending)
        return;

    if (state.first == -1 || state.second != -1)
    {
        state.first = element;
        state.second = -1;
    }
    else if (state.first != element)
        state.second = element;

    state.error.clear();
}

void confirm_selection(int fd, ArenaState& state)
{
    if (!can_confirm_selection(state))
        return;

    send_message(fd, "SELECT_ELEMENTS", {
        {"first", elements[state.first]}, {"second", elements[state.second]}
    });
    send_message(fd, "CONFIRM_SELECTION", Json::object());
    state.confirmationPending = true;
    state.error.clear();
}

void handle_selection_key(int fd, ArenaState& state, Key key)
{
    constexpr std::array<Key, 4> elementKeys{Key::Num1, Key::Num2, Key::Num3, Key::Num4};
    const auto element = std::find(elementKeys.begin(), elementKeys.end(), key);
    if (element != elementKeys.end())
        choose_element(state, static_cast<int>(element - elementKeys.begin()));
    else if (key == Key::Enter)
        confirm_selection(fd, state);
}

struct SelectionLayout {
    std::array<sf::FloatRect, 4> cards;
    sf::FloatRect confirm;
};

SelectionLayout selection_layout(sf::Vector2f size)
{
    constexpr float width = 160.f;
    constexpr float gap = 18.f;
    const float left = (size.x - 4.f * width - 3.f * gap) / 2.f;
    SelectionLayout layout{};
    for (std::size_t i = 0; i < layout.cards.size(); ++i)
        layout.cards[i] = {{left + static_cast<float>(i) * (width + gap), 174.f}, {width, 138.f}};
    layout.confirm = {{(size.x - 240.f) / 2.f, 390.f}, {240.f, 54.f}};
    return layout;
}

void handle_selection_click(int fd, ArenaState& state, const SelectionLayout& layout, sf::Vector2f point)
{
    for (std::size_t i = 0; i < layout.cards.size(); ++i)
    {
        if (layout.cards[i].contains(point))
        {
            choose_element(state, static_cast<int>(i));
            return;
        }
    }
    if (layout.confirm.contains(point))
        confirm_selection(fd, state);
}

sf::FloatRect lobby_button(sf::Vector2f size)
{
    return {{(size.x - 260.f) / 2.f, 286.f}, {260.f, 56.f}};
}

sf::FloatRect lobby_mode_button(sf::Vector2f size, int index)
{
    constexpr float width = 140.f;
    constexpr float gap = 12.f;
    const float left = (size.x - (4.f * width + 3.f * gap)) / 2.f;
    return {{left + static_cast<float>(index) * (width + gap), 224.f}, {width, 44.f}};
}

void select_lobby_mode(ArenaState& state, int index)
{
    state.teamMode = index == 3;
    state.matchSize = state.teamMode ? 4 : index + 2;
}

sf::Color team_color(int team)
{
    return team == 0 ? sf::Color(115, 216, 242) : sf::Color(251, 183, 100);
}

std::string result_text(const ArenaState& state, int localId)
{
    if (!state.combatEnded)
        return "Opponent disconnected";
    if (state.teamMode)
    {
        if (!state.winnerTeam)
            return "Draw";
        return *state.winnerTeam == state.localTeam ? "Your team wins" : "Your team loses";
    }
    return !state.winner ? "Draw" : (*state.winner == localId ? "You win" : "You lose");
}

bool local_alive(const ArenaState& state, int localId)
{
    const auto player = state.hp.find(localId);
    return player != state.hp.end() && player->second > 0;
}

void request_lobby_action(int fd, ArenaState& state, const char* type)
{
    if (state.lobbyActionPending)
        return;
    const auto payload = std::string(type) == "MATCHMAKE"
        ? Json{{"player_count", state.matchSize}, {"mode", state.teamMode ? "TEAM" : "FFA"}} : Json::object();
    send_message(fd, type, payload);
    state.lobbyActionPending = true;
    state.error.clear();
}

std::string skill_label(const ArenaState& state, std::size_t slot)
{
    const auto& element = state.skillElements[slot];
    if (slot == 2)
        return element;
    if (element == "FIRE")
        return "FLAME JET";
    if (element == "WATER")
        return "HEAL";
    if (element == "WIND")
        return "WIND BLADE";
    if (element == "EARTH")
        return "EARTH SPIKE";
    return element;
}

std::string window_title(const ArenaState& state, int localId)
{
    const auto label = state.roomId == 0 ? std::string("Elemental Arena | Lobby | ")
        : "Elemental Arena | Room " + std::to_string(state.roomId) + " | ";
    if (state.phase == "RECONNECTING")
        return label + "Reconnecting (" + std::to_string(state.reconnectSeconds) + "s)";
    if (state.phase == "DISCONNECTED")
        return label + "Connection lost | Esc to close";
    if (!state.error.empty())
        return label + state.error;
    if (state.phase == "LOBBY")
        return label + "Enter to find match | Esc to disconnect";
    if (state.phase == "QUEUED")
        return label + (state.teamMode ? "Searching for 2v2" : "Searching for " +
            std::to_string(state.matchSize) + " players") + " | Esc to cancel";
    if (state.phase == "CONNECTING")
        return label + "Connecting";
    if (state.phase == "PLAYING")
    {
        if (!local_alive(state, localId))
            return label + "Eliminated | Waiting for result | Esc lobby";
        const bool surfing = state.surfingPlayers.count(localId) > 0;
        std::string title = label + (surfing ? "Mouse to steer | LMB fire | F3" : "WASD | LMB fire | F3");
        constexpr std::array<const char*, 3> skillLabels{" | Q ", " | E ", " | R "};
        for (std::size_t slot = 0; slot < state.skillElements.size(); ++slot)
        {
            title += skillLabels[slot];
            title += skill_label(state, slot);
            if ((surfing && slot == 2)
                || (slot < 2 && state.skillElements[slot] == "FIRE" && state.flames.count(localId) > 0))
                title += " (active)";
            else if (state.skillCooldowns[slot] > 0.f)
                title += " (" + std::to_string(static_cast<int>(std::ceil(state.skillCooldowns[slot]))) + "s)";
        }
        if (state.mudSlowTicks > 0)
            title += " | Slowed";
        if (state.offlinePlayers > 0)
            title += " | " + std::to_string(state.offlinePlayers) + " reconnecting";
        if (state.lobbyEnabled)
            title += " | Esc lobby";
        return title;
    }
    if (state.phase == "FINISHED")
    {
        if (!state.combatEnded)
            return label + (state.lobbyEnabled ? "Opponent disconnected | Esc lobby"
                                              : "Opponent disconnected | Esc to leave");
        const auto result = result_text(state, localId);
        std::string title = label + result;
        if (state.rematchAvailable)
            title += state.rematchReady ? " | Waiting for opponent" : " | Enter rematch";
        return title + (state.lobbyEnabled ? " | Esc lobby" : " | Esc to leave");
    }
    if (state.phase != "SELECTING")
        return label + "Waiting for players (" + std::to_string(state.roomPlayers) + "/" +
            std::to_string(state.roomCapacity) + ")";
    if (state.confirmed || state.confirmationPending)
        return label + "Waiting for confirmation";

    std::string title = label + "1 Fire   2 Water   3 Earth   4 Wind";
    if (state.first >= 0)
        title += " | " + std::string(elements[state.first]);
    if (state.second >= 0)
        title += " + " + std::string(elements[state.second]) + " | Enter";
    return title;
}

sf::View player_view(sf::Vector2f position, sf::Vector2u windowSize)
{
    constexpr sf::Vector2f size{640.f, 400.f};
    sf::View view(position, size);
    const sf::Vector2f window{windowSize};
    const float availableHeight = window.y - hudHeight;
    const float scale = std::min(window.x / size.x, availableHeight / size.y);
    const auto fitted = size * scale;
    view.setViewport(sf::FloatRect(
        {(window.x - fitted.x) / (2.f * window.x), (availableHeight - fitted.y) / (2.f * window.y)},
        {fitted.x / window.x, fitted.y / window.y}));
    return view;
}

std::optional<sf::Vector2f> mouse_aim(const sf::RenderWindow& window,
                                     const std::optional<sf::View>& view, sf::Vector2i pixel)
{
    if (!window.hasFocus() || !view)
        return std::nullopt;

    const auto offset = window.mapPixelToCoords(pixel, *view) - view->getCenter();
    const float length = std::hypot(offset.x, offset.y);
    if (length == 0.f)
        return std::nullopt;

    return offset / length;
}

void draw_fire_wave(sf::RenderTarget& window, const VisibleFireWave& wave)
{
    constexpr std::size_t segments = 36;
    const float angle = std::atan2(wave.direction.y, wave.direction.x);
    const float inner = std::max(0.f, wave.radius - wave.thickness);
    sf::VertexArray strip(sf::PrimitiveType::TriangleStrip, 2 * (segments + 1));
    for (std::size_t i = 0; i <= segments; ++i)
    {
        const float fraction = static_cast<float>(i) / segments;
        const float arcAngle = angle + (2.f * fraction - 1.f) * wave.halfAngle;
        const sf::Vector2f offset{std::cos(arcAngle), std::sin(arcAngle)};
        strip[2 * i] = {wave.origin + offset * inner, sf::Color(238, 69, 43, 76)};
        strip[2 * i + 1] = {wave.origin + offset * wave.radius, sf::Color(255, 208, 116)};
    }
    window.draw(strip);
}

void draw_wind_blade(sf::RenderTarget& window, sf::Vector2f position, const VisibleWindBlade& blade)
{
    constexpr std::size_t segments = 16;
    const sf::Vector2f side{-blade.direction.y, blade.direction.x};
    sf::VertexArray strip(sf::PrimitiveType::TriangleStrip, 2 * (segments + 1));
    for (std::size_t i = 0; i <= segments; ++i)
    {
        const float across = 2.f * i / segments - 1.f;
        const float curve = 1.f - across * across;
        const auto tip = position + side * (across * blade.radius)
            + blade.direction * (blade.radius * (0.75f * curve - 0.45f));
        strip[2 * i] = {tip, sf::Color(225, 255, 253)};
        strip[2 * i + 1] = {tip - blade.direction * (blade.radius * 0.7f * curve),
                            sf::Color(65, 200, 195, 170)};
    }
    window.draw(strip);
}

void draw_flame(sf::RenderTarget& window, sf::Vector2f position, const VisibleFlame& flame)
{
    constexpr std::size_t segments = 24;
    const float angle = std::atan2(flame.direction.y, flame.direction.x);
    const float phase = static_cast<float>(flame.age) * 0.85f;
    sf::VertexArray cone(sf::PrimitiveType::TriangleFan, segments + 2);
    sf::VertexArray core(sf::PrimitiveType::TriangleFan, segments + 2);
    cone[0] = {position, sf::Color(255, 153, 66, 196)};
    core[0] = {position, sf::Color(255, 244, 170, 250)};
    for (std::size_t i = 0; i <= segments; ++i)
    {
        const float across = 2.f * i / segments - 1.f;
        const float outerAngle = angle + across * flame.halfAngle;
        const float coreAngle = angle + across * flame.halfAngle * 0.65f;
        const sf::Vector2f outer{std::cos(outerAngle), std::sin(outerAngle)};
        const sf::Vector2f inner{std::cos(coreAngle), std::sin(coreAngle)};
        const float flicker = 0.5f + 0.5f * std::sin(phase + across * 22.f);
        cone[i + 1] = {position + outer * flame.range,
                       sf::Color(232, 64, 29, static_cast<std::uint8_t>(70.f + 60.f * flicker))};
        core[i + 1] = {position + inner * (flame.range * (0.52f + 0.21f * flicker)),
                       sf::Color(255, 155, 55, 115)};
    }
    window.draw(cone);
    window.draw(core);
}

void draw_heal(sf::RenderTarget& window, sf::Vector2f position, float remaining, float playerRadius)
{
    remaining = std::clamp(remaining, 0.f, 1.f);
    const float radius = playerRadius + 6.f + 25.f * (1.f - remaining);
    sf::CircleShape ripple(radius, 40);
    ripple.setOrigin({radius, radius});
    ripple.setPosition(position);
    ripple.setFillColor(sf::Color(88, 232, 192, static_cast<std::uint8_t>(72.f * remaining)));
    ripple.setOutlineColor(sf::Color(139, 255, 221, static_cast<std::uint8_t>(230.f * remaining)));
    ripple.setOutlineThickness(-3.f);
    window.draw(ripple);
}

void draw_meteor(sf::RenderTarget& window, const VisibleMeteor& meteor)
{
    const bool warning = meteor.impactIn > 0;
    const bool justLanded = !warning && meteor.burnAge < 4;
    sf::CircleShape area(meteor.radius, 64);
    area.setOrigin({meteor.radius, meteor.radius});
    area.setPosition(meteor.position);
    area.setOutlineThickness(-3.f);
    area.setOutlineColor(sf::Color(255, 85, 77, 240));
    if (warning)
        area.setFillColor(sf::Color(220, 66, 52, 42));
    else
        area.setFillColor(justLanded ? sf::Color(255, 185, 91, 163) : sf::Color(238, 87, 42, 103));
    window.draw(area);

    if (warning)
    {
        constexpr float warningTicks = 20.f;
        const float progress = std::clamp(1.f - meteor.impactIn / warningTicks, 0.f, 1.f);
        const float radius = meteor.radius * progress;
        sf::CircleShape countdown(radius, 64);
        countdown.setOrigin({radius, radius});
        countdown.setPosition(meteor.position);
        countdown.setFillColor(sf::Color(255, 91, 74, 40));
        countdown.setOutlineColor(sf::Color(255, 135, 108));
        countdown.setOutlineThickness(-std::min(3.f, radius));
        window.draw(countdown);
    }
}

void draw_surf(sf::RenderTarget& window, sf::Vector2f position,
               sf::Vector2f direction, float playerRadius)
{
    const auto ahead = position + direction * (playerRadius * 0.5f);
    const sf::Vector2f side{-direction.y, direction.x};
    const std::array<sf::Vertex, 3> tail{
        sf::Vertex{position - direction * (playerRadius * 4.5f), sf::Color(40, 160, 215, 0)},
        sf::Vertex{ahead + side * (playerRadius * 1.5f), sf::Color(68, 184, 237, 130)},
        sf::Vertex{ahead - side * (playerRadius * 1.5f), sf::Color(68, 184, 237, 130)},
    };
    window.draw(tail.data(), tail.size(), sf::PrimitiveType::Triangles);

    constexpr std::size_t segments = 28;
    const float aimAngle = std::atan2(direction.y, direction.x);
    sf::VertexArray membrane(sf::PrimitiveType::TriangleStrip, 2 * (segments + 1));
    for (std::size_t i = 0; i <= segments; ++i)
    {
        const float angle = aimAngle + (2.f * i / segments - 1.f) * 1.55f;
        const sf::Vector2f offset{std::cos(angle), std::sin(angle)};
        membrane[2 * i] = {ahead + offset * (playerRadius * 1.05f), sf::Color(64, 181, 230, 75)};
        membrane[2 * i + 1] = {ahead + offset * (playerRadius * 1.55f), sf::Color(176, 244, 255)};
    }
    window.draw(membrane);
}

void draw_sand_wall(sf::RenderTarget& window, const VisibleSandWall& wall)
{
    const sf::Color inside(173, 109, 67, 177);
    const sf::Color crest(248, 214, 145);
    const float halfThickness = wall.thickness / 2.f;

    if (wall.radius <= 0.f)
    {
        const sf::Vector2f side{-wall.normal.y, wall.normal.x};
        const auto across = side * (wall.width / 2.f);
        const auto depth = wall.normal * halfThickness;
        const std::array<sf::Vertex, 4> flat{
            sf::Vertex{wall.apex - across - depth, inside},
            sf::Vertex{wall.apex - across + depth, crest},
            sf::Vertex{wall.apex + across - depth, inside},
            sf::Vertex{wall.apex + across + depth, crest},
        };
        window.draw(flat.data(), flat.size(), sf::PrimitiveType::TriangleStrip);
        return;
    }

    constexpr std::size_t segments = 48;
    const float angle = std::atan2(wall.normal.y, wall.normal.x);
    const auto origin = wall.apex - wall.normal * wall.radius;
    sf::VertexArray strip(sf::PrimitiveType::TriangleStrip, 2 * (segments + 1));
    for (std::size_t i = 0; i <= segments; ++i)
    {
        const float arcAngle = angle + (2.f * i / segments - 1.f) * wall.halfAngle;
        const sf::Vector2f normal{std::cos(arcAngle), std::sin(arcAngle)};
        strip[2 * i] = {origin + normal * (wall.radius - halfThickness), inside};
        strip[2 * i + 1] = {origin + normal * (wall.radius + halfThickness), crest};
    }
    window.draw(strip);
}

void draw_earth_spike(sf::RenderTarget& window, const VisibleEarthSpike& spike)
{
    const bool warning = spike.impactIn > 0;
    sf::CircleShape ring(spike.radius, 48);
    ring.setOrigin({spike.radius, spike.radius});
    ring.setPosition(spike.position);
    ring.setOutlineThickness(-2.f);
    ring.setOutlineColor(sf::Color(236, 189, 111, 215));
    ring.setFillColor(warning ? sf::Color(154, 105, 63, 42) : sf::Color(189, 128, 68, 96));
    window.draw(ring);

    const auto center = spike.position;
    const float radius = spike.radius;
    const sf::Color dark(88, 63, 53);
    const sf::Color light(241, 185, 107);
    if (warning)
    {
        const std::array<sf::Vertex, 7> crack{
            sf::Vertex{center + sf::Vector2f{-0.71f, -0.28f} * radius, dark},
            sf::Vertex{center + sf::Vector2f{-0.29f, -0.16f} * radius, light},
            sf::Vertex{center + sf::Vector2f{-0.20f, 0.09f} * radius, dark},
            sf::Vertex{center + sf::Vector2f{0.03f, -0.08f} * radius, light},
            sf::Vertex{center + sf::Vector2f{0.29f, 0.06f} * radius, dark},
            sf::Vertex{center + sf::Vector2f{0.39f, -0.09f} * radius, light},
            sf::Vertex{center + sf::Vector2f{0.70f, 0.16f} * radius, dark},
        };
        window.draw(crack.data(), crack.size(), sf::PrimitiveType::LineStrip);
        return;
    }

    const std::array<sf::Vertex, 9> rocks{
        sf::Vertex{center + sf::Vector2f{-0.58f, 0.30f} * radius, dark},
        sf::Vertex{center + sf::Vector2f{-0.34f, -0.35f} * radius, light},
        sf::Vertex{center + sf::Vector2f{-0.07f, 0.39f} * radius, dark},
        sf::Vertex{center + sf::Vector2f{-0.37f, 0.29f} * radius, dark},
        sf::Vertex{center + sf::Vector2f{-0.07f, -0.70f} * radius, light},
        sf::Vertex{center + sf::Vector2f{0.33f, 0.42f} * radius, sf::Color(179, 119, 69)},
        sf::Vertex{center + sf::Vector2f{0.07f, 0.35f} * radius, dark},
        sf::Vertex{center + sf::Vector2f{0.40f, -0.32f} * radius, light},
        sf::Vertex{center + sf::Vector2f{0.59f, 0.33f} * radius, dark},
    };
    window.draw(rocks.data(), rocks.size(), sf::PrimitiveType::Triangles);
}

void draw_game(sf::RenderTarget& window, const ArenaState& state, const RenderPose& pose,
               const std::vector<sf::Vector2f>& pendingShots, int localId, const sf::View& view, const std::optional<sf::Vector2f>& localAim, bool showHitboxes)
{
    window.setView(view);

    sf::RectangleShape floor(state.arenaSize);
    floor.setFillColor(state.mudSlowTicks > 0 ? sf::Color(60, 46, 42) : sf::Color(32, 44, 57));
    floor.setOutlineColor(sf::Color(114, 141, 166));
    floor.setOutlineThickness(-2.f);
    window.draw(floor);

    // World-space lines make camera movement visible even when the player stays centered.
    constexpr float gridSpacing = 80.f;
    const sf::Color gridColor(50, 65, 81);
    for (float x = gridSpacing; x < state.arenaSize.x; x += gridSpacing)
    {
        const std::array<sf::Vertex, 2> line{
            sf::Vertex{{x, 2.f}, gridColor},
            sf::Vertex{{x, state.arenaSize.y - 2.f}, gridColor}
        };
        window.draw(line.data(), line.size(), sf::PrimitiveType::Lines);
    }
    for (float y = gridSpacing; y < state.arenaSize.y; y += gridSpacing)
    {
        const std::array<sf::Vertex, 2> line{
            sf::Vertex{{2.f, y}, gridColor},
            sf::Vertex{{state.arenaSize.x - 2.f, y}, gridColor}
        };
        window.draw(line.data(), line.size(), sf::PrimitiveType::Lines);
    }

    if (!state.earthSpikes.empty())
    {
        const auto topLeft = window.mapCoordsToPixel({0.f, 0.f}, view);
        const auto bottomRight = window.mapCoordsToPixel(state.arenaSize, view);
        const sf::IntRect arenaPixels{topLeft, bottomRight - topLeft};
        if (const auto clip = arenaPixels.findIntersection(window.getViewport(view)))
        {
            const sf::Vector2f size{window.getSize()};
            auto clippedView = view;
            clippedView.setScissor({
                sf::Vector2f{clip->position}.componentWiseDiv(size),
                sf::Vector2f{clip->size}.componentWiseDiv(size),
            });
            window.setView(clippedView);
            for (const auto& spike : state.earthSpikes)
                draw_earth_spike(window, spike);
            window.setView(view);
        }
    }

    for (const auto& meteor : state.meteors)
        draw_meteor(window, meteor);

    for (const auto& wall : state.sandWalls)
        draw_sand_wall(window, wall);

    for (const auto& cloud : state.steamClouds)
    {
        sf::CircleShape vapor(cloud.radius, 64);
        vapor.setOrigin({cloud.radius, cloud.radius});
        vapor.setPosition(cloud.position);
        vapor.setFillColor(sf::Color(173, 213, 218, 100));
        vapor.setOutlineColor(sf::Color(200, 232, 231, 180));
        vapor.setOutlineThickness(-2.f);
        window.draw(vapor);
    }

    if (state.visionObscured)
    {
        sf::RectangleShape fog(view.getSize());
        fog.setOrigin(view.getSize() / 2.f);
        fog.setPosition(view.getCenter());
        fog.setFillColor(sf::Color(123, 160, 171, 212));
        window.draw(fog);
    }

    for (const auto& wave : state.fireWaves)
        draw_fire_wave(window, wave);

    for (const auto& shot : state.projectiles)
    {
        auto position = shot.position;
        if (shot.id)
        {
            const auto rendered = pose.projectiles.find(*shot.id);
            if (rendered != pose.projectiles.end())
                position = rendered->second;
        }
        if (shot.blade)
        {
            draw_wind_blade(window, position, *shot.blade);
            continue;
        }
        const float radius = shot.skill ? state.fireballRadius : state.projectileRadius;
        sf::CircleShape projectile(radius);
        projectile.setOrigin({radius, radius});
        projectile.setPosition(position);
        projectile.setFillColor(shot.color);
        if (shot.outline)
        {
            projectile.setOutlineColor(*shot.outline);
            projectile.setOutlineThickness(-2.f);
        }
        window.draw(projectile);
    }

    for (const auto& position : pendingShots)
    {
        sf::CircleShape projectile(state.projectileRadius);
        projectile.setOrigin({state.projectileRadius, state.projectileRadius});
        projectile.setPosition(position);
        projectile.setFillColor(sf::Color(255, 234, 136));
        window.draw(projectile);
    }

    for (const auto& [id, flame] : state.flames)
        draw_flame(window, pose.positions.at(id), flame);
    for (const auto& [id, remaining] : state.healingEffects)
        draw_heal(window, pose.positions.at(id), remaining, state.playerRadius);

    for (const auto& [id, position] : pose.positions)
    {
        const auto aim = pose.aims.find(id);
        const auto direction = id == localId && localAim ? localAim
            : (aim != pose.aims.end() ? std::optional{aim->second} : std::nullopt);
        if (direction && state.surfingPlayers.count(id) > 0)
            draw_surf(window, position, *direction, state.playerRadius);

        sf::CircleShape player(state.playerRadius);
        player.setOrigin({state.playerRadius, state.playerRadius});
        player.setPosition(position);
        const bool eliminated = state.hp.at(id) <= 0;
        const auto team = state.teams.find(id);
        const auto color = state.teamMode && team != state.teams.end() && team->second >= 0
            ? team_color(team->second) : id == localId ? sf::Color(115, 216, 242) : sf::Color(251, 183, 100);
        player.setFillColor(eliminated ? sf::Color(86, 94, 105) : color);
        if (showHitboxes || (state.teamMode && id == localId))
        {
            player.setOutlineColor(sf::Color::White);
            player.setOutlineThickness(-2.f);
        }
        window.draw(player);

        constexpr float barWidth = 42.f;
        const sf::Vector2f barPosition{position.x - barWidth / 2.f,
                                      position.y - state.playerRadius - 12.f};
        sf::RectangleShape barBackground({barWidth, 5.f});
        barBackground.setPosition(barPosition);
        barBackground.setFillColor(sf::Color(18, 25, 34));
        window.draw(barBackground);

        const float health = static_cast<float>(state.hp.at(id)) / state.maxHp.at(id);
        sf::RectangleShape bar({barWidth * std::clamp(health, 0.f, 1.f), 5.f});
        bar.setPosition(barPosition);
        bar.setFillColor(sf::Color(109, 222, 157));
        window.draw(bar);

        if (!direction || eliminated)
            continue;

        const std::array<sf::Vertex, 2> line{
            sf::Vertex{position, sf::Color::White},
            sf::Vertex{position + *direction * 42.f, sf::Color::White}
        };
        window.draw(line.data(), line.size(), sf::PrimitiveType::Lines);
    }
    window.setView(window.getDefaultView());
}

void draw_label(sf::RenderTarget& window, const sf::Font& font, const std::string& label,
                unsigned size, sf::Vector2f center, sf::Color color)
{
    sf::Text text(font, label, size);
    const auto bounds = text.getLocalBounds();
    text.setOrigin(bounds.position + bounds.size / 2.f);
    text.setPosition(center);
    text.setFillColor(color);
    window.draw(text);
}

void draw_lobby(sf::RenderTarget& window, const sf::Font& font, const ArenaState& state,
                sf::Vector2f mouse)
{
    const auto size = window.getDefaultView().getSize();
    const float center = size.x / 2.f;
    const sf::Color muted(158, 181, 205);
    const bool idle = state.phase == "LOBBY";
    const bool queued = state.phase == "QUEUED";

    if (idle || queued)
    {
        draw_label(window, font, "Elemental Arena", 40u, {center, 132.f}, sf::Color::White);
        for (std::size_t i = 0; i < elementColors.size(); ++i)
        {
            sf::CircleShape marker(8.f);
            marker.setOrigin({8.f, 8.f});
            marker.setPosition({center + (static_cast<float>(i) - 1.5f) * 32.f, 183.f});
            marker.setFillColor(elementColors[i]);
            window.draw(marker);
        }

        if (idle)
        {
            draw_label(window, font, "Choose game mode", 19u, {center, 207.f}, muted);
            constexpr std::array<const char*, 4> labels{"1v1", "3-player FFA", "4-player FFA", "2v2 Teams"};
            const int selected = state.teamMode ? 3 : state.matchSize - 2;
            for (int index = 0; index < 4; ++index)
            {
                const auto modeBounds = lobby_mode_button(size, index);
                sf::RectangleShape modeButton(modeBounds.size);
                modeButton.setPosition(modeBounds.position);
                modeButton.setFillColor(index == selected ? sf::Color(52, 105, 132)
                    : modeBounds.contains(mouse) ? sf::Color(40, 55, 71) : sf::Color(25, 36, 49));
                modeButton.setOutlineThickness(-1.f);
                modeButton.setOutlineColor(index == selected ? sf::Color(136, 222, 235)
                                                                  : sf::Color(69, 81, 97));
                window.draw(modeButton);
                draw_label(window, font, labels[index], 17u,
                           modeBounds.position + modeBounds.size / 2.f, sf::Color::White);
            }
        }
        else
            draw_label(window, font, state.teamMode ? "Searching for 2v2"
                       : "Searching for " + std::to_string(state.matchSize) + " players",
                       23u, {center, 235.f}, muted);

        const auto bounds = lobby_button(size);
        sf::RectangleShape button(bounds.size);
        button.setPosition(bounds.position);
        button.setFillColor(state.lobbyActionPending ? sf::Color(37, 48, 60)
            : bounds.contains(mouse) ? sf::Color(56, 111, 142) : sf::Color(38, 83, 110));
        button.setOutlineThickness(-1.f);
        button.setOutlineColor(sf::Color(112, 174, 199));
        window.draw(button);
        const auto label = state.lobbyActionPending ? "Waiting for server"
            : idle ? "Find match" : "Cancel search";
        draw_label(window, font, label, 21u, bounds.position + bounds.size / 2.f, sf::Color::White);

        draw_label(window, font, idle ? "Enter  /  Find match     Esc  /  Disconnect"
                                      : "Esc  /  Cancel search",
                   15u, {center, 380.f}, muted);
        if (!state.error.empty())
            draw_label(window, font, state.error, 16u, {center, 425.f}, sf::Color(240, 160, 131));
        return;
    }

    draw_label(window, font, state.phase == "CONNECTING" ? "Connecting to server"
        : "Waiting for an opponent", 32u, {center, 202.f}, sf::Color::White);
    if (state.roomId != 0)
    {
        const auto status = "Room " + std::to_string(state.roomId) + "  /  "
            + std::to_string(state.roomPlayers) + " of " + std::to_string(state.roomCapacity) + " players";
        draw_label(window, font, status, 18u, {center, 255.f}, muted);
    }
    draw_label(window, font, state.lobbyEnabled ? "Esc  /  Lobby" : "Esc  /  Leave",
               15u, {center, 360.f}, muted);
}

void draw_selection(sf::RenderTarget& window, const sf::Font* font, const ArenaState& state,
                    const SelectionLayout& layout, sf::Vector2f mouse)
{
    const float center = window.getDefaultView().getSize().x / 2.f;
    const sf::Color muted(158, 181, 205);
    const bool locked = state.confirmed || state.confirmationPending;
    if (font)
    {
        if (state.teamMode)
            draw_label(window, *font, state.localTeam == 0 ? "Choose two elements | Blue team"
                                                          : "Choose two elements | Gold team",
                       30u, {center, 74.f}, team_color(state.localTeam));
        else
            draw_label(window, *font, "Choose two elements", 34u, {center, 74.f}, sf::Color::White);
        draw_label(window, *font, "First pick is Q, second pick is E. R combines both.",
                   17u, {center, 124.f}, muted);
    }

    for (std::size_t i = 0; i < layout.cards.size(); ++i)
    {
        const auto& bounds = layout.cards[i];
        const auto index = static_cast<int>(i);
        const bool first = index == state.first;
        const bool selected = first || index == state.second;
        const auto color = elementColors[i];
        const float x = bounds.position.x + bounds.size.x / 2.f;

        sf::RectangleShape card(bounds.size);
        card.setPosition(bounds.position);
        card.setFillColor(!locked && bounds.contains(mouse) ? sf::Color(40, 55, 71) : sf::Color(25, 36, 49));
        card.setOutlineThickness(selected ? -3.f : -1.f);
        card.setOutlineColor(selected ? color : sf::Color(69, 81, 97));
        window.draw(card);

        sf::CircleShape marker(15.f);
        marker.setOrigin({15.f, 15.f});
        marker.setPosition({x, bounds.position.y + 42.f});
        marker.setFillColor(color);
        window.draw(marker);

        if (font)
        {
            draw_label(window, *font, elements[i], 21u, {x, bounds.position.y + 81.f}, sf::Color::White);
            const auto key = selected ? (first ? "Q" : "E") : std::to_string(i + 1);
            draw_label(window, *font, key, 16u, {x, bounds.position.y + 111.f}, selected ? color : muted);
        }
    }

    if (!font)
        return;

    const auto readyText = std::to_string(state.confirmedPlayers) + "/" +
        std::to_string(state.roomCapacity) + " ready" +
        (state.offlinePlayers > 0 ? " / " + std::to_string(state.offlinePlayers) + " reconnecting" : "");
    const auto status = !state.error.empty() ? state.error
        : state.confirmed ? "Waiting for players  /  " + readyText
        : state.confirmationPending ? "Confirming selection"
        : readyText + "  /  Click a card or press 1-4";
    draw_label(window, *font, status, 17u, {center, 348.f}, muted);

    const bool enabled = can_confirm_selection(state);
    const auto& bounds = layout.confirm;
    sf::RectangleShape button(bounds.size);
    button.setPosition(bounds.position);
    button.setFillColor(enabled ? (bounds.contains(mouse) ? sf::Color(178, 237, 244) : sf::Color(136, 222, 235))
                                : sf::Color(37, 50, 65));
    window.draw(button);
    const auto label = state.confirmed ? "Confirmed" : state.confirmationPending ? "Confirming..." : "Confirm  /  Enter";
    draw_label(window, *font, label, 18u, bounds.position + bounds.size / 2.f,
               enabled ? sf::Color(19, 26, 34) : muted);
    if (state.lobbyEnabled)
        draw_label(window, *font, "Esc  /  Lobby", 15u, {center, 477.f}, muted);
}

void draw_skill_hud(sf::RenderWindow& window, const sf::Font& font, const ArenaState& state, int localId)
{
    constexpr std::array<const char*, 3> keys{"Q", "E", "R"};
    constexpr float width = 210.f;
    constexpr float gap = 12.f;
    const sf::Vector2f viewport{window.getSize()};
    const float start = (viewport.x - (width * keys.size() + gap * (keys.size() - 1))) / 2.f;
    const float y = viewport.y - hudHeight + 7.f;

    if (state.visionObscured)
        draw_label(window, font, "Vision obscured by steam", 19u, {viewport.x / 2.f, 24.f},
                   sf::Color(224, 248, 248));

    if (state.mudSlowTicks > 0)
    {
        const auto tenths = (state.mudSlowTicks + 1) / 2;
        const auto seconds = std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
        const float y = state.visionObscured ? 49.f : 24.f;
        draw_label(window, font, "Slowed 50%  /  " + seconds + "s", 19u,
                   {viewport.x / 2.f, y}, sf::Color(255, 206, 153));
    }

    for (std::size_t slot = 0; slot < keys.size(); ++slot)
    {
        const float x = start + static_cast<float>(slot) * (width + gap);
        const float cooldown = state.skillCooldowns[slot];
        const bool surfing = slot == 2 && state.surfingPlayers.count(localId) > 0;
        const bool flaming = slot < 2 && state.skillElements[slot] == "FIRE" && state.flames.count(localId) > 0;
        const bool fullHealth = slot < 2 && state.skillElements[slot] == "WATER"
            && state.hp.count(localId) > 0 && state.hp.at(localId) == state.maxHp.at(localId);
        const bool ready = cooldown <= 0.f;
        const auto accent = element_color(state.skillElements[slot], sf::Color(193, 164, 255));
        sf::RectangleShape card({width, 60.f});
        card.setPosition({x, y});
        card.setFillColor(sf::Color(25, 36, 49));
        card.setOutlineThickness(-1.f);
        card.setOutlineColor(ready ? accent : sf::Color(69, 81, 97));
        window.draw(card);

        draw_label(window, font, keys[slot], 23u, {x + 25.f, y + 29.f}, accent);
        draw_label(window, font, skill_label(state, slot), 14u, {x + 120.f, y + 20.f}, sf::Color::White);
        const auto seconds = static_cast<int>(std::ceil(cooldown * 10.f));
        auto status = std::to_string(seconds / 10) + "." + std::to_string(seconds % 10) + "s";
        if (surfing)
            status = "SURFING";
        else if (flaming)
            status = "ACTIVE";
        else if (ready)
            status = fullHealth ? "FULL HP" : "READY";
        draw_label(window, font, status, 13u, {x + 120.f, y + 41.f},
                   ready ? accent : sf::Color(179, 190, 207));
    }
}

void draw_result(sf::RenderWindow& window, const sf::Font& font, const ArenaState& state, int localId)
{
    const sf::Vector2f viewport{window.getSize()};
    sf::RectangleShape shade(viewport);
    shade.setFillColor(sf::Color(10, 16, 24, 165));
    window.draw(shade);

    const auto center = viewport / 2.f;
    sf::RectangleShape panel({420.f, 164.f});
    panel.setOrigin(panel.getSize() / 2.f);
    panel.setPosition(center);
    panel.setFillColor(sf::Color(25, 36, 49));
    panel.setOutlineThickness(-1.f);
    panel.setOutlineColor(sf::Color(111, 139, 174));
    window.draw(panel);

    const auto result = result_text(state, localId);
    draw_label(window, font, result, 30u, {center.x, center.y - 31.f}, sf::Color::White);
    if (state.rematchAvailable)
    {
        draw_label(window, font, state.rematchReady ? "Waiting for opponent" : "Enter  /  Rematch",
                   20u, {center.x, center.y + 14.f}, sf::Color(136, 222, 235));
    }
    draw_label(window, font, state.lobbyEnabled ? "Esc  /  Lobby" : "Esc  /  Leave", 16u,
               {center.x, center.y + 49.f}, sf::Color(179, 190, 207));
}

} // namespace

void run_arena_window(int& serverFd, int localId, std::vector<unsigned char>& receiveBuffer,
                      const std::string& serverIp, const std::string& resumeToken, int graceMs)
{
    sf::RenderWindow window(sf::VideoMode({920u, 520u}), "Elemental Arena",
                            sf::Style::Titlebar | sf::Style::Close);
    window.setFramerateLimit(60);
    window.setKeyRepeatEnabled(false);

    sf::Font interfaceFont;
    const bool hasInterfaceFont = load_interface_font(interfaceFont);

    ArenaState state;
    SnapshotInterpolator interpolation;
    MovementKeys keys;
    sf::Vector2i lastDirection{};
    std::optional<sf::Vector2f> lastAim;
    std::string lastTitle;
    bool showHitboxes = false;
    const auto selectionLayout = selection_layout(window.getDefaultView().getSize());

    using Clock = std::chrono::steady_clock;
    auto lastPong = Clock::now();
    auto nextPing = lastPong;
    Clock::time_point retryDeadline{};
    Clock::time_point nextRetry{};
    std::uint64_t pingNonce = 0;
    std::uint64_t nextShotId = 1;

    const auto begin_reconnect = [&] {
        if (serverFd != -1)
            close(serverFd);
        serverFd = -1;
        receiveBuffer.clear();
        interpolation.reset();
        state.localShots.clear();
        state.nextPredictedFire = {};
        keys = MovementKeys{};
        lastDirection = {};
        lastAim.reset();
        state.lobbyActionPending = false;
        state.confirmationPending = false;
        state.error.clear();
        if (resumeToken.empty())
        {
            state.phase = "DISCONNECTED";
            state.error = "Connection lost";
            return;
        }
        state.phase = "RECONNECTING";
        const auto now = Clock::now();
        retryDeadline = now + std::chrono::milliseconds(graceMs);
        nextRetry = now;
        state.reconnectSeconds = (graceMs + 999) / 1000;
    };

    while (window.isOpen())
    {
        const auto now = Clock::now();
        if (serverFd == -1 && state.phase == "RECONNECTING")
        {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(retryDeadline - now).count();
            state.reconnectSeconds = static_cast<int>(std::max<std::int64_t>(0, (remaining + 999) / 1000));
            if (now >= retryDeadline)
            {
                state.phase = "DISCONNECTED";
                state.error = "Reconnect time expired";
            }
            else if (now >= nextRetry)
            {
                auto attempt = try_resume_connection(serverIp, localId, resumeToken);
                nextRetry = Clock::now() + std::chrono::seconds(1);
                if (attempt.fd != -1)
                {
                    serverFd = attempt.fd;
                    receiveBuffer = std::move(attempt.buffer);
                    state.phase = "CONNECTING";
                    lastPong = nextPing = Clock::now();
                }
                else if (attempt.rejected)
                {
                    state.phase = "DISCONNECTED";
                    state.error = attempt.detail;
                }
            }
        }

        if (serverFd != -1)
        {
            try
            {
                bool gotPong = false;
                if (!receive_updates(serverFd, receiveBuffer, state, interpolation, localId, gotPong))
                    throw ConnectionLost("Server disconnected");
                if (gotPong)
                    lastPong = Clock::now();

                if (!resumeToken.empty())
                {
                    const auto heartbeatNow = Clock::now();
                    if (heartbeatNow - lastPong >= std::chrono::seconds(5))
                        throw ConnectionLost("Heartbeat timed out");
                    if (heartbeatNow >= nextPing)
                    {
                        send_message(serverFd, "PING", {{"nonce", ++pingNonce}});
                        nextPing = heartbeatNow + std::chrono::seconds(1);
                    }
                }
            }
            catch (const ConnectionLost&)
            {
                begin_reconnect();
            }
        }

        auto pose = state.phase == "PLAYING" && !interpolation.empty()
            ? interpolation.render(SnapshotInterpolator::Clock::now()) : capture_pose(state);
        const auto localPlayer = pose.positions.find(localId);
        const auto view = localPlayer == pose.positions.end()
            ? std::nullopt : std::optional{player_view(localPlayer->second, window.getSize())};

        std::optional<sf::Vector2f> localAim;
        try
        {
            while (const auto event = window.pollEvent())
            {
                const auto* pressed = event->getIf<sf::Event::KeyPressed>();
                if (event->is<sf::Event::Closed>())
                {
                    if (serverFd != -1)
                        send_frame(serverFd, encode(make_message("LEAVE", Json::object()).dump()));
                    return;
                }
                if (pressed && pressed->code == Key::Escape)
                {
                    if (serverFd == -1)
                        return;
                    if (state.lobbyActionPending)
                        continue;

                    if (state.phase == "QUEUED")
                        request_lobby_action(serverFd, state, "CANCEL_MATCHMAKE");
                    else if (state.lobbyEnabled && state.roomId != 0)
                        request_lobby_action(serverFd, state, "RETURN_TO_LOBBY");
                    else
                    {
                        send_frame(serverFd, encode(make_message("LEAVE", Json::object()).dump()));
                        return;
                    }
                    continue;
                }

                if (serverFd == -1 || state.phase == "CONNECTING")
                    continue;
                if (event->is<sf::Event::FocusLost>())
                    keys = MovementKeys{};
                if (pressed)
                {
                    keys.set(pressed->code, true);
                    if (state.lobbyActionPending)
                        continue;
                    if (state.phase == "LOBBY")
                    {
                        if (pressed->code == Key::Num2)
                            select_lobby_mode(state, 0);
                        else if (pressed->code == Key::Num3)
                            select_lobby_mode(state, 1);
                        else if (pressed->code == Key::Num4)
                            select_lobby_mode(state, 2);
                        else if (pressed->code == Key::T)
                            select_lobby_mode(state, 3);
                        else if (pressed->code == Key::Enter)
                            request_lobby_action(serverFd, state, "MATCHMAKE");
                    }
                    if (state.phase == "SELECTING")
                        handle_selection_key(serverFd, state, pressed->code);
                    if (state.phase == "FINISHED" && pressed->code == Key::Enter
                        && state.rematchAvailable && !state.rematchReady)
                    {
                        send_message(serverFd, "REMATCH", Json::object());
                    }
                    if (state.phase == "PLAYING" && pressed->code == Key::F3)
                        showHitboxes = !showHitboxes;
                    if (state.phase == "PLAYING" && local_alive(state, localId) && window.hasFocus()
                        && (pressed->code == Key::Q || pressed->code == Key::E || pressed->code == Key::R))
                    {
                        const auto pixel = sf::Mouse::getPosition(window);
                        const auto aim = mouse_aim(window, view, pixel);
                        const auto previousAim = state.aims.find(localId);
                        if (aim || previousAim != state.aims.end())
                        {
                            const auto direction = aim ? *aim : previousAim->second;
                            const std::size_t slot = pressed->code == Key::Q ? 0 : (pressed->code == Key::E ? 1 : 2);
                            constexpr std::array<const char*, 3> slotNames{"Q", "E", "R"};
                            Json payload{
                                {"slot", slotNames[slot]},
                                {"aim", {{"x", direction.x}, {"y", direction.y}}},
                            };
                            send_message(serverFd, "CAST_SKILL", payload);
                        }
                    }
                }
                if (const auto* click = event->getIf<sf::Event::MouseButtonPressed>();
                    click && click->button == sf::Mouse::Button::Left
                    && window.hasFocus())
                {
                    if (state.lobbyActionPending)
                        continue;
                    if (state.phase == "LOBBY" || state.phase == "QUEUED")
                    {
                        const auto point = window.mapPixelToCoords(click->position, window.getDefaultView());
                        if (state.phase == "LOBBY")
                        {
                            for (int index = 0; index < 4; ++index)
                            {
                                if (lobby_mode_button(window.getDefaultView().getSize(), index).contains(point))
                                    select_lobby_mode(state, index);
                            }
                        }
                        if (lobby_button(window.getDefaultView().getSize()).contains(point))
                            request_lobby_action(serverFd, state, state.phase == "LOBBY"
                                ? "MATCHMAKE" : "CANCEL_MATCHMAKE");
                        continue;
                    }
                    if (state.phase == "SELECTING")
                    {
                        handle_selection_click(serverFd, state, selectionLayout,
                            window.mapPixelToCoords(click->position, window.getDefaultView()));
                        continue;
                    }
                    if (state.phase != "PLAYING" || !local_alive(state, localId))
                        continue;

                    const auto aim = mouse_aim(window, view, click->position);
                    const auto previousAim = state.aims.find(localId);
                    if (aim || previousAim != state.aims.end())
                    {
                        const auto direction = aim ? *aim : previousAim->second;
                        const auto shotId = nextShotId++;
                        send_message(serverFd, "FIRE", {
                            {"aim", {{"x", direction.x}, {"y", direction.y}}},
                            {"shot_id", shotId},
                        });
                        const auto firedAt = SnapshotInterpolator::Clock::now();
                        if (!state.visionObscured && localPlayer != pose.positions.end() &&
                            firedAt >= state.nextPredictedFire)
                        {
                            state.localShots.push_back({shotId, localPlayer->second, direction, firedAt,
                                                        std::nullopt, {}});
                            // Basic attacks are limited to one shot every five server ticks.
                            state.nextPredictedFire = firedAt + std::chrono::milliseconds(250);
                        }
                    }
                }
                if (const auto* released = event->getIf<sf::Event::KeyReleased>())
                    keys.set(released->code, false);
            }

            const auto direction = window.hasFocus() ? keys.direction() : sf::Vector2i{};
            if (serverFd != -1 && state.phase == "PLAYING" && local_alive(state, localId) && !state.lobbyActionPending)
            {
                localAim = mouse_aim(window, view, sf::Mouse::getPosition(window));
                // Ignore changes smaller than about one degree of rotation.
                constexpr float minAimChange = 0.01745f;
                const bool aimChanged = localAim && (!lastAim ||
                    std::hypot(localAim->x - lastAim->x, localAim->y - lastAim->y) >= minAimChange);
                if (direction != lastDirection || aimChanged)
                {
                    Json input{{"dx", direction.x}, {"dy", direction.y}};
                    if (localAim)
                        input["aim"] = {{"x", localAim->x}, {"y", localAim->y}};
                    send_message(serverFd, "INPUT", input);
                    lastDirection = direction;
                    if (localAim)
                        lastAim = localAim;
                }
            }
            else
            {
                lastDirection = {};
                lastAim.reset();
            }
        }
        catch (const ConnectionLost&)
        {
            begin_reconnect();
            localAim.reset();
        }

        const auto pendingShots = reconcile_local_shots(state, pose, localId,
                                                        SnapshotInterpolator::Clock::now());
        const auto title = window_title(state, localId);
        if (title != lastTitle)
        {
            window.setTitle(title);
            lastTitle = title;
        }
        window.clear(sf::Color(19, 26, 34));
        if ((state.phase == "RECONNECTING" || state.phase == "DISCONNECTED") && hasInterfaceFont)
        {
            const auto center = sf::Vector2f{window.getSize()} / 2.f;
            const auto label = state.phase == "RECONNECTING" ? "Reconnecting..." : "Connection lost";
            draw_label(window, interfaceFont, label, 32u, center - sf::Vector2f{0.f, 35.f}, sf::Color::White);
            const auto detail = state.phase == "RECONNECTING"
                ? "Game reserved for " + std::to_string(state.reconnectSeconds) + "s"
                : state.error;
            draw_label(window, interfaceFont, detail, 20u, center + sf::Vector2f{0.f, 16.f},
                       sf::Color(158, 181, 205));
            draw_label(window, interfaceFont, "Esc  /  Close", 16u,
                       center + sf::Vector2f{0.f, 65.f}, sf::Color(179, 190, 207));
        }
        else if ((state.phase == "LOBBY" || state.phase == "QUEUED" || state.phase == "WAITING"
            || state.phase == "CONNECTING") && hasInterfaceFont)
            draw_lobby(window, interfaceFont, state,
                       window.mapPixelToCoords(sf::Mouse::getPosition(window), window.getDefaultView()));
        else if (state.phase == "SELECTING")
            draw_selection(window, hasInterfaceFont ? &interfaceFont : nullptr, state, selectionLayout,
                           window.mapPixelToCoords(sf::Mouse::getPosition(window), window.getDefaultView()));
        else if (view && (state.phase == "PLAYING" || state.combatEnded))
            draw_game(window, state, pose, pendingShots, localId, *view, localAim, showHitboxes);
        if (hasInterfaceFont && state.phase == "PLAYING")
        {
            if (local_alive(state, localId))
                draw_skill_hud(window, interfaceFont, state, localId);
            else
                draw_label(window, interfaceFont, "Eliminated  /  Waiting for result  /  Esc lobby",
                           19u, {window.getSize().x / 2.f, window.getSize().y - hudHeight / 2.f},
                           sf::Color(179, 190, 207));
        }
        if (hasInterfaceFont && state.offlinePlayers > 0 && state.phase == "PLAYING")
            draw_label(window, interfaceFont, std::to_string(state.offlinePlayers) + " player(s) reconnecting",
                       16u, {window.getSize().x / 2.f, 52.f}, sf::Color(179, 190, 207));
        if (hasInterfaceFont && state.phase == "FINISHED")
            draw_result(window, interfaceFont, state, localId);
        window.display();
    }
}
