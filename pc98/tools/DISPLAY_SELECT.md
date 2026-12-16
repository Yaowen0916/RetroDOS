# PC-98 顯示器選擇共通元件（2026-12-15）

KOEI PC-98 款在 OPEN/MAIN/PREOPEN 早期停在顯示器選擇
（アナログ・ディスプレイ / 8階調液晶ディスプレイ）。
本元件不繞過原版畫面，而是辨識它、點選它、記錄下一里程碑。

## 兩半

1. **runtime INT 33h 雙 API**（`runtime/bios.c`，已同步到
   `runtime/`、`src/runtime-base/runtime/` 與各 `src/*-src/runtime/`，
   七份 md5 相同；`tools/rebuild.sh` 會以 runtime-base 覆蓋各引擎副本）。
   - KOEI 語意（LIBERTY `MOUSE.COM`）：AL03 回 AX=btnA（FFFFh/0）、
     BX=btnB；AL05/06 查 btnA 按/放、AL07/08 查 btnB；AL10/11 設範圍。
   - Microsoft 語意（TAIKOU2 `MMOUSE.COM`）：AL00 回 BX=按鈕數；
     AL03 回 BX=按鈕 bitmask（bit0=左）；AL05/06 以 BX 指定按鈕；
     AL07/08 設 X/Y 範圍（CX=min、DX=max）；AL10 為 conditional-off 矩形。
   - 預設 KOEI（既有款不變）。`RETRO_MOUSE_API=ms|koei` 可強制；
     未設時 auto-detect：AL07（DX=639/640）+ AL08（DX=399/400）
     範圍設定對出現即切 Microsoft 並 log `mouse-api: ms (...)`，
     供 Builder log 分類。LIBERTY 查 btnB 時 DX=0，不會誤觸。
   - 背景：TAIKOU2 在 KOEI 語意下永遠看不到點擊（它 poll BX，
     我們寫 AX），所以停在顯示器選擇；鍵盤 Enter/方向/space 也無效
     （已實測）。LIBERTY 則是 KOEI 語意，點 (320,200) 即過。
   - KOUKAI1 是鍵盤路徑過的（方向+Enter，見
     `../../BUILD_REPORT_KOUKAI1_20261215.md`），其滑鼠路徑只驗到
     顯示器選擇畫面；本元件的座標點擊法與它互補，不取代。

2. **headless 驅動腳本**（`tools/display_select.py` +
   `tools/display_select_profiles.json`）
   - profile 一款一筆：binary、entry、analog/lcd 點擊中心
     （guest 640x400 座標，自真實幀量測）、click frame、下一里程碑、
     log markers、可選 followup_clicks。未來 KOEI 款加一筆即可，
     不逐款硬編碼。
   - 用法：`python3 tools/display_select.py LIBERTY --out <dir>`
     （`--choice lcd`、`--followup`、`--mouse-api ms|koei`、`--frames N`）
   - 產出：選前/選後 PNG（真實幀）、engine log、Builder 診斷片段
     `.md`/`.json`；未通過 exit 2，錯誤碼 `E-DISPLAY-SELECT`。

## 已驗（headless，2026-12-15）

| 款 | API | アナログ座標 | 下一里程碑 |
|---|---|---|---|
| LIBERTY《独立戦争》 | koei | (320,200)，press f600/release f660 | MAIN 主選單「どれにしますか？」 |
| TAIKOU2《太閤立志伝II》 | ms（auto-detect f16） | (320,220)，press f600/release f660 | BGM 音量選擇；再點決定 (320,256) f1200 → PREOPEN exit 0 → OPEN.EXE 開場 |

回歸：KOURYUUKI 重編後 frame 2000 與舊截圖逐 byte 相同；
TEK 重編可跑、無 mouse-api 觸發（舊截圖含未知按鍵輸入，不可比）。
PD2D 僅重編通過，未重跑。

## 未驗

- 實機滑鼠手感（游標速度、點擊落點）要 Chang 實機確認；
  headless 通過不等於實機。
- Windows 引擎已以新 bios.c 交叉編譯驗證（liberty/taikou2，
  PE32+ GUI，含 mouse-api 字串；產出在 /tmp 未放入 update/）。
  注意 build_win.sh 的 glslc fallback 路徑指向不存在的
  koukai1-src/build-win/shaders/，需 GLSLC=/bin/true 重用既有
  build-win/shaders/*.inc，或先修該路徑。進合併包時以重編 exe
  替換 engines/ 內對應檔（見報告），實機未驗。
- Microsoft 語意 AL09/0A 游標形狀仍走 KOEI 路徑（TAIKOU2 未呼叫，
  未驗）；AL0C callback 仍只記錄不呼叫（既有限制）。
- lcd（8階調液晶）選項座標已量測寫入 profile，未實跑。
