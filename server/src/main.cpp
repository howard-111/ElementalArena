#include <arpa/inet.h>  // host to network byte order transformation
#include <netinet/in.h> // sockaddr_in
#include <sys/socket.h> // socket() / bind() / listen() / accept()
#include <unistd.h>     // close()
#include <cstdio>
#include <iostream>
#include <cerrno>       // errno / EINTR
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>
#include <array>
#include <cstddef>
#include <fcntl.h>      // 設定 socket 為 nonblocking
#include <sys/select.h> // select()
#include <csignal>      // 處理 SIGPIPE
#include <algorithm>    // find_if, max
#include <chrono>       // steady_clock、milliseconds、microseconds
#include <cmath>        // abs, isfinite, hypot
#include <optional>     // std::optional

#include "Framing.h"
#include "Protocol.h"
#include "Server.h"
#include "Room.h"
#include "SelectionMessages.h"

bool set_nonblocking(int fd)
{
    const int flags = fcntl(fd, F_GETFL);
    if (flags == -1)
        return false;

        return fcntl(fd, F_SETFL, flags | O_NONBLOCK) != -1;
}

constexpr std::size_t kMaxOutgoingBytes = 256 * 1024;

void queue_frame(ClientSession& client, const std::vector<unsigned char>& frame)
{
    if (client.dropPending)
    {
        return;
    }

    if (frame.size() > kMaxOutgoingBytes - client.outgoing.size())
    {
        client.dropPending = true;
        return;
    }

    client.outgoing.insert(client.outgoing.end(), frame.begin(), frame.end());
}

constexpr std::size_t maxPlayers = 6;
constexpr std::size_t playersPerRoom = 2;
constexpr std::size_t roomCount = maxPlayers / playersPerRoom;
constexpr std::size_t extraConnections = 2;

using Sessions = std::array<
    ClientSession, roomCount * playersPerRoom + extraConnections>;
using Rooms = std::vector<Room>;

Rooms create_rooms()
{
    Rooms rooms;
    rooms.reserve(roomCount);

    for (std::size_t i = 0; i < roomCount; ++i)
        rooms.emplace_back(static_cast<int>(i + 1));

    return rooms;
}

void broadcast_room_state(const Room& room, Sessions& clients)
{
    auto players = nlohmann::json::array();

    for (std::size_t id = 0; id < clients.size(); id++)
    {
        const auto& client = clients[id];
        if (client.fd != -1 && client.player_id >= 0 &&
            client.room_id == room.id && !client.dropPending)
        {
            const auto& selection = room.selections.at(client.player_id);
            // TODO(與 Client 組員確認)：目前雙方可看到尚未確認的元素選擇。
            players.push_back({
                {"id", client.player_id},
                {"nickname", client.nickname},
                {"first", element_name(selection.first)},
                {"second", element_name(selection.second)},
                {"confirmed", selection.confirmed},
                {"rematch_ready", selection.rematchReady}
            });
        }
    }

    nlohmann::json game_state = nullptr;
    if (room.game)
    {
        const auto winner = room.game->winner();
        auto game_players = nlohmann::json::array();
        for (const auto& player : room.game->players())
        {
            game_players.push_back({
                {"id", player.player_id},
                {"position", {{"x", player.position.x}, {"y", player.position.y}}},
                {"aim", {{"x", player.aim.x}, {"y", player.aim.y}}},
                {"hp", player.hp}, {"max_hp", player.max_hp},
                {"surfing", player.surfing},
                {"mud_slow_ticks", player.mudSlowTicks},
                {"first", element_name(player.first)}, {"second", element_name(player.second)},
                {"cooldowns", {{"q", player.cooldowns[0]}, {"e", player.cooldowns[1]}, {"r", player.cooldowns[2]}}}
            });
        }
        game_state = {
            {"tick", room.game->tick()},
            {"arena", {
                {"width", Game::width},
                {"height", Game::height},
                {"player_radius", Game::player_radius},
                {"projectile_radius", Game::projectile_radius},
                {"fireball_radius", Game::fireball_radius},
            }},
            {"players", game_players},
            {"combat_ended", room.game->finished()},
            {"winner_id", winner ? nlohmann::json(*winner)
                                               : nlohmann::json(nullptr)},
        };
    }

    const auto message = make_message("ROOM_STATE", {
        {"room_id", room.id},
        {"state", room_state_name(room.state)},
        {"rematch_available", room.can_rematch()},
        {"players", players},
        {"game", game_state}
    });
    const auto frame = encode(message.dump());

    for (auto& client : clients)
    {
        if (client.fd != -1 && client.player_id >= 0 &&
            client.room_id == room.id && !client.dropPending)
        {
            queue_frame(client, frame);
        }
    }
}

HelloResult handle_hello(Rooms& rooms, int& nextPlayerId,
                         ClientSession& client,
                         Sessions& clients,
                         const nlohmann::json& message)
{
    if (message.at("type") != "HELLO")
        throw std::runtime_error("Expected HELLO as the first message");

    const auto& payload = message.at("payload");
    const auto name = payload.at("nickname").get<std::string>();
    if (name.empty() || name.size() > 32)
        throw std::runtime_error("Nickname is empty or too long");

    // create_rooms() stores rooms in ascending ID order.
    auto room = rooms.begin();
    for (; room != rooms.end(); ++room)
    {
        if (room->add_player(nextPlayerId))
            break;
    }

    if (room == rooms.end())
    {
        const auto error = make_message("ERROR", {
            {"code", "ROOM_FULL"},
            {"message", "No room is available to join"},
        });
        queue_frame(client, encode(error.dump()));
        client.closeAfterSend = true;
        return HelloResult::ClosingAfterSend;
    }

    client.player_id = nextPlayerId++;
    client.room_id = room->id;
    client.nickname = name;

    const auto welcome = make_message("WELCOME", {
        {"player_id", client.player_id},
    });
    queue_frame(client, encode(welcome.dump()));
    broadcast_room_state(*room, clients);

    std::cout << "Player " << client.player_id << " joined room "
              << room->id << ": " << name << '\n';

    return HelloResult::Joined;
}

namespace {

void disconnect_client(Rooms& rooms, Sessions& clients, ClientSession& client)
{
    const int roomId = client.room_id;
    const int playerId = client.player_id;
    close(client.fd);
    client = ClientSession{};

    if (roomId == 0)
        return;

    auto& room = rooms[roomId - 1];
    if (room.remove_player(playerId))
        broadcast_room_state(room, clients);
}

constexpr int serverPort = 9000;

int open_listener()
{
    const int listenFd = socket(AF_INET, SOCK_STREAM, 0);
    if (listenFd == -1)
    {
        std::perror("socket");
        return -1;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(serverPort);
    address.sin_addr.s_addr = htonl(INADDR_ANY); // 監聽所有本機 IPv4 介面

    if (bind(listenFd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == -1)
    {
        std::perror("bind");
        close(listenFd);
        return -1;
    }

    if (listen(listenFd, 4) == -1) // 最多 4 個連線請求會被留在 queue 中
    {
        std::perror("listen");
        close(listenFd);
        return -1;
    }

    // 雖然應該不太可能 但檢查是否用了超過限制數量的 fd 以及把 listenFd 設為 non-blocking
    if (listenFd >= FD_SETSIZE || !set_nonblocking(listenFd))
    {
        std::cerr << "Cannot monitor listening socket\n";
        close(listenFd);
        return -1;
    }
    return listenFd;
}

void drop_pending_clients(Rooms& rooms, Sessions& clients)
{
    bool dropped;
    do
    {
        dropped = false;
        for (auto& client : clients)
        {
            if (!client.dropPending)
                continue;

            disconnect_client(rooms, clients, client);
            dropped = true;
        }
    } while (dropped);
}

int prepare_socket_sets(int listenFd, const Sessions& clients, fd_set& readable, fd_set& writable)
{
    FD_ZERO(&readable);
    FD_SET(listenFd, &readable);
    FD_ZERO(&writable);

    int maxFd = listenFd;
    for (const auto& client : clients)
    {
        if (client.fd != -1)
        {
            if (!client.closeAfterSend)
                FD_SET(client.fd, &readable);

            if (client.fd > maxFd)
            {
                maxFd = client.fd;
            }

            if (!client.outgoing.empty())
            {
                FD_SET(client.fd, &writable);
            }
        }
    }
    return maxFd;
}

void flush_writable_clients(Rooms& rooms, Sessions& clients, fd_set& writable)
{
    for (auto& client : clients)
    {
        if (client.fd == -1 || !FD_ISSET(client.fd, &writable))
            continue;

        const auto count = send(
            client.fd, client.outgoing.data(), client.outgoing.size(), 0);

        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;

        if (count <= 0)
        {
            disconnect_client(rooms, clients, client);
            continue;
        }

        client.outgoing.erase(
            client.outgoing.begin(), client.outgoing.begin() + count);

        if (client.closeAfterSend && client.outgoing.empty())
            disconnect_client(rooms, clients, client);
    }
}

Vec2 read_aim(const nlohmann::json& aim)
{
    const auto& aimX = aim.at("x");
    const auto& aimY = aim.at("y");
    if (!aimX.is_number() || !aimY.is_number())
        throw std::runtime_error("Aim components must be numbers");

    const double ax = aimX.get<double>();
    const double ay = aimY.get<double>();
    if (!std::isfinite(ax) || !std::isfinite(ay))
        throw std::runtime_error("Aim must be finite");

    const double scale = std::max(std::abs(ax), std::abs(ay));
    if (scale == 0.0)
        throw std::runtime_error("Aim must be nonzero");

    const double length = std::hypot(ax / scale, ay / scale);
    return Vec2{
        static_cast<float>((ax / scale) / length),
        static_cast<float>((ay / scale) / length),
    };
}

void read_ready_clients(Rooms& rooms, int& nextPlayerId,
                        Sessions& clients, fd_set& readable)
{
    for (std::size_t id = 0; id < clients.size(); ++id)
    {
        auto& client = clients[id];
        if (client.fd == -1 || client.dropPending
            || !FD_ISSET(client.fd, &readable))
        {
            continue;
        }

        unsigned char chunk[4096];
        const auto count = recv(client.fd, chunk, sizeof(chunk), 0);

        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;

        if (count <= 0)
        {
            if (count < 0)
                std::perror("recv");

            disconnect_client(rooms, clients, client);

            std::cout << "Slot " << id << " disconnected\n";
            continue;
        }

        client.buffer.insert(client.buffer.end(), chunk, chunk + count);

        try
        {
            std::string text;
            while (!client.dropPending && try_extract(client.buffer, text))
            {
                const auto message = parse_message(text);
                const auto& type = message.at("type");

                if (client.player_id < 0)
                {
                    if (handle_hello(rooms, nextPlayerId, client, clients, message)
                        == HelloResult::ClosingAfterSend)
                    {
                        break;
                    }
                    continue;
                }

                Room& room = rooms[client.room_id - 1];
                if (type == "HELLO")
                {
                    throw std::runtime_error("Expected message other than HELLO");
                }
                else if (type == "SELECT_ELEMENTS" || type == "CONFIRM_SELECTION")
                {
                    const auto error =
                        handle_selection_message(room, client.player_id, message);

                    if (error)
                        queue_frame(client, encode(error->dump()));
                    else
                        broadcast_room_state(room, clients);
                }
                else if (type == "DEV_SIGNAL")
                {
                    const auto signal =
                        message.at("payload").at("message").get<std::string>();
                    if (signal.size() > 256)
                        throw std::runtime_error("DEV_SIGNAL exceeds 256 bytes");

                    const auto forwarded = make_message("DEV_SIGNAL", {
                        {"from_player_id", client.player_id},
                        {"message", signal},
                    });
                    const auto frame = encode(forwarded.dump());

                    for (std::size_t other = 0; other < clients.size(); ++other)
                    {
                        auto& recipient = clients[other];
                        if (other != id && recipient.fd != -1 && recipient.player_id >= 0 &&
                            recipient.room_id == room.id && !recipient.dropPending)
                        {
                            queue_frame(recipient, frame);
                        }
                    }
                }
                else if (type == "PING")
                {
                    const auto& nonce = message.at("payload").at("nonce");
                    if (!nonce.is_number_integer() || nonce < 0)
                        throw std::runtime_error("PING nonce must be a nonnegative integer");

                    const auto pong = make_message("PONG", {{"nonce", nonce}});
                    queue_frame(client, encode(pong.dump()));
                }
                else if (type == "INPUT")
                {
                    if (room.state != RoomState::PLAYING)
                        continue;

                    const auto& payload = message.at("payload");
                    const auto& dx = payload.at("dx");
                    const auto& dy = payload.at("dy");

                    if (!dx.is_number_integer() || !dy.is_number_integer())
                        throw std::runtime_error("INPUT dx and dy must be integers");

                    const double x = dx.get<double>();
                    const double y = dy.get<double>();
                    if (x < -1.0 || x > 1.0 || y < -1.0 || y > 1.0)
                        throw std::runtime_error("INPUT dx and dy must be between -1 and 1");

                    if (payload.contains("aim"))
                    {
                        const auto& aim = payload.at("aim");
                        client.aim = read_aim(aim);
                    }

                    client.moveX = static_cast<int>(x);
                    client.moveY = static_cast<int>(y);
                }
                else if (type == "FIRE" && room.state == RoomState::PLAYING)
                {
                    const auto shot = read_aim(message.at("payload").at("aim"));
                    if (!client.pendingShot)
                        client.pendingShot = shot;
                }
                else if (type == "CAST_SKILL" && room.state == RoomState::PLAYING)
                {
                    const auto& payload = message.at("payload");
                    const auto& slot = payload.at("slot");
                    if (slot != "Q" && slot != "E" && slot != "R")
                        throw std::runtime_error("CAST_SKILL slot must be Q, E, or R");
                    const auto direction = read_aim(payload.at("aim"));
                    const std::size_t index = slot == "Q" ? 0 : (slot == "E" ? 1 : 2);
                    auto& pending = client.pendingCasts[index];
                    if (!pending)
                        pending = direction;
                }
                else if (type == "REMATCH")
                {
                    const bool empty = message.at("payload").empty();
                    if (!empty || !room.request_rematch(client.player_id))
                    {
                        const auto error = make_message("ERROR", {
                            {"code", empty ? "INVALID_STATE" : "INVALID_PAYLOAD"},
                            {"message", empty ? "Rematch is unavailable" : "REMATCH payload must be empty"},
                        });
                        queue_frame(client, encode(error.dump()));
                        continue;
                    }

                    if (room.state == RoomState::SELECTING)
                    {
                        for (auto& session : clients)
                        {
                            if (session.room_id != room.id)
                                continue;
                            session.moveX = 0;
                            session.moveY = 0;
                            session.aim.reset();
                            session.pendingShot.reset();
                            session.pendingCasts = {};
                        }
                    }
                    broadcast_room_state(room, clients);
                }
                else if (type == "LEAVE")
                {
                    disconnect_client(rooms, clients, client);

                    std::cout << "Slot " << id << " disconnected\n";
                    break;
                }
            }
        }
        catch (const std::exception& error)
        {
            std::cerr << "Slot " << id << ": " << error.what() << '\n';
            disconnect_client(rooms, clients, client);
        }
    }
}

void accept_client(int listenFd, Sessions& clients)
{
    const int fd = accept(listenFd, nullptr, nullptr);
    if (fd == -1)
    {
        if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
            std::perror("accept");
        return;
    }

    if (fd >= FD_SETSIZE || !set_nonblocking(fd))
    {
        close(fd);
        return;
    }

    bool assigned = false;
    for (auto& client : clients)
    {
        if (client.fd == -1)
        {
            client.fd = fd;
            assigned = true;
            break;
        }
    }
    if (!assigned)
    {
        std::cout << "All connection slots are occupied\n";
        close(fd);
    }
}

void close_clients(const Sessions& clients)
{
    for (const auto& client : clients)
    {
        if (client.fd != -1)
        {
            close(client.fd);
        }
    }
}

using Clock = std::chrono::steady_clock;
constexpr auto tickInterval = std::chrono::milliseconds(50);

void update_game(Room& room, Sessions& clients)
{
    if (room.state != RoomState::PLAYING || !room.game)
        return;

    auto& game = *room.game;
    std::array<Vec2, 2> directions{};
    std::array<std::optional<Vec2>, 2> aims{};
    std::array<std::optional<Vec2>, 2> shots{};
    std::array<SkillCasts, 2> casts{};
    std::array<ClientSession*, 2> recipients{};

    for (std::size_t i = 0; i < game.players().size(); ++i)
    {
        const int playerId = game.players()[i].player_id;
        const auto session = std::find_if(
            clients.begin(), clients.end(),
            [playerId, roomId = room.id](const ClientSession& client)
            {
                return client.fd != -1 && !client.dropPending
                    && client.room_id == roomId && client.player_id == playerId;
            });

        if (session == clients.end())
            return;

        recipients[i] = &*session;
        directions[i] = {
            static_cast<float>(session->moveX),
            static_cast<float>(session->moveY),
        };
        aims[i] = session->aim;
        session->aim.reset(); // Game keeps the accepted aim until another input changes it.
        shots[i] = session->pendingShot;
        session->pendingShot.reset();
        casts[i] = session->pendingCasts;
        session->pendingCasts = {};
    }

    if (!game.advance(directions, aims, shots, casts))
        return;

    auto players = nlohmann::json::array();
    for (const auto& player : game.players())
    {
        nlohmann::json snapshotPlayer{
            {"id", player.player_id},
            {"x", player.position.x},
            {"y", player.position.y},
            {"hp", player.hp},
            {"surfing", player.surfing},
            {"mud_slow_ticks", player.mudSlowTicks},
            {"cooldowns", {{"q", player.cooldowns[0]}, {"e", player.cooldowns[1]}, {"r", player.cooldowns[2]}}},
            {"aim", {{"x", player.aim.x}, {"y", player.aim.y}}},
        };
        if (player.flame)
        {
            const auto& flame = *player.flame;
            snapshotPlayer["flame"] = {
                {"aim", {{"x", flame.direction.x}, {"y", flame.direction.y}}},
                {"range", Game::flame_range},
                {"half_angle", Game::flame_half_angle},
                {"age", game.tick() - flame.startTick},
            };
        }
        if (player.healEffectTicks > 0)
            snapshotPlayer["heal_effect"] = static_cast<float>(player.healEffectTicks) / Game::heal_effect_ticks;
        players.push_back(snapshotPlayer);
    }

    auto projectiles = nlohmann::json::array();
    for (const auto& projectile : game.projectiles())
    {
        const auto element = projectile.element;
        const bool windBlade = projectile.is_wind_blade();
        const char* kind = projectile.secondElement != Element::NONE ? "COMBO" : "BASIC";
        if (windBlade)
            kind = "WIND_BLADE";

        nlohmann::json snapshotProjectile{
            {"x", projectile.position.x},
            {"y", projectile.position.y},
            {"kind", kind},
            {"element", element_name(element)},
        };
        if (projectile.secondElement != Element::NONE)
            snapshotProjectile["second_element"] = element_name(projectile.secondElement);
        if (windBlade)
        {
            snapshotProjectile["aim"] = {{"x", projectile.direction.x}, {"y", projectile.direction.y}};
            snapshotProjectile["radius"] = Game::wind_blade_radius;
        }
        projectiles.push_back(snapshotProjectile);
    }

    auto clouds = nlohmann::json::array();
    for (const auto& cloud : game.steam_clouds())
        clouds.push_back({{"x", cloud.position.x}, {"y", cloud.position.y}, {"radius", Game::steam_radius}});

    auto waves = nlohmann::json::array();
    for (const auto& wave : game.fire_waves())
    {
        waves.push_back({
            {"x", wave.origin.x},
            {"y", wave.origin.y},
            {"aim", {{"x", wave.direction.x}, {"y", wave.direction.y}}},
            {"radius", wave.radius},
            {"half_angle", Game::fire_wave_half_angle},
            {"thickness", Game::fire_wave_thickness},
        });
    }

    auto meteors = nlohmann::json::array();
    for (const auto& zone : game.meteor_zones())
    {
        const bool falling = game.tick() < zone.impactTick;
        meteors.push_back({
            {"x", zone.position.x},
            {"y", zone.position.y},
            {"radius", Game::meteor_radius()},
            {"impact_in", falling ? zone.impactTick - game.tick() : 0},
            {"burn_age", falling ? 0 : game.tick() - zone.impactTick},
        });
    }

    auto sandWalls = nlohmann::json::array();
    for (const auto& wall : game.sand_walls())
    {
        sandWalls.push_back({
            {"x", wall.apex.x},
            {"y", wall.apex.y},
            {"normal", {{"x", wall.normal.x}, {"y", wall.normal.y}}},
            {"width", Game::sand_wall_width()},
            {"radius", Game::sand_wall_radius},
            {"half_angle", Game::sand_wall_half_angle},
            {"thickness", Game::sand_wall_thickness},
        });
    }

    auto spikes = nlohmann::json::array();
    for (const auto& spike : game.earth_spikes())
    {
        spikes.push_back({
            {"x", spike.position.x},
            {"y", spike.position.y},
            {"radius", Game::earth_spike_radius},
            {"impact_in", spike.impactTick > game.tick() ? spike.impactTick - game.tick() : 0},
        });
    }

    const nlohmann::json payload{
        {"tick", game.tick()},
        {"players", players},
        {"projectiles", projectiles},
        {"steam_clouds", clouds},
        {"fire_waves", waves},
        {"meteor_zones", meteors},
        {"sand_walls", sandWalls},
        {"earth_spikes", spikes},
        {"vision_obscured", false},
    };
    const auto frame = encode(make_message("GAME_SNAPSHOT", payload).dump());

    for (std::size_t i = 0; i < recipients.size(); ++i)
    {
        if (game.vision_obscured(i))
        {
            auto obscured = payload;
            obscured["players"] = nlohmann::json::array({players[i]});
            obscured["projectiles"] = nlohmann::json::array();
            obscured["fire_waves"] = nlohmann::json::array();
            obscured["meteor_zones"] = nlohmann::json::array();
            obscured["sand_walls"] = nlohmann::json::array();
            obscured["earth_spikes"] = nlohmann::json::array();
            obscured["vision_obscured"] = true;
            queue_frame(*recipients[i], encode(make_message("GAME_SNAPSHOT", obscured).dump()));
        }
        else
            queue_frame(*recipients[i], frame);
    }

    if (game.finished())
    {
        room.state = RoomState::FINISHED;
        broadcast_room_state(room, clients);
    }
}

} // namespace

int main()
{
    std::signal(SIGPIPE, SIG_IGN);

    const int listenFd = open_listener();
    if (listenFd == -1)
        return 1;

    Sessions clients{};
    Rooms rooms = create_rooms();
    int nextPlayerId = 0;
    std::cout << "Listening on 0.0.0.0:" << serverPort << '\n';

    auto nextTick = Clock::now() + tickInterval;
    while (true)
    {
        drop_pending_clients(rooms, clients);

        fd_set readable;
        fd_set writable;
        const int maxFd = prepare_socket_sets(listenFd, clients, readable, writable);

        const auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(nextTick - Clock::now());
        timeval timeout{};
        if (remaining.count() > 0)
            timeout.tv_usec = remaining.count();

        if (select(maxFd + 1, &readable, &writable, nullptr, &timeout) == -1)
        {
            if (errno == EINTR)
                continue;
            std::perror("select");
            break;
        }

        flush_writable_clients(rooms, clients, writable);
        read_ready_clients(rooms, nextPlayerId, clients, readable);
        if (FD_ISSET(listenFd, &readable))
            accept_client(listenFd, clients);

        // 到了下一個 tick 後就更新 client 位置
        const auto now = Clock::now();
        if (now >= nextTick)
        {
            for (auto& room : rooms)
                update_game(room, clients);
            nextTick = now + tickInterval;
        }
    }

    close_clients(clients);
    close(listenFd);
    return 0;
}
