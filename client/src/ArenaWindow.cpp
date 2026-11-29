#include "ArenaWindow.h"

#include "Framing.h" // encode, try_extract
#include "Protocol.h" // make_message, parse_message

#include <SFML/Graphics.hpp> // RenderWindow, shapes, view, events, mouse
#include <algorithm> // std::clamp, std::find
#include <vector> // std::vector
#include <array> // std::array
#include <cerrno> // errno, EINTR, EAGAIN, EWOULDBLOCK
#include <cmath> // std::hypot
#include <filesystem> // std::filesystem::exists
#include <system_error> // std::error_code
#include <map> // std::map
#include <optional> // std::optional
#include <stdexcept> // std::runtime_error
#include <string> // std::string
#include <sys/socket.h> // recv, MSG_DONTWAIT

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

struct RenderedProjectile {
    sf::Vector2f position;
    bool skill;
    sf::Color color;
    std::optional<sf::Color> outline;
};

struct ArenaState {
    std::string phase = "WAITING";
    std::string error;
    int roomId = 0;
    std::size_t roomPlayers = 0;
    bool confirmed = false;
    bool opponentConfirmed = false;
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
    std::map<int, int> hp;
    std::map<int, int> maxHp;
    std::vector<RenderedProjectile> projectiles;
    std::map<int, sf::Vector2f> positions;
    std::map<int, sf::Vector2f> aims;
};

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

void send_message(int fd, const std::string& type, const Json& payload)
{
    if (!send_frame(fd, encode(make_message(type, payload).dump())))
        throw std::runtime_error("Could not send " + type);
}

void apply_room_state(ArenaState& state, const Json& payload, int localId)
{
    const auto previousPhase = state.phase;
    state.phase = payload.at("state").get<std::string>();
    state.roomId = payload.at("room_id").get<int>();
    const auto& players = payload.at("players");
    state.roomPlayers = players.size();
    state.confirmed = false;
    state.opponentConfirmed = false;
    state.rematchAvailable = payload.value("rematch_available", false);
    state.rematchReady = false;
    for (const auto& player : players)
    {
        if (player.at("id") == localId)
        {
            state.confirmed = player.at("confirmed").get<bool>();
            state.rematchReady = player.value("rematch_ready", false);
        }
        else
            state.opponentConfirmed = player.at("confirmed").get<bool>();
    }

    if (state.phase != previousPhase)
        state.error.clear();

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
    state.skillElements = {};
    state.skillCooldowns = {};
    state.combatEnded = false;
    state.winner.reset();
    state.aims.clear();
    const auto& game = payload.at("game");
    if (game.is_null())
        return;
    state.combatEnded = game.value("combat_ended", false);
    if (state.phase != "PLAYING" && !state.combatEnded)
        return;

    if (game.contains("winner_id") && !game.at("winner_id").is_null())
        state.winner = game.at("winner_id").get<int>();
    const auto& arena = game.at("arena");
    state.arenaSize = {arena.at("width").get<float>(), arena.at("height").get<float>()};
    state.playerRadius = arena.value("player_radius", 15.f);
    state.projectileRadius = arena.value("projectile_radius", 4.f);
    state.fireballRadius = arena.value("fireball_radius", 8.f);
    for (const auto& player : game.at("players"))
    {
        const auto& position = player.at("position");
        const int id = player.at("id").get<int>();
        state.hp[id] = player.at("hp").get<int>();
        state.maxHp[id] = player.at("max_hp").get<int>();
        if (id == localId)
        {
            const auto first = player.at("first").get<std::string>();
            const auto second = player.at("second").get<std::string>();
            state.skillElements = {first, second, first + "+" + second};
        }
        state.positions[id] = {position.at("x").get<float>(), position.at("y").get<float>()};
        const auto& aim = player.at("aim");
        state.aims[id] = {aim.at("x").get<float>(), aim.at("y").get<float>()};
    }
}

bool receive_updates(int fd, std::vector<unsigned char>& buffer,
                     ArenaState& state, int localId)
{
    unsigned char chunk[4096];
    const auto count = recv(fd, chunk, sizeof(chunk), MSG_DONTWAIT);
    if (count == 0)
        return false;
    if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
        throw std::runtime_error("Could not receive server data");
    if (count > 0)
        buffer.insert(buffer.end(), chunk, chunk + count);

    std::string text;
    while (try_extract(buffer, text))
    {
        const auto message = parse_message(text);
        const auto& type = message.at("type");
        const auto& payload = message.at("payload");

        if (type == "ROOM_STATE")
            apply_room_state(state, payload, localId);
        else if (type == "GAME_SNAPSHOT" && state.phase == "PLAYING")
        {
            for (const auto& player : payload.at("players"))
            {
                const int id = player.at("id").get<int>();
                state.positions[id] = {player.at("x").get<float>(), player.at("y").get<float>()};
                if (id == localId && player.contains("cooldowns"))
                {
                    const auto& cooldowns = player.at("cooldowns");
                    state.skillCooldowns = {cooldowns.at("q").get<float>(),
                                            cooldowns.at("e").get<float>(),
                                            cooldowns.value("r", 0.f)};
                }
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
                    state.projectiles.push_back({
                        {projectile.at("x").get<float>(), projectile.at("y").get<float>()},
                        kind == "FIREBALL" || kind == "ELEMENTAL" || kind == "COMBO",
                        color,
                        outline,
                    });
                }
            }
        }
        else if (type == "ERROR")
        {
            state.confirmationPending = false;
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

std::string window_title(const ArenaState& state, int localId)
{
    const auto label = "Elemental Arena | Room " + std::to_string(state.roomId) + " | ";
    if (!state.error.empty())
        return label + state.error;
    if (state.phase == "PLAYING")
    {
        std::string title = label + "WASD | LMB fire | F3";
        constexpr std::array<const char*, 3> skillLabels{" | Q ", " | E ", " | R "};
        for (std::size_t slot = 0; slot < state.skillElements.size(); ++slot)
        {
            title += skillLabels[slot];
            title += state.skillElements[slot];
            if (state.skillCooldowns[slot] > 0.f)
                title += " (" + std::to_string(static_cast<int>(std::ceil(state.skillCooldowns[slot]))) + "s)";
        }
        return title;
    }
    if (state.phase == "FINISHED")
    {
        if (!state.combatEnded)
            return label + "Opponent disconnected | Esc to leave";
        const auto result = !state.winner ? "Draw" : (*state.winner == localId ? "You win" : "You lose");
        std::string title = label + result;
        if (state.rematchAvailable)
            title += state.rematchReady ? " | Waiting for opponent" : " | Enter rematch";
        return title + " | Esc to leave";
    }
    if (state.phase != "SELECTING")
        return label + "Waiting for players (" + std::to_string(state.roomPlayers) + "/2)";
    if (state.confirmed || state.confirmationPending)
        return label + "Waiting for confirmation";

    std::string title = label + "1 Fire   2 Water   3 Earth   4 Wind";
    if (state.first >= 0)
        title += " | " + std::string(elements[state.first]);
    if (state.second >= 0)
        title += " + " + std::string(elements[state.second]) + " | Enter";
    return title;
}

sf::View arena_view(const ArenaState& state, sf::Vector2u windowSize)
{
    const sf::Vector2f size = state.arenaSize + sf::Vector2f{48.f, 48.f};
    sf::View view(sf::FloatRect({-24.f, -24.f}, size));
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
                                     const ArenaState& state, int localId, sf::Vector2i pixel)
{
    const auto player = state.positions.find(localId);
    if (!window.hasFocus() || player == state.positions.end())
        return std::nullopt;

    const auto mouse = window.mapPixelToCoords(pixel, arena_view(state, window.getSize()));
    const auto offset = mouse - player->second;
    const float length = std::hypot(offset.x, offset.y);
    if (length == 0.f)
        return std::nullopt;

    return offset / length;
}

void draw_game(sf::RenderWindow& window, const ArenaState& state, int localId,
               const std::optional<sf::Vector2f>& localAim, bool showHitboxes)
{
    window.setView(arena_view(state, window.getSize()));

    sf::RectangleShape floor(state.arenaSize);
    floor.setFillColor(sf::Color(32, 44, 57));
    window.draw(floor);

    for (const auto& shot : state.projectiles)
    {
        const float radius = shot.skill ? state.fireballRadius : state.projectileRadius;
        sf::CircleShape projectile(radius);
        projectile.setOrigin({radius, radius});
        projectile.setPosition(shot.position);
        projectile.setFillColor(shot.color);
        if (shot.outline)
        {
            projectile.setOutlineColor(*shot.outline);
            projectile.setOutlineThickness(-2.f);
        }
        window.draw(projectile);
    }

    for (const auto& [id, position] : state.positions)
    {
        sf::CircleShape player(state.playerRadius);
        player.setOrigin({state.playerRadius, state.playerRadius});
        player.setPosition(position);
        player.setFillColor(id == localId ? sf::Color(115, 216, 242) : sf::Color(251, 183, 100));
        if (showHitboxes)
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

        const auto aim = state.aims.find(id);
        if (aim == state.aims.end())
            continue;

        const auto direction = id == localId && localAim ? *localAim : aim->second;
        const std::array<sf::Vertex, 2> line{
            sf::Vertex{position, sf::Color::White},
            sf::Vertex{position + direction * 42.f, sf::Color::White}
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

void draw_lobby(sf::RenderTarget& window, const sf::Font& font, const ArenaState& state)
{
    const float center = window.getDefaultView().getSize().x / 2.f;
    draw_label(window, font, "Waiting for an opponent", 32u, {center, 202.f}, sf::Color::White);
    const auto status = state.roomId == 0 ? std::string("Joining room")
        : "Room " + std::to_string(state.roomId) + "  /  " + std::to_string(state.roomPlayers) + " of 2 players";
    draw_label(window, font, status, 18u, {center, 255.f}, sf::Color(158, 181, 205));
    draw_label(window, font, "Esc  /  Leave", 15u, {center, 360.f}, sf::Color(179, 190, 207));
}

void draw_selection(sf::RenderTarget& window, const sf::Font* font, const ArenaState& state,
                    const SelectionLayout& layout, sf::Vector2f mouse)
{
    const float center = window.getDefaultView().getSize().x / 2.f;
    const sf::Color muted(158, 181, 205);
    const bool locked = state.confirmed || state.confirmationPending;
    if (font)
    {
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

    const auto status = !state.error.empty() ? state.error
        : state.confirmed ? "Waiting for opponent"
        : state.confirmationPending ? "Confirming selection"
        : state.opponentConfirmed ? "Opponent is ready"
        : "Click a card or press 1-4";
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
}

void draw_skill_hud(sf::RenderWindow& window, const sf::Font& font, const ArenaState& state)
{
    constexpr std::array<const char*, 3> keys{"Q", "E", "R"};
    constexpr float width = 210.f;
    constexpr float gap = 12.f;
    const sf::Vector2f viewport{window.getSize()};
    const float start = (viewport.x - (width * keys.size() + gap * (keys.size() - 1))) / 2.f;
    const float y = viewport.y - hudHeight + 7.f;

    for (std::size_t slot = 0; slot < keys.size(); ++slot)
    {
        const float x = start + static_cast<float>(slot) * (width + gap);
        const float cooldown = state.skillCooldowns[slot];
        const bool ready = cooldown <= 0.f;
        const auto accent = element_color(state.skillElements[slot], sf::Color(193, 164, 255));
        sf::RectangleShape card({width, 60.f});
        card.setPosition({x, y});
        card.setFillColor(sf::Color(25, 36, 49));
        card.setOutlineThickness(-1.f);
        card.setOutlineColor(ready ? accent : sf::Color(69, 81, 97));
        window.draw(card);

        draw_label(window, font, keys[slot], 23u, {x + 25.f, y + 29.f}, accent);
        draw_label(window, font, state.skillElements[slot], 14u, {x + 120.f, y + 20.f}, sf::Color::White);
        const auto seconds = static_cast<int>(std::ceil(cooldown * 10.f));
        const auto status = ready ? "READY"
            : std::to_string(seconds / 10) + "." + std::to_string(seconds % 10) + "s";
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

    std::string result = "Opponent disconnected";
    if (state.combatEnded)
        result = !state.winner ? "Draw" : (*state.winner == localId ? "You win" : "You lose");
    draw_label(window, font, result, 30u, {center.x, center.y - 31.f}, sf::Color::White);
    if (state.rematchAvailable)
    {
        draw_label(window, font, state.rematchReady ? "Waiting for opponent" : "Enter  /  Rematch",
                   20u, {center.x, center.y + 14.f}, sf::Color(136, 222, 235));
    }
    draw_label(window, font, "Esc  /  Leave", 16u,
               {center.x, center.y + 49.f}, sf::Color(179, 190, 207));
}

} // namespace

void run_arena_window(int serverFd, int localId, std::vector<unsigned char>& receiveBuffer)
{
    sf::RenderWindow window(sf::VideoMode({920u, 520u}), "Elemental Arena",
                            sf::Style::Titlebar | sf::Style::Close);
    window.setFramerateLimit(60);
    window.setKeyRepeatEnabled(false);

    sf::Font interfaceFont;
    const bool hasInterfaceFont = load_interface_font(interfaceFont);

    ArenaState state;
    MovementKeys keys;
    sf::Vector2i lastDirection{};
    std::optional<sf::Vector2f> lastAim;
    std::string lastTitle;
    bool showHitboxes = false;
    const auto selectionLayout = selection_layout(window.getDefaultView().getSize());

    while (window.isOpen())
    {
        if (!receive_updates(serverFd, receiveBuffer, state, localId))
            return;

        while (const auto event = window.pollEvent())
        {
            const auto* pressed = event->getIf<sf::Event::KeyPressed>();
            if (event->is<sf::Event::Closed>() || (pressed && pressed->code == Key::Escape))
            {
                send_message(serverFd, "LEAVE", Json::object());
                return;
            }

            if (event->is<sf::Event::FocusLost>())
                keys = MovementKeys{};
            if (pressed)
            {
                keys.set(pressed->code, true);
                if (state.phase == "SELECTING")
                    handle_selection_key(serverFd, state, pressed->code);
                if (state.phase == "FINISHED" && pressed->code == Key::Enter
                    && state.rematchAvailable && !state.rematchReady)
                {
                    send_message(serverFd, "REMATCH", Json::object());
                }
                if (state.phase == "PLAYING" && pressed->code == Key::F3)
                    showHitboxes = !showHitboxes;
                if (state.phase == "PLAYING" && window.hasFocus()
                    && (pressed->code == Key::Q || pressed->code == Key::E || pressed->code == Key::R))
                {
                    const auto aim = mouse_aim(window, state, localId, sf::Mouse::getPosition(window));
                    const auto previousAim = state.aims.find(localId);
                    if (aim || previousAim != state.aims.end())
                    {
                        const auto direction = aim ? *aim : previousAim->second;
                        send_message(serverFd, "CAST_SKILL", {
                            {"slot", pressed->code == Key::Q ? "Q" : (pressed->code == Key::E ? "E" : "R")},
                            {"aim", {{"x", direction.x}, {"y", direction.y}}},
                        });
                    }
                }
            }
            if (const auto* click = event->getIf<sf::Event::MouseButtonPressed>();
                click && click->button == sf::Mouse::Button::Left
                && window.hasFocus())
            {
                if (state.phase == "SELECTING")
                {
                    handle_selection_click(serverFd, state, selectionLayout,
                        window.mapPixelToCoords(click->position, window.getDefaultView()));
                    continue;
                }
                if (state.phase != "PLAYING")
                    continue;

                const auto aim = mouse_aim(window, state, localId, click->position);
                const auto previousAim = state.aims.find(localId);
                if (aim || previousAim != state.aims.end())
                {
                    const auto direction = aim ? *aim : previousAim->second;
                    send_message(serverFd, "FIRE", {
                        {"aim", {{"x", direction.x}, {"y", direction.y}}}
                    });
                }
            }
            if (const auto* released = event->getIf<sf::Event::KeyReleased>())
                keys.set(released->code, false);
        }

        const auto direction = window.hasFocus() ? keys.direction() : sf::Vector2i{};
        std::optional<sf::Vector2f> localAim;
        if (state.phase == "PLAYING")
        {
            localAim = mouse_aim(window, state, localId, sf::Mouse::getPosition(window));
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

        const auto title = window_title(state, localId);
        if (title != lastTitle)
        {
            window.setTitle(title);
            lastTitle = title;
        }
        window.clear(sf::Color(19, 26, 34));
        if (state.phase == "WAITING" && hasInterfaceFont)
            draw_lobby(window, interfaceFont, state);
        else if (state.phase == "SELECTING")
            draw_selection(window, hasInterfaceFont ? &interfaceFont : nullptr, state, selectionLayout,
                           window.mapPixelToCoords(sf::Mouse::getPosition(window), window.getDefaultView()));
        else if (state.phase == "PLAYING" || state.combatEnded)
            draw_game(window, state, localId, localAim, showHitboxes);
        if (hasInterfaceFont && state.phase == "PLAYING")
            draw_skill_hud(window, interfaceFont, state);
        if (hasInterfaceFont && state.phase == "FINISHED")
            draw_result(window, interfaceFont, state, localId);
        window.display();
    }
}
