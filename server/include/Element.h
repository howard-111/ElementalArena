#pragma once

// 房間選擇與遊戲初始化共用，避免 Game 依賴 Room。
enum class Element {
    NONE,
    FIRE,
    WATER,
    EARTH,
    WIND
};
