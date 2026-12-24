# RetroDOS (CHT)

DOS simulation + X68000 EMU launcher for 1990s MIDI games.
Bring your own game files; MIDI out to SC-8850 / MT-32.
中文 DOS 與 X68000 遊戲保存，輔助匯入自有檔案。

模擬歸模擬：DOS 走 DOSBox 攔截 simulation，X68000 走 EMU，
RetroDOS 不是 recomp。真 recomp 在 RecompBOX。
PAL 仙劍是外部 SDLPAL 引擎。只放 code/text，無遊戲/ROM/exe。

## 用法

- F1 輔助拖入遊戲 zip/目錄/映像，自動匯入，只複製不刪除；
  不支援明講並留 log。MT-32/BIOS/字型 ROM 自備放 `engines\rom\`。
- 選單 Enter 啟動，F2 設定、F3 語言、F4 說明、F5 重新掃描。
- 遊戲內 Ctrl+Tab：VIDEO/SOUND/CONTROL，X68K EMU 加 DISK 換片。
- FM 預設；MIDI 在殼指定裝置才輸出，MT-32 缺 ROM 退回不卡住。
- 目錄分平台不攤平：`GAME\dos\`、`GAME\x68k\`、`engines\dos\`、
  `engines\x68k\`、`engines\rom\mt32\` 共用。

支援 DOS simulation 29 款 + PAL + X68K EMU，清單見
`gamedb-retrodos.json`，完整流程未驗證。

## 致敬

- neetandev/neetan（BSD-3）：X68000 EMU。https://github.com/neetandev/neetan
- DOSBox（GPL-2.0）：DOS 引擎。https://www.dosbox.com/
- SDLPAL（GPL-3.0）：PAL 外部引擎。https://github.com/sdlpal/sdlpal
- mr-finster（MIT）：殼配色只學視覺。https://github.com/mr-finster/vf2-recomp

遊戲是原作者的，我們只做殼和保存流程。
