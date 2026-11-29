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
  "arena": {"width": 1280.0, "height": 720.0, "player_radius": 15.0, "projectile_radius": 4.0, "fireball_radius": 8.0},
  "players": [
    {"id": 12, "position": {"x": 320.0, "y": 360.0}, "aim": {"x": 1.0, "y": 0.0}, "hp": 100, "max_hp": 100, "first": "FIRE", "second": "WIND", "cooldowns": {"q": 0.0, "e": 0.0, "r": 0.0}},
    {"id": 35, "position": {"x": 960.0, "y": 360.0}, "aim": {"x": -1.0, "y": 0.0}, "hp": 100, "max_hp": 100, "first": "WATER", "second": "EARTH", "cooldowns": {"q": 0.0, "e": 0.0, "r": 0.0}}
  ]
}
```

- 世界座標原點在左上，x 向右、y 向下；Client 自行縮放至視窗，不直接當作螢幕像素。
- 出生點按房間位置順序分左右，玩家 ID 不必為 0／1。
- 角色使用圓形碰撞箱，`position` 是圓心，半徑由 `arena.player_radius` 提供。Server 將圓心限制在距四面牆至少一個半徑的位置。SFML Client 可按 F3 顯示輪廓。
- aim 是單位方向向量。HP、場地大小與出生點都是展示用暫定值。
- first／second 保留選擇順序；冷卻秒數 Q/E/R 初始為 0，Q、E、R 各自更新。
- 開局資料透過 ROOM_STATE 傳送。PLAYING 時，Server 每 50 ms 更新一次，座標、瞄準、投射物、HP 或技能冷卻變動時在該房廣播 GAME_SNAPSHOT。
- GAME_SNAPSHOT 的 payload 含 tick 與 players；每位玩家含 id、座標 x、y、HP、單位瞄準向量 aim 和技能冷卻 cooldowns。projectiles 含各投射物的座標、kind 和 element。左鍵為 BASIC／NONE，火為 FIREBALL／FIRE，其他三種元素為 ELEMENTAL 並帶各自的元素名稱。R 的 kind 為 COMBO，element 和 second_element 對應已確認的兩格。
- `INPUT` 保留整數方向 `dx`、`dy`，可附上 `"aim":{"x":0,"y":1}`。Server 將有限且非零的向量正規化，省略時保留原方向。
- 左鍵送出一次 `FIRE`，payload 為 `{"aim":{"x":1,"y":0}}`。Server 以相同規則驗證方向，每位玩家每 tick 最多處理一次射擊，每 5 tick 可發射一次。冷卻中的請求直接捨棄。
- 基礎投射物每 tick 前進 60 單位，命中扣 20 HP。投射物依飛行線段和玩家圓形碰撞箱判定，命中或越界後移除。
- Q 使用第一個元素，E 使用第二個，R 使用兩種元素。Client 送 `CAST_SKILL`，例如 `{"slot":"Q","aim":{"x":1,"y":0}}`。Server 依已確認的順序決定元素，各格每 tick 最多接受一次請求，冷卻中會捨棄。
- 四種元素暫用相同投射物數值。半徑 8（開局沿用 `fireball_radius` 欄位），每 tick 前進 40 單位，命中扣 35 HP。Q、E、R 暫時採用相同數值並各有 40 tick（約 2 秒）冷卻，左鍵攻擊獨立計算。
- HP 歸零時切到 FINISHED，ROOM_STATE.game 的 combat_ended 為 true，winner_id 是勝方 ID。雙方同 tick 歸零時為平手，winner_id 為 null。PLAYING 中離開也會切到 FINISHED，此時 combat_ended 為 false。
  PLAYING／FINISHED 的房間會被跳過，新玩家仍可加入其他有空位的 WAITING 房間。
  所有人離開後清空 Game，回 WAITING。
- 正常結束且兩人仍在房內時，Client 可按 Enter 送 `REMATCH`，payload 為 `{}`。Server 透過 `ROOM_STATE.rematch_available` 回報能否再戰，`players[].rematch_ready` 表示是否已同意。
- 雙方同意後回到 SELECTING，保留房號與玩家 ID，清除上一場對局、選角與操作輸入。重新選角並確認後，血量、冷卻和位置由新的 Game 初始化。
