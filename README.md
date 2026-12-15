# RetroDOS (CHT)

繁體中文 DOS 遊戲選單與啟動前端：偵測你自己放好的遊戲目錄，
左側清單、右側封面與介紹，F1 說明、F2 逐款設定、F3 語言、
F5 重新掃描，也可直接啟動（例如 `RetroDOS -PAL`）。

> 本 repo 只放程式碼與文件，不含任何遊戲、BIOS、ROM、封面或
> 執行檔。所有遊戲檔案請自備合法取得的副本，放進 `GAME\<代號>\`
> （例如 `GAME\PAL\`），放好按 F5 重新掃描。

## 目前功能

- **選單**：只列出偵測到的遊戲；打字搜尋中文名或代號、
  PgUp/PgDn 翻頁；標「暫停」的遊戲目前不能玩，
  「缺媒體」表示尚未放入檔案。
- **F2 逐款設定**：音樂來源、MIDI 輸出／輸入裝置、OPL 音色、
  濾鏡、手把、滑鼠、金手指等，存 `RetroDOS.ini`，
  不修改原始遊戲檔案。天使帝國 1/2 滑鼠預設開啟，
  可在 F2 逐款關閉。
- **畫面**：嚴格 4:3（預設 1280×960），Alt+Enter 全螢幕，
  遊戲中 F11 切換濾鏡（Original / xBRZ / hqx / Super Eagle /
  CRT / ScaleFX）。
- **金手指**：CAPS LOCK 無敵＋MP 回滿、F12 資源／金錢全滿
  （支援的遊戲才有效），可在 F2 逐款開關。
- **手把與滑鼠**：XInput 手把依各遊戲原版操作語意映射；
  滑鼠依遊戲類型使用原版 INT 33h 或增強控制。
- **存檔**：統一在 `saves\<代號>\`，與遊戲目錄分離。

## 仙劍奇俠傳（SDLPAL 外部引擎）

《仙劍奇俠傳》預設以 SDLPAL 引擎啟動（外部程式
`engines\sdlpal.exe`，玩家自備合法遊戲檔案放 `GAME\PAL\`，
存檔在 `saves\PAL\`）。F2 可選 MIDI 輸出裝置與 MIDI 模式
（GS 預設／GM／MT-32 實驗），把原版 MIDI 送到外接音源
（例如 Roland SC-8850）；手把 A 確認、B 選單、
RT 無敵＋MP 回滿、LT 金錢全滿，CAPS LOCK／F12 同樣有效。
F2 也可切回 RetroDOS 自己的 pal1 引擎，兩邊存檔不互通。

SDLPAL 本體不在本 repo 內：`docs-sdlpal/` 放的是套用在
SDLPAL 上游（commit `df63844`）的三個 RetroDOS 整合 patch
（`retrodos-sdlpal.patch`：嚴格 4:3 與 F11 濾鏡／CAPS・F12
金手指／依名稱選 MIDI 裝置、Xbox 手把語意映射與 RT/LT
金手指、WinMM SysEx GS reset 修正與 GS/GM/MT-32 模式），
以及 SDLPAL 的 GPL-3.0 `LICENSE` 與 `AUTHORS.md`。
感謝 Wei Mingzhi 與 SDLPAL 團隊多年維護，讓仙劍活到今天；
本專案的 F2 設定、音樂 fallback、存檔分離等經驗層也深受
SDLPAL 啟發。SDLPAL 為 GPL-3.0，整合 patch 同以 GPL-3.0
提供；RetroDOS 前端本身為 MIT（見 `LICENSE`）。

## 支援遊戲

選單目前涵蓋：大富翁2、軒轅劍外傳 楓之舞、軒轅劍貳、妖魔道、
魔道子、邪神大地（暫停）、失落的封印、光明戰史（暫停）、
魔神戰記1/2、雷射坦克、爆笑出擊、幻象雷電、美少女夢工場（暫停）、
美少女夢工場2（暫停）、天使帝國、天使帝國2、坦克大決戰、炎龍騎士團、
炎龍騎士團2、仙劍奇俠傳、魔法世紀、魔法世紀2、
聊齋誌異之幽谷傳奇、四川省3 天府之國、魔武王、RS-2、
魔法公主大冒險、拂曉攻擊、三國志武將爭霸2、
大航海時代、大航海時代2（台版 DOS，FM 音樂，
原版密碼畫面照常輸入）、三國志3、三國志4威力加強版、
倚天屠龍記。各款狀態以選單與 F1 說明為準。

## 目錄擺放

```
RetroDOS.exe            前端（自行建置或取得）
GAME\<代號>\            你的遊戲檔案（目錄名即代號）
Info\<代號>.jpg/.ini    封面與介紹（自備）
engines\                各遊戲引擎（自行建置；含 sdlpal.exe）
saves\<代號>\           統一存檔
```

## 原始碼

- `src/RetroDOS.cpp`：選單前端（偵測、F1/F2/F3、設定、啟動、
  SDLPAL 外部引擎整合）。
- `gamedb/`：遊戲資料庫 schema、資料與驗證／產生工具。
- `docs/`：各次更新的技術筆記（含天使滑鼠與 PSP 終止處理）。
- `docs-sdlpal/`：SDLPAL 整合 patch、GPL-3.0 LICENSE、AUTHORS。

各遊戲引擎 runtime 原始碼不在本 repo 範圍內。

## 致謝

這是許多前人成果的組合，不是單一作者的功勞：SDLPAL 團隊、
karmasugar（rusty-bin，MIT）、otya128（otvdm）、SDL 團隊等。
維護能力有限，歡迎使用者互相幫忙、回饋修正。
各遊戲為原廠著作，權利歸原權利人；本專案為非商業保存研究，
與原廠無關聯、無背書。

## 授權

RetroDOS 前端程式碼 MIT（見 `LICENSE`）。
`docs-sdlpal/` 內的 patch 與 SDLPAL 文件為 GPL-3.0
（見 `docs-sdlpal/LICENSE`）。
