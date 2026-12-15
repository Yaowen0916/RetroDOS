# RetroDOS MIDI In（鍵盤輸入 → MPU-401 UART 接收）2026-12-15

Chang 有 MIDI keyboard，USB MIDI in/out 硬體可選。本更新讓鍵盤
按鍵送進 guest 的 MPU-401 UART 接收路徑（330h/331h）。

## 套用順序
1. 先套用 v1.65 累積整合包（或更新的合併包）。
2. 再把本包解壓到 RetroDOS 上一層整體覆蓋（RetroDOS.exe +
   engines\ 內 13 個引擎）。
3. 預設 MidiInDevice=None，不開啟任何輸入裝置，現有行為完全
   不變。要用鍵盤才需在 F2 選裝置。

## 使用
- 選單選遊戲 → F2 → 「MIDI 輸入裝置（鍵盤）」列（在 MIDI 輸出
  裝置列下方）←→ 選你的 USB MIDI 鍵盤／介面輸入；第一項
  None（預設，不開啟），其後是系統全部 MIDI In 裝置。
- 設定存 RetroDOS.ini 的 MidiInDevice=（逐款），啟動時以
  RETRODOS_MIDI_IN_DEVICE 環境變數傳引擎；裝置以名稱子字串
  不分大小寫比對（同 MIDI 輸出）。
- 選的裝置不在時：RetroDOS.log 與 engines\<代號>.log 都會
  明確警告，遊戲照常啟動、MIDI In 靜默，不 crash。
- 驗證看 engines\<代號>.log：`mpu401: MIDI in <- <裝置名>`；
  結束時 log 有 rx bytes / dropped / errors 統計。

## 實作
- 前端 `src/RetroDOS.cpp`：Game.midiIn（預設 "None"）、ini
  MidiInDevice、midiInDevices()（None + midiInGetNumDevs 列舉）、
  F2 第 3 列下拉（17 列，繁英標籤）、launch env + log、F1 說明
  繁英同步。
- 引擎 `runtime/sound.c`（`tools/sync_midi_in.py` 同步 17 份
  副本：pal/prince2/angel/angel2/battleeu/magic/magic2/fd/dks/
  4r3/uk/rs2/snow/dawnraid/sango2/pms/plan4；暫停/已移除的
  prince2/battleeu/pms/plan4 只同步 source、不出包）：
  - WinMM midiInOpen callback（MIM_DATA 短訊息依 status 算長度、
    MIM_LONGDATA SysEx 8×2048 buffer 回收再掛、MIM_ERROR 計數）。
  - 統一 RX FIFO 4096 bytes：ACK FEh 與外部 bytes 同一佇列、
    嚴格到達順序；C11 atomic_flag spinlock 保護（producer =
    模擬執行緒 ACK + WinMM callback 執行緒，consumer = 模擬
    執行緒 330h read；lock 內不 log 不配置）。滿了丟棄並計數，
    永不 block callback。
  - status 331h bit7：有 byte（ACK 或外部）pending 時為 0。
  - reset FFh 清 RX FIFO（舊鍵盤 bytes 不擋 ACK）；3Fh 不清。
  - sound_init 即開裝置（只 poll 331h/330h、從不先寫 command
    的 guest 也收得到）；mpu_open 亦會開（與 MIDI out 獨立，
    out=None 不影響 in）。結束 midiInStop/Reset、unprepare、
    midiInClose。
  - IRQ2：machine 只投遞一個 sound IRQ（sound_irq_number），
    改為多工 SB 優先、其次 MPU IRQ2。MPU IRQ 為 edge latch，
    僅在 MIDI In 裝置實際開啟且有外部 bytes pending 時主張；
    ACK-only 永不觸發（MIDI out 行為不變）。投遞清 latch，
    讀 byte 後仍有外部 bytes、或新 bytes 到達會 re-arm；
    只 poll status 的 driver 不會被 IRQ storm，PIC mask 擋住
    時 polling 照常工作。
  - 測試 hook：RETRODOS_MIDI_IN_INJECT="90 3C 64" 把 hex bytes
    當外部輸入排入（headless 驗證用，正式使用不設）。

## 驗證
- RX ring headless 單元測試（抽 sound.c MPU_RX 區塊原文編譯）：
  空佇列 status/read、ACK-only 不觸發 IRQ、ACK/外部交錯順序、
  IRQ latch 投遞/部分讀取 re-arm、reset flush、溢位計數、
  pthread producer vs consumer 2000 bytes 全數正確。
- 17 份 sound.c Linux gcc -c 全過；frontend + 13 個出包引擎
  Windows 交叉編譯（zig）全過（tools/build_midi_in.sh）。
- Linux headless pal：inject 3 bytes log 正確、None log 正確、
  不存在裝置 log 後照常（非 Windows 路徑）。
- Frontend Linux 截圖：F2 17 列、MIDI 輸入列顯示
  None（預設，不開啟）。

## 限制 / 待實機
- 實機待 Chang 用 keyboard 驗：選裝置、按鍵、支援 MIDI In 的
  遊戲/driver 是否收到；log 的 rx bytes 應隨按鍵增加。
- IRQ2 是 edge-latch 模型（非真硬體 level）：handler 每次只讀
  1 byte 也會 re-arm 續投；完全不讀的 handler 不會被 storm，
  bytes 留在 FIFO 等 polling。
- ACK 不觸發 IRQ2（真 MPU-401 會）；這是刻意取捨，保 MIDI
  out-only 既有行為不變，polling driver 不受影響。
- WinMM callback 內 requeue SysEx buffer（midiInAddBuffer）是
  通行做法；callback 內不做 log/配置。
- 非 Windows build 不開 MIDI In（log 說明），inject hook 除外。
- 不含任何遊戲資產。
