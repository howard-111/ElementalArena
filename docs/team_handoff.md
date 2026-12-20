# Elemental Arena Demo 與開發交接

## 功能與操作

Elemental Arena 支援 1v1、3 人及 4 人 FFA、2v2。玩家從大廳選擇模式，Server 依配對佇列分房，所有玩家選擇兩種元素並確認後開始對局。

| 操作 | 按鍵 |
|---|---|
| 移動 | WASD |
| 瞄準 | 滑鼠 |
| 普攻 | 滑鼠左鍵 |
| 第一、第二元素技能 | Q、E |
| 組合技能 | R |
| 顯示碰撞箱 | F3 |
| 重賽（結果畫面） | Enter |
| 取消配對、返回大廳 | Esc |
| 離開連線 | 大廳 Esc 或關窗 |

## Demo 前準備

- Mac 與 ThinkPad 預先下載同一版 main，安裝 SFML 3，完成建置及本機測試。
- 在有網際網路時先下載依賴並完成建置。教室提供的 Wi-Fi 僅能透過 LAN 連線，因此當天直接使用已建好的程式。
- 兩台設備確認 `git rev-parse --short HEAD` 顯示相同版本。
- 進教室後將兩台設備連到指定 Wi-Fi，確認 Mac 所在區網 IPv4 位址。若 Mac 使用 Wi-Fi 介面 en0，可執行 `ipconfig getifaddr en0`，也可從系統網路設定查看 IP。
- Server 使用 TCP 9000。確認 Mac 防火牆允許 Server 接受連線。

在已 clone 的 ThinkPad 專案根目錄執行：

```sh
git switch main
git pull --ff-only origin main
cmake -S . -B build -DARENA_WITH_SFML=ON
cmake --build build -j 4
ctest --test-dir build --output-on-failure
```

若 Mac 上需要重新設定 SFML 安裝位置，可在 CMake 設定時加入 `-DCMAKE_PREFIX_PATH=/opt/homebrew/opt/sfml`。

## 雙機展示流程

Mac 啟動 Server 及本機 Client（分開兩個終端機）：

```sh
./build/arena_server
./build/arena_gui Alice
```

ThinkPad 啟動 Client，將 IP 換成 Mac 當天的區網位址：

```sh
./build/arena_gui Bob 192.168.1.42
```

1. 展示兩台實體設備登入同一台 Server，自行選擇模式並按 Find match。
2. 選擇兩種元素、確認後開始 1v1，展示移動、瞄準、普攻、技能、碰撞與勝負。
3. 展示重賽或返回大廳後重新配對。若有時間，可在兩台設備各開兩個 Client，展示 4 人 FFA 或 2v2。
4. 保持 Client 視窗開啟，短暫中斷 ThinkPad 的區網連線再恢復，展示 20 秒重連寬限期及同一場對局。先在教室網路實測此流程。
5. 若要展示網路部分的效能數據，使用 [壓測紀錄](../tests/load_test_results.md)。其中大廳配對壓測曾成功安排 1,018 位玩家、509 間雙人房，模擬頻率維持 20 Hz。

## 架構閱讀指引

| 檔案 | 功能 |
|---|---|
| [server/src/main.cpp](../server/src/main.cpp) | 非阻塞 TCP／select I/O、訊息分派、配對、重新連線、遊戲更新及快照廣播。 |
| [server/include/Server.h](../server/include/Server.h) | ClientSession、玩家 ID 索引、重連保留會話。 |
| [server/include/Lobby.h](../server/include/Lobby.h) | 各遊戲模式的 FIFO 配對佇列。 |
| [server/src/Room.cpp](../server/src/Room.cpp) | 房間成員、選角、回到大廳、重賽及房間回收。 |
| [server/include/GameLoop.h](../server/include/GameLoop.h) | 50 ms 固定步長、追趕 Tick 與 I/O 時間預算。 |
| [server/src/Game.cpp](../server/src/Game.cpp) | 權威位置、技能、傷害判定、隊伍與勝負。 |
| [client/src/main.cpp](../client/src/main.cpp) | TCP 連線、登入與重連交握。 |
| [client/src/ArenaWindow.cpp](../client/src/ArenaWindow.cpp) | SFML 大廳、顯示、輸入、心跳與自動重連、本機普攻預測。 |
| [client/src/SnapshotInterpolator.h](../client/src/SnapshotInterpolator.h) | 100 ms 快照緩衝與玩家／投射物插值。 |
| [common/](../common/) | 共用 JSON 協定與 4-byte big-endian 封包長度前綴。|

完整通訊格式見 [Server 協定](selection_protocol.md)。

## 驗收紀錄

macOS 已成功建置 Server、終端 Client 和 SFML GUI，CTest 3/3 通過。已完成多房間、大廳、3／4 人 FFA、2v2、重連、插值與本機射擊預測相關 TCP／單元測試。雙機 LAN 環境仍需使用最新版本完成實機遊玩確認。
