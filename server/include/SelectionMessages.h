#pragma once

#include "Room.h"
#include <nlohmann/json.hpp>
#include <optional>

// player_id 必須來自 Server 的連線身分，不能採用 payload 提供的 ID。
// 成功回傳 nullopt；失敗回傳只送給操作玩家的 ERROR，連線維持開啟。
std::optional<nlohmann::json> handle_selection_message(
    Room& room, int player_id, const nlohmann::json& message);
