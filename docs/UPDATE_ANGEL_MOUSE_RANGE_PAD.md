# 天使帝國1/2 滑鼠根治（2026-12-15）
Chang 實機：天使帝國滑鼠都不能用。
根因：ANGEL2 guest 設 INT33 範圍 0..5112 x 0..3192（8x），SDL 只餵 0..639x0..349，游標困左上 1/8；且滑鼠移動/按鈕同時送方向鍵/Space/Esc 雙重控制，ANGEL2 無手把游標/靜止輪詢。ANGEL1 靜止輪詢被 SDL_GetMouseFocus 擋、主機游標依 INT33 hide 隱藏，F2 舊 Mouse=0 可 persist。
修正：host 座標依遊戲實際 INT33 range 縮放（logical 640x480 4:3）；取消雙重鍵盤模擬；ANGEL2 補靜止輪詢+手把游標；兩款左搖桿/D-pad 游標死區8000、A左鍵B右鍵、速度依 range 縮放；主機游標常駐、button capture、輪詢不靠焦點但限視窗內；前端 MouseDefaults=v4 一次性強制 ANGEL/ANGEL2 Mouse=1。
驗證：兩款 mouse/pad selftest PASS（含 5112x3192 角落/中心、手把 scaled cursor）；headless scripted ANGEL 639,349 click、ANGEL2 move639,349->virtual5112,3192 click；SDL dummy 建置/啟動；Windows PE32+ GUI frontend+angel+angel2。
交付 proactivity/RetroDOS-天使帝國滑鼠手把修正-20261215.zip sha256 55cfcdea…，只換 RetroDOS.exe、engines/angel.exe、angel2.exe、SDL3.dll。實機待 Chang 驗四角/右側/手把。
