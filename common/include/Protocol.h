#pragma once

#include <string>
#include <nlohmann/json.hpp>

nlohmann::json make_message(const std::string& type, const nlohmann::json& payload);
nlohmann::json parse_message(const std::string& text);