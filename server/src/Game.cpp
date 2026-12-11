#include "Game.h"
#include <stdexcept>
#include <algorithm> // std::any_of, std::clamp, std::max, std::min, std::remove_if, std::shuffle
#include <cmath> // std::abs, std::cos, std::hypot, std::sin, std::sqrt
#include <random> // std::mt19937, std::random_device, std::uniform_real_distribution
#include <utility> // std::move

namespace {
constexpr std::uint64_t earthSpikeWarningTicks = 4;
constexpr std::uint64_t earthSpikeVisibleTicks = 6;

bool valid_element(Element element)
{
    return element == Element::FIRE || element == Element::WATER ||
           element == Element::EARTH || element == Element::WIND;
}

bool has_surf_combo(const GamePlayer& player)
{
    return (player.first == Element::WATER && player.second == Element::WIND)
        || (player.first == Element::WIND && player.second == Element::WATER);
}

bool has_mud_combo(const GamePlayer& player)
{
    return (player.first == Element::WATER && player.second == Element::EARTH)
        || (player.first == Element::EARTH && player.second == Element::WATER);
}

Vec2 sand_wall_origin(const SandWall& wall)
{
    return {wall.apex.x - wall.normal.x * Game::sand_wall_radius,
            wall.apex.y - wall.normal.y * Game::sand_wall_radius};
}

std::optional<float> sand_wall_contact(const SandWall& wall, Vec2 start,
                                      Vec2 direction, float distance, float radius)
{
    const auto origin = sand_wall_origin(wall);
    const Vec2 offset{start.x - origin.x, start.y - origin.y};
    const float approach = offset.x * direction.x + offset.y * direction.y;
    if (approach >= 0.f)
        return std::nullopt;

    const float margin = Game::sand_wall_thickness / 2.f + radius;
    const float inner = Game::sand_wall_radius - margin;
    const float outer = Game::sand_wall_radius + margin;
    const float startSquared = offset.x * offset.x + offset.y * offset.y;
    if (startSquared < inner * inner)
        return std::nullopt;

    // An incoming shot reaches the convex face at the first root of the circle equation.
    float enter = 0.f;
    if (startSquared > outer * outer)
    {
        const float discriminant = approach * approach - (startSquared - outer * outer);
        if (discriminant < 0.f)
            return std::nullopt;
        enter = std::max(0.f, -approach - std::sqrt(discriminant));
        if (enter > distance)
            return std::nullopt;
    }

    const Vec2 contact{offset.x + enter * direction.x, offset.y + enter * direction.y};
    static const float cosHalfAngle = std::cos(Game::sand_wall_half_angle);
    const float forward = contact.x * wall.normal.x + contact.y * wall.normal.y;
    if (forward < std::hypot(contact.x, contact.y) * cosHalfAngle)
        return std::nullopt;

    return enter;
}

float limit_player_travel(const SandWall& wall, Vec2 start, Vec2 direction, float travel)
{
    constexpr float radius = Game::sand_wall_radius;
    constexpr float playerMargin = Game::sand_wall_thickness / 2.f + Game::player_radius;
    constexpr float contactGap = 0.01f;
    static const float arcCos = std::cos(Game::sand_wall_half_angle);
    static const float arcSin = std::sin(Game::sand_wall_half_angle);
    const auto origin = sand_wall_origin(wall);
    const Vec2 offset{start.x - origin.x, start.y - origin.y};
    const float forward = offset.x * wall.normal.x + offset.y * wall.normal.y;
    const float lateral = offset.y * wall.normal.x - offset.x * wall.normal.y;
    const float distanceToOrigin = std::hypot(forward, lateral);
    const float endX = radius * arcCos;
    const float endY = radius * arcSin;
    const bool insideArc = forward >= distanceToOrigin * arcCos;
    const float clearance = insideArc ? std::abs(distanceToOrigin - radius)
                                      : std::hypot(forward - endX, std::abs(lateral) - endY);

    // A wall can spawn around a player. Let them move away without going deeper into it.
    const float margin = std::min(playerMargin, clearance - contactGap);
    if (margin <= contactGap)
        return travel;

    // Sweep the player center against the thickened arc, including its rounded ends.
    const Vec2 motion{direction.x * wall.normal.x + direction.y * wall.normal.y,
                      direction.y * wall.normal.x - direction.x * wall.normal.y};
    const auto limit_at_circle = [&](Vec2 relative, float circleRadius, bool fromInside, bool arcOnly) {
        const float approach = relative.x * motion.x + relative.y * motion.y;
        const float startSquared = relative.x * relative.x + relative.y * relative.y;
        const float discriminant = approach * approach - (startSquared - circleRadius * circleRadius);
        if (discriminant < 0.f || (discriminant == 0.f && !fromInside))
            return;

        const float root = std::sqrt(discriminant);
        const float contact = -approach + (fromInside ? root : -root);
        if (contact < -contactGap || contact > travel)
            return;
        if (arcOnly && forward + contact * motion.x < circleRadius * arcCos)
            return;

        travel = std::max(0.f, contact - contactGap);
    };

    limit_at_circle({forward, lateral}, radius + margin, false, true);
    limit_at_circle({forward, lateral}, radius - margin, true, true);
    limit_at_circle({forward - endX, lateral - endY}, margin, false, false);
    limit_at_circle({forward - endX, lateral + endY}, margin, false, false);
    return travel;
}

bool players_crossed(const std::array<Vec2, 2>& previous, const std::array<GamePlayer, 2>& players)
{
    const Vec2 start{previous[0].x - previous[1].x, previous[0].y - previous[1].y};
    const Vec2 delta{players[0].position.x - players[1].position.x - start.x,
                     players[0].position.y - players[1].position.y - start.y};
    const float lengthSquared = delta.x * delta.x + delta.y * delta.y;
    const float t = lengthSquared > 0.f
        ? std::clamp(-(start.x * delta.x + start.y * delta.y) / lengthSquared, 0.f, 1.f) : 0.f;
    const float x = start.x + delta.x * t;
    const float y = start.y + delta.y * t;
    constexpr float diameter = 2.f * Game::player_radius;
    return x * x + y * y <= diameter * diameter;
}

bool intersects_sector(Vec2 origin, Vec2 direction, Vec2 target,
                       float inner, float outer, float halfAngle)
{
    const Vec2 offset{target.x - origin.x, target.y - origin.y};
    // In coordinates aligned with the sector, only its nearest side matters.
    const float forward = offset.x * direction.x + offset.y * direction.y;
    const float lateral = std::abs(offset.y * direction.x - offset.x * direction.y);
    const float cosHalfAngle = std::cos(halfAngle);
    const float sinHalfAngle = std::sin(halfAngle);
    const float distance = std::hypot(forward, lateral);
    if (forward >= distance * cosHalfAngle)
        return std::abs(distance - std::clamp(distance, inner, outer)) <= Game::player_radius;

    const float along = std::clamp(forward * cosHalfAngle + lateral * sinHalfAngle, inner, outer);
    const float dx = forward - along * cosHalfAngle;
    const float dy = lateral - along * sinHalfAngle;
    return dx * dx + dy * dy <= Game::player_radius * Game::player_radius;
}
}

Game::Game(const std::array<PlayerSetup, 2>& setup)
{
    if (setup[0].player_id == setup[1].player_id)
        throw std::invalid_argument("Game requires two distinct player IDs");

    for (std::size_t i = 0; i < setup.size(); ++i)
    {
        const auto& source = setup[i];
        if (source.player_id < 0 || !valid_element(source.first) ||
            !valid_element(source.second) || source.first == source.second)
            throw std::invalid_argument("Invalid player setup");

        auto& player = players_[i];
        player.player_id = source.player_id;
        // 出生位置依房間成員順序分配，不以全域 player_id 當陣列索引。
        player.position = {i == 0 ? width * 0.25f : width * 0.75f, height * 0.5f};
        player.aim = {i == 0 ? 1.0f : -1.0f, 0.0f};
        player.hp = initial_hp;
        player.max_hp = initial_hp;
        player.first = source.first;
        player.second = source.second;
        player.cooldowns.fill(0.0f);
    }
}

bool Game::advance(const std::array<Vec2, 2>& directions,
                   const std::array<std::optional<Vec2>, 2>& aims,
                   const std::array<std::optional<Vec2>, 2>& shots,
                   const std::array<SkillCasts, 2>& casts)
{
    if (finished())
        return false;

    constexpr float step = 10.f;
    constexpr float surfStep = 25.f;
    constexpr int surfDamage = 30;
    constexpr std::uint64_t cooldownTicks = 5;
    constexpr std::uint64_t skillCooldownTicks = 40;
    constexpr std::uint64_t flameCooldownTicks = 60;
    constexpr std::uint64_t healCooldownTicks = 160;
    constexpr int healing = 25;
    constexpr std::uint64_t surfTicks = 60;
    constexpr unsigned mudTicks = 100;
    constexpr std::uint64_t sandWallTicks = 60;
    constexpr float mudSpeedMultiplier = 0.5f;
    constexpr std::size_t comboSlot = 2;
    ++tick_;

    const auto expired = std::remove_if(steamClouds_.begin(), steamClouds_.end(),
        [this](const SteamCloud& cloud) { return cloud.expireTick <= tick_; });
    bool changed = expired != steamClouds_.end();
    steamClouds_.erase(expired, steamClouds_.end());
    const auto expiredWalls = std::remove_if(sandWalls_.begin(), sandWalls_.end(),
        [this](const SandWall& wall) { return wall.expireTick <= tick_; });
    changed = changed || expiredWalls != sandWalls_.end();
    sandWalls_.erase(expiredWalls, sandWalls_.end());
    for (auto& player : players_)
    {
        if (player.mudSlowTicks > 0)
        {
            --player.mudSlowTicks;
            changed = true;
        }
        if (player.healEffectTicks > 0)
        {
            --player.healEffectTicks;
            changed = true;
        }
    }

    // Apply room-wide effects before moving either player so both see the same start tick.
    for (std::size_t i = 0; i < players_.size(); ++i)
    {
        auto& readyTick = nextSkillTick_[i][comboSlot];
        if (casts[i][comboSlot] && has_mud_combo(players_[i]) && tick_ >= readyTick)
        {
            players_[1 - i].mudSlowTicks = mudTicks;
            readyTick = tick_ + mudTicks + skillCooldownTicks;
            changed = true;
        }
    }

    std::array<Vec2, 2> previousPositions{};
    for (std::size_t i = 0; i < players_.size(); ++i)
    {
        auto& player = players_[i];
        if (const auto& aim = aims[i]; aim && (aim->x != player.aim.x || aim->y != player.aim.y))
        {
            player.aim = *aim;
            changed = true;
        }

        const auto& surfAim = casts[i][comboSlot];
        auto& comboReadyTick = nextSkillTick_[i][comboSlot];
        if (surfAim && has_surf_combo(player) && tick_ >= comboReadyTick)
        {
            player.aim = *surfAim;
            surfUntilTick_[i] = tick_ + surfTicks;
            comboReadyTick = surfUntilTick_[i] + skillCooldownTicks;
            surfHit_[i] = false;
        }

        const bool surfing = tick_ < surfUntilTick_[i];
        changed = changed || player.surfing != surfing;
        player.surfing = surfing;
        previousPositions[i] = player.position;

        const auto& direction = surfing ? player.aim : directions[i];
        const float speed = surfing ? surfStep : step;
        const float distance = player.mudSlowTicks > 0 ? speed * mudSpeedMultiplier : speed;
        const float length = std::hypot(direction.x, direction.y); // 算斜邊長 （a^2 + b^2 = c^2）
        if (length == 0.0f)
            continue;

        const auto next = move_player(player.position, {distance * direction.x / length,
                                                        distance * direction.y / length});
        changed = changed || next.x != player.position.x || next.y != player.position.y;
        player.position = next;
    }

    if ((players_[0].surfing || players_[1].surfing) && players_crossed(previousPositions, players_))
    {
        for (std::size_t i = 0; i < players_.size(); ++i)
        {
            if (players_[i].surfing && !surfHit_[i])
            {
                auto& opponent = players_[1 - i];
                opponent.hp = std::max(0, opponent.hp - surfDamage);
                surfHit_[i] = true;
                changed = true;
            }
        }
    }

    for (std::size_t i = 0; i < players_.size(); ++i)
    {
        if (shots[i] && tick_ >= nextShotTick_[i])
        {
            projectiles_.push_back({i, Element::NONE, players_[i].position, *shots[i]});
            nextShotTick_[i] = tick_ + cooldownTicks;
        }

        auto& player = players_[i];
        const std::array<Element, 3> elements{player.first, player.second, player.first};
        for (std::size_t slot = 0; slot < elements.size(); ++slot)
        {
            auto& readyTick = nextSkillTick_[i][slot];
            const auto& cast = casts[i][slot];
            const auto element = elements[slot];
            const bool surfCombo = slot == comboSlot && has_surf_combo(player);
            const bool mudCombo = slot == comboSlot && has_mud_combo(player);
            if (!surfCombo && !mudCombo && cast && tick_ >= readyTick)
            {
                const auto direction = *cast;
                const auto secondElement = slot == comboSlot ? player.second : Element::NONE;
                const bool fireWind = (element == Element::FIRE && secondElement == Element::WIND)
                    || (element == Element::WIND && secondElement == Element::FIRE);
                const bool fireEarth = (element == Element::FIRE && secondElement == Element::EARTH)
                    || (element == Element::EARTH && secondElement == Element::FIRE);
                const bool sandWall = (element == Element::EARTH && secondElement == Element::WIND)
                    || (element == Element::WIND && secondElement == Element::EARTH);
                readyTick = tick_ + skillCooldownTicks;
                if (slot != comboSlot)
                {
                    switch (element)
                    {
                    case Element::FIRE:
                        player.flame = Flame{direction, tick_};
                        if (!aims[i])
                            player.aim = direction;
                        readyTick = tick_ + flame_ticks + flameCooldownTicks;
                        break;
                    case Element::WATER:
                        if (player.hp > 0 && player.hp < player.max_hp)
                        {
                            player.hp = std::min(player.hp + healing, player.max_hp);
                            player.healEffectTicks = heal_effect_ticks;
                            readyTick = tick_ + healCooldownTicks;
                        }
                        else
                            readyTick = tick_;
                        break;
                    case Element::WIND:
                        projectiles_.push_back({i, element, player.position, direction});
                        break;
                    case Element::EARTH:
                        summon_earth_spikes(i, direction);
                        break;
                    case Element::NONE:
                        break;
                    }
                }
                else if (sandWall)
                {
                    const auto expires = tick_ + sandWallTicks;
                    raise_sand_wall(player.position, direction, expires);
                    readyTick = expires + skillCooldownTicks;
                }
                else if (fireWind)
                    fireWaves_.push_back({i, player.position, direction});
                else if (fireEarth)
                    summon_meteors(i);
                else
                    projectiles_.push_back({i, element, player.position, direction, secondElement});
            }

            auto cooldownTick = surfCombo ? std::max(tick_, surfUntilTick_[i]) : tick_;
            if (slot != comboSlot && element == Element::FIRE && player.flame)
                cooldownTick = std::max(cooldownTick, player.flame->startTick + flame_ticks);
            const auto remainingTicks = cooldownTick < readyTick ? readyTick - cooldownTick : 0;
            const float remaining = static_cast<float>(remainingTicks) / 20.0f;
            changed = changed || player.cooldowns[slot] != remaining;
            player.cooldowns[slot] = remaining;
        }
    }

    constexpr float steamRange = 480.f;
    constexpr std::uint64_t steamLifetimeTicks = 80;
    changed = changed || !projectiles_.empty();
    // Sweep the entire step so projectiles cannot skip a hitbox.
    for (auto projectile = projectiles_.begin(); projectile != projectiles_.end();)
    {
        auto& target = players_[1 - projectile->ownerIndex];
        const auto start = projectile->position;
        const auto direction = projectile->direction;
        const bool steam = projectile->creates_steam();
        const bool windBlade = projectile->is_wind_blade();
        const float projectileStep = steam ? std::min(40.f, steamRange - projectile->distanceTraveled)
                                           : (windBlade ? 65.f : 60.f);
        const float radius = steam ? fireball_radius : (windBlade ? wind_blade_radius : projectile_radius);
        const float hitRadius = player_radius + radius;
        float travel = projectileStep;
        bool blocked = false;
        if (projectile->secondElement == Element::NONE)
        {
            for (const auto& wall : sandWalls_)
            {
                if (const auto contact = sand_wall_contact(wall, start, direction, travel, radius))
                {
                    travel = *contact;
                    blocked = true;
                }
            }
        }
        const int damage = windBlade ? 30 : 20;
        const float along = std::clamp(
            (target.position.x - start.x) * direction.x
            + (target.position.y - start.y) * direction.y, 0.f, travel);
        const Vec2 closest{start.x + along * direction.x, start.y + along * direction.y};
        const float dx = target.position.x - closest.x;
        const float dy = target.position.y - closest.y;
        if (dx * dx + dy * dy <= hitRadius * hitRadius && (!blocked || travel > 0.f))
        {
            if (steam)
                steamClouds_.push_back({projectile->ownerIndex, closest, tick_ + steamLifetimeTicks});
            else
                target.hp = std::max(0, target.hp - damage);
            projectile = projectiles_.erase(projectile);
            continue;
        }

        if (blocked)
        {
            projectile = projectiles_.erase(projectile);
            continue;
        }

        projectile->position = {start.x + projectileStep * direction.x,
                                start.y + projectileStep * direction.y};
        const auto& end = projectile->position;
        const bool outOfBounds = end.x < 0 || end.x > width || end.y < 0 || end.y > height;
        projectile->distanceTraveled += projectileStep;
        if (outOfBounds || (steam && projectile->distanceTraveled >= steamRange))
        {
            if (steam)
            {
                const Vec2 center{std::clamp(end.x, 0.f, width), std::clamp(end.y, 0.f, height)};
                steamClouds_.push_back({projectile->ownerIndex, center, tick_ + steamLifetimeTicks});
            }
            projectile = projectiles_.erase(projectile);
        }
        else
            ++projectile;
    }
    changed = changed || !fireWaves_.empty();
    advance_fire_waves();
    changed = changed || !meteorZones_.empty();
    advance_meteors();
    changed = changed || !earthSpikeLines_.empty();
    advance_earth_spikes();
    if (advance_flames())
        changed = true;

    if (finished())
    {
        projectiles_.clear();
        fireWaves_.clear();
        steamClouds_.clear();
        meteorZones_.clear();
        sandWalls_.clear();
        earthSpikeLines_.clear();
        for (auto& player : players_)
        {
            player.surfing = false;
            player.mudSlowTicks = 0;
            player.flame.reset();
            player.healEffectTicks = 0;
        }
    }

    return changed;
}

bool Game::advance_flames()
{
    constexpr std::uint64_t pulseTicks = 4;
    constexpr int damage = 6;
    bool changed = false;
    for (std::size_t i = 0; i < players_.size(); ++i)
    {
        auto& caster = players_[i];
        if (!caster.flame)
            continue;

        changed = true;
        auto& flame = *caster.flame;
        const auto age = tick_ - flame.startTick;
        if (age >= flame_ticks)
        {
            caster.flame.reset();
            continue;
        }

        // The cast supplies the first direction; later aim inputs steer the same flame.
        if (age > 0)
            flame.direction = caster.aim;
        auto& target = players_[1 - i];
        if (age % pulseTicks == 0 && intersects_sector(caster.position, flame.direction,
                                                       target.position, 0.f, flame_range, flame_half_angle))
            target.hp = std::max(0, target.hp - damage);
    }
    return changed;
}

void Game::advance_fire_waves()
{
    constexpr float range = 360.f;
    constexpr float step = 45.f;
    constexpr int damage = 55;

    const auto expired = std::remove_if(fireWaves_.begin(), fireWaves_.end(),
        [](const FireWave& wave) { return wave.radius >= range; });
    fireWaves_.erase(expired, fireWaves_.end());

    for (auto& wave : fireWaves_)
    {
        const float inner = std::max(0.f, wave.radius - fire_wave_thickness);
        wave.radius = std::min(range, wave.radius + step);

        auto& target = players_[1 - wave.ownerIndex];
        if (!wave.hitOpponent && intersects_sector(wave.origin, wave.direction, target.position,
                                                 inner, wave.radius, fire_wave_half_angle))
        {
            target.hp = std::max(0, target.hp - damage);
            wave.hitOpponent = true;
        }
    }
}

float Game::meteor_radius()
{
    constexpr float pi = 3.141592654f;
    static const float radius = std::sqrt(width * height / (4.f * meteor_count * pi));
    return radius;
}

void Game::summon_meteors(std::size_t ownerIndex)
{
    constexpr std::uint64_t warningTicks = 20;
    constexpr std::uint64_t burningTicks = 80;
    constexpr int columns = 3;
    constexpr int rows = 2;
    constexpr float cellWidth = width / columns;
    constexpr float cellHeight = height / rows;

    // Each circle stays inside its cell, so five circles never overlap or extend through a wall.
    static thread_local std::mt19937 rng(std::random_device{}());
    std::array<int, columns * rows> cells{0, 1, 2, 3, 4, 5};
    std::shuffle(cells.begin(), cells.end(), rng);
    const float radius = meteor_radius();
    std::uniform_real_distribution<float> x(radius, cellWidth - radius);
    std::uniform_real_distribution<float> y(radius, cellHeight - radius);

    const auto impact = tick_ + warningTicks;
    for (std::size_t i = 0; i < meteor_count; ++i)
    {
        const int cell = cells[i];
        const Vec2 center{(cell % columns) * cellWidth + x(rng),
                          (cell / columns) * cellHeight + y(rng)};
        meteorZones_.push_back({ownerIndex, center, impact, impact + burningTicks});
    }
}

void Game::advance_meteors()
{
    const auto expired = std::remove_if(meteorZones_.begin(), meteorZones_.end(),
        [this](const MeteorZone& zone) { return zone.expireTick <= tick_; });
    meteorZones_.erase(expired, meteorZones_.end());

    constexpr unsigned ticksPerSecond = 20;
    constexpr int damage = 5;
    const float radius = meteor_radius();
    for (std::size_t i = 0; i < players_.size(); ++i)
    {
        auto& player = players_[i];
        bool burning = false;
        bool impact = false;
        for (const auto& zone : meteorZones_)
        {
            if (zone.ownerIndex == i || tick_ < zone.impactTick)
                continue;

            const float dx = player.position.x - zone.position.x;
            const float dy = player.position.y - zone.position.y;
            if (dx * dx + dy * dy <= radius * radius)
            {
                burning = true;
                impact = impact || tick_ == zone.impactTick;
            }
        }

        auto& elapsed = burnTicks_[i];
        if (!burning)
            elapsed = 0;
        else if (impact || ++elapsed == ticksPerSecond)
        {
            player.hp = std::max(0, player.hp - damage);
            elapsed = 0;
        }
    }
}

float Game::sand_wall_width()
{
    return 2.f * sand_wall_radius * std::sin(sand_wall_half_angle);
}

void Game::raise_sand_wall(Vec2 position, Vec2 direction, std::uint64_t expireTick)
{
    constexpr float reach = 100.f;
    // Fit the oriented rectangle that contains the arc before computing its apex.
    constexpr float inner = sand_wall_radius - sand_wall_thickness / 2.f;
    constexpr float outer = sand_wall_radius + sand_wall_thickness / 2.f;
    const float nearest = inner * std::cos(sand_wall_half_angle);
    const float mid = (outer + nearest) / 2.f;
    const float depth = (outer - nearest) / 2.f;
    const float halfWidth = outer * std::sin(sand_wall_half_angle);
    const float absX = std::abs(direction.x);
    const float absY = std::abs(direction.y);
    const float extentX = depth * absX + halfWidth * absY;
    const float extentY = depth * absY + halfWidth * absX;
    const float offset = sand_wall_radius - mid;
    const Vec2 center{
        std::clamp(position.x + (reach - offset) * direction.x, extentX, width - extentX),
        std::clamp(position.y + (reach - offset) * direction.y, extentY, height - extentY),
    };
    const Vec2 apex{center.x + direction.x * offset, center.y + direction.y * offset};
    sandWalls_.push_back({apex, direction, expireTick});
}

Vec2 Game::move_player(Vec2 start, Vec2 displacement) const
{
    const Vec2 end{
        std::clamp(start.x + displacement.x, player_radius, width - player_radius),
        std::clamp(start.y + displacement.y, player_radius, height - player_radius),
    };
    const Vec2 offset{end.x - start.x, end.y - start.y};
    const float distance = std::hypot(offset.x, offset.y);
    if (sandWalls_.empty() || distance == 0.f)
        return end;

    const Vec2 direction{offset.x / distance, offset.y / distance};
    float travel = distance;
    for (const auto& wall : sandWalls_)
        travel = limit_player_travel(wall, start, direction, travel);
    return travel < distance ? Vec2{start.x + travel * direction.x, start.y + travel * direction.y} : end;
}

void Game::summon_earth_spikes(std::size_t ownerIndex, Vec2 direction)
{
    constexpr float spacing = 44.f;
    constexpr std::size_t segmentCount = 6;
    constexpr std::uint64_t stepTicks = 2;
    const auto origin = players_[ownerIndex].position;
    EarthSpikeLine line{ownerIndex, direction, {}};
    for (std::size_t step = 0; step < segmentCount; ++step)
    {
        const float distance = step * spacing;
        const Vec2 position{origin.x + direction.x * distance, origin.y + direction.y * distance};
        if (position.x < 0.f || position.x > width || position.y < 0.f || position.y > height)
            break;
        line.segments.push_back({position, tick_ + earthSpikeWarningTicks + step * stepTicks});
    }
    // The first segment is always inside the arena, at the caster's feet.
    earthSpikeLines_.push_back(std::move(line));
}

std::vector<EarthSpike> Game::earth_spikes() const
{
    std::vector<EarthSpike> visible;
    for (const auto& line : earthSpikeLines_)
    {
        for (const auto& spike : line.segments)
        {
            if (spike.impactTick - earthSpikeWarningTicks <= tick_
                && tick_ < spike.impactTick + earthSpikeVisibleTicks)
                visible.push_back(spike);
        }
    }
    return visible;
}

void Game::advance_earth_spikes()
{
    const auto expired = std::remove_if(earthSpikeLines_.begin(), earthSpikeLines_.end(),
        [this](const EarthSpikeLine& line) {
            return line.segments.back().impactTick + earthSpikeVisibleTicks <= tick_;
        });
    earthSpikeLines_.erase(expired, earthSpikeLines_.end());

    constexpr float hitRadius = earth_spike_radius + player_radius;
    constexpr float knockback = 45.f;
    constexpr int damage = 25;
    for (auto& line : earthSpikeLines_)
    {
        if (line.hitOpponent)
            continue;

        auto& opponent = players_[1 - line.ownerIndex];
        for (const auto& spike : line.segments)
        {
            if (spike.impactTick != tick_)
                continue;

            const Vec2 away{opponent.position.x - spike.position.x, opponent.position.y - spike.position.y};
            const float distance = std::hypot(away.x, away.y);
            if (distance > hitRadius)
                continue;

            const Vec2 direction = distance > 0.f
                ? Vec2{away.x / distance, away.y / distance} : line.direction;
            opponent.hp = std::max(0, opponent.hp - damage);
            opponent.position = move_player(opponent.position, {direction.x * knockback,
                                                                 direction.y * knockback});
            line.hitOpponent = true;
            break;
        }
    }
}

bool Game::vision_obscured(std::size_t playerIndex) const
{
    const auto position = players_.at(playerIndex).position;
    return std::any_of(steamClouds_.begin(), steamClouds_.end(), [&](const SteamCloud& cloud) {
        const float dx = position.x - cloud.position.x;
        const float dy = position.y - cloud.position.y;
        return cloud.ownerIndex != playerIndex && dx * dx + dy * dy <= steam_radius * steam_radius;
    });
}

bool Game::finished() const
{
    return players_[0].hp == 0 || players_[1].hp == 0;
}

std::optional<int> Game::winner() const
{
    if (!finished() || (players_[0].hp == 0 && players_[1].hp == 0))
        return std::nullopt;
    return players_[players_[0].hp == 0 ? 1 : 0].player_id;
}
