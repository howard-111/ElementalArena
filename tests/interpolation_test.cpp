#include "SnapshotInterpolator.h"

#include <cmath> // std::abs
#include <iostream>
#include <stdexcept>

void require(bool condition, const char* reason)
{
    if (!condition)
        throw std::runtime_error(reason);
}

int main()
{
    using namespace std::chrono_literals;
    const SnapshotInterpolator::Clock::time_point start{};
    SnapshotInterpolator interpolation;
    RenderPose snapshot;
    snapshot.positions[1] = {0.f, 0.f};
    snapshot.positions[2] = {50.f, 0.f};
    snapshot.aims[1] = {1.f, 0.f};
    snapshot.projectiles[5] = {0.f, 0.f};
    interpolation.push(0, snapshot, start);

    snapshot.positions[1].x = 10.f;
    snapshot.aims[1] = {0.f, 1.f};
    snapshot.projectiles[5].x = 60.f;
    interpolation.push(1, snapshot, start + 50ms);

    snapshot.positions[1].x = 20.f;
    snapshot.projectiles[5].x = 120.f;
    interpolation.push(2, snapshot, start + 100ms);

    const auto middle = interpolation.render(start + 125ms);
    require(std::abs(middle.positions.at(1).x - 5.f) < .01f,
            "player position was not interpolated between server ticks");
    require(std::abs(middle.aims.at(1).x - .7071f) < .01f &&
            std::abs(middle.aims.at(1).y - .7071f) < .01f,
            "aim direction did not rotate smoothly");
    require(std::abs(middle.projectiles.at(5).x - 30.f) < .01f,
            "projectile did not interpolate by ID");

    const auto beforeJitter = interpolation.render(start + 170ms);
    snapshot.positions[1].x = 30.f;
    snapshot.projectiles[5].x = 180.f;
    interpolation.push(3, snapshot, start + 180ms);
    require(interpolation.render(start + 180ms).positions.at(1).x >= beforeJitter.positions.at(1).x,
            "late snapshot moved the timeline backwards");
    require(interpolation.render(start + 500ms).positions.at(1).x == 30.f,
            "interpolation extrapolated beyond the last snapshot");

    snapshot.positions.erase(2);
    snapshot.projectiles.erase(5);
    interpolation.push(4, snapshot, start + 510ms);
    const auto hidden = interpolation.render(start + 510ms);
    require(hidden.positions.count(2) == 0 && hidden.projectiles.count(5) == 0,
            "hidden player or removed projectile persisted");
    snapshot.positions[2] = {99.f, 0.f};
    interpolation.push(5, snapshot, start + 560ms);
    require(interpolation.render(start + 560ms).positions.at(2).x == 99.f,
            "reappearing player interpolated from hidden history");

    interpolation.reset();
    snapshot.positions[1] = {320.f, 360.f};
    interpolation.push(0, snapshot, start + 600ms);
    require(interpolation.render(start + 600ms).positions.at(1).x == 320.f,
            "new match inherited the previous timeline");
    std::cout << "PASS: interpolation, jitter, visibility, reset\n";
}
