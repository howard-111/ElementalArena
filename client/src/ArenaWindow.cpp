#include "ArenaWindow.h"

#include "Framing.h" // encode, try_extract
#include "Protocol.h" // make_message, parse_message

#include <SFML/Graphics.hpp> // RenderWindow, shapes, view, events, mouse
#include <array> // std::array
#include <cerrno> // errno, EINTR, EAGAIN, EWOULDBLOCK
#include <cmath> // std::hypot
#include <map> // std::map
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

struct ArenaState {
    std::string phase = "WAITING";
    std::string error;
    int roomId = 0;
    std::size_t roomPlayers = 0;
    bool confirmed = false;
    bool confirmationPending = false;
    int first = -1;
    int second = -1;
    sf::Vector2f arenaSize{1280.f, 720.f};
    std::map<int, sf::Vector2f> positions;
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
    for (const auto& player : players)
    {
        if (player.at("id") == localId)
            state.confirmed = player.at("confirmed").get<bool>();
    }

    if (state.phase != previousPhase)
        state.error.clear();

    if (state.phase == "WAITING")
    {
        state.first = -1;
        state.second = -1;
        state.confirmationPending = false;
    }
    if (state.confirmed)
        state.confirmationPending = false;

    state.positions.clear();
    const auto& game = payload.at("game");
    if (state.phase != "PLAYING" || game.is_null())
        return;

    const auto& arena = game.at("arena");
    state.arenaSize = {arena.at("width").get<float>(), arena.at("height").get<float>()};
    for (const auto& player : game.at("players"))
    {
        const auto& position = player.at("position");
        state.positions[player.at("id").get<int>()] = {
            position.at("x").get<float>(), position.at("y").get<float>()
        };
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
                state.positions[player.at("id").get<int>()] = {
                    player.at("x").get<float>(), player.at("y").get<float>()
                };
        }
        else if (type == "ERROR")
        {
            state.confirmationPending = false;
            state.error = payload.at("message").get<std::string>();
        }
    }
    return true;
}

void handle_selection_key(int fd, ArenaState& state, Key key)
{
    if (state.confirmed || state.confirmationPending)
        return;

    constexpr std::array<Key, 4> elementKeys{Key::Num1, Key::Num2, Key::Num3, Key::Num4};
    for (std::size_t i = 0; i < elementKeys.size(); ++i)
    {
        if (key != elementKeys[i])
            continue;
        const auto element = static_cast<int>(i);
        if (state.first == -1 || state.second != -1)
        {
            state.first = element;
            state.second = -1;
        }
        else if (state.first != element)
            state.second = element;
        state.error.clear();
        return;
    }

    if (key == Key::Enter && state.first >= 0 && state.second >= 0)
    {
        send_message(fd, "SELECT_ELEMENTS", {
            {"first", elements[state.first]}, {"second", elements[state.second]}
        });
        send_message(fd, "CONFIRM_SELECTION", Json::object());
        state.confirmationPending = true;
        state.error.clear();
    }
}

std::string window_title(const ArenaState& state)
{
    const auto label = "Elemental Arena | Room " + std::to_string(state.roomId) + " | ";
    if (!state.error.empty())
        return label + state.error;
    if (state.phase == "PLAYING")
        return label + "WASD to move | Mouse to aim";
    if (state.phase == "FINISHED")
        return label + "Match ended | Esc to leave";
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

void draw_selection(sf::RenderWindow& window, const ArenaState& state)
{
    for (std::size_t i = 0; i < elementColors.size(); ++i)
    {
        sf::RectangleShape tile({136.f, 200.f});
        tile.setPosition({100.f + 188.f * static_cast<float>(i), 170.f});
        tile.setFillColor(elementColors[i]);
        const auto index = static_cast<int>(i);
        if (index == state.first || index == state.second)
        {
            tile.setOutlineThickness(5.f);
            tile.setOutlineColor(index == state.first ? sf::Color::White : sf::Color::Yellow);
        }
        window.draw(tile);
    }
}

void draw_game(sf::RenderWindow& window, const ArenaState& state, int localId)
{
    const sf::FloatRect area({-24.f, -24.f}, state.arenaSize + sf::Vector2f{48.f, 48.f});
    window.setView(sf::View(area));

    sf::RectangleShape floor(state.arenaSize);
    floor.setFillColor(sf::Color(32, 44, 57));
    window.draw(floor);

    for (const auto& [id, position] : state.positions)
    {
        sf::CircleShape player(15.f);
        player.setOrigin({15.f, 15.f});
        player.setPosition(position);
        player.setFillColor(id == localId ? sf::Color(115, 216, 242) : sf::Color(251, 183, 100));
        window.draw(player);

        if (id == localId && window.hasFocus())
        {
            const auto mouse = window.mapPixelToCoords(sf::Mouse::getPosition(window));
            const auto offset = mouse - position;
            const float distance = std::hypot(offset.x, offset.y);
            if (distance > 0.f)
            {
                const std::array<sf::Vertex, 2> aim{
                    sf::Vertex{position, sf::Color::White},
                    sf::Vertex{position + offset / distance * 42.f, sf::Color::White}
                };
                window.draw(aim.data(), aim.size(), sf::PrimitiveType::Lines);
            }
        }
    }
    window.setView(window.getDefaultView());
}

} // namespace

void run_arena_window(int serverFd, int localId, std::vector<unsigned char>& receiveBuffer)
{
    sf::RenderWindow window(sf::VideoMode({920u, 520u}), "Elemental Arena",
                            sf::Style::Titlebar | sf::Style::Close);
    window.setFramerateLimit(60);
    window.setKeyRepeatEnabled(false);

    ArenaState state;
    MovementKeys keys;
    sf::Vector2i lastDirection{};
    std::string lastTitle;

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
            }
            if (const auto* released = event->getIf<sf::Event::KeyReleased>())
                keys.set(released->code, false);
        }

        const auto direction = window.hasFocus() ? keys.direction() : sf::Vector2i{};
        if (state.phase != "PLAYING")
            lastDirection = {};
        else if (direction != lastDirection)
        {
            send_message(serverFd, "INPUT", {{"dx", direction.x}, {"dy", direction.y}});
            lastDirection = direction;
        }

        const auto title = window_title(state);
        if (title != lastTitle)
        {
            window.setTitle(title);
            lastTitle = title;
        }
        window.clear(sf::Color(19, 26, 34));
        if (state.phase == "SELECTING")
            draw_selection(window, state);
        else if (state.phase == "PLAYING")
            draw_game(window, state, localId);
        window.display();
    }
}
