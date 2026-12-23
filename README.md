# RetroDOS (CHT)

RetroDOS 本身是啟動平台（launcher），不是 recomp。平台裡每一款遊戲
走的路線不同，名稱照實標示，不混稱：

- **PC-98：真 recomp。** 以 rusty-bin lift 加硬體 HLE 原生執行，
  映像匯入時解出實際檔案，不掛磁碟機、不用換片，磁碟檢查與載入等待
  直接移除，玩法與邏輯保持原版。字型 ROM（FONT.ROM）請自備，
  BIOS 功能由 HLE 提供，不需要原版 BIOS 檔。
- **DOS：多數為 DOSBox 攔截 simulation。** 原版程式在 DOSBox 裡跑，
  殼層負責啟動、控制映射、MIDI 轉送（FM 預設，指定裝置才送 MIDI，
  MT-32 用自備 ROM）、濾鏡與速度修正。這條路線省時間成本、穩定，
  但改不到遊戲內部邏輯，不稱為 recomp。少數特殊遊戲走真 lift
  （例如 Falcon、Lotus III，另有獨立專案），會在該遊戲說明中標明。
- **外部引擎**（例如仙劍奇俠傳用 SDLPAL）照實標示引擎名稱與授權，
  不包裝成自製 recomp。
- RetroX68K EMU 是模擬器，名稱就寫 EMU；X68000 泡泡龍是真 recomp，
  在 RetroDOS 選單裡以 recomp 標示。

支援清單裡的「目前程度」只表示已進遊戲畫面可操作，完整流程未檢驗，
真 recomp 與 simulation 的區別以本段與各遊戲標示為準。

新版 RetroDOS 合併 RetroPC98 共用 GUI、共用 GameDB，
以 `platform` 欄位區分 DOS / PC-98。

> 本 repo 只放程式碼與文件，不含遊戲、BIOS、ROM、字型、封面或執行檔
> （無 exe/dll/zip）。所有檔案請自備合法取得的副本。

## 功能

- 選單：DOS + PC-98 同一清單、platform 徽章、Enter 直接啟動不跳確認框，
  媒體在就放行。F1 輔助、F2 逐款設定、F3 語言、F4 說明、F5 重新掃描。
  還沒偵測到任何遊戲時，啟動會直接開啟 F1 輔助畫面，拖檔案進來即可。
- F2 平台分開：DOS 與 PC-98 設定各記各的；PC-98 不出現 Sound Blaster 等
  不適用列，音樂來源為自動 / FM 內建 / MIDI 外接 / MT-32 模擬。
- F1 輔助：拖目錄 / zip / 映像（dim/hdi/hdf/img/fdi 等）/
  MT-32 ROM / DOS/V 字型 / PC-98 BIOS 字型進來，先複製到 `input\` 工作區
  辨識，辨識到會自動匯入，不用按 Enter，狀態欄說明判定平台與結果；遊戲 zip 解壓到
  `GAME\dos\<代號>\` 或 `GAME\pc98\<代號>\`，ROM 放
  `engines\rom\mt32\`、`engines\rom\pc98\`、`engines\rom\dosv\`；
  認不得的告知後於關閉時刪除，input 複本完成後刪除，原始檔不動；
  完成狀態欄寫 `status: done`，提早關 F1 背景繼續運行。
  PC-98 的 FDI／HDI／HDM／D88 映像會解出實際檔案到
  `GAME\pc98\<代號>\`，不保留整顆映像，沒用到的空間不佔硬碟；
  舊資料夾裡放映像仍相容啟動。解不出的映像不會匯入，原因寫進 log，
  input 複本保留，修正後重新拖入或重開 F1 會自動重試。匯入失敗的詳細原因寫在 `logs\`。
- MIDI per-game 原音源：FM 內建、GM/GS 送外接裝置（依名稱，如 USB MIDI /
  SC-8850）、MT-32 走 munt 模擬（`engines-src/mt32synth/`，ROM 自備，
  缺 ROM 只提示不擋）。
- GameDB：`gamedb.json` 共用一份，輔助依已導入資料記錄
  imported / media / support_files；未知遊戲只新增 intake，不猜欄位。
- 畫面嚴格 4:3，Alt+Enter 全螢幕；金手指 CAPS / F12（支援的遊戲）。

## 目錄

```
GAME\dos\<代號>\     DOS 遊戲（自備）
GAME\pc98\<代號>\    PC-98 遊戲檔案（自備；映像匯入時解出，舊映像相容）
engines\dos\         DOS 引擎（自行建置）
engines\pc98\        PC-98 引擎（自行建置）
engines\rom\mt32\    MT-32 ROM（自備）
engines\rom\pc98\    PC-98 BIOS + 字型（自備）
engines\rom\dosv\    DOS/V 字型（自備）
input\               輔助工作區（複本完成後刪除）
Aux\                 F1 輔助核心
saves\<代號>\        統一存檔 overlay，不動原始遊戲檔案
```

## 原始碼

- `src/RetroDOS.cpp`：合併版前端（DOS+PC98、F1/F2/F3/F4/F5）。
- `Aux/`：F1 輔助辨識 / 匯入核心；`--support-list` 依 gamedb.json
  與引擎池重新產生下方支援清單（不要手寫清單段落）。
- `pc98/`：原 RetroPC98 runtime、RetroClabs、Info、licenses（已併入本 repo）。
- `engines-src/dos/legend/`：金庸群俠傳 HLE（Python）。
- `engines-src/mt32synth/`：MT-32 模擬橋接（munt_oxide）。
- `gamedb/`、`gamedb.json`：共用 GameDB。
- `docs-sdlpal/`：SDLPAL 整合 patch、GPL-3.0 LICENSE、AUTHORS。
- `THIRD_PARTY.md`：第三方元件與授權清單。

<!-- SUPPORT-LIST:BEGIN (generated from gamedb.json + engine pool; do not hand-edit) -->
## 目前支援清單（support）

目前支援清單內的遊戲，皆已確認可進入遊戲畫面並操作；惟尚未完整檢驗全程流程，個別遊戲可能仍有未完成之處。本清單不是「正式可玩完成品」清單；列入只表示 GameDB 有記錄、且 `engines\` 裡有對應引擎，F1「輔助」能匯入並啟動。未檢驗全程包含中後期、戰鬥、存讀檔、結局、實機手感；未完的款項在程度欄標明。不在清單上的遊戲目前未支援，F1「輔助」不會匯入（status: error、原因寫進 log、保留 input 複本）。

### DOS（29 款）

| 代號 | 中文名 | 目前程度 |
|---|---|---|
| RICH2 | 大富翁2 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| SWDA | 軒轅劍外傳 楓之舞 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| SWD2 | 軒轅劍貳 | 已進遊戲畫面、可操作（實機確認）；未檢驗全過程 |
| YMD | 妖魔道 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| PEVIL | 魔道子 | 已進遊戲畫面、可操作（實機確認）；未檢驗全過程 |
| DOR | 失落的封印 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| MG1 | 魔神戰記1 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| MG2 | 魔神戰記2 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| DIF | 雷射坦克 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| AIR | 爆笑出擊 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| DIF2 | 幻象雷電 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| ANGEL | 天使帝國 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| ANGEL2 | 天使帝國2 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程 |
| BATTLEEU | 坦克大決戰 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| FD | 炎龍騎士團 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| PAL | 仙劍奇俠傳 | 已進遊戲畫面、可操作（實機確認）；未檢驗全過程 |
| MAGIC | 魔法世紀 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| MAGIC2 | 魔法世紀2 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| UK | 聊齋誌異之幽谷傳奇 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| 4R3 | 四川省3 天府之國 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| DKS | 魔武王 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| RS2 | RS-2 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| SNOW | 魔法公主大冒險 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| DAWNRAID | 拂曉攻擊 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| SANGO2 | 三國志武將爭霸2 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| KOUKAI | 大航海時代 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程 |
| ETIN | 倚天屠龍記 | 已進遊戲畫面、可操作（headless）；未檢驗全過程 |
| TOUGH | 格鬥悍將 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程（SC-8850／DIG／速度手感未驗完） |
| LEGEND | 金庸群俠傳 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程（戰鬥、存讀檔往返、速度未完） |

### PC-98（13 款）

| 代號 | 中文名 | 目前程度 |
|---|---|---|
| TMIX | 突擊美少女 | 已進遊戲畫面、可操作（實機確認）；未檢驗全過程 |
| RUSTY | Rusty | 已進遊戲畫面、可操作（實機確認）；未檢驗全過程 |
| KOUKAI2 | 大航海時代2 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程 |
| KOUKAI1 | 大航海時代1 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程 |
| PM2 | 美少女夢工場2 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程 |
| PD2D | POWER DoLLS 2 DASH | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程 |
| TAIKOU2 | 太閤立志傳2 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程 |
| TEK | 提督之決斷 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程 |
| LIBERTY | 獨立戰爭 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程 |
| BANDIT | 水滸傳・天命之誓 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程（intake，選單文字等未完） |
| KHAN | 成吉思汗・蒼狼與白牝鹿 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程（實機與長線未驗完） |
| SAN | 三國志 Ver.2 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程（intake，未完） |
| MACROSS | 超時空要塞 | 未完：已進遊戲畫面、可操作程度有限；未檢驗全過程（intake，未完） |

<!-- SUPPORT-LIST:END -->

## 致謝（感謝前輩）

這是許多前人成果的組合，不是單一作者的功勞，感謝：
karmasugar（rusty-bin，MIT）、neetandev（neetan，BSD-3；RetroX68K EMU 與
munt_oxide 接法）、SDLPAL 團隊與 Wei Mingzhi（GPL-3.0）、munt 團隊
（LGPL）、M-HT（SR，MIT）、sp00nznet（pcrecomp，MIT）、otya128（otvdm）、
SDL 團隊。維護能力有限，歡迎使用者互相幫忙。
各遊戲為原廠著作，權利歸原權利人；本專案為非商業保存研究，
與原廠無關聯、無背書。請自備合法取得的遊戲與 ROM。

## 授權

RetroDOS 前端程式碼 MIT（見 `LICENSE`）；`docs-sdlpal/` 為 GPL-3.0；
`pc98/` 內含元件見 `pc98/licenses/`；MT-32 模擬見 `THIRD_PARTY.md`。
