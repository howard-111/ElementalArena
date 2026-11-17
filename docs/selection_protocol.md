# 選元素階段的 Server 協定

Server 啟動時依玩家容量建立雙人房，目前預設有 3 間房。Client 登入時只需送暱稱，例如 `./build/arena_gui Alice`。Server 從房號最小的房間開始，將玩家加入第一間有空位且處於 WAITING 的房間。房號由 `ROOM_STATE.payload.room_id` 回報。所有房間都無法加入時，Server 回 `ROOM_FULL` 並關閉新連線。

各房兩位玩家到齊後進入 SELECTING，雙方確認後初始化角色並切換 PLAYING。Server 在 PLAYING 時處理移動，並將座標快照送給該房的玩家。

## 與 Client 組員確認

以下為已實作的對接格式；TODO：與 Client 組員確認後同步介面。

- 元素是大寫字串 FIRE、WATER、EARTH、WIND；NONE 僅用於 Server 回報尚未選擇。
- first、second 有順序，預計對應 Q、E；組合技能預計對應 R。
- 暫定雙方可以看到彼此尚未確認的選擇。
- 確認後鎖定，沒有取消確認功能；雙方確認後立即 PLAYING，沒有倒數。
- SELECTING 中有人離開，刪除他的資料、重設留下玩家的選擇並回到 WAITING。

## Client → Server

所有 JSON 都沿用 4-byte big-endian 長度前綴。

```json
{"v":1,"type":"SELECT_ELEMENTS","payload":{"first":"FIRE","second":"WIND"}}
```

```json
{"v":1,"type":"CONFIRM_SELECTION","payload":{}}
```

只允許上述 payload 欄位。玩家 ID 由 Server 根據連線判定，不能傳 player_id 替其他人操作。

## Server → Client

成功時不另發 ACK，向同房雙方廣播完整 ROOM_STATE：

```json
{"v":1,"type":"ROOM_STATE","payload":{"room_id":1,"state":"SELECTING","players":[{"id":12,"nickname":"Alice","first":"FIRE","second":"WIND","confirmed":true},{"id":35,"nickname":"Bob","first":"NONE","second":"NONE","confirmed":false}]}}
```

第二位玩家確認後，廣播 state 為 PLAYING 且雙方 confirmed 都為 true。

操作失敗只向發送者回 ERROR，保留原狀態與連線，允許修正後再試：

| code | 意義 |
|---|---|
| NOT_IN_ROOM | 玩家不屬於該房間 |
| INVALID_STATE | 房間不在 SELECTING |
| INVALID_PAYLOAD | 缺少／多出欄位，或確認 payload 非空 |
| INVALID_ELEMENTS | 元素型別、名稱錯誤或選了相同元素 |
| SELECTION_LOCKED | 選擇已確認或資料不可用 |
| CONFIRM_REJECTED | 尚未選好兩個元素，或已確認 |

沿用原有策略：未登入就操作、無效 JSON、錯誤外層格式／版本等協定錯誤會關閉連線。

## 驗證

`ctest --test-dir build --output-on-failure` 包含 selection_test，測試 framing → 協定解析 → 選擇處理與房間狀態。
這不是實際 socket 端對端測試。終端 Client 目前仍只有 signal、ping、quit，選擇指令／GUI 需由 Client 端接上。

## 遊戲初始化（暫定，需與 Client 組員確認）

ROOM_STATE 增加 game 欄位。WAITING／SELECTING 時為 null，初始化後為：

```json
{
  "tick": 0,
  "arena": {"width": 1280.0, "height": 720.0},
  "players": [
    {"id": 12, "position": {"x": 320.0, "y": 360.0}, "aim": {"x": 1.0, "y": 0.0}, "hp": 100, "max_hp": 100, "first": "FIRE", "second": "WIND", "cooldowns": {"q": 0.0, "e": 0.0, "r": 0.0}},
    {"id": 35, "position": {"x": 960.0, "y": 360.0}, "aim": {"x": -1.0, "y": 0.0}, "hp": 100, "max_hp": 100, "first": "WATER", "second": "EARTH", "cooldowns": {"q": 0.0, "e": 0.0, "r": 0.0}}
  ]
}
```

- 世界座標原點在左上，x 向右、y 向下；Client 自行縮放至視窗，不直接當作螢幕像素。
- 出生點按房間位置順序分左右，玩家 ID 不必為 0／1。
- aim 是單位方向向量。HP、場地大小與出生點都是展示用暫定值。
- first／second 保留選擇順序；冷卻秒數 Q/E/R 初始為 0，技能效果尚未實作。
- 開局資料透過 ROOM_STATE 傳送。PLAYING 時，Server 每 50 ms 更新一次，座標變動時在該房廣播 GAME_SNAPSHOT。
- GAME_SNAPSHOT 的 payload 含 tick 與 players；每位玩家的座標欄位為 id、x、y。
- 為避免錯誤補位，PLAYING 中離開暫切 FINISHED，不判勝負；保留該場初始資料。
  PLAYING／FINISHED 的房間會被跳過，新玩家仍可加入其他有空位的 WAITING 房間。
  所有人離開後清空 Game，回 WAITING，下一場重新初始化。重賽規則待定。
