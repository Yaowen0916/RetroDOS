# 第三款 C-Lab intake 共用簽名盤點表

日期：2026-12-14（Asia/Taipei）

借 ReC98 的共用函式庫辨識經濟學：新款 C-Lab 遊戲進 RetroClab98 前，
先盤點它與 Rusty/TMix 共用的驅動與 runtime 簽名，共用的整塊沿用，
只處理真正不同的部分。不抄任何第三方程式碼；簽名指檔案名、進入點、
中斷號、port 行為這類可觀察事實。

## 已知共用簽名（Rusty / TMix 實測）

| 項目 | Rusty | TMix | 共用？ |
|---|---|---|---|
| 進入點 | `BOOT.COM`（驅動+logo+遊戲） | `TM.EXE` 直接 | 否，逐款確認 |
| 音樂驅動 | PMD INT 60h（舊版寫 0x41 偵測） | PMDB2 INT 60h（寫 0x40） | 是，偵測值不同是 landmine |
| PPSDRV | INT 64h | INT 64h | 是 |
| PDR | INT 63h | INT 63h | 是 |
| BIOS/主控台 | INT 18h / INT DCh | 同 | 是 |
| 顯示 | 640x400 planar、GDC/GRCG/EGC | 同 | 是（`video.c` 兩棵相同） |
| 聲音 | YM2608 + ADPCM、IRQ 12 | 同 | 是（`sound.cpp` 相同） |
| 輸入 | 鍵盤掃描碼、搖桿 7FD9/7FDD | 同 | 是（`display.c`/`input.c` 相同） |
| 金手指位址 | JO 段 0x06E7 起 | TM 段 0x0885 起 | 否，逐款定位 |
| runtime 分歧檔 | bios/dos/main/pc98/rt | 同左 | 啟動鏈差異集中於此 |

## 新款 intake 檢查順序

1. **檔案清單**：進入點是 BOOT.COM 式鏈還是單一 EXE？驅動檔名
   （PMD/PMDB2/PPSDRV/PDR）與版本，logo 程式名（CLABLOGO 類）。
2. **驅動簽名**：INT 60h/63h/64h 是否被遊戲或驅動接管；
   音效板偵測寫入值（0x40/0x41 類 landmine 先查）。
3. **顯示簽名**：GDC 模式、400 line、EGC 使用與否、palette 寫法；
   與 `video.c` 現行路徑比對，相同就沿用。
4. **輸入簽名**：鍵盤掃描碼表、搖桿 strobe 用法、原版暫停/選單鍵；
   先查手冊/說明檔，不猜映射。
5. **聲音簽名**：FM 板型（26/86）、ADPCM 使用、IRQ；MIDI 有無。
6. **金手指定位**：血量/MP/生命/時間/物件表，照 `cheats.c` 命名格式新增；
   CAPS 無敵+MP 合一、F8 單次 MP、F12 清敵是否適用逐款確認。
7. **改善分類**：每個改動標 bloat/bug/quirk/landmine（見 README 分類節），
   原版手感（速度、跳躍、選單語意）不動。
8. **驗證**：headless boot 到標題與遊戲內、golden sweep 對照、
   真 Windows 重測點寫進更新包說明；不宣稱未實測的完成。

## 邊界
- 只用 Chang 自己的遊戲檔，私人研究；分享只給轉換工具，不含資產。
- 第三方專案（ReC98 等）只學方法與硬體事實，不抄碼。
- 新款是否開工由 Chang 決定；本表只是備好流程。
