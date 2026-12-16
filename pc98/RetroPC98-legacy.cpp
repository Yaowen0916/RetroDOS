// RetroPC98 — PC-98 native-recompilation menu (Windows, native Win32).
// Successor to RetroClab98: the two C-Lab games (Rusty / Totsugeki! Mix)
// move in here together with KOEI's Uncharted Waters II (大航海時代2).
// 大航海時代1 joined 2026-12-15 (koukai1.exe); 美少女夢工場2 joined
// 2026-12-15 too (pm2.exe, direct-8255 bus mouse + IRQ13, FM default).
//
// Menu layout aligned to RetroDOS v1.65: same 1280x800 client and
// DOS coordinates, Regular weight everywhere. Font px are
// screenshot-measured (Chang 2026-12-15: DOS brand glyph 24px,
// list 19-20, sub/badge 12, right title 25, body 16-17, footer
// 17 on screen; the DPI-unaware Win32 menus rendered 125% bigger
// until DpiAware() below made coordinates physical like SDL).
// Menu UX (2026-12-15): F1 help / F2 settings / F3 language (next-language
// name shown, RetroDOS style; no L alias), F5 rescan, last selection and
// scroll remembered in RetroPC98.ini [UI], status badges
// (playable / missing media / not ready) with a next-step hint, player-
// language list sub-lines, three-line detail, grouped F2 with changed
// markers. In-game keys are unchanged: F10 filter, Alt+Enter/F11 fullscreen.
// Layout (updates must never overwrite user data):
//   RetroPC98.exe / RetroPC98.ini   menu + per-game F2 settings (generated)
//   engines\*.exe, SDL3.dll         engines (update replaces these + menu)
//   GAME\<CODE>\<entry>             your own game files (never in updates)
//   Info\<CODE>.ini / .jpg          per-game info + optional cover (yours)
//   saves\<CODE>\                   save data written by the engines
//   FONT.ROM, ym2608_adpcm_rom.bin  your PC-98 ROMs, next to the menu
//
// Thanks first: karmasugar's rusty-bin (MIT) is the recompilation
// framework every engine here is built with — this menu and the engines
// are a rusty-bin fork / derivative. Thank you, karmasugar. Thanks also
// to Aaron Giles (ymfm, BSD-3) and the SDL team (SDL3, zlib).
// No game data, ROMs or cover art are included; bring your own files.
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <mmsystem.h> // midiIn/midiOut device lists for F2 (link winmm)
typedef unsigned long PROPID;
#include <gdiplus.h>
struct XINPUT_GAMEPAD { WORD wButtons; BYTE bLeftTrigger, bRightTrigger;
  SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; };
struct XINPUT_STATE { DWORD dwPacketNumber; XINPUT_GAMEPAD Gamepad; };
typedef DWORD (WINAPI *XInputGetStateFn)(DWORD, XINPUT_STATE*);
static XInputGetStateFn pXInputGetState = nullptr;
#define XINPUT_GAMEPAD_DPAD_UP 0x0001
#define XINPUT_GAMEPAD_DPAD_DOWN 0x0002
#define XINPUT_GAMEPAD_DPAD_LEFT 0x0004
#define XINPUT_GAMEPAD_DPAD_RIGHT 0x0008
#define XINPUT_GAMEPAD_START 0x0010
#define XINPUT_GAMEPAD_A 0x1000
#include <string>
#include <vector>
#include <algorithm>
using namespace Gdiplus;

// ---------- languages: zh-TW / en / ja (no Simplified Chinese) ----------
enum Lang { LANG_ZH = 0, LANG_EN = 1, LANG_JA = 2 };
static int g_lang = LANG_ZH;
static const wchar_t* LANG_CODES[3] = {L"zh-TW", L"en", L"ja"};

struct Strings {
    const wchar_t* subtitle; const wchar_t* helpSettings;
    const wchar_t* gameList; const wchar_t* notReady; const wchar_t* ready;
    const wchar_t* selectHint; const wchar_t* menuFunc; const wchar_t* menuFuncBody;
    const wchar_t* noCover; const wchar_t* coverHint;
    const wchar_t* footer; const wchar_t* missingTitle; const wchar_t* missingBody;
    const wchar_t* confirmTitle; const wchar_t* launchFail;
    const wchar_t* notReadyBody; const wchar_t* on; const wchar_t* off;
    const wchar_t* save; const wchar_t* cancel; const wchar_t* settingsTitle;
    const wchar_t* helpTitle; const wchar_t* detectEngine; const wchar_t* detectGame;
    const wchar_t* detectFont; const wchar_t* detectAdpcm; const wchar_t* detectCover;
    const wchar_t* detectHint; const wchar_t* okMark; const wchar_t* missMark;
    const wchar_t* playable; const wchar_t* missingMedia; const wchar_t* mediaFound;
    const wchar_t* groupDisplay; const wchar_t* groupSound; const wchar_t* groupControl;
    const wchar_t* changedNote; const wchar_t* hasSave; const wchar_t* noSave;
    const wchar_t* detailStatus; const wchar_t* detailMusic; const wchar_t* detailControl;
};
static const Strings STR[3] = {
 {L"PC-98 原生重編譯 · rusty-bin fork", L"F1 說明   F2 設定   ",
  L"遊戲清單", L"未就緒", L"可啟動",
  L"↑↓ 選擇，Enter 啟動\n數字 1–9 直接選擇，PgUp/PgDn 翻頁，滾輪捲動，雙擊亦可",
  L"選單功能（啟動前）",
  L"F1 說明　F2 設定　F3 語言　F5 重新掃描　Esc 離開",
  L"尚無封面", L"（選配，放 Info 資料夾）",
  L"[↑↓] 選擇 + [Enter] 啟動   |   [F1] 說明  [F2] 設定  [F3] %NEXT%  [F5] 重新掃描  [Esc] 離開    手把: D-Pad/左搖桿，A/Start 啟動",
  L"找不到檔案",
  L"\n請把你自己合法取得的遊戲檔案放進 GAME 資料夾對應代號下，\nFONT.ROM 放 RetroPC98.exe 同一層。本包不含任何遊戲資產。",
  L"啟動確認", L"啟動失敗",
  L"這款還不能玩。",
  L"開", L"關", L"儲存 (Enter)", L"取消 (Esc)", L"選單 F2 設定（啟動前）— ",
  L"RetroPC98 說明（選單 F1）", L"引擎 ", L"遊戲 ",
  L"FONT.ROM（缺了選單文字空白）", L"ym2608_adpcm_rom.bin（缺了鼓聲消失）",
  L"封面 ", L"↑↓ 選列，←→ 循環選擇（也可點下拉），不用打字；F2/Enter 儲存，Esc 取消。",
  L"OK ", L"缺 ",
  L"可玩", L"缺媒體", L"媒體已找到", L"畫面", L"聲音", L"操作",
  L"● 已改過預設值", L"有存檔", L"尚無存檔", L"狀態", L"音樂", L"操作"},
 {L"PC-98 native recompilations · rusty-bin fork", L"F1 Help   F2 Settings   ",
  L"Games", L"Not ready", L"Ready",
  L"↑↓ select, Enter launch\nKeys 1–9 jump, PgUp/PgDn page, wheel scrolls, double-click works too",
  L"Menu (before launch)",
  L"F1 Help　F2 Settings　F3 Language　F5 Rescan　Esc Quit",
  L"No cover yet", L"(optional, put it in Info)",
  L"[↑↓] select + [Enter] launch   |   [F1] Help  [F2] Settings  [F3] %NEXT%  [F5] Rescan  [Esc] Quit    Pad: D-Pad/stick, A/Start",
  L"Files not found",
  L"\nPut your own legally obtained game files under GAME\\<code>, and\nFONT.ROM next to RetroPC98.exe. This package contains no game assets.",
  L"Launch?", L"Launch failed",
  L"This one cannot be played yet.",
  L"On", L"Off", L"Save (Enter)", L"Cancel (Esc)", L"F2 settings (before launch) — ",
  L"RetroPC98 help (menu F1)", L"Engine ", L"Game ",
  L"FONT.ROM (without it, menu text is blank)", L"ym2608_adpcm_rom.bin (without it, drums are silent)",
  L"Cover ", L"↑↓ rows, ←→ cycle choices (or click the dropdown), no typing; F2/Enter saves, Esc cancels.",
  L"OK ", L"Missing ",
  L"Playable", L"Missing files", L"Media found", L"Display", L"Sound", L"Controls",
  L"\u25cf changed from default", L"has save", L"no save yet", L"Status", L"Music", L"Controls"},
 {L"PC-98 ネイティブ再コンパイル · rusty-bin fork", L"F1 ヘルプ   F2 設定   ",
  L"ゲーム一覧", L"未対応", L"起動可",
  L"↑↓ 選択、Enter 起動\n数字キー 1–9、PgUp/PgDn、ホイール、ダブルクリックも可",
  L"メニュー（起動前）",
  L"F1 ヘルプ　F2 設定　F3 言語　F5 再スキャン　Esc 終了",
  L"カバーなし", L"（任意、Info フォルダへ）",
  L"[↑↓] 選択 + [Enter] 起動   |   [F1] ヘルプ  [F2] 設定  [F3] %NEXT%  [F5] 再スキャン  [Esc] 終了    パッド: 十字キー/スティック、A/Start",
  L"ファイルが見つかりません",
  L"\nご自身で合法的に入手したゲームファイルを GAME\\<code> に、\nFONT.ROM を RetroPC98.exe と同じ場所に置いてください。本パッケージにゲーム資産は含まれません。",
  L"起動確認", L"起動失敗",
  L"このゲームはまだ遊べません。",
  L"オン", L"オフ", L"保存 (Enter)", L"取消 (Esc)", L"F2 設定（起動前）— ",
  L"RetroPC98 ヘルプ（メニュー F1）", L"エンジン ", L"ゲーム ",
  L"FONT.ROM（ないと文字が空白になります）", L"ym2608_adpcm_rom.bin（ないとドラムが鳴りません）",
  L"カバー ", L"↑↓ 行選択、←→ 候補切替（ドロップダウンも可）、入力不要。F2/Enter 保存、Esc 取消。",
  L"OK ", L"不足 ",
  L"起動可", L"ファイル不足", L"メディア確認", L"画面", L"音声", L"操作",
  L"● 既定から変更済み", L"セーブあり", L"セーブなし", L"状態", L"音楽", L"操作"},
};
static const Strings& T() { return STR[g_lang]; }
// RetroDOS style: the F3 hint names the language you switch TO.
static const wchar_t* NextLangName() {
    static const wchar_t* names[3] = {L"繁體中文", L"English", L"日本語"};
    return names[(g_lang + 1) % 3];
}
static const wchar_t* CurLangName() {
    static const wchar_t* names[3] = {L"繁體中文", L"English", L"日本語"};
    return names[g_lang];
}
// Language告知: main header top-right shows current -> F3 next;
// F2 has no language row (Chang 2026-12-15: no duplication).
static std::wstring LangHint() {
    return std::wstring(CurLangName()) + L" · F3\u2192" + NextLangName();
}
static std::wstring WithNextLang(std::wstring s) {
    size_t at = s.find(L"%NEXT%");
    if (at != std::wstring::npos) s.replace(at, 6, NextLangName());
    return s;
}

// ---------- games ----------
struct Game {
    const wchar_t* code;                 // GAME\<code>, Info\<code>, saves\<code>
    const wchar_t* title[3];             // zh / en / ja, Chinese name first
    const wchar_t* subtitle[3];
    const wchar_t* desc[3];              // short game intro, no engineering notes
    const wchar_t* engine;               // engines\<engine>
    const wchar_t* entry;                // GAME\<code>\<entry>
    bool ready;
    bool cheats;                         // CAPS/F8/F12 exist (C-Lab games)
};
static const Game GAMES[15] = {
 {L"RUSTY", {L"Rusty", L"Rusty", L"Rusty"},
  {L"女吸血鬼獵人 · C-Lab · 1993", L"Vampire hunter · C-Lab · 1993", L"吸血鬼ハンター · C-Lab · 1993"},
  {L"C-Lab 1993 年 PC-98 動作遊戲。女吸血鬼獵人 Rusty 深入哥德式城堡，跳躍、揮鞭，挑戰十個關卡。",
   L"C-Lab's 1993 PC-98 action game. Vampire hunter Rusty fights through a gothic castle across ten stages.",
   L"C-Lab 1993年のPC-98アクション。吸血鬼ハンターRustyがゴシックな城の全10ステージに挑む。"},
  L"rusty.exe", L"BOOT.COM", true, true},
 {L"TMIX", {L"突擊美少女", L"Totsugeki! Mix", L"突撃！ミックス"},
  {L"Totsugeki! Mix · C-Lab · 1994", L"突擊美少女 · C-Lab · 1994", L"突擊美少女 · C-Lab · 1994"},
  {L"C-Lab 1994 年 PC-98 動作遊戲。三位少女任選一人，十個關卡，跳躍與攻擊並進。",
   L"C-Lab's 1994 PC-98 action game. Pick one of three heroines and jump-and-attack through ten stages.",
   L"C-Lab 1994年のPC-98アクション。3人の少女から1人を選び、全10ステージを駆け抜ける。"},
  L"tmix.exe", L"TM.EXE", true, true},
 {L"KOUKAI2", {L"大航海時代2", L"Uncharted Waters II", L"大航海時代II"},
  {L"KOEI · 1993 · 滑鼠操作", L"KOEI · 1993 · mouse driven", L"光栄 · 1993 · マウス操作"},
  {L"KOEI 大航海時代2 PC-98 版。從里斯本港出發，貿易、探險、海戰，滑鼠點選移動。存檔與 FM 出聲仍在驗證中。",
   L"KOEI's Uncharted Waters II for PC-98. Sail from Lisbon: trade, explore, fight at sea, click-to-move mouse control. Saving and FM sound are still being verified.",
   L"光栄『大航海時代II』PC-98版。リスボン港から出航し、交易・探検・海戦へ。マウスのクリック移動対応。セーブとFM音源は検証中。"},
  L"koukai2.exe", L"KOUKAI2.COM", true, false},
 {L"KOUKAI1", {L"大航海時代1", L"Uncharted Waters", L"大航海時代"},
  {L"KOEI · 滑鼠/鍵盤", L"KOEI · mouse/keyboard", L"光栄 · マウス/キーボード"},
  {L"KOEI 大航海時代1 PC-98 版，系列原點。開頭先問是否使用滑鼠（方向鍵選 Yes/No、Enter 確認），之後貿易、探險、海戰。存檔仍在驗證中。",
   L"KOEI's Uncharted Waters for PC-98, where the series began. It first asks whether to use the mouse (arrows pick Yes/No, Enter confirms); trade, explore, fight at sea. Saving is still being verified.",
   L"光栄『大航海時代』PC-98版、シリーズの原点。最初にマウス使用を尋ねます（方向キーで Yes/No、Enter で決定）。交易・探検・海戦。セーブは検証中です。"},
  L"koukai1.exe", L"KOEI.COM", true, false},
 {L"PM2", {L"美少女夢工場2", L"Princess Maker 2", L"プリンセスメーカー2"},
  {L"GAINAX · 1993 · 滑鼠操作", L"GAINAX · 1993 · mouse driven", L"GAINAX · 1993 · マウス操作"},
  {L"GAINAX 美少女夢工場2 PC-98 版。養育女兒八年，課程、打工、假期與武者修行。滑鼠操作，音樂預設 FM；存檔仍在驗證中。",
   L"GAINAX's Princess Maker 2 for PC-98. Raise your daughter for eight years: lessons, jobs, vacations, errantry. Mouse driven, FM music by default; saving is still being verified.",
   L"GAINAX『プリンセスメーカー2』PC-98版。娘を8年間育てる。マウス操作、音楽は既定でFM。セーブは検証中。"},
  L"pm2.exe", L"PM2.EXE", true, false},
 {L"PD2D", {L"POWER DoLLS 2 DASH", L"Power Dolls 2 Dash", L"POWER DoLLS 2 DASH"},
  {L"工畫堂 · 1995 · FM/MIDI 雙路線", L"Kogado · 1995 · FM/MIDI", L"工画堂 · 1995 · FM/MIDI両対応"},
  {L"工畫堂 POWER DoLLS 2 DASH PC-98 版。指揮 DoLLS 部隊在六角格戰場完成潛入與強襲任務。音樂 FM/MIDI 雙路線。",
   L"Kogado's Power Dolls 2 Dash for PC-98. Lead the DoLLS unit through hex-map infiltration and assault missions. FM/MIDI dual music.",
   L"工画堂『POWER DoLLS 2 DASH』PC-98版。DoLLS部隊を指揮し、ヘックス戦場で潜入・強襲任務に挑む。音楽はFM/MIDI両対応。"},
  L"pd2d.exe", L"PD2SHELL.EXE", true, false},
 {L"TAIKOU2", {L"太閤立志傳2", L"Taiko Risshiden II", L"太閤立志伝II"},
  {L"KOEI · 1995", L"KOEI · 1995", L"光栄 · 1995"},
  {L"KOEI 太閤立志傳2 PC-98 版。從木下藤吉郎等武將中選一人，在戰國亂世靠主命與人脈出人頭地。",
   L"KOEI's Taiko Risshiden II for PC-98. Rise from foot soldier to warlord in Sengoku Japan.",
   L"光栄『太閤立志伝II』PC-98版。木下藤吉郎ら武将の一人として戦国乱世を駆け上がる。"},
  L"taikou2.exe", L"TAIKOU2.COM", true, false},
 {L"TEK", {L"提督之決斷", L"P.T.O. Pacific Theater", L"提督の決断"},
  {L"KOEI · 1989", L"KOEI · 1989", L"光栄 · 1989"},
  {L"KOEI 提督之決斷 PC-98 版。扮演艦隊司令長官，在太平洋戰場調度艦隊、經營國力。",
   L"KOEI's P.T.O. for PC-98. Command the fleet, manage national power across the Pacific.",
   L"光栄『提督の決断』PC-98版。艦隊司令長官として太平洋戦域で艦隊と国力を運用する。"},
  L"tek.exe", L"RENMAIN.EXE", true, false},
 {L"KOURYUUKI", {L"項劉記", L"Rise of the Phoenix", L"項劉記"},
  {L"KOEI · 1993", L"KOEI · 1993", L"光栄 · 1993"},
  {L"KOEI 項劉記 PC-98 版。楚漢相爭，扮演項羽或劉邦以軍團行軍作戰、經營都市。",
   L"KOEI's Rise of the Phoenix for PC-98. Xiang Yu vs Liu Bang: march armies, govern cities.",
   L"光栄『項劉記』PC-98版。楚漢戦争、項羽か劉邦となり軍団を行軍させ都市を経営する。"},
  L"kouryuuki.exe", L"KANSO.COM", false, false},
 {L"LIBERTY", {L"獨立戰爭", L"Liberty or Death", L"独立戦争"},
  {L"KOEI · 1993", L"KOEI · 1993", L"光栄 · 1993"},
  {L"KOEI 獨立戰爭 PC-98 版。扮演華盛頓或蓋奇，分配預算、經營殖民地、指揮部隊。",
   L"KOEI's Liberty or Death for PC-98. Washington or Gage: allocate the budget, govern districts, command troops.",
   L"光栄『独立戦争』PC-98版。ワシントンかゲージとなり、予算配分と植民地経営、部隊指揮を行う。"},
  L"liberty.exe", L"LIBERTY.COM", true, false},
 {L"BANDIT", {L"水滸傳・天命之誓", L"Bandit Kings of Ancient China", L"水滸伝・天命の誓い"},
  {L"KOEI · 1989", L"KOEI · 1989", L"光栄 · 1989 · 未対応"},
  {L"KOEI 水滸傳 PC-98 版。扮演梁山好漢招兵買馬、經營州府。",
   L"KOEI's Bandit Kings for PC-98. Raise the Liangshan outlaws against a corrupt court.",
   L"光栄『水滸伝・天命の誓い』PC-98版。梁山泊の好漢として兵を集め州府を経営する。"},
  L"bandit.exe", L"MAIN.EXE", false, false},
 {L"KHAN", {L"成吉思汗・蒼狼與白牝鹿", L"Genghis Khan", L"蒼き狼と白き牝鹿・元朝秘史"},
  {L"KOEI · 1987", L"KOEI · 1987", L"光栄 · 1987"},
  {L"KOEI 成吉思汗 PC-98 版。統一蒙古諸部，率鐵騎征服歐亞大陸。",
   L"KOEI's Genghis Khan for PC-98. Unite the Mongol tribes and conquer Eurasia.",
   L"光栄『蒼き狼と白き牝鹿・元朝秘史』PC-98版。モンゴル諸部を統一しユーラシアを征服する。"},
  L"khan.exe", L"AOKI.COM", true, false},
 {L"SAN", {L"三國志 Ver.2", L"Romance of the Three Kingdoms", L"三国志"},
  {L"KOEI · 1987", L"KOEI · 1987", L"光栄 · 1987 · 未対応"},
  {L"KOEI 三國志 PC-98 版，系列原點。扮演君主經營領地、登用武將、一統天下。",
   L"KOEI's Romance of the Three Kingdoms for PC-98, where the series began.",
   L"光栄『三国志』PC-98版、シリーズの原点。君主として領地を経営し天下統一を目指す。"},
  L"san.exe", L"SANMAIN.EXE", false, false},
 {L"MACROSS", {L"超時空要塞", L"Macross Skull Leader", L"超時空要塞マクロス"},
  {L"Family Soft · 1995", L"Family Soft · 1995", L"ファミリーソフト · 1995"},
  {L"超時空要塞マクロス スカルリーダー コンプリートパック PC-98 版。指揮 VF-1 女武神迎擊傑特拉帝軍。",
   L"Macross Skull Leader Complete Pack for PC-98. Command VF-1 Valkyries against the Zentradi.",
   L"『超時空要塞マクロス スカルリーダー コンプリートパック』PC-98版。VF-1バルキリーでゼントラーディ軍を迎撃。"},
  L"macross.exe", L"SKULL_CD.EXE", false, false},
 {L"MAHJONG", {L"麻雀大會", L"Mahjong Taikai", L"麻雀大会"},
  {L"KOEI · 1987", L"KOEI · 1987", L"光栄 · 1987 · 未対応"},
  {L"KOEI 麻雀大會 PC-98 版。與歷史人物對手在雀莊與大會模式對局。",
   L"KOEI's Mahjong Taikai for PC-98. Play mahjong against historical figures.",
   L"光栄『麻雀大会』PC-98版。歴史人物と雀荘・大会モードで対局。"},
  L"mahjong.exe", L"MAIN.EXE", false, false},
};
static const int GAME_COUNT = 15;

static std::wstring BaseDir() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p = buf;
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? L"." : p.substr(0, s);
}
static bool Exists(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}
static std::wstring g_base, g_ini;
static HWND g_main = nullptr;
static Image* g_cover[GAME_COUNT] = {};
static ULONG_PTR g_gdiplus = 0;

static std::wstring IniGet(const wchar_t* sec, const wchar_t* name, const wchar_t* def) {
    wchar_t buf[512];
    GetPrivateProfileStringW(sec, name, def, buf, 512, g_ini.c_str());
    return buf;
}
static void IniSet(const wchar_t* sec, const wchar_t* name, const std::wstring& v) {
    WritePrivateProfileStringW(sec, name, v.c_str(), g_ini.c_str());
}
// Info\<CODE>.ini may override title/desc per language (user data).
// Shipped Info files are UTF-8 (no BOM). GetPrivateProfileStringW reads
// BOM-less files as the ANSI code page (Big5 on zh-TW Windows), which
// turned every Chinese/Japanese title and intro into mojibake while the
// compiled-in subtitles stayed correct (Chang's screenshot, 2026-12-15).
// So Info files are parsed here instead: UTF-16 BOM and UTF-8 BOM are
// honoured, BOM-less text is tried as strict UTF-8 first and only then
// as ANSI, so a Big5 ini a player saved in Notepad still works.
static std::wstring TrimW(const std::wstring& s) {
    size_t b = s.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) return L"";
    size_t e = s.find_last_not_of(L" \t\r\n");
    return s.substr(b, e - b + 1);
}
static bool EqNoCaseW(const std::wstring& a, const wchar_t* b) {
    return CompareStringOrdinal(a.c_str(), -1, b, -1, TRUE) == CSTR_EQUAL;
}
static std::wstring DecodeIniBytes(const std::string& bytes) {
    const unsigned char* p = (const unsigned char*)bytes.data();
    size_t n = bytes.size();
    if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) {          // UTF-16LE BOM
        std::wstring w((n - 2) / 2, L'\0');
        memcpy(&w[0], p + 2, w.size() * 2);
        return w;
    }
    if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) {          // UTF-16BE BOM
        std::wstring w((n - 2) / 2, L'\0');
        for (size_t i = 0; i < w.size(); i++)
            w[i] = (wchar_t)((p[2 + i * 2] << 8) | p[3 + i * 2]);
        return w;
    }
    size_t off = (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) ? 3 : 0;
    if (n == off) return L"";
    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                  bytes.c_str() + off, (int)(n - off), nullptr, 0);
    UINT cp = CP_UTF8;
    if (len <= 0) {  // not valid UTF-8: legacy ANSI (e.g. Big5) ini
        cp = CP_ACP;
        len = MultiByteToWideChar(cp, 0, bytes.c_str() + off, (int)(n - off),
                                  nullptr, 0);
    }
    if (len <= 0) return L"";
    std::wstring w(len, L'\0');
    MultiByteToWideChar(cp, cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0,
                        bytes.c_str() + off, (int)(n - off), &w[0], len);
    return w;
}
struct InfoCache {
    std::wstring path;
    FILETIME mtime{};
    DWORD size = 0;
    bool loaded = false;
    std::vector<std::pair<std::wstring, std::wstring>> kv;  // [Info] only
};
static std::vector<InfoCache> g_infoCache;
static const InfoCache& LoadInfo(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    bool haveStat = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad);
    for (auto& c : g_infoCache) {
        if (c.path != path) continue;
        if (c.loaded && haveStat &&
            CompareFileTime(&c.mtime, &fad.ftLastWriteTime) == 0 &&
            c.size == fad.nFileSizeLow)
            return c;
        c.kv.clear(); c.loaded = false;
        break;
    }
    g_infoCache.push_back(InfoCache());
    InfoCache& c = g_infoCache.back();
    c.path = path;
    if (haveStat) { c.mtime = fad.ftLastWriteTime; c.size = fad.nFileSizeLow; }
    c.loaded = true;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return c;
    std::string bytes;
    char buf[8192]; DWORD got = 0;
    while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got > 0)
        bytes.append(buf, got);
    CloseHandle(h);
    std::wstring text = DecodeIniBytes(bytes);
    bool inInfo = false;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find(L'\n', pos);
        std::wstring line = TrimW(text.substr(
            pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos));
        pos = nl == std::wstring::npos ? text.size() + 1 : nl + 1;
        if (line.empty() || line[0] == L';' || line[0] == L'#') continue;
        if (line[0] == L'[') {
            size_t close = line.find(L']');
            inInfo = close != std::wstring::npos &&
                     EqNoCaseW(TrimW(line.substr(1, close - 1)), L"Info");
            continue;
        }
        if (!inInfo) continue;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring key = TrimW(line.substr(0, eq));
        std::wstring val = TrimW(line.substr(eq + 1));
        if (val.size() >= 2 && val.front() == L'"' && val.back() == L'"')
            val = val.substr(1, val.size() - 2);
        if (!key.empty()) c.kv.push_back({key, val});
    }
    return c;
}
static std::wstring InfoGet(const Game& gm, const wchar_t* name, const wchar_t* def) {
    std::wstring path = g_base + L"\\Info\\" + gm.code + L".ini";
    const InfoCache& c = LoadInfo(path);
    for (auto& p : c.kv)
        if (EqNoCaseW(p.first, name)) return p.second;
    return def;
}
static std::wstring TitleOf(const Game& gm) {
    static const wchar_t* keys[3] = {L"TitleZh", L"TitleEn", L"TitleJa"};
    return InfoGet(gm, keys[g_lang], gm.title[g_lang]);
}
static std::wstring DescOf(const Game& gm) {
    static const wchar_t* keys[3] = {L"DescZh", L"DescEn", L"DescJa"};
    return InfoGet(gm, keys[g_lang], gm.desc[g_lang]);
}
static std::wstring CoverPath(const Game& gm) {
    return g_base + L"\\Info\\" + gm.code + L".jpg";
}
static void LoadCovers() {
    // Per-game cover first, then the shared Info\default.jpg (RetroDOS
    // fallback), then the low-key placeholder drawn in Paint.
    std::wstring fallback = g_base + L"\\Info\\default.jpg";
    for (int i = 0; i < GAME_COUNT; i++) {
        delete g_cover[i]; g_cover[i] = nullptr;
        std::wstring p = CoverPath(GAMES[i]);
        if (Exists(p)) g_cover[i] = new Image(p.c_str());
        else if (Exists(fallback)) g_cover[i] = new Image(fallback.c_str());
    }
}

// ---------- palette (shared Retro dark UI) ----------
static const COLORREF COL_BG      = RGB(0x12, 0x15, 0x1B);
static const COLORREF COL_HEADER  = RGB(0x1A, 0x1F, 0x28);
static const COLORREF COL_PANEL   = RGB(0x18, 0x1D, 0x26);
static const COLORREF COL_ROW     = RGB(0x1E, 0x24, 0x2E);
static const COLORREF COL_ROW_SEL = RGB(0x27, 0x2F, 0x3D);
static const COLORREF COL_POSTER  = RGB(0x0D, 0x10, 0x15);
static const COLORREF COL_BORDER  = RGB(0x2E, 0x36, 0x44);
static const COLORREF COL_ACCENT  = RGB(0xF5, 0xB0, 0x41);
static const COLORREF COL_TEXT    = RGB(0xE6, 0xED, 0xF3);
static const COLORREF COL_MUTED   = RGB(0x8B, 0x94, 0x9E);
static const COLORREF COL_DIM     = RGB(0x5C, 0x64, 0x70);

static void FillRectC(HDC dc, RECT r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c); FillRect(dc, &r, b); DeleteObject(b);
}
static void FrameRectC(HDC dc, RECT r, COLORREF c, int w) {
    HPEN pen = CreatePen(PS_SOLID, w, c);
    HGDIOBJ oldP = SelectObject(dc, pen);
    HGDIOBJ oldB = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, oldP); SelectObject(dc, oldB); DeleteObject(pen);
}
static HFONT MakeFont(int px, bool /*bold*/) {
    // Match the RetroDOS menu look (Chang 2026-12-15: PC98/X68K menu
    // text looked thick/big next to DOS): DOS renders msjh.ttc
    // Regular with grayscale AA and no bold anywhere, so the weight
    // is always FW_NORMAL here.  Use the non-UI faces (JhengHei /
    // Yu Gothic, not the UI variants) and ANTIALIASED (grayscale)
    // instead of ClearType on the dark bg.  Callers pass GDI px,
    // already scaled from the DOS nominal px by ~0.80 (see top).
    const wchar_t* face = g_lang == LANG_JA ? L"Yu Gothic" : L"Microsoft JhengHei";
    return CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0,
                       DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, face);
}
static void Text(HDC dc, const std::wstring& s, RECT r, COLORREF c, int px,
                 bool bold, UINT fmt) {
    HFONT f = MakeFont(px, bold);
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, s.c_str(), -1, &r, fmt);
    SelectObject(dc, old); DeleteObject(f);
}
static int TextWidth(HDC dc, const std::wstring& s, int px) {
    HFONT f = MakeFont(px, false);
    HGDIOBJ old = SelectObject(dc, f);
    SIZE sz{};
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    SelectObject(dc, old); DeleteObject(f);
    return (int)sz.cx;
}
// Height the wrapped text needs at this width (right-side description
// and detail lines are sized from this so nothing is truncated).
static int WrapHeight(HDC dc, const std::wstring& s, int width, int px) {
    HFONT f = MakeFont(px, false);
    HGDIOBJ old = SelectObject(dc, f);
    RECT r{0, 0, width, 0};
    DrawTextW(dc, s.c_str(), -1, &r, DT_LEFT | DT_WORDBREAK | DT_CALCRECT);
    SelectObject(dc, old); DeleteObject(f);
    return (int)(r.bottom - r.top);
}

// Layout 1280x800, RetroDOS v1.65 coordinates: header 66 + accent 2,
// hint bar 24,82 560x42, list panel 24,134 560x616 with row pitch 60
// and 56-high selection (10 visible rows), right panel 608,82
// 648x668, cover 640,106 584x300, footer 758 h42.
static int g_sel = 2; // 大航海時代2 first focus; list order unchanged
static const int LIST_X = 32, LIST_W = 544, ROW_H = 56, ROW_GAP = 4, LIST_Y = 140;
static const int LIST_VISIBLE = 10;
static int g_scroll = 0;
static void FixScroll() {
    if (g_sel < g_scroll) g_scroll = g_sel;
    if (g_sel >= g_scroll + LIST_VISIBLE) g_scroll = g_sel - LIST_VISIBLE + 1;
    if (g_scroll > GAME_COUNT - LIST_VISIBLE) g_scroll = GAME_COUNT - LIST_VISIBLE;
    if (g_scroll < 0) g_scroll = 0;
}
static RECT RowRect(int i) { // i = visible row index
    int y = LIST_Y + i * (ROW_H + ROW_GAP);
    return {LIST_X, y, LIST_X + LIST_W, y + ROW_H};
}
// Cover slot exactly as RetroDOS; the image itself is fitted inside
// 440x276 and centred (portrait box art keeps its shape, DOS-style).
static const RECT COVER_RECT = {640, 106, 640 + 584, 106 + 300};

// P0: remember last selection + scroll in RetroPC98.ini [UI].
static void SaveSelection() {
    if (g_ini.empty()) return;
    FixScroll();
    IniSet(L"UI", L"LastGame", GAMES[g_sel].code);
    IniSet(L"UI", L"LastScroll", std::to_wstring(g_scroll));
}
static void LoadSelection() {
    std::wstring code = IniGet(L"UI", L"LastGame", L"");
    for (int i = 0; i < GAME_COUNT; i++)
        if (code == GAMES[i].code) g_sel = i;
    std::wstring sc = IniGet(L"UI", L"LastScroll", L"0");
    int v = 0;
    for (wchar_t ch : sc) if (ch >= L'0' && ch <= L'9') v = v * 10 + (ch - L'0');
    g_scroll = v;
    FixScroll(); // keeps saved scroll when the selection is still visible
}
static void SetSel(int idx) {
    g_sel = ((idx % GAME_COUNT) + GAME_COUNT) % GAME_COUNT;
    SaveSelection();
    if (g_main) InvalidateRect(g_main, nullptr, TRUE);
}

// P0 status badge: playable / missing media / not ready (words, not colour alone).
enum GameStatus { ST_PLAYABLE, ST_MISSING, ST_NOTREADY, ST_MEDIA_NOTREADY };
static bool EngineExists(const Game& gm) {
    return Exists(g_base + L"\\engines\\" + gm.engine);
}
static bool EntryExists(const Game& gm) {
    return Exists(g_base + L"\\GAME\\" + gm.code + L"\\" + gm.entry);
}
// Disk images kept unextracted in GAME\<code>\ (rusty-bin style): the engine
// reads .hdi/.fdi/.d88/.hdm itself, so an image set counts as media present.
static bool ImagesExist(const Game& gm) {
    static const wchar_t* exts[] = {L"*.hdi", L"*.fdi", L"*.d88", L"*.hdm"};
    for (const wchar_t* ext : exts) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((g_base + L"\\GAME\\" + gm.code + L"\\" + ext).c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) { FindClose(h); return true; }
    }
    return false;
}
static bool MediaExists(const Game& gm) {
    if (EntryExists(gm) || ImagesExist(gm)) return true;
    // A/B subfolders (extracted disks) count too; engine merges them.
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g_base + L"\\GAME\\" + gm.code + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.cFileName[0] == L'.') continue;
        std::wstring sub = g_base + L"\\GAME\\" + gm.code + L"\\" + fd.cFileName + L"\\" + gm.entry;
        if (Exists(sub)) { found = true; break; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}
static GameStatus StatusOf(const Game& gm) {
    // Media first (Chang 2026-12-15: KHAN_A/B.FDI were in GAME\\KHAN but
    // ready=false hid that and the menu looked like it could not see the
    // game at all). Missing media, media-found-but-engine-not-ready and
    // playable are three different states and must read differently.
    if (!MediaExists(gm)) return ST_MISSING;
    if (!gm.ready || !EngineExists(gm)) return ST_MEDIA_NOTREADY;
    return ST_PLAYABLE;
}
static const wchar_t* BadgeText(GameStatus st) {
    return st == ST_PLAYABLE ? T().playable
           : st == ST_MISSING ? T().missingMedia
           : st == ST_MEDIA_NOTREADY ? T().mediaFound : T().notReady;
}
static void DrawBadge(HDC dc, RECT r, GameStatus st, int px) {
    COLORREF fill = st == ST_PLAYABLE ? RGB(0x1E, 0x3A, 0x24)
                    : st == ST_MISSING ? RGB(0x3D, 0x2A, 0x14)
                    : st == ST_MEDIA_NOTREADY ? RGB(0x2A, 0x21, 0x12) : COL_ROW;
    COLORREF edge = st == ST_PLAYABLE ? RGB(0x3F, 0xB9, 0x50)
                    : (st == ST_MISSING || st == ST_MEDIA_NOTREADY) ? COL_ACCENT : COL_DIM;
    COLORREF fg = st == ST_PLAYABLE ? RGB(0x7E, 0xE2, 0x94)
                  : (st == ST_MISSING || st == ST_MEDIA_NOTREADY) ? COL_ACCENT : COL_MUTED;
    FillRectC(dc, r, fill);
    FrameRectC(dc, r, edge, 1);
    Text(dc, BadgeText(st), r, fg, px, false,
         DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}
static bool HasSave(const Game& gm) {
    std::wstring pat = g_base + L"\\saves\\" + gm.code + L"\\*";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (std::wstring(fd.cFileName) != L"." &&
            std::wstring(fd.cFileName) != L"..") { found = true; break; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}
// P1 player-language music label (no paths, no engineering notes).
static std::wstring MusicLabel(const Game& gm) {
    std::wstring code = gm.code;
    if (code == L"PD2D")
        return g_lang == LANG_ZH ? L"FM/MIDI 音樂"
               : g_lang == LANG_EN ? L"FM/MIDI music" : L"FM/MIDI 音楽";
    if (code == L"PM2") {
        bool midi = IniGet(gm.code, L"MidiOutDevice", L"None") != L"None";
        if (midi)
            return g_lang == LANG_ZH ? L"MIDI 外接（F2 已選）"
                   : g_lang == LANG_EN ? L"external MIDI (set in F2)"
                                       : L"外部MIDI（F2設定済み）";
        return g_lang == LANG_ZH ? L"FM 音樂（預設）"
               : g_lang == LANG_EN ? L"FM music (default)" : L"FM音楽（既定）";
    }
    return g_lang == LANG_ZH ? L"FM 音樂"
           : g_lang == LANG_EN ? L"FM music" : L"FM音楽";
}
static std::wstring ControlLabel(const Game& gm) {
    std::wstring code = gm.code;
    if (code == L"RUSTY" || code == L"TMIX")
        return g_lang == LANG_ZH ? L"方向鍵 + Z/X，手把可玩"
               : g_lang == LANG_EN ? L"Arrows + Z/X, gamepad supported"
                                   : L"方向キー+Z/X、パッド対応";
    if (code == L"KOUKAI2" || code == L"PM2")
        return g_lang == LANG_ZH ? L"滑鼠點選為主，Enter/Esc 輔助"
               : g_lang == LANG_EN ? L"Mouse click-to-move, Enter/Esc assist"
                                   : L"マウスのクリック移動、Enter/Esc補助";
    if (code == L"KOUKAI1")
        return g_lang == LANG_ZH ? L"開頭方向鍵選是否用滑鼠，之後滑鼠/鍵盤"
               : g_lang == LANG_EN ? L"Arrows answer the mouse prompt first, then mouse/keyboard"
                                   : L"最初に方向キーでマウス使用を選び、その後マウス/キー";
    return g_lang == LANG_ZH ? L"鍵盤/滑鼠"
           : g_lang == LANG_EN ? L"Keyboard/mouse"
                               : L"キーボード/マウス";
}
// List second line in player language: year/company (subtitle) + music + save.
static std::wstring PlayerLine(const Game& gm) {
    std::wstring line = std::wstring(gm.subtitle[g_lang]) + L" · " + MusicLabel(gm);
    if (HasSave(gm)) line += std::wstring(L" · ") + T().hasSave;
    return line;
}

static void Paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);

    // Header: DOS 66 high + 2px accent rule; brand 40->32, right 21->17.
    FillRectC(dc, rc, COL_BG);
    FillRectC(dc, {0, 0, rc.right, 66}, COL_HEADER);
    FillRectC(dc, {0, 66, rc.right, 68}, COL_ACCENT);
    Text(dc, L"RetroPC98", {28, 8, 220, 58}, COL_ACCENT, 30, false,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Text(dc, T().subtitle, {196, 14, 560, 54}, COL_MUTED, 13, false,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    int pages = (GAME_COUNT + LIST_VISIBLE - 1) / LIST_VISIBLE;
    std::wstring pageText =
        g_lang == LANG_ZH
            ? L"第 " + std::to_wstring(g_sel / LIST_VISIBLE + 1) + L" / " +
                  std::to_wstring(pages) + L" 頁（" +
                  std::to_wstring(GAME_COUNT) + L" 款）    "
        : g_lang == LANG_EN
            ? L"Page " + std::to_wstring(g_sel / LIST_VISIBLE + 1) + L" / " +
                  std::to_wstring(pages) + L" (" +
                  std::to_wstring(GAME_COUNT) + L" games)    "
            : std::to_wstring(g_sel / LIST_VISIBLE + 1) + L" / " +
                  std::to_wstring(pages) + L" ページ（" +
                  std::to_wstring(GAME_COUNT) + L" 本）    ";
    Text(dc, pageText + T().helpSettings + LangHint(),
         {560, 14, rc.right - 28, 54},
         COL_MUTED, 15, false, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // Hint bar where DOS has its search bar (24,82 560x42): PC98 has no
    // search, so the slot carries the list label + selection keys.
    FillRectC(dc, {24, 82, 584, 124}, COL_POSTER);
    FrameRectC(dc, {24, 82, 584, 124}, COL_BORDER, 1);
    Text(dc, T().gameList, {42, 82, 220, 124}, COL_TEXT, 16, false,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Text(dc, g_lang == LANG_ZH
                 ? L"1–9 直接選擇 · PgUp/PgDn 翻頁 · 滾輪 · 雙擊"
             : g_lang == LANG_EN
                 ? L"1-9 jump · PgUp/PgDn page · wheel · double-click"
                 : L"1–9 直接選択 · PgUp/PgDn · ホイール · ダブルクリック",
         {220, 82, 568, 124}, COL_MUTED, 15, false,
         DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // Left list panel (24,134 560x616), DOS row geometry: pitch 60,
    // selection 56 high at x32 w544, title x78 28->22, sub/badge 18->14.
    FillRectC(dc, {24, 134, 584, 750}, COL_PANEL);
    FrameRectC(dc, {24, 134, 584, 750}, COL_BORDER, 1);
    FixScroll();
    for (int vi = 0; vi < LIST_VISIBLE && g_scroll + vi < GAME_COUNT; vi++) {
        int i = g_scroll + vi;
        const Game& gm = GAMES[i];
        RECT row = RowRect(vi);
        bool active = i == g_sel;
        if (active) {
            FillRectC(dc, row, COL_ROW_SEL);
            FillRectC(dc, {row.left, row.top, row.left + 5, row.bottom},
                      COL_ACCENT);
            FrameRectC(dc, row, COL_ACCENT, 1);
        }
        Text(dc, std::to_wstring(i + 1),
             {row.left + 8, row.top, row.left + 44, row.bottom},
             active ? COL_ACCENT : COL_MUTED, 13, false,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        GameStatus st = StatusOf(gm);
        int badgeW = TextWidth(dc, BadgeText(st), 13) + 22;
        int badgeX = 568 - badgeW;
        Text(dc, TitleOf(gm),
             {78, row.top + 2, badgeX - 10, row.top + 30},
             st == ST_NOTREADY ? COL_MUTED : COL_TEXT, 20, false,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        Text(dc, PlayerLine(gm),
             {78, row.top + 32, 568, row.bottom - 2},
             st == ST_PLAYABLE ? COL_MUTED
             : st == ST_MISSING ? COL_ACCENT : COL_DIM, 13, false,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        DrawBadge(dc, {badgeX, row.top + 3, 568, row.top + 30}, st, 13);
    }
    // Scroll-position track on the list's right edge (DOS page track).
    if (GAME_COUNT > LIST_VISIBLE) {
        FillRectC(dc, {572, 142, 576, 738}, COL_POSTER);
        int thumbH = std::max(40, 596 * LIST_VISIBLE / GAME_COUNT);
        int thumbY = 142 + (596 - thumbH) * g_scroll /
                               std::max(1, GAME_COUNT - LIST_VISIBLE);
        FillRectC(dc, {572, thumbY, 576, thumbY + thumbH}, COL_ACCENT);
    }

    // Right panel (608,82 648x668), cover slot 640,106 584x300.
    const Game& gm = GAMES[g_sel];
    RECT panel = {608, 82, 1256, 750};
    FillRectC(dc, panel, COL_PANEL);
    FrameRectC(dc, panel, COL_BORDER, 1);
    RECT img = COVER_RECT;
    FillRectC(dc, img, COL_POSTER);
    if (g_cover[g_sel] && g_cover[g_sel]->GetLastStatus() == Ok) {
        Graphics g(dc);
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        UINT iw = g_cover[g_sel]->GetWidth(), ih = g_cover[g_sel]->GetHeight();
        int bw = img.right - img.left, bh = img.bottom - img.top;
        // DOS fits the cover inside 440x276, centred in the slot.
        int w = 440, h = iw ? (int)((long long)440 * ih / iw) : 276;
        if (h > 276) { h = 276; w = ih ? (int)((long long)276 * iw / ih) : 440; }
        int dx = img.left + (bw - w) / 2, dy = img.top + (bh - h) / 2;
        g.DrawImage(g_cover[g_sel], dx, dy, w, h);
        FrameRectC(dc, {dx, dy, dx + w, dy + h}, COL_BORDER, 1);
    } else {
        // Low-key placeholder (DOS: title 34->27 dim, slot 19->15 faint).
        Text(dc, TitleOf(gm), {img.left + 22, img.top + 104, img.right - 22,
                               img.top + 148},
             COL_DIM, 24, false,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        Text(dc, std::wstring(T().noCover) + L" · Info\\" + gm.code +
                     L".jpg " + T().coverHint,
             {img.left + 22, img.top + 156, img.right - 22, img.top + 184},
             COL_DIM, 13, false,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    FrameRectC(dc, img, COL_BORDER, 1);

    // Title 36->29, meta 21->17, badge 18->14 on the meta row.
    GameStatus st = StatusOf(gm);
    Text(dc, TitleOf(gm), {640, 414, 1224, 450}, COL_ACCENT, 26, false,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    int badgeW = TextWidth(dc, BadgeText(st), 13) + 22;
    Text(dc, gm.subtitle[g_lang], {640, 452, 1224 - badgeW - 12, 478},
         COL_MUTED, 15, false,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    DrawBadge(dc, {1224 - badgeW, 450, 1224, 476}, st, 13);

    // Description 23->18, wrapped and measured first so it is never
    // truncated; the detail lines flow below it.  (DOS puts its
    // three-line detail above the description, but PC98 carries extra
    // control/path/menu lines, so the description gets first claim on
    // the height and everything else is measured around it.)
    int dy = 486;
    std::wstring desc = DescOf(gm);
    int descCap = st == ST_MISSING ? 96 : 138; // missing box needs room
    int descH = std::min(WrapHeight(dc, desc, 584, 15), descCap);
    Text(dc, desc, {640, dy, 1224, dy + descH}, COL_TEXT, 15, false,
         DT_LEFT | DT_WORDBREAK);
    dy += descH + 12;
    FillRectC(dc, {640, dy - 6, 1224, dy - 5}, COL_BORDER);

    // Three-line detail (RetroDOS direction): status / music+save /
    // controls, 22/21/17 -> 18/17/14, each wrapped and measured.
    // Missing media turns line 1 into the next-step instruction.
    if (st == ST_PLAYABLE) {
        std::wstring line1 = std::wstring(T().detailStatus) + L"：" +
                             T().playable +
                             (g_lang == LANG_ZH ? L" — 按 Enter 啟動"
                              : g_lang == LANG_EN ? L" — press Enter to launch"
                                                  : L" — Enter で起動");
        if (!Exists(g_base + L"\\FONT.ROM"))
            line1 += g_lang == LANG_ZH ? L"（注意：FONT.ROM 未放，選單文字會空白）"
                     : g_lang == LANG_EN ? L" (note: FONT.ROM missing, menu text blank)"
                                         : L"（注意：FONT.ROM がないと文字が空白）";
        int h = WrapHeight(dc, line1, 584, 15);
        Text(dc, line1, {640, dy, 1224, dy + h}, COL_TEXT, 15, false,
             DT_LEFT | DT_WORDBREAK);
        dy += h + 4;
    } else if (st == ST_MISSING) {
        std::wstring next;
        if (!EntryExists(gm))
            next = g_lang == LANG_ZH
                ? std::wstring(L"下一步：把自備遊戲檔案放進 GAME\\") + gm.code +
                      L"\\（需要 " + gm.entry + L"，或不解開的 .FDI/.HDI/.D88/.HDM 映像），放好按 F5 重新掃描。"
                : g_lang == LANG_EN
                ? std::wstring(L"Next step: put your own game files in GAME\\") +
                      gm.code + L"\\ (needs " + gm.entry + L", or unextracted .FDI/.HDI/.D88/.HDM images), then press F5 to rescan."
                : std::wstring(L"次の手順：自備ゲームファイルを GAME\\") + gm.code +
                      L"\\ に置き（" + gm.entry + L" が必要）、F5 で再スキャン。";
        else
            next = g_lang == LANG_ZH
                ? std::wstring(L"下一步：引擎 engines\\") + gm.engine +
                      L" 不見了，請重套更新包（只換選單與 engines），再按 F5 重新掃描。"
                : g_lang == LANG_EN
                ? std::wstring(L"Next step: engine engines\\") + gm.engine +
                      L" is missing; re-apply the update, then press F5 to rescan."
                : std::wstring(L"次の手順：エンジン engines\\") + gm.engine +
                      L" がありません。更新を再適用し、F5 で再スキャン。";
        int boxH = WrapHeight(dc, next, 552, 15) + 16;
        RECT box = {640, dy, 1224, dy + boxH};
        FillRectC(dc, box, RGB(0x2A, 0x21, 0x12));
        FrameRectC(dc, box, COL_ACCENT, 1);
        Text(dc, next, {box.left + 16, box.top + 8, box.right - 16,
                        box.bottom - 8},
             COL_ACCENT, 15, false, DT_LEFT | DT_WORDBREAK);
        dy += boxH + 8;
    } else {
        std::wstring line1 = std::wstring(T().detailStatus) + L"：" +
                             T().mediaFound +
                             (g_lang == LANG_ZH ? L" — 遊戲檔案在，引擎還不能玩，不用再放檔案"
                              : g_lang == LANG_EN ? L" — game files are there; the engine cannot play it yet, nothing more to add"
                                                  : L" — ゲームファイルはあります。エンジン未対応で、追加は不要です");
        int h = WrapHeight(dc, line1, 584, 15);
        Text(dc, line1, {640, dy, 1224, dy + h}, COL_MUTED, 15, false,
             DT_LEFT | DT_WORDBREAK);
        dy += h + 4;
    }
    std::wstring line2 = std::wstring(T().detailMusic) + L"：" + MusicLabel(gm) +
                         L" · " + (HasSave(gm) ? T().hasSave : T().noSave) +
                         L"（saves\\" + gm.code + L"）";
    {
        int h = WrapHeight(dc, line2, 584, 15);
        Text(dc, line2, {640, dy, 1224, dy + h}, COL_TEXT, 15, false,
             DT_LEFT | DT_WORDBREAK);
        dy += h + 4;
    }
    std::wstring line3 = std::wstring(T().detailControl) + L"：" + ControlLabel(gm);
    {
        int h = WrapHeight(dc, line3, 584, 13);
        Text(dc, line3, {640, dy, 1224, dy + h}, COL_MUTED, 13, false,
             DT_LEFT | DT_WORDBREAK);
        dy += h + 6;
    }
    // Paths demoted to one small muted line (debugging still finds them).
    std::wstring meta = std::wstring(L"GAME\\") + gm.code + L"\\" + gm.entry +
                        L" · engines\\" + gm.engine + L" · Info\\" + gm.code + L".jpg";
    Text(dc, meta, {640, dy, 1224, dy + 20}, COL_DIM, 13, false,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    dy += 24;
    // Menu-function note, only when the measured lines above leave room.
    if (dy + 20 <= panel.bottom - 8)
        Text(dc, std::wstring(T().menuFunc) + L"：" +
                     (g_lang == LANG_ZH ? std::wstring(L"F1 說明 · F2 設定 · ") + LangHint() + L" · F5 重新掃描"
                      : g_lang == LANG_EN ? std::wstring(L"F1 help · F2 settings · ") + LangHint() + L" · F5 rescan"
                      : std::wstring(L"F1 ヘルプ · F2 設定 · ") + LangHint() + L" · F5 再スキャン"),
             {640, dy, 1224, dy + 20}, COL_DIM, 13, false,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // Footer: DOS band 758 h42, text 20->16, centred.
    FillRectC(dc, {0, 758, rc.right, 800}, COL_HEADER);
    FillRectC(dc, {0, 758, rc.right, 759}, COL_BORDER);
    Text(dc, WithNextLang(T().footer), {24, 758, rc.right - 24, 800},
         COL_MUTED, 14, false,
         DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    BitBlt(screen, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

// ---------- launch ----------
static void Launch(int idx, bool direct = false) {
    const Game& gm = GAMES[idx];
    if (!direct) { g_sel = idx; SaveSelection(); }
    if (!gm.ready) {
        MessageBoxW(g_main, (TitleOf(gm) + L"\n\n" + T().notReadyBody).c_str(),
                    T().notReady, MB_ICONINFORMATION);
        return;
    }
    std::wstring exe = g_base + L"\\engines\\" + gm.engine;
    // Entry file present: folder mode. Only images present: hand the engine
    // the folder and let it read the images (RETRO_START_PROGRAM = entry).
    // Always hand the engine the folder: it merges extracted files,
    // A/B subfolders and disk images (first copy wins), so a second
    // disk beside extracted A files is no longer ignored.
    std::wstring arg = g_base + L"\\GAME\\" + gm.code;
    if (!Exists(exe) || !MediaExists(gm)) {
        std::wstring msg = std::wstring(T().missingTitle) + L":\n";
        if (!Exists(exe)) msg += exe + L"\n";
        if (!MediaExists(gm)) msg += arg + L"\\" + gm.entry + L"\n";
        msg += T().missingBody;
        MessageBoxW(g_main, msg.c_str(), T().missingTitle, MB_ICONERROR);
        return;
    }
    if (!direct && IniGet(gm.code, L"confirm", L"1") == L"1") {
        std::wstring msg = TitleOf(gm) + L"\n\nGAME\\" + gm.code + L"\\" + gm.entry;
        if (MessageBoxW(g_main, msg.c_str(), T().confirmTitle,
                        MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
            return;
    }
    auto setenv = [](const wchar_t* name, const std::wstring& v) {
        SetEnvironmentVariableW(name, v.empty() ? nullptr : v.c_str());
    };
    setenv(L"RETRO_GAME_ID", gm.code);
    setenv(L"RETRO_START_PROGRAM", gm.entry);
    setenv(L"RETRO_GAME_TITLE", gm.code);
    setenv(L"RUSTY_ROM_DIR", g_base); // FONT.ROM etc. next to the menu
    std::wstring saveDir = g_base + L"\\saves\\" + gm.code;
    CreateDirectoryW((g_base + L"\\saves").c_str(), nullptr);
    CreateDirectoryW(saveDir.c_str(), nullptr);
    setenv(L"RUSTY_SAVE_DIR", saveDir);
    // STRICT 4:3 RULE (Chang, 2026-12-15): window is 4:3 by default and
    // fullscreen keeps 4:3 centred with solid side bars. The old F2
    // 16:10 choice is retired; a saved aspect=16:10 no longer applies.
    setenv(L"RUSTY_ASPECT", L"");
    setenv(L"RUSTY_SCALE", IniGet(gm.code, L"scale", L"2"));
    setenv(L"RUSTY_RENDERER",
           IniGet(gm.code, L"renderer", L"gpu") == L"cpu" ? L"cpu" : L"");
    std::wstring filter = IniGet(gm.code, L"filter", L"sharp");
    setenv(L"RUSTY_FILTER",
           (filter == L"sharp" || filter == L"original" || filter == L"nearest" ||
            filter == L"scanlines" || filter == L"xbrz" || filter == L"hqx" ||
            filter == L"supereagle" || filter == L"crt" || filter == L"scalefx")
               ? filter : L"sharp");
    // CRT five parameters, SSF2T-style defaults 60/30/on/on/on.
    setenv(L"RETRO_CRT_SCAN", IniGet(gm.code, L"crt_scan", L"60"));
    setenv(L"RETRO_CRT_CURVE", IniGet(gm.code, L"crt_curve", L"30"));
    setenv(L"RETRO_CRT_MASK", IniGet(gm.code, L"crt_mask", L"1"));
    setenv(L"RETRO_CRT_GLOW", IniGet(gm.code, L"crt_glow", L"1"));
    setenv(L"RETRO_CRT_VIGNETTE", IniGet(gm.code, L"crt_vignette", L"1"));
    setenv(L"RUSTY_GODMODE",
           (gm.cheats && IniGet(gm.code, L"godmode", L"0") == L"1")
               ? L"1" : L"");
    setenv(L"RUSTY_MUTE", IniGet(gm.code, L"mute", L"0") == L"1" ? L"1" : L"");
    setenv(L"RUSTY_NO_STARTUP",
           IniGet(gm.code, L"skip_startup", L"0") == L"1" ? L"1" : L"");
    // MPU-PC98 MIDI In/Out (engines: runtime/mpu_pc98.c, ports E0D0h/E0D2h).
    // Honest scope: the current FM games do not read MIDI In; this is for
    // future MIDI games/sequencers. Defaults: In=None, Out=USB MIDI.
    // PM2 defaults to FM: MidiOut None (and In None) means no MPU board at
    // E0D0h, so the game falls back to FM. Picking a MidiOut device puts
    // the board back and the game attempts MT-32 MIDI (see F1 help).
    std::wstring midiIn = IniGet(gm.code, L"MidiInDevice", L"None");
    std::wstring midiOut = IniGet(gm.code, L"MidiOutDevice",
                                  std::wstring(gm.code) == L"PM2" ? L"None" : L"USB MIDI");
    setenv(L"RETROPC98_MIDI_IN_DEVICE", midiIn);
    setenv(L"RETROPC98_MIDI_OUT_DEVICE", midiOut);
    setenv(L"RETROPC98_MIDI_BOARD",
           (midiIn == L"None" && midiOut == L"None") ? L"off" : L"");
    // 大航海時代2: HDD path is the verified main-menu route (M3).
    setenv(L"KOUKAI_INT7E_HDD",
           std::wstring(gm.code) == L"KOUKAI2" ? L"1" : L"");

    std::wstring cmd = L"\"" + exe + L"\" \"" + arg + L"\"";
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(0);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    /* Menu hide (Chang, 2026-12-15, same rule on all three Retro
       menus): hide only once the engine actually started, so a
       launch failure still reports on a visible menu; the menu
       comes back below when the game exits. */
    if (CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, 0,
                       nullptr, g_base.c_str(), &si, &pi)) {
        if (g_main) ShowWindow(g_main, SW_HIDE);
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        MessageBoxW(g_main, (TitleOf(gm) + L" " + T().launchFail).c_str(),
                    T().launchFail, MB_ICONERROR);
    }
    if (!direct && g_main) {
        LoadCovers();
        ShowWindow(g_main, SW_SHOW);
        SetForegroundWindow(g_main);
        SetFocus(g_main);
        InvalidateRect(g_main, nullptr, TRUE);
    }
}

// ---------- F1 help (trilingual) ----------
static const wchar_t* HELP_TEXT[3] = {
 L"RetroPC98 說明\r\n\r\n"
 L"感謝 karmasugar 的 rusty-bin（MIT），本專案是它的 fork／衍生。\r\n"
 L"遊戲請自備，本包不含遊戲與 ROM。\r\n\r\n"
 L"選單：↑↓ 選擇，Enter 啟動，F1 說明，F2 設定，F3 語言，\r\n"
 L"F5 重新掃描，Esc 離開。手把：D-Pad／左搖桿選擇，A／Start 啟動。\r\n\r\n"
 L"放法：遊戲放 GAME\\<代號>\\（整款檔案放同一資料夾，\r\n"
 L"或 .FDI／.HDI／.D88／.HDM 映像不解開），\r\n"
 L"FONT.ROM 放 RetroPC98.exe 同一層。放好按 F5。\r\n\r\n"
 L"操作：方向鍵移動，Z／X 動作，Enter 確認，Esc 回遊戲選單；\r\n"
 L"滑鼠遊戲點選操作。手把：A=Z、X=X、Y=Z+X、Start=Enter、Select=暫停。\r\n\r\n"
 L"畫面：Alt+Enter／F11 全螢幕，F10 切換濾鏡。\r\n"
 L"濾鏡與 MIDI 在 F2 設定。\r\n\r\n"
 L"金手指（Rusty／突擊美少女）：CAPS 無敵開／關，F12 過關。\r\n\r\n"
 L"Esc／F1 返回選單。",
 L"RetroPC98 help\r\n\r\n"
 L"Thanks to karmasugar's rusty-bin (MIT); this is a fork / derivative.\r\n"
 L"Bring your own games; no game data or ROMs are included.\r\n\r\n"
 L"Menu: Up/Down select, Enter launch, F1 help, F2 settings,\r\n"
 L"F3 language, F5 rescan, Esc quit. Pad: D-Pad/stick, A/Start.\r\n\r\n"
 L"Files: put each game in GAME\\<code>\\ (all its files together,\r\n"
 L"or unextracted .FDI/.HDI/.D88/.HDM images), and FONT.ROM\r\n"
 L"next to RetroPC98.exe. Then press F5.\r\n\r\n"
 L"Controls: arrows move, Z/X act, Enter confirm, Esc game menu;\r\n"
 L"mouse games are click-driven. Pad: A=Z, X=X, Y=Z+X,\r\n"
 L"Start=Enter, Select=pause.\r\n\r\n"
 L"Display: Alt+Enter/F11 fullscreen, F10 cycles the filter.\r\n"
 L"Filter and MIDI are set in F2.\r\n\r\n"
 L"Cheats (Rusty / Totsugeki! Mix): CAPS god mode, F12 stage clear.\r\n\r\n"
 L"Esc / F1 back to the menu.",
 L"RetroPC98 ヘルプ\r\n\r\n"
 L"karmasugar の rusty-bin（MIT）に感謝します。本作はその fork／派生です。\r\n"
 L"ゲームはご自身でご用意ください。ゲームや ROM は同梱しません。\r\n\r\n"
 L"メニュー：↑↓ 選択、Enter 起動、F1 ヘルプ、F2 設定、F3 言語、\r\n"
 L"F5 再スキャン、Esc 終了。パッド：十字キー／スティック、A／Start。\r\n\r\n"
 L"配置：ゲームは GAME\\<code>\\ へ（全ファイルを同じフォルダに、\r\n"
 L"または .FDI／.HDI／.D88／.HDM イメージのまま）、\r\n"
 L"FONT.ROM は RetroPC98.exe と同じ場所へ。置いたら F5。\r\n\r\n"
 L"操作：方向キー移動、Z／X アクション、Enter 決定、Esc ゲームメニュー。\r\n"
 L"マウスゲームはクリック操作。パッド：A=Z、X=X、Y=Z+X、\r\n"
 L"Start=Enter、Select=一時停止。\r\n\r\n"
 L"画面：Alt+Enter／F11 全画面、F10 フィルタ切替。\r\n"
 L"フィルタと MIDI は F2 で設定します。\r\n\r\n"
 L"チート（Rusty／突撃！ミックス）：CAPS 無敵、F12 ステージクリア。\r\n\r\n"
 L"Esc／F1 でメニューに戻ります。",
};
static HWND g_helpEdit = nullptr;
// F1 follows the RetroDOS help screen proportions: header 66, panel
// inset 24/82, title 26->21, body 20->16, footer band 42 text 20->16.
// The title line of HELP_TEXT is painted separately at 21; the EDIT
// below it carries the body at 16 (its line height follows the font).
static LRESULT CALLBACK HelpProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_SIZE && g_helpEdit) {
        int cw = LOWORD(lp), ch = HIWORD(lp);
        MoveWindow(g_helpEdit, 56, 98, std::max(50, cw - 112),
                   std::max(50, ch - 164), TRUE);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        FillRectC(dc, rc, COL_BG);
        FillRectC(dc, {0, 0, rc.right, 66}, COL_HEADER);
        FillRectC(dc, {0, 66, rc.right, 68}, COL_ACCENT);
        Text(dc, T().helpTitle, {28, 8, rc.right - 28, 58}, COL_ACCENT, 19,
             false, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        FillRectC(dc, {24, 82, rc.right - 24, rc.bottom - 50}, COL_PANEL);
        FrameRectC(dc, {24, 82, rc.right - 24, rc.bottom - 50}, COL_BORDER, 1);
        FillRectC(dc, {0, rc.bottom - 42, rc.right, rc.bottom}, COL_HEADER);
        FillRectC(dc, {0, rc.bottom - 42, rc.right, rc.bottom - 41},
                  COL_BORDER);
        Text(dc, g_lang == LANG_EN
                     ? L"Esc / F1 back to menu, Up/Down / wheel scroll"
                 : g_lang == LANG_JA
                     ? L"Esc / F1\u3067\u30e1\u30cb\u30e5\u30fc\u3078\u3001\u2191\u2193/\u30db\u30a4\u30fc\u30eb"
                     : L"按 Esc / F1 返回選單，↑↓ / 滾輪捲動",
             {24, rc.bottom - 42, rc.right - 24, rc.bottom},
             COL_MUTED, 16, false, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_CTLCOLOREDIT) {
        SetTextColor((HDC)wp, COL_TEXT);
        SetBkColor((HDC)wp, COL_PANEL);
        static HBRUSH bg = CreateSolidBrush(COL_PANEL);
        return (LRESULT)bg;
    }
    if (msg == WM_KEYDOWN && (wp == VK_ESCAPE || wp == VK_F1)) {
        DestroyWindow(hwnd); return 0;
    }
    if (msg == WM_DESTROY) { g_helpEdit = nullptr; EnableWindow(g_main, TRUE); SetFocus(g_main); }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
// Cap a dialog to the work area and centre it (F1/F2 never open
// taller than the screen; Chang 2026-12-15 F2 confirm off-screen).
static void FitDialog(int wantW, int wantH, int& x, int& y, int& w, int& h) {
    RECT wa;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0))
        wa = {0, 0, GetSystemMetrics(SM_CXSCREEN),
              GetSystemMetrics(SM_CYSCREEN)};
    w = std::min(wantW, (int)(wa.right - wa.left - 16));
    h = std::min(wantH, (int)(wa.bottom - wa.top - 16));
    x = wa.left + (wa.right - wa.left - w) / 2;
    y = wa.top + (wa.bottom - wa.top - h) / 2;
}
static void ShowHelp(HINSTANCE inst) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = HelpProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(COL_BG);
    wc.lpszClassName = L"RetroPC98Help";
    RegisterClassW(&wc);
    int fx, fy, fw, fh;
    FitDialog(1280, 800, fx, fy, fw, fh); // DOS help fills the 1280x800 menu
    HWND win = CreateWindowExW(0, wc.lpszClassName, T().helpTitle,
                               WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                                   WS_THICKFRAME,
                               fx, fy, fw, fh,
                               g_main, nullptr, inst, nullptr);
    RECT crc; GetClientRect(win, &crc);
    // Skip the title line + blank line; HelpProc paints it at 21px.
    const wchar_t* body = wcsstr(HELP_TEXT[g_lang], L"\r\n\r\n");
    body = body ? body + 4 : HELP_TEXT[g_lang];
    HWND edit = CreateWindowExW(
        0, L"EDIT", body,
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
            ES_AUTOVSCROLL,
        56, 98, std::max(50L, crc.right - 112),
        std::max(50L, crc.bottom - 164), win, nullptr, inst, nullptr);
    g_helpEdit = edit;
    HFONT f = MakeFont(14, false); // screenshot-measured DOS help body
    SendMessageW(edit, WM_SETFONT, (WPARAM)f, TRUE);
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(0, 0));
    EnableWindow(g_main, FALSE);
    ShowWindow(win, SW_SHOW);
    SetFocus(edit);
}

// ---------- F2 settings: all dropdowns, Left/Right picks, no typing ----------
struct Row {
    const wchar_t* name;
    const wchar_t* label[3];
    const wchar_t* def;
    std::vector<std::wstring> values;        // stored ini values (device names are dynamic)
    bool onOff;                              // display 開/關 etc.
    bool global;                             // language row
};
// System MIDI device names for the F2 dropdowns. "None" always first;
// MidiOut also keeps the generic "USB MIDI" entry (the engine matches by
// substring, so it finds e.g. "2- USB MIDI" even if the exact name shifts).
static std::vector<std::wstring> MidiInChoices() {
    std::vector<std::wstring> v{L"None"};
    for (UINT i = 0, n = midiInGetNumDevs(); i < n; i++) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR &&
            caps.szPname[0])
            v.push_back(caps.szPname);
    }
    return v;
}
static std::vector<std::wstring> MidiOutChoices() {
    std::vector<std::wstring> v{L"None", L"USB MIDI"};
    for (UINT i = 0, n = midiOutGetNumDevs(); i < n; i++) {
        MIDIOUTCAPSW caps{};
        if (midiOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR &&
            caps.szPname[0] && std::wstring(caps.szPname) != L"USB MIDI")
            v.push_back(caps.szPname);
    }
    return v;
}
static std::vector<Row> MakeRows(int gameIdx) {
    bool pm2 = std::wstring(GAMES[gameIdx].code) == L"PM2";
    return {
     {L"aspect", {L"畫面比例（固定 4:3）", L"Aspect ratio (fixed 4:3)", L"画面比（4:3固定）"}, L"4:3",
      {L"4:3"}, false, false},
     {L"scale", {L"視窗倍率", L"Window scale", L"ウィンドウ倍率"}, L"2",
      {L"1", L"2", L"3"}, false, false},
     {L"renderer", {L"渲染", L"Renderer", L"レンダラ"}, L"gpu",
      {L"gpu", L"cpu"}, false, false},
     {L"filter", {L"起始濾鏡", L"Starting filter", L"開始フィルタ"}, L"sharp",
      {L"sharp", L"original", L"nearest", L"scanlines", L"xbrz", L"hqx",
       L"supereagle", L"crt", L"scalefx"}, false, false},
     {L"crt_scan", {L"CRT 掃描線 Scanline %", L"CRT scanline %", L"CRT 走査線 %"},
      L"60", {L"0", L"10", L"20", L"30", L"40", L"50", L"60", L"70", L"80",
              L"90", L"100"}, false, false},
     {L"crt_curve", {L"CRT 曲率 Curvature %", L"CRT curvature %", L"CRT 曲率 %"},
      L"30", {L"0", L"10", L"20", L"30", L"40", L"50", L"60", L"70", L"80",
              L"90", L"100"}, false, false},
     {L"crt_mask", {L"CRT 磷光罩 Phosphor mask", L"CRT phosphor mask",
                    L"CRT 蛍光マスク"}, L"1", {L"1", L"0"}, true, false},
     {L"crt_glow", {L"CRT 輝光 Glow", L"CRT glow", L"CRT グロー"}, L"1",
      {L"1", L"0"}, true, false},
     {L"crt_vignette", {L"CRT 暗角 Vignette", L"CRT vignette", L"CRT ビネット"},
      L"1", {L"1", L"0"}, true, false},
     {L"mute", {L"靜音", L"Mute", L"ミュート"}, L"0", {L"0", L"1"}, true, false},
     {L"MidiInDevice",
      {L"MIDI In 裝置", L"MIDI In device", L"MIDI In 装置"},
      L"None", MidiInChoices(), false, false},
     {L"MidiOutDevice",
      {L"MIDI Out 裝置", L"MIDI Out device", L"MIDI Out 装置"},
      pm2 ? L"None" : L"USB MIDI", MidiOutChoices(), false, false},
     {L"godmode", {L"啟動即無敵（C-Lab 兩款）", L"God mode at start (C-Lab)",
                   L"開始時無敵（C-Lab）"}, L"0", {L"0", L"1"}, true, false},
     {L"skip_startup", {L"跳過開頭 logo", L"Skip startup logo",
                        L"起動ロゴをスキップ"}, L"0", {L"0", L"1"}, true, false},
     {L"confirm", {L"啟動前確認", L"Confirm before launch", L"起動前確認"}, L"1",
      {L"1", L"0"}, true, false},
    };
}
static std::vector<Row> ROWS; // rebuilt on each F2 open (device lists change)
static HWND g_combo[24];
static int g_settingsGame = 0;

static std::wstring DetectionText(int idx) {
    const Game& gm = GAMES[idx];
    auto mark = [](bool ok) -> std::wstring { return ok ? T().okMark : T().missMark; };
    std::wstring s;
    s += mark(Exists(g_base + L"\\engines\\" + gm.engine)) + T().detectEngine +
         L"engines\\" + gm.engine + L"\r\n";
    s += mark(MediaExists(gm)) +
         T().detectGame + L"GAME\\" + gm.code + L"\\" + gm.entry +
         (ImagesExist(gm) && !EntryExists(gm) ? L" (FDI/HDI image)" : L"") + L"\r\n";
    s += mark(Exists(g_base + L"\\FONT.ROM")) + T().detectFont + L"\r\n";
    s += mark(Exists(g_base + L"\\ym2608_adpcm_rom.bin")) + T().detectAdpcm + L"\r\n";
    s += mark(Exists(CoverPath(gm)) ||
              Exists(g_base + L"\\Info\\default.jpg")) +
         T().detectCover + L"Info\\" + gm.code +
         L".jpg\r\n" + T().detectHint;
    return s;
}
static void SaveSettings(HWND win) {
    const wchar_t* key = GAMES[g_settingsGame].code;
    for (size_t i = 0; i < ROWS.size(); i++) {
        int sel = (int)SendMessageW(g_combo[i], CB_GETCURSEL, 0, 0);
        if (sel < 0) sel = 0;
        std::wstring v = ROWS[i].values[(size_t)sel];
        if (ROWS[i].global) {
            IniSet(L"UI", L"Language", v);
            g_lang = v == L"en" ? LANG_EN : v == L"ja" ? LANG_JA : LANG_ZH;
        } else {
            IniSet(key, ROWS[i].name, v);
        }
    }
    DestroyWindow(win);
    InvalidateRect(g_main, nullptr, TRUE);
}
// F2 layout (Chang 2026-12-15): RetroDOS settings proportions — panel
// 920 wide, title 28->22, group 16->13, row 19->15, note 17->14.
// DOS text rows pitch at 21; Win32 combo boxes cannot close that
// short, so rows pitch at 24 (the tightest that keeps the closed
// combo readable). Window capped to work area, rows in a scrollable
// panel, Save/Cancel fixed in the footer and always visible.
// Language is main-header F3 only.
static HWND g_settingsWin = nullptr, g_settingsPanel = nullptr;
static HWND g_settingsOk = nullptr, g_settingsCancel = nullptr;
static int g_settingsScrollY = 0, g_settingsContentH = 0;
static const int SETTINGS_FOOTER_H = 56;
static void SettingsScrollTo(int y) {
    if (!g_settingsPanel) return;
    RECT rc; GetClientRect(g_settingsPanel, &rc);
    int maxY = std::max(0, g_settingsContentH - (int)rc.bottom);
    y = std::max(0, std::min(y, maxY));
    if (y == g_settingsScrollY) return;
    int dy = g_settingsScrollY - y;
    g_settingsScrollY = y;
    ScrollWindowEx(g_settingsPanel, 0, dy, nullptr, nullptr, nullptr,
                   nullptr, SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
    SCROLLINFO si{sizeof(si), SIF_POS, 0, 0, 0, y, 0};
    SetScrollInfo(g_settingsPanel, SB_VERT, &si, TRUE);
    UpdateWindow(g_settingsPanel);
}
static void SettingsScrollInfo() {
    if (!g_settingsPanel) return;
    RECT rc; GetClientRect(g_settingsPanel, &rc);
    SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS, 0,
                  std::max(0, g_settingsContentH - 1),
                  (UINT)std::max(1L, rc.bottom), g_settingsScrollY, 0};
    SetScrollInfo(g_settingsPanel, SB_VERT, &si, TRUE);
    SettingsScrollTo(g_settingsScrollY);
}
static void SettingsEnsureVisible(HWND ctl) {
    if (!g_settingsPanel || !ctl || GetParent(ctl) != g_settingsPanel)
        return;
    RECT rc, pc;
    GetWindowRect(ctl, &rc);
    MapWindowPoints(nullptr, g_settingsPanel, (POINT*)&rc, 2);
    GetClientRect(g_settingsPanel, &pc);
    int h = std::min(34L, rc.bottom - rc.top);
    if (rc.top < 4) SettingsScrollTo(g_settingsScrollY + rc.top - 8);
    else if (rc.top + h > pc.bottom - 4)
        SettingsScrollTo(g_settingsScrollY + rc.top + h - pc.bottom + 8);
}
static LRESULT CALLBACK SettingsPanelProc(HWND h, UINT msg, WPARAM wp,
                                          LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        FillRectC(dc, rc, COL_BG);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN: {
        SetTextColor((HDC)wp, COL_TEXT);
        SetBkColor((HDC)wp, COL_BG);
        SetBkMode((HDC)wp, TRANSPARENT);
        static HBRUSH bg = CreateSolidBrush(COL_BG);
        return (LRESULT)bg;
    }
    case WM_VSCROLL: {
        RECT rc; GetClientRect(h, &rc);
        int y = g_settingsScrollY;
        switch (LOWORD(wp)) {
        case SB_LINEUP: y -= 36; break;
        case SB_LINEDOWN: y += 36; break;
        case SB_PAGEUP: y -= (int)rc.bottom - 36; break;
        case SB_PAGEDOWN: y += (int)rc.bottom - 36; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: {
            SCROLLINFO si{sizeof(si), SIF_TRACKPOS, 0, 0, 0, 0, 0};
            GetScrollInfo(h, SB_VERT, &si);
            y = si.nTrackPos;
            break;
        }
        case SB_TOP: y = 0; break;
        case SB_BOTTOM: y = g_settingsContentH; break;
        }
        SettingsScrollTo(y);
        return 0;
    }
    case WM_MOUSEWHEEL:
        SettingsScrollTo(g_settingsScrollY - GET_WHEEL_DELTA_WPARAM(wp) / 2);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
static LRESULT CALLBACK SettingsChildProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    WNDPROC orig = (WNDPROC)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_MOUSEWHEEL && GetParent(h) == g_settingsPanel) {
        SettingsScrollTo(g_settingsScrollY - GET_WHEEL_DELTA_WPARAM(wp) / 2);
        return 0;
    }
    if (msg == WM_SETFOCUS) SettingsEnsureVisible(h);
    if (msg == WM_KEYDOWN) {
        wchar_t cls[32];
        bool combo = GetClassNameW(h, cls, 32) && !lstrcmpiW(cls, L"ComboBox");
        bool dropped = combo && SendMessageW(h, CB_GETDROPPEDSTATE, 0, 0);
        if (wp == VK_ESCAPE && !dropped) {
            PostMessageW(g_settingsWin, WM_COMMAND, IDCANCEL, 0); return 0;
        }
        if (wp == VK_F2 || (wp == VK_RETURN && !dropped)) {
            PostMessageW(g_settingsWin, WM_COMMAND, IDOK, 0); return 0;
        }
        if (!dropped && combo && (wp == VK_LEFT || wp == VK_RIGHT)) {
            int n = (int)SendMessageW(h, CB_GETCOUNT, 0, 0);
            int cur = (int)SendMessageW(h, CB_GETCURSEL, 0, 0);
            if (n > 0)
                SendMessageW(h, CB_SETCURSEL,
                             cur < 0 ? 0 : (cur + (wp == VK_LEFT ? -1 : 1) + n) % n, 0);
            return 0;
        }
        if (!dropped && (wp == VK_UP || wp == VK_DOWN || wp == VK_TAB)) {
            bool back = wp == VK_UP || (wp == VK_TAB && GetKeyState(VK_SHIFT) < 0);
            HWND next = GetNextDlgTabItem(GetParent(h), h, back);
            if (next) { SetFocus(next); SettingsEnsureVisible(next); }
            return 0;
        }
    }
    return CallWindowProcW(orig, h, msg, wp, lp);
}
static void SubclassSettingsChild(HWND ctl) {
    WNDPROC orig = (WNDPROC)SetWindowLongPtrW(ctl, GWLP_WNDPROC,
                                              (LONG_PTR)SettingsChildProc);
    SetWindowLongPtrW(ctl, GWLP_USERDATA, (LONG_PTR)orig);
}
static LRESULT CALLBACK SettingsProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_SIZE) {
        int cw = LOWORD(lp), ch = HIWORD(lp);
        if (g_settingsPanel)
            MoveWindow(g_settingsPanel, 0, 64, cw,
                       ch - 64 - SETTINGS_FOOTER_H, TRUE);
        if (g_settingsOk)
            MoveWindow(g_settingsOk, cw - 252, ch - SETTINGS_FOOTER_H + 10,
                       112, 36, TRUE);
        if (g_settingsCancel)
            MoveWindow(g_settingsCancel, cw - 128, ch - SETTINGS_FOOTER_H + 10,
                       112, 36, TRUE);
        SettingsScrollInfo();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_GETMINMAXINFO) {
        MINMAXINFO* mm = (MINMAXINFO*)lp;
        mm->ptMinTrackSize.x = 640;
        mm->ptMinTrackSize.y = 420;
        return 0;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        // Title band: DOS settings title 28->22 at panel inset 40,
        // game code 21->17 at the right (DOS puts it after the title).
        FillRectC(dc, {0, 0, rc.right, 64}, COL_HEADER);
        FillRectC(dc, {0, 64, rc.right, 66}, COL_ACCENT);
        Text(dc, std::wstring(T().settingsTitle) +
                     TitleOf(GAMES[g_settingsGame]),
             {40, 8, rc.right - 200, 56}, COL_ACCENT, 20, false,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        Text(dc, GAMES[g_settingsGame].code, {rc.right - 200, 12,
                                             rc.right - 40, 52},
             COL_DIM, 15, false, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        FillRectC(dc, {0, rc.bottom - SETTINGS_FOOTER_H, rc.right, rc.bottom},
                  COL_HEADER);
        Text(dc, g_lang == LANG_EN
                     ? L"Up/Down rows, Left/Right pick, wheel scrolls"
                 : g_lang == LANG_JA
                     ? L"\u2191\u2193\u884c \u2190\u2192\u9078\u629e \u30db\u30a4\u30fc\u30eb"
                     : L"↑↓選列 ←→選擇 滾輪捲動",
             {40, rc.bottom - SETTINGS_FOOTER_H + 8, rc.right - 270,
              rc.bottom - 8},
             COL_MUTED, 13, false, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_MOUSEWHEEL) {
        SettingsScrollTo(g_settingsScrollY - GET_WHEEL_DELTA_WPARAM(wp) / 2);
        return 0;
    }
    if (msg == WM_COMMAND) {
        if (LOWORD(wp) == IDOK) { SaveSettings(hwnd); return 0; }
        if (LOWORD(wp) == IDCANCEL) { DestroyWindow(hwnd); return 0; }
    }
    if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT ||
        msg == WM_CTLCOLORLISTBOX || msg == WM_CTLCOLORBTN) {
        SetTextColor((HDC)wp, COL_TEXT);
        SetBkColor((HDC)wp, COL_BG);
        SetBkMode((HDC)wp, TRANSPARENT);
        static HBRUSH bg = CreateSolidBrush(COL_BG);
        return (LRESULT)bg;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
    if (msg == WM_DESTROY) {
        g_settingsWin = g_settingsPanel = nullptr;
        g_settingsOk = g_settingsCancel = nullptr;
        g_settingsScrollY = 0;
        EnableWindow(g_main, TRUE); SetFocus(g_main);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
// F2 groups in player language: display / sound / controls.
// Language is main-header F3 only; F2 has no language row.
static int RowGroup(const Row& r) {
    std::wstring n = r.name;
    if (n == L"language") return 0;
    if (n == L"mute" || n == L"MidiInDevice" || n == L"MidiOutDevice") return 2;
    if (n == L"godmode" || n == L"skip_startup" || n == L"confirm") return 3;
    return 1; // aspect/scale/renderer/filter/CRT
}
static const wchar_t* GroupName(int g) {
    return g == 1 ? T().groupDisplay : g == 2 ? T().groupSound : T().groupControl;
}
static void ShowSettings(HINSTANCE inst) {
    ROWS = MakeRows(g_sel);
    g_settingsGame = g_sel;
    const Game& gm = GAMES[g_sel];
    WNDCLASSW wc{};
    wc.lpfnWndProc = SettingsProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(COL_BG);
    wc.lpszClassName = L"RetroPC98Settings";
    RegisterClassW(&wc);
    WNDCLASSW pc{};
    pc.lpfnWndProc = SettingsPanelProc;
    pc.hInstance = inst;
    pc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    pc.hbrBackground = CreateSolidBrush(COL_BG);
    pc.lpszClassName = L"RetroPC98SettingsPanel";
    RegisterClassW(&pc);
    std::wstring title = std::wstring(T().settingsTitle) + TitleOf(gm);
    int fx, fy, fw, fh;
    // DOS settings panel is 920x668; here client 920 wide, title band
    // 64 + panel + footer 56, capped to the work area by FitDialog.
    RECT want{0, 0, 920, 724};
    AdjustWindowRectEx(&want, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                                  WS_THICKFRAME, FALSE, 0);
    FitDialog(want.right - want.left, want.bottom - want.top, fx, fy, fw, fh);
    HWND win = CreateWindowExW(0, wc.lpszClassName, title.c_str(),
                               WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                                   WS_THICKFRAME,
                               fx, fy, fw, fh,
                               g_main, nullptr, inst, nullptr);
    g_settingsWin = win;
    RECT crc; GetClientRect(win, &crc);
    g_settingsScrollY = 0;
    g_settingsContentH = 0;
    g_settingsPanel = CreateWindowExW(
        0, pc.lpszClassName, nullptr,
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPCHILDREN,
        0, 64, crc.right, crc.bottom - 64 - SETTINGS_FOOTER_H,
        win, nullptr, inst, nullptr);
    HFONT f = MakeFont(13, false);   // screenshot-measured DOS F2 row
    HFONT fh2 = MakeFont(12, false); // screenshot-measured group header
    int y = 10, lastGroup = 0;
    for (size_t i = 0; i < ROWS.size(); i++) {
        int grp = RowGroup(ROWS[i]);
        if (grp != 0 && grp != lastGroup) {
            HWND hd = CreateWindowExW(0, L"STATIC", GroupName(grp),
                                      WS_CHILD | WS_VISIBLE, 40, y + 1,
                                      820, 18, g_settingsPanel, nullptr,
                                      inst, nullptr);
            SendMessageW(hd, WM_SETFONT, (WPARAM)fh2, TRUE);
            y += 20; // DOS group pitch 21
            lastGroup = grp;
        }
        std::wstring cur = IniGet(gm.code, ROWS[i].name, ROWS[i].def);
        bool changed = cur != ROWS[i].def;
        std::wstring label = std::wstring(changed ? L"● " : L"○ ") + ROWS[i].label[g_lang];
        HWND lbl = CreateWindowExW(0, L"STATIC", label.c_str(),
                                   WS_CHILD | WS_VISIBLE, 40, y + 2,
                                   520, 21, g_settingsPanel, nullptr, inst,
                                   nullptr);
        SendMessageW(lbl, WM_SETFONT, (WPARAM)f, TRUE);
        g_combo[i] = CreateWindowExW(
            0, L"COMBOBOX", nullptr,
            WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP |
                WS_VSCROLL,
            580, y, 300, 300, g_settingsPanel, nullptr, inst, nullptr);
        SendMessageW(g_combo[i], WM_SETFONT, (WPARAM)f, TRUE);
        // Tightest closed-combo height that stays readable at 15px;
        // DOS text rows pitch 21, combo rows pitch 24 (see F2 note).
        SendMessageW(g_combo[i], CB_SETITEMHEIGHT, (WPARAM)-1, 18);
        SendMessageW(g_combo[i], CB_SETITEMHEIGHT, 0, 18);
        y += 24;
        bool known = false;
        for (auto& v : ROWS[i].values) known = known || v == cur;
        if (!known && !cur.empty()) ROWS[i].values.push_back(cur);
        int sel = 0;
        for (size_t v = 0; v < ROWS[i].values.size(); v++) {
            std::wstring disp = ROWS[i].values[v];
            if (ROWS[i].onOff) disp = disp == L"1" ? T().on : T().off;
            SendMessageW(g_combo[i], CB_ADDSTRING, 0, (LPARAM)disp.c_str());
            if (cur == ROWS[i].values[v]) sel = (int)v;
        }
        SendMessageW(g_combo[i], CB_SETCURSEL, sel, 0);
        SubclassSettingsChild(g_combo[i]);
    }
    int detY = y + 6;
    std::wstring detText = std::wstring(T().changedNote) + L"\r\n" +
                           DetectionText(g_sel);
    HWND det = CreateWindowExW(0, L"STATIC", detText.c_str(),
                               WS_CHILD | WS_VISIBLE, 40, detY, 820, 128,
                               g_settingsPanel, nullptr, inst, nullptr);
    SendMessageW(det, WM_SETFONT, (WPARAM)MakeFont(13, false), TRUE);
    g_settingsContentH = detY + 136;
    // Fixed footer: Save/Cancel always visible, never scrolled away.
    GetClientRect(win, &crc);
    g_settingsOk = CreateWindowExW(0, L"BUTTON", T().save,
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                              crc.right - 252, crc.bottom - SETTINGS_FOOTER_H + 10,
                              112, 36, win, (HMENU)IDOK, inst, nullptr);
    g_settingsCancel = CreateWindowExW(0, L"BUTTON", T().cancel,
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                  crc.right - 128,
                                  crc.bottom - SETTINGS_FOOTER_H + 10,
                                  112, 36, win, (HMENU)IDCANCEL,
                                  inst, nullptr);
    SendMessageW(g_settingsOk, WM_SETFONT, (WPARAM)f, TRUE);
    SendMessageW(g_settingsCancel, WM_SETFONT, (WPARAM)f, TRUE);
    SubclassSettingsChild(g_settingsOk);
    SubclassSettingsChild(g_settingsCancel);
    // Shrink to content when the work area allows; else panel scrolls.
    RECT wr{0, 0, 920, 64 + g_settingsContentH + SETTINGS_FOOTER_H};
    AdjustWindowRectEx(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                                WS_THICKFRAME, FALSE, 0);
    FitDialog(wr.right - wr.left, wr.bottom - wr.top, fx, fy, fw, fh);
    SetWindowPos(win, nullptr, fx, fy, fw, fh, SWP_NOZORDER);
    SettingsScrollInfo();
    EnableWindow(g_main, FALSE);
    ShowWindow(win, SW_SHOW);
    SetFocus(g_combo[0]);
}

// ---------- main window ----------
static HINSTANCE g_inst;
static DWORD g_padHeldUntil = 0;
static WORD g_padPrev = 0;
static void PollPad() {
    for (DWORD i = 0; i < 4; i++) {
        XINPUT_STATE st{};
        if (!pXInputGetState || pXInputGetState(i, &st) != ERROR_SUCCESS) continue;
        WORD b = st.Gamepad.wButtons;
        bool up = (b & XINPUT_GAMEPAD_DPAD_UP) || (b & XINPUT_GAMEPAD_DPAD_LEFT) ||
                  st.Gamepad.sThumbLY > 16000 || st.Gamepad.sThumbLX < -16000;
        bool down = (b & XINPUT_GAMEPAD_DPAD_DOWN) || (b & XINPUT_GAMEPAD_DPAD_RIGHT) ||
                    st.Gamepad.sThumbLY < -16000 || st.Gamepad.sThumbLX > 16000;
        DWORD now = GetTickCount();
        if ((up || down) && now >= g_padHeldUntil) {
            SetSel(g_sel + (down ? 1 : -1));
            g_padHeldUntil = now + 350;
        }
        WORD pressed = b & ~g_padPrev;
        if (pressed & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START)) Launch(g_sel);
        g_padPrev = b;
        break;
    }
}
static LRESULT CALLBACK MainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: Paint(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_TIMER: PollPad(); return 0;
    case WM_MOUSEWHEEL:
        SetSel(g_sel + (GET_WHEEL_DELTA_WPARAM(wp) < 0 ? 1 : -1));
        return 0;
    case WM_LBUTTONDOWN: {
        POINT pt{LOWORD(lp), HIWORD(lp)};
        FixScroll();
        for (int vi = 0; vi < LIST_VISIBLE && g_scroll + vi < GAME_COUNT; vi++) {
            RECT r = RowRect(vi);
            if (PtInRect(&r, pt)) SetSel(g_scroll + vi);
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        POINT pt{LOWORD(lp), HIWORD(lp)};
        FixScroll();
        for (int vi = 0; vi < LIST_VISIBLE && g_scroll + vi < GAME_COUNT; vi++) {
            RECT r = RowRect(vi);
            if (PtInRect(&r, pt)) { SetSel(g_scroll + vi); Launch(g_sel); }
        }
        return 0;
    }
    case WM_KEYDOWN:
        switch (wp) {
        case VK_LEFT: case VK_UP: SetSel(g_sel - 1); break;
        case VK_RIGHT: case VK_DOWN: SetSel(g_sel + 1); break;
        case '1': case '2': case '3': case '4': case '5':
        case '6': case '7': case '8': case '9':
            SetSel((int)(wp - '1')); break;
        case VK_PRIOR:
            SetSel(g_sel >= LIST_VISIBLE ? g_sel - LIST_VISIBLE : 0); break;
        case VK_NEXT:
            SetSel(g_sel + LIST_VISIBLE < GAME_COUNT ? g_sel + LIST_VISIBLE
                                                     : GAME_COUNT - 1);
            break;
        case VK_RETURN: Launch(g_sel); break;
        case VK_F1: ShowHelp(g_inst); break;
        case VK_F2: ShowSettings(g_inst); break;
        case VK_F3: // language zh-TW -> en -> ja (L alias removed)
            g_lang = (g_lang + 1) % 3;
            IniSet(L"UI", L"Language", LANG_CODES[g_lang]);
            InvalidateRect(hwnd, nullptr, TRUE); break;
        case VK_F5: // rescan after adding files/covers (menu only;
                    // in-game F5 snapshot is the engine's, unchanged)
            LoadCovers();
            InvalidateRect(hwnd, nullptr, TRUE); break;
        case VK_ESCAPE: DestroyWindow(hwnd); break;
        }
        return 0;
    case WM_DESTROY: SaveSelection(); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}


// DPI: Chang's 2026-12-15 screenshot proved the bug -- RetroDOS
// (SDL, DPI-aware) drew its 1280x800 menu 1:1 (row pitch 60px on
// screen) while the DPI-unaware Win32 menus were bitmap-scaled by
// Windows at 125% (X68K row pitch 75px, brand glyph 32px vs DOS
// 24px). Declare per-monitor DPI awareness before any window
// exists so client coordinates are physical pixels, exactly like
// RetroDOS, on any display scaling. Dynamic lookup keeps old
// Windows safe.
static void DpiAware() {
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (!u) return;
    typedef BOOL (WINAPI *SetCtxFn)(HANDLE);
    SetCtxFn setCtx = (SetCtxFn)GetProcAddress(
        u, "SetProcessDpiAwarenessContext");
    // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (HANDLE)-4
    if (setCtx && setCtx((HANDLE)(INT_PTR)-4)) return;
    typedef BOOL (WINAPI *SetAwareFn)(void);
    SetAwareFn setAware = (SetAwareFn)GetProcAddress(u, "SetProcessDPIAware");
    if (setAware) setAware();
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int show) {
    DpiAware(); // physical pixels like RetroDOS; see above
    g_inst = inst;
    for (const wchar_t* dll : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
        if (HMODULE h = LoadLibraryW(dll)) {
            pXInputGetState = (XInputGetStateFn)GetProcAddress(h, "XInputGetState");
            if (pXInputGetState) break;
        }
    }
    g_base = BaseDir();
    g_ini = g_base + L"\\RetroPC98.ini";
    std::wstring lang = IniGet(L"UI", L"Language", L"zh-TW");
    g_lang = lang == L"en" ? LANG_EN : lang == L"ja" ? LANG_JA : LANG_ZH;
    LoadSelection();
    GdiplusStartupInput gsi;
    GdiplusStartup(&g_gdiplus, &gsi, nullptr);
    /* No-UI second version: RetroPC98.exe <GAME subdir name>
       e.g. RetroPC98.exe KOUKAI2 / TMIX / RUSTY (case-insensitive).
       Launches GAME\<name> entry directly, no menu, no confirm. */
    if (__argc > 1 && __wargv[1][0]) {
        for (int i = 0; i < GAME_COUNT; i++)
            if (_wcsicmp(GAMES[i].code, __wargv[1]) == 0) {
                Launch(i, true);
                GdiplusShutdown(g_gdiplus);
                return 0;
            }
        MessageBoxW(nullptr, __wargv[1],
                    L"RetroPC98: GAME subdir not found", MB_ICONWARNING);
        GdiplusShutdown(g_gdiplus);
        return 1;
    }
    LoadCovers();
    WNDCLASSW wc{};
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(COL_BG);
    wc.lpszClassName = L"RetroPC98";
    RegisterClassW(&wc);
    RECT wr{0, 0, 1280, 800}; // client size, RetroDOS v1.65
    AdjustWindowRect(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                              WS_MINIMIZEBOX, FALSE);
    g_main = CreateWindowExW(0, wc.lpszClassName,
                             L"RetroPC98 — rusty-bin fork",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                                 WS_MINIMIZEBOX,
                             CW_USEDEFAULT, CW_USEDEFAULT, wr.right - wr.left,
                             wr.bottom - wr.top, nullptr, nullptr, inst, nullptr);
    SetTimer(g_main, 1, 50, nullptr);
    ShowWindow(g_main, show);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    for (auto* p : g_cover) delete p;
    GdiplusShutdown(g_gdiplus);
    return 0;
}
