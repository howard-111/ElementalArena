# Elemental Arena

Elemental Arena 是雙人元素對戰遊戲。Server 透過 TCP 接受本機或區域網路連線，並自動將玩家配成雙人房。

## 建置

需要 CMake 3.16 以上、支援 C++17 的編譯器，以及 macOS 或 Ubuntu 的 POSIX socket 環境。首次設定時，CMake 會透過網路取得 nlohmann/json 3.12.0。

安裝 SFML 3 後，在專案根目錄建置視窗版。

```sh
cmake -S . -B build -DARENA_WITH_SFML=ON
cmake --build build
(cd build && ctest --output-on-failure)
```

只需要 Server 和終端除錯 Client 時，設定 `-DARENA_WITH_SFML=OFF`。Apple Silicon 的 Homebrew 安裝若找不到 SFML，可在第一條指令加上 `-DCMAKE_PREFIX_PATH=/opt/homebrew/opt/sfml`。

使用 VS Code 時，開啟專案資料夾並安裝 Microsoft 的 CMake Tools。在 CMake 面板依序執行 **Configure → Build → Test**。執行兩個以上的程式時，在 VS Code 建立獨立終端機。也可以把執行檔拖進終端機，Client 執行檔路徑後要加上暱稱。

## 啟動與驗收

在主機端啟動 Server。畫面會顯示 `Listening on 0.0.0.0:9000`，表示它在所有本機 IPv4 介面監聽 TCP `9000`。

```sh
./build/arena_server
```

同一台電腦上的 Client 只需填暱稱，預設連到 `127.0.0.1`。

```sh
./build/arena_gui Alice
```

另一台電腦連上同一區域網路後，在暱稱後填 **Server 那台電腦**的區域網路 IPv4。將範例中的 `192.168.1.42` 換成主機的實際 IP。若主機防火牆詢問是否允許 `arena_server` 接受連線，請選擇允許。

```sh
./build/arena_gui Bob 192.168.1.42
```

空服時 Alice 和 Bob 會自動進入第一間房，可直接選角開打。終端除錯版 `arena_client` 使用相同參數，登入後可輸入 `ping` 確認收到 `PONG`。

協定及驗收標準見 [Phase 0 交接文件](docs/phase0_handoff.md)，已執行的測試見 [整合驗收紀錄](tests/integration_check.md)。
