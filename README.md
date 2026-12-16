# RetroDOS recomp

DOS 與 PC-98 都是 recomp（重編譯），不是模擬器；RetroX68K EMU 才是模擬器。
新版 RetroDOS 合併 RetroPC98 與 Engine Builder：共用 GUI、共用 GameDB，
以 `platform` 欄位區分 DOS / PC-98。

> 本 repo 只放程式碼與文件，不含遊戲、BIOS、ROM、字型、封面或執行檔
> （無 exe/dll/zip）。所有檔案請自備合法取得的副本。

## 功能

- 選單：DOS + PC-98 同一清單、platform 徽章、Enter 直接啟動不跳確認框，
  媒體在就放行。F1 說明、F2 逐款設定、F3 語言、F4 Builder Area、F5 重掃。
- F2 平台分開：DOS 與 PC-98 設定各記各的；PC-98 不出現 Sound Blaster 等
  不適用列，音樂來源為自動 / FM 內建 / MIDI 外接 / MT-32 模擬。
- F4 Builder Area：拖目錄 / zip / 映像（dim/hdi/hdf/img/fdi 等）/
  MT-32 ROM / DOS/V 字型 / PC-98 BIOS 字型進來，先複製到 `input\` 工作區
  辨識，狀態欄說明判定平台，Enter 確認 build；遊戲 zip 解壓到
  `GAME\dos\<代號>\` 或 `GAME\pc98\<代號>\`，ROM 放
  `engines\rom\mt32\`、`engines\rom\pc98\`、`engines\rom\dosv\`；
  認不得的告知後於關閉時刪除，input 複本完成後刪除，原始檔不動；
  完成狀態欄寫 `status: done`，提早關 F4 背景繼續運行。
- MIDI per-game 原音源：FM 內建、GM/GS 送外接裝置（依名稱，如 USB MIDI /
  SC-8850）、MT-32 走 munt 模擬（`engines-src/mt32synth/`，ROM 自備，
  缺 ROM 只提示不擋）。
- GameDB：`gamedb.json` 共用一份，Builder 依已導入資料記錄
  imported / media / support_files；未知遊戲只新增 intake，不猜欄位。
- 畫面嚴格 4:3，Alt+Enter 全螢幕；金手指 CAPS / F12（支援的遊戲）。

## 目錄

```
GAME\dos\<代號>\     DOS 遊戲（自備）
GAME\pc98\<代號>\    PC-98 遊戲／映像（自備；舊 GAME\<代號> 相容）
engines\dos\         DOS 引擎（自行建置）
engines\pc98\        PC-98 引擎（自行建置）
engines\rom\mt32\    MT-32 ROM（自備）
engines\rom\pc98\    PC-98 BIOS + 字型（自備）
engines\rom\dosv\    DOS/V 字型（自備）
input\               Builder 工作區（複本完成後刪除）
Builder\             F4 Builder Area 核心
saves\<代號>\        統一存檔 overlay，不動原始遊戲檔案
```

## 原始碼

- `src/RetroDOS.cpp`：合併版前端（DOS+PC98、F1/F2/F3/F4/F5）。
- `Builder/`：Builder Area 辨識 / 匯入核心與 UI 原型。
- `pc98/`：原 RetroPC98 runtime、RetroClabs、Info、licenses（已併入本 repo）。
- `engines-src/dos/legend/`：金庸群俠傳 HLE（Python）。
- `engines-src/mt32synth/`：MT-32 模擬橋接（munt_oxide）。
- `gamedb/`、`gamedb.json`：共用 GameDB。
- `docs-sdlpal/`：SDLPAL 整合 patch、GPL-3.0 LICENSE、AUTHORS。
- `THIRD_PARTY.md`：第三方元件與授權清單。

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
