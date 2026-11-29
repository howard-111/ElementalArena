#pragma once
#include "Game.h" // Vec2
#include <optional> // std::optional
#include <array> // std::array
#include <vector>
#include <string>
#include <nlohmann/json_fwd.hpp> // nlohmann::json

// client 資訊，每個 client 都有獨立的 buffer
struct ClientSession {
    int fd = -1;
    std::vector<unsigned char> buffer;      // 收 
    std::vector<unsigned char> outgoing;    // 寄
    std::string nickname;

    int player_id = -1;                     // 只有完成 HELLO 訊息傳送的 client 才算是登入成功 並獲得 id
    int room_id = 0;                        // 尚未加入房間時為 0
    bool closeAfterSend = false;

    bool dropPending = false;
    
    // 玩家的移動方向及座標 （可以斜向走 但會做 normalize 確保走的距離和沿座標軸走的距離一樣長）
    int moveX = 0;
    int moveY = 0;
    std::optional<Vec2> aim;
    std::optional<Vec2> pendingShot;
    SkillDirections pendingCasts{};
};

enum class HelloResult {
    Joined,
    ClosingAfterSend,
};
