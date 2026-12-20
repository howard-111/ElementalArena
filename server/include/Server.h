#pragma once
#include "Game.h" // Vec2
#include <optional> // std::optional
#include <array> // std::array
#include <vector>
#include <string>
#include <unordered_map> // std::unordered_map
#include <cstddef> // std::size_t
#include <utility> // std::move
#include <chrono> // steady_clock, seconds
#include <nlohmann/json_fwd.hpp> // nlohmann::json

using SessionClock = std::chrono::steady_clock;
inline constexpr auto reconnectGrace = std::chrono::seconds(20);
inline constexpr auto heartbeatTimeout = std::chrono::seconds(6);

enum class SessionState {
    AwaitingHello,
    Lobby,
    Matchmaking,
    InRoom
};

// client 資訊，每個 client 都有獨立的 buffer
struct ClientSession {
    int fd = -1;
    std::vector<unsigned char> buffer;      // 收 
    std::vector<unsigned char> outgoing;    // 寄
    std::string nickname;
    std::string resumeToken;
    std::optional<SessionClock::time_point> reconnectDeadline;
    SessionClock::time_point lastSeen{};
    bool needsSnapshot = false;

    int player_id = -1;                     // 只有完成 HELLO 訊息傳送的 client 才算是登入成功 並獲得 id
    int room_id = 0;                        // 尚未加入房間時為 0
    SessionState state = SessionState::AwaitingHello;
    bool lobbyEnabled = false;
    std::size_t matchSize = 2;
    GameMode matchMode = GameMode::FFA;
    bool closeAfterSend = false;

    bool dropPending = false;
    bool dispatchPending = false; // Buffered frames may remain after an I/O budget expires.
    
    // 玩家的移動方向及座標 （可以斜向走 但會做 normalize 確保走的距離和沿座標軸走的距離一樣長）
    int moveX = 0;
    int moveY = 0;
    std::optional<Vec2> aim;
    std::optional<Vec2> pendingShot;
    ShotReceipt shotReceipt{};
    SkillCasts pendingCasts{};

    void clear_game_input()
    {
        moveX = 0;
        moveY = 0;
        aim.reset();
        pendingShot.reset();
        shotReceipt = {};
        pendingCasts = {};
    }

    void enter_room(int roomId)
    {
        room_id = roomId;
        state = SessionState::InRoom;
        needsSnapshot = false;
        clear_game_input();
    }

    void enter_lobby()
    {
        room_id = 0;
        state = SessionState::Lobby;
        needsSnapshot = false;
        clear_game_input();
    }

    void suspend(SessionClock::time_point now)
    {
        fd = -1;
        reconnectDeadline = now + reconnectGrace;
        buffer.clear();
        outgoing.clear();
        dispatchPending = false;
        dropPending = false;
        closeAfterSend = false;
        needsSnapshot = false;
        clear_game_input();
    }
};

template<std::size_t Capacity>
class SessionManager {
public:
    SessionManager()
    {
        playerToSlot_.reserve(Capacity);
    }

    // 登入後即登記 Player ID；roomId 為 0 代表在大廳等待操作。
    bool register_player(std::size_t slot, int playerId, int roomId, std::string nickname)
    {
        if (slot >= sessions_.size() || playerId < 0 || roomId < 0)
            return false;

        auto& session = sessions_[slot];
        if (session.fd == -1 || session.player_id >= 0 || session.room_id != 0 ||
            session.dropPending || session.closeAfterSend)
            return false;
        if (!playerToSlot_.emplace(playerId, slot).second)
            return false;

        session.nickname = std::move(nickname);
        session.player_id = playerId;
        session.lobbyEnabled = roomId == 0;
        if (session.lobbyEnabled)
            session.enter_lobby();
        else
            session.enter_room(roomId);
        return true;
    }

    // Registered sessions include players waiting to reconnect.
    ClientSession* find_session(int playerId)
    {
        const auto found = playerToSlot_.find(playerId);
        if (found == playerToSlot_.end())
            return nullptr;
        auto& session = sessions_[found->second];
        return session.player_id == playerId ? &session : nullptr;
    }

    ClientSession* find_room_session(int playerId, int roomId)
    {
        auto* session = find_session(playerId);
        if (!session || session->state != SessionState::InRoom || session->room_id != roomId)
            return nullptr;
        return session;
    }

    ClientSession* find_player(int playerId)
    {
        auto* session = find_session(playerId);
        if (!session || session->fd == -1 || session->dropPending || session->closeAfterSend)
            return nullptr;
        return session;
    }

    ClientSession* find_player(int playerId, int roomId)
    {
        auto* session = find_player(playerId);
        if (!session || session->state != SessionState::InRoom || session->room_id != roomId)
            return nullptr;
        return session;
    }

    // Move the registered identity to the newly accepted slot, keeping the new
    // TCP stream (including any frames received after HELLO) and dropping old output.
    bool resume_player(std::size_t slot, const std::string& token,
                       SessionClock::time_point now, int& previousFd)
    {
        if (slot >= sessions_.size() || token.empty())
            return false;
        auto& connection = sessions_[slot];
        if (connection.fd == -1 || connection.player_id >= 0)
            return false;

        for (auto& saved : sessions_)
        {
            if (saved.player_id < 0 || saved.resumeToken != token)
                continue;
            if (saved.fd == -1 && (!saved.reconnectDeadline || now >= *saved.reconnectDeadline))
                return false;

            const int newFd = connection.fd;
            auto received = std::move(connection.buffer);
            previousFd = saved.fd;
            connection = std::move(saved);
            saved = ClientSession{};
            connection.fd = newFd;
            connection.buffer = std::move(received);
            connection.outgoing.clear();
            connection.reconnectDeadline.reset();
            connection.lastSeen = now;
            connection.dropPending = false;
            connection.closeAfterSend = false;
            connection.dispatchPending = false;
            connection.needsSnapshot = connection.room_id != 0;
            connection.clear_game_input();
            playerToSlot_.at(connection.player_id) = slot;
            return true;
        }
        return false;
    }

    std::size_t player_count() const { return playerToSlot_.size(); }

    // 先移除索引，再清空 Slot，讓同一個 Slot 能安全給下一條連線使用。
    void remove_player(std::size_t slot)
    {
        auto& session = sessions_.at(slot);
        const auto found = playerToSlot_.find(session.player_id);
        if (found != playerToSlot_.end() && found->second == slot)
            playerToSlot_.erase(found);
        session = ClientSession{};
    }

    std::size_t size() const { return sessions_.size(); }
    ClientSession& operator[](std::size_t slot) { return sessions_[slot]; }
    auto begin() { return sessions_.begin(); }
    auto end() { return sessions_.end(); }
    auto begin() const { return sessions_.begin(); }
    auto end() const { return sessions_.end(); }

private:
    std::array<ClientSession, Capacity> sessions_{};
    std::unordered_map<int, std::size_t> playerToSlot_;
};

enum class HelloResult {
    Joined,
    ClosingAfterSend,
};
