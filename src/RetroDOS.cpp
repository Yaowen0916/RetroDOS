// RetroDOS v1.67 -- unified recompilation launcher (ScummVM-style).
// v1.67: X68000 Bubble Bobble recomp engine integrated as BUBBLE
// (engines/bubble.exe, player's own Bubble_Bobble.HDF in
// GAME/BUBBLE/; launched with that folder as cwd because the
// engine opens the HDF by name; FM default, MIDI only via its
// own Ctrl+Tab shell VIDEO/SOUND/CONTROL, no DISK page).
// v1.66: trilingual shell/menu (F3 zh-TW/en/ja).
// UX P0+P1 2026-12-15: menu remembers last selection + scroll page
// (RetroDOS.ini [RetroDOS] LastGame/LastIndex/LastPage; returning
// from a game stays in place, reopening restores it); status badge
// text (playable / missing files / paused / not ready) beside the
// status dot, missing-files detail gives the next step (put your
// own files in GAME\<CODE>\, press F5 to rescan -- F5 implemented
// in the menu, in-game F11 filter untouched); list sub-line is
// player language (year / company / music route / has-save, path
// demoted to a small line in the right detail); right detail is
// three lines under a smaller cover; F2 rows grouped
// sound/display/controls/other with a dot on changed-from-default
// rows.  Info ini now also reads the GameDB template keys
// (TitleZh/Publisher/Developer/DescZh) so company/desc show up.
// MIDI In 2026-12-15: F2 MidiInDevice row (None default + WinMM
// midiInGetNumDevs list) under the MIDI output row; ini
// MidiInDevice=, env RETRODOS_MIDI_IN_DEVICE to engines, which
// route the keyboard/input into the guest MPU-401 UART receive
// FIFO (status 331h bit7 + IRQ2).  None = device never opened.
// CRT filter params 2026-12-15 (unreleased, merge pending): F2 rows
// under the filter row -- scanline strength / curvature (0-100,
// step 10) and phosphor mask / glow / vignette toggles, reference-style
// defaults 60% / 30% / on / on / on.  Per-game ini keys CrtScan /
// CrtCurve / CrtMask / CrtGlow / CrtVignette; passed to engines as
// RETRO_CRT_SCAN / RETRO_CRT_CURVE / RETRO_CRT_MASK / RETRO_CRT_GLOW /
// RETRO_CRT_VIGNETTE (always, so F11-switching to CRT in-game picks
// them up; engines apply them in filters.c).
// UI beautify 2026-12-15 (unreleased, merge pending): unified dark
// theme shared across the Retro frontends (palette + panel/border/
// accent-bar helpers below), left list / right cover, Chinese title
// primary (code/year demoted to the sub-line), larger fonts
// (list 28px, 10 per page -- matches the F1 text), F1/F2 restyled
// to the same theme.  No behaviour/settings/env changes.
// v1.61: DOS/V L1 font server (INT 15h AX=5000h magic far call +
// INT 10h AX=1800h, mode 72h/country 0051h/lead-byte/cp932) in all
// non-paused engines, F2 per-game switch default OFF, cheats
// disabled while on.  Font is user-supplied FONT.DAT/JIS.FNT in
// the game folder or RetroDOS root -- never bundled (dosv/).
// Experience layer reworked 2026-12-13 borrowing *concepts* from
// SDLPAL (sdlpal/sdlpal, GPL-3.0; thanks to Wei Mingzhi and the
// SDLPAL team): one-page F2 settings (music source / OPL voicing /
// MIDI device / filter / semantic pad / cheat / mouse), music
// backend fallback, signature-based resource detection with greyed
// hints, semantic input, separated+validated saves.  No SDLPAL
// code was copied (GPL discipline); concepts and field layout only.
// One user-facing executable: detects known game directories, shows a
// menu (left list / right cover+info), F1 help, F2 per-game settings
// (sound / MIDI device / filter / pad / cheat / original SETUP),
// and direct launch via `RetroDOS -Rich2`.  Game engines live in
// engines\<game>.exe (native recompilations, user-supplied game files,
// no assets bundled).  Settings persist in RetroDOS.ini and are passed
// to engines via <CODE>_FILTER / <CODE>_GOD / RETRODOS_MIDI_DEVICE env.
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#ifdef _WIN32
#include <windows.h>
#include <gdiplus.h>
#include <mmsystem.h>
#else
#include <unistd.h>
#include <sys/stat.h>
#include <limits.h>
#include <sys/wait.h>
#include <dirent.h>
#endif
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

static std::string g_root; // exe directory, trailing slash

#ifdef _WIN32
// All source strings are UTF-8; MessageBoxA would reinterpret them
// as the ANSI codepage (Big5 on Chang's Windows) and show mojibake
// (2026-12-13 DIF2 error dialog).  Convert to UTF-16 and use
// MessageBoxW so Chinese error text is readable.
static void msgBoxUtf8(const char *text) {
    int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    std::vector<wchar_t> w(n > 0 ? n : 1);
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, text, -1, w.data(), n);
    MessageBoxW(NULL, w.data(), L"RetroDOS", MB_OK | MB_ICONERROR);
}
#endif

struct Game {
    const char *code;      // RICH2
    const char *zh;        // 中文名稱
    const char *year;
    const char *detect;    // SS.EXE
    const char *engine;    // engines/rich2.exe
    const char *program;   // guest entry program
    bool found = false;
    bool dirOnly = false;  // dir exists w/ files but detect exe missing
    bool mixedAngel = false; // ANGEL dir also holds ANGEL2 files (GO.EXE
                           // same name both games; mixed extract makes
                           // U.EXE chain into Angel 2 -- Chang 2026-12-13)
    bool peShadow = false; // detect exe present but is a Windows PE
                           // (our engine copied over the DOS game file,
                           // e.g. engines\swd2.exe -> GAME\SWD2\SWD2.EXE)
    std::string dir;       // resolved game dir (relative to root)
    bool engineFound = false; // engines/<engine> present (rescan/F5)
    bool hasSave = false;     // saves/<CODE>/ holds a save file
    // Info
    std::string title, infoYear, company, desc;
    bool hasInfo = false;
    // Settings
    int sound = 0;         // legacy mirror of music (0 OPL 1 SB 2 MIDI)
    int music = 0;         // 0 auto 1 OPL/RIX 2 MIDI 3 SB (SDLPAL-style source)
    int opl = 0;           // 0 default voicing 1 smooth (oversample request)
    long long detectSize = -1; bool mzOk = false; // signature check
    std::string midi;      // device name substring, "" = default
    std::string midiIn = "None"; // MIDI In device substring, "None" = off (default)
    int filter = 0;        // 0..5
    // CRT filter params (F2 rows under filter; reference-style defaults,
    // applied by engines when the CRT filter is selected).
    int crtScan = 60;      // scanline strength 0..100, step 10
    int crtCurve = 30;     // curvature 0..100, step 10
    int crtMask = 1;       // phosphor mask on/off
    int crtGlow = 1;       // glow on/off
    int crtVignette = 1;   // vignette on/off
    int pad = 1, cheat = 1;
    int mouse = -1;        // -1 = per-game default (see initMouseDefaults)
    int dosv = 0;          // DOS/V L1 font server (v1.61): default OFF, on = cheats disabled
    int bezel = 1;         // fullscreen side bezels: 0 off 1 solid coffee 2 user art (PAL pilot)
    int palEngine = 1;
    int palMidiMode = 0; // PAL SDLPAL: 0 GS (original) 1 GM 2 MT-32 experimental     // PAL only: 1 SDLPAL fork (engines/sdlpal.exe), 0 old pal1.exe recomp
};
static int g_lang = 0; // 0 zh-TW, 1 English, 2 Japanese (F3 cycles, RetroDOS.ini [RetroDOS] Language=zh-TW/en/ja)
// Last menu selection (UX P0): code is the robust key, index/page
// are the scroll-position fallback when that game is not shown.
static std::string g_lastGame;
static int g_lastIndex = 0, g_lastPage = 0;
static const char *T(const char *zh, const char *en, const char *ja = nullptr) {
    return g_lang == 1 ? en : g_lang == 2 ? (ja ? ja : en) : zh;
}
static std::vector<Game> g_games = {
    {"RICH2",   "大富翁2",            "1993", "SS.EXE",     "rich2.exe", "SS.EXE"},
    {"SWDA",    "軒轅劍外傳 楓之舞",  "1995", "SWDA.EXE",   "swda.exe", "SWDA.EXE"},
    {"SWD2",    "軒轅劍貳",           "1994", "SWD2.EXE",   "swd2.exe", "SWD2.EXE"},
    {"YMD",     "妖魔道",             "1994", "GO.EXE",     "ymd.exe", "GO.EXE"},
    {"PEVIL",   "魔道子",             "1993", "PLAY.EXE",   "pevil.exe", "PLAY.EXE"},
    {"EVILAND", "邪神大地",           "—   ", "PLAY.EXE",   "eviland.exe", "PLAY.EXE"},
    {"DOR",     "失落的封印",         "1993", "MEO.EXE",    "dor.exe", "MEO.EXE"},
    {"DFORCE",  "光明戰史",           "1994", "DFORCE.EXE", "dforce.exe", "DFORCE.EXE"},
    {"MG1",     "魔神戰記1",          "1992", "MG1.EXE",    "mg1.exe", "MG1.EXE"},
    {"MG2",     "魔神戰記2",          "1996", "MG2.EXE",    "mg2.exe", "MG2.EXE"},
    {"DIF",     "雷射坦克",           "1991", "TANK1.EXE",  "dif.exe", "TANK1.EXE"},
    {"AIR",     "爆笑出擊",           "1992", "AIR.EXE",    "air.exe", "AIR.EXE"},
    {"DIF2",    "幻象雷電",           "1993", "DIF-2.EXE",  "dif2.exe", "DIF-2.EXE"},
    {"PM2",     "美少女夢工場2",      "1994", "PM2.EXE",    "pms.exe",  "PM2.EXE"},
    {"PM",      "美少女夢工場",       "1991", "AUTOEXEC.EXE","pms.exe", "AUTOEXEC.EXE"},
    {"ANGEL",   "天使帝國",           "1993", "U.EXE",      "angel.exe", "U.EXE"},
    // ANGEL2 intact 2026-12-14: 9 SWF verified non-zero, opening
    // plays headless. Detect AG2.JS3, never generic GO.EXE.
    {"ANGEL2",  "天使帝國2",          "—   ", "AG2.JS3",    "angel2.exe", "GO.EXE"},
    {"BATTLEEU","坦克大決戰",         "1993", "EURMAP.GDV", "battleeu.exe","TANK.BAT"}, // europe.zip layout too (TITLE/TANK); EURMAP.GDV in both
    {"FD",      "炎龍騎士團",         "1994", "FD.EXE",     "fd1.exe",    "FD.EXE"},
    {"FD2",     "炎龍騎士團2",        "—   ", "FD2.EXE",    "fd2.exe",    "FD2.EXE"},
    {"PAL",     "仙劍奇俠傳",         "1995", "PAL.EXE",    "pal1.exe",   "PAL.EXE"},
    {"MAGIC",   "魔法世紀",           "1993", "MAG1.EXE",   "magic1.exe", "MAG1.EXE"},
    {"MAGIC2",  "魔法世紀2",          "1994", "MG2.EXE",    "magic2.exe", "MG2.EXE"},
    {"UK",      "聊齋誌異之幽谷傳奇",  "1993", "UK.EXE",     "uk.exe",     "UK.EXE"},
    {"4R3",     "四川省3 天府之國",    "1993", "4R3.SL",     "s4r3.exe",   "4R3.SL"},
    {"DKS",     "魔武王",             "1994", "DKS.EXE",    "dks.exe",    "DKS.EXE"},
    {"RS2",     "RS-2",               "1990", "S.EXE",      "rs2.exe",    "S.EXE"},
    {"SNOW",    "魔法公主大冒險",      "1995", "SNOW.EXE",   "snow.exe",   "SNOW.EXE"},
    {"DAWNRAID","拂曉攻擊",           "1990", "DR.EXE",     "dawn.exe",   "DR.EXE"},
    // SANGO2 (Panda 1995): detect original EXE; engine runs the
    // user's SANGO2.COM loader when present, else the EXE itself
    // (manual password).  Music via F2 -> CFG[50] synthesis.
    {"SANGO2",  "三國志武將爭霸2",    "1995", "SANGO2.EXE", "sango2.exe", "SANGO2.COM"},
    // Intake 2026-12-15: KOEI three reach MAIN original password
    // prompt headless (manual password, not bypassed); ETIN in-game.
    {"KOUKAI",  "大航海時代",         "—   ", "ALLHAN.16P", "koukai.exe", "KOEI.COM"},
    {"KOUKAI2", "大航海時代2",        "1994", "Koukai2.dat","koukai.exe", "Koukai2.com"}, // DOS CHT, same engine; FM only, password gate
    {"SAN3",    "三國志3",            "1994", "HEXIKKI.DAT","san3.exe",   "KOEI.COM"},
    {"SAN4PK",  "三國志4威力加強版",  "—   ", "PKSAN4.VER", "san4pk.exe", "SAN4.COM"},
    {"ETIN",    "倚天屠龍記",         "1994", "ETIN.EXE",   "etin.exe",   "ETIN.EXE"},
    // X68000 recomp (not DOS, not emulator): detect player HDF.
    {"BUBBLE",  "泡泡龍 X68000",      "—   ", "Bubble_Bobble.HDF", "bubble.exe", "Bubble_Bobble.HDF"},
};
static const char *FILTERS[] = {"Original","xBRZ","hqx","Super Eagle","CRT","ScaleFX"};
static const char *SOUNDS[] = {"OPL (FM)","Sound Blaster","MIDI"};
static const char *musicName(int i) {
    switch (i) {
    case 1: return "OPL FM (RIX)";
    case 2: return T("MIDI 外接音源", "External MIDI", "外部MIDI音源");
    case 3: return "Sound Blaster";
    default: return T("自動（依遊戲，缺裝置自動降級）",
                      "Auto (per game, falls back if no device)",
                      "自動（ゲーム別、機器がなければ自動で切替）");
    }
}
static const char *oplName(int i) {
    return i ? T("柔和（oversampling，引擎支援時）",
                 "Soft (oversampling, where supported)",
                 "ソフト（オーバーサンプリング、対応エンジンのみ）")
             : T("預設音色", "Default voicing", "標準音色");
}

static bool fileExists(const std::string &p) {
    FILE *f = fopen(p.c_str(), "rb");
    if (f) { fclose(f); return true; }
    return false;
}
// Windows PE check (MZ + e_lfanew -> "PE\0\0").  Several engines share
// the game program's name case-insensitively (engines\swd2.exe vs
// GAME\SWD2\SWD2.EXE, also SWDA/AIR/MG1/MG2): extracting an update
// package into the game folder overwrites the DOS program with our
// engine, whose 56-byte DOS stub then "boots" and exits (Chang
// 2026-12-13 SWD2/SWDA logs: image 56 bytes relocs 0).  A PE file is
// never a valid DOS game program, so detection skips it and keeps
// searching for the real one.
static bool isPEFile(const std::string &p) {
    FILE *f = fopen(p.c_str(), "rb");
    if (!f) return false;
    unsigned char hdr[64];
    size_t r = fread(hdr, 1, sizeof hdr, f);
    bool pe = false;
    if (r == sizeof hdr && hdr[0] == 'M' && hdr[1] == 'Z') {
        long off = (long)(hdr[0x3C] | (hdr[0x3D] << 8) |
                          (hdr[0x3E] << 16) | ((unsigned)hdr[0x3F] << 24));
        char sig[4] = {0, 0, 0, 0};
        if (off > 0 && off < 16 * 1024 * 1024 && fseek(f, off, SEEK_SET) == 0 &&
            fread(sig, 1, 4, f) == 4)
            pe = sig[0] == 'P' && sig[1] == 'E' && sig[2] == 0 && sig[3] == 0;
    }
    fclose(f);
    return pe;
}
static std::string readFile(const std::string &p) {
    FILE *f = fopen(p.c_str(), "rb");
    if (!f) return "";
    std::string s; char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f); return s;
}
static std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
static bool ieq(const std::string &a, const char *b) {
    size_t n = strlen(b);
    if (a.size() != n) return false;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    return true;
}
// F2 mouse redefinition (v1.59, Chang 2026-12-14): native-mouse
// games get INT 33h position/buttons only, enhancement (relative
// direction taps + button-key emulation + wheel taps) disabled;
// non-native games get the relative-motion enhancement.  Returns
// 1 native, 0 enhance, -1 no mouse path / paused-unsynced.
static int mouseClass(const char *code) {
    static const char *native[] = {"RICH2","DOR","FD","PAL","MAGIC","MAGIC2","4R3","DKS","ANGEL","ANGEL2","SAN3","SAN4PK","ETIN","BATTLEEU","KOUKAI","KOUKAI2"}; // SAN3/SAN4PK/ETIN/BATTLEEU native INT33 measured; KOUKAI presumed native (same KOEI shell), unverified; // ANGEL2 native INT33 (guest sets range; prep, unverified - data damaged)
    static const char *enhance[] = {"SWDA","SWD2","YMD","MG1","MG2","DIF","AIR","DIF2","UK","RS2","SNOW","DAWNRAID"};
    for (auto c : native) if (ieq(code, c)) return 1;
    for (auto c : enhance) if (ieq(code, c)) return 0;
    return -1;
}
// Menu search (2026-12-13): substring match, ASCII case-insensitive so
// "swd" finds SWD2/SWDA; UTF-8 bytes compare as-is so Chinese queries
// (軒轅) match the Chinese title.  Empty needle matches everything.
static bool containsCI(const std::string &hay, const std::string &needle) {
    if (needle.empty()) return true;
    if (needle.size() > hay.size()) return false;
    for (size_t i = 0; i + needle.size() <= hay.size(); i++) {
        size_t j = 0;
        while (j < needle.size() &&
               tolower((unsigned char)hay[i + j]) == tolower((unsigned char)needle[j]))
            j++;
        if (j == needle.size()) return true;
    }
    return false;
}
// Drop the last UTF-8 codepoint (Backspace in the search box must not
// leave half a Chinese character behind).
static void popUtf8(std::string &s) {
    if (s.empty()) return;
    size_t n = s.size() - 1;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    s.resize(n);
}

// ---------- status badge + player-language sub-line (UX P0+P1) ----------
// Paused set mirrors the F1 support list (paused, not deleted);
// FD2 was abandoned (DOS/4GW) and its engine does not ship, so it
// is honestly "not ready" even when media is present.
static bool pausedGame(const char *code) {
    const char *paused[] = {"EVILAND", "DFORCE", "PM", "PM2"};
    for (auto c : paused) if (ieq(code, c)) return true;
    return false;
}
enum GameStatus { GS_PLAYABLE, GS_MISSING, GS_PAUSED, GS_NOTREADY };
static GameStatus gameStatus(const Game &g) {
    if (pausedGame(g.code)) return GS_PAUSED;
    if (ieq(g.code, "FD2")) return GS_NOTREADY;
    if (g.mixedAngel || g.peShadow) return GS_NOTREADY;
    if (!g.found) return GS_MISSING;
    if (!g.engineFound) return GS_NOTREADY;
    return GS_PLAYABLE;
}
static const char *statusLabel(GameStatus st) {
    switch (st) {
    case GS_PLAYABLE: return T("可玩", "Playable", "プレイ可");
    case GS_MISSING:  return T("缺媒體", "Missing files", "ファイルなし");
    case GS_PAUSED:   return T("暫停", "Paused", "一時停止");
    default:          return T("未就緒", "Not ready", "未対応");
    }
}
// Music route in player language, from the current F2 setting
// (honest: "auto" does not claim a route the game may not have).
static const char *musicLabel(const Game &g) {
    switch (g.music) {
    case 2: return T("MIDI 外接", "External MIDI", "外部MIDI");
    case 1: return "FM";
    case 3: return "Sound Blaster";
    default: return T("音樂自動", "Music auto", "音楽自動");
    }
}
// List second line: year / company / music route / has-save.
// The engineering path moved to the right detail small line.
static std::string playerSubLine(const Game &g) {
    std::string out;
    auto add = [&](const std::string &part) {
        if (part.empty()) return;
        if (!out.empty()) out += " · ";
        out += part;
    };
    std::string yr = !g.infoYear.empty() ? g.infoYear : std::string(g.year);
    if (yr.find_first_not_of(" —") != std::string::npos) add(trim(yr));
    std::string comp = g.company;
    size_t paren = comp.find("（");
    if (paren != std::string::npos) comp = comp.substr(0, paren);
    paren = comp.find('(');
    if (paren != std::string::npos) comp = comp.substr(0, paren);
    add(trim(comp));
    add(musicLabel(g));
    if (g.hasSave) add(T("有存檔", "Has save", "セーブあり"));
    return out.empty() ? std::string(g.code) : out;
}

// Mouse defaults (2026-12-13, Chang, formal GitHub release):
// ALL games default mouse ON in F2; F2 can turn it off per game
// and the choice persists as Mouse= in RetroDOS.ini.  One-time
// migration: ini files from the mouse-off era carry Mouse=0
// defaults (MouseDefaults=v2) the user may never have chosen,
// so loadSettings ignores Mouse unless the ini carries the
// MouseDefaults=v3 marker saveSettings now writes; after that
// F2 choices persist.
static void initMouseDefaults() {
    for (auto &g : g_games)
        if (g.mouse < 0)
            g.mouse = (ieq(g.code, "ANGEL") || ieq(g.code, "ANGEL2")) ? 0 : 1;
}

// ---------- settings / info ini ----------
// CRT percent values (scan/curve) live on a 0..100 grid, step 10;
// clamp and snap hand-edited ini values onto that grid.
static int clampCrtPercent(int v) {
    v = std::min(100, std::max(0, v));
    return ((v + 5) / 10) * 10;
}
static void loadSettings() {
    std::string cur;
    std::string text = readFile(g_root + "RetroDOS.ini");
    bool mouseV3 = text.find("MouseDefaults=v3") != std::string::npos;
    bool mouseV4 = text.find("MouseDefaults=v4") != std::string::npos;
    bool mouseV5 = text.find("MouseDefaults=v5") != std::string::npos;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        std::string line = trim(text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos));
        pos = eol == std::string::npos ? text.size() : eol + 1;
        if (line.size() > 2 && line[0] == '[') { cur = line.substr(1, line.find(']') - 1); continue; }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        if (ieq(cur, "RetroDOS") && k == "Language") g_lang = (v == "ja" || v == "2") ? 2 : (v == "en" || v == "1") ? 1 : 0;
        else if (ieq(cur, "RetroDOS") && k == "LastGame") g_lastGame = v;
        else if (ieq(cur, "RetroDOS") && k == "LastIndex") g_lastIndex = std::max(0, atoi(v.c_str()));
        else if (ieq(cur, "RetroDOS") && k == "LastPage") g_lastPage = std::max(0, atoi(v.c_str()));
        for (auto &g : g_games) if (ieq(cur, g.code)) {
            if (k == "Sound") { g.sound = atoi(v.c_str());
                g.music = g.sound == 2 ? 2 : g.sound == 1 ? 3 : 0; }
            else if (k == "Music") g.music = std::min(3, std::max(0, atoi(v.c_str())));
            else if (k == "OplCore") g.opl = atoi(v.c_str()) ? 1 : 0;
            else if (k == "MidiDevice") g.midi = v;
            else if (k == "MidiInDevice") g.midiIn = v.empty() ? "None" : v;
            else if (k == "Filter") g.filter = std::min(5, std::max(0, atoi(v.c_str())));
            else if (k == "CrtScan") g.crtScan = clampCrtPercent(atoi(v.c_str()));
            else if (k == "CrtCurve") g.crtCurve = clampCrtPercent(atoi(v.c_str()));
            else if (k == "CrtMask") g.crtMask = atoi(v.c_str()) ? 1 : 0;
            else if (k == "CrtGlow") g.crtGlow = atoi(v.c_str()) ? 1 : 0;
            else if (k == "CrtVignette") g.crtVignette = atoi(v.c_str()) ? 1 : 0;
            else if (k == "Pad") g.pad = atoi(v.c_str());
            else if (k == "Cheat") g.cheat = atoi(v.c_str());
            else if (k == "Mouse") { if (mouseV3) g.mouse = atoi(v.c_str()) ? 1 : 0; if (!mouseV5 && (ieq(g.code,"ANGEL") || ieq(g.code,"ANGEL2"))) g.mouse = 0; /* keyboard first, K toggles mouse */ }
            else if (k == "Dosv") g.dosv = atoi(v.c_str()) ? 1 : 0;
            else if (k == "Bezel") g.bezel = std::min(2, std::max(0, atoi(v.c_str())));
            else if (k == "PalEngine") g.palEngine = atoi(v.c_str()) ? 1 : 0;
            else if (k == "PalMidiMode") g.palMidiMode = std::min(2, std::max(0, atoi(v.c_str())));
        }
    }
}
static void saveSettings() {
    FILE *f = fopen((g_root + "RetroDOS.ini").c_str(), "wb");
    if (!f) return;
    fprintf(f, "; RetroDOS per-game settings (F2 in menu)\r\n; MouseDefaults=v5 (ANGEL/ANGEL2 keyboard first, K toggles mouse, F2 to start in mouse)\r\n[RetroDOS]\r\nLanguage=%s\r\nLastGame=%s\r\nLastIndex=%d\r\nLastPage=%d\r\n\r\n",
            g_lang == 2 ? "ja" : g_lang == 1 ? "en" : "zh-TW", g_lastGame.c_str(), g_lastIndex, g_lastPage);
    for (auto &g : g_games)
        fprintf(f, "[%s]\r\nMusic=%d\r\nSound=%d\r\nOplCore=%d\r\nMidiDevice=%s\r\nMidiInDevice=%s\r\nFilter=%d\r\nCrtScan=%d\r\nCrtCurve=%d\r\nCrtMask=%d\r\nCrtGlow=%d\r\nCrtVignette=%d\r\nPad=%d\r\nCheat=%d\r\nMouse=%d\r\nBezel=%d\r\nDosv=%d\r\nPalEngine=%d\r\nPalMidiMode=%d\r\n\r\n",
                g.code, g.music, g.sound, g.opl, g.midi.c_str(), g.midiIn.c_str(), g.filter,
                g.crtScan, g.crtCurve, g.crtMask, g.crtGlow, g.crtVignette,
                g.pad, g.cheat, g.mouse, g.bezel, g.dosv, g.palEngine, g.palMidiMode);
    fclose(f);
}
static void loadInfo(Game &g) {
    // Reset first: F5 rescan re-reads Info, and the legacy
    // Description continuation below appends lines.
    g.title.clear(); g.infoYear.clear(); g.company.clear();
    g.desc.clear(); g.hasInfo = false;
    std::string text = readFile(g_root + "Info/" + g.code + ".ini");
    if (text.empty()) return;
    g.hasInfo = true;
    size_t pos = 0; bool inDesc = false;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        std::string line = text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        pos = eol == std::string::npos ? text.size() : eol + 1;
        size_t eq = line.find('=');
        std::string k = eq == std::string::npos ? "" : trim(line.substr(0, eq));
        // Both key sets: legacy Title/Company/Description and the
        // GameDB Info template TitleZh/Publisher/Developer/DescZh
        // (Publisher wins over Developer for the company slot).
        if (k == "Title" || k == "TitleZh") { g.title = trim(line.substr(eq + 1)); inDesc = false; }
        else if (k == "Year") { g.infoYear = trim(line.substr(eq + 1)); inDesc = false; }
        else if (k == "Company" || k == "Publisher") { g.company = trim(line.substr(eq + 1)); inDesc = false; }
        else if (k == "Developer") { if (g.company.empty()) g.company = trim(line.substr(eq + 1)); inDesc = false; }
        else if (k == "DescZh") { g.desc = trim(line.substr(eq + 1)); inDesc = false; }
        else if (k == "Description") { g.desc = trim(line.substr(eq + 1)); inDesc = true; }
        else if (inDesc && !trim(line).empty() && line[0] != '[') g.desc += "\n" + trim(line);
    }
}
// Directory helpers for detection fallbacks (2026-12-13, AIR report:
// "目錄存在" but game absent from menu).  A game dir that exists and
// holds files yet lacks the detect exe now shows as a greyed hint
// entry instead of vanishing silently; one extra nesting level
// (GAME/AIR/AIR/AIR.EXE, GAME/AIR/<anything>/AIR.EXE) is detected.
static bool dirExists(const std::string &p) {
#ifdef _WIN32
    DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
}
static std::vector<std::string> listEntries(const std::string &p) {
    std::vector<std::string> out;
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((p + "/*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, ".."))
            out.push_back(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(p.c_str());
    if (!d) return out;
    while (dirent *e = readdir(d))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            out.push_back(e->d_name);
    closedir(d);
#endif
    return out;
}
// Recursive detect-exe search (2026-12-13, AIR search report:
// GAME\\AIR existed yet searching "air" showed 0 games).  The
// detect file is matched case-insensitively by directory entry
// name (not just fopen, so air.exe / Air.Exe count everywhere),
// and searched up to 4 levels under GAME/<CODE>/ or <CODE>/, so
// GAME/AIR/PLAN4/AIR/AIR.EXE and similar unzip layouts are found.
// For code-specific detect names (AIR.EXE, MG1.EXE, ...) one scan
// of the whole GAME/ tree also catches GAME/<any folder>/AIR.EXE
// (e.g. a Chinese-named folder).  Generic names (PLAY.EXE, GO.EXE,
// SS.EXE, MEO.EXE) are excluded from that scan: other games carry
// same-named internal modules (AIR itself contains GO.EXE/SS.EXE),
// which would false-positive.  The engines/ tree is never scanned
// (engines/air.exe is our engine, not the game).
static bool findDetectRecursive(const std::string &rel, const char *detect,
                                const char *code, int depth,
                                std::string &outDir) {
    std::vector<std::string> entries = listEntries(g_root + rel);
    for (auto &e : entries)
        if (ieq(e, detect) && !dirExists(g_root + rel + "/" + e) &&
            !isPEFile(g_root + rel + "/" + e)) {
            outDir = rel; return true;
        }
    if (depth <= 0) return false;
    // Prefer a subfolder named after the code (GAME/AIR/AIR/...).
    std::stable_sort(entries.begin(), entries.end(),
                     [&](const std::string &a, const std::string &b) {
                         return ieq(a, code) && !ieq(b, code);
                     });
    for (auto &e : entries) {
        // MG2 (魔神戰記2) and MAGIC2 (魔法世紀2) both launch via
        // MG2.EXE; never cross-detect each other's folder.
        if ((ieq(code, "MG2") && ieq(e, "MAGIC2")) ||
            (ieq(code, "MAGIC2") && ieq(e, "MG2"))) continue;
        std::string sub = rel + "/" + e;
        if (dirExists(g_root + sub) &&
            findDetectRecursive(sub, detect, code, depth - 1, outDir))
            return true;
    }
    return false;
}
static bool codeSpecificDetect(const char *code) {
    const char *ok[] = {"AIR", "SWDA", "SWD2", "DFORCE",
                        "MG1", "MG2", "DIF", "DIF2", "PM2", "FD2"};
    for (auto c : ok) if (ieq(code, c)) return true;
    return false;
}
// Has-save for the player sub-line: any file under saves/<CODE>/
// other than the launch writability probe.
static void refreshSaveState(Game &g) {
    g.hasSave = false;
    for (auto &e : listEntries(g_root + "saves/" + g.code))
        if (!ieq(e, ".retrodos-check") &&
            !dirExists(g_root + "saves/" + g.code + "/" + e))
            g.hasSave = true;
}
static void detectGames() {
    for (auto &g : g_games) {
        // Reset detection state so F5 rescan is a true re-detect
        // (settings are untouched).  SWD2 program may have been
        // switched to the RPG.EXE fallback on a previous scan.
        g.found = false; g.dirOnly = false; g.peShadow = false;
        g.mixedAngel = false; g.detectSize = -1; g.mzOk = false;
        g.dir.clear();
        if (ieq(g.code, "SWD2")) g.program = "SWD2.EXE";
        g.engineFound = fileExists(g_root + "engines/" + g.engine);
        refreshSaveState(g);
        // Primary layout: GAME/<CODE>/ (root stays clean).  Legacy
        // root-level <CODE>/ still detected for migration.  Both are
        // searched recursively (extra unzip nesting is common).
        std::string tops[] = {std::string("GAME/") + g.code, g.code};
        for (auto &top : tops) {
            std::string dir;
            if (dirExists(g_root + top) &&
                findDetectRecursive(top, g.detect, g.code, 4, dir)) {
                g.found = true; g.dir = dir; break;
            }
        }
        if (!g.found && ieq(g.code, "SWD2")) {
            for (auto &top : tops) {
                std::string dir;
                if (dirExists(g_root + top) &&
                    findDetectRecursive(top, "RPG.EXE", g.code, 4, dir)) {
                    // Launcher stub missing (or overwritten by the PE
                    // engine, skipped above) but game present: SWD2.EXE
                    // only EXECs RPG.EXE, so launch it directly.
                    // SWDA has no such fallback: SWDA.EXE is the XMS
                    // loader that installs INT 61h for RPG/FIG; direct
                    // RPG.EXE dies on INT 61h, so SWDA must restore
                    // the original DOS SWDA.EXE (peShadow hint below).
                    g.found = true; g.dir = dir; g.program = "RPG.EXE";
                    break;
                }
            }
        }
        if (!g.found) {
            // Detect exe exists but is a Windows PE: our engine was
            // copied/extracted over the DOS game program.  Flag it so
            // the menu explains instead of a bare "not detected".
            for (auto &top : tops) {
                if (!dirExists(g_root + top)) continue;
                for (auto &e : listEntries(g_root + top))
                    if (ieq(e, g.detect) &&
                        isPEFile(g_root + top + "/" + e)) {
                        g.peShadow = true; g.dir = top; break;
                    }
                if (g.peShadow) break;
            }
        }
        if (!g.found && ieq(g.code, "PM")) {
            // PM1 detect AUTOEXEC.EXE is too generic for a whole-tree
            // scan; PM.BAT is its unique launcher (PMs zip extracted
            // as GAME\\PMs\\PM\\... is found this way).
            std::string dir;
            if (dirExists(g_root + "GAME") &&
                findDetectRecursive("GAME", "PM.BAT", g.code, 3, dir) &&
                fileExists(g_root + dir + "/AUTOEXEC.EXE")) {
                g.found = true; g.dir = dir;
            }
        }
        if (!g.found && codeSpecificDetect(g.code)) {
            // Whole GAME/ tree (any folder name), depth 3:
            // GAME/<folder>/AIR.EXE, GAME/PLAN4/AIR/AIR.EXE, ...
            std::string dir;
            if (dirExists(g_root + "GAME") &&
                findDetectRecursive("GAME", g.detect, g.code, 3, dir)) {
                g.found = true; g.dir = dir;
            }
        }
        if (!g.found) {
            // Dir present with real files but no detect exe: show a
            // greyed hint entry.  The package placeholder alone
            // (PUT-GAME-FILES-HERE.txt) does not count as dirOnly,
            // but search still surfaces the game (see refilter).
            for (auto &top : tops) {
                if (!dirExists(g_root + top)) continue;
                for (auto &e : listEntries(g_root + top))
                    if (!ieq(e, "PUT-GAME-FILES-HERE.txt")) {
                        g.dirOnly = true; g.dir = top; break;
                    }
                if (g.dirOnly) break;
            }
            if (g.dir.empty()) g.dir = tops[0];
        }
        if (g.found && ieq(g.code, "ANGEL")) {
            // Angel 1 and 2 both ship GO.EXE/E.SWF/JS3.EXE; extracting
            // both into GAME\\ANGEL overwrites Angel 1's GO.EXE
            // (54717 B) with Angel 2's (29603 B) and U.EXE then boots
            // Angel 2.  AG2.JS3 is Angel-2-only.  Refuse to launch a
            // mixed dir and explain instead of silently mis-entering.
            bool ag2 = fileExists(g_root + g.dir + "/AG2.JS3");
            long long goSize = -1;
            FILE *gf = fopen((g_root + g.dir + "/GO.EXE").c_str(), "rb");
            if (gf) { fseek(gf, 0, SEEK_END); goSize = ftell(gf); fclose(gf); }
            if (ag2 || goSize == 29603) {
                g.mixedAngel = true; g.found = false; g.dirOnly = true;
            }
        }
        if (g.found) { // signature check (SDLPAL-style resource sniffing)
            std::string dp = g_root + g.dir + "/" + g.detect;
            // program may differ (RPG.EXE fallback); sniff that file
            std::string pp = g_root + g.dir + "/" + g.program;
            if (fileExists(pp)) dp = pp;
            FILE *f = fopen(dp.c_str(), "rb");
            if (f) { char mz[2] = {0,0}; size_t r = fread(mz, 1, 2, f);
                g.mzOk = r == 2 && mz[0] == 'M' && mz[1] == 'Z';
                // 4R3 .SL modules are byte-reversed MZ (no MZ head);
                // signature is the reversed header, size is the check.
                if (ieq(g.code, "4R3") || ieq(g.code, "BUBBLE")) g.mzOk = true; // .SL / HDF: no MZ head
                fseek(f, 0, SEEK_END); g.detectSize = ftell(f); fclose(f); }
        }
        loadInfo(g);
    }
}

// ---------- MIDI devices ----------
static std::vector<std::string> midiDevices() {
    std::vector<std::string> out;
    out.push_back(""); // default
#ifdef _WIN32
    UINT n = midiOutGetNumDevs();
    for (UINT i = 0; i < n; i++) {
        MIDIOUTCAPSA caps;
        if (midiOutGetDevCapsA(i, &caps, sizeof caps) == MMSYSERR_NOERROR)
            out.push_back(caps.szPname);
    }
#endif
    return out;
}

// MIDI In devices for the F2 dropdown: "None" (default, off)
// first, then every WinMM input (USB MIDI keyboard/interface).
static std::vector<std::string> midiInDevices() {
    std::vector<std::string> out;
    out.push_back("None");
#ifdef _WIN32
    UINT n = midiInGetNumDevs();
    for (UINT i = 0; i < n; i++) {
        MIDIINCAPSA caps;
        if (midiInGetDevCapsA(i, &caps, sizeof caps) == MMSYSERR_NOERROR)
            out.push_back(caps.szPname);
    }
#endif
    return out;
}

// ---------- launch engine ----------
// Fullscreen bezel artwork (v1.56 PAL pilot): engines are C/SDL
// with no JPG decoder, so the frontend pre-renders Info art to a
// BMP cache (Info/.bezel-cache/) and passes paths via env.
// Mode 1 cover: Info/<CODE>.jpg (fallback default.jpg).
// Mode 2 user art: Info/<CODE>-left.jpg / -right.jpg.
// Returns cache BMP path or "" when no source art exists.
static std::string bezelCacheBmp(const std::string &srcBase,
                                 const std::string &cacheName) {
    std::string src;
    for (auto ext : {".jpg", ".bmp", ".png"})
        if (fileExists(srcBase + ext)) { src = srcBase + ext; break; }
    if (src.empty()) return "";
#ifdef _WIN32
    std::string dir = g_root + "Info/.bezel-cache";
    CreateDirectoryA((g_root + "Info").c_str(), NULL);
    CreateDirectoryA(dir.c_str(), NULL);
    std::string cache = dir + "/" + cacheName;
    std::wstring wpath(src.begin(), src.end());
    Gdiplus::Bitmap *bmp = Gdiplus::Bitmap::FromFile(wpath.c_str());
    if (!bmp || bmp->GetLastStatus() != Gdiplus::Ok) { delete bmp; return ""; }
    int w = (int)bmp->GetWidth(), h = (int)bmp->GetHeight();
    // Cap cache size (bezel strip is at most ~480x1440 on screen).
    double scale = 1.0;
    if (w > 640) scale = std::min(scale, 640.0 / w);
    if (h > 1440) scale = std::min(scale, 1440.0 / h);
    int ow = std::max(1, (int)(w * scale)), oh = std::max(1, (int)(h * scale));
    Gdiplus::Bitmap out(ow, oh, PixelFormat24bppRGB);
    {
        Gdiplus::Graphics gfx(&out);
        gfx.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        gfx.DrawImage(bmp, 0, 0, ow, oh);
    }
    delete bmp;
    Gdiplus::BitmapData data;
    Gdiplus::Rect rect(0, 0, ow, oh);
    if (out.LockBits(&rect, Gdiplus::ImageLockModeRead,
                     PixelFormat24bppRGB, &data) != Gdiplus::Ok)
        return "";
    FILE *f = fopen(cache.c_str(), "wb");
    if (!f) { out.UnlockBits(&data); return ""; }
    int rowBytes = ((ow * 3 + 3) / 4) * 4;
    unsigned int imgSize = (unsigned int)rowBytes * oh;
    unsigned char hdr[54] = {};
    hdr[0] = 'B'; hdr[1] = 'M';
    *(unsigned int *)(hdr + 2) = 54 + imgSize;
    *(unsigned int *)(hdr + 10) = 54;
    *(unsigned int *)(hdr + 14) = 40;
    *(int *)(hdr + 18) = ow;
    *(int *)(hdr + 22) = oh; // bottom-up
    *(unsigned short *)(hdr + 26) = 1;
    *(unsigned short *)(hdr + 28) = 24;
    *(unsigned int *)(hdr + 34) = imgSize;
    fwrite(hdr, 1, 54, f);
    std::vector<unsigned char> row(rowBytes, 0);
    for (int y = oh - 1; y >= 0; y--) {
        // GDI+ 24bppRGB is BGR in memory, same as BMP: copy as-is.
        memcpy(row.data(), (char *)data.Scan0 + (size_t)y * data.Stride,
               (size_t)ow * 3);
        fwrite(row.data(), 1, rowBytes, f);
    }
    fclose(f);
    out.UnlockBits(&data);
    return cache;
#else
    // Non-Windows dev builds: engine SDL_LoadBMP reads .bmp only.
    return src.size() > 4 && src.substr(src.size() - 4) == ".bmp" ? src : "";
#endif
}

static int launchGame(Game &g, const char *programOverride = nullptr) {
    // PAL: SDLPAL fork external engine (GPL-3.0, separate program;
    // thanks to Wei Mingzhi and the SDLPAL team). F2 PalEngine
    // switches back to the old pal1.exe recomp. Falls back to
    // pal1.exe when sdlpal.exe is absent.
    bool isBubble = ieq(g.code, "BUBBLE"); // X68K recomp: no SDL3, HDF by name in cwd
    bool useSdlpal = ieq(g.code, "PAL") && g.palEngine == 1 &&
                     !programOverride &&
                     fileExists(g_root + "engines/sdlpal.exe");
    std::string engine = g_root + "engines/" +
                         (useSdlpal ? "sdlpal.exe" : g.engine);
    if (!fileExists(engine)) {
        // GUI frontend has no console: a bare fprintf here made a
        // missing engine (e.g. dif.exe when its update zip was
        // skipped / overwritten by an older package) look like
        // "clicking the game does nothing" (Chang, DIF report).
        fprintf(stderr, "RetroDOS: engine not found: %s\n", engine.c_str());
        if (FILE *lf = fopen((g_root + "RetroDOS.log").c_str(), "ab")) {
            fprintf(lf, "launch %s FAILED: engine not found: %s\n",
                    g.code, engine.c_str());
            fclose(lf);
        }
#ifdef _WIN32
        char msg[640];
        snprintf(msg, sizeof msg,
                 T("找不到 %s 的引擎 engines\\%s。\n\n"
                   "通常是更新包漏套用，或舊更新包覆蓋了新版。\n"
                   "請套用最新的 RetroDOS 更新包（解壓到 RetroDOS "
                   "上一層整體覆蓋），再重新啟動。",
                   "Engine for %s not found: engines\\%s.\n\n"
                   "Apply the latest RetroDOS update (extract over the "
                   "parent folder), then restart.",
                   "%s のエンジン engines\\%s がありません。\n\n"
                   "最新の RetroDOS アップデートを適用して再起動してください。"),
                 g.zh, g.engine);
        msgBoxUtf8(msg);
#endif
        return 2;
    }
    // Self-heal SDL3.dll placement (2026-12-13: update-only zips with
    // inconsistent roots let engines\ lose its SDL3.dll when overwritten,
    // and Windows then shows "找不到 SDL3.dll" for the engine).
    // Engines need SDL3.dll beside the engine exe; if it is missing there
    // but present at the RetroDOS root, copy it back automatically.
    {
        std::string engDll = g_root + "engines/SDL3.dll";
        std::string rootDll = g_root + "SDL3.dll";
        if (!fileExists(engDll) && fileExists(rootDll)) {
#ifdef _WIN32
            CopyFileA(rootDll.c_str(), engDll.c_str(), FALSE);
#else
            std::string cp = "cp \"" + rootDll + "\" \"" + engDll + "\"";
            (void)system(cp.c_str());
#endif
            if (FILE *lf = fopen((g_root + "RetroDOS.log").c_str(), "ab")) {
                fprintf(lf, "self-heal: copied SDL3.dll root -> engines/\n");
                fclose(lf);
            }
        }
        if (!isBubble && !fileExists(engDll) && !fileExists(rootDll)) {
#ifdef _WIN32
            msgBoxUtf8(T(
                "找不到 SDL3.dll。\n\n"
                "請確認 RetroDOS 目錄結構完整：\n"
                "  RetroDOS\\RetroDOS.exe\n"
                "  RetroDOS\\SDL3.dll\n"
                "  RetroDOS\\engines\\SDL3.dll\n"
                "  RetroDOS\\engines\\各遊戲引擎.exe\n"
                "  RetroDOS\\GAME\\<代號>\\你的遊戲檔案\n\n"
                "更新包請解壓到 RetroDOS 的上一層目錄，"
                "讓 RetroDOS\\ 資料夾整體覆蓋，不要只覆蓋 engines\\。",
                "SDL3.dll not found.\n\n"
                "Check the RetroDOS folder layout and extract updates "
                "over the parent folder, not only into engines\\.",
                "SDL3.dll がありません。\n\n"
                "RetroDOS フォルダ構成を確認し、アップデートは"
                "親フォルダへ展開してください。"));
#endif
            return 4;
        }
        // Belt and braces: prepend root + engines to PATH so the child
        // process DLL search also finds SDL3.dll at the root.
        const char *oldPath = getenv("PATH");
        std::string newPath = "PATH=" + g_root + "engines;" + g_root +
                              (oldPath ? oldPath : "");
        putenv(strdup(newPath.c_str()));
    }
    std::string gameDir = g_root + g.dir;
    std::string overlay = g_root + "saves/" + g.code;
#ifdef _WIN32
    CreateDirectoryA((g_root + "saves").c_str(), NULL);
    CreateDirectoryA(overlay.c_str(), NULL);
#else
    mkdir((g_root + "saves").c_str(), 0777);
    mkdir(overlay.c_str(), 0777);
#endif
    if (FILE *lf = fopen((g_root + "RetroDOS.log").c_str(), "ab")) {
        fprintf(lf, "launch %s engine=%s gameDir=%s overlay=%s program=%s\n",
                g.code, engine.c_str(), gameDir.c_str(), overlay.c_str(),
                programOverride ? programOverride : g.program);
        fclose(lf);
    }
    // Music backend fallback (SDLPAL-style): MIDI chosen but the named
    // device is absent -> fall back to OPL instead of silent music.
    // v1.41 fix (Chang PAL/SC-8850 report 2026-12-13): match the
    // MidiDevice setting as a case-insensitive SUBSTRING of the full
    // WinMM device name, exactly like the engines' sound.c
    // (mpu_ci_contains).  The old full-name equality (d == g.midi)
    // misjudged a substring setting such as "SC-8850" (full name e.g.
    // "Roland SC-8850 ..." is longer) as absent and silently fell
    // back to OPL, so the external module never received a note.
    // Every MIDI decision is now logged to RetroDOS.log explicitly.
    int effMusic = g.music;
    if (effMusic == 2) {
        std::vector<std::string> devs = midiDevices();
        std::string matched;
        for (auto &d : devs)
            if (!d.empty() && !g.midi.empty() && containsCI(d, g.midi)) {
                matched = d; break; // first match, same as engine
            }
#ifndef _WIN32
        if (!g.midi.empty() && matched.empty())
            matched = g.midi; // no WinMM enumeration off Windows; engine decides
#endif
        if (FILE *lf = fopen((g_root + "RetroDOS.log").c_str(), "ab")) {
            if (g.midi.empty())
                fprintf(lf, "music MIDI %s: MidiDevice empty -> MIDI Mapper "
                            "(system default; an external module such as "
                            "SC-8850 will NOT sound -- also select it in "
                            "F2 MIDI device row)\n", g.code);
            else if (ieq(g.midi, "None"))
                fprintf(lf, "music MIDI %s: MidiDevice=None -> MIDI silent "
                            "(explicit)\n", g.code);
            else if (!matched.empty())
                fprintf(lf, "music MIDI %s: MidiDevice '%s' matched device "
                            "'%s' (substring) -> MIDI out\n",
                        g.code, g.midi.c_str(), matched.c_str());
            else {
                fprintf(lf, "music fallback %s: MIDI device '%s' absent "
                            "(no device name contains it) -> OPL; "
                            "enumerated devices:", g.code, g.midi.c_str());
                for (auto &d : devs)
                    if (!d.empty()) fprintf(lf, " [%s]", d.c_str());
                fprintf(lf, "\n");
            }
            fclose(lf);
        }
        if (!g.midi.empty() && !ieq(g.midi, "None") && matched.empty())
            effMusic = 1;
    }
    g.sound = effMusic == 2 ? 2 : effMusic == 3 ? 1 : 0;
    // Save-path validation (saves separated from game files, originals
    // untouched): probe writability so a read-only saves/ fails here
    // with a clear message instead of mid-game.
    {
        std::string probe = overlay + "/.retrodos-check";
        FILE *pf = fopen(probe.c_str(), "wb");
        if (!pf) {
#ifdef _WIN32
            msgBoxUtf8(T("saves 存檔目錄無法寫入，請確認 RetroDOS 目錄權限（不要放在唯讀位置）。",
                         "Cannot write to saves folder; check folder permissions.",
                         "saves フォルダに書き込めません。権限を確認してください。"));
#endif
            return 5;
        }
        fclose(pf); remove(probe.c_str());
    }

    // Pass settings to engine via environment.
    char buf[64];
    snprintf(buf, sizeof buf, "%s_FILTER=%d", g.code, g.filter);
    putenv(strdup(buf));
    // CRT filter params (reference-style; defaults 60/30/on/on/on).
    // Passed unconditionally, not only when filter==CRT, so
    // F11-switching to the CRT filter in-game uses the F2 values.
    snprintf(buf, sizeof buf, "RETRO_CRT_SCAN=%d", g.crtScan);
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "RETRO_CRT_CURVE=%d", g.crtCurve);
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "RETRO_CRT_MASK=%d", g.crtMask);
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "RETRO_CRT_GLOW=%d", g.crtGlow);
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "RETRO_CRT_VIGNETTE=%d", g.crtVignette);
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "%s_GOD=%d", g.code, g.cheat ? 0 : 0); // god starts off; cheat toggle in-game
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "RETRODOS_CHEAT=%d", g.dosv ? 0 : g.cheat);
    putenv(strdup(buf));
    // DOS/V L1 font server (v1.61): F2 switch, default off; while
    // on, cheats are disabled (above + engine cheat gate).  Font is
    // user-supplied only: FONT.DAT/JIS.FNT in the game folder first,
    // then the RetroDOS root; never bundled with RetroDOS.
    snprintf(buf, sizeof buf, "RETRODOS_DOSV=%d", g.dosv);
    putenv(strdup(buf));
    if (g.dosv) {
        std::string font;
        const char *names[] = {"FONT.DAT", "JIS.FNT", "FONT.CHR",
                               "font.dat", "jis.fnt", "font.chr"};
        for (auto base : {gameDir + "/", g_root}) {
            for (auto n : names)
                if (font.empty() && fileExists(base + n)) font = base + n;
            if (!font.empty()) break;
        }
        putenv(strdup(("RETRODOS_DOSV_FONT=" + font).c_str()));
        if (FILE *lf = fopen((g_root + "RetroDOS.log").c_str(), "ab")) {
            fprintf(lf, "dosv %s: L1 font server on, cheats disabled, font=%s\n",
                    g.code, font.empty() ? "(none found; tofu glyphs -- put FONT.DAT or JIS.FNT in game folder or RetroDOS root)" : font.c_str());
            fclose(lf);
        }
    }
    snprintf(buf, sizeof buf, "RETRODOS_PAD=%d", g.pad);
    putenv(strdup(buf));
    bool angelInput = ieq(g.code, "ANGEL") || ieq(g.code, "ANGEL2");
    snprintf(buf, sizeof buf, "RETRODOS_MOUSE=%d", angelInput ? 1 : g.mouse);
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "RETRODOS_INPUT_MODE=%s",
             angelInput && g.mouse ? "mouse" : "keyboard");
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "RETRODOS_MOUSE_MODE=%s",
             mouseClass(g.code) == 1 ? "native" :
             mouseClass(g.code) == 0 ? "enhance" : "none");
    putenv(strdup(buf));
    // Fullscreen bezels (v1.56 PAL pilot; other engines ignore).
    snprintf(buf, sizeof buf, "RETRODOS_BEZEL=%d", g.bezel);
    putenv(strdup(buf));
    if (g.bezel == 2) {
        std::string left = bezelCacheBmp(g_root + "Info/" + g.code + "-left",
                                         std::string(g.code) + "-left.bmp");
        std::string right = bezelCacheBmp(g_root + "Info/" + g.code + "-right",
                                          std::string(g.code) + "-right.bmp");
        putenv(strdup(("RETRODOS_BEZEL_LEFT=" + left).c_str()));
        putenv(strdup(("RETRODOS_BEZEL_RIGHT=" + right).c_str()));
    }
    std::string midiEnv = "RETRODOS_MIDI_DEVICE=" + g.midi;
    putenv(strdup(midiEnv.c_str()));
    // MIDI In (keyboard): always passed; "None" (default) tells
    // the engine not to open any input device.  Log the decision
    // and warn here if the named input is absent (engine also
    // logs and stays silent rather than failing the launch).
    std::string midiInEnv = "RETRODOS_MIDI_IN_DEVICE=" + g.midiIn;
    putenv(strdup(midiInEnv.c_str()));
    if (FILE *lf = fopen((g_root + "RetroDOS.log").c_str(), "ab")) {
        if (g.midiIn.empty() || ieq(g.midiIn, "None"))
            fprintf(lf, "midi in %s: MidiInDevice=None -> input off "
                        "(default)\n", g.code);
        else {
            std::string matched;
            for (auto &d : midiInDevices())
                if (!ieq(d, "None") && containsCI(d, g.midiIn)) {
                    matched = d; break;
                }
#ifndef _WIN32
            if (matched.empty()) matched = g.midiIn;
#endif
            if (!matched.empty())
                fprintf(lf, "midi in %s: MidiInDevice '%s' matched "
                            "input '%s' (substring) -> MPU-401 RX\n",
                        g.code, g.midiIn.c_str(), matched.c_str());
            else
                fprintf(lf, "midi in %s: WARNING MidiInDevice '%s' "
                            "absent (no input name contains it); "
                            "engine will log and stay silent\n",
                        g.code, g.midiIn.c_str());
        }
        fclose(lf);
    }
    std::string soundEnv = std::string("RETRODOS_SOUND=") + SOUNDS[g.sound];
    putenv(strdup(soundEnv.c_str()));
    { const char *mn[] = {"AUTO","OPL","MIDI","SB"};
      std::string e = std::string("RETRODOS_MUSIC=") + mn[effMusic];
      putenv(strdup(e.c_str())); }
    snprintf(buf, sizeof buf, "RETRODOS_OPL_CORE=%s", g.opl ? "SMOOTH" : "DEFAULT");
    putenv(strdup(buf));
    // Semantic input contract: pad buttons mean confirm/cancel/menu/
    // cheat per game (manual-checked mapping), not fixed scancodes.
    snprintf(buf, sizeof buf, "RETRODOS_INPUT=%s", g.pad ? "SEMANTIC" : "KEYBOARD");
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "PMS_CODE=%s", g.code);
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "PMS_FILTER=%d", g.filter);
    putenv(strdup(buf));
    // Engine winmain shims freopen stdout/stderr to engines\\<code>.log
    // themselves; since v1.32 the frontend ALSO redirects the child's
    // std handles to that same file (CREATE_ALWAYS, share-read only),
    // so the shim's freopen append fails on Windows and can close the
    // CRT streams -- SWD2/SWDA then never enter (Chang 2026-12-13).
    // Tell the shim to keep the frontend's redirect instead.
    snprintf(buf, sizeof buf, "%s_NO_LOG=1", g.code);
    putenv(strdup(buf));

    if (useSdlpal) {
        // SDLPAL reads sdlpal.cfg from its working directory
        // (engines/). Player supplies own game files in GAME/PAL;
        // saves go to saves/PAL. No game assets are bundled.
        FILE *cf = fopen((g_root + "engines/sdlpal.cfg").c_str(), "wb");
        if (cf) {
            const char *filt = g.filter == 0 ? "none" :
                               g.filter == 4 ? "crt" : "cartoon";
            fprintf(cf,
                "GamePath=%s\r\nSavePath=%s\r\n"
                "Music=%s\r\nMIDISynth=native\r\nMIDIClient=%s\r\nMidiMode=%s\r\n"
                "EnableGPU=1\r\nFilter=%s\r\nKeepAspectRatio=1\r\n"
                "WindowWidth=1280\r\nWindowHeight=960\r\n"
                "TextureWidth=640\r\nTextureHeight=480\r\n"
                "LaunchSetting=0\r\nFullScreen=0\r\n",
                gameDir.c_str(), overlay.c_str(),
                effMusic == 1 ? "RIX" : "MIDI",
                g.midi.empty() ? "USB MIDI" : g.midi.c_str(),
                g.palMidiMode == 1 ? "GM" : g.palMidiMode == 2 ? "MT32" : "GS", filt);
            fclose(cf);
        }
        if (FILE *lf = fopen((g_root + "RetroDOS.log").c_str(), "ab")) {
            fprintf(lf, "launch PAL via SDLPAL fork engines/sdlpal.exe "
                        "(F2 PalEngine=0 switches back to pal1.exe)\n");
            fclose(lf);
        }
    }
#ifdef _WIN32
    std::string cmd = (useSdlpal || isBubble) ? "\"" + engine + "\""
                      : "\"" + engine + "\" --sdl --game-dir \"" + gameDir +
                      "\" --overlay \"" + overlay + "\" --program " +
                      (programOverride ? programOverride : g.program);
    STARTUPINFOA si = {sizeof si}; PROCESS_INFORMATION pi = {};
    std::vector<char> cmdbuf(cmd.begin(), cmd.end()); cmdbuf.push_back(0);
    std::string enginesDir = isBubble ? gameDir : g_root + "engines"; // bubble opens Bubble_Bobble.HDF (and optional bbobble.mid) from cwd; its ini stays beside engines/bubble.exe
    // Engines are GUI-subsystem: their stderr (rt fatal lines etc.)
    // was discarded, so the engines\<CODE>.log the error dialog
    // pointed at never existed (DIF2 report 2026-12-13).  Redirect
    // stdout+stderr to that log (truncated per launch).
    std::string engLog = enginesDir + "/" + g.code + ".log";
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE logH = CreateFileA(engLog.c_str(), GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    HANDLE nulH = CreateFileA("NUL", GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (logH != INVALID_HANDLE_VALUE) {
        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdOutput = logH; si.hStdError = logH;
        // Never inherit the launcher's stdin/console: Ctrl is a game
        // key in several titles, and an inherited console turned
        // Ctrl+C into STATUS_CONTROL_C_EXIT (0xC000013A) killing
        // the engine (ANGEL2 report 2026-12-16).
        si.hStdInput = nulH != INVALID_HANDLE_VALUE ? nulH : logH;
    }
    if (logH != INVALID_HANDLE_VALUE) {
        // Header first: if the engine dies in the DLL loader
        // (0xC0000135) before main(), the log still says what ran.
        char hdr[1024];
        int hn = snprintf(hdr, sizeof hdr, "launch %s engine=%s cwd=%s\n",
                          g.code, engine.c_str(), enginesDir.c_str());
        DWORD wr = 0;
        if (hn > 0) WriteFile(logH, hdr, (DWORD)hn, &wr, NULL);
    }
    BOOL created = CreateProcessA(NULL, cmdbuf.data(), NULL, NULL,
                                  logH != INVALID_HANDLE_VALUE,
                                  CREATE_NEW_PROCESS_GROUP, NULL,
                                  enginesDir.c_str(), &si, &pi);
    if (nulH != INVALID_HANDLE_VALUE) CloseHandle(nulH);
    if (logH != INVALID_HANDLE_VALUE) CloseHandle(logH);
    if (!created) {
        msgBoxUtf8(T("引擎啟動失敗，請看 RetroDOS.log。", "Engine failed to start; see RetroDOS.log.", "エンジン起動失敗。RetroDOS.log を確認してください。"));
        return 3;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD rc = 0; GetExitCodeProcess(pi.hProcess, &rc);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    if (FILE *lf = fopen((g_root + "RetroDOS.log").c_str(), "ab")) {
        fprintf(lf, "exit %s rc=%lu\n", g.code, (unsigned long)rc);
        fclose(lf);
    }
    // 0xC000013A STATUS_CONTROL_C_EXIT: user interrupt, not a crash.
    if (rc != 0 && rc != 76 && rc != 0xC000013Au) {
        // Include the engine log tail so the fatal line is visible
        // (and screenshot-able) without opening files.
        std::string tail;
        if (FILE *lf = fopen(engLog.c_str(), "rb")) {
            fseek(lf, 0, SEEK_END); long sz = ftell(lf);
            long from = sz > 900 ? sz - 900 : 0;
            fseek(lf, from, SEEK_SET);
            char tbuf[1024]; size_t tn = fread(tbuf, 1, sizeof tbuf - 1, lf);
            tbuf[tn] = 0; fclose(lf);
            tail = tbuf;
            // Keep only the last few lines.
            int nl = 0;
            for (size_t i = tail.size(); i-- > 0;)
                if (tail[i] == '\n' && ++nl > 6) { tail = tail.substr(i + 1); break; }
        }
        // 0xC0000135 STATUS_DLL_NOT_FOUND: engine died in the loader
        // before main(), so its log is empty by construction.  Say so
        // in plain words instead of pointing at an empty log.
        const char *hint = rc == 0xC0000135u
            ? T("找不到引擎需要的 DLL（多半是 engines\\SDL3.dll 缺失或版本不符），"
                "請確認 engines 資料夾完整，或重新套用最新更新包。\n\n",
                "A DLL the engine needs is missing (likely engines\\SDL3.dll). "
                "Check the engines folder or re-apply the latest update.\n\n",
                "エンジンに必要な DLL がありません（engines\\SDL3.dll の可能性）。"
                "engines フォルダを確認してください。\n\n")
            : T("可先按 F2 調整音樂來源／濾鏡／滑鼠再重試（設定一頁式）。\n\n",
                "Try adjusting music/filter/mouse in F2, then retry.\n\n",
                "F2 で音楽／フィルター／マウスを調整して再試行してください。\n\n");
        char msg[2048];
        snprintf(msg, sizeof msg,
                 T("%s 引擎結束（錯誤碼 %lu）。\n\n%s"
                   "請看 engines\\%s.log 與 RetroDOS.log。\n\n"
                   "--- engines\\%s.log 最後幾行 ---\n%s",
                   "%s engine exited (code %lu).\n\n%s"
                   "See engines\\%s.log and RetroDOS.log.\n\n"
                   "--- last lines of engines\\%s.log ---\n%s",
                   "%s エンジン終了（コード %lu）。\n\n%s"
                   "engines\\%s.log と RetroDOS.log を確認してください。\n\n"
                   "--- engines\\%s.log 末尾 ---\n%s"),
                 g.zh, (unsigned long)rc, hint, g.code, g.code,
                 tail.empty() ? T("（log 是空的）", "(log is empty)", "（log は空です）") : tail.c_str());
        msgBoxUtf8(msg);
    }
    return (int)rc;
#else
    pid_t pid = fork();
    if (pid == 0) {
        if (isBubble) { (void)chdir(gameDir.c_str());
            execl(engine.c_str(), engine.c_str(), (char*)NULL); _exit(127); }
        execl(engine.c_str(), engine.c_str(), "--sdl", "--game-dir", gameDir.c_str(),
              "--overlay", overlay.c_str(), "--program",
              programOverride ? programOverride : g.program, (char*)NULL);
        _exit(127);
    }
    int st = 0; waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
#endif
}

// ---------- font (stb_truetype, system CJK font) ----------
static stbtt_fontinfo g_font;
static std::string g_fontData;
static bool g_fontOk = false;
static std::map<long long, SDL_Texture*> g_glyphCache;
static SDL_Renderer *g_ren = nullptr;

static bool initFont() {
    const char *paths[] = {
#ifdef _WIN32
        "C:\\Windows\\Fonts\\msjh.ttc", "C:\\Windows\\Fonts\\msjhbd.ttc",
        "C:\\Windows\\Fonts\\mingliu.ttc", "C:\\Windows\\Fonts\\simsun.ttc",
        "C:\\Windows\\Fonts\\msyh.ttc",
        "C:\\Windows\\Fonts\\YuGothM.ttc", "C:\\Windows\\Fonts\\msgothic.ttc",
#else
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/opentype/noto/NotoSerifCJK-Bold.ttc",
#endif
    };
    for (auto p : paths) {
        g_fontData = readFile(p);
        if (g_fontData.size() < 1024) continue;
        int off = stbtt_GetFontOffsetForIndex((const unsigned char*)g_fontData.data(), 0);
        if (off < 0) off = 0;
        if (stbtt_InitFont(&g_font, (const unsigned char*)g_fontData.data(), off)) {
            g_fontOk = true; return true;
        }
    }
    return false;
}
static unsigned utf8Next(const char *&p) {
    unsigned char c = (unsigned char)*p++;
    if (c < 0x80) return c;
    if ((c & 0xE0) == 0xC0) { unsigned v = c & 0x1F; v = (v << 6) | (*p++ & 0x3F); return v; }
    if ((c & 0xF0) == 0xE0) { unsigned v = c & 0x0F; v = (v << 6) | (*p++ & 0x3F); v = (v << 6) | (*p++ & 0x3F); return v; }
    unsigned v = c & 0x07;
    v = (v << 6) | (*p++ & 0x3F); v = (v << 6) | (*p++ & 0x3F); v = (v << 6) | (*p++ & 0x3F);
    return v;
}
static int textWidth(const std::string &s, float px) {
    if (!g_fontOk) return (int)s.size() * (int)(px * 0.6f);
    float scale = stbtt_ScaleForPixelHeight(&g_font, px);
    int w = 0; const char *p = s.c_str();
    while (*p) {
        unsigned cp = utf8Next(p);
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&g_font, cp, &adv, &lsb);
        w += (int)(adv * scale);
    }
    return w;
}
static void drawText(const std::string &s, int x, int y, float px, SDL_Color col) {
    if (!g_fontOk) return;
    float scale = stbtt_ScaleForPixelHeight(&g_font, px);
    int ascent = 0, descent = 0, lg = 0;
    stbtt_GetFontVMetrics(&g_font, &ascent, &descent, &lg);
    int baseline = y + (int)(ascent * scale);
    const char *p = s.c_str(); int cx = x;
    while (*p) {
        unsigned cp = utf8Next(p);
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&g_font, cp, &adv, &lsb);
        if (cp != ' ' && cp != '\t') {
            long long key = ((long long)cp << 8) | (int)px;
            SDL_Texture *tex = nullptr;
            auto it = g_glyphCache.find(key);
            if (it != g_glyphCache.end()) tex = it->second;
            else {
                int w = 0, h = 0, xo = 0, yo = 0;
                unsigned char *bmp = stbtt_GetCodepointBitmap(&g_font, scale, scale, cp, &w, &h, &xo, &yo);
                if (bmp && w > 0 && h > 0) {
                    SDL_Surface *surf = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32);
                    Uint32 *pix = (Uint32*)surf->pixels;
                    for (int i = 0; i < w * h; i++)
                        pix[i] = ((Uint32)bmp[i] << 24) | 0x00FFFFFF;
                    tex = SDL_CreateTextureFromSurface(g_ren, surf);
                    SDL_DestroySurface(surf);
                    // store offsets in texture via userdata hack: encode in key map separately
                    g_glyphCache[key] = tex;
                    // remember xo/yo in a side map
                    extern std::map<long long, std::pair<int,int>> g_glyphOff;
                    g_glyphOff[key] = {xo, yo};
                }
                if (bmp) stbtt_FreeBitmap(bmp, NULL);
            }
            if (tex) {
                extern std::map<long long, std::pair<int,int>> g_glyphOff;
                auto o = g_glyphOff[key];
                float tw = 0, th = 0;
                SDL_GetTextureSize(tex, &tw, &th);
                SDL_SetTextureColorMod(tex, col.r, col.g, col.b);
                SDL_FRect dst = {(float)(cx + o.first), (float)(baseline + o.second), tw, th};
                SDL_RenderTexture(g_ren, tex, NULL, &dst);
            }
        }
        cx += (int)(adv * scale);
    }
}
std::map<long long, std::pair<int,int>> g_glyphOff;

// ---------- cover image ----------
static SDL_Texture *loadCover(const std::string &path) {
    if (!fileExists(path)) return nullptr;
#ifdef _WIN32
    // GDI+ decodes jpg/png/bmp.
    std::wstring wpath(path.begin(), path.end());
    Gdiplus::Bitmap *bmp = Gdiplus::Bitmap::FromFile(wpath.c_str());
    if (!bmp || bmp->GetLastStatus() != Gdiplus::Ok) { delete bmp; return nullptr; }
    int w = (int)bmp->GetWidth(), h = (int)bmp->GetHeight();
    Gdiplus::BitmapData data;
    Gdiplus::Rect rect(0, 0, w, h);
    if (bmp->LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &data) != Gdiplus::Ok) {
        delete bmp; return nullptr;
    }
    SDL_Surface *surf = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
    for (int y = 0; y < h; y++)
        memcpy((char*)surf->pixels + y * surf->pitch,
               (char*)data.Scan0 + y * data.Stride, w * 4);
    bmp->UnlockBits(&data); delete bmp;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(g_ren, surf);
    SDL_DestroySurface(surf);
    return tex;
#else
    SDL_Surface *surf = SDL_LoadBMP(path.c_str());
    if (!surf) return nullptr;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(g_ren, surf);
    SDL_DestroySurface(surf);
    return tex;
#endif
}
static std::map<std::string, SDL_Texture*> g_coverCache;
static SDL_Texture *coverFor(Game &g) {
    auto it = g_coverCache.find(g.code);
    if (it != g_coverCache.end()) return it->second;
    SDL_Texture *t = loadCover(g_root + "Info/" + g.code + ".jpg");
    if (!t) t = loadCover(g_root + "Info/" + g.code + ".bmp");
    if (!t) t = loadCover(g_root + "Info/default.jpg");
    if (!t) t = loadCover(g_root + "Info/default.bmp");
    g_coverCache[g.code] = t;
    return t;
}
// F5 rescan: a cover dropped into Info/ after startup must show
// without reopening RetroDOS.
static void clearCoverCache() {
    for (auto &kv : g_coverCache)
        if (kv.second) SDL_DestroyTexture(kv.second);
    g_coverCache.clear();
}

// ---------- UI ----------
// Unified dark theme (2026-12-15, shared across RetroDOS /
// RetroPC98 / RetroX68K frontends): deep charcoal background,
// slightly lifted panels with a hairline border, one gold accent,
// warm-white primary text.  Keep these values in sync when the
// other frontends adopt the theme; do not sprinkle raw colours.
namespace ui {
static const SDL_Color BG      = {16, 17, 21, 255};
static const SDL_Color HEADER  = {23, 25, 33, 255};
static const SDL_Color PANEL   = {26, 29, 38, 255};
static const SDL_Color PANEL2  = {20, 22, 30, 255}; // inset / search
static const SDL_Color BORDER  = {56, 62, 80, 255};
static const SDL_Color ACCENT  = {245, 178, 92, 255}; // orange-gold
static const SDL_Color SEL_BG  = {44, 52, 68, 255}; // slate lift
static const SDL_Color TEXT    = {238, 240, 246, 255};
static const SDL_Color MUTED   = {168, 176, 196, 255};
static const SDL_Color FAINT   = {128, 136, 156, 255};
static const SDL_Color OK      = {140, 205, 165, 255};
static const SDL_Color WARN    = {242, 172, 92, 255};
static const SDL_Color DIM     = {148, 150, 162, 255}; // not detected
} // namespace ui
static void fillRect(int x, int y, int w, int h, SDL_Color c) {
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, c.a);
    SDL_FRect r = {(float)x, (float)y, (float)w, (float)h};
    SDL_RenderFillRect(g_ren, &r);
}
static void strokeRect(int x, int y, int w, int h, SDL_Color c) {
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, c.a);
    SDL_FRect r = {(float)x, (float)y, (float)w, (float)h};
    SDL_RenderRect(g_ren, &r);
}
// Panel = lifted fill + hairline border (the shared card look).
static void panel(int x, int y, int w, int h) {
    fillRect(x, y, w, h, ui::PANEL);
    strokeRect(x, y, w, h, ui::BORDER);
}
// Small filled status dot (found / hint / missing).
static void statusDot(int cx, int cy, int r, SDL_Color c) {
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, c.a);
    for (int dy = -r; dy <= r; dy++) {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r) dx++;
        SDL_FRect row = {(float)(cx - dx), (float)(cy + dy),
                         (float)(2 * dx + 1), 1.0f};
        SDL_RenderFillRect(g_ren, &row);
    }
}
// Truncate with an ellipsis so long titles/rows never overflow
// their panel at the larger UI font sizes (CJK-safe).
static std::string fitText(const std::string &s, int maxW, float px) {
    if (textWidth(s, px) <= maxW) return s;
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        const char *p = s.c_str() + i;
        const char *q = p; utf8Next(q);
        std::string ch(p, q);
        if (textWidth(out + ch + "…", px) > maxW) break;
        out += ch; i = q - s.c_str();
    }
    return out + "…";
}
static void drawWrapped(const std::string &s, int x, int y, int maxW, float px, SDL_Color col, int lineH, int maxY = 100000) {
    // Wrap by UTF-8 codepoints (CJK friendly); stop at maxY so a
    // long description cannot spill past its panel.
    std::string line; int cy = y;
    size_t i = 0;
    auto flush = [&]() {
        if (cy + lineH <= maxY) drawText(line, x, cy, px, col);
        cy += lineH; line.clear();
    };
    while (i < s.size()) {
        if (s[i] == '\n') { flush(); i++; continue; }
        const char *p = s.c_str() + i;
        const char *q = p; utf8Next(q);
        std::string ch(p, q);
        if (textWidth(line + ch, px) > maxW && !line.empty()) flush();
        line += ch; i = q - s.c_str();
    }
    if (!line.empty()) flush();
}

// F1 help: one screen, player language only (zh/en). No feature
// history, no support-list wall; paused is explained in one line.
static const char *HELP_LINES_ZH[] = {
    "RetroDOS 說明 (F1)",
    "",
    "選單",
    "  ↑↓ 選擇，Enter 啟動，Esc 清除搜尋／離開",
    "  F1 說明　F2 設定　F3 語言　F5 重新掃描",
    "  直接打字搜尋中文名或代號（如 軒轅、swd），Backspace 刪字",
    "  PgUp/PgDn 翻頁",
    "",
    "遊戲檔案（自備）",
    "  把遊戲放進 GAME\\<代號>\\（如 GAME\\PAL\\），放好按 F5",
    "  標「暫停」的遊戲目前不能玩；「缺媒體」就是還沒放檔案",
    "",
    "遊戲中",
    "  方向鍵／滑鼠／手把操作（依各遊戲原版操作）",
    "  天使帝國預設鍵盤 K切滑鼠 Ctrl確認 Alt取消 X選單 E結束 S搜尋 M地圖",
    "  天使 F12 官方密技（一代升級補滿／二代解鎖，RT 再移動）",
    "  Alt+Enter 全螢幕　F11 切換濾鏡",
    "  CAPS LOCK 無敵＋MP 回滿（天使帝國除外）",
    "  F12 資源／金錢全滿（支援的遊戲才有效）",
    "",
    "設定",
    "  MIDI 裝置、濾鏡、滑鼠、手把都在 F2 設定",
    "  仙劍奇俠傳用 SDLPAL 引擎，MIDI 在 F2 選裝置",
    "  泡泡龍 X68000：HDF 放 GAME\\BUBBLE\\；Ctrl+Tab 殼 VIDEO/SOUND/CONTROL，FM 預設、MIDI 在殼指定裝置",
    "",
    "RetroDOS 不含遊戲，請自備合法副本。Esc／F1 返回",
};
static const char *HELP_LINES_EN[] = {
    "RetroDOS Help (F1)",
    "",
    "Menu",
    "  Up/Down select, Enter launch, Esc clear search / quit",
    "  F1 Help   F2 Settings   F3 Language   F5 Rescan",
    "  Type to search by name or code (e.g. swd), Backspace deletes",
    "  PgUp/PgDn page",
    "",
    "Game files (bring your own)",
    "  Put games in GAME\\<CODE>\\ (e.g. GAME\\PAL\\), then press F5",
    "  \"Paused\" games cannot be played yet; \"No media\" = no files yet",
    "",
    "In game",
    "  Arrow keys / mouse / gamepad (as in the original game)",
    "  Angel Empire: keyboard first, K toggles mouse/keyboard",
    "  Alt+Enter fullscreen   F11 cycle filter",
    "  CAPS LOCK invincible + MP refill",
    "  F12 max resources / money (where supported)",
    "",
    "Settings",
    "  MIDI device, filter, mouse and gamepad are in F2",
    "  PAL uses the SDLPAL engine; pick its MIDI device in F2",
    "  Bubble Bobble X68000: HDF in GAME\\BUBBLE\\; Ctrl+Tab shell VIDEO/SOUND/CONTROL, FM default, MIDI device set in shell",
    "",
    "RetroDOS ships no games; bring your own copy. Esc/F1 back",
};

static const char *HELP_LINES_JA[] = {
    "RetroDOS ヘルプ (F1)",
    "",
    "メニュー",
    "  ↑↓ 選択、Enter 起動、Esc 検索クリア／終了",
    "  F1 ヘルプ　F2 設定　F3 言語　F5 再スキャン",
    "  直接入力で名前・コード検索（例 swd）、Backspace で削除",
    "  PgUp/PgDn ページ送り",
    "",
    "ゲームファイル（各自用意）",
    "  GAME\\<コード>\\ に入れて（例 GAME\\PAL\\）F5 を押す",
    "  「一時停止」はまだ遊べません。「ファイルなし」は未配置です",
    "",
    "ゲーム中",
    "  矢印キー／マウス／パッド（各ゲームの元の操作）",
    "  天使帝國はキーボード優先、K でマウス切替",
    "  Alt+Enter 全画面　F11 フィルター切替",
    "  CAPS LOCK 無敵＋MP 全回復",
    "  F12 資源／お金 MAX（対応ゲームのみ）",
    "",
    "設定",
    "  MIDI 機器、フィルター、マウス、パッドは F2 で設定",
    "  仙劍奇俠傳は SDLPAL エンジン、MIDI 機器は F2 で選択",
    "  バブルボブル X68000：HDF は GAME\\BUBBLE\\ へ。Ctrl+Tab シェル VIDEO/SOUND/CONTROL、FM 標準、MIDI 機器はシェルで指定",
    "",
    "RetroDOS にゲームは含まれません。各自ご用意ください。Esc／F1 戻る",
};

enum Screen { SCR_MENU, SCR_HELP, SCR_SETTINGS };
int main(int argc, char **argv) {
    // root = exe dir
#ifdef _WIN32
    char exePath[MAX_PATH];
    GetModuleFileNameA(NULL, exePath, sizeof exePath);
    g_root = exePath;
    size_t slash = g_root.find_last_of("\\/");
    g_root = slash == std::string::npos ? "./" : g_root.substr(0, slash + 1);
    Gdiplus::GdiplusStartupInput gin; ULONG_PTR gtok;
    Gdiplus::GdiplusStartup(&gtok, &gin, NULL);
#else
    char exePath[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exePath, sizeof exePath - 1);
    if (n > 0) { exePath[n] = 0; g_root = exePath; }
    else g_root = argv[0];
    size_t slash = g_root.find_last_of('/');
    g_root = slash == std::string::npos ? "./" : g_root.substr(0, slash + 1);
    // Dev override: RETRODOS_ROOT points at package tree for testing.
    if (const char *r = getenv("RETRODOS_ROOT")) g_root = std::string(r) + "/";
#endif
    detectGames();
    initMouseDefaults();
    loadSettings();

    std::string screenshot;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--list") {
            for (auto &g : g_games) {
                printf("%s %s %s dir=%s detect=%s size=%lld mz=%s", g.code, g.found ? "found" : g.peShadow ? "pe-shadow" : g.dirOnly ? "dir-only" : "missing", g.zh, g.dir.c_str(), g.detect, g.detectSize, g.mzOk ? "ok" : "-");
                printf("\n");
            }
            return 0;
        }
        if (a == "--screenshot" && i + 1 < argc) { screenshot = argv[++i]; continue; }
        if (a.size() > 1 && a[0] == '-') {
            std::string code = a.substr(1);
            for (auto &g : g_games) if (ieq(code, g.code)) {
                if (!g.found) {
                        fprintf(stderr, "RetroDOS: %s 目錄未偵測到 %s，請把遊戲檔案放進 GAME\\%s\\ 資料夾。\n",
                                g.code, g.detect, g.code);
                    return 2;
                }
                return launchGame(g);
            }
            fprintf(stderr, "RetroDOS: 未知遊戲代號 %s（支援 RICH2 SWDA SWD2 YMD PEVIL EVILAND DOR DFORCE MG1 MG2 DIF AIR DIF2 PM2 PM ANGEL ANGEL2 BATTLEEU FD FD2 PAL MAGIC MAGIC2 UK 4R3 DKS RS2 SNOW DAWNRAID SANGO2 KOUKAI KOUKAI2 SAN3 SAN4PK ETIN BUBBLE）\n", code.c_str());
            return 2;
        }
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) return 1;
    SDL_Window *win = SDL_CreateWindow("RetroDOS", 1280, 800, 0);
    g_ren = SDL_CreateRenderer(win, nullptr);
    initFont();

    std::vector<Game*> allShown;
    for (auto &g : g_games) if (g.found || g.dirOnly) allShown.push_back(&g);
    std::vector<Game*> shown;   // allShown filtered by the search text
    std::string search;
    int sel = 0, page = 0;
    const int PER_PAGE = 10; // 10/page: larger 28px rows (F1 text already said 每頁十款)
    // Rebuild the filtered list.  Any search change restarts selection
    // at the first match (page 1), so sel/page can never point past
    // the end of a shrunken list.
    // preserve=true (F5 rescan) keeps the selection on the same
    // game code instead of jumping back to the first row.
    auto refilter = [&](bool preserve = false) {
        std::string prevCode =
            preserve && !shown.empty() && sel < (int)shown.size()
                ? shown[sel]->code : "";
        shown.clear();
        // Empty search: only detected / dir-only games (clean menu).
        // Active search: ALSO surface supported-but-undetected games
        // as greyed hint entries.  Searching "air" used to show
        // 0 games when GAME\\AIR held only the placeholder, which
        // read as "AIR is not supported" instead of "not placed yet".
        std::string q = trim(search);
        for (auto &g : g_games) {
            if (q.empty() && !g.found && !g.dirOnly) continue;
            if (containsCI(g.code, q) || containsCI(g.zh, q) ||
                containsCI(g.title, q))
                shown.push_back(&g);
        }
        sel = 0;
        if (!prevCode.empty())
            for (int i = 0; i < (int)shown.size(); i++)
                if (ieq(shown[i]->code, prevCode.c_str())) { sel = i; break; }
    };
    refilter();
    // Restore last selection + scroll position (UX P0): by code
    // when that game is shown, else the saved index/page clamped.
    // (Dev hooks below may still override for screenshots.)
    if (!shown.empty()) {
        int restored = -1;
        if (!g_lastGame.empty())
            for (int i = 0; i < (int)shown.size(); i++)
                if (ieq(shown[i]->code, g_lastGame.c_str())) { restored = i; break; }
        if (restored < 0 && (g_lastIndex > 0 || g_lastPage > 0))
            restored = std::min(std::max(g_lastIndex,
                                         g_lastPage * PER_PAGE),
                                (int)shown.size() - 1);
        if (restored > 0) sel = restored;
    }
    // Dev/screenshot hooks (like RETRODOS_SCREEN): preset the search
    // text and selection so a screenshot can show a filtered menu or
    // page 2 without synthetic keystrokes.
    if (const char *s = getenv("RETRODOS_SEARCH")) { search = s; refilter(); }
    if (const char *s = getenv("RETRODOS_SEL")) {
        sel = atoi(s);
        sel = shown.empty() ? 0 : std::min(std::max(sel, 0), (int)shown.size() - 1);
    }
    Screen scr = SCR_MENU;
    if (const char *s = getenv("RETRODOS_SCREEN")) {
        if (!strcmp(s, "help")) scr = SCR_HELP;
        else if (!strcmp(s, "settings")) scr = SCR_SETTINGS;
    }
    int helpScroll = 0, setSel = 0;
    std::vector<std::string> midis = midiDevices();
    std::vector<std::string> midiIns = midiInDevices();
    bool running = true;
    int frames = 0;

    auto curGame = [&]() -> Game* { return shown.empty() ? nullptr : shown[sel]; };
    // Remember selection/scroll (UX P0).  Only real navigation,
    // launch and quit update it -- search typing resetting sel to
    // the first match must not overwrite the remembered game, and
    // a startup fallback row must not erase a now-missing game.
    // Writes are throttled (arrow-key repeat) and flushed before
    // launch and on exit.
    bool lastDirty = false;
    Uint64 lastChangeTick = 0;
    auto rememberSel = [&]() {
        if (Game *cg = curGame()) {
            g_lastGame = cg->code;
            g_lastIndex = sel;
            g_lastPage = sel / PER_PAGE;
            lastDirty = true;
            lastChangeTick = SDL_GetTicks();
        }
    };
    bool textInputOn = false;   // SDL text input (IME) only in the menu

    while (running) {
        // Keep IME/text-input active only while the menu is up, so
        // typing searches there but never leaks into help/settings.
        bool wantText = scr == SCR_MENU;
        if (wantText != textInputOn) {
            if (wantText) SDL_StartTextInput(win);
            else SDL_StopTextInput(win);
            textInputOn = wantText;
        }
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) running = false;
            // Mouse wheel flips a page in the menu (one notch = one
            // page, same as PgUp/PgDn); in help it scrolls lines.
            if (ev.type == SDL_EVENT_MOUSE_WHEEL && ev.wheel.y != 0) {
                if (scr == SCR_MENU && !shown.empty()) {
                    if (ev.wheel.y > 0) sel = std::max(0, sel - PER_PAGE);
                    else sel = std::min((int)shown.size() - 1, sel + PER_PAGE);
                    rememberSel();
                } else if (scr == SCR_HELP) {
                    helpScroll = std::max(0, helpScroll + (ev.wheel.y > 0 ? -3 : 3));
                }
                continue;
            }
            // Typed text (English or Chinese via IME) goes straight
            // into the menu search; no separate search mode to enter.
            if (ev.type == SDL_EVENT_TEXT_INPUT && scr == SCR_MENU) {
                if (ev.text.text && ev.text.text[0]) {
                    search += ev.text.text;
                    refilter();
                }
                continue;
            }
            if (ev.type != SDL_EVENT_KEY_DOWN) continue;
            SDL_Keycode k = ev.key.key;
            if (scr == SCR_MENU) {
                int selBefore = sel;
                // Esc clears an active search first; only a second
                // Esc (or Esc with no search) leaves the launcher.
                if (k == SDLK_ESCAPE) {
                    if (!search.empty()) { search.clear(); refilter(); }
                    else running = false;
                }
                else if (k == SDLK_BACKSPACE && !search.empty()) {
                    popUtf8(search); refilter();
                }
                else if (k == SDLK_F3) { g_lang = (g_lang + 1) % 3; saveSettings(); }
                else if (k == SDLK_F1) { scr = SCR_HELP; helpScroll = 0; }
                else if (k == SDLK_F5) {
                    // Rescan (UX P0 next step for missing files):
                    // re-detect media/engines/saves/Info/covers and
                    // stay on the same game; no reopen needed.
                    // Menu-only key; in-game F11 filter untouched.
                    detectGames();
                    clearCoverCache();
                    allShown.clear();
                    for (auto &gg : g_games)
                        if (gg.found || gg.dirOnly) allShown.push_back(&gg);
                    refilter(true);
                }
                else if (k == SDLK_F2 && curGame() && curGame()->found) { scr = SCR_SETTINGS; setSel = 0; midis = midiDevices(); midiIns = midiInDevices(); }
                else if (k == SDLK_UP && sel > 0) sel--;
                else if (k == SDLK_DOWN && sel + 1 < (int)shown.size()) sel++;
                else if (k == SDLK_PAGEUP && !shown.empty())
                    sel = std::max(0, sel - PER_PAGE);
                else if (k == SDLK_PAGEDOWN && !shown.empty())
                    sel = std::min((int)shown.size() - 1, sel + PER_PAGE);
                else if (k == SDLK_HOME && !shown.empty()) sel = 0;
                else if (k == SDLK_END && !shown.empty())
                    sel = (int)shown.size() - 1;
                else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) && curGame() && curGame()->found) {
                    // Flush the remembered selection before launch
                    // so returning (or reopening) stays in place.
                    rememberSel();
                    saveSettings();
                    lastDirty = false;
                    // Menu hide (Chang, 2026-12-15, same rule on
                    // all three Retro menus): SDL_HideWindow is
                    // async -- without SDL_SyncWindow the hide may
                    // not land before launchGame blocks waiting for
                    // the engine, leaving the menu stacked behind
                    // the game. Sync both ways.
                    SDL_HideWindow(win);
                    SDL_SyncWindow(win);
                    launchGame(*curGame());
                    SDL_ShowWindow(win);
                    SDL_SyncWindow(win);
                    SDL_RaiseWindow(win);
                    refreshSaveState(*curGame()); // 有存檔 may be new
                }
                if (sel != selBefore && k != SDLK_BACKSPACE &&
                    k != SDLK_ESCAPE)
                    rememberSel();
            } else if (scr == SCR_HELP) {
                if (k == SDLK_ESCAPE || k == SDLK_F1) scr = SCR_MENU;
                else if (k == SDLK_UP) helpScroll = std::max(0, helpScroll - 1);
                else if (k == SDLK_DOWN) helpScroll++;
            } else if (scr == SCR_SETTINGS) {
                Game *g = curGame();
                if (k == SDLK_ESCAPE || k == SDLK_F2) { saveSettings(); scr = SCR_MENU; }
                else if (k == SDLK_UP) setSel = std::max(0, setSel - 1);
                // 18 rows (MIDI In + 5 CRT + PAL engine row).
                else if (k == SDLK_DOWN)
                    setSel = std::min(17, setSel + 1);
                else if ((k == SDLK_LEFT || k == SDLK_RIGHT || k == SDLK_RETURN) && g) {
                    int dir = k == SDLK_LEFT ? -1 : 1;
                    if (setSel == 0) { g->music = (g->music + dir + 4) % 4;
                        g->sound = g->music == 2 ? 2 : g->music == 3 ? 1 : 0; }
                    else if (setSel == 1) {
                        int idx = 0;
                        // Substring setting (e.g. "SC-8850" in ini) must
                        // start cycling from the matched full-name
                        // device, not from index 0 (v1.41, same rule
                        // as launch fallback / engine sound.c).
                        for (int i = 0; i < (int)midis.size(); i++)
                            if (g->midi.empty() ? midis[i].empty()
                                                : containsCI(midis[i], g->midi)) {
                                idx = i; break;
                            }
                        idx = (idx + dir + (int)midis.size()) % (int)midis.size();
                        g->midi = midis[idx];
                    }
                    else if (setSel == 2) {
                        int idx = 0;
                        for (int i = 0; i < (int)midiIns.size(); i++)
                            if ((g->midiIn.empty() || ieq(g->midiIn, "None"))
                                    ? ieq(midiIns[i], "None")
                                    : containsCI(midiIns[i], g->midiIn)) {
                                idx = i; break;
                            }
                        idx = (idx + dir + (int)midiIns.size()) %
                              (int)midiIns.size();
                        g->midiIn = midiIns[idx];
                    }
                    else if (setSel == 3 && ieq(g->code, "PAL")) g->palMidiMode = (g->palMidiMode + dir + 3) % 3;
                    else if (setSel == 3) g->opl = !g->opl;
                    else if (setSel == 4) g->filter = (g->filter + dir + 6) % 6;
                    // CRT params under the filter row: percent rows
                    // step 10 within 0..100 (clamped, no wrap),
                    // mask/glow/vignette are plain toggles.
                    else if (setSel == 5)
                        g->crtScan = std::min(100, std::max(0, g->crtScan + dir * 10));
                    else if (setSel == 6)
                        g->crtCurve = std::min(100, std::max(0, g->crtCurve + dir * 10));
                    else if (setSel == 7) g->crtMask = !g->crtMask;
                    else if (setSel == 8) g->crtGlow = !g->crtGlow;
                    else if (setSel == 9) g->crtVignette = !g->crtVignette;
                    // Grouped order (UX P1): sound 0-3, display
                    // 4-10 (bezel moved up into display),
                    // controls 11-14, other 15-16.
                    else if (setSel == 10) g->bezel = (g->bezel + dir + 3) % 3;
                    else if (setSel == 11) g->pad = !g->pad;
                    else if (setSel == 12) g->cheat = !g->cheat;
                    else if (setSel == 13) g->dosv = !g->dosv;
                    else if (setSel == 14) g->mouse = !g->mouse;
                    else if (setSel == 15) { /* save path display only */ }
                    else if (setSel == 17 && ieq(g->code, "PAL"))
                        g->palEngine = !g->palEngine;
                    else if (setSel == 16 && k == SDLK_RETURN &&
                             !ieq(g->code, "PAL") && !ieq(g->code, "MAGIC2") && !ieq(g->code, "DFORCE") && !ieq(g->code, "UK")) {
                        // Call original SETUP if present in game dir.
                        // PAL excluded: INSTALL.EXE is Softstar's HD
                        // installer (BGI graphics, exits code 1 in an
                        // installed dir); PAL sound config is the F2
                        // music source row (synthesized SETUP.DAT).
                        const char *setups[] = {"SETUP.EXE", "INSTALL.EXE", "SETSOUND.EXE"};
                        for (auto s : setups)
                            if (fileExists(g_root + g->dir + "/" + s)) {
                                SDL_HideWindow(win);
                                SDL_SyncWindow(win);
                                launchGame(*g, s);
                                SDL_ShowWindow(win);
                                SDL_SyncWindow(win);
                                SDL_RaiseWindow(win);
                                break;
                            }
                    }
                    saveSettings();
                }
            }
        }
        page = shown.empty() ? 0 : sel / PER_PAGE;
        if (lastDirty && SDL_GetTicks() - lastChangeTick > 800) {
            saveSettings();
            lastDirty = false;
        }

        // ---- draw ---- (unified dark theme, see ui:: palette)
        fillRect(0, 0, 1280, 800, ui::BG);
        fillRect(0, 0, 1280, 66, ui::HEADER);
        fillRect(0, 66, 1280, 2, ui::ACCENT); // accent rule under header
        drawText("RetroDOS", 28, 10, 40, ui::ACCENT);
        drawText("v1.67", 28 + textWidth("RetroDOS ", 40), 24, 22, ui::FAINT);
        char pageBuf[96];
        int pages = shown.empty() ? 1 : (int)((shown.size() + PER_PAGE - 1) / PER_PAGE);
        snprintf(pageBuf, sizeof pageBuf, T("第 %d / %d 頁（%d 款）    F1 說明   F2 設定   繁體中文 · F3→English","Page %d / %d (%d games)    F1 Help   F2 Settings   English · F3→日本語","%d / %d ページ（%d 本）    F1 ヘルプ   F2 設定   日本語 · F3→繁體中文"),
                 page + 1, pages, (int)shown.size());
        drawText(pageBuf, 1280 - 28 - textWidth(pageBuf, 21), 22, 21, ui::MUTED);

        if (scr == SCR_HELP) {
            panel(24, 82, 1232, 668);
            int y = 98;
            const char **helpLines = g_lang == 2 ? HELP_LINES_JA
                                   : g_lang == 1 ? HELP_LINES_EN : HELP_LINES_ZH;
            int total = g_lang == 2 ? (int)(sizeof(HELP_LINES_JA) / sizeof(HELP_LINES_JA[0]))
                      : g_lang == 1 ? (int)(sizeof(HELP_LINES_EN) / sizeof(HELP_LINES_EN[0]))
                                    : (int)(sizeof(HELP_LINES_ZH) / sizeof(HELP_LINES_ZH[0]));
            helpScroll = std::min(helpScroll, std::max(0, total - 23));
            for (int i = helpScroll; i < total && y < 716; i++, y += 27)
                drawText(fitText(helpLines[i], 1160, i == 0 ? 26 : 20), 56, y,
                         i == 0 ? 26 : 20,
                         i == 0 ? ui::ACCENT : ui::TEXT);
            // scroll hint + position, bottom-right of the panel
            if (total > 23) {
                char sb[64];
                snprintf(sb, sizeof sb, "%d / %d", helpScroll + 1, total);
                drawText(sb, 1256 - 24 - textWidth(sb, 19), 718, 19, ui::FAINT);
            }
        } else if (allShown.empty() && trim(search).empty()) {
            panel(24, 82, 1232, 668);
            drawText(T("未偵測到遊戲檔案", "No game files detected", "ゲームファイルが見つかりません"),
                     60, 120, 36, ui::ACCENT);
            drawText(T("1. 把自備遊戲檔案放進 GAME\\<代號>\\（如 GAME\\PAL\\、GAME\\SWD2\\）",
                       "1. Put your own game files in GAME\\<CODE>\\ (e.g. GAME\\PAL\\)",
                       "1. ゲームファイルを GAME\\<コード>\\ に入れる（例 GAME\\PAL\\）"),
                     60, 196, 26, ui::TEXT);
            drawText(T("2. 放好按 F5 重新掃描（不必重開 RetroDOS）",
                       "2. Press F5 to rescan (no need to reopen)",
                       "2. F5 で再スキャン（再起動は不要）"),
                     60, 246, 26, ui::TEXT);
            drawText(T("3. 按 F1 看說明；也可以直接打字搜尋代號",
                       "3. Press F1 for help; or type to search",
                       "3. F1 でヘルプ表示。直接入力で検索もできます"),
                     60, 296, 26, ui::TEXT);
            drawWrapped(T("RetroDOS 是轉換工具，不含遊戲資產；偵測到主程式後，"
                          "遊戲會以「可玩」徽章出現在選單。",
                          "RetroDOS ships no game assets; detected games "
                          "appear in the menu with a Playable badge.",
                          "RetroDOS にゲーム資産は含まれません。検出された"
                          "ゲームは「プレイ可」バッジ付きで表示されます。"),
                        60, 366, 1100, 24, ui::MUTED, 36, 730);
        } else {
            // Search bar above the left list; typing anywhere in
            // the menu feeds it, so it is always visible as the hint.
            fillRect(24, 82, 560, 42, ui::PANEL2);
            strokeRect(24, 82, 560, 42, search.empty() ? ui::BORDER : ui::ACCENT);
            if (search.empty()) {
                drawText(T("搜尋：直接打字（中文名或代號，如 軒轅、swd）",
                           "Search: type a name or code (e.g. swd)",
                           "検索：名前かコードを入力（例 swd）"),
                         42, 91, 22, ui::FAINT);
            } else {
                drawText(fitText(std::string(T("搜尋：", "Search: ", "検索：")) + search + "_", 380, 22),
                         42, 91, 22, ui::ACCENT);
                char cnt[48];
                snprintf(cnt, sizeof cnt, T("%d 款，Esc 清除", "%d games, Esc clears", "%d 本、Esc でクリア"), (int)shown.size());
                drawText(cnt, 584 - 16 - textWidth(cnt, 19), 93, 19, ui::MUTED);
            }
            if (shown.empty()) {
                panel(24, 134, 560, 616);
                drawText(T("沒有符合的遊戲", "No matching games", "一致するゲームがありません"), 52, 164, 30, ui::ACCENT);
                drawWrapped(T("換個中文名或代號試試，或按 Backspace 刪字、Esc 清除搜尋回到全部遊戲。",
                              "Try another name or code, or Backspace / Esc to clear the search.",
                              "別の名前かコードを試すか、Backspace／Esc で検索をクリアしてください。"),
                            52, 216, 504, 23, ui::TEXT, 33, 730);
                panel(608, 82, 648, 668);
                drawText("—", 608 + (648 - textWidth("—", 30)) / 2, 380, 30, ui::FAINT);
            } else {
            Game *g = curGame();
            // Left list: Chinese title primary (28px), status
            // badge text at the row's right (dot kept as a colour
            // supplement), player-language sub-line below.
            panel(24, 134, 560, 616);
            const int rowH = 60;
            for (int i = 0; i < PER_PAGE; i++) {
                int idx = page * PER_PAGE + i;
                if (idx >= (int)shown.size()) break;
                Game *it = shown[idx];
                int y = 142 + i * rowH;
                if (idx == sel) {
                    fillRect(32, y - 2, 544, rowH - 4, ui::SEL_BG);
                    fillRect(32, y - 2, 5, rowH - 4, ui::ACCENT);
                    strokeRect(32, y - 2, 544, rowH - 4, ui::ACCENT);
                }
                GameStatus st = gameStatus(*it);
                SDL_Color stCol = st == GS_PLAYABLE ? ui::OK
                                : st == GS_PAUSED   ? ui::FAINT
                                                    : ui::WARN;
                statusDot(58, y + 17, 5, stCol);
                const char *badge = statusLabel(st);
                int badgeW = textWidth(badge, 18) + 22;
                int badgeX = 568 - badgeW;
                fillRect(badgeX, y + 1, badgeW, 27, ui::PANEL2);
                strokeRect(badgeX, y + 1, badgeW, 27, stCol);
                drawText(badge, badgeX + (badgeW - textWidth(badge, 18)) / 2,
                         y + 5, 18, stCol);
                drawText(fitText(it->zh, badgeX - 78 - 10, 28), 78, y, 28,
                         it->found && st != GS_PAUSED ? ui::TEXT : ui::DIM);
                drawText(fitText(playerSubLine(*it), 478, 18), 78, y + 35, 18,
                         st == GS_PLAYABLE ? ui::MUTED : ui::WARN);
            }
            // Page-position track on the list's right edge.
            if (pages > 1) {
                fillRect(572, 142, 4, 596, ui::PANEL2);
                int thumbH = std::max(40, 596 * PER_PAGE / (int)shown.size());
                int thumbY = 142 + (596 - thumbH) * page / std::max(1, pages - 1);
                fillRect(572, thumbY, 4, thumbH, ui::ACCENT);
            }
            // Right cover + info: cover shrunk to the top ~1/3,
            // then title/meta and a three-line detail (status and
            // next step / music and saves / small path line).
            panel(608, 82, 648, 668);
            fillRect(640, 106, 584, 300, ui::PANEL2);
            strokeRect(640, 106, 584, 300, ui::BORDER);
            SDL_Texture *cov = coverFor(*g);
            if (cov) {
                float tw = 0, th = 0; SDL_GetTextureSize(cov, &tw, &th);
                float scale = std::min(440.0f / tw, 276.0f / th);
                SDL_FRect dst = {640 + (584 - tw * scale) / 2,
                                 106 + (300 - th * scale) / 2,
                                 tw * scale, th * scale};
                SDL_RenderTexture(g_ren, cov, NULL, &dst);
                strokeRect((int)dst.x, (int)dst.y, (int)dst.w, (int)dst.h,
                           ui::BORDER);
            } else {
                // No cover yet: name the slot instead of a blank box.
                std::string ph = fitText(g->zh, 540, 34);
                drawText(ph, 640 + (584 - textWidth(ph, 34)) / 2, 214, 34,
                         ui::DIM);
                std::string slot = std::string(T("封面：Info\\", "Cover: Info\\", "カバー：Info\\")) + g->code + ".jpg";
                drawText(slot, 640 + (584 - textWidth(slot, 19)) / 2, 266, 19,
                         ui::FAINT);
            }
            // Chinese name primary; Info title (when it differs),
            // year and company follow as muted meta.
            drawText(fitText(g->zh, 584, 36), 640, 420, 36, ui::ACCENT);
            std::string meta;
            if (g->hasInfo && !g->title.empty() && g->title != g->zh)
                meta = g->title;
            std::string yr = g->hasInfo && !g->infoYear.empty() ? g->infoYear
                                                                : g->year;
            if (!yr.empty() && yr.find_first_not_of(" —") != std::string::npos)
                meta += (meta.empty() ? "" : "  ·  ") + trim(yr);
            if (g->hasInfo && !g->company.empty())
                meta += (meta.empty() ? "" : "  ·  ") + g->company;
            if (meta.empty()) meta = g->code;
            drawText(fitText(meta, 584, 21), 640, 464, 21, ui::MUTED);
            // Three-line detail.
            GameStatus gst = gameStatus(*g);
            SDL_Color gstCol = gst == GS_PLAYABLE ? ui::OK
                             : gst == GS_PAUSED   ? ui::FAINT
                                                  : ui::WARN;
            std::string line1, line2, line3;
            std::string dispDir = g->dir;
            for (auto &ch : dispDir) if (ch == '/') ch = '\\';
            if (gst == GS_PLAYABLE && ieq(g->code, "BUBBLE")) {
                line1 = std::string(statusLabel(gst)) +
                        T(" · Enter 啟動（Ctrl+Tab 殼）",
                          " - Enter to launch (Ctrl+Tab shell)",
                          " · Enter で起動（Ctrl+Tab シェル）");
                line2 = T("FM 預設；MIDI 在殼 SOUND 指定裝置才輸出",
                          "FM default; MIDI only when set in shell SOUND",
                          "FM 標準。MIDI はシェル SOUND で機器指定時のみ");
                line3 = dispDir + "\\" + g->program;
            } else if (gst == GS_PLAYABLE) {
                line1 = std::string(statusLabel(gst)) +
                        T(" · Enter 啟動（F2 設定）",
                          " - Enter to launch (F2 settings)",
                          " · Enter で起動（F2 設定）");
                line2 = std::string(T("音樂：", "Music: ", "音楽：")) + musicLabel(*g) +
                        T("（F2 可改） · 存檔：saves\\", " (F2) - Saves: saves\\", "（F2 で変更） · セーブ：saves\\") +
                        g->code + "\\" +
                        (g->hasSave ? T("（有存檔）", " (has save)", "（セーブあり）")
                                    : T("（尚無存檔）", " (no save yet)", "（セーブなし）"));
                line3 = dispDir + "\\" + g->program;
            } else if (gst == GS_MISSING) {
                line1 = std::string(statusLabel(gst)) +
                        T(" — 下一步", " - next step", " — 次の手順");
                line2 = std::string(T("把自備檔案放進 GAME\\",
                                      "Put your own files in GAME\\",
                                      "ファイルを GAME\\")) +
                        g->code +
                        T("\\，放好按 F5 重新掃描",
                          "\\, then press F5 to rescan",
                          "\\ に入れて F5 で再スキャン");
                line3 = std::string(T("需要檔案 ", "Needs file ", "必要なファイル ")) + g->detect +
                        T("（該層或子資料夾皆可） · 路徑 GAME\\",
                          " - path GAME\\",
                          "（この階層かサブフォルダ） · パス GAME\\") +
                        g->code + "\\" + g->detect;
            } else if (gst == GS_PAUSED) {
                line1 = std::string(statusLabel(gst)) +
                        T(" — 目前暫停支援，見 F1 說明",
                          " - support paused, see F1",
                          " — 現在サポート一時停止、F1 参照");
                line2 = std::string(T("音樂：", "Music: ", "音楽：")) + musicLabel(*g) +
                        T(" · 存檔：saves\\", " - Saves: saves\\", " · セーブ：saves\\") + g->code +
                        "\\" + (g->hasSave ? T("（有存檔）", " (has save)", "（セーブあり）") : "");
                line3 = dispDir + "\\" + g->detect;
            } else { // not ready: say why, honestly
                line1 = std::string(statusLabel(gst)) + " — " +
                        (g->mixedAngel
                             ? T("目錄混入天使帝國2檔案（見下方）",
                                 "Angel 2 files mixed in (below)",
                                 "天使帝國2のファイルが混在（下記参照）")
                         : g->peShadow
                             ? T("主程式被 Windows 引擎覆蓋（見下方）",
                                 "Program overwritten by engine (below)",
                                 "プログラムがエンジンで上書き（下記参照）")
                         : ieq(g->code, "FD2")
                             ? T("此款目前未就緒，引擎未隨包",
                                 "Not ready; engine not shipped",
                                 "未対応。エンジンは同梱されていません")
                             : std::string(T("找不到引擎 engines\\",
                                             "Engine missing: engines\\",
                                             "エンジンがありません engines\\")) +
                                   g->engine +
                                   T("，請套用最新更新包",
                                     "; apply the latest update",
                                     "。最新アップデートを適用してください"));
                line2 = std::string(T("放好／修好後按 F5 重新掃描",
                                      "Fix it, then press F5 to rescan",
                                      "直したら F5 で再スキャン"));
                line3 = dispDir + "\\" + g->detect;
            }
            drawText(fitText(line1, 584, 22), 640, 498, 22, gstCol);
            drawText(fitText(line2, 584, 21), 640, 528, 21, ui::TEXT);
            drawText(fitText(line3, 584, 17), 640, 556, 17, ui::FAINT);
            std::string hint = g->mixedAngel
                ? std::string(T("GAME\\ANGEL\\ 裡混入了天使帝國2的檔案（AG2.JS3 或二代 GO.EXE）。"
                  "兩代都有同名 GO.EXE，混放會覆蓋一代的 GO.EXE，點一代卻進二代畫面。"
                  "請把 GAME\\ANGEL\\ 清空，只放天使帝國1的檔案（U.EXE、TITL.EXE、GO.EXE 等），"
                  "二代檔案請改放 GAME\\ANGEL2\\，放好按 F5 重新掃描。",
                  "Angel Empire 2 files are mixed into GAME\\ANGEL\\. "
                  "Both games have a GO.EXE, so mixing overwrites the first game. "
                  "Empty GAME\\ANGEL\\, put only Angel Empire 1 files there, "
                  "move the second game to GAME\\ANGEL2\\, then press F5.",
                  "GAME\\ANGEL\\ に天使帝國2のファイルが混ざっています。"
                  "両作とも GO.EXE があるため混在すると上書きされます。"
                  "GAME\\ANGEL\\ を空にして1のファイルだけ入れ、"
                  "2は GAME\\ANGEL2\\ へ移して F5 を押してください。"))
                : g->peShadow
                ? std::string("GAME\\") + g->code + "\\" + g->detect +
                  T(" 目前是 Windows 版 RetroDOS 引擎，不是 DOS 遊戲主程式"
                  "（同名覆蓋：引擎應放在 engines\\，不要解壓到遊戲目錄）。"
                  "請從你原始的遊戲副本還原 DOS 版 ",
                  " is currently the Windows RetroDOS engine, not the DOS game program. "
                  "Restore the DOS version of ",
                  " は現在 Windows 版エンジンで、DOS ゲーム本体ではありません。"
                  "元のゲームから DOS 版の ") + g->detect +
                  T(" 到 GAME\\", " into GAME\\", " を GAME\\") + g->code +
                  T("\\，放好按 F5 重新掃描。", "\\, then press F5.",
                    "\\ に戻して F5 を押してください。")
                : "";
            drawWrapped(!hint.empty() ? hint
                        : g->hasInfo && !g->desc.empty() ? g->desc
                        : gst == GS_MISSING
                            ? T("放好檔案後按 F5，不必重開 RetroDOS；"
                                "不要只放未解壓的 zip，也不要只放空目錄。",
                                "Press F5 after placing files; no reopen "
                                "needed. Do not leave only a zip.",
                                "ファイルを入れたら F5。再起動は不要です。"
                                "zip のままや空フォルダだけでは検出されません。")
                            : T("以下無介紹", "No description.", "説明はありません。"),
                        640, 590, 584, 23,
                        ui::TEXT, 31, 744);
            }
        }

        if (scr == SCR_SETTINGS && curGame()) {
            Game *g = curGame();
            // Dim the menu behind the settings card (same theme).
            SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_BLEND);
            fillRect(0, 0, 1280, 800, {8, 9, 12, 195});
            SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_NONE);
            panel(180, 82, 920, 668);
            std::string setTitle = std::string(T("設定 — ","Settings — ","設定 — ")) + g->zh;
            drawText(fitText(setTitle, 760, 28), 220, 104, 28, ui::ACCENT);
            drawText(g->code, 220 + textWidth(fitText(setTitle, 760, 28), 28) + 16,
                     112, 21, ui::FAINT);
            // PAL INSTALL.EXE is the HD installer, not a setup; F2 covers it.
            bool hasSetup = !ieq(g->code, "PAL") && !ieq(g->code, "MAGIC2") && !ieq(g->code, "DFORCE") && !ieq(g->code, "UK") && !ieq(g->code, "RS2") && !ieq(g->code, "SNOW") && !ieq(g->code, "DAWNRAID") &&
                            (fileExists(g_root + g->dir + "/SETUP.EXE") ||
                            fileExists(g_root + g->dir + "/INSTALL.EXE") ||
                            fileExists(g_root + g->dir + "/SETSOUND.EXE"));
            std::string rows[18] = {
                std::string(T("音樂來源：","Music source: ","音楽ソース：")) + musicName(g->music),
                std::string(T("MIDI 輸出裝置：","MIDI output device: ","MIDI 出力機器：")) + (g->midi.empty() ? T("（系統預設）","(system default)","（システム標準）") : g->midi),
                std::string(T("MIDI 輸入裝置（鍵盤）：","MIDI input device (keyboard): ","MIDI 入力機器（キーボード）：")) +
                    ((g->midiIn.empty() || ieq(g->midiIn, "None"))
                         ? T("None（預設，不開啟）","None (default, off)","None（標準、オフ）")
                         : g->midiIn),
                ieq(g->code, "PAL") ? std::string(T("仙劍 MIDI 模式：","PAL MIDI mode: ","仙劍 MIDI モード：")) + (g->palMidiMode == 0 ? T("GS（SC-8850 原版，預設）","GS (SC-8850 original, default)","GS（SC-8850 オリジナル、標準）") : g->palMidiMode == 1 ? T("GM（通用音源）","GM (general)","GM（汎用音源）") : T("MT-32（實驗，音色不對應）","MT-32 (experimental)","MT-32（実験的）")) + T("（音樂來源選 OPL 時為內建 FM 對照）"," (OPL source uses built-in FM)","（OPL 選択時は内蔵 FM）") : std::string(T("OPL 音色：","OPL voicing: ","OPL 音色：")) + oplName(g->opl),
                std::string(T("預設濾鏡：","Default filter: ","標準フィルター：")) + FILTERS[g->filter],
                // CRT params (indented under filter; reference-style
                // defaults 60% / 30% / on / on / on).
                std::string(T("  CRT 掃描線強度：","  CRT scanlines: ","  CRT 走査線：")) + std::to_string(g->crtScan) +
                    T("%（0-100，←→ 每步 10；濾鏡選 CRT 時生效）","% (0-100, Left/Right step 10; CRT filter only)","%（0-100、←→ 10刻み。CRT フィルター時のみ）"),
                std::string(T("  CRT 曲率：","  CRT curvature: ","  CRT 曲率：")) + std::to_string(g->crtCurve) +
                    T("%（0-100，←→ 每步 10）","% (0-100, Left/Right step 10)","%（0-100、←→ 10刻み）"),
                std::string(T("  CRT 磷光罩：","  CRT phosphor mask: ","  CRT 蛍光マスク：")) + (g->crtMask ? T("開","On","オン") : T("關","Off","オフ")),
                std::string(T("  CRT 輝光：","  CRT glow: ","  CRT グロー：")) + (g->crtGlow ? T("開","On","オン") : T("關","Off","オフ")),
                std::string(T("  CRT 暗角：","  CRT vignette: ","  CRT 周辺減光：")) + (g->crtVignette ? T("開","On","オン") : T("關","Off","オフ")),
                std::string(T("全螢幕邊條：","Fullscreen bezel: ","全画面ベゼル：")) + (g->bezel == 0 ? T("關","Off","オフ") : g->bezel == 1 ? T("咖啡純色","Coffee solid","コーヒー単色") : T("自備圖","Custom art","自作画像")) +
                    T("（Alt+Enter 全螢幕；中央 4:3 兩側補色"," (Alt+Enter fullscreen; sides filled around 4:3","（Alt+Enter 全画面。中央 4:3 の両側を補色") +
                    (ieq(g->code, "PAL") ? T("，自備圖放 Info\\PAL-left.jpg / -right.jpg）",", art in Info\\PAL-left.jpg / -right.jpg)","、画像は Info\\PAL-left.jpg / -right.jpg）") : T("，自備圖僅試點 PAL）",", custom art PAL pilot only)","、自作画像は PAL のみ）")),
                std::string(T("手把語意鍵 (XInput)：","Gamepad (XInput): ","パッド (XInput)：")) + (g->pad ? T("開","On","オン") : T("關","Off","オフ")),
                std::string(T("金手指 (RT/LT)：","Cheats (RT/LT): ","チート (RT/LT)：")) + (g->dosv ? T("停用（DOS/V 開啟中）","Off (DOS/V on)","オフ（DOS/V オン中）") : g->cheat ? T("開","On","オン") : T("關","Off","オフ")),
                std::string(T("DOS/V 日文字型 L1：","DOS/V Japanese font L1: ","DOS/V 日本語フォント L1：")) + (g->dosv ? T("開（停金手指；字型自備 FONT.DAT/JIS.FNT）","On (cheats off; bring FONT.DAT/JIS.FNT)","オン（チート無効。FONT.DAT/JIS.FNT は各自用意）") : T("關（預設；日文圖形模式遊戲用）","Off (default; for Japanese graphics-mode games)","オフ（標準。日本語グラフィックモード用）")),
                (mouseClass(g->code) == 1
                    ? std::string(T("滑鼠（原版 INT33，強化停用）：","Mouse (original INT33): ","マウス（元の INT33）：")) + (g->mouse ? T("開","On","オン") : T("關","Off","オフ"))
                 : mouseClass(g->code) == 0
                    ? std::string(T("滑鼠強化（相對方向+按鈕鍵）：","Mouse assist (relative + buttons): ","マウス補助（相対＋ボタン）：")) + (g->mouse ? T("開","On","オン") : T("關","Off","オフ"))
                 : ieq(g->code, "PEVIL")
                    ? std::string(T("滑鼠：原版無，強化未支援","Mouse: none in original","マウス：原作になし"))
                    : std::string(T("滑鼠操控：","Mouse control: ","マウス操作：")) + (g->mouse ? T("開","On","オン") : T("關","Off","オフ")) + T("（暫停，未同步）"," (paused)","（一時停止）")),
                std::string(T("存檔位置：saves\\","Saves: saves\\","セーブ先：saves\\")) + g->code + T("\\（與原版分離，啟動前驗證可寫）","\\ (separate from original)","\\（原作と分離）"),
                std::string(T("呼叫原版 SETUP","Run original SETUP","元の SETUP を実行")) + (hasSetup ? T("（Enter 執行）"," (Enter)","（Enter で実行）") :
                    ieq(g->code, "PAL") ? T("（仙劍請用上方 F2 音樂來源）"," (use F2 music source above)","（上の F2 音楽ソースを使用）") : T("（此遊戲目錄無 SETUP）"," (no SETUP in game folder)","（このフォルダに SETUP なし）")),
                ieq(g->code, "PAL")
                    ? std::string(T("仙劍引擎：","PAL engine: ","仙劍エンジン：")) +
                      (g->palEngine ? "SDLPAL"
                                    : "pal1.exe")
                    : std::string(T("仙劍引擎：—（僅 PAL）","PAL engine: - (PAL only)","仙劍エンジン：—（PAL のみ）")),
            };
            // Grouped rows (UX P1): sound 0-3, display 4-10,
            // controls 11-14, other 15-16.  A dot marks rows
            // changed from their defaults.
            const int rowCount = 18;
            const int rowFont = 19;
            bool changed[18] = {
                g->music != 0,
                !g->midi.empty(),
                !(g->midiIn.empty() || ieq(g->midiIn, "None")),
                ieq(g->code, "PAL") ? g->palMidiMode != 0 : g->opl != 0,
                g->filter != 0,
                g->crtScan != 60,
                g->crtCurve != 30,
                g->crtMask != 1,
                g->crtGlow != 1,
                g->crtVignette != 1,
                g->bezel != 1,
                g->pad != 1,
                g->cheat != 1,
                g->dosv != 0,
                g->mouse != 1,
                false, false, ieq(g->code, "PAL") && g->palEngine != 1,
            };
            int y = 140;
            for (int i = 0; i < rowCount; i++) {
                const char *group = i == 0  ? T("聲音", "Sound", "サウンド")
                                  : i == 4  ? T("畫面", "Display", "画面")
                                  : i == 11 ? T("操作", "Controls", "操作")
                                  : i == 15 ? T("其他", "Other", "その他")
                                            : nullptr;
                if (group) {
                    drawText(group, 220, y, 16, ui::ACCENT);
                    fillRect(220 + textWidth(group, 16) + 12, y + 9,
                             840 - textWidth(group, 16) - 12, 1, ui::BORDER);
                    y += 21;
                }
                if (i == setSel) {
                    fillRect(204, y - 2, 872, 24, ui::SEL_BG);
                    fillRect(204, y - 2, 5, 24, ui::ACCENT);
                    strokeRect(204, y - 2, 872, 24, ui::ACCENT);
                }
                if (changed[i])
                    statusDot(218, y + 11, 4, ui::ACCENT);
                drawText(fitText(rows[i], 790, rowFont),
                         232, y, rowFont, i == setSel ? ui::ACCENT : ui::TEXT);
                // Pick-from-a-list affordance (Chang 2026-12-15):
                // changeable rows show Left/Right cyclers, no typing.
                if (i == setSel && (i < 15 || i == 17))
                    drawText("‹  ›", 1032, y, rowFont, ui::ACCENT);
                y += 21;
            }
            fillRect(220, y + 6, 840, 1, ui::BORDER);
            // F2 vs original SETUP: division of labour + DMA/IRQ advice,
            // so players entering SETUP know what values to pick.
            SDL_Color noteHi = ui::OK;
            int ny = y + 14;
            drawText(T("日常設定用 F2 即可；小點＝已改過（非預設）。",
                       "Everyday settings live here; a dot means changed.",
                       "日常設定はここで完結。小さな点＝変更済み。"), 220, ny, 17, noteHi);
            drawText(T("↑↓ 選擇，←→ 變更，Esc / F2 儲存返回",
                       "Up/Down select, Left/Right change, Esc/F2 save and back",
                       "↑↓ 選択、←→ 変更、Esc／F2 保存して戻る"),
                     220, ny + 24, 17, ui::FAINT);
        }

        fillRect(0, 758, 1280, 42, ui::HEADER);
        fillRect(0, 758, 1280, 1, ui::BORDER);
        {
            const char *foot = T(
                "↑↓ 選擇   PgUp/PgDn 翻頁   打字搜尋   Enter 啟動   F1 說明   F2 設定   繁體中文 · F3→English   F5 重新掃描   Esc 清除／離開",
                "Up/Down   PgUp/PgDn page   type to search   Enter launch   F1 Help   F2 Settings   English · F3→日本語   F5 Rescan   Esc clear/quit",
                "↑↓ 選択   PgUp/PgDn ページ   入力で検索   Enter 起動   F1 ヘルプ   F2 設定   日本語 · F3→繁體中文   F5 再スキャン   Esc クリア／終了");
            drawText(foot, (1280 - textWidth(foot, 20)) / 2, 768, 20, ui::MUTED);
        }
        SDL_RenderPresent(g_ren);

        if (!screenshot.empty() && ++frames >= 3) {
            SDL_Surface *shot = SDL_RenderReadPixels(g_ren, NULL);
            if (shot) { SDL_SaveBMP(shot, screenshot.c_str()); SDL_DestroySurface(shot); }
            running = false;
        }
        SDL_Delay(16);
    }
    if (lastDirty) saveSettings(); // remembered selection on quit
    SDL_DestroyRenderer(g_ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
