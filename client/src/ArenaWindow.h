#pragma once

#include <string>
#include <vector>

struct ResumeAttempt {
    int fd = -1;
    bool rejected = false;
    std::string detail;
    std::vector<unsigned char> buffer;
};

ResumeAttempt try_resume_connection(const std::string& serverIp, int playerId,
                                    const std::string& token);

void run_arena_window(int& serverFd, int localId, std::vector<unsigned char>& receiveBuffer,
                      const std::string& serverIp, const std::string& resumeToken, int graceMs);
