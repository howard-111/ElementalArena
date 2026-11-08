#include "Framing.h"
#include "Protocol.h"

#include <iostream>
#include <vector>
#include <stdexcept>
#include <string>
#include <nlohmann/json.hpp>

int main()
{
    std::vector<unsigned char> actual = encode("{}");

    std::vector<unsigned char> expected{
        0x00, 0x00, 0x00, 0x02, 0x7B, 0x7D
    };

    if (actual != expected) {
        std::cerr << "FAIL: unexpected frame bytes\n";
        return 1;
    }

    std::string payload256(256, 'a');
    std::vector<unsigned char> frame256 = encode(payload256);

    std::vector<unsigned char> expected256{
        0x00, 0x00, 0x01, 0x00
    };
    expected256.insert(
        expected256.end(),
        payload256.begin(),
        payload256.end()
    );

    if (frame256 != expected256) {
        std::cerr << "FAIL: encoding 256 bytes\n";
        return 1;
    }

    std::string payloadMax(65536, 'b');
    std::vector<unsigned char> frameMax = encode(payloadMax);

    std::vector<unsigned char> expectedMax{
        0x00, 0x01, 0x00, 0x00
    };
    expectedMax.insert(
        expectedMax.end(),
        payloadMax.begin(),
        payloadMax.end()
    );

    if (frameMax != expectedMax) {
        std::cerr << "FAIL: encoding maximum payload\n";
        return 1;
    }

    try {
        encode("");

        std::cerr << "FAIL: empty payload was accepted\n";
        return 1;
    }
    catch (const std::invalid_argument&) {
        // 預期收到這種錯誤，繼續執行後面的測試。
    }

    try {
        encode(std::string(65537, 'x'));

        std::cerr << "FAIL: oversize payload was accepted\n";
        return 1;
    }
    catch (const std::invalid_argument&) {

    }

    std::vector<unsigned char> receiveBuffer{
        0x00, 0x00, 0x00, 0x02, 0x7B, 0x7D,
        0x00, 0x00
    };

    std::string decoded;

    if (!try_extract(receiveBuffer, decoded)) {
        std::cerr << "FAIL: complete frame was not extracted\n";
        return 1;
    }

    std::vector<unsigned char> remaining{0x00, 0x00};

    if (decoded != "{}" || receiveBuffer != remaining) {
        std::cerr << "FAIL: extracted payload or remaining bytes\n";
        return 1;
    }

    nlohmann::json message = make_message(
        "PING",
        {{"nonce", 123}}
    );

    std::string text = message.dump();
    std::vector<unsigned char> buffer = encode(text);

    std::string extracted;
    if (!try_extract(buffer, extracted)) {
        std::cerr << "FAIL: JSON frame was not extracted\n";
        return 1;
    }

    nlohmann::json received = parse_message(extracted);

    if (received != message || !buffer.empty()) {
        std::cerr << "FAIL: JSON round trip\n";
        return 1;
    }

    std::cout << received.dump(2) << '\n';

    std::cout << "PASS: encoding tests\n";
    return 0;
}