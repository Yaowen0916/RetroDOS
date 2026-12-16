# ReC98 對 RetroClab98 的優化研究

日期：2026-12-14（Asia/Taipei）
對象：nmlgc/ReC98（The Touhou PC-98 Restoration Project）
https://github.com/nmlgc/ReC98

## 結論先講

ReC98 對 RetroClab98（TMix / Rusty，C-Lab PC-98）**有幫助，但幫助的是方法與 PC-98 硬體知識，不是程式碼**。
ReC98 倉庫根目錄**沒有 LICENSE 檔案**（root files 只有 README、CONTRIBUTING、pc98.h 等，無 license），
第三方專案（N0zoM1z0/th04）也明載「ReC98 at the pinned revision has no license file」。
所以：**只能學概念、查硬體定義與行為，不可抄碼進 MIT 分享的 tmix-bin / RetroClab98**。
它的網站 repo（rec98.nmlgc.net）另有 CC0（部落格文字）/ AGPL-3.0（網站程式碼），與遊戲重建碼無關，不要混淆。

## ReC98 是什麼

- 目標：完美重建 ZUN 前五作東方（TH01–TH05，1997–1998，PC-9801）的原始碼，
  「完美」定義為編譯出的 binary 與原版 indistinguishable，且每個 commit 都維持。
- 不含任何原版資產，執行仍需使用者自己的遊戲檔——與 RetroClab98 分享邊界一致。
- 建置仍產出 PC-98 binary（需 Borland Turbo C++ 4.0J + TASM），**目前沒有原生 PC port**；
  debloated 分支是移植的推薦起點，anniversary 分支再修 bug、去閃爍。
- 關鍵發現：五款共用兩大函式庫——master.lib（PC-98 DOS 系統抽象層，16-bit x86 組語）
  與 Borland C/C++ runtime 4.0；TH05 中兩者占 OP.EXE 74%、MAIN.EXE 40% 程式碼。
  PMD（KAJA）音效驅動、Pi loader、SPRITE16 EGC 驅動亦為共用件，不需逐一反編譯。

## 可借鑑到 RetroClab98 的部分

### 1. PC-98 硬體定義與行為文件（最直接）
- `pc98.h` / `pc98.inc` / `planar.h` / `x86real.h`：GDC、EGC、palette、planar VRAM、
  文字/圖形面、鍵盤等暫存器與常數定義的整理方式。TMix/Rusty runtime 若有魔術數字，
  可對照其命名與分類重構（只學分類與事實，不抄碼；硬體事實本身不受著作權保護，
  但表達方式要自己寫）。
- 已知案例：TH03 強制 GDC clock 2.5MHz、TH01 EGC blit 優化、CanBe 機型 FM 晶片偵測問題——
  這類「機型差異 landmine」清單，對 RetroClab98 的 GDC/YM2608 行為校準有參考價值。

### 2. 共用函式庫辨識（coverage 經濟學）
- ReC98 先辨識 master.lib / Borland runtime / PMD，整塊跳過，工作量直接砍半以上。
- 對應 RetroClab98：TMix/Rusty 共用 C-Lab 驅動與 runtime 時，維持「共用層只修一次、
  兩款同步」的紀律（fix7 CAPS、fix8 Alt+Enter 已是此模式）；未來若加第三款 C-Lab，
  先盤點共用驅動簽名，再談遊戲邏輯。

### 3. 分支紀律：原版 / debloated / anniversary
- master = 原版行為不動；debloated = 只去 bloat 與 landmine、保留 bug/quirk；
  anniversary = 再修 bug、去閃爍。移植從 debloated 起步。
- 對應 RetroClab98：把「原版語意」與「現代改善」（濾鏡、邊條、金手指、速度）分層記錄，
  每個改善標明屬於哪一類（bloat / bug / quirk / landmine），避免改善時誤改原版手感。
  這與 RetroDOS 的 F11/F12 分離、原版鍵位還給遊戲是同一精神。

### 4. 移植光譜的取捨（2025 portability 系列）
- ReC98 明確拒絕「預設好的模擬器假裝 port」，也拒絕為了 recomp 而 recomp；
  路線是先把程式碼重構成可攜，再原生移植，選單/過場可重寫、遊戲邏輯保留。
- 對 RetroClab98 的啟示：現行 rusty-bin 式 native recompilation 已在光譜正確位置；
  不必為了「更原生」重寫遊戲邏輯，改善應集中在 runtime 層（輸入、呈現、聲音路由）。

### 5. 聲音驅動抽象
- PMD（FM）/ MMD（MIDI）以軟體中斷統一介面 `snd_kaja_interrupt()` 路由，
  TH04/05 再加 PC speaker fallback。
- 對應：C-Lab 兩款的 YM2608/ADPCM 路徑若要加 MIDI 路由或 fallback，
  可學「單一路由點 + 模式切換」的結構（概念），實作自己寫。

### 6. 建置與驗證紀律
- 每 commit 維持 bit-perfect、Tup 建置、研究部落格逐項記錄發現。
- 對應：RetroClab98 已有 golden sweep / difftest 方向；可再加「每版更新包附行為變更清單
  + 實機重測點」，就是目前 fix 包說明的做法，維持即可。

## 不適用 / 不要做的

- 不要抄 ReC98 程式碼（無授權）、不要抄 master.lib 原始碼（第三方權利）、
  不要引入 Borland 工具鏈產物。
- ReC98 的 bit-perfect 目標對 RetroClab98 過重：我們是 recompilation + 現代改善，
  不是原始碼重建；學其文件紀律即可，不必追求 binary 一致。
- 東方五作的 PMD/MMD 與 C-Lab 驅動不同，聲音部分只能學結構，不能假設協定相同。

## 建議下一步（若 Chang 授權）

1. 對照 pc98.h 分類，盤點 tmix-bin/rusty-bin runtime 的 GDC/EGC/palette 魔術數字，
   產出命名對照表（純文件，不改行為）。
2. 把 fix7/fix8 等改善依 bloat/bug/quirk/landmine 分類補進 README，
   之後每個 fix 包沿用。
3. 未來第三款 C-Lab intake 時，先做共用驅動簽名盤點表。

致謝：nmlgc 與 ReC98 貢獻者（PC-98 研究與文件）；karmasugar（rusty-bin，RetroClab98 基礎）。
