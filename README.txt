RetroDOS v1.67 — DOS / X68000 recompilation launcher
====================================================

[繁體中文]
一個選單、多款原生重編譯（recomp）遊戲；不是模擬器。
RetroDOS 不含任何遊戲檔案，請自備合法副本。

目錄（根目錄保持乾淨）
  RetroDOS.exe        選單前端（F1 說明 / F2 設定 / F3 語言 / F5 重新掃描）
  SDL3.dll            前端與 DOS 引擎需要
  RetroDOS.ini        設定（自動產生）
  engines\            各遊戲引擎（含 SDL3.dll；bubble.exe 不需要 SDL3）
  GAME\<代號>\        你的遊戲檔案，每款一個子目錄，放好按 F5
  Info\               封面 <代號>.jpg + 介紹 <代號>.ini（自放）
  saves\<代號>\       DOS 遊戲存檔（不改原始檔案）

操作
  ↑↓ 選擇、Enter 啟動、直接打字搜尋、PgUp/PgDn 翻頁、Esc 清除搜尋／離開
  F3 循環語言：繁體中文 → English → 日本語（記在 RetroDOS.ini）
  F2 逐款設定：音樂來源、MIDI 裝置、濾鏡、滑鼠、手把、金手指
  直接啟動：RetroDOS -PAL（代號不分大小寫）
  標「暫停」的遊戲目前不能玩；「缺媒體」就是還沒放檔案。

泡泡龍 X68000（BUBBLE，新加入）
  把你自己的 Bubble_Bobble.HDF 放進 GAME\BUBBLE\，按 F5，選單選
  「泡泡龍 X68000」Enter 啟動。不用解壓 HDF，也不用把 HDF 放 exe 旁。
  這是 X68000 版原生重編譯引擎（engines\bubble.exe），不是模擬器，
  也不用 RetroX68K 掛碟；殼層沒有 DISK 頁。
  遊戲中 Ctrl+Tab 開殼：VIDEO / SOUND / CONTROL。
  FM 是預設音樂加音效；MIDI 要在殼 SOUND 頁選 MIDI 並指定
  output device 才會輸出，沒指定就不送。設定記在 engines\bubble.ini。
  操作：Space 投幣、Enter 開始；1P 方向鍵移動、Z 跳、X 吹泡泡；
  2P WASD 移動、F 跳、G 吹泡泡；Xbox 手把可用；P 暫停、F11 全螢幕。
  想換 MIDI 曲目，把 bbobble.mid 放 GAME\BUBBLE\（沒放用內嵌曲目）。

更新包用法
  解壓到 RetroDOS 的上一層，讓 RetroDOS\ 整體覆蓋合併；
  不要只覆蓋 engines\。遊戲、存檔、設定不會被覆蓋。
  本包是累積包（含 v1.66 三語言殼與先前修正），舊修正包不要再裝。

致謝前人：karmasugar（rusty-bin）、sp00nznet（m68krecomp，
MIT，X68000 lift 工具）、SDLPAL 團隊（仙劍引擎）、
neetan（RetroX68K）、gaolay（MMDSP 介面概念）。
私人研究與保存用途，非商業。

------------------------------------------------------------

[English]
One menu, many native recompilation (recomp) games; not an emulator.
RetroDOS ships no game files. Bring your own legal copies.

Layout (keep the root clean)
  RetroDOS.exe        Menu frontend (F1 Help / F2 Settings / F3 Language / F5 Rescan)
  SDL3.dll            Needed by the frontend and DOS engines
  RetroDOS.ini        Settings (created automatically)
  engines\            Game engines (incl. SDL3.dll; bubble.exe needs no SDL3)
  GAME\<CODE>\        Your game files, one folder per game; press F5 after adding
  Info\               Cover <CODE>.jpg + info <CODE>.ini (your own)
  saves\<CODE>\       DOS game saves (originals untouched)

Controls
  Up/Down select, Enter launch, type to search, PgUp/PgDn page,
  Esc clears search / quits.
  F3 cycles language: Traditional Chinese -> English -> Japanese
  (saved in RetroDOS.ini).
  F2 per-game settings: music source, MIDI device, filter, mouse,
  gamepad, cheats.
  Direct launch: RetroDOS -PAL (code is case-insensitive).
  "Paused" games cannot be played yet; "Missing files" = no files yet.

Bubble Bobble X68000 (BUBBLE, new)
  Put your own Bubble_Bobble.HDF in GAME\BUBBLE\, press F5, select
  Bubble Bobble X68000 and press Enter. No need to extract the HDF,
  and no need to put it beside the exe.
  This is a native recompilation engine for the X68000 version
  (engines\bubble.exe), not an emulator; no RetroX68K disk mounting,
  and the shell has no DISK page.
  In game, Ctrl+Tab opens the shell: VIDEO / SOUND / CONTROL.
  FM music and sound effects are the default. MIDI is sent only when
  you select MIDI and designate an output device in shell SOUND;
  with no device designated, no MIDI is sent. Settings are kept in
  engines\bubble.ini.
  Play: Space coin, Enter start; 1P arrows move, Z jump, X blow;
  2P WASD move, F jump, G blow; Xbox pad supported; P pause,
  F11 fullscreen.
  To use your own MIDI track, put bbobble.mid in GAME\BUBBLE\
  (otherwise the embedded track is used).

Updating
  Extract over the parent folder so RetroDOS\ merges as a whole;
  do not overwrite only engines\. Games, saves and settings stay.
  This is a cumulative package (includes the v1.66 trilingual shell
  and earlier fixes); do not install older fix packages after it.

Thanks to predecessors: karmasugar (rusty-bin), sp00nznet
(m68krecomp, MIT, X68000 lift tool), the SDLPAL team (PAL engine),
neetan (RetroX68K), gaolay (MMDSP interface concept).
Private research and preservation use, non-commercial.

------------------------------------------------------------

[日本語]
一つのメニューで複数のネイティブ再コンパイル（recomp）ゲーム。
エミュレータではありません。ゲームファイルは含まれません。
各自の合法コピーをご用意ください。

構成（ルートはきれいに）
  RetroDOS.exe        メニュー（F1 ヘルプ / F2 設定 / F3 言語 / F5 再スキャン）
  SDL3.dll            フロントエンドと DOS エンジンに必要
  RetroDOS.ini        設定（自動生成）
  engines\            各ゲームエンジン（SDL3.dll 含む。bubble.exe は不要）
  GAME\<コード>\      ゲームファイル。1 本ごとにフォルダ、入れたら F5
  Info\               ジャケット <コード>.jpg + 紹介 <コード>.ini（各自用意）
  saves\<コード>\     DOS ゲームのセーブ（元ファイルは変更しません）

操作
  ↑↓ 選択、Enter 起動、直接入力で検索、PgUp/PgDn ページ、
  Esc 検索クリア／終了。
  F3 で言語切替：繁體中文 → English → 日本語（RetroDOS.ini に保存）。
  F2 ゲーム別設定：音楽ソース、MIDI 機器、フィルター、マウス、
  パッド、チート。
  直接起動：RetroDOS -PAL（コードの大文字小文字は問いません）。
  「一時停止」はまだ遊べません。「ファイルなし」は未配置です。

バブルボブル X68000（BUBBLE、新規追加）
  自分の Bubble_Bobble.HDF を GAME\BUBBLE\ に入れ、F5 を押し、
  バブルボブル X68000 を選んで Enter。HDF の展開も、exe の隣に
  置く必要もありません。
  X68000 版のネイティブ再コンパイルエンジン（engines\bubble.exe）
  で、エミュレータではありません。RetroX68K のディスク装着は不要、
  シェルに DISK ページはありません。
  ゲーム中 Ctrl+Tab でシェル：VIDEO / SOUND / CONTROL。
  FM 音楽と効果音が標準です。MIDI はシェル SOUND で MIDI を選び、
  output device を指定した時だけ出力されます。指定がなければ
  送られません。設定は engines\bubble.ini に保存されます。
  操作：Space コイン、Enter スタート。1P 矢印キー移動、Z ジャンプ、
  X 泡。2P WASD 移動、F ジャンプ、G 泡。Xbox パッド対応。
  P 一時停止、F11 全画面。
  MIDI 曲を替える場合は bbobble.mid を GAME\BUBBLE\ へ
  （なければ内蔵曲を使います）。

アップデート
  親フォルダへ展開し RetroDOS\ 全体を上書きマージしてください。
  engines\ だけを上書きしないでください。ゲーム、セーブ、設定は
  そのまま残ります。本パッケージは累積版です（v1.66 三言語シェルと
  以前の修正を含む）。古い修正パッケージは後から入れないでください。

先人への感謝：karmasugar（rusty-bin）、sp00nznet（m68krecomp、
MIT、X68000 lift ツール）、SDLPAL チーム（仙劍エンジン）、
neetan（RetroX68K）、gaolay（MMDSP インターフェース概念）。
私的研究・保存用途、非商用。

------------------------------------------------------------

[HD 貼圖 DIY / HD Texture DIY / HD テクスチャ DIY]
殼層 HD 貼圖不需重新 recomp，也不改遊戲核心：核心輸出原始畫面與
狀態，殼層在渲染邊界換圖；缺圖或版本不符就用原圖，不擋啟動。
engine 回傳素材表（id／尺寸／hash／錨點／圖層）才顯示 HD 頁，
無回應就不顯示。貼圖包放 hd\<代號>\，含 manifest.ini 與
textures\<id>.png（尺寸 = 原尺寸 x 整數倍率，錨點意義不變，
動態數值維持程式繪製）。濾鏡最後套，預設中央 4:3 咖啡邊，
永遠不拉伸。完整三語言規格留給後續 fork：
Retro-Recomp-Toolbox repo 的 docs/hd-texture-diy.md。
本包不含任何原版資產；貼圖包由作者自備合法檔案製作分享。

Shell HD textures need no recompilation and never modify the core:
the core outputs the original frame and state, the shell swaps art
at the rendering boundary, and missing or mismatched art falls back
to the original without blocking launch. The HD page appears only
when the engine returns an asset table (id/size/hash/anchor/layer).
Packs live in hd\<CODE>\ with manifest.ini and textures\<id>.png
(integer scale, anchors preserved, dynamic values stay program-
drawn). Filters apply last, central 4:3 with coffee bars by
default, never stretched. Full trilingual DIY spec for forks:
docs/hd-texture-diy.md in the Retro-Recomp-Toolbox repository.
No original assets are included; packs are made by their authors
from files they legally own.

シェル HD テクスチャは再コンパイル不要で、コアも変更しません。
コアは元の画面と状態を出力し、シェルが描画境界で絵を差し替え
ます。欠けた絵や版違いは元絵に戻り、起動を止めません。HD
ページは engine が素材表（id／サイズ／hash／アンカー／レイヤー）
を返した場合だけ表示されます。パックは hd\<CODE>\ に
manifest.ini と textures\<id>.png を置きます（整数倍率、
アンカー維持、動的数値はプログラム描画）。フィルターは最後、
標準は中央 4:3 コーヒーバー、引き伸ばし禁止。fork 向け三言語
仕様：Retro-Recomp-Toolbox の docs/hd-texture-diy.md。
原版アセットは含まれません。
