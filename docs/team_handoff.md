# Elemental Arena 開發交接

2026-11-18 · Phase 1 選角、雙人移動與自動分房

## 目前可以做什麼

一台 Server 可以同時開三間雙人房。玩家只輸入暱稱，Server 依房號由小到大找到第一間有空位的 `WAITING` 房間。兩人到齊後進入 `SELECTING`，各選兩種不同元素並確認後進入 `PLAYING`。兩個 SFML 視窗會顯示 Server 提供的出生點及後續位置。按住 WASD 持續移動，放開最後一個方向鍵或切走視窗時會送出停止方向。

遊玩畫面會依滑鼠位置畫出本機玩家的瞄準線。目前只有本機畫面會看到即時瞄準；Server 的角色資料只有開局方向。攻擊、碰撞、傷害、勝負和重賽仍待實作。

## 建置和操作

專案使用 C++17、CMake、nlohmann/json 和 POSIX TCP。SFML 3 是視窗版的選用依賴。Server 監聽所有 IPv4 介面的 TCP `9000`。同機連線只需填暱稱，同一區網的其他電腦在暱稱後加上 Server 的 IPv4。操作範例見 [README](../README.md)。若舊 Server 還開著，先在它的終端按 Ctrl+C，再啟動新版本。

在專案根目錄執行：

```sh
cmake -S . -B build -DARENA_WITH_SFML=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

若 CMake 在 Apple Silicon 的 Homebrew 環境找不到已安裝的 SFML，設定時加上 `-DCMAKE_PREFIX_PATH=/opt/homebrew/opt/sfml`。只需要終端版時可設定 `-DARENA_WITH_SFML=OFF`。

在三個獨立終端啟動：

```sh
./build/arena_server
./build/arena_gui Alice
./build/arena_gui Bob
```

1. 空服時，Alice 和 Bob 會自動進第 1 房。等待時看視窗標題，內容區會顯示深色背景。兩位到齊後出現四個選角色塊。
2. 每人在自己的視窗按兩個不同的數字，再按 Enter。按鍵是 `1` 火、`2` 水、`3` 土、`4` 風。選擇順序會保留。等待對方確認時可看視窗標題。
3. 雙方確認後，兩邊應立即看到出生點。按住 `D` 後放開，確認兩邊看到同一位玩家向右移動並停止。試 `W+D` 再只放開 `D`，應繼續往上。切到另一個視窗時，原視窗控制的玩家應停下。
4. 再開兩個 Client，確認進第 2 房；再開兩個應進第 3 房。第七位應收到 `ROOM_FULL`。兩房同時移動時，快照各自只列出同房玩家。
5. 選角中有人離開，該房回到 `WAITING` 並重設留下玩家的選擇。遊玩中有人離開，該房轉成 `FINISHED`，直到兩人都離開才重新開放。按 Esc 或關窗可離開。

`./build/arena_client Alice` 是終端除錯入口，支援 `signal`、`ping`、`quit` 及文字方向指令。完整選角與移動流程使用 `arena_gui`。

## 從哪裡開始讀程式

| 檔案 | 先看哪裡 |
|---|---|
| [server/src/main.cpp](../server/src/main.cpp) | 從 `main()` 看 `select()` 迴圈，再看 `handle_hello()` 怎麼找房、`read_ready_clients()` 怎麼分派訊息、`update_game()` 怎麼更新並送快照。 |
| [server/include/Server.h](../server/include/Server.h) | `ClientSession` 記錄 socket、收送緩衝區、玩家 ID、房號和最新移動方向。 |
| [server/src/Room.cpp](../server/src/Room.cpp) | 看加入、離開和確認元素如何改變房間狀態。第二位玩家確認時建立 `Game`。 |
| [server/src/SelectionMessages.cpp](../server/src/SelectionMessages.cpp) | 驗證兩種選角訊息，再把操作交給 `Room`。 |
| [server/src/Game.cpp](../server/src/Game.cpp) | 建構子放置角色出生點，`advance()` 依方向更新座標、正規化斜向位移並限制場地邊界。 |
| [client/src/main.cpp](../client/src/main.cpp) | 終端與 SFML Client 共用連線、`HELLO`、`WELCOME` 和封包送出邏輯。 |
| [client/src/ArenaWindow.cpp](../client/src/ArenaWindow.cpp) | `apply_room_state()` 切換畫面並載入出生點，`run_arena_window()` 處理按鍵和方向，`draw_game()` 從快照畫出玩家及本機瞄準線。 |
| [common/](../common/) | 共用封包外框和 JSON 訊息驗證。傳輸格式為 4-byte big-endian 長度，後接 1–65536 bytes UTF-8 JSON，協定版本為 `v=1`。 |

### 追一次登入和移動

- **登入與分房。** `HELLO` 帶暱稱。Server 從小房號依序呼叫 `Room::add_player()`，成功後傳 `WELCOME` 和該房的 `ROOM_STATE`。玩家 ID 在同一個 Server 行程中遞增，Client 用 ID 查找玩家。預設 `maxPlayers = 6`，除以每房 2 人得到 3 間房，另有 2 格 TCP 連線位置供交握與拒絕回覆。
- **選角與開局。** 視窗送 `SELECT_ELEMENTS` 和 `CONFIRM_SELECTION`。Client 依 Server 廣播的 `ROOM_STATE` 顯示確認狀態。進入 `PLAYING` 時，`ROOM_STATE.game` 會包含場地大小和兩位玩家的初始資料。
- **方向與位置。** Client 把按鍵狀態轉成 `INPUT {dx, dy}`，方向改變時送出。Server 保存每條連線最新方向，每約 50 ms 更新各房的 `Game`。方向會持續生效，直到收到新方向，`(0, 0)` 代表停止。位置由 Server 在暫定的 `1280 × 720` 世界座標中計算，座標改變時向同房兩人送相同的 `GAME_SNAPSHOT`。Client 只更新畫面上的位置。

訊息欄位與選角錯誤碼見 [選角與對局協定](selection_protocol.md)。早期 TCP 和 framing 的背景資料仍可參考 [Phase 0 交接](phase0_handoff.md)。

## 驗收紀錄與下一步

- macOS 已建置 `arena_server`、`arena_client` 和 `arena_gui`，CTest 的 `framing_test`、`selection_test` 均通過。
- 本機 socket 驗收涵蓋三房隔離、兩房各自選角及移動、最小房號優先分配、補位、跳過已結束房間，以及全滿回覆。合併到 `main` 後，請從乾淨 checkout 重跑上方的雙視窗流程。
- 下一個對接點建議做**瞄準同步**。先讓 Alice 站著轉動滑鼠，Bob 能看到 Alice 的方向變化。Client 由世界座標算出方向，Server 驗證並更新角色的 `aim`，即使座標沒變也要同步方向。這條路跑通後，再接基礎攻擊、命中、HP 和勝負。
