#pragma once

#include "Element.h"
#include <array>
#include <cstdint>
#include <cstddef> // std::size_t
#include <vector> // std::vector
#include <optional> // std::optional

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct PlayerSetup {
    int player_id = -1;
    Element first = Element::NONE;
    Element second = Element::NONE;
};

struct Flame {
    Vec2 direction;
    std::uint64_t startTick;
};

struct GamePlayer {
    int player_id = -1;
    Vec2 position;
    Vec2 aim;
    int hp = 0;
    int max_hp = 0;
    bool surfing = false;
    unsigned mudSlowTicks = 0;
    std::optional<Flame> flame;
    unsigned healEffectTicks = 0;
    Element first = Element::NONE;
    Element second = Element::NONE;
    // Q、E、R 的剩餘冷卻秒數，0 表示就緒。
    std::array<float, 3> cooldowns{};
};

using SkillCasts = std::array<std::optional<Vec2>, 3>; // Q, E, R

struct Projectile {
    std::size_t ownerIndex;
    Element element; // NONE for the basic attack
    Vec2 position;
    Vec2 direction;
    Element secondElement = Element::NONE;
    float distanceTraveled = 0.f;

    bool is_wind_blade() const
    {
        return element == Element::WIND && secondElement == Element::NONE;
    }

    bool creates_steam() const
    {
        return (element == Element::FIRE && secondElement == Element::WATER)
            || (element == Element::WATER && secondElement == Element::FIRE);
    }
};

struct SteamCloud {
    std::size_t ownerIndex;
    Vec2 position;
    std::uint64_t expireTick;
};

struct FireWave {
    std::size_t ownerIndex;
    Vec2 origin;
    Vec2 direction;
    float radius = 0.f;
    bool hitOpponent = false;
};

struct MeteorZone {
    std::size_t ownerIndex;
    Vec2 position;
    std::uint64_t impactTick;
    std::uint64_t expireTick;
};

struct SandWall {
    Vec2 apex;
    Vec2 normal;
    std::uint64_t expireTick;
};

struct EarthSpike {
    Vec2 position;
    std::uint64_t impactTick;
};

class Game {
public:
    // TODO(與組員確認)：暫定 1280×720 世界單位、左上原點、x 向右 y 向下。
    // 暫定 HP 100、左右出生點；這些是初始展示值，並非定稿平衡數值。
    static constexpr float width = 1280.0f;
    static constexpr float height = 720.0f;
    static constexpr float player_radius = 15.0f;
    static constexpr float projectile_radius = 4.0f;
    static constexpr float fireball_radius = 8.0f;
    static constexpr float wind_blade_radius = 15.f;
    static constexpr float flame_range = 155.f;
    static constexpr float flame_half_angle = 0.488692191f; // radians
    static constexpr std::uint64_t flame_ticks = 24;
    static constexpr unsigned heal_effect_ticks = 12;
    static constexpr float steam_radius = 180.f;
    static constexpr float fire_wave_half_angle = 0.785398163f; // radians
    static constexpr float fire_wave_thickness = 48.f;
    static constexpr float sand_wall_radius = 180.f;
    static constexpr float sand_wall_half_angle = 1.047197551f; // radians
    static float sand_wall_width();
    static constexpr float sand_wall_thickness = 18.f;
    static constexpr float earth_spike_radius = 36.f;
    static constexpr int initial_hp = 100;
    static constexpr std::size_t meteor_count = 5;
    static float meteor_radius();

    explicit Game(const std::array<PlayerSetup, 2>& setup);
    const std::array<GamePlayer, 2>& players() const { return players_; }
    const std::vector<Projectile>& projectiles() const { return projectiles_; }
    const std::vector<SteamCloud>& steam_clouds() const { return steamClouds_; }
    const std::vector<FireWave>& fire_waves() const { return fireWaves_; }
    const std::vector<MeteorZone>& meteor_zones() const { return meteorZones_; }
    const std::vector<SandWall>& sand_walls() const { return sandWalls_; }
    std::vector<EarthSpike> earth_spikes() const;
    bool vision_obscured(std::size_t playerIndex) const;
    bool finished() const;
    std::optional<int> winner() const;
    std::uint64_t tick() const { return tick_; }
    bool advance(const std::array<Vec2, 2>& directions,
                 const std::array<std::optional<Vec2>, 2>& aims,
                 const std::array<std::optional<Vec2>, 2>& shots = {},
                 const std::array<SkillCasts, 2>& casts = {});

private:
    struct EarthSpikeLine {
        std::size_t ownerIndex;
        Vec2 direction;
        std::vector<EarthSpike> segments;
        bool hitOpponent = false;
    };

    bool advance_flames();
    void advance_fire_waves();
    void summon_earth_spikes(std::size_t ownerIndex, Vec2 direction);
    void advance_earth_spikes();
    void summon_meteors(std::size_t ownerIndex);
    void advance_meteors();
    void raise_sand_wall(Vec2 position, Vec2 direction, std::uint64_t expireTick);
    Vec2 move_player(Vec2 start, Vec2 displacement) const;

    std::array<GamePlayer, 2> players_{};
    std::array<std::uint64_t, 2> nextShotTick_{};
    std::array<std::array<std::uint64_t, SkillCasts{}.size()>, 2> nextSkillTick_{};
    std::vector<Projectile> projectiles_;
    std::vector<SteamCloud> steamClouds_;
    std::vector<FireWave> fireWaves_;
    std::vector<MeteorZone> meteorZones_;
    std::vector<SandWall> sandWalls_;
    std::vector<EarthSpikeLine> earthSpikeLines_;
    std::array<unsigned, 2> burnTicks_{};
    std::array<std::uint64_t, 2> surfUntilTick_{};
    std::array<bool, 2> surfHit_{};
    std::uint64_t tick_ = 0;
};
