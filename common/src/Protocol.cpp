#include "Protocol.h"
#include <stdexcept>

nlohmann::json make_message(const std::string& type, const nlohmann::json& payload)
{
    if (!payload.is_object())
    {
        throw std::invalid_argument("Payload must be an object");
    }

    return {
        {"v", 1},
        {"type", type},
        {"payload", payload}
    };
}

nlohmann::json parse_message(const std::string& text)
{
    nlohmann::json message = nlohmann::json::parse(text);

    if (!message.is_object())
    {
        throw std::invalid_argument("Message must be an object");
    }
    // v 欄位檢查
    if (!message.contains("v") || !message["v"].is_number_integer() || message["v"] != 1)
    {
        throw std::invalid_argument("Unsupported or missing version");
    } 
    // type 欄位檢查
    if (!message.contains("type") || !message["type"].is_string())
    {
        throw std::invalid_argument("Unsupported message type format or missing");
    }
    const auto type = message["type"].get<std::string>();

    if (type != "HELLO" && type != "WELCOME"
        && type != "ROOM_STATE" && type != "DEV_SIGNAL"
        && type != "LOBBY_STATE" && type != "MATCHMAKE" && type != "CANCEL_MATCHMAKE"
        && type != "RETURN_TO_LOBBY"
        && type != "PING" && type != "PONG"
        && type != "LEAVE" && type != "ERROR"
        && type != "INPUT" && type != "FIRE" && type != "CAST_SKILL" && type != "GAME_SNAPSHOT"
        && type != "SELECT_ELEMENTS" && type != "CONFIRM_SELECTION" && type != "REMATCH")
    {
        throw std::invalid_argument("Unknown message type");
    }
    // payload 欄位檢查
    if (!message.contains("payload") || !message["payload"].is_object())
    {
        throw std::invalid_argument("Missing or unsupported payload format");
    }

    return message;
}
