# 遊戲大廳、選元素與遊戲的 Server 協定

Server 啟動時沒有房間，依玩家容量設定房間上限，預設最多 6 個已登入玩家，房間支援 2～4 人 FFA 及 2v2 團隊對戰。SFML Client 登入後先進入大廳，再透過配對請求進入房間。Server 優先填入房號最小且可加入的 WAITING 房間；同一模式與人數的佇列集滿所需玩家且容量許可時建立新房間。房號由 `ROOM_STATE.payload.room_id` 回報，在同一次 Server 執行期間隨新房間遞增。房間最後一位玩家離開時移除該房間。

## 大廳與配對

連線層與房間狀態各自維護。Server 的 ClientSession 依序可處於 AwaitingHello、Lobby、Matchmaking、InRoom。登入後取得全 Server 唯一的 player_id，在回到大廳或再次配對時保留原 ID 及 TCP 連線。

```json
{"v":1,"type":"HELLO","payload":{"nickname":"Alice","mode":"LOBBY"}}
```

Server 回傳 WELCOME（player_id）及大廳狀態：

```json
{"v":1,"type":"LOBBY_STATE","payload":{"state":"IDLE","reason":"","player_count":2}}
```

| Client 訊息 | 行為 | Server 回覆 |
|---|---|---|
| MATCHMAKE | 依 mode 與 player_count 加入對應的 FIFO 配對佇列 | LOBBY_STATE（QUEUED），配對完成後 ROOM_STATE（SELECTING） |
| CANCEL_MATCHMAKE | 取消等待，若剛配對到 SELECTING 也可取消 | LOBBY_STATE（IDLE） |
| RETURN_TO_LOBBY | 離開目前房間或取消等待，保留連線 | LOBBY_STATE（IDLE） |
| PING | 確認連線，大廳與房內皆有效 | PONG |
| LEAVE | 清除排隊／房間成員資料並中斷連線 | TCP 連線關閉 |

MATCHMAKE 的 payload 可帶 `{"player_count":3,"mode":"FFA"}` 或指定 2、4 人，省略預設為 2 人 FFA。指定 `{"player_count":4,"mode":"TEAM"}` 時參加獨立的 2v2 配對佇列。其他兩種要求的 payload 為空物件。只允許大廳模式的玩家使用，重複 MATCHMAKE 不會重複入列。若沒有可用房間，配對請求會保留於佇列，等房間釋出後再次配對。大廳中送 SELECT_ELEMENTS、REMATCH 等房間操作會收到 NOT_IN_ROOM。容量已滿的大廳登入會收到 SERVER_FULL，送出錯誤後關閉連線。

選元素時房內有人離開，留下的大廳模式玩家回到 IDLE（reason 為 OPPONENT_LEFT），可自行重新配對。3～4 人混戰中離開的玩家視為淘汰，其餘玩家繼續對戰，最後存活者獲勝。兩人房中斷線會收到 FINISHED（combat_ended 為 false）。遊戲輸入於離開房間時清空。

原有 HELLO 只帶 nickname 或指定 mode 為 AUTO 時，仍直接分房並回 WELCOME、ROOM_STATE，容量不足回 ROOM_FULL。這讓舊終端 Client 與原始壓力測試保持相容。

各房滿員後進入 SELECTING，所有玩家確認後初始化角色並切換 PLAYING。ROOM_STATE 的 player_count 代表房間預定人數，mode 為 FFA 或 TEAM。每位玩家 HP 歸零後不能移動、攻擊或施法；進行中的投射物和區域技能依原訂壽命運作。FFA 最後一名存活者為勝方，無人存活則平手。2v2 模式的玩家依房間位置交錯分為 team 0（藍隊）與 team 1（金隊），同隊不受彼此的射擊與敵對技能影響。最後有存活成員的一隊獲勝，winner_team 回傳勝隊編號，平手為 null。TEAM 的 winner_id 為 null，FFA 沿用 winner_id。ROOM_STATE 與 GAME_SNAPSHOT 內的玩家 team 欄位為 0 或 1，FFA 為 -1。重賽須原房所有成員仍在房內並確認。Server 在 PLAYING 時處理移動，並將座標快照送給該房的玩家。

## 斷線重連

支援自動重連的 Client 登入時在 HELLO 加上 `"reconnect":true`。WELCOME 隨之提供隨機的 resume_token 與 reconnect_grace_ms（20000）。此憑證由 Server 核發，存在目前遊戲程式的記憶體中。

- GUI 每 1 秒發送 PING，5 秒收不到 PONG 時主動重連。Server 偵測到 TCP 斷線或啟用重連的 Client 超過 6 秒未送出有效訊息時，保留會話 20 秒並清空舊連線的收送緩衝及未執行輸入。
- 離線玩家留在原房間，ROOM_STATE 的 players 元素增加 connected 欄位。其餘玩家繼續遊戲。離線角色不接受新輸入，已經施放的技能依遊戲規則持續。
- 大廳排隊期間意外斷線會取消排隊；在重連期限內恢復時返回大廳。
- Client 以新的 TCP 連線送出 HELLO，payload 只帶原有的 resume_token：

```json
{"v":1,"type":"HELLO","payload":{"resume_token":"Server核發的憑證"}}
```

Server 驗證憑證與期限後，回傳相同 player_id 的 WELCOME 及最新 ROOM_STATE（或 LOBBY_STATE），對局中接著傳送完整快照。新的連線會取代仍未確認斷線的舊連線。無效或逾期憑證回傳 RESUME_REJECTED 並關閉新連線。

主動 LEAVE 或超過寬限期後移除原會話及憑證。選角中逾期離開依原有退房規則處理；雙人對局逾期斷線依原本終止規則處理，FFA 與 2v2 則將其角色視為淘汰。

## 與 Client 組員確認

以下為已實作的對接格式；TODO：與 Client 組員確認後同步介面。

- 元素是大寫字串 FIRE、WATER、EARTH、WIND；NONE 僅用於 Server 回報尚未選擇。
- first、second 有順序，預計對應 Q、E；組合技能預計對應 R。
- 暫定雙方可以看到彼此尚未確認的選擇。
- 確認後鎖定，沒有取消確認功能；雙方確認後立即 PLAYING，沒有倒數。
- SELECTING 中有人離開，房間成員與選擇會重設。大廳模式的剩餘玩家收到 IDLE；自動分房模式的剩餘玩家保留在 WAITING。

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

最後一位玩家確認後，廣播 state 為 PLAYING 且所有 confirmed 都為 true。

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
- 開局資料透過 ROOM_STATE 傳送。PLAYING 時，Server 以 50 ms 固定步長模擬。座標、瞄準、投射物、蒸氣、火浪、隕石、飛砂牆、岩刺、HP 或技能冷卻變動時在該房廣播 GAME_SNAPSHOT。延遲時每輪最多執行 3 個 Tick（包含正常的一次），合併為一次最新快照；因此相鄰快照的 tick 可能相差多於 1。若仍超時則略過過期排程期限，遊戲內 tick 僅依實際模擬步數遞增。
- GAME_SNAPSHOT 的 payload 含 tick 與 players；每位玩家含 id、座標 x、y、HP、單位瞄準向量 aim 和技能冷卻 cooldowns。projectiles 含各投射物的 id、座標、kind 和 element。id 是同一場對局中不重複的投射物編號，可跨快照識別同一投射物，供 Client Interpolation 使用。左鍵投射物為 BASIC／NONE。風刃為 WIND_BLADE／WIND，附 `aim` 和 `radius`。蒸氣的投射物為 COMBO，`element` 和 `second_element` 對應已確認的兩格。
- `INPUT` 保留整數方向 `dx`、`dy`，可附上 `"aim":{"x":0,"y":1}`。Server 將有限且非零的向量正規化，省略時保留原方向。
- 左鍵送出一次 `FIRE`，payload 為 `{"aim":{"x":1,"y":0}}`。 SFML Client 可附上遞增的正整數 shot_id，供本機子彈預測與權威快照對應。GAME_SNAPSHOT 的玩家 processed_shot_id 回報 Server 已處理的最高射擊編號（包含冷卻中或同 tick 多餘的請求）；有效的普攻投射物附 owner_id、shot_id 與 aim。Client 收到回覆後校正本機預測，傷害與碰撞仍由 Server 判定。Server 以相同規則驗證方向，每位玩家每 tick 最多處理一次射擊，每 5 tick 可發射一次。冷卻中的請求直接捨棄。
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
  所有人離開後回收房間及 Game，釋放房間容量。
- 正常結束且兩人仍在房內時，Client 可按 Enter 送 `REMATCH`，payload 為 `{}`。Server 透過 `ROOM_STATE.rematch_available` 回報能否再戰，`players[].rematch_ready` 表示是否已同意。
- 雙方同意後回到 SELECTING，保留房號與玩家 ID，清除上一場對局、選角與操作輸入。重新選角並確認後，血量、冷卻和位置由新的 Game 初始化。
