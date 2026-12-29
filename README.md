# Elemental Arena

Elemental Arena 是一款 2～4 人的多人連線元素對戰遊戲，以 C++17 撰寫。玩家在開場前選擇兩種元素，獲得對應的技能與一個組合技，在競技場中擊敗所有對手。

- **對戰模式**：1v1、三人混戰、四人混戰、2v2 團隊戰
- **連線架構**：Client 與 Server 透過 TCP 溝通，移動、命中與勝負都由 Server 判定
- **大廳配對**：依模式排隊，人數到齊後自動建立房間
- **斷線重連**：意外斷線後會自動重試，20 秒內恢復連線即可回到原對局

| 執行檔 | 用途 |
| --- | --- |
| `arena_server` | 遊戲 Server |
| `arena_gui` | 視窗版 Client，遊玩時使用 |
| `arena_client` | 終端機版 Client，除錯用 |

## 建置方式

### 需求

- macOS 或 Ubuntu
- CMake 3.16 以上
- 支援 C++17 的編譯器
- [SFML 3](https://www.sfml-dev.org/)（視窗版 Client 使用）
- 網路連線（首次建置時，CMake 會自動下載 nlohmann/json）

macOS 可以用 Homebrew 安裝 CMake 與 SFML：

```sh
brew install cmake sfml
```

### 建置

在專案根目錄執行：

```sh
cmake -S . -B build -DARENA_WITH_SFML=ON
cmake --build build
```

完成後，執行檔會在 `build/` 資料夾中。

- 若 CMake 找不到 SFML，在第一行指令加上 `-DCMAKE_PREFIX_PATH=/opt/homebrew/opt/sfml`（Apple Silicon 的 Homebrew 路徑）。
- 若只需要 Server 與終端機版 Client，將 `ARENA_WITH_SFML` 設為 `OFF`，就不必安裝 SFML。

## 遊玩方式

### 1. 啟動 Server

```sh
./build/arena_server
```

Server 使用 TCP port `9000`，預設最多容納 6 位玩家。若防火牆詢問是否允許連線，請選擇允許。

### 2. 啟動 Client

每位玩家各開一個 Client，並填入自己的暱稱。與 Server 在同一台電腦時：

```sh
./build/arena_gui Alice
```

從其他電腦連線時，在暱稱後加上 Server 電腦的 IPv4 位址：

```sh
./build/arena_gui Bob 192.168.1.42
```

### 3. 配對與選擇元素

1. 在大廳選擇模式，按 **Find match** 或 Enter 開始配對。
2. 人數到齊後，選擇兩種不同的元素。先選的元素對應 Q，後選的對應 E。
3. 按 Enter 確認，所有玩家都確認後開始對戰。

### 4. 操作

| 按鍵 | 功能 |
| --- | --- |
| W A S D | 移動 |
| 滑鼠 | 瞄準 |
| Q、E | 施放第一、第二個元素的技能 |
| R | 施放組合技 |
| F3 | 顯示或隱藏碰撞範圍 |
| Enter | 開始配對、確認元素；對戰結束後要求重賽 |
| Esc | 取消配對或返回大廳；在大廳中則離開遊戲 |

大廳中也可以用 2、3、4、T 選擇 1v1、三人混戰、四人混戰、2v2；選元素時可以用 1～4 選擇火、水、土、風。

### 5. 技能

**元素技能（Q、E）**

| 元素 | 技能 | 效果 |
| --- | --- | --- |
| 火 | Flame Jet | 朝瞄準方向持續噴火，可隨滑鼠轉向 |
| 水 | Heal | 回復 25 HP |
| 土 | Earth Spike | 沿直線升起地刺，造成傷害並擊退 |
| 風 | Wind Blade | 發射風刃 |

**組合技（R）**

| 元素組合 | 技能 | 效果 |
| --- | --- | --- |
| 火＋水 | Steam | 產生蒸氣雲，遮蔽範圍內敵人的視野 |
| 火＋風 | Fire Wave | 向前方扇形範圍放出火浪 |
| 火＋土 | Meteor | 召喚五顆隕石，落地後持續燃燒 |
| 水＋風 | Surf | 衝浪 3 秒，高速移動並撞傷敵人，以滑鼠控制方向 |
| 水＋土 | Mud Field | 使所有敵人減速 5 秒 |
| 土＋風 | Sand Wall | 升起沙牆，阻擋移動與投射物 3 秒 |

### 6. 勝負

每位玩家有 100 HP，歸零即淘汰，對戰中途離開也視為淘汰。混戰由最後存活的玩家獲勝，2v2 由最後仍有成員存活的隊伍獲勝，隊友之間不會互相傷害。
