# Elemental Arena — Phase 0 開發交接文件

**文件用途：** 可直接帶到下一段 ChatGPT 對話，開始實作初始 TCP Server / Client。  
**版本：** Phase 0 / Bootstrap v1.0（2026-10-25）  
**專題：** 網路程式設計期末專題｜2 人開發  
**本階段負責人：** 使用者先建立 Server、最小 Client 與共用通訊層，提交到 GitHub；之後使用者主責 Server，另一位組員接手正式 Client。  
**文件效力：** 本文件的「最新元素需求」覆蓋舊檔 `Elemental_Arena_Spec_v0.1.md` 中的「組合只有被動效果、Q/E 兩技能」設計。舊檔中其他對局數值都還只是草案，**不可當作已決定**。

---

## 1. 確定的專題需求（完整遊戲，不是本階段交付）

- 遊戲：**Elemental Arena**，2 位玩家在同一座 2D Arena 中即時對戰。
- 操作：WASD 支援多鍵同時輸入（含斜向移動、速度正規化）；滑鼠獨立控制 **360° 瞄準方向**；移動與攻擊方向可不同。
- 每位玩家選擇 **兩個不同元素**，暫定元素為 Fire / Water / Wind / Earth。
- **每位玩家擁有 3 個主動技能、2 個被動效果：**
  - 元素 A 對應一個主動技能（預定 Q）及其被動效果。
  - 元素 B 對應一個主動技能（預定 E）及其被動效果。
  - 兩元素的組合對應一個**獨立的主動組合技能**（預定 R）。
- 4 種元素意味著未來預計設計 **4 種單元素主動技能 + 4 種單元素被動 + 6 種雙元素主動組合技能**。
- **技能種類、數值、特效、實際操作鍵尚未定稿**；希望有不同玩法，而非每個技能都只是換顏色的射彈。
- 未來 Server 負責權威遊戲狀態、移動／碰撞／傷害／勝負；Client 負責輸入、GUI、特效及平滑顯示（snapshot interpolation）。
- 目前專題只做一個兩人房間與單張地圖的版本；先不做帳號、排位、多人房間、AI、rollback 等。

**重要：以上是最終產品方向，本文件要實作的 Phase 0 暫時不涉及任何玩法。**

## 2. 本階段目標與範圍

### Phase 0：建立可供兩人分工的網路基礎

> **成功定義：** 一個 Terminal Server 可同時接受兩個 Terminal Client；Client 登入後獲得玩家 ID、看到房間成員；Client A 傳測試訊息可經 Server 由 Client B 收到；第三個 Client 被拒絕；任一方斷線不會導致 Server 崩潰；可用 GitHub Repo 交接。

### 要完成的功能

- [ ] 共用 Protocol：訊息型別、JSON 欄位、封包 framing、完整錯誤格式。
- [ ] Server：socket 建立、bind/listen、接受最多兩位玩家、Player ID 0/1、房間成員管理。
- [ ] Server：使用 `select()` 事件迴圈同時處理 listening socket、各 Client socket（本階段先不使用多執行緒）。
- [ ] Server：非阻塞接收／傳送、封包重組、待送資料佇列、Player 離線釋放 slot。
- [ ] Server：`HELLO` / `WELCOME` / `ROOM_STATE` / `DEV_SIGNAL` / `PING` / `PONG` / `LEAVE` / `ERROR`。
- [ ] Client：Terminal 介面連線、輸入 nickname、顯示 Server 送來的訊息。
- [ ] Client：能在等待使用者輸入時同時接收 Server 訊息（可用 `select()` 監控 stdin 和 socket）。
- [ ] Client：正確處理 Server 關閉與連線失敗。
- [ ] 最低限度的測試、README、CMake 建置與執行步驟。

### 此階段**不做**

- [ ] SFML 視窗、圖學、UI、鍵盤移動與滑鼠瞄準。
- [ ] Game Loop、角色座標、碰撞、子彈、HP、Game FSM、元素技能。
- [ ] Snapshot/Interpolation、Prediction、UDP。
- [ ] 登入帳號、資料庫、多房間、聊天室產品化。

這個限制是為了先驗證網路架構，不是刪除最終需求。

---

## 3. 技術選型：**全部使用 C++，呼叫 C 風格的 POSIX socket API**

| 項目 | 選擇 | 說明 |
|---|---|---|
| 專案語言 | **C++17**（或雙方同意使用 C++20） | `.cpp`、`.hpp`，統一由 C++ compiler 編譯 |
| 網路 | **POSIX socket / TCP** | `socket`, `bind`, `listen`, `accept`, `connect`, `recv`, `send`, `select` 等本來就是 C API，**C++ 可直接呼叫** |
| 收發封包 | C++ `std::vector<uint8_t>` / `std::string` / `std::deque` 等 | 建議使用 RAII 管理 socket，避免記憶體與描述符洩漏 |
| 序列化 | **JSON** | 建議使用 `nlohmann/json`；需要在 CMake 中明確管理依賴 |
| 建置 | **CMake** | Linux 與 macOS 共用一套建置流程 |
| 視窗（之後） | **SFML / C++** | Phase 0 不引入 GUI 依賴 |
| 執行平台 | 優先 POSIX：Ubuntu Linux / macOS | Windows 原生 Winsock 不在本階段支援範圍 |

**不用刻意混合 C 與 C++ 原始檔。** `#include <sys/socket.h>` 或 `<unistd.h>` 雖是 C/POSIX 介面，仍可在 `.cpp` 內直接使用；這不代表專案必須寫 `.c` 檔。`struct sockaddr_in`、`htonl/ntohl`、`close`、`fcntl` 等也同理。若未來為了第三方純 C 函式庫才有必要加入 `.c`，屆時再評估。

**注意：** `send()` 不保證一次送完整訊息；`recv()` 不保證一次收完整訊息，TCP 是位元組串流。macOS / Linux 在對方斷線時送資料，也要注意 `SIGPIPE` 的平台差異。

---

## 4. 初始 Repository 與模組責任

```text
ElementalArena/
├── CMakeLists.txt
├── README.md
├── .gitignore
├── client/
│   ├── include/
│   │   └── ConsoleClient.hpp       # Terminal 測試用 Client 介面
│   └── src/
│       ├── main.cpp                # CLI 參數、啟動入口
│       └── ConsoleClient.cpp       # connect、事件迴圈、使用者輸入
├── server/
│   ├── include/
│   │   ├── Server.hpp              # listen / event loop
│   │   └── ClientSession.hpp       # 每連線的收送 buffer / 身分
│   └── src/
│       ├── main.cpp
│       ├── Server.cpp
│       └── ClientSession.cpp
├── common/
│   ├── include/
│   │   ├── Protocol.hpp            # message type / 共用常數
│   │   └── Framing.hpp             # 長度封包 encode / decode
│   └── src/
│       ├── Protocol.cpp
│       └── Framing.cpp
├── tests/
│   ├── framing_test.cpp
│   └── integration_check.md
└── docs/
    ├── phase0_handoff.md
    └── protocol.md
```

**檔名是建議，正式實作可微調；切勿先建立一堆空的 class 只為了匹配樹狀圖。**

### 模組 A：`common/`（先做）

- 固定 wire format、JSON schema、訊息型別與欄位驗證。
- `encode(json) -> bytes`：將 JSON 序列化並加 4-byte header。
- `try_extract(buffer) -> [0..N messages]`：從每連線 buffer 提取**所有完整**封包，留下未收完的剩餘 bytes。
- 針對超大長度、空 payload、無效 JSON 或不支援的版本做錯誤處理。
- **Client / Server 必須共用相同 Protocol 定義，不要各寫一份。**

### 模組 B：`server/`

- `Server`：啟動 listening socket、非阻塞 I/O 事件迴圈、連線接收與關閉、使用 `select()` 管理 socket。
- `ClientSession`：每個 Client 的 fd、玩家 ID、是否完成 HELLO、暫存收包 buffer、待送資料 queue。
- 單房間最多兩個已註冊玩家：配發 `0`、`1`，有人離開後重用空位。
- 完成 HELLO 後回 `WELCOME`，並向在線玩家廣播最新 `ROOM_STATE`。
- `DEV_SIGNAL` 是**只用於開發驗證**的訊息轉發，非未來聊天系統。
- `PING` 回 `PONG`，`LEAVE` 或 EOF 清理 session，廣播房間變化。
- 滿員時回 `ERROR(ROOM_FULL)`，對新連線執行合理關閉，不影響既有玩家。
- 慢速 Client 不應造成整個 Server 阻塞；只有待送資料時才把 fd 放入 `select()` write set。

### 模組 C：`client/`（先做測試程式）

- CLI 用法例：`./arena_client 127.0.0.1 9000 Alice`。
- 連線後先傳 `HELLO`，收到 `WELCOME` 印出分配的 ID。
- 顯示 `ROOM_STATE`，列出已加入玩家。
- CLI 指令示例：`signal hello`、`ping`、`quit`。
- `signal` 經 Server 轉發成 `DEV_SIGNAL`，驗證多用戶即時事件；`quit` 傳 `LEAVE`。
- 透過 `select()` 同時處理 socket 與 stdin，避免等待輸入阻擋伺服器推播。收到 EOF／ERROR 時合理退出。

### 模組 D：`tests/`、`docs/`

- `framing_test` 對 partial header / partial body / 多封包黏在一起 / 超長封包做測試。
- `integration_check.md` 記錄手動端對端測試與結果。
- README 寫清楚 dependencies、build、run、如何開三個終端測試。

---

## 5. Phase 0 網路 Protocol（可直接作為雙方協作契約）

### 5.1 Framing（二進位外框、JSON 內文）

```text
[4 bytes: uint32 payload_length, big-endian/network byte order]
[exactly payload_length bytes: UTF-8 JSON]
```

- `payload_length` **不包含**前面的 4 bytes，允許 `1..65536` bytes；超過上限立即拒絕／關閉，以避免惡意或錯誤輸入耗盡記憶體。
- 每筆 JSON 格式統一：`{"v":1,"type":"...","payload":{...}}`。
- `v` 固定 `1`；`type` 必須為已知字串；`payload` 是物件。
- **初始連線版本不需要** `match_id`、`seq`、`server_tick`；日後戰鬥訊息再依最新 Game Protocol 擴充。擴充時需同步修改兩端與測試。
- 每個 fd 的讀取 buffer 必須保留未組完的資料，直到湊齊一則或多則封包；不能把每次 `recv()` 當作一則訊息。
- 非阻塞 socket 的 `send()` 可能只寫出部分 bytes 或回 `EAGAIN`；需要保留待送剩餘資料，而不是重送已成功的 prefix。

### 5.2 Client → Server 訊息

| type | payload | 處理 |
|---|---|---|
| `HELLO` | `{"nickname":"Alice"}` | 註冊玩家；只能對未完成 HELLO 的連線執行一次 |
| `DEV_SIGNAL` | `{"message":"hello"}` | Server 附上 sender id 後轉給另一位玩家，**僅供 bootstrap 測試** |
| `PING` | `{"nonce":123}` | Server 回傳相同 nonce 的 `PONG` |
| `LEAVE` | `{}` | 正常離開，關閉連線並更新房間 |

### 5.3 Server → Client 訊息

| type | payload | 處理 |
|---|---|---|
| `WELCOME` | `{"player_id":0}` | 通知玩家 ID（0 或 1） |
| `ROOM_STATE` | `{"players":[{"id":0,"nickname":"Alice"}]}` | 加入、離開後廣播完整房間狀態 |
| `DEV_SIGNAL` | `{"from_player_id":0,"message":"hello"}` | 通知其他玩家收到測試事件 |
| `PONG` | `{"nonce":123}` | 回應 Ping |
| `ERROR` | `{"code":"ROOM_FULL","message":"Room is full"}` | 事件／資料錯誤；部分錯誤後會關閉連線 |

### 5.4 驗證約束

- `nickname`：非空、最多 **32 個 UTF-8 bytes**（介面若要限制可見字元數需另外處理）；`message` 最多 **256 bytes**；`nonce` 用非負整數。
- 在 `HELLO` 前，只有 `HELLO` 可以使用。重複 HELLO、未知訊息、錯誤 JSON 均不可讓 Server 崩潰。
- `DEV_SIGNAL` 的 `from_player_id` 必須由 **Server 根據連線身分填入**，不可相信 Client 自報來源。
- 若 socket 已關閉或 `recv() == 0`，移除 session 並廣播房間狀態。
- 滿員行為：第三人收到 `ERROR(ROOM_FULL)` 並斷線；如果使用非阻塞發送，必須先確保錯誤訊息送出（或採用明確可測的拒絕規則），再釋放 socket。
- 採用合理的佇列長度／訊息數限制，避免 Client 故意不讀資料使 Server 無限累積記憶體。Phase 0 可以用簡單固定上限。

### 5.5 Protocol 範例（下列 JSON 均需加長度 prefix）

Client A：

```json
{"v":1,"type":"HELLO","payload":{"nickname":"Alice"}}
```

Server A：

```json
{"v":1,"type":"WELCOME","payload":{"player_id":0}}
```

Server 所有已加入的 Client：

```json
{"v":1,"type":"ROOM_STATE","payload":{"players":[{"id":0,"nickname":"Alice"},{"id":1,"nickname":"Bob"}]}}
```

Client A 測試事件：

```json
{"v":1,"type":"DEV_SIGNAL","payload":{"message":"test from A"}}
```

Server → B：

```json
{"v":1,"type":"DEV_SIGNAL","payload":{"from_player_id":0,"message":"test from A"}}
```

---

## 6. 建議的開發順序與交付點

| Step | 重點 | 交付標準 |
|---|---|---|
| **P0-1** | 建 CMake / common protocol / framing | common library 可以編譯；framing 測試通過 |
| **P0-2** | Server + 最簡單單人 Terminal Client | 第一位玩家成功 HELLO / WELCOME / PING / PONG |
| **P0-3** | 支援兩人同時連線、ROOM_STATE、DEV_SIGNAL | A/B 互收測試訊息，第三人被拒絕 |
| **P0-4** | 斷線清理、無效訊息、non-blocking send queue | 斷線不崩潰，空 slot 能重用，partial TCP 流正確解析 |
| **P0-5** | README + 測試紀錄 + 上傳 GitHub | 組員 clone 後依 README 能建置、啟動並通過雙 Client 測試 |

**初期不要把 Phase 0 做成遊戲引擎。** 為降低風險，先完成 P0-1 → P0-2，之後再加細節。

## 7. 最低限度的手動驗收（必通過）

1. `server` 啟動於選定 port，Client A 加入，取得 ID 0。
2. Client B 加入，取得 ID 1；雙方都看到含兩位玩家的 `ROOM_STATE`。
3. A 輸入 `signal hi`，只有 B 收到附正確 sender ID 的 `DEV_SIGNAL`；B 也可回傳給 A。
4. 第三個 Client C 嘗試連線，收到 ROOM_FULL 後結束；A/B 仍可正常操作。
5. B 輸入 `quit` 或直接強制結束，A 收到剩一位玩家的 `ROOM_STATE`；Server 不崩潰。
6. Client D 可補進空出的 ID 1；D 加入後，A/D 都能交換 `DEV_SIGNAL`。
7. PING / PONG nonce 一致，Server 停止時 Client 顯示斷線並退出。
8. 故意拆成數次 send 傳出 4-byte header + JSON、以及一次送出數個 frame，接收端均正確解析。
9. 送入超長 length、未知 type、無效 JSON，Server 不會當機；採取一致且可觀察的回錯／斷線策略。
10. Ubuntu Linux 和 macOS 的至少主要開發平台可按照 README 編譯；建議各組員自行在自己的開發機測一次。

---

## 8. 交接後的兩人分工

| 使用者（Server Owner） | 組員（Client Owner） | 共同決定 |
|---|---|---|
| Server 連線與 Session、單一 Room | 正式 SFML Client 視窗與輸入 | Protocol、Client/Server 訊息格式 |
| Server Game FSM / Tick / Snapshot | 移動與瞄準輸入、HUD / 選角介面 | 元素效果與對局規則 |
| Server 移動／碰撞／子彈／HP | Snapshot Interpolation / VFX | End-to-end 整合測試 |
| Server 元素主動技能／被動效果／Combo | Q、E、R 技能呈現 | 功能驗收與 Debug 規則 |

**工作交接約定：** 使用者完成 Phase 0 後 push GitHub，組員以此為基礎承接 `client/`。但建議開始寫之前，就先把 `docs/protocol.md` 和 Repo 結構傳給組員，避免後續開發重疊。

### 下一階段（Phase 1）開發方向：不要在本階段直接實作

- 擴充 FSM：`WAITING → SELECTING → COUNTDOWN → PLAYING → FINISHED → REMATCH`。
- Client 取得鍵盤方向和滑鼠瞄準向量，傳 `INPUT`；Server 更新位置並回傳 `GAME_SNAPSHOT`。
- 再逐步加入普通攻擊、血量與碰撞，之後加入 Q/E/R 三技能和兩個被動效果。
- Client 將畫面 render loop 與 socket 收發分離，實作 interpolation；本機 latency 先以測試評估是否要 prediction。
- 更新舊 Game Spec：把「組合被動加成」全面改成「主動組合技能」，並增加 Q/E/R 的 protocol、snapshot cooldown 欄位等。

## 9. GitHub 協作基礎約定

- 一個 Repo：`client/`、`server/`、`common/`、`tests/`、`docs/`。
- `main` 保持可以 build、能通過 Phase 0 驗收；新功能使用 `feature/*` branch，透過 Pull Request merge。
- `common/` 任何不相容修改必須先和另一人討論，並在同一個 PR 更新 Protocol 文件和測試。
- 用 GitHub Issues 追蹤 P0-1 ~ P0-5，每次完成功能附建置指令與測試方式。
- 不提交 `build/`、compiler generated files、IDE caches 或平台特定的 binaries；`.gitignore` 排除。

---

## 10. 下一段新對話可以直接貼的開場

> 我正在開發兩人網路程式設計期末專題 Elemental Arena。請先閱讀附上的 `Elemental_Arena_Phase0_Handoff_2026-10-25.md`，只實作 Phase 0 的最小 TCP Server / Client，**不做任何遊戲邏輯或 SFML GUI**。請按照文件的 P0-1 → P0-5 順序協助完成 CMake、共用 length-prefixed JSON framing、select-based Server、Terminal Client、測試。專案全部使用 C++17，可直接呼叫 POSIX socket API。若涉及協定欄位變動，先指出影響；不要直接實作 Phase 1。

**現階段最重要的原則：先有可重複測試、可交接的 Socket 基礎，再增加 Gameplay。**
