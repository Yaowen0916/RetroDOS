# THIRD_PARTY ledger（合併版）
- SDL3 — zlib license，動態連結 engines\SDL3.dll
- stb_truetype — MIT / public domain，GUI 字型渲染
- SDLPAL — GPL-3.0，仙劍外部引擎 engines\sdlpal.exe，patch 與致謝在 docs-sdlpal
- rusty-bin（karmasugar）— MIT，PC-98 引擎 runtime 血統
- neetan（neetandev）— BSD-3，RetroX68K（獨立，不在本包）
- munt — LGPL-2.1，MT-32 模擬；ROM 使用者自備，不隨包散布
- SR（M-HT）— MIT，研究借鑑，未匯入 code
- pcrecomp（sp00nznet）— MIT，研究借鑑，未匯入 code
- quarantine-recomp — 無 LICENSE，只學概念，未複製 code

## munt / munt_oxide（2026-12-16 加入）
- engines/mt32synth.exe 使用 munt_oxide（neetan 專案內的 Rust port of
  mt32emu），LGPL-2.1-or-later；感謝 munt 專案與 neetandev。
- MT-32 / CM-32L ROM 為玩家自備（engines/rom/mt32），不隨包散布。
