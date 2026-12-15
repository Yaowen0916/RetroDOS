# RetroDOS 嚴格 4:3 查修（2026-12-15）

Chang 規則：1) 跑出來的視窗，遊戲畫面預設皆 4:3；2) 全螢幕中央
保持 4:3，兩側補色塊。套用順序：v1.65 累積整合包 → MIDI-In 更新
→ 本包最後套用（本包由含 MIDI-In 的現行原始碼重建前端＋24 引擎，
不回退前兩包）。不含遊戲資產、封面、字型、SDL3.dll（未變更）。

## 查核結果（出包 24 引擎）

| 引擎 | 視窗預設 | logical | 修前問題 | 修後 |
|---|---|---|---|---|
| air/dif/dif2/dor/fd/mg1/mg2/pevil/rich2/swd2/swda/ymd | 960x720 | 320x240 letterbox | 全螢幕兩側黑條 | 咖啡色塊 |
| dawnraid/dks/magic/magic2/rs2/4r3/snow/uk | 1280x960 | 320x240 letterbox | 全螢幕兩側黑條 | 咖啡色塊 |
| angel | 1280x960 | 640x480 letterbox | 全螢幕兩側黑條 | 咖啡色塊 |
| angel2 | ~~1280x700~~→1280x960 | ~~640x350~~→640x480 | 唯一非 4:3 出包引擎：640x350 方像素顯示＋黑條 | 嚴格 4:3（同 angel）＋咖啡色塊，滑鼠 y 480→350 映射 |
| pal | 960x720（RETRODOS_WINDOW 可覆寫，測試鉤） | 320x240＋邊條路徑 | 邊條 pilot 正常；超寬螢幕邊條上限 480 外、上下條仍黑 | clear 改咖啡補滿；F2 關/咖啡/自備圖 pilot 保留 |
| sango2 | 960x720（同上覆寫鉤） | 320x240＋邊條路徑 | 前端預設 RETRODOS_BEZEL=1 誤觸複製來的封面邊條：無封面貼圖→咖啡底＋直式 RetroDOS 字樣 | 純咖啡色塊，移除封面/字樣/自備圖路徑（自備圖僅 PAL pilot） |

前端 launcher 1280x800 為選單 UI、非遊戲畫面，未改（見下方待決）。
暫停款 battleeu/dforce/eviland/prince2（960x720/320x240）與 pms
僅同步 source 的咖啡 clear、不出包；暫停款尚無 Alt+Enter 全螢幕
（v1.56 未同步），解暫停前需補。pms 保留 640x400 方像素
（1280x800，PC-98 來源畫面，2026-12-13 Chang 截圖更正）——
非 4:3 內容的明示例外，兩側/上下條改咖啡色。

## 根因與修法

- 黑條根因：各引擎 `machine_sdl_frame()` present 路徑
  `SDL_RenderClear` 前未設 draw colour（預設黑）或明設黑；
  logical letterbox 只保證中央 4:3，條的顏色由 clear 決定。
  SDL_RenderClear 填滿整個 render target（D3D11
  ClearRenderTargetView 忽略 logical viewport；SDL 原始碼＋
  offscreen 像素實測雙證），故 clear 前設咖啡 26,17,11 即
  兩側（及高於 4:3 螢幕的上下）純色補滿，不需逐引擎邊條碼。
  F2 邊條=關（RETRODOS_BEZEL=0）維持黑邊；=自備圖非 PAL 款
  顯示咖啡（自備圖僅 PAL pilot）。同步腳本
  `tools/sync_aspect43.py`（29 份 machine.c，冪等）。
- 濾鏡路徑：filters.c 為 CPU 2x 貼圖，RenderTexture NULL dst
  填滿 logical rect，濾鏡不影響比例；RetroDOS 無 GPU shader
  present 路徑（那是 RetroClab98）。320x200/640x350/640x400
  等 frame 皆拉伸至 4:3 logical（週期 CRT 行為）。
- 前端 F1/F2 文案同步：中央 4:3 兩側補色、自備圖僅 PAL。

## 驗證

- `tools/test_aspect43.c` headless（offscreen＋software
  renderer，引擎同款 present 邏輯）全 PASS：1920x1080→
  中央 1440x1080、兩側各 240 咖啡 26,17,11；2560x1440→
  1920x1440、兩側各 320；3440x1440→兩側各 760；1366x768→
  1024x768、兩側各 171；1280x1024→1280x960、上下各 32 咖啡；
  960x720/1280x960 視窗無條；拉寬視窗 1600x720→兩側各 320；
  bezel=off→黑邊；angel2 滑鼠 ly 0/240/479/480→guest
  0/175/349/350。320x240 與 640x480 logical 皆驗。
- Windows 交叉編譯（zig，tools/build_aspect43.sh）：前端＋
  24 引擎全過，PE 檢查見包內說明。VM 無法跑 Windows exe，
  實機待 Chang 驗：任一遊戲 Alt+Enter 全螢幕兩側咖啡、
  angel2 視窗 4:3＋滑鼠上下緣、sango2 全螢幕無字樣、
  PAL 自備圖仍正常、F2 邊條關→黑邊。

## 待決（未擅自改）

- launcher 選單視窗 1280x800（非遊戲畫面）：若 Chang 要求
  所有視窗皆 4:3，需另案改版面（1280x960＋logical 置中）。
- pms 640x400 方像素例外與暫停款 Alt+Enter 缺口：解暫停時處理。
