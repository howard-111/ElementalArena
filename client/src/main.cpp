#include <arpa/inet.h>  // htons(), inet_pton()
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdio>
#include <iostream>
#include <cerrno>           // errno / EINTR
#include <cstddef>          // size_t
#include <csignal>          // signal()
#include <string>
#include <exception>
#include <stdexcept>
#include <vector>
#include <limits>       // std::numeric_limits
#include <sys/select.h>

#include "Framing.h"
#include "Protocol.h"

#ifdef ARENA_WITH_SFML
#include "ArenaWindow.h" // run_arena_window
#endif

bool send_frame(int fd, const std::vector<unsigned char>& frame)
{
    std::size_t sent = 0;
    // send() 可能不會一次送出所有訊息 用 sent 紀錄已送出訊息長度以供未送完時傳送尚未傳送的部分
    while (sent < frame.size())
    {
        const auto count = send(fd, frame.data() + sent, frame.size() - sent, 0);

        if (count < 0 && errno == EINTR)
        {
            continue;
        }

        if (count <= 0)
        {
            return false;
        }

        sent += static_cast<std::size_t>(count);
    }

    return true;
}

bool read_buffer(int fd, std::vector<unsigned char>& buffer, unsigned char (&chunk)[4096], std::string& text)
{
    while (!try_extract(buffer, text))
    {
        const auto count = recv(fd, chunk, sizeof(chunk), 0);

        if (count < 0 && errno == EINTR)
            continue;

        if (count <= 0)
        {
            return false;
        }

        buffer.insert(buffer.end(), chunk, chunk + count);
    }

    return true;
}

int receive_welcome(int fd, std::vector<unsigned char>& buffer, unsigned char (&chunk)[4096])
{
    std::string text;
    if (!read_buffer(fd, buffer, chunk, text))
        throw std::runtime_error("Failed to read buffer");

    const auto message = parse_message(text);

    if (message.at("type") == "ERROR")
    {
        const auto& payload = message.at("payload");
        const auto code = payload.at("code").get<std::string>();
        const auto detail = payload.at("message").get<std::string>();
        throw std::runtime_error(code + ": " + detail);
    }

    if (message.at("type") != "WELCOME")
        throw std::runtime_error("Expected WELCOME from server");

    const auto& id = message.at("payload").at("player_id");
    if (!id.is_number_integer() || id.get<double>() < 0
        || id.get<double>() > std::numeric_limits<int>::max())
        throw std::runtime_error("Invalid player_id in WELCOME");
    return id.get<int>();
}

namespace {

constexpr int serverPort = 9000;

int connect_to_server(const char* serverIp)
{
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(serverPort);
    if (inet_pton(AF_INET, serverIp, &address.sin_addr) != 1)
    {
        std::cerr << "Invalid server IPv4 address: " << serverIp << '\n';
        return -1;
    }
    if (address.sin_addr.s_addr == htonl(INADDR_ANY))
    {
        std::cerr << "Use the server machine's IPv4 address instead of 0.0.0.0\n";
        return -1;
    }

    const int serverFd = socket(AF_INET, SOCK_STREAM, 0);
    if (serverFd == -1)
    {
        std::perror("socket");
        return -1;
    }

    const auto endpoint = std::string(serverIp) + ":" + std::to_string(serverPort);
    const auto connectError = "connect to " + endpoint;
    if (connect(serverFd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == -1)
    {
        std::perror(connectError.c_str());
        close(serverFd);
        return -1;
    }

    if (serverFd >= FD_SETSIZE)
    {
        std::cerr << "Cannot monitor server socket\n";
        close(serverFd);
        return -1;
    }

    std::cout << "Connected to " << endpoint << '\n';
    return serverFd;
}

bool send_hello(int serverFd, const std::string& nickname)
{
    const auto hello = make_message("HELLO", {{"nickname", nickname}});
    const auto frame = encode(hello.dump()); // dump 出 message 字串, frame 是一個 byte array

    if (!send_frame(serverFd, frame))
    {
        std::cerr << "Failed to send frame\n";
        return false;
    }

    std::cout << "Sent HELLO as " << nickname << "\n";
    return true;
}

void run_console(int serverFd, std::vector<unsigned char>& recv_buffer, unsigned char (&chunk)[4096])
{
    std::string text;
    while (true)
    {
        while (try_extract(recv_buffer, text))
        {
           const auto message = parse_message(text);
           std::cout << message.dump(2) << '\n';
        }

        fd_set readable; // serverFd & user input
        FD_ZERO(&readable);
        FD_SET(serverFd, &readable);
        FD_SET(STDIN_FILENO, &readable);

        if (select(serverFd + 1, &readable, nullptr, nullptr, nullptr) == -1)
        {
            if (errno == EINTR)
                continue;
            throw std::runtime_error("select");
        }

        if (FD_ISSET(serverFd, &readable))
        {
            const auto count = recv(serverFd, chunk, sizeof(chunk), 0);

            if (count < 0)
            {
                if (errno != EINTR)
                {
                    std::perror("recv");
                    throw std::runtime_error("Could not receive server data");
                }
            }
            else if (count == 0)
            {
                std::cout << "Server disconnected.\n";
                break;
            }
            else
            {
                recv_buffer.insert(recv_buffer.end(), chunk, chunk + count);
            }
        }
        if (FD_ISSET(STDIN_FILENO, &readable))
        {
            std::string line;
            if (std::getline(std::cin, line))
            {
                if (line == "quit")
                {
                    const auto message = make_message("LEAVE", nlohmann::json::object());
                    if (!send_frame(serverFd, encode(message.dump())))
                    {
                        throw std::runtime_error("Could not send LEAVE");
                    }
                    break;
                }
                if (line.compare(0, 7, "signal ") == 0)
                {
                    const auto message = make_message("DEV_SIGNAL", {{"message", line.substr(7)}});

                    if (!send_frame(serverFd, encode(message.dump())))
                    {
                        throw std::runtime_error("Could not send DEV_SIGNAL");
                    }
                }
                if (line == "ping")
                {
                    const auto message = make_message("PING", {{"nonce", 123}}); // 用 nonce(number used once) 確認 server 還能回覆

                    if (!send_frame(serverFd, encode(message.dump())))
                    {
                        throw std::runtime_error("Could not send PING");
                    }
                }
                if (line == "w" || line == "a" || line == "s" || line == "d" || line == "stop")
                {
                    const int dx = (line == "d") - (line == "a");
                    const int dy = (line == "s") - (line == "w");
                    const auto input = make_message("INPUT", {{"dx", dx}, {"dy", dy}});

                    if (!send_frame(serverFd, encode(input.dump())))
                        throw std::runtime_error("Could not send INPUT");
                }
            }
            else // EOF
            {
                break;
            }
        }
    }
}



} // namespace

int main(int argc, char* argv[])
{
    if (argc < 2 || argc > 3)
    {
        std::cerr << "Usage: " << argv[0] << " nickname [server-ip]\n";
        return 1;
    }

    const char* serverIp = argc == 3 ? argv[2] : "127.0.0.1";
    const int serverFd = connect_to_server(serverIp);
    if (serverFd == -1)
        return 1;

    std::signal(SIGPIPE, SIG_IGN);
    if (!send_hello(serverFd, argv[1]))
    {
        close(serverFd);
        return 1;
    }

    unsigned char chunk[4096];
    std::vector<unsigned char> recv_buffer;
    try
    {
        const int id = receive_welcome(serverFd, recv_buffer, chunk);
#ifdef ARENA_WITH_SFML
        run_arena_window(serverFd, id, recv_buffer);
#else
        std::cout << "Joined as player " << id << ". Enter quit to disconnect.\n";
        run_console(serverFd, recv_buffer, chunk);
#endif
    }
    catch (const std::exception& e)
    {
        std::cerr << "Login failed: " << e.what() << '\n';
        close(serverFd);
        return 1;
    }

    close(serverFd);
    return 0;
}

