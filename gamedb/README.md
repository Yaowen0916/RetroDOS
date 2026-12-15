# RetroDOS / RetroPC98 / RetroX68K 共用 GameDB schema v1（2026-12-14）

Chang 2026-12-14 16:28 授權。依據 `../../RETRORECOMP_CORE_UI_DB.md` 第 3、4 節、
`../UPDATE_V159_F2_MOUSE.md`（mouseClass 分類）、`../UPDATE_V158_ANGEL_MOUSE.md`。
**不含遊戲資產，不改引擎行為**；本目錄目前是資料與工具，尚未接進前端
（前端仍用 `src/RetroDOS.cpp` 的 `g_games`/`mouseClass()`/HELP_LINES）。

## 檔案

| 檔案 | 用途 |
|---|---|
| `gamedb.schema.json` | JSON Schema（draft 2020-12），欄位與 enum 的唯一來源 |
| `gamedb.json` | 現有遊戲入庫（34 筆，見下） |
| `validate_gamedb.py` | 驗證器（stdlib only）：必填、enum（讀 schema）、重複 (platform,code,variant)、f1 order、誠實交叉規則 |
| `gen_f1.py` | F1 支援列表產生器；`--check` 與現行 `RetroDOS.cpp` HELP_LINES 逐行比對 |
| `F1_GENERATED.txt` | 本次產生的 DOS+PC98+X68K F1 列表 |

```sh
python3 validate_gamedb.py   # PASS gamedb.json: 34 games ...
python3 gen_f1.py --check    # PASS F1 check: ... 30 lines, exact match
python3 gen_f1.py            # 印出 DOS + PC98 + X68K 列表
```

## 入庫筆數（34）

- DOS active 22：native 滑鼠 9（RICH2 DOR FD PAL MAGIC MAGIC2 4R3 DKS ANGEL）、
  enhance 12（SWDA SWD2 YMD MG1 MG2 DIF AIR DIF2 UK RS2 SNOW DAWNRAID）、
  none 1（PEVIL）。engine revision `retrodos-v1.59`。
- DOS paused 6：EVILAND DFORCE PM PM2 BATTLEEU（mouse `paused_unsynced`）；
  ANGEL2 天使帝國2 資料損壞暫停（9 SWF 全零；runtime F11/F12/Alt+Enter/CAPS/
  滑鼠 640x350 prep 已同步、guard 標題選單 headless 驗證，引擎未交付，
  mouse native 未實機驗——validate 有資料損壞 prep 例外規則）。
- DOS abandoned 1：FD2（DOS/4GW，2026-12-14 放棄）。
- DOS external 1：SSF2T 超級快打旋風II Turbo（kingpinzero MIT loader
  使用者自備 engines\ssf2t\，RetroDOS v1.60 只偵測/啟動不注入；
  Chang 副本 CRC abebaabe 不在支援表，Unknown version 待實機）。
- PC98 active 2：TMIX（TM.EXE）、RUSTY（BOOT.COM 啟動鏈）。
- PC98 intake 1：KOUKAI2 大航海時代2（等待 Chang 自備檔案；不進 F1）。
- X68K external 4：DRACULA_X68K 惡魔城、ABURNER2_X68K（SASI HDF、滑鼠、FM 無 MIDI）、
  BUBBLE_BOBBLE_X68K（SASI HDF、雙人、FM 無 MIDI）、GAROU_SP_X68K（20MB SASI HDF、
  SC-55 MIDI、MD 6 鍵）（外部引擎 neetan fork，非原生 recomp；
  validation overall=intake，BIOS 未齊未開機，MIDI 待實機確認）。

## Schema 欄位（每筆遊戲）

- 身分：`platform`（DOS/PC98/X68K）、`code`、`title_cht`、`year`（未知 null）、
  `variant{key,label,note}`（edition/variant/bundle 分開；ANGEL=`angel1`，
  ANGEL2 獨立條目 paused）、`status`（active/paused/abandoned/intake/external）。
- 引擎：`engine{kind: native_recomp/external/host/none_yet, name, revision, revision_note}`
  ——外部引擎（如 SSF2T）明示分類，不混稱原生 recomp。
- Identity：`identity{detect_file, sha256, size_bytes, identity_status, signature_check}`。
- 啟動：`launch{program, chain, working_dir, disc{requirement,note},
  user_supplied_requirements}`。`disc.requirement` 是未來 F2 檢查 ISO/CUE 的依據。
- 能力：`capabilities{mouse_class, mouse_note, gamepad{source,note},
  cheat{status,keys,note}, bezel, quicksave, midi{paths,status,note}}`。
  - `mouse_class`：native/enhance/none/paused_unsynced/unknown（v1.59 定義）。
  - `gamepad.source`：manual_verified/scan_verified/manual_and_scan/unknown——
    逐款未稽核者一律 `unknown`，不因 F1 通用宣稱就假裝已查手冊。
  - `cheat.status`：located/original_secret/declared_unverified/not_located/unknown。
  - `bezel`：PAL=`pilot`，其餘 `not_synced`（Chang：先只留 PAL 試點）。
  - `midi.paths`：gm/mt32/fm_opl/rix/sb_digital/pc98_fm_ym2608/cd_audio/
    x68k_midi_ym3802/x68k_fm_ym2151/unknown。`disc.requirement` 另有
    `floppy_image_required`（X68K 磁碟映像）。
- 驗證：`validation{overall, boot, title, gameplay, battle, save_load, ending,
  headless_frames, real_machine, notes}`——分段標示、不相加；latency 未量測明說。
- 使用者資料分離：頂層 `user_data_policy` + 每筆 `user_data{separated:true,
  save_location, settings_namespace, cover_path_pattern}`。favorites/recent/
  cover/F2 設定/遊玩紀錄住使用者側，更新包不覆蓋，GameDB 只宣告位置不存值。
- Hints 綁身分：`hints[]{kind, status, bound_identity_sha256,
  bound_engine_revision, note}`。驗證器強制：`active` 僅當綁定現行已記錄的
  identity hash + engine revision；換版本須 `stale_needs_revalidation` 重驗，
  不默默套用（ANGEL2 損壞 SWF、AIR 全零音樂檔那類案例的紀律）。
- F1：`f1{order, include}`，產生格式 code+中文名、paused 加（暫停）、無其他註解。

另有頂層 `platform_profiles`：DOS/PC98/X68K 各一份（偵測、啟動模型、顯示詞彙、
聲音路徑、滑鼠模型、存檔位置、F2 列）——平台差異留 profile，不互相塞概念。

## 誠實標示（未驗證/未定位，不假裝）

- **identity hash 32 筆全 `not_recorded`**（sha256/size 皆 null）：文件裡沒有
  記錄過主程式 hash，故 hints 目前全空、不得啟用；補錄時需以 Chang 自備副本計算。
- **disc 需求**：DOS/PC98 全 `unknown`（ISO/CUE 未盤點，unknown 不得當作不需要）；
  DRACULA_X68K 為 `floppy_image_required`。
- **gamepad 來源多 `unknown`**（僅 EVILAND 手冊查證、TMIX/RUSTY scan_verified）。
- **cheat**：有證據者才標 located/original_secret（SWD2/SWDA/YMD/PEVIL/DIF/DKS、
  UK 密技、ANGEL F10、TMIX/RUSTY）；其餘 active 標 `declared_unverified`
  （F1 通用宣稱、逐款未稽核）；EVILAND `not_located`。
- **validation**：active DOS boot/title 以 golden sweep 600 幀（v1.54）/
  ANGEL 3000 幀為據；gameplay 僅 PEVIL/SWD2/PAL/TMIX/RUSTY 標 verified
  （Chang 確認），ending 僅 SWD2；PAL 對話 MIDI lag 未解已註明。
- DOR/PAL mouseClass 分類、UK 相對強化、ANGEL 右側三格皆註明待實機確認。

## 已知不一致（待 Chang 決定，未擅自改）

- **FD2**：`status=abandoned`，但現行 F1 未標（暫停）。產生器只對 `paused`
  加標記，故與現行 F1 逐字一致；是否把 FD2 在 F1 標（暫停）或移除，待決定。
- PC98 存檔實際路徑、精確 engine revision 未記錄，欄位已註明待確認。

## 下一步（未授權、未做）

前端改讀 gamedb.json（取代手寫 g_games/mouseClass/HELP_LINES）、補錄 identity
hash、disc 需求盤點供 F2 ISO 檢查、逐款 gamepad/cheat 稽核。皆待 Chang 指示。

## 2026-12-15 info 查核更新（Chang 指示）

- 38 → **44 筆**：補 intake 6 筆（DOS KOUKAI/SAN3/SAN4PK/ETIN、PC98 KOUKAI1/PM2，
  `status=intake`、`f1.include=false`、引擎 `none_yet`，不假裝可玩）。
- 新增必填 `info` 物件：`title_en/title_original/genre_cht/developer/publisher/
  players/desc_cht/note/sources/researched/source_policy`，44 筆全填；
  validator 新增 info 檢查（簡介/類型非空、來源須 URL）。
- 來源：巴哈姆特 wiki 對早期 DOS/PC98/X68K 遊戲幾乎無條目，實際用巴哈 ACG 資料庫/
  哈啦板國產遊戲總表/小屋 → 維基百科 → 官方/MobyGames/中文 DOS 資料庫。
  只取事實、簡介自寫；查不到 null（players 24、title_en 16、year 2 筆不猜）。
- 年份口徑=該平台/台灣中文版：DFORCE→1995、MG2→1997（分歧註明）、PM→1992（台版）、
  EVILAND/ANGEL2/FD2/KOUKAI2 補年；MAGIC2 分歧暫採 1994 註明。
- 報告與三平台 Info ini 模板：`~/workspace/proactivity/gamedb-info/`。
- 驗證：validate PASS 44、gen_f1 --check PASS。前端改讀 gamedb 仍未做（下一步）。
