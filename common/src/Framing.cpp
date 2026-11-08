#include "Framing.h"
#include <cstdint>      // uint32_t
#include <stdexcept>    // report invalid argument 

std::vector<unsigned char> encode(const std::string& payload)
{
    if (payload.empty() || payload.size() > 65536)
    {
        throw std::invalid_argument("Payload must contain 1 to 65536 bytes");
    }

    std::uint32_t length = static_cast<std::uint32_t>(payload.size());
    std::vector<unsigned char> bytes;
    // the most significant 4 bytes indicate the message length of a tcp packet
    // 把 length 資訊從高位開始 push 到 bytes 裡面
    bytes.push_back(static_cast<unsigned char>((length >> 24) & 0xFFu));
    bytes.push_back(static_cast<unsigned char>((length >> 16) & 0xFFu));
    bytes.push_back(static_cast<unsigned char>((length >>  8) & 0xFFu));
    bytes.push_back(static_cast<unsigned char>((length >>  0) & 0xFFu));
    // 把要傳的資訊接在長度訊息的後面
    bytes.insert(bytes.end(), payload.begin(), payload.end());

    return bytes;
}

bool try_extract(std::vector<unsigned char>& buffer, std::string& payload)
{
    // 前四個 byte 是用來解析封包訊息長度的 所以如果當前 buffer 中不足四個 byte 的話
    // 就無法明確知道要讀取多少 byte 因此回傳 false
    if (buffer.size() < 4)
        return false;
    
    // 還原長度資訊
    std::uint32_t length = static_cast<std::uint32_t>(buffer[0]) << 24;
    length |= static_cast<std::uint32_t>(buffer[1]) << 16;
    length |= static_cast<std::uint32_t>(buffer[2]) << 8;
    length |= static_cast<std::uint32_t>(buffer[3]) << 0;

    if (length == 0 || length > 65536) 
    {
        throw std::invalid_argument("Invalid payload length");
    }
    // 檢查訊息是否已經全部送達
    if (buffer.size() < 4 + length)
        return false;
    // 送達的話就把訊息從 buffer 中取出
    payload.assign(buffer.begin() + 4, buffer.begin() + 4 + length);
    buffer.erase(buffer.begin(), buffer.begin() + 4 + length);

    return true;
}