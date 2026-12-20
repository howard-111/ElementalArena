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

bool players_crossed(Vec2 previousA, Vec2 previousB, Vec2 currentA, Vec2 currentB)
{
    const Vec2 start{previousA.x - previousB.x, previousA.y - previousB.y};
    const Vec2 delta{currentA.x - currentB.x - start.x,
                     currentA.y - currentB.y - start.y};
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

Game::Game(const PlayerArray<PlayerSetup>& setup, std::size_t playerCount, GameMode mode)
    : mode_(mode)
{
    if (playerCount < 2 || playerCount > maxRoomPlayers || (mode == GameMode::Team && playerCount != 4))
        throw std::invalid_argument("Game requires 2 to 4 players");
    players_.resize(playerCount);

    constexpr PlayerArray<Vec2> fourSpawns{{
        {width * .25f, height * .25f}, {width * .75f, height * .25f},
        {width * .25f, height * .75f}, {width * .75f, height * .75f}
    }};
    constexpr std::array<Vec2, 3> threeSpawns{{
        {width * .5f, height * .2f}, {width * .25f, height * .75f},
        {width * .75f, height * .75f}
    }};

    for (std::size_t i = 0; i < playerCount; ++i)
    {
        const auto& source = setup[i];
        if (source.player_id < 0 || !valid_element(source.first) ||
            !valid_element(source.second) || source.first == source.second)
            throw std::invalid_argument("Invalid player setup");
        for (std::size_t j = 0; j < i; ++j)
        {
            if (setup[j].player_id == source.player_id)
                throw std::invalid_argument("Game requires distinct player IDs");
        }

        auto& player = players_[i];
        player.player_id = source.player_id;
        player.team = team_for_slot(mode_, i);
        if (playerCount == 2)
            player.position = {i == 0 ? width * .25f : width * .75f, height * .5f};
        else if (playerCount == 3)
            player.position = threeSpawns[i];
        else
            player.position = fourSpawns[i];

        const Vec2 towardCenter{width * .5f - player.position.x, height * .5f - player.position.y};
        const float length = std::hypot(towardCenter.x, towardCenter.y);
        player.aim = {towardCenter.x / length, towardCenter.y / length};
        player.hp = initial_hp;
        player.max_hp = initial_hp;
        player.first = source.first;
        player.second = source.second;
    }
}

bool Game::advance(const PlayerArray<Vec2>& directions,
                   const PlayerArray<std::optional<Vec2>>& aims,
                   const PlayerArray<std::optional<Vec2>>& shots,
                   const PlayerArray<SkillCasts>& casts,
                   const PlayerArray<ShotReceipt>& receipts)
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

    // Apply room-wide effects before moving anyone so all players see the same start tick.
    for (std::size_t i = 0; i < players_.size(); ++i)
    {
        auto& readyTick = nextSkillTick_[i][comboSlot];
        if (players_[i].hp > 0 && casts[i][comboSlot] && has_mud_combo(players_[i]) && tick_ >= readyTick)
        {
            for (std::size_t j = 0; j < players_.size(); ++j)
            {
                if (is_enemy(i, j) && players_[j].hp > 0)
                    players_[j].mudSlowTicks = mudTicks;
            }
            readyTick = tick_ + mudTicks + skillCooldownTicks;
            changed = true;
        }
    }

    PlayerArray<Vec2> previousPositions{};
    for (std::size_t i = 0; i < players_.size(); ++i)
    {
        auto& player = players_[i];
        previousPositions[i] = player.position;
        if (player.hp <= 0)
            continue;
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
            surfHit_[i].fill(false);
        }

        const bool surfing = tick_ < surfUntilTick_[i];
        changed = changed || player.surfing != surfing;
        player.surfing = surfing;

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

    // Resolve all surf contacts from the same movement step before applying damage.
    PlayerArray<int> surfDamageTaken{};
    for (std::size_t i = 0; i < players_.size(); ++i)
    {
        if (players_[i].hp <= 0 || !players_[i].surfing)
            continue;
        for (std::size_t j = 0; j < players_.size(); ++j)
        {
            if (!is_enemy(i, j) || players_[j].hp <= 0 || surfHit_[i][j])
                continue;
            if (players_crossed(previousPositions[i], previousPositions[j],
                                players_[i].position, players_[j].position))
            {
                surfDamageTaken[j] += surfDamage;
                surfHit_[i][j] = true;
                changed = true;
            }
        }
    }
    for (std::size_t i = 0; i < players_.size(); ++i)
        players_[i].hp = std::max(0, players_[i].hp - surfDamageTaken[i]);

    for (std::size_t i = 0; i < players_.size(); ++i)
    {
        auto& player = players_[i];
        if (receipts[i].receivedThrough > player.processedShotId)
        {
            player.processedShotId = receipts[i].receivedThrough;
            changed = true;
        }
        if (player.hp <= 0)
            continue;
        if (shots[i] && tick_ >= nextShotTick_[i])
        {
            projectiles_.push_back({i, Element::NONE, players_[i].position, *shots[i],
                                    Element::NONE, 0.f, nextProjectileId_++, receipts[i].requestId});
            nextShotTick_[i] = tick_ + cooldownTicks;
        }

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
                        projectiles_.push_back({i, element, player.position, direction,
                                                Element::NONE, 0.f, nextProjectileId_++});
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
                    projectiles_.push_back({i, element, player.position, direction,
                                            secondElement, 0.f, nextProjectileId_++});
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
        std::optional<std::size_t> targetIndex;
        float firstContact = travel;
        Vec2 impact{};
        for (std::size_t i = 0; i < players_.size(); ++i)
        {
            const auto& target = players_[i];
            if (!is_enemy(projectile->ownerIndex, i) || target.hp <= 0 || (blocked && travel <= 0.f))
                continue;

            const Vec2 offset{target.position.x - start.x, target.position.y - start.y};
            const float projection = offset.x * direction.x + offset.y * direction.y;
            const float along = std::clamp(projection, 0.f, travel);
            const Vec2 closest{start.x + along * direction.x, start.y + along * direction.y};
            const float dx = target.position.x - closest.x;
            const float dy = target.position.y - closest.y;
            if (dx * dx + dy * dy > hitRadius * hitRadius)
                continue;

            const float perpendicularSquared = std::max(0.f,
                offset.x * offset.x + offset.y * offset.y - projection * projection);
            const float contact = std::max(0.f, projection -
                std::sqrt(std::max(0.f, hitRadius * hitRadius - perpendicularSquared)));
            if (!targetIndex || contact < firstContact)
            {
                targetIndex = i;
                firstContact = contact;
                impact = closest;
            }
        }
        if (targetIndex)
        {
            if (steam)
                steamClouds_.push_back({projectile->ownerIndex, impact, tick_ + steamLifetimeTicks});
            else
            {
                auto& target = players_[*targetIndex];
                target.hp = std::max(0, target.hp - damage);
            }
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

    clear_inactive_effects();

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
        if (!caster.flame || caster.hp <= 0)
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
        if (age % pulseTicks != 0)
            continue;
        for (std::size_t j = 0; j < players_.size(); ++j)
        {
            auto& target = players_[j];
            if (is_enemy(i, j) && target.hp > 0 && intersects_sector(caster.position, flame.direction,
                    target.position, 0.f, flame_range, flame_half_angle))
                target.hp = std::max(0, target.hp - damage);
        }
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

        for (std::size_t i = 0; i < players_.size(); ++i)
        {
            auto& target = players_[i];
            if (is_enemy(wave.ownerIndex, i) && target.hp > 0 && !wave.hitPlayers[i] &&
                intersects_sector(wave.origin, wave.direction, target.position,
                                  inner, wave.radius, fire_wave_half_angle))
            {
                target.hp = std::max(0, target.hp - damage);
                wave.hitPlayers[i] = true;
            }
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
        if (player.hp <= 0)
            continue;
        bool burning = false;
        bool impact = false;
        for (const auto& zone : meteorZones_)
        {
            if (!is_enemy(zone.ownerIndex, i) || tick_ < zone.impactTick)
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
        for (std::size_t i = 0; i < players_.size(); ++i)
        {
            auto& opponent = players_[i];
            if (!is_enemy(line.ownerIndex, i) || opponent.hp <= 0 || line.hitPlayers[i])
                continue;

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
                line.hitPlayers[i] = true;
                break;
            }
        }
    }
}

bool Game::vision_obscured(std::size_t playerIndex) const
{
    const auto position = players_.at(playerIndex).position;
    return std::any_of(steamClouds_.begin(), steamClouds_.end(), [&](const SteamCloud& cloud) {
        const float dx = position.x - cloud.position.x;
        const float dy = position.y - cloud.position.y;
        return is_enemy(cloud.ownerIndex, playerIndex) && dx * dx + dy * dy <= steam_radius * steam_radius;
    });
}

void Game::clear_inactive_effects()
{
    const bool ended = finished();
    if (ended)
    {
        projectiles_.clear();
        fireWaves_.clear();
        steamClouds_.clear();
        meteorZones_.clear();
        sandWalls_.clear();
        earthSpikeLines_.clear();
    }
    for (auto& player : players_)
    {
        if (ended || player.hp <= 0)
        {
            player.surfing = false;
            player.mudSlowTicks = 0;
            player.flame.reset();
            player.healEffectTicks = 0;
        }
    }
}

void Game::eliminate_player(int playerId)
{
    for (auto& player : players_)
    {
        if (player.player_id == playerId)
        {
            player.hp = 0;
            break;
        }
    }
    clear_inactive_effects();
}

bool Game::is_enemy(std::size_t owner, std::size_t target) const
{
    return owner != target &&
           (mode_ == GameMode::FFA || players_[owner].team != players_[target].team);
}

bool Game::finished() const
{
    if (mode_ == GameMode::FFA)
    {
        return std::count_if(players_.begin(), players_.end(),
            [](const GamePlayer& player) { return player.hp > 0; }) <= 1;
    }

    bool teamAlive[2]{};
    for (const auto& player : players_)
    {
        if (player.hp > 0)
            teamAlive[player.team] = true;
    }
    return !teamAlive[0] || !teamAlive[1];
}

std::optional<int> Game::winner() const
{
    if (mode_ != GameMode::FFA || !finished())
        return std::nullopt;
    const auto survivor = std::find_if(players_.begin(), players_.end(),
        [](const GamePlayer& player) { return player.hp > 0; });
    return survivor == players_.end() ? std::nullopt : std::optional<int>{survivor->player_id};
}

std::optional<int> Game::winner_team() const
{
    if (mode_ != GameMode::Team || !finished())
        return std::nullopt;
    const auto survivor = std::find_if(players_.begin(), players_.end(),
        [](const GamePlayer& player) { return player.hp > 0; });
    return survivor == players_.end() ? std::nullopt : std::optional<int>{survivor->team};
}
