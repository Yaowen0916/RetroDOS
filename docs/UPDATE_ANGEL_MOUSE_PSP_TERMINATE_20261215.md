# 天使1/2 滑鼠絕對同步 + 天使2 選單閃退根治（2026-12-15 晚）

交付包：`~/workspace/proactivity/RetroDOS-合併修正-天使滑鼠與二代選單閃退-20261215.zip`
sha256 `e24d79f6a971010a86bcd64da12d1f5a0e426de1afdad88c5d3a8ecf4824c10d`
取代今晚合併包（仙劍 GS + 天使滑鼠 MouseDefaults=v4）；RetroDOS.exe/SDL3.dll/sdlpal.exe/docs 沿用未改，只換 engines/angel.exe、angel2.exe。無遊戲資產。

## 天使2 選單閃退根因（非滑鼠）
GO.EXE 以 AH=26h 建子 PSP、AH=50h 切換 current PSP，far-call SWF 模組
（標題 0f5f 段、地圖、戰鬥）；模組結束 INT 21h AH=4C4Ch，DOS 應還原
INT22/23/24 並跳子 PSP terminate address PSP[0x0A]=GO 0810:0318h，
GO 主迴圈讀共享結構 [4a] 串下一個模組。runtime dos.c 未實作 AH=26h/50h
與 terminate 跳轉，模組結束被當 process exit 76 → 選難度/讀檔即閃退
（鍵盤路徑亦然，frame ~1613）。

修正（angel2/runtime/dos.c、interp.c、rt.h）：
- current_psp_override（AH=50h set / AH=51h、62h get），EXEC 存/還原。
- AH=26h create PSP（複製 current PSP、terminate 向量快照、parent）。
- write_psp 快照 INT22/23/24 到 PSP+0x0A/0x0E/0x12。
- dos_exit_process：current PSP 為 guest 子 PSP 且 terminate 非 F000 時，
  還原向量、close handles、arena_free_owner（不釋放每串一個模組漏一次，
  最終 alloc 失敗 "NO EMS MAYBE ERR"）、redirect 到 terminate。
- interp INT 後消費 redirect_cs/ip。

證據：scripted 點標題→遊戲開始→難度，log
`DOS exit 76 from child PSP 0f4fh -> terminate 0810:0318h (parent PSP 0800h)`，
frame 8000 開場劇情畫面（640x350 nonzero 518310/672000）；
讀檔槽1同樣 frame 8000 進遊戲（nonzero 509127）。

## 天使2 滑鼠（右邊 1/3、比例失衡）
INT33 語意實測：遊戲不 poll AX=3/B，註冊 callback mask 001Fh handler
0f5f:36fb，handler CX>>3、DX>>3，clamp x0..616 y0..326；range
5112x3192 = 8 units/pixel（640x400 內部）。舊 range-proportional y
縮放錯 14%；callback mickey 累積不清零；靜止 poll 與遊戲 clamp 互打。
修正：host desired pixel 與 driver 分離、virtual=pixel*8、事件佇列
（move 合併、button 獨立、各自 mickey delta）、AX=000Bh 讀後清零、
靜止不重餵、AX=0004h 只改 driver。標題選單框 x464..617 為遊戲設計，
host 左移時游標停框左緣正常；視窗內隱藏 host 游標避免雙游標分家。

## 天使1 滑鼠（相對漂移、邊界卡）
servo 原只在 host 移動/邊緣校正，est 漂移後 offset 持續。改 host 在
視窗內每 AX=000Bh poll 絕對 re-anchor（mouse_host_inside，SDL poll 以
window bounds+mouse focus 更新），離開視窗回零 mickey 保鍵盤游標。
selftest 新增 host 內 stationary re-anchor、host 外零 mickey。

## SDL（兩款）
視窗內 SDL_HideCursor、離開 SDL_ShowCursor（mouse enabled 且 mouse
focus 在本窗）；capture 只在 button down，up 且無按鈕才 release
（修 angel2 括號 bug）；machine_shutdown：release capture、show cursor、
destroy texture/renderer/window、SDL_Quit，main.c dos_run 後呼叫。

## 驗證
- angel/angel2 mouse+pad selftest PASS（四角、右側按鈕、queue、re-anchor）。
- angel 開機 frame 3000 畫面正常（nonzero 600793/672000），不退版。
- Linux SDL build 兩款通過；Windows zig cc x86_64-windows-gnu +
  SDL3 mingw 交叉編譯 angel.exe 426496B、angel2.exe 420864B（PE32+）。
- zip unzip -t OK，內容僅 exe/dll/docs/說明，無遊戲資產。
實機待驗：Windows 游標隱藏/恢復手感、結束回 RetroDOS 選單、SC-8850。
