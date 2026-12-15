# RetroDOS PAL 音效 DMA/佇列/MIDI 修復（2026-12-15）

Chang 授權繼續：SB DMA XMS 位址翻譯、host queue 降 48ms、
timestamped MIDI scheduler，借鑑 SDLPAL 概念不複製 code。

## 變更（pal/runtime/machine.c、sound.c、rt.h）
1. **XMS EMB 物理基址 + DMA 翻譯**：EMB alloc 時緊密 first-fit
   指派物理基址（4MB 起，1-4MB 預留 lock 對齊搬移空間），
   lock 回傳真基址（舊假公式 0x100000+handle*0x10000 與
   >64KB 區塊重疊）；lock 時未對齊基址搬到 64KB 對齊、
   <16MB 的 span（SB DMA 不能跨 64KB page，驅動會拒播跨界
   樣本；但 alloc 時全對齊會因遊戲抓走全部 XMS 的 15340KB
   EMB 溢出 span，實測 crash，故對齊只在 lock 做）。
   `xms_dma_read8/write8` 逐 byte 翻譯，sound.c DMA 讀取與
   E2h 識別寫入都走翻譯，不再 `& 0xFFFFF` 遮罩。
2. **音訊佇列 48ms**：預設 260→48ms、高水位 +16ms、渲染
   chunk 2048→512 samples（11.6ms）；starve 升檔 +24ms
   上限 192ms，8 秒無 starve 回降 -12ms 到 floor（舊版
   只升不降到 450ms）；PAL_AUDIO_BUFFER_MS 設 floor+起點
   （24-500）。MIDI 模式也啟用 audio pacing（舊版 mpu_live
   豁免；timestamped scheduler 已接管送出時機，pacing
   sleep 不再造成 MIDI burst，反而讓 SFX 對齊畫面/音樂）。
3. **MIDI lead 對齊**：scheduler lead 100→48ms，
   PAL_MIDI_LEAD_MS 可調 16-200；guest timestamp queue +
   QPC + timeBeginPeriod(1) 維持。**未恢復 arrow catch-up**
   ——v1.62 版曾因片頭 guest 時間幾乎全靠人工推進被退回
   （UPDATE_PAL_REVERT_SFX_IRQ7.md），本次查證後不重蹈。

## 驗證
- 合成 guest COM（XMS alloc 64KB → move 樣本到 EMB offset
  1FFCh → lock → SB DMA1 播放）：log「SB DMA reading XMS
  EMB at phys 401ffc」，WAV peak 18982；修改前 baseline
  同程式讀 conventional 垃圾 peak 6414。
- SDL dummy MIDI 模式 3000 幀：buffer 48ms，frame 8 starve
  升 72ms，之後回降 60→48ms；pacing guest/host lead 約
  0ms；尾佇列估計 2030 samples（46ms）；dropped 0。
- Headless 16000 幀 scripted 對話：exit 0、MIDI noteon
  4627（與舊紀錄一致）、unknown ports 0。
- Windows pal1.exe zig PE32+ GUI 463,872 B，含新字串。

## 誠實未驗 / 既有回歸
- 實機 SC-8850 聽測待 Chang，不宣稱對話箭頭卡頓已解。
- **敲頭 SFX 目前 headless 未觸發**（16000 幀 sb-bytes=1，
  只有探測 byte；FM/MIDI 兩模式皆然），修改前 baseline
  同腳本同結果——是本次修改前既有的 SFX 觸發回歸
  （Dec-14 knockdelay 紀錄 sb-bytes=3398、IRQ7 已在），
  與 DMA 翻譯無關，建議另案追 SOUNDER 初始化差異
  （舊 log far call 33c8:0744、DSP writes 23；現 17）。

## 交付
RetroDOS-PAL音效DMA佇列MIDI累積更新-20261215.zip
（sha256 410716aa…；只換 engines/pal1.exe + 說明，
解壓到 RetroDOS 上一層、最後套用，勿再套舊 PAL 小包）
