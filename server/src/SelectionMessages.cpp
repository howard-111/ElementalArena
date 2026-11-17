#include "SelectionMessages.h"
#include "Protocol.h"

#include <algorithm>
#include <string>

namespace {
std::optional<Element> parse_element(const nlohmann::json& value)
{
    if (!value.is_string())
        return std::nullopt;

    const auto& name = value.get_ref<const std::string&>();
    if (name == "FIRE") return Element::FIRE;
    if (name == "WATER") return Element::WATER;
    if (name == "EARTH") return Element::EARTH;
    if (name == "WIND") return Element::WIND;
    return std::nullopt;
}

nlohmann::json error(const char* code, const char* detail)
{
    return make_message("ERROR", {{"code", code}, {"message", detail}});
}
}

std::optional<nlohmann::json> handle_selection_message(
    Room& room, int player_id, const nlohmann::json& message)
{
    if (player_id < 0 ||
        std::find(room.member.begin(), room.member.end(), player_id) == room.member.end())
        return error("NOT_IN_ROOM", "Player is not in this room");

    if (room.state != RoomState::SELECTING)
        return error("INVALID_STATE", "Room is not selecting elements");

    const auto& type = message.at("type");
    const auto& payload = message.at("payload");

    // TODO(與 Client 組員確認)：元素用大寫字串，first/second 順序對應 Q/E。
    // SELECT_ELEMENTS 必須只有 first、second；CONFIRM_SELECTION 使用空物件。
    // 成功不另發 ACK，以 ROOM_STATE 作為權威結果；錯誤只回給發送端。
    if (type == "SELECT_ELEMENTS")
    {
        if (!payload.is_object() || payload.size() != 2 ||
            !payload.contains("first") || !payload.contains("second"))
            return error("INVALID_PAYLOAD", "Expected first and second element fields");

        const auto first = parse_element(payload.at("first"));
        const auto second = parse_element(payload.at("second"));
        if (!first || !second || first == second)
            return error("INVALID_ELEMENTS", "Choose two different elements: FIRE, WATER, EARTH, WIND");

        if (!room.select_elements(player_id, *first, *second))
            return error("SELECTION_LOCKED", "Selection is already confirmed or unavailable");
    }
    else if (type == "CONFIRM_SELECTION")
    {
        if (!payload.is_object() || !payload.empty())
            return error("INVALID_PAYLOAD", "Expected an empty confirmation payload");

        if (!room.confirm_selection(player_id))
            return error("CONFIRM_REJECTED", "Choose two elements before confirming; confirmation is allowed once");
    }
    else
    {
        return error("UNEXPECTED_MESSAGE", "Expected a selection or confirmation message");
    }

    return std::nullopt;
}
