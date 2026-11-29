#include "Game.h"
#include <stdexcept>
#include <algorithm> // std::clamp, std::max
#include <cmath>     

namespace {
bool valid_element(Element element)
{
    return element == Element::FIRE || element == Element::WATER ||
           element == Element::EARTH || element == Element::WIND;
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
                   const std::array<SkillDirections, 2>& casts)
{
    if (finished())
        return false;

    constexpr float step = 10.0f;
    ++tick_;

    bool changed = false;
    for (std::size_t i = 0; i < players_.size(); ++i)
    {
        auto& player = players_[i];
        if (const auto& aim = aims[i]; aim && (aim->x != player.aim.x || aim->y != player.aim.y))
        {
            player.aim = *aim;
            changed = true;
        }

        const auto& direction = directions[i];
        const float length = std::hypot(direction.x, direction.y); // 算斜邊長 （a^2 + b^2 = c^2）
        if (length == 0.0f)
            continue;

        auto& position = player.position;
        const float x = std::clamp(position.x + step * direction.x / length,
                                   player_radius, width - player_radius);
        const float y = std::clamp(position.y + step * direction.y / length,
                                   player_radius, height - player_radius);

        changed = changed || x != position.x || y != position.y;
        position = {x, y};
    }

    // Simulate the whole segment so a fast projectile cannot skip a hitbox.
    constexpr std::uint64_t cooldownTicks = 5;
    constexpr std::uint64_t skillCooldownTicks = 40;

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
            const auto& direction = casts[i][slot];
            if (direction && tick_ >= readyTick)
            {
                const auto secondElement = slot == 2 ? player.second : Element::NONE;
                projectiles_.push_back({i, elements[slot], player.position, *direction, secondElement});
                readyTick = tick_ + skillCooldownTicks;
            }

            const auto remainingTicks = tick_ < readyTick ? readyTick - tick_ : 0;
            const float remaining = static_cast<float>(remainingTicks) / 20.0f;
            changed = changed || player.cooldowns[slot] != remaining;
            player.cooldowns[slot] = remaining;
        }
    }

    changed = changed || !projectiles_.empty();
    for (auto projectile = projectiles_.begin(); projectile != projectiles_.end();)
    {
        auto& target = players_[1 - projectile->ownerIndex];
        const auto start = projectile->position;
        const auto direction = projectile->direction;
        const bool skill = projectile->element != Element::NONE;
        const float projectileStep = skill ? 40.0f : 60.0f;
        const float hitRadius = player_radius + (skill ? fireball_radius : projectile_radius);
        const int damage = skill ? 35 : 20;
        const float along = std::clamp(
            (target.position.x - start.x) * direction.x
            + (target.position.y - start.y) * direction.y, 0.0f, projectileStep);
        const float dx = target.position.x - (start.x + along * direction.x);
        const float dy = target.position.y - (start.y + along * direction.y);
        if (dx * dx + dy * dy <= hitRadius * hitRadius)
        {
            target.hp = std::max(0, target.hp - damage);
            projectile = projectiles_.erase(projectile);
            continue;
        }

        projectile->position = {start.x + projectileStep * direction.x,
                                start.y + projectileStep * direction.y};
        const auto& end = projectile->position;
        if (end.x < 0 || end.x > width || end.y < 0 || end.y > height)
            projectile = projectiles_.erase(projectile);
        else
            ++projectile;
    }
    if (finished())
        projectiles_.clear();

    return changed;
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
