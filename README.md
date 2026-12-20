# Elemental Arena

Elemental Arena 是支援 2～4 人自由混戰（FFA）及 2v2 團隊對戰的元素對戰遊戲。Server 透過 TCP 接受本機或區域網路連線，提供遊戲大廳、依序配對、動態建立房間及回收空房。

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

SFML Client 登入後先進入大廳。選擇 **1v1**、**3-player FFA**、**4-player FFA** 或 **2v2 Teams**（預設 1v1），再按 **Find match** 或 Enter。Server 依照所選人數各自維護配對佇列，滿員後進入選元素畫面，所有人確認才開始。FFA 為個人對戰，最後存活者獲勝；2v2 由 Server 自動分隊，同隊攻擊與敵對技能互相免疫，最後有存活成員的隊伍獲勝。多人對戰中離房視為淘汰。

- 等待配對期間可點擊 Cancel search 或按 Esc 取消。
- 對局或選元素期間按 Esc 回到大廳，可保留原本的連線與玩家 ID 再次配對。結束畫面也可按 Enter 與原對手重賽。
- 在大廳按 Esc 或關閉視窗會中斷連線。
- GUI 每秒發送心跳，偵測到意外斷線後會顯示重連狀態並自動嘗試重新連線。Server 保留玩家身分及房間 20 秒；在期限內恢復網路即可回到原房與最新遊戲狀態。可保持 GUI 開啟並短暫切斷網路測試。
- 終端除錯版 `arena_client` 預設維持原有自動分房方式，可以加上 `--lobby` 使用大廳。輸入 `match 2`、`match 3`、`match 4`、`match team`、`cancel`、`lobby`、`ping` 或 `quit` 測試協定。

```sh
./build/arena_client Alice --lobby
```

大廳與遊戲協定見 [Server 協定](docs/selection_protocol.md)。使用預設六人容量的 Server 執行大廳 TCP 整合測試時，請先結束使用相同埠的舊 Server。

```sh
python3 tests/lobby_test.py --server ./build/arena_server --port 9000
```

早期驗收紀錄見 [整合驗收紀錄](tests/integration_check.md)。

## Server 壓力測試

`tests/load_test.py` 使用 Python 3 標準函式庫模擬 Client，會透過實際 TCP 協定登入、選角、固定頻率送出移動與瞄準、普攻、技能及 PING，並持續接收快照。模擬玩家維持在不同的縱向區域，讓對局可持續到量測結束。

先建置一份獨立的 Server 壓測版本。以下範例保留 `select()` 與單執行緒 Game Loop，將連線容量調為 1024 人，使用 TCP 19000。

```sh
cmake -S . -B build-load -DCMAKE_BUILD_TYPE=Release \
  -DARENA_MAX_PLAYERS=1024 -DARENA_SERVER_PORT=19000
cmake --build build-load --target arena_server -j 4
python3 tests/load_test.py --server ./build-load/arena_server --port 19000 \
  --players 6 50 100 200 400 --duration 15 --csv load-results.csv
```

程式會逐階段登入玩家，預熱 2 秒再開始量測，結束後關閉自己啟動的 Server。每個階段的玩家數必須為偶數。加上 `--lobby` 可使用大廳登入及 MATCHMAKE 配對流程，預設沿用原始自動分房路徑以比較既有測試結果。容量與實際可承受的負載以測試結果為準。

也可在另一台區網電腦上執行壓測。先在主機啟動 `./build-load/arena_server`，另一台電腦將範例 IP 換成主機位址。

```sh
python3 tests/load_test.py --host 192.168.1.42 --port 19000 \
  --players 50 100 200 --duration 15 --csv lan-load-results.csv
```

CSV 記錄成功登入、對局中的人數、接收端估計的 Tick Rate、Snapshot 頻率、封包到達間隔、RTT 的 p95／p99、接收流量及模擬程式本身的 CPU／排程延遲。使用 `--server` 或提供本機 Server 的 `--pid` 還可量測其 CPU 與記憶體。CPU 100% 代表一個邏輯核心的運算量。變更 `--input-hz` 可模擬不同的每人輸入頻率。

已記錄初始 [Server 壓測基準](tests/load_test_results.md)，供後續比較架構優化結果。

### Server 分段效能計時

在現有的 Release 壓測版本上加入 `--profile-csv`，Server 會將每輪模擬與快照廣播的時間分配寫到指定 CSV。

```sh
python3 tests/load_test.py --server ./build-load/arena_server --port 19000 \
  --players 6 50 100 200 400 800 1024 --duration 10 \
  --csv load-results.csv --profile-csv server-profile.csv
python3 tests/profile_report.py load-results.csv server-profile.csv --csv profile-summary.csv
```

`load_test.py` 記錄量測階段的起訖時間，`profile_report.py` 依時間戳選取完整落在量測區間的 Server 更新批次，計算各階段平均與 p95 耗時、模擬 Tick Rate、快照廣播批次頻率、追趕 Tick 數、略過的排程期限、更新耗時超過 50 ms 的比例，以及資料覆蓋率。TCP 連線、登入、預熱、階段切換和斷線不列入該階段的統計。舊版每個 Tick 一列的 CSV 仍可讀取。

可直接在本機啟動 `./build-load/arena_server --profile-csv server-profile.csv` 收集資料。沒有指定此參數時，Server 不會寫入計時紀錄。

### Server Game Loop

- 每隔 50 ms 排定全房間的一次遊戲模擬，排程以原本的 deadline 加上 50 ms，避免延遲逐次累加。
- 每輪最多執行 3 次固定步長的模擬（包含正常的一次），再為有變動的房間廣播最新快照。過載時若還有過期的 deadline，只捨棄排程時間債，遊戲內部 Tick 仍按實際模擬次數遞增。
- Socket 採用非阻塞 I/O，收送各自保留輪流掃描的起點。一般使用下一個 Tick 前的剩餘時間，至少給就緒的 Socket 20 ms 的處理預算；已逾時時按延遲程度增加預算，最高 75 ms。若沒有更多就緒的 Socket，立即進入模擬。先接收及分派，再利用保留的傳送時間處理同一輪產生的回覆。每個讀取輪次每條連線最多分派 16 個完整封包，剩餘資料保留待下一輪處理。
- 每個玩家的持續移動狀態可跨 Tick 使用，射擊與技能請求則只消耗一次。終局的最新快照在 FINISHED 房間狀態之前送出。

### Client Interpolation

SFML Client 使用 Server 快照的 tick 作為時間基準，保留最多 32 份快照，將繪製時間設定於估計的 Server 時間之前 100 ms（2 個 Tick）。玩家座標、遠端瞄準方向、攝影機及投射物位置會在相鄰快照間插值，SFML 仍以每秒最多 60 次更新畫面。

玩家輸入立即送往 Server，HP、冷卻、命中及勝負使用最新收到的權威狀態。本機瞄準方向即時跟隨滑鼠。沒有更新的快照時維持最後已知位置，物件消失或視野被遮蔽時立即從繪製資料移除。重賽、回大廳及斷線重連時會重設快照緩衝。

本機左鍵普攻使用 Client-side Prediction。點擊時立即顯示預測子彈，Server 透過射擊編號確認請求與有效投射物，Client 在約 80 ms 內校正預測位置。Server 拒絕冷卻中的射擊或投射物已消失時，Client 移除預測子彈。遠端投射物仍使用原本的 100 ms 插值緩衝。
