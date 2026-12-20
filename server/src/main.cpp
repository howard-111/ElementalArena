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
#include <algorithm>    // max
#include <chrono>       // steady_clock、milliseconds、microseconds
#include <cmath>        // abs, isfinite, hypot
#include <optional>     // std::optional

#include "Framing.h"
#include "Protocol.h"
#include "Server.h"
#include "ServerProfiler.h" // ServerProfiler
#include "GameLoop.h" // TickScheduler
#include "Lobby.h" // LobbyQueue
#include <limits> // std::numeric_limits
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

#ifndef ARENA_MAX_PLAYERS
#define ARENA_MAX_PLAYERS 6
#endif
constexpr std::size_t maxPlayers = ARENA_MAX_PLAYERS;
constexpr std::size_t playersPerRoom = 2;
constexpr std::size_t maxRooms = maxPlayers / playersPerRoom;
constexpr std::size_t extraConnections = 2;

using Sessions = SessionManager<maxPlayers + extraConnections>;

void broadcast_room_state(const Room& room, Sessions& clients)
{
    auto players = nlohmann::json::array();

    for (std::size_t slot = 0; slot < room.member.size(); ++slot)
    {
        const int playerId = room.member[slot];
        const auto* client = clients.find_room_session(playerId, room.id);
        if (!client)
            continue;

        const auto& selection = room.selections.at(playerId);
        // TODO(與 Client 組員確認)：目前雙方可看到尚未確認的元素選擇。
        players.push_back({
            {"id", playerId},
            {"team", team_for_slot(room.mode, slot)},
            {"nickname", client->nickname},
            {"connected", client->fd != -1 && !client->dropPending},
            {"first", element_name(selection.first)},
            {"second", element_name(selection.second)},
            {"confirmed", selection.confirmed},
            {"rematch_ready", selection.rematchReady}
        });
    }

    nlohmann::json game_state = nullptr;
    if (room.game)
    {
        const auto winner = room.game->winner();
        const auto winnerTeam = room.game->winner_team();
        auto game_players = nlohmann::json::array();
        for (const auto& player : room.game->players())
        {
            game_players.push_back({
                {"id", player.player_id},
                {"team", player.team},
                {"position", {{"x", player.position.x}, {"y", player.position.y}}},
                {"aim", {{"x", player.aim.x}, {"y", player.aim.y}}},
                {"hp", player.hp}, {"max_hp", player.max_hp},
                {"processed_shot_id", player.processedShotId},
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
            {"winner_team", winnerTeam ? nlohmann::json(*winnerTeam) : nlohmann::json(nullptr)},
        };
    }

    const auto message = make_message("ROOM_STATE", {
        {"room_id", room.id},
        {"state", room_state_name(room.state)},
        {"player_count", room.member.size()},
        {"mode", game_mode_name(room.mode)},
        {"rematch_available", room.can_rematch()},
        {"players", players},
        {"game", game_state}
    });
    const auto frame = encode(message.dump());

    for (const int playerId : room.member)
    {
        if (auto* client = clients.find_player(playerId, room.id))
            queue_frame(*client, frame);
    }
}

void send_error(ClientSession& client, const char* code, const char* detail)
{
    queue_frame(client, encode(make_message("ERROR", {
        {"code", code}, {"message", detail},
    }).dump()));
}

void send_lobby_state(ClientSession& client, const char* reason = "")
{
    const auto state = client.state == SessionState::Matchmaking ? "QUEUED" : "IDLE";
    queue_frame(client, encode(make_message("LOBBY_STATE", {
        {"state", state}, {"reason", reason}, {"player_count", client.matchSize},
        {"mode", game_mode_name(client.matchMode)},
    }).dump()));
}

// Match by request order. Preserve priority for existing WAITING rooms (which
// may contain an older Client), and create a new room only for a complete pair.
void match_queue(LobbyQueue& lobby, RoomManager& rooms, Sessions& clients,
                 std::size_t count, GameMode mode)
{
    auto& queue = lobby.for_size(count, mode);
    // Clear requests from sessions that have already disconnected.
    queue.erase(std::remove_if(queue.begin(), queue.end(), [&](int playerId) {
        const auto* client = clients.find_player(playerId);
        return !client || client->state != SessionState::Matchmaking || client->matchSize != count || client->matchMode != mode;
    }), queue.end());

    while (!queue.empty())
    {
        if (rooms.find_waiting_room(count, mode))
        {
            auto* client = clients.find_player(queue.front());
            if (!client)
            {
                queue.pop_front();
                continue;
            }
            auto* room = rooms.join_player(client->player_id, count, mode);
            if (!room)
                break;
            client->enter_room(room->id);
            queue.pop_front();
            broadcast_room_state(*room, clients);
            continue;
        }

        if (queue.size() < count)
            break;
        std::vector<int> group(queue.begin(), queue.begin() + count);
        auto* room = rooms.create_match(group, mode);
        if (!room)
            break; // Preserve the queue until room capacity becomes available.

        for (const int playerId : group)
        {
            clients.find_player(playerId)->enter_room(room->id);
            queue.pop_front();
        }
        broadcast_room_state(*room, clients);
    }
}

void match_waiting_players(LobbyQueue& lobby, RoomManager& rooms, Sessions& clients)
{
    for (std::size_t count = 2; count <= maxRoomPlayers; ++count)
        match_queue(lobby, rooms, clients, count, GameMode::FFA);
    match_queue(lobby, rooms, clients, 4, GameMode::Team);
}

// Generate a 256-bit opaque session token from the OS random source.
std::string make_resume_token()
{
    std::array<unsigned char, 32> bytes{};
    const int randomFd = open("/dev/urandom", O_RDONLY);
    if (randomFd == -1)
        throw std::runtime_error("Could not open random source");

    std::size_t received = 0;
    while (received < bytes.size())
    {
        const auto count = read(randomFd, bytes.data() + received, bytes.size() - received);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        received += static_cast<std::size_t>(count);
    }
    close(randomFd);
    if (received != bytes.size())
        throw std::runtime_error("Could not generate resume token");

    constexpr char hex[] = "0123456789abcdef";
    std::string token;
    token.reserve(bytes.size() * 2);
    for (const auto byte : bytes)
    {
        token += hex[byte >> 4];
        token += hex[byte & 15];
    }
    return token;
}

void send_welcome(ClientSession& client)
{
    nlohmann::json payload{{"player_id", client.player_id}};
    if (!client.resumeToken.empty())
    {
        payload["resume_token"] = client.resumeToken;
        payload["reconnect_grace_ms"] =
            std::chrono::duration_cast<std::chrono::milliseconds>(reconnectGrace).count();
    }
    queue_frame(client, encode(make_message("WELCOME", payload).dump()));
}

HelloResult handle_hello(RoomManager& rooms, LobbyQueue& lobby, int& nextPlayerId,
                         std::size_t slot, Sessions& clients,
                         const nlohmann::json& message)
{
    auto& client = clients[slot];
    if (message.at("type") != "HELLO")
        throw std::runtime_error("Expected HELLO as the first message");

    const auto& payload = message.at("payload");
    if (payload.contains("resume_token"))
    {
        const auto& token = payload.at("resume_token");
        int previousFd = -1;
        if (!token.is_string() || token.get_ref<const std::string&>().size() != 64 ||
            !clients.resume_player(slot, token.get<std::string>(), SessionClock::now(), previousFd))
        {
            send_error(client, "RESUME_REJECTED", "Session is invalid or reconnect time expired");
            client.closeAfterSend = true;
            return HelloResult::ClosingAfterSend;
        }

        // A new TCP connection may arrive before the old path detects its failure.
        if (previousFd != -1)
            close(previousFd);
        send_welcome(client);
        if (auto* room = rooms.find_room(client.room_id))
            broadcast_room_state(*room, clients);
        else
            send_lobby_state(client);
        return HelloResult::Joined;
    }

    const auto name = payload.at("nickname").get<std::string>();
    if (name.empty() || name.size() > 32)
        throw std::runtime_error("Nickname is empty or too long");
    const auto mode = payload.value("mode", std::string("AUTO"));
    if (mode != "AUTO" && mode != "LOBBY")
        throw std::runtime_error("Unknown HELLO mode");
    const bool lobbyMode = mode == "LOBBY";
    const bool reconnectEnabled = payload.value("reconnect", false);

    if (clients.player_count() >= maxPlayers ||
        nextPlayerId == std::numeric_limits<int>::max())
    {
        send_error(client, lobbyMode ? "SERVER_FULL" : "ROOM_FULL", "Server is full");
        client.closeAfterSend = true;
        return HelloResult::ClosingAfterSend;
    }

    const auto resumeToken = reconnectEnabled ? make_resume_token() : std::string{};
    // Preserve the original automatic-join protocol for older clients.
    Room* room = nullptr;
    if (!lobbyMode)
    {
        room = rooms.join_player(nextPlayerId);
        if (!room)
        {
            send_error(client, "ROOM_FULL", "No room is available to join");
            client.closeAfterSend = true;
            return HelloResult::ClosingAfterSend;
        }
    }

    try
    {
        if (!clients.register_player(slot, nextPlayerId, room ? room->id : 0, name))
            throw std::runtime_error("Could not register player session");
    }
    catch (...)
    {
        if (room)
            rooms.remove_player(room->id, nextPlayerId);
        throw;
    }
    ++nextPlayerId;

    client.resumeToken = resumeToken;
    client.lastSeen = SessionClock::now();
    send_welcome(client);
    if (room)
    {
        broadcast_room_state(*room, clients);
        match_waiting_players(lobby, rooms, clients);
    }
    else
        send_lobby_state(client);

    std::cout << "Player " << client.player_id << " logged in: " << name << '\n';
    return HelloResult::Joined;
}

namespace {

using Clock = TickScheduler::Clock;

// Detach a session from its room without closing the TCP connection. A lobby
// client whose opponent leaves during selection returns to the lobby as well.
void detach_room(RoomManager& rooms, Sessions& clients, ClientSession& client)
{
    const int roomId = client.room_id;
    const int playerId = client.player_id;
    client.enter_lobby();

    auto* room = rooms.remove_player(roomId, playerId);
    if (!room)
        return;

    if (room->state == RoomState::WAITING)
    {
        const auto members = room->member;
        for (const int memberId : members)
        {
            auto* remaining = clients.find_room_session(memberId, roomId);
            if (!remaining || !remaining->lobbyEnabled)
                continue;

            remaining->enter_lobby();
            rooms.remove_player(roomId, memberId);
            if (remaining->fd != -1)
                send_lobby_state(*remaining, "OPPONENT_LEFT");
        }
        room = rooms.find_room(roomId);
        if (!room)
            return;
    }

    broadcast_room_state(*room, clients);
}

void disconnect_client(RoomManager& rooms, LobbyQueue& lobby, Sessions& clients,
                       std::size_t slot, bool allowResume = false)
{
    auto& client = clients[slot];
    if (client.fd == -1 && client.player_id < 0)
        return;

    lobby.remove(client.player_id);
    if (allowResume && client.fd != -1 && !client.resumeToken.empty())
    {
        close(client.fd);
        if (client.state == SessionState::Matchmaking)
            client.enter_lobby();
        client.suspend(Clock::now());
        if (auto* room = rooms.find_room(client.room_id))
            broadcast_room_state(*room, clients);
        match_waiting_players(lobby, rooms, clients);
        return;
    }

    if (client.room_id != 0)
        detach_room(rooms, clients, client);
    if (client.fd != -1)
        close(client.fd);
    clients.remove_player(slot);
    match_waiting_players(lobby, rooms, clients);
}

// Handle lobby actions independently of room/game messages.
void handle_lobby_request(RoomManager& rooms, LobbyQueue& lobby, Sessions& clients,
                          ClientSession& client, const nlohmann::json& message)
{
    const auto& type = message.at("type");
    const auto& payload = message.at("payload");
    if (type != "MATCHMAKE" && !payload.empty())
    {
        send_error(client, "INVALID_PAYLOAD", "Lobby request payload must be empty");
        return;
    }
    if (!client.lobbyEnabled)
    {
        send_error(client, "INVALID_STATE", "Login with lobby mode to use matchmaking");
        return;
    }

    if (type == "MATCHMAKE")
    {
        const auto modeValue = payload.value("mode", nlohmann::json("FFA"));
        if (!modeValue.is_string() || (modeValue != "FFA" && modeValue != "TEAM") ||
            payload.size() != static_cast<std::size_t>(payload.contains("mode") + payload.contains("player_count")))
        {
            send_error(client, "INVALID_PAYLOAD", "mode must be FFA or TEAM");
            return;
        }
        const auto mode = modeValue == "TEAM" ? GameMode::Team : GameMode::FFA;
        const auto count = payload.value("player_count", nlohmann::json(mode == GameMode::Team ? 4 : 2));
        if (!count.is_number_integer() || count < 2 || count > maxRoomPlayers || count > maxPlayers ||
            (mode == GameMode::Team && count != 4))
        {
            send_error(client, "INVALID_PAYLOAD", "FFA requires 2 to 4 players; TEAM requires 4");
            return;
        }
        const auto playerCount = count.get<std::size_t>();
        if (client.state == SessionState::InRoom)
        {
            send_error(client, "INVALID_STATE", "Leave your room before matchmaking");
            return;
        }
        if (client.state == SessionState::Lobby)
        {
            if (!lobby.enqueue(client.player_id, playerCount, mode))
                throw std::runtime_error("Inconsistent matchmaking queue");
            client.matchSize = playerCount;
            client.matchMode = mode;
            client.state = SessionState::Matchmaking;
        }
        else if (client.matchSize != playerCount || client.matchMode != mode)
        {
            send_error(client, "INVALID_STATE", "Cancel the current search before changing mode or player count");
            return;
        }
        send_lobby_state(client);
        match_waiting_players(lobby, rooms, clients);
        return;
    }

    // CANCEL_MATCHMAKE may arrive just after pairing but before the Client
    // receives SELECTING. Allow cancellation in selection as well.
    if (type == "CANCEL_MATCHMAKE" && client.state == SessionState::InRoom)
    {
        const auto* room = rooms.find_room(client.room_id);
        if (!room || (room->state != RoomState::WAITING && room->state != RoomState::SELECTING))
        {
            send_error(client, "INVALID_STATE", "Match has already started");
            return;
        }
    }

    lobby.remove(client.player_id);
    if (client.room_id != 0)
        detach_room(rooms, clients, client);
    else
        client.enter_lobby();

    send_lobby_state(client);
    match_waiting_players(lobby, rooms, clients);
}

#ifndef ARENA_SERVER_PORT
#define ARENA_SERVER_PORT 9000
#endif
constexpr int serverPort = ARENA_SERVER_PORT;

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

void drop_pending_clients(RoomManager& rooms, LobbyQueue& lobby, Sessions& clients)
{
    bool dropped;
    do
    {
        dropped = false;
        const auto now = Clock::now();
        for (std::size_t id = 0; id < clients.size(); ++id)
        {
            const auto& client = clients[id];
            const bool expired = client.reconnectDeadline && now >= *client.reconnectDeadline;
            const bool silent = client.fd != -1 && !client.resumeToken.empty() &&
                                now - client.lastSeen >= heartbeatTimeout;
            if (expired || silent || client.dropPending)
            {
                disconnect_client(rooms, lobby, clients, id, !expired);
                dropped = true;
            }
        }
    } while (dropped);
}

int prepare_socket_sets(int listenFd, const Sessions& clients, fd_set& readable,
                        fd_set& writable, bool& bufferedWork)
{
    FD_ZERO(&readable);
    FD_SET(listenFd, &readable);
    FD_ZERO(&writable);

    bufferedWork = false;
    int maxFd = listenFd;
    for (const auto& client : clients)
    {
        if (client.fd != -1)
        {
            if (!client.closeAfterSend && !client.dropPending)
            {
                FD_SET(client.fd, &readable);
                bufferedWork = bufferedWork || client.dispatchPending;
            }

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

void flush_writable_clients(RoomManager& rooms, LobbyQueue& lobby, Sessions& clients,
                            ServerProfiler& profiler, Clock::time_point deadline,
                            std::size_t& cursor)
{
    for (std::size_t examined = 0; examined < clients.size(); ++examined)
    {
        const auto id = cursor;
        auto& client = clients[id];
        const bool ready = client.fd != -1 && !client.dropPending
            && !client.outgoing.empty();
        if (ready && Clock::now() >= deadline)
            break;

        cursor = (id + 1) % clients.size();
        if (!ready)
            continue;

        const auto count = send(
            client.fd, client.outgoing.data(), client.outgoing.size(), 0);

        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;

        if (count <= 0)
        {
            disconnect_client(rooms, lobby, clients, id, true);
            continue;
        }

        profiler.record_sent(static_cast<std::size_t>(count));
        client.outgoing.erase(
            client.outgoing.begin(), client.outgoing.begin() + count);

        if (client.closeAfterSend && client.outgoing.empty())
            disconnect_client(rooms, lobby, clients, id);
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

void read_ready_clients(RoomManager& rooms, LobbyQueue& lobby, int& nextPlayerId,
                        Sessions& clients, fd_set& readable, ServerProfiler& profiler,
                        Clock::time_point deadline, std::size_t& cursor)
{
    constexpr std::size_t maxFramesPerTurn = 16;
    for (std::size_t examined = 0; examined < clients.size(); ++examined)
    {
        const auto id = cursor;
        auto& client = clients[id];
        const bool ready = client.fd != -1 && !client.dropPending && !client.closeAfterSend
            && (client.dispatchPending || FD_ISSET(client.fd, &readable));
        if (ready && Clock::now() >= deadline)
            break;

        cursor = (id + 1) % clients.size();
        if (!ready)
            continue;

        // Finish buffered dispatch before reading another chunk from this socket.
        if (!client.dispatchPending)
        {
            unsigned char chunk[4096];
            const auto count = recv(client.fd, chunk, sizeof(chunk), 0);

            if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
                continue;

            if (count <= 0)
            {
                if (count < 0)
                    std::perror("recv");

                disconnect_client(rooms, lobby, clients, id, true);
                std::cout << "Slot " << id << " disconnected\n";
                continue;
            }

            profiler.record_received(static_cast<std::size_t>(count));
            client.buffer.insert(client.buffer.end(), chunk, chunk + count);
        }

        try
        {
            std::string text;
            std::size_t frames = 0;
            client.dispatchPending = false;
            while (!client.dropPending && !client.closeAfterSend
                   && frames < maxFramesPerTurn)
            {
                if (Clock::now() >= deadline)
                {
                    client.dispatchPending = !client.buffer.empty();
                    break;
                }
                if (!try_extract(client.buffer, text))
                    break;

                ++frames;
                const auto message = parse_message(text);
                client.lastSeen = Clock::now();
                const auto& type = message.at("type");

                if (client.player_id < 0)
                {
                    if (handle_hello(rooms, lobby, nextPlayerId, id, clients, message)
                        == HelloResult::ClosingAfterSend)
                    {
                        break;
                    }
                    continue;
                }

                if (type == "HELLO")
                    throw std::runtime_error("Expected message other than HELLO");
                if (type == "LEAVE")
                {
                    disconnect_client(rooms, lobby, clients, id);
                    std::cout << "Slot " << id << " disconnected\n";
                    break;
                }
                if (type == "PING")
                {
                    const auto& nonce = message.at("payload").at("nonce");
                    if (!nonce.is_number_integer() || nonce < 0)
                        throw std::runtime_error("PING nonce must be a nonnegative integer");

                    const auto pong = make_message("PONG", {{"nonce", nonce}});
                    queue_frame(client, encode(pong.dump()));
                    continue;
                }
                if (type == "MATCHMAKE" || type == "CANCEL_MATCHMAKE" || type == "RETURN_TO_LOBBY")
                {
                    handle_lobby_request(rooms, lobby, clients, client, message);
                    continue;
                }

                if (client.state != SessionState::InRoom)
                {
                    // In-flight gameplay inputs may arrive after returning to the lobby.
                    if (type != "INPUT" && type != "FIRE" && type != "CAST_SKILL")
                        send_error(client, "NOT_IN_ROOM", "Join a match first");
                    continue;
                }
                auto* assignedRoom = rooms.find_room(client.room_id);
                if (!assignedRoom)
                {
                    disconnect_client(rooms, lobby, clients, id);
                    break;
                }
                Room& room = *assignedRoom;
                if (type == "SELECT_ELEMENTS" || type == "CONFIRM_SELECTION")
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

                    for (const int playerId : room.member)
                    {
                        if (playerId == client.player_id)
                            continue;
                        if (auto* recipient = clients.find_player(playerId, room.id))
                            queue_frame(*recipient, frame);
                    }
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
                    const auto& payload = message.at("payload");
                    const auto shot = read_aim(payload.at("aim"));
                    std::uint64_t shotId = 0;
                    if (payload.contains("shot_id"))
                    {
                        const auto& id = payload.at("shot_id");
                        if (!id.is_number_integer() || id <= 0)
                            throw std::runtime_error("FIRE shot_id must be a positive integer");
                        shotId = id.get<std::uint64_t>();
                        if (shotId <= client.shotReceipt.receivedThrough)
                            continue;
                        client.shotReceipt.receivedThrough = shotId;
                    }
                    if (!client.pendingShot)
                    {
                        client.pendingShot = shot;
                        client.shotReceipt.requestId = shotId;
                    }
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
                        for (const int playerId : room.member)
                        {
                            auto* session = clients.find_player(playerId, room.id);
                            if (!session)
                                continue;
                            session->clear_game_input();
                        }
                    }
                    broadcast_room_state(room, clients);
                }
            }

            if (client.fd != -1 && !client.dropPending && !client.closeAfterSend
                && frames == maxFramesPerTurn && !client.buffer.empty())
            {
                client.dispatchPending = true;
            }
        }
        catch (const std::exception& error)
        {
            std::cerr << "Slot " << id << ": " << error.what() << '\n';
            disconnect_client(rooms, lobby, clients, id);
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
        if (client.fd == -1 && client.player_id < 0)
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

bool simulate_room(Room& room, Sessions& clients, ServerProfiler& profiler)
{
    if (room.state != RoomState::PLAYING || !room.game)
        return false;

    using Phase = ServerProfiler::Phase;
    auto& game = *room.game;
    auto lookupTimer = profiler.measure(Phase::SessionLookup);
    PlayerArray<Vec2> directions{};
    PlayerArray<std::optional<Vec2>> aims{};
    PlayerArray<std::optional<Vec2>> shots{};
    PlayerArray<SkillCasts> casts{};
    PlayerArray<ShotReceipt> receipts{};
    PlayerArray<ClientSession*> recipients{};

    for (std::size_t i = 0; i < game.players().size(); ++i)
    {
        const int playerId = game.players()[i].player_id;
        auto* session = clients.find_player(playerId, room.id);
        if (!session && game.players()[i].hp > 0)
        {
            const auto* saved = clients.find_room_session(playerId, room.id);
            if (!saved || !saved->reconnectDeadline)
                return false;
        }

        recipients[i] = session;
    }

    for (std::size_t i = 0; i < game.players().size(); ++i)
    {
        auto* session = recipients[i];
        if (!session)
            continue;
        directions[i] = {
            static_cast<float>(session->moveX),
            static_cast<float>(session->moveY),
        };
        aims[i] = session->aim;
        session->aim.reset(); // Game keeps the accepted aim until another input changes it.
        shots[i] = session->pendingShot;
        receipts[i] = session->shotReceipt;
        session->pendingShot.reset();
        session->shotReceipt.requestId = 0;
        casts[i] = session->pendingCasts;
        session->pendingCasts = {};
    }

    const bool needsSnapshot = std::any_of(recipients.begin(), recipients.end(),
        [](const ClientSession* session) { return session && session->needsSnapshot; });
    lookupTimer.stop();

    profiler.record_simulation();
    auto simulationTimer = profiler.measure(Phase::GameSimulation);
    const bool changed = game.advance(directions, aims, shots, casts, receipts);
    simulationTimer.stop();
    if (game.finished())
    {
        room.state = RoomState::FINISHED;
        return true;
    }
    return changed || needsSnapshot;
}

void publish_snapshot(Room& room, Sessions& clients, ServerProfiler& profiler)
{
    using Phase = ServerProfiler::Phase;
    auto& game = *room.game;
    auto lookupTimer = profiler.measure(Phase::SessionLookup);
    PlayerArray<ClientSession*> recipients{};
    for (std::size_t i = 0; i < game.players().size(); ++i)
        recipients[i] = clients.find_player(game.players()[i].player_id, room.id);
    lookupTimer.stop();

    // Declare the cleanup timer first so it stops after the JSON objects are destroyed.
    auto cleanupTimer = profiler.measure(Phase::SnapshotCleanup, false);
    auto buildTimer = profiler.measure(Phase::SnapshotBuild);
    auto players = nlohmann::json::array();
    for (const auto& player : game.players())
    {
        nlohmann::json snapshotPlayer{
            {"id", player.player_id},
            {"team", player.team},
            {"x", player.position.x},
            {"y", player.position.y},
            {"hp", player.hp},
            {"processed_shot_id", player.processedShotId},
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
            {"id", projectile.id},
            {"owner_id", game.players()[projectile.ownerIndex].player_id},
            {"x", projectile.position.x},
            {"y", projectile.position.y},
            {"kind", kind},
            {"element", element_name(element)},
        };
        if (projectile.secondElement != Element::NONE)
            snapshotProjectile["second_element"] = element_name(projectile.secondElement);
        if (projectile.shotId != 0)
        {
            snapshotProjectile["shot_id"] = projectile.shotId;
            snapshotProjectile["aim"] = {{"x", projectile.direction.x}, {"y", projectile.direction.y}};
        }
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
    buildTimer.stop();
    auto serializationTimer = profiler.measure(Phase::Serialization);
    const auto frame = encode(make_message("GAME_SNAPSHOT", payload).dump());
    serializationTimer.stop();
    profiler.record_snapshot();

    for (std::size_t i = 0; i < game.players().size(); ++i)
    {
        if (!recipients[i])
            continue;
        recipients[i]->needsSnapshot = false;
        auto filterTimer = profiler.measure(Phase::SnapshotBuild);
        if (game.vision_obscured(i))
        {
            auto obscuredCleanup = profiler.measure(Phase::SnapshotCleanup, false);
            auto obscured = payload;
            obscured["players"] = nlohmann::json::array({players[i]});
            obscured["projectiles"] = nlohmann::json::array();
            obscured["fire_waves"] = nlohmann::json::array();
            obscured["meteor_zones"] = nlohmann::json::array();
            obscured["sand_walls"] = nlohmann::json::array();
            obscured["earth_spikes"] = nlohmann::json::array();
            obscured["vision_obscured"] = true;
            filterTimer.stop();
            auto obscuredSerialization = profiler.measure(Phase::Serialization);
            const auto obscuredFrame = encode(make_message("GAME_SNAPSHOT", obscured).dump());
            obscuredSerialization.stop();
            profiler.record_snapshot();
            auto queueTimer = profiler.measure(Phase::QueueFrame);
            queue_frame(*recipients[i], obscuredFrame);
            queueTimer.stop();
            obscuredCleanup.start();
        }
        else
        {
            filterTimer.stop();
            auto queueTimer = profiler.measure(Phase::QueueFrame);
            queue_frame(*recipients[i], frame);
        }
    }

    if (room.state == RoomState::FINISHED)
    {
        auto stateTimer = profiler.measure(Phase::RoomState);
        broadcast_room_state(room, clients);
    }
    cleanupTimer.start();
}

struct RoomUpdate {
    Room* room;
    bool dirty = false;
};

bool process_network(int listenFd, RoomManager& rooms, LobbyQueue& lobby, Sessions& clients,
                     int& nextPlayerId, const TickScheduler& scheduler,
                     std::size_t& readCursor, std::size_t& writeCursor,
                     ServerProfiler& profiler)
{
    using Phase = ServerProfiler::Phase;
    auto cleanupTimer = profiler.measure(Phase::Cleanup);
    drop_pending_clients(rooms, lobby, clients);
    cleanupTimer.stop();

    auto setupTimer = profiler.measure(Phase::SocketSetup);
    fd_set readable;
    fd_set writable;
    bool bufferedWork = false;
    const int maxFd = prepare_socket_sets(listenFd, clients, readable, writable, bufferedWork);
    setupTimer.stop();

    const auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(
        scheduler.deadline() - Clock::now());
    timeval timeout{};
    if (!bufferedWork && remaining.count() > 0)
        timeout.tv_usec = remaining.count();

    auto waitTimer = profiler.measure(Phase::SelectWait);
    const int ready = select(maxFd + 1, &readable, &writable, nullptr, &timeout);
    const int selectError = errno;
    waitTimer.stop();
    if (ready == -1)
    {
        if (selectError == EINTR)
            return true;
        errno = selectError;
        std::perror("select");
        return false;
    }

    const auto ioStart = Clock::now();
    const auto ioDeadline = scheduler.network_deadline(ioStart);
    // Leave time to send responses produced by this receive/dispatch pass.
    const auto sendReserve = std::min((ioDeadline - ioStart) / 3,
                                      Clock::duration(std::chrono::milliseconds(10)));
    const auto readDeadline = ioDeadline - sendReserve;

    if (FD_ISSET(listenFd, &readable))
    {
        auto acceptTimer = profiler.measure(Phase::Accept);
        accept_client(listenFd, clients);
    }

    auto receiveTimer = profiler.measure(Phase::ReceiveDispatch);
    read_ready_clients(rooms, lobby, nextPlayerId, clients, readable, profiler, readDeadline, readCursor);
    receiveTimer.stop();

    // The select write set predates dispatch. Attempt any newly queued output
    // as well; non-blocking send leaves unsent data queued on EAGAIN.
    auto sendTimer = profiler.measure(Phase::Send);
    flush_writable_clients(rooms, lobby, clients, profiler, ioDeadline, writeCursor);
    return true;
}

// Advance every playing room on the same schedule; publish only the newest
// changed state after the batch of simulation steps.
void run_game_ticks(RoomManager& rooms, Sessions& clients, TickScheduler& scheduler,
                    std::vector<RoomUpdate>& updates, ServerProfiler& profiler)
{
    const auto started = Clock::now();
    if (!scheduler.due(started))
        return;

    const auto scheduled = scheduler.deadline();
    updates.clear();
    for (auto& entry : rooms)
    {
        auto& room = entry.second;
        if (room.state == RoomState::PLAYING && room.game)
        {
            profiler.record_room(room.selections.size());
            updates.push_back({&room});
        }
    }

    std::size_t steps = 0;
    while (steps < TickScheduler::maxCatchUpTicks && scheduler.due(Clock::now()))
    {
        for (auto& update : updates)
        {
            if (simulate_room(*update.room, clients, profiler))
                update.dirty = true;
        }
        scheduler.advance();
        ++steps;
    }
    const auto skipped = steps == TickScheduler::maxCatchUpTicks
        ? scheduler.skip_overdue(Clock::now()) : 0;

    for (const auto& update : updates)
    {
        if (update.dirty)
            publish_snapshot(*update.room, clients, profiler);
    }
    profiler.finish_batch(started, scheduled, steps, skipped);
}

} // namespace

int main(int argc, char* argv[])
{
    ServerProfiler profiler;
    if (argc != 1)
    {
        if (argc != 3 || std::string(argv[1]) != "--profile-csv")
        {
            std::cerr << "Usage: " << argv[0] << " [--profile-csv path]\n";
            return 1;
        }
        if (!profiler.open(argv[2]))
        {
            std::cerr << "Cannot open server profile CSV: " << argv[2] << '\n';
            return 1;
        }
    }

    std::signal(SIGPIPE, SIG_IGN);

    const int listenFd = open_listener();
    if (listenFd == -1)
        return 1;

    Sessions clients{};
    RoomManager rooms(maxRooms);
    LobbyQueue lobby;
    int nextPlayerId = 0;
    std::cout << "Listening on 0.0.0.0:" << serverPort << '\n';

    TickScheduler scheduler(Clock::now());
    std::size_t readCursor = 0;
    std::size_t writeCursor = 0;
    std::vector<RoomUpdate> updates;
    updates.reserve(maxRooms);

    while (process_network(listenFd, rooms, lobby, clients, nextPlayerId, scheduler,
                           readCursor, writeCursor, profiler))
    {
        run_game_ticks(rooms, clients, scheduler, updates, profiler);
    }

    close_clients(clients);
    close(listenFd);
    return 0;
}
