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

#include "Framing.h"     
#include "Protocol.h"    

// client 資訊，每個 client 都有獨立的 buffer
struct ClientSession {
    int fd = -1;
    std::vector<unsigned char> buffer;      // 收 
    std::vector<unsigned char> outgoing;    // 寄
    std::string nickname;

    int player_id = -1;                     // 只有完成 HELLO 訊息傳送的 client 才算是登入成功 並獲得 id
    bool closeAfterSend = false;

    bool dropPending = false;
};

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

int main()
{
    // 忽略 SIGPIPE 訊號 避免無預警關閉連線後因繼續傳送訊息而導致 process termination
    // 會在之後自行處理連線關閉
    std::signal(SIGPIPE, SIG_IGN);

    const int listenFd = socket(AF_INET, SOCK_STREAM, 0);
    if (listenFd == -1)
    {
        std::perror("socket");
        return 1;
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
        return 1;
    }

    if (listen(listenFd, 4) == -1) // 最多 4 個連線請求會被留在 queue 中
    {
        std::perror("listen");
        close(listenFd);
        return 1;
    }

    // 雖然應該不太可能 但檢查是否用了超過限制數量的 fd 以及把 listenFd 設為 non-blocking
    if (listenFd >= FD_SETSIZE || !set_nonblocking(listenFd))
    {
        std::cerr << "Cannot monitor listening socket\n";
        close(listenFd);
        return 1;
    }

    std::array<ClientSession, 3> clients{};
    std::cout << "Listening on 127.0.0.1:9000\n";

    while (true)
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

        fd_set readable; // 有資料可讀的 fd
        fd_set writable; // 有資料要送給 fd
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

        if (select(maxFd + 1, &readable, &writable, nullptr, nullptr) == -1)
        {
            if (errno == EINTR)
                continue;
            std::perror("select");
            break;
        }

        // 傳送訊息給 client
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

        // 已連線的 client 會在這邊處理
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
                            break;
                        }

                        client.player_id = taken[0] ? 1 : 0;
                        client.nickname = name;

                        std::cout << "Player " << client.player_id << " joined: " << client.nickname << '\n';

                        // 準備發送 WELCOME 訊息給 client
                        const auto welcome = make_message("WELCOME", {{"player_id", client.player_id}});
                        const auto frame = encode(welcome.dump());

                        queue_frame(client, frame);
                        broadcast_room_state(clients);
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
        // 接受新的連線
        if (FD_ISSET(listenFd, &readable))
        {
            const int fd = accept(listenFd, nullptr, nullptr);
            if (fd == -1)
            {
                if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
                    std::perror("accept");
                continue;
            }

            if (fd >= FD_SETSIZE || !set_nonblocking(fd))
            {
                close(fd);
                continue;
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
    }

    for (const auto& client : clients)
    {
        if (client.fd != -1)
        {
            close(client.fd);
        }
    }
    close(listenFd);

    return 0;
}