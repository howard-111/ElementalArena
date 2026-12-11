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
- 開局資料透過 ROOM_STATE 傳送。PLAYING 時，Server 每 50 ms 更新一次，座標、瞄準、投射物、蒸氣、火浪、隕石、飛砂牆、岩刺、HP 或技能冷卻變動時在該房廣播 GAME_SNAPSHOT。
- GAME_SNAPSHOT 的 payload 含 tick 與 players；每位玩家含 id、座標 x、y、HP、單位瞄準向量 aim 和技能冷卻 cooldowns。projectiles 含各投射物的座標、kind 和 element。左鍵投射物為 BASIC／NONE。風刃為 WIND_BLADE／WIND，附 `aim` 和 `radius`。蒸氣的投射物為 COMBO，`element` 和 `second_element` 對應已確認的兩格。
- `INPUT` 保留整數方向 `dx`、`dy`，可附上 `"aim":{"x":0,"y":1}`。Server 將有限且非零的向量正規化，省略時保留原方向。
- 左鍵送出一次 `FIRE`，payload 為 `{"aim":{"x":1,"y":0}}`。Server 以相同規則驗證方向，每位玩家每 tick 最多處理一次射擊，每 5 tick 可發射一次。冷卻中的請求直接捨棄。
- 基礎投射物每 tick 前進 60 單位，命中扣 20 HP。投射物依飛行線段和玩家圓形碰撞箱判定，命中或越界後移除。
- Q 使用第一個元素，E 使用第二個，R 使用兩種元素。Client 送 `CAST_SKILL`，例如 `{"slot":"Q","aim":{"x":1,"y":0}}`。Server 依已確認的順序決定元素，各格每 tick 最多接受一次請求，冷卻中會捨棄。
- 風的 Q 或 E 射出風刃，每 tick 前進 65 單位，碰撞半徑 15，命中扣 30 HP。風刃沿用投射物的飛行判定與沙牆的單向阻擋，冷卻 2 秒。
- 火的 Q 或 E 從角色前方噴火 1.2 秒，範圍 155 單位、扇形角度 56°。火焰隨角色移動並跟著瞄準方向轉動，每 0.2 秒判定一次，每次命中扣 6 HP。噴火結束後冷卻 3 秒。快照中施放者的 `flame` 含方向 `aim`、距離 `range`、半角 `half_angle` 和施放後經過的 tick 數 `age`。
- 水的 Q 或 E 立即替自己回復最多 25 HP，冷卻 8 秒。滿血時保留技能。治癒時快照在施放者資料附 `heal_effect`，數值由 1 逐步降至 0，供 Client 繪製水波。
- 火＋水或水＋火的 R 是蒸氣。投射物命中、碰到場地邊界或飛行 480 單位後生成蒸氣，半徑 180、持續 80 tick（約 4 秒）。蒸氣不扣血，只有進入範圍的對手會被遮蔽視野。
- 快照的 `steam_clouds` 提供每朵蒸氣的 `x`、`y`、`radius`；`vision_obscured` 是該收件玩家的視野狀態。遮蔽時快照只提供自己的角色資料，暫停提供投射物、火浪、隕石區域、飛砂牆及岩刺。離開範圍或蒸氣消散後恢復。
- 火＋風或風＋火的 R 朝瞄準方向推出 90° 弧形火浪，從施放位置每 tick 向外推進 45 單位，最遠 360。火浪寬 48 單位，每道命中同一位對手最多一次，造成 55 HP 傷害，冷卻沿用 R 的 40 tick。
- 快照的 `fire_waves` 提供起點 `x`、`y`、方向 `aim`、當前外半徑 `radius`、半角 `half_angle`（弧度）和厚度 `thickness`。
- 火＋土或土＋火的 R 叫下五顆隕石。每次從六個格子隨機取五格，在格內隨機落下。半徑約 121.1，五個圓不重疊且都在場內，合計占場地約 1/4。
- 落點預警 20 tick（約 1 秒），落下後灼燒 80 tick（約 4 秒）。施放者不受自己的灼燒影響。對手的圓心連續留在有效灼燒區內 20 tick 扣 5 HP，離開即重計。落地時擴張紅圈抵達外圈，已在區內的對手立即受到第一筆 5 HP 傷害，接著每秒扣血；同一 tick 的區域傷害不疊加。
- 快照的 `meteor_zones` 提供每個區域的 `x`、`y`、`radius`、`impact_in`（距落下的 tick 數）和 `burn_age`（落下後經過的 tick 數）。
- 水＋風或風＋水的 R 啟動衝浪 60 tick（約 3 秒）。角色以滑鼠瞄準方向移動，每 tick 前進 25 單位，期間忽略 WASD，仍可使用左鍵、Q 和 E。相撞時扣對手 30 HP，每次施放最多命中一次，角色仍受場地邊界限制。停止後開始 R 的 40 tick 冷卻。
- 角色的 `surfing` 表示是否正在衝浪，Client 用該角色的 `aim` 繪製前方水膜和尾流。
- 水＋土或土＋水的 R 在全場施加泥沼。對手不論位置都緩速 100 tick（約 5 秒），走路或衝浪速度降為原本的 50%。施放者免疫自己的泥沼，泥沼不造成傷害。泥沼結束後還須等 40 tick（約 2 秒）才能重施。
- 角色的 `mud_slow_ticks` 是剩餘的緩速 tick 數。Client 顯示受緩速提示與倒數。
- 土＋風或風＋土的 R 會在瞄準方向前方約 100 單位放出飛砂牆。牆面朝向瞄準方向，曲率半徑 180、弧角 120°、厚 18，弧長約 377，靠邊時位置會調整到場內。牆持續 60 tick（約 3 秒），消失後再等 40 tick（約 2 秒）可重施。
- 飛砂牆從兩側擋住雙方角色，包含一般移動、衝浪和擊退。角色可從牆兩端繞過。左鍵、Q、E 投射物從弧內往外可穿過；從弧外撞上正面會移除。牆的朝向在施放時固定，與投射物的玩家身分無關。快照的 `sand_walls` 提供弧面中點 `x`、`y`、正面方向 `normal`、弦長 `width`、`thickness`、`radius` 與半角 `half_angle`（弧度）。
- 土的 Q 或 E 沿 `CAST_SKILL` 的 `aim` 方向，從施放當下的角色位置依序冒出最多 6 段岩刺，間距 44 單位，最遠一段距起點 220 單位。場外的段落不生成，靠邊的特效會在場地邊界截斷。
- `earth_spikes` 快照提供目前可見段落的 `x`、`y`、`radius` 和 `impact_in`。每段預警 4 tick（約 0.2 秒），相鄰段落相隔 2 tick（約 0.1 秒）冒出，每段的判定半徑為 36 單位。同一次施放最多命中對手一次，造成 25 HP 傷害並推開 45 單位。推移受場地邊界限制，冷卻約 2 秒。
- HP 歸零時切到 FINISHED，ROOM_STATE.game 的 combat_ended 為 true，winner_id 是勝方 ID。雙方同 tick 歸零時為平手，winner_id 為 null。PLAYING 中離開也會切到 FINISHED，此時 combat_ended 為 false。
  PLAYING／FINISHED 的房間會被跳過，新玩家仍可加入其他有空位的 WAITING 房間。
  所有人離開後清空 Game，回 WAITING。
- 正常結束且兩人仍在房內時，Client 可按 Enter 送 `REMATCH`，payload 為 `{}`。Server 透過 `ROOM_STATE.rematch_available` 回報能否再戰，`players[].rematch_ready` 表示是否已同意。
- 雙方同意後回到 SELECTING，保留房號與玩家 ID，清除上一場對局、選角與操作輸入。重新選角並確認後，血量、冷卻和位置由新的 Game 初始化。
