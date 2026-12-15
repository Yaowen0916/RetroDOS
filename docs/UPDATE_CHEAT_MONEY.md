# RetroDOS 金錢 max 金手指盤點（2026-12-15）

Chang：「如RPG遊戲請嘗試尋找金錢max的金手指 補充 因為不少遊戲沒法啟動」
＋「Intake的都加入吧 順便找金手指」。F12/LT 統一資源、CAPS/RT 無敵。

## 已有金錢 max（source 證據，不重做）
RICH2 大富翁2、SWDA 楓之舞、SWD2 軒轅劍貳、YMD 妖魔道、DOR 失落的封印、
MG1/MG2 魔神戰記1/2：F12 金錢 65535（+經驗），CAPS 無敵 HP/MP 回滿。
PAL 仙劍：F12 金錢 max（DS 簽名未現時 pending），CAPS 未定位。
UK 聊齋：F12 輸入原版密技 3951420（chiuinan：增加金錢武力），CAPS 未定位。
ANGEL/ANGEL2 天使帝國1/2：原版秘技序列（1 代小鍵盤 88224646+A 後
O/F2/F3/F4/F5/F10；2 代小鍵盤 135+SWF 後 CapsLock+F1..F10，含人物編輯/
全滅全滿/跳關），無金錢系統需求，CAPS/F12 送秘技序列。

## 非金錢款（資源已定位或無金錢）
PEVIL 魔道子 彈藥/命、DIF/DIF2 炸彈/命/血、AIR 武器/命、RS2 能量、
SANGO2 CAPS 無敵+F12 傷害1/5、4R3 四川省3 麻將對消無金錢、
DAWNRAID 拂曉攻擊 射擊無金錢（F12 仍 placeholder）。

## 本次新增：SNOW 魔法公主大冒險 F12 金錢全滿
證據：SNOWDATA.DAT（248B 初始資料）與 SNOW0000.SAV 同頭結構
words [255,255,255,255,100,100,100,15,1100,0...]；headless 跑到地圖
22000 幀 dump guest memory，該 64B 簽名全記憶體唯一，位於
load_seg+2B31h:0008h；1100 為唯一金錢量級初始值（ITEM.DAT 價格約 250，
100/15 為能力值量級；遊戲有商店/賣錢，PTT 攻略討論可證）。
實作：F12/LT 寫 FFFFh，gate=前四 word 皆 255，未載入時 deferred 不亂寫；
log 印舊值供驗證。CAPS 無敵仍未定位（誠實 no-op）。
驗證：Linux headless 6000 幀，F12@5600 → deferred 後
「cheat: F12/LT money 1100 -> 65535 (SNOW seg 3341h:0018h frame 5691)」，
dump 該位址 = 65535。待 Chang 實機開狀態/商店畫面確認顯示值。

## 未定位（不猜位址，附查到的修改碼/卡點）
- FD 炎龍騎士團：金錢 16-bit（巴哈洗錢文：超過 65535 歸零）；一代無公開
  存檔修改位址，開場對話長、headless 未推進到商店/戰鬥地圖，無法 diff。
- MAGIC 魔法世紀：MAGIC0-6.DAT 為單位記錄（byte 欄位），金錢不在其中；
  headless 11000 幀 90 秒未跑完（對話 poll 慢），dump 未取得。
- MAGIC2 魔法世紀2：顏色密碼需滑鼠點選，headless 未進遊戲本體 diff；
  網路無金錢修改碼（搜尋結果皆魔神戰記2，勿混）。
- DKS 魔武王：金錢 16-bit（chiuinan 攻略：超過 65535 歸零；序章寶箱可
  重複拿錢）；記錄檔 LBR3 為進行度，滑鼠主操控，headless 未進可 diff
  的商店/狀態畫面。
- SNOW CAPS 無敵、PAL CAPS、UK CAPS：HP/MP 位址未定位，維持提示。

## F1 同步
前端 F1 金手指段改逐款誠實版（RPG 金錢全滿／天使・聊齋原版秘技／
未定位顯示提示／魔法公主 F12），RetroDOS.cpp 已改並重建前端驗證字串入 exe。

## 交付
RetroDOS-金錢金手指累積更新-20261215.zip（proactivity/）：
RetroDOS.exe（F1 同步）+ engines/snow.exe（F12 金錢）+ 說明。
無遊戲資產、無 pdb。最後套用（在 v1.65 與今日 4:3 累積包之後），
只換這兩個檔，不動 GAME/Info/ini，標題/4:3 不回退（同 source 建置）。
未驗證：真 Windows、SNOW 商店顯示值、長線存讀檔。
