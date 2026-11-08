# Phase 0 整合驗收紀錄

2026-11-08 在 macOS（Apple Clang 17）以最新版原始碼建置。CMake 使用獨立的暫存建置目錄與已下載的 nlohmann/json 3.12.0。CTest 的 `framing_test` 通過（1/1）。整合測試在 `127.0.0.1:9000` 進行，使用測試端直接送入 TCP 封包，並以實際 `arena_client` 驗證滿房與 Server 停止的行為。

| 驗收項目 | 結果 |
|---|---|
| 雙人登入 | Alice、Bob 分別取得 ID `0`、`1`，兩端收到兩人名單 |
| 雙向轉送與 PING | 雙向 `DEV_SIGNAL` 的來源 ID 正確，`PONG` 原樣回傳 nonce |
| 房間滿員 | 實際 Client 收到 `ROOM_FULL` 並退出，既有玩家仍可收到 `PONG` |
| 離線與補位 | `LEAVE` 和直接斷線都更新名單，Carol 補進空出的 ID `1` |
| TCP 拆包 | 分次送出標頭和內文，以及一次送入多則封包，皆可解析 |
| 非法輸入 | 超長 length、無效 JSON、未知 type 各自只關閉該連線，既有玩家仍可操作 |
| 慢速收件端 | 不再讀取的 Client 在大量轉送下被移除，Alice 仍收到 `PONG` |
| Server 停止 | 實際 Client 顯示斷線並退出 |

測試期間曾在立即重啟時遇到 `bind: Address already in use`。稍後用原本設定重跑通過。

待交接驗收為從 GitHub 乾淨 clone、首次下載依賴、建置與重跑 README 的雙人流程。組員的開發環境與 Ubuntu 尚未實測。
