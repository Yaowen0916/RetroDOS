# RetroDOS (CHT)

繁體中文 DOS 遊戲原生重編譯選單——單一入口：偵測你可支援的遊戲目錄，左側清單、右側封面與介紹，**F1 說明、F2 逐款設定**，也可直接啟動 `RetroDOS -PAL`。

> **本專案是轉換／啟動工具，不含任何遊戲資產、ROM 或封面圖檔。** 所有遊戲檔案請自備合法取得的副本，放進 `GAME\<代號>\`。

## ★ 最大賣點：仙劍奇俠傳 MIDI 已開啟

《仙劍奇俠傳》原版 DOS 檔案裡其實藏著完整的 MIDI 資源（`MIDI.MKF`）與 MPU-401 驅動（`MPU401.DRV`），只是當年多數人只聽過 RIX／OPL FM。RetroDOS 把它喚醒了：

1. 遊戲放 `GAME\PAL\`；
2. 選單選仙劍奇俠傳，按 **F2**，音樂來源選 **MIDI 外接音源**；
3. F2 的 MIDI 輸出裝置選你的硬體音源（例如 **Roland SC-8850**，USB MIDI 連接）；
4. 啟動遊戲——原版 MIDI OUT 經 MPU-401 轉發到外接音源輸出。

2026-12-13 已由USB MIDI搭配 SC-8850 實機確認聽到。對話停頓時的掛音與 tempo 平滑（MIDI scheduler）的缺點未處理。

同樣支援 MIDI 外接音源的還有坦克大決戰、美少女夢工場2（GM／MT-32）等；F2 選好音樂來源與裝置即可，缺裝置會自動降級 OPL，不改原始遊戲檔案（設定以 overlay 合成）。但遊戲細節未能校正

## 功能

- **選單**：只顯示偵測到的遊戲；打字搜尋（英文代號或中文名）、PgUp/PgDn／滑鼠滾輪翻頁、Home/End；未偵測到的遊戲在搜尋時以灰字提示放置位置。
- **F1 說明**：操作、金手指、濾鏡、目錄擺放、支援清單（暫停款標註「暫停」）。
- **F2 逐款設定（一頁式）**：音樂來源（自動／OPL FM／MIDI 外接／Sound Blaster，缺裝置自動降級）、MIDI 輸出裝置、OPL 音色、濾鏡、手把、金手指、**滑鼠（全部遊戲預設開啟，可逐款關閉）**、原版 SETUP 入口；設定存 `RetroDOS.ini`，不修改原始遊戲檔案。
- **畫面**：預設 4:3（1280×960），速度校準為原版正確速度。
- **存檔**：統一在 `saves\<代號>\`，與遊戲目錄分離。

## 濾鏡

遊戲中按 **F10**（或手把 **RB**）循環切換，F2 也可設定起始濾鏡：

`Original → xBRZ → hqx → Super Eagle → CRT → ScaleFX`

GPU shader 渲染，CPU fallback。像素原味到平滑放大任選。

## 金手指

藏在手把扳機與鍵盤上，F2 可逐款開關：

- **RT／CAPS LOCK**：無敵（HP/MP 回滿，逐款實作程度見下表備註）。
- **LT／F8**：資源全滿（金錢全滿、經驗恰升一級）。
- 部分遊戲改用原版內建秘籍自動化（例如天使帝國一鍵清關、美少女夢工場神秘商店）。
- 尚未定位金手指的遊戲誠實顯示 no-op，不假裝有效。

## 手把

XInput 手把，逐款先查原版手冊／攻略的鍵盤定義，再掃描驗證定案映射（不用猜的）：Esc 多半是選單鍵而非取消；確認鍵放 Y 手感較好；Select=Esc、RB=濾鏡、RT/LT=金手指。滑鼠預設開啟：點地圖移動（像世紀帝國），不是滑鼠當方向鍵。

## 支援遊戲（21 款）

| 代號 | 遊戲 | 狀態 |
|---|---|---|
| RICH2 | 大富翁2 | 可玩 |
| SWDA | 軒轅劍外傳 楓之舞 | 可玩 |
| SWD2 | 軒轅劍貳 | 可玩（可通關） |
| YMD | 妖魔道 | 可玩 |
| PEVIL | 魔道子 | 可玩（動畫音樂完整） |
| EVILAND | 邪神大地 | 暫停 |
| DOR | 失落的封印 | 可玩 |
| DFORCE | 光明戰史 | 暫停 |
| MG1 | 魔神戰記1 | 可玩 |
| MG2 | 魔神戰記2 | 可玩（金手指未定位） |
| DIF | 雷射坦克 | 可玩 |
| AIR | 爆笑出擊 | 可玩 |
| DIF2 | 幻象雷電 | 可玩（Alt 射擊，標題 Enter 兩次開始） |
| PM2 | 美少女夢工場2 | 暫停 |
| PM | 美少女夢工場 | 暫停 |
| ANGEL | 天使帝國 | 暫停 |
| BATTLEEU | 坦克大決戰 | 暫停（MIDI 佳） |
| FD | 炎龍騎士團 | 可玩 |
| PAL | 仙劍奇俠傳 | 可玩（★ MIDI 已開啟） |
| MAGIC | 魔法世紀 | 可玩 |
| MAGIC2 | 魔法世紀2 | 可玩 |

「暫停」= 保留在選單、暫停開發，不刪除。曾用波斯王子2驗證 RetroDOS 的 MIDI 支援（SC-8850 與 Windows 輸出皆正常），紀錄保留於此。

## 目錄擺放

```
RetroDOS.exe  SDL3.dll  RetroDOS.ini（產生）  README.md
GAME\<代號>\     你的遊戲檔案（目錄名即代號，如 GAME\PAL\）
Info\<代號>.jpg  封面（自備）、Info\<代號>.ini 介紹
engines\         各遊戲引擎 exe（build.bat 產生）
saves\<代號>\    統一存檔
```

根目錄保持收斂；不要把更新包解壓進 `GAME\`（同名引擎 exe 會覆蓋 DOS 主程式，前端有 PE 影子偵測防呆）。

## 給想修改的人（本專案的主要目的）

這個專案公開出來，主要是讓其他高手拿去改、拿去接手，不必從零開始：

- **架構分層清楚**：`src/RetroDOS.cpp` 是選單前端（偵測、F1/F2、設定、啟動）；`engines-src/<遊戲>/runtime/` 是每款遊戲的原生重編譯 runtime（cpu/interp/dos/machine/sound/filters 分檔），一款一個資料夾，互不干擾，想改哪款就進哪款。
- **新增一款遊戲**：複製任一 `engines-src/` 資料夾改名，調整 `main.c` 的入口程式與環境變數前綴、`machine.c` 的畫面／輸入映射，在前端 `g_games` 表加一行（代號、中文名、偵測檔、引擎名），`build.bat` 加一行編譯即可。
- **共用經驗都在 runtime 裡**：DOS 服務、EMS/XMS、VGA planar／chain-4、OPL 合成、MPU-401 MIDI 轉發與 scheduler、手把語意映射、金手指、六種濾鏡、pacing 校準——這些是多款遊戲一路踩坑累積的，歡迎直接沿用或改進。
- **設定介面固定**：前端以環境變數（`<代號>_FILTER`、`<代號>_GOD`、`RETRODOS_MIDI_DEVICE`、`RETRODOS_MOUSE` 等）把 F2 設定傳給引擎，新引擎照這個介面接就自動有 F2。
- **授權寬鬆**：MIT，改完可以自由分享；若有大德修好了暫停款（邪神大地、光明戰史、美少女夢工場、天使帝國、坦克大決戰）或新增了遊戲，歡迎回饋。請維持原則：不含遊戲資產、使用者自備合法副本、致謝前人。

## 建置

需要 [zig](https://ziglang.org/) 與 SDL3 Windows 開發包（`SDL3-3.2.10/x86_64-w64-mingw32`，放專案旁或改 `build.bat` 內的 `SDL3DIR`）：

```
build.bat
```

產生 `RetroDOS.exe` 與 `engines\*.exe`。前端原始碼 `src/RetroDOS.cpp`；各遊戲引擎原始碼在 `engines-src\<遊戲>\runtime\`（原生重編譯 runtime，執行時讀你自備的遊戲檔案）。

## 致謝前人

- **SDLPAL 團隊（Wei Mingzhi 等）**——F2 一頁式設定、音樂來源 fallback、資源簽章偵測、語意輸入、存檔分離等經驗層概念借鑑自 SDLPAL 十年來的成果；未複製其 GPL 程式碼，謝謝你們讓仙劍活到今天。
- **karmasugar**（rusty-bin，MIT）——原生重編譯的起點。
- **otya128**（otvdm）——MIDI 裝置選擇的啟發。
- **MANA**——32X 重編譯先行者，分享模式的榜樣。
- SDL 團隊（SDL3，zlib）、stb_truetype（public domain/MIT）。

各遊戲為原廠著作，權利歸原權利人；本專案為非商業保存研究，與原廠無關聯、無背書。

## 授權

本專案程式碼 MIT（見 `LICENSE`）。第三方：SDL3 zlib、stb_truetype public domain/MIT。
