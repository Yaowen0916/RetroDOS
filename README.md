# RetroDOS

1990 年代 DOS / PC-98 遊戲的啟動器（繁中）。自備遊戲檔案，本 repo 不含遊戲資產、ROM 或完成包。

## 歸位（2026-12-24）

- RetroDOS：直譯＋硬體介面 16 款，另仙劍奇俠傳用外部 SDLPAL 引擎（標明外部，lift 排最後）。直譯不是 recomp，也不是 DOSBox。
- RecompBOX：真 recomp 24 款（DOS lift 10 含 Lotus、PC-98 13、Bubble 1），清單見 `gamedb-recompbox.json`。
- RetroX68K：X68000 模擬器，獨立 repo，不是 recomp。
- 倚天、拂曉、RS-2、佛小 TS2 已離開清單，engine 保留。聊齋混合形狀（直譯＋Forth NEXT native lift）歸 RetroDOS，估計九成，村外正常敵人與血量公式未量。

清單：`gamedb-retropc.json`（直譯）、`gamedb-recompbox.json`（真 recomp）。歸位說明見 `docs/sort-20261224.md`。

## 無輔助，手動放檔案

輔助匯入功能已全部移除，程式不會搬動、複製或刪除你的檔案。

- DOS：`GAME\dos\<代號>\`
- PC-98：`GAME\pc98\<代號>\`
- Bubble：`GAME\x68k\BUBBLE\`
- MT-32 ROM 自備：`engines\rom\mt32\`，不打包。

放好後按 F5 重新掃描。說明見 `docs/no-aux-20261224.md`。

## 聲音

FM 預設；MIDI 只在殼中明確指定輸出裝置時啟用（SC-8850／MT-32）。

## Lib 與致謝

- Tool lib：https://github.com/Yaowen0916/Retro-Recomp-Toolbox
- Flight lib：https://github.com/Yaowen0916/Flight-Recomp-Launcher
- rusty-bin（karmasugar）：https://github.com/karmasugar/rusty-bin
- m68krecomp（sp00nznet）：https://github.com/sp00nznet/neogeorecomp
- SDLPAL 團隊：https://github.com/sdlpal/sdlpal
- neetan X68000 engine：見 RetroX68K repo 致謝。

GPL 等前輩只學概念、clean-room，不抄碼。
