# RetroDOS intake 五款加入（2026-12-15）

Chang 授權「Intake的都加入吧 順便找金手指」，RPG 找金錢 max。

## 加入清單
- KOUKAI 大航海時代：新 engine koukai.exe（sango2 runtime fork），detect ALLHAN.16P，program KOEI.COM。
- SAN3 三國志3：san3.exe，detect HEXIKKI.DAT，KOEI.COM。
- SAN4PK 三國志4威力加強版：san4pk.exe，detect PKSAN4.VER，SAN4.COM。
- ETIN 倚天屠龍記：etin.exe，detect/program ETIN.EXE。
- BATTLEEU 坦克大決戰：解暫停，detect 改 EURMAP.GDV（europe 版與舊版皆有），
  engine 自動鏈：有 TANKTTL.EXE 走舊鏈，否則 europe 鏈 TITLE.EXE,TANK.EXE。

共同規格：視窗 4:3、全螢幕中央 4:3 兩側咖啡 26,17,11、視窗標題對應遊戲名、
F11 濾鏡、Alt+Enter 全螢幕、F12 資源金手指鍵位、CAPS 無敵鍵位（有定位才生效）。
手把中性映射：方向鍵、A/Y=Enter、B=Esc、X/RB=Space、LB=F11、RT=CAPS、LT=F12。

## headless 自驗（Linux，標題目視確認）
- KOUKAI：KOEI.COM→FMDRV.COM（TSR）→OPEN.EXE 標題「大航海時代」船圖正確、
  OPL 音樂播放、開場對話→MAIN.EXE 原版密碼畫面（手冊密碼，未繞過）。
  截圖 koukai/work/title.png、m3000.png（密碼畫面）。
- SAN3：OPEN 開場動畫→MAIN.EXE（LZ91 變體，guest stub 自解）→原版密碼畫面。
  截圖 san3/work/k12000.png。INT33 range 0..640/40..440 實測。
- SAN4PK：SAN4.COM→FMDRV→GRPDRV→OPEN 開場→MAIN.EXE（333649B、5733 relocs）
  →原版密碼畫面。截圖 san4pk/work/k7000.png。
- ETIN：直啟進遊戲（客棧場景）、Esc 選單（談話/動作/物品/狀態/系統）、
  狀態畫面（生命/武力/內力）。選單上下靠數字鍵盤 kp2/kp8、確認靠滑鼠左鍵。
  截圖 etin/work/key-esc.png、st-click.png。
- BATTLEEU europe 版：TITLE→TANK 選單（陣營/選關密碼/離開），F12 四 pattern
  全命中（08a55h/08bd1h/0c02fh/0c715h）。截圖 battleeu/work/europe-final.png。

## runtime 修復（四款新 engine 同步）
1. mount_strip 長度硬編碼改 strlen。
2. EGA palette：VGA BIOS EGA 64 色模擬，KOUKAI 標題色票與 DOSBox 截圖一致；
   text_mode 排除 mode 0Dh-13h；planar defaults 擴及 0D/0E/0F/11。
3. HLT：由 exit(2) 改等中斷續跑。
4. INT3=INT21 dispatch：FMDRV 把 INT21 vector 複製到 INT3 呼叫 DOS。
5. LEFT_FRAME stack rebase：mov ss 後 mov sp,imm 時 rebase entry stack。
6. IRQ return IP：poll 前設 int_return_ip 為當前 IP（FMDRV INT8 handler
   longjmp 回 old handler 時 stale IP 跳進資料的根因）。
7. LZ91 預解壓失敗 fallback 原生 MZ 載入，guest stub 自解（SAN3 MAIN）。
BATTLEEU 為舊 fork，未同步 1-7（europe 版目前能跑，不貿然全同步）；
僅同步 F11/F12/Alt+Enter/europe 鏈/setenv Windows shim。

## 金錢 max 金手指：誠實結果
- KOUKAI/SAN3/SAN4PK：**未定位**。三款 headless 只到 MAIN 原版密碼畫面，
  未進主遊戲，無法做 guest memory diff；網路（chiuinan 等）無 DOS 版
  金錢位址可用。F12/CAPS 誠實 no-op + log，不猜位址。
  Chang 若以手冊密碼進主遊戲後，可再做 memory diff 定位金錢/資金。
- ETIN：**未定位，疑無金錢系統**。狀態畫面只有生命/武力/內力，
  網路資料稱物品無法買賣。F12/CAPS 誠實 no-op。
- BATTLEEU：無金錢概念。F12 已定位+驗證：掃 guest memory 找 europe
  TANK.EXE 修改碼 pattern（檔案中唯一），NOP 命/空襲/坦克SHL/城堡SHL
  的 dec，原檔不動；舊 SHOWTANK.EXE 無 pattern，誠實 no-op。

## GameDB / F1 / Info
- GameDB 五款 status=active、engine/launch/capabilities/validation 依實測更新，
  f1 include=true；validate_gamedb PASS（44 games，DOS/active 29）。
- F1 清單加四行、BATTLEEU 去（暫停）；gen_f1 --check PASS（34 lines exact）。
- Info 模板五款隨包（proactivity/gamedb-info/RetroDOS-Info/ 既有查核版）。

## 套用順序
v1.65 累積整合包 → MIDI-In → 4:3 → PAL/SANGO2/DFORCE → **本包最後套用**。
本包前端由現行 source（含 MIDI-In/4:3）建置，含新五款清單；
若與前包前端衝突以本包為準，不會回退 MIDI-In/4:3。
包內無遊戲資產；遊戲檔案自備放 GAME\<CODE>\。

## 未驗事項
- 實機 Windows 五款皆未驗（僅 PE 簽章與 headless）。
- KOEI 三款主遊戲（密碼後）、存讀檔、戰鬥、結局未驗；KOUKAI 滑鼠分類
  依同系列推定 native，未實測。
- ETIN 存讀檔/戰鬥/結局未驗；BATTLEEU 實際作戰關卡未驗（只到選單+F12 patch）。
- 金錢 max 四款未定位（見上），勿宣稱已解。
