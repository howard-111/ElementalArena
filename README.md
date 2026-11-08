# Elemental Arena

Phase 0 提供本機雙人 TCP 連線。兩位玩家可以加入同一個房間、查看名單、互傳開發測試訊息。Server 監聽 `127.0.0.1:9000`，請在同一台電腦上啟動各個 Client。

## 建置

需要 CMake 3.16 以上、支援 C++17 的編譯器，以及 macOS 或 Ubuntu 的 POSIX socket 環境。首次設定時，CMake 會透過網路取得 nlohmann/json 3.12.0。

在專案根目錄執行：

```sh
cmake -S . -B build
cmake --build build
(cd build && ctest --output-on-failure)
```

使用 VS Code 時，開啟專案資料夾並安裝 Microsoft 的 CMake Tools。在 CMake 面板依序執行 **Configure → Build → Test**。執行兩個以上的程式時，在 VS Code 建立獨立終端機。也可以把執行檔拖進終端機，Client 執行檔路徑後要加上暱稱。

## 啟動與驗收

先在第一個終端機啟動 Server，等它顯示正在監聽：

```sh
./build/arena_server
```

在第二、第三個終端機分別執行：

```sh
./build/arena_client Alice
```

```sh
./build/arena_client Bob
```

1. Alice、Bob 應分別取得玩家 ID `0`、`1`，兩邊都看到含兩人的 `ROOM_STATE`。
2. Alice 輸入 `signal hello`，Bob 應收到來自 ID `0` 的 `DEV_SIGNAL`。Bob 也可以回傳。
3. 任一玩家輸入 `ping`，發送端應收到 nonce 為 `123` 的 `PONG`。
4. 另開終端機執行 `./build/arena_client Carol`，Carol 應顯示 `ROOM_FULL` 並退出。Alice、Bob 仍可互傳。
5. Bob 輸入 `quit`。Alice 應收到只剩自己的名單。重啟 Carol，她應取得空出的 ID `1`。
6. 停止 Server。在線的 Client 應顯示斷線並退出。

協定及驗收標準見 [Phase 0 交接文件](docs/phase0_handoff.md)，已執行的測試見 [整合驗收紀錄](tests/integration_check.md)。
