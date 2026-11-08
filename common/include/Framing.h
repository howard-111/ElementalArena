/*
    Framing 算是通訊協議的一部分，之所以獨立出來是要確保解析是建立在對方的訊息完整送達的前提下
    利用 try_extract 把一則訊息完整取出 而不會一次只取出不完整或是超過一則訊息的量
*/

#pragma once

#include <string>
#include <vector>

// send
std::vector<unsigned char> encode(const std::string& payload);
// receive
bool try_extract(std::vector<unsigned char>& buffer, std::string& payload);