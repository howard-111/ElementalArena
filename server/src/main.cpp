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
#include <algorithm>    // clamp
#include <chrono>       // steady_clock、milliseconds、microseconds
#include <cmath>        // hypot

#include "Framing.h"
#include "Protocol.h"
#include "Server.h"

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

void broadcast_room_state(std::array<ClientSession, 3>& clients)
{
    auto players = nlohmann::json::array();

    for (std::size_t id = 0; id < clients.size(); id++)
    {
        const auto& client = clients[id];
        if (client.fd != -1 && client.player_id >= 0)
        {
            players.push_back({{"id", client.player_id}, {"nickname", client.nickname}});
        }
    }

    const auto message = make_message("ROOM_STATE", {{"players", players}});
    const auto frame = encode(message.dump());

    for (auto& client : clients)
    {
        if (client.fd != -1 && client.player_id >= 0)
        {
            queue_frame(client, frame);
        }
    }
}

HelloResult handle_hello(ClientSession& client, std::array<ClientSession, 3>& clients,
                         const nlohmann::json& message)
{
    if (message.at("type") != "HELLO")
        throw std::runtime_error("Expected HELLO as the first message");

    const std::string name = message.at("payload").at("nickname").get<std::string>();

    if (name.empty() || name.size() > 32)
        throw std::runtime_error("Nickname is empty or too long");

    bool taken[2]{};
    for (const auto& session: clients)
    {
        if (session.player_id >= 0)
        {
            taken[session.player_id] = true;
        }
    }
    if (taken[0] && taken[1]) // 都占滿了
    {
        const auto error = make_message("ERROR", {{"code", "ROOM_FULL"}, {"message", "Room is full"}});
        queue_frame(client, encode(error.dump()));
        client.closeAfterSend = true;
        return HelloResult::ClosingAfterSend;
    }

    client.player_id = taken[0] ? 1 : 0;
    client.nickname = name;
    client.x = (client.player_id == 0) ? 25.0 : 75.0;
    client.y = 50.0;

    std::cout << "Player " << client.player_id << " joined: " << client.nickname << '\n';

    // 準備發送 WELCOME 訊息給 client
    const auto welcome = make_message("WELCOME", {{"player_id", client.player_id}});
    const auto frame = encode(welcome.dump());

    queue_frame(client, frame);
    broadcast_room_state(clients);
    return HelloResult::Joined;
}

namespace {

using Sessions = std::array<ClientSession, 3>;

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
    address.sin_port = htons(9000);
    // *目前先只接受本機端的連線 之後再改成 INADDR_ANY 使用對外的 IP address
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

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

void drop_pending_clients(Sessions& clients)
{
    // 如果有連線的 outgoing buffer 滿了就斷開連線
    bool roomChanged;
    do
    {
        roomChanged = false;

        for (auto& client : clients)
        {
            if (!client.dropPending)
            {
                continue;
            }
            if (client.player_id >= 0)
            {
                roomChanged = true;
            }

            close(client.fd);
            client = ClientSession{};
        }
        if (roomChanged)
        {
            broadcast_room_state(clients);
        }
    } while (roomChanged);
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

void flush_writable_clients(Sessions& clients, fd_set& writable)
{
    for (auto& client : clients)
    {
        if (client.fd == -1 || !FD_ISSET(client.fd, &writable))
            continue;

        const auto count = send(client.fd, client.outgoing.data(), client.outgoing.size(), 0);

        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;

        if (count <= 0)
        {
            close(client.fd);
            client = ClientSession{};
            broadcast_room_state(clients);
            continue;
        }

        client.outgoing.erase(client.outgoing.begin(), client.outgoing.begin() + count);
        if (client.closeAfterSend && client.outgoing.empty())
        {
            close(client.fd);
            client = ClientSession{};
        }
    }
}

void read_ready_clients(Sessions& clients, fd_set& readable)
{
    for (std::size_t id = 0; id < clients.size(); id++)
    {
        auto& client = clients[id];
        if (client.fd == -1 || client.dropPending || !FD_ISSET(client.fd, &readable))
            continue;

        // 統一把每個 client 的資料讀到 chunk 中，之後再放到每個 client 獨立的 buffer
        unsigned char chunk[4096];
        const auto count = recv(client.fd, chunk, sizeof(chunk), 0);

        // EAGAIN & EWOULDBLOCK 都是在說該 fd 目前沒有東西讀 但因為設定成 NONBLOCK 所以就直接 return
        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;
        // 標準上 client 要離開是會送 LEAVE 訊息 這邊是處理直接斷線的情況
        if (count <= 0)
        {
            if (count < 0)
                std::perror("recv");
            // count 為 0 代表連線已經結束了 所以會回傳 0 而非 errno == EWOULDBLOCK 之類的
            close(client.fd);
            client = ClientSession{};
            broadcast_room_state(clients);
            std::cout << "Slot " << id << " disconnected\n";
            continue;
        }

        client.buffer.insert(client.buffer.end(), chunk, chunk + count);

        try
        {
            std::string text;
            while (!client.dropPending && try_extract(client.buffer, text)) // pass by reference，payload 就在 text 中
            {
                const auto message = parse_message(text);

                // 驗證 client 送來的訊息 如果是第一次送的話要是 HELLO 並傳送 nickname 給 server 紀錄
                // 不是第一次的話就要送別的
                if (client.player_id < 0)
                {
                    if (handle_hello(client, clients, message) == HelloResult::ClosingAfterSend)
                        break;
                }
                else if (message.at("type") == "HELLO") // 不是第一次但還送 HELLO
                {
                    throw std::runtime_error("Expected message other than HELLO");
                }
                // 其他類型的訊息處理
                // player 間的訊息交流由 server 集中處理 (DEV_SIGNAL)
                else if (message.at("type") == "DEV_SIGNAL")
                {
                    const auto text = message.at("payload").at("message").get<std::string>();
                    if (text.size() > 256)
                    {
                        throw std::runtime_error("DEV_SIGNAL exceeds 256 bytes");
                    }

                    const auto forwarded = make_message("DEV_SIGNAL", {{"from_player_id", client.player_id}, {"message", text}});
                    const auto frame = encode(forwarded.dump());

                    for (std::size_t other = 0; other < clients.size(); other++)
                    {
                        auto& recipient = clients[other];

                        if (other != id && recipient.fd != -1 && recipient.player_id >= 0)
                        {
                            queue_frame(recipient, frame);
                        }
                    }
                }
                // PING 由 client 丟來的要 PONG 回去
                else if (message.at("type") == "PING")
                {
                    const auto& nonce = message.at("payload").at("nonce");

                    if (!nonce.is_number_integer() || nonce < 0) // 可以直接用 json 物件和 c++ 中對應型別的變數作比較，會觸發 operator overload
                    {
                        throw std::runtime_error("PING nonce must be a nonnegative integer");
                    }

                    const auto pong = make_message("PONG", {{"nonce", nonce}});
                    const auto frame = encode(pong.dump());
                    queue_frame(client, frame);
                }
                // 處理玩家的 INPUT 訊息
                else if (message.at("type") == "INPUT")
                {
                    const auto& payload = message.at("payload");
                    const auto& dx = payload.at("dx");
                    const auto& dy = payload.at("dy");

                    if (!dx.is_number_integer() || !dy.is_number_integer())
                        throw std::runtime_error("INPUT dx and dy must be integers");

                    const double x = dx.get<double>();
                    const double y = dy.get<double>();
                    if (x < -1.0 || x > 1.0 || y < -1.0 || y > 1.0)
                        throw std::runtime_error("INPUT dx and dy must be between -1 and 1");

                    client.moveX = static_cast<int>(x);
                    client.moveY = static_cast<int>(y);
                }
                // 處理 client 離開的情況，要讓房間內的另一個人知道
                else if (message.at("type") == "LEAVE")
                {
                    close(client.fd);
                    client = ClientSession{};
                    broadcast_room_state(clients);
                    std::cout << "Slot " << id << " disconnected\n";
                    break;
                }
            }
        }
        catch (const std::exception& error)
        {
            std::cerr << "Slot " << id << ": " << error.what() << '\n';
            close(client.fd);
            client = ClientSession{};
            broadcast_room_state(clients);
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
    // 目前最多只能提供三個玩家連線
    if (!assigned)
    {
        std::cout << "Both connection slots are occupied\n";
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

void update_game(Sessions& clients)
{
    constexpr double step = 1.0; // 一個 tick 若有移動的話 固定就是移動一單位
    constexpr double arenaSize = 100.0;

    // 確保有兩個玩家在場上
    int playerCount = 0;
    for (const auto& client : clients)
    {
        if (client.player_id >= 0 && !client.dropPending)
            playerCount++;
    }

    if (playerCount != 2)
    {
        for (auto& client : clients)
        {
            client.moveX = 0;
            client.moveY = 0;
        }
        return;
    }

    auto players = nlohmann::json::array();
    bool moved = false;
    for (auto& client : clients)
    {
        if (client.player_id < 0 || client.dropPending)
            continue;

        const double length = std::hypot(client.moveX, client.moveY); // 計算移動距離
        if (length > 0.0)
        {
            const double nextX = std::clamp( // 用 clamp 來避免玩家跑出邊界
                client.x + step * client.moveX / length, 0.0, arenaSize);
            const double nextY = std::clamp(
                client.y + step * client.moveY / length, 0.0, arenaSize);

            moved = moved || nextX != client.x || nextY != client.y;
            client.x = nextX;
            client.y = nextY;
        }

        players.push_back({
            {"id", client.player_id},
            {"x", client.x},
            {"y", client.y},
        });
    }

    if (!moved)
        return;

    const auto snapshot = make_message("GAME_SNAPSHOT", {{"players", players}});
    const auto frame = encode(snapshot.dump());
    for (auto& client : clients)
    {
        if (client.player_id >= 0 && !client.dropPending)
            queue_frame(client, frame);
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
    std::cout << "Listening on 127.0.0.1:9000\n";

    auto nextTick = Clock::now() + tickInterval;
    while (true)
    {
        drop_pending_clients(clients);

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

        flush_writable_clients(clients, writable);
        read_ready_clients(clients, readable);
        if (FD_ISSET(listenFd, &readable))
            accept_client(listenFd, clients);
        
        // 到了下一個 tick 後就更新 client 位置 
        const auto now = Clock::now();
        if (now >= nextTick)
        {
            update_game(clients);
            nextTick = now + tickInterval;
        }
    }

    close_clients(clients);
    close(listenFd);
    return 0;
}
