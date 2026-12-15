# RetroDOS v1.65 累積整合包（2026-12-15）
單一包取代 v1.54–v1.64 與昨晚所有小包；解壓到 RetroDOS 上一層覆蓋，勿進 GAME\，勿再套舊包。
內容：frontend v1.65 + 24 非暫停引擎 + SDL3×2 + 說明 + 支援清單；無遊戲資產/封面/字型。
本版新做：SSF2T 外部引擎佔位全移除（前端目錄/F1/F2/偵測/啟動、GameDB、zip 皆無；舊 ssf2t 目錄請使用者自行刪）；CRT 五參數引擎端實作（共用 filters.c 同步 29 份 DOS runtime，RETRO_CRT_*，曲率 k=%*0.18 (1+k) 正規化，單元測試 diff 33041/36864 bytes）；雙語 zh-TW/EN（F3 切換、ini Language=，選單/F2 標籤/頁尾英譯，遊戲名與 F1 長文維持繁中）；GameDB 補 SANGO2、刪 SSF2T，validate PASS、gen_f1 --check PASS（30 行）。
含既有：ANGEL2 active、天使帝國 4:3/滑鼠/搖桿、PAL IRQ7/死區/邊條咖啡 26,17,11 pilot、SANGO2 v1.64、標題逐款（24/24 exe 內 UTF-8 驗）、DOS/V L1（ANGEL2/SANGO2 未同步）、F2 ←→、新 UI。
未修誠實註記：PAL 對話 MIDI 卡頓、敲頭 XMS/DMA+host 佇列未修；KOEI KOUKAI→SAN3→SAN4PK、ETIN 未 intake。
驗證：全 PE MZ/PE、前端 exe 無 SSF2T 字串、24 引擎皆含 5 個 RETRO_CRT、Linux 前端 --list 30 款無 SSF2T。實機待驗見包內說明。
zip: RetroDOS-v1.65-累積整合包-20261215.zip 14353680 bytes sha256 bc551367e4fbb88c…
