# RetroClab98 runtime 魔術數字命名對照

日期：2026-12-14（Asia/Taipei）

目的：借 ReC98 的「先分類、再命名」方法，盤點 TMix/Rusty runtime
（`rusty-port/tmix-bin/runtime` 與 `rusty-port/rusty-bin/runtime`）的魔術數字。
**只學分類與硬體事實，不抄 ReC98 程式碼**（該專案無 LICENSE）；
下表名稱是本專案自己的表達，作為日後重構時的命名依據。本次不改行為。

## 盤點結果

兩棵 runtime 各 24 個檔案：**18 個完全相同，6 個分歧**
（`bios.c`、`dos.c`、`main.c`、`pc98.c`、`rt.c`、`rt.h`）。
相同檔案包含 `video.c`、`display.c`、`sound.cpp`、`input.c`、`cheats.c`——
也就是顯示、聲音、輸入、金手指已是共用層；分歧集中在啟動鏈與 PC-98 主機層。
日後修共用層只修一次、兩棵同步；改分歧檔必須註明哪一款、為什麼。

十六進位常數密度最高的檔案：`interp.c`（291，多為 x86 opcode，屬指令集事實，
不需逐一命名）、`pc98.c`（TMix 141 / Rusty 89）、`video.c`（105）、`dos.c`（91）。
真正需要命名的是 I/O port、VRAM 位址、BIOS/驅動中斷號這三類。

## 建議命名（依類別）

### 顯示：GDC / GRCG / EGC / palette（`video.c`）
| 現值 | 出現處 | 建議名 |
|---|---|---|
| 0xA8000/0xB0000/0xB8000/0xE0000 | plane 位址換算 | `VRAM_PLANE_B/G/R/E_BASE` |
| 0x8000 | PLANE_SIZE（已有名） | 保留 |
| 0xA2 / 0xA0 | GDC command / parameter | `GDC_PORT_CMD` / `GDC_PORT_PARAM` |
| 0xA4 / 0xA6 | GDC status / 顯示頁 | `GDC_PORT_STATUS` / `GDC_PORT_PAGE` |
| 0x7C / 0x7E | GRCG mode / tile | `GRCG_PORT_MODE` / `GRCG_PORT_TILE` |
| 0x4A0–0x4AF | EGC 暫存器列 | `EGC_PORT_BASE`（index = (port-0x4A0)>>1） |
| 0xA8/0xAA/0xAC/0xAE | palette index/G/R/B | `PALETTE_PORT_INDEX/G/R/B` |
| 0xA9 | 漢字 ROM 讀寫 | `KANJI_ROM_PORT` |
| 0x6A | 系統埠（EGC 許可/模式） | `SYSTEM_PORT_6A`，值 0x04–0x07 另名 `EGC_MODE_*` |
| 0xA0000 / 0xA2000 | 文字 VRAM code / attribute | `TEXT_VRAM_CODE` / `TEXT_VRAM_ATTR` |
| 0x46800 | FONT.ROM 緩衝大小 | `FONT_ROM_SIZE` |

### 主機層：PIC / PIT / 鍵盤 / 搖桿 / 音效板（`pc98.c`）
| 現值 | 出現處 | 建議名 |
|---|---|---|
| 0x00/0x02、0x08/0x0A | master/slave PIC | `PIC_MASTER_CMD/MASK`、`PIC_SLAVE_CMD/MASK` |
| 0x71/0x73/0x75/0x77 | PIT channel/control | `PIT_PORT_CH0..` / `PIT_PORT_CTRL` |
| 2457600 | PIT_CLOCK（已有名） | 保留；註明機型 clock 差異是 landmine |
| 0x30 / 0x32 | 鍵盤 data / PPI port C | `KEYBOARD_PORT_DATA` / `PPI_PORT_C` |
| 0x7FD9 / 0x7FDD | 搖桿 data / strobe | `JOYSTICK_PORT_DATA` / `JOYSTICK_PORT_STROBE` |
| 0x188–0x18E | FM 音效板暫存器 | `FM_PORT_BASE`（board 86/26 分流另註） |
| 0xA460 | 86 板 mask/偵測 | `BOARD86_PORT_MASK`；0x40/0x41 偵測值是 landmine，註解已載明 |
| 56.4206 / 440 | FRAME_RATE / LINES_PER_FRAME（已有名） | 保留 |

### BIOS / 驅動中斷（`bios.c`）
| 現值 | 意義 | 建議名 |
|---|---|---|
| INT 18h | PC-98 BIOS | `INT_PC98_BIOS` |
| INT 60h | PMD 音樂驅動 | `INT_PMD` |
| INT 63h | PDR | `INT_PDR` |
| INT 64h | PPSDRV | `INT_PPSDRV` |
| INT DCh | 主控台 | `INT_CONSOLE` |
| 0x0400/0x0800 | PMD/PPS buffer paragraphs（已有名） | 保留 |

### 輸入與金手指（已命名良好，維持）
- `display.c` 已有 `PC98_RETURN/Z/X/UP/LEFT/RIGHT/DOWN/F1/F10` 掃描碼命名；
  散在 `pc98.c` 搖桿段的 0x43/0x46/0x48/0x4B、0x29/0x2A/0x34/0x1C 應改用同一組名，
  這是本次盤點最值得先做的一處（同一事實兩種寫法）。
- `cheats.c` 43 個 define 已完整命名兩款的血量/MP/物件位址，維持；
  日後第三款 intake 時照此格式新增，不共用位址。
- `input.c` 的 `EVENT_GODMODE/MPMAX/STAGECLEAR/SPEEDRESET`（0xF0–0xF3）維持。

### 不命名
- `interp.c` 的 opcode/ModRM 常數、`dos.c` 的 PSP 欄位偏移（0x02/0x16/0x2C/0x80…）
  與 DOS 功能號：屬規格事實，註解已足夠，逐一命名反而難讀。
- FNV hash 常數、位元反轉 magic（`video.c` 0x01020408…）：演算法常數，保留。

## 套用原則
1. 先做 `pc98.c` 搖桿掃描碼共用命名（零行為變化，可 golden sweep 驗證）。
2. port 名稱在下次碰到該檔案的 fix 時順手套用，不為命名單獨發版。
3. 每次套用後兩棵 runtime 同步，diff 檢查 18 個相同檔仍相同。

致謝：nmlgc 與 ReC98 貢獻者（分類方法與 PC-98 研究）；karmasugar（rusty-bin）。
