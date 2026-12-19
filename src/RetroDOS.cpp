// RetroDOS v1.65 -- unified DOS recompilation launcher (ScummVM-style).
// F-key sync 2026-12-19 (same on all Retro menus): F1 Assist,
// F2 Settings, F3 Language, F4 Help, F5 Rescan.  With no games
// detected at startup the Assist screen opens straight away
// (RETRODOS_SCREEN overrides).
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
// (list 28px, 10 per page -- matches the F4 help text), F4/F2 restyled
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
// menu (left list / right cover+info), F1 Assist, F4 help,
// F2 per-game settings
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
#include <direct.h>
#else
#include <unistd.h>
#include <sys/stat.h>
#include <limits.h>
#include <sys/wait.h>
#include <signal.h>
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
// Engine logs may be UTF-8 (our engines) or the system ANSI codepage
// (cmd.exe error text is Big5/cp950 on Chang's Windows -- LEGEND
// report 2026-12-17: the dialog showed the cp950 line as mojibake
// because msgBoxUtf8 reinterpreted it as UTF-8).  Validate UTF-8;
// if invalid, convert from the ANSI codepage so the tail is readable.
static std::string logTailUtf8(const std::string &in, UINT codepage = CP_ACP) {
    if (in.empty()) return in;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                in.c_str(), (int)in.size(), NULL, 0);
    if (n > 0) return in; // already valid UTF-8
    // PC-98 guest console output is Shift-JIS: converting it with the
    // system ANSI codepage (cp950) garbles every Japanese line, so the
    // caller passes 932 for PC-98 engines (MACROSS log, 2026-12-17).
    n = MultiByteToWideChar(codepage, 0, in.c_str(), (int)in.size(),
                            NULL, 0);
    if (n <= 0) return in;
    std::vector<wchar_t> w(n);
    MultiByteToWideChar(codepage, 0, in.c_str(), (int)in.size(),
                        w.data(), n);
    int m = WideCharToMultiByte(CP_UTF8, 0, w.data(), n, NULL, 0,
                                NULL, NULL);
    if (m <= 0) return in;
    std::string out(m, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), n, out.data(), m,
                        NULL, NULL);
    return out;
}
// cmd.exe is picky about forward slashes in a batch-file path and
// about /c quote stripping (see launchGame).  Normalise to
// backslashes for anything handed to cmd.exe.
static std::string winPath(std::string p) {
    for (auto &c : p) if (c == '/') c = '\\';
    return p;
}
#endif

struct Game {
    const char *code;      // RICH2
    const char *zh;        // 中文名稱
    const char *year;
    const char *detect;    // SS.EXE
    const char *engine;    // engines/rich2.exe
    const char *program;   // guest entry program
    const char *platform = "DOS"; // DOS / PC98 (merged GUI, GameDB platform)
    const char *musicProfile = "FM"; // FM / MT32 / GM / GS per-game original source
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
static int g_lang = 0;
// 0 zh-TW, 1 English (F3 toggles, RetroDOS.ini [RetroDOS] Language=)
// Last menu selection (UX P0): code is the robust key, index/page
// are the scroll-position fallback when that game is not shown.
static std::string g_lastGame;
static int g_lastIndex = 0, g_lastPage = 0;
static const char *T(const char *zh, const char *en) { return g_lang ? en : zh; }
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
    {"TOUGH",   "格鬥悍將",           "1995", "TOUGH.EXE",  "tough.exe",  "TOUGH.EXE", "DOS", "GM"},
    {"LEGEND",  "金庸群俠傳",         "1996", "Z.COM",      "legend.bat", "Z.COM", "DOS", "GM"},
    // --- PC-98 (merged 2026-12-16: RetroDOS swallows RetroPC98;
    // same GUI/GameDB/輔助, platform field distinguishes.
    // Code collisions get a P suffix: KOUKAI2P/PM2P vs DOS ones.
    {"TMIX",    "突擊美少女",         "1994", "TM.EXE",     "tmix.exe",   "TM.EXE", "PC98", "FM"},
    {"RUSTY",   "Rusty",              "1993", "BOOT.COM",   "rusty.exe",  "BOOT.COM", "PC98", "FM"},
    {"KOUKAI1", "大航海時代1",        "1990", "KOEI.COM",   "koukai1.exe","KOEI.COM", "PC98", "FM"},
    {"KOUKAI2P","大航海時代2",        "1993", "KOUKAI2.COM","koukai2.exe","KOUKAI2.COM", "PC98", "FM"},
    {"PM2P",    "美少女夢工場2",      "1993", "PM2.EXE",    "pm2.exe",    "PM2.EXE", "PC98", "MT32"},
    {"PD2D",    "POWER DoLLS 2 DASH", "1996", "PD2SHELL.EXE","pd2d.exe",  "PD2SHELL.EXE", "PC98", "FM"},
    {"TAIKOU2", "太閤立志傳2",        "1995", "TAIKOU2.COM","taikou2.exe","TAIKOU2.COM", "PC98", "FM"},
    {"TEK",     "提督之決斷",         "1994", "RENMAIN.EXE","tek.exe",    "RENMAIN.EXE", "PC98", "FM"},
    {"LIBERTY", "獨立戰爭",           "1994", "LIBERTY.COM","liberty.exe","LIBERTY.COM", "PC98", "FM"},
    {"KHAN",    "成吉思汗",           "1987", "AOKI.COM",   "khan.exe",   "AOKI.COM", "PC98", "FM"},
    {"BANDIT",  "水滸傳・天命之誓",   "1995", "KOEI.COM",   "bandit.exe", "KOEI.COM", "PC98", "FM"},
    {"MACROSS", "超時空要塞",         "1995", "SKULL_CD.EXE","macross.exe","SKULL_CD.EXE", "PC98", "FM"},
    {"SAN",     "三國志 Ver.2",       "1990", "SANMAIN.EXE","san.exe",    "SANMAIN.EXE", "PC98", "FM"},
    {"KOURYUUKI","項劉記",            "1994", "KANSO.COM",  "kouryuuki.exe","KANSO.COM", "PC98", "FM"},
    {"MAHJONG", "麻雀大會",           "—   ", "MAHJONG.FDI","mahjong.exe","", "PC98", "FM"},
};
static const char *FILTERS[] = {"Original","xBRZ","hqx","Super Eagle","CRT","ScaleFX"};
static const char *SOUNDS[] = {"OPL (FM)","Sound Blaster","MIDI"};
static const char *MUSICS[] = {"自動（依遊戲原音源）","OPL FM（RIX）","MIDI 外接音源（GM/GS）","Sound Blaster","MT-32 模擬（munt，自備 ROM）"};
static const char *OPLS[] = {"預設音色","柔和（oversampling，引擎支援時）"};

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
// Paused set mirrors the support list (paused, not deleted);
// FD2 was abandoned (DOS/4GW) and its engine does not ship, so it
// shows as "not ready" even when media is present.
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
    case GS_PLAYABLE: return T("可玩", "Playable");
    case GS_MISSING:  return T("缺媒體", "Missing files");
    case GS_PAUSED:   return T("暫停", "Paused");
    default:          return T("還不能玩", "Not playable yet");
    }
}
// Music route in player language, from the current F2 setting
// ("auto" does not claim a route the game may not have).
static const char *musicLabel(const Game &g) {
    switch (g.music) {
    case 2: return T("MIDI 外接", "External MIDI");
    case 1: return "FM";
    case 3: return "Sound Blaster";
    case 4: return T("MT-32 模擬", "MT-32 emu");
    default: return T("音樂自動", "Music auto");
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
    add(g.platform);
    add(musicLabel(g));
    if (g.hasSave) add(T("有存檔", "Has save"));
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
static void saveSettings();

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
        if (ieq(cur, "RetroDOS") && k == "Language") g_lang = (v == "en" || v == "1") ? 1 : 0;
        else if (ieq(cur, "RetroDOS") && k == "LastGame") g_lastGame = v;
        else if (ieq(cur, "RetroDOS") && k == "LastIndex") g_lastIndex = std::max(0, atoi(v.c_str()));
        else if (ieq(cur, "RetroDOS") && k == "LastPage") g_lastPage = std::max(0, atoi(v.c_str()));
        for (auto &g : g_games) if (ieq(cur, g.code)) {
            if (k == "Sound") { g.sound = atoi(v.c_str());
                g.music = g.sound == 2 ? 2 : g.sound == 1 ? 3 : 0; }
            else if (k == "Music") g.music = std::min(4, std::max(0, atoi(v.c_str())));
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
            g_lang ? "en" : "zh-TW", g_lastGame.c_str(), g_lastIndex, g_lastPage);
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
                                std::string &outDir,
                                const char *skipPlat = "") {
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
        // Merged GUI: never cross-detect the other platform's
        // subtree (DOS PM2 must not claim GAME/pc98/PM2P/PM2.EXE).
        if (ieq(rel, "GAME") && skipPlat[0] && ieq(e, skipPlat)) continue;
        std::string sub = rel + "/" + e;
        if (dirExists(g_root + sub) &&
            findDetectRecursive(sub, detect, code, depth - 1, outDir, skipPlat))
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
        g.engineFound = fileExists(g_root + "engines/" +
            (ieq(g.platform, "PC98") ? "pc98/" : "dos/") + g.engine) ||
            fileExists(g_root + "engines/" + g.engine);
        refreshSaveState(g);
        // Primary layout: GAME/<CODE>/ (root stays clean).  Legacy
        // root-level <CODE>/ still detected for migration.  Both are
        // searched recursively (extra unzip nesting is common).
        std::string plat = ieq(g.platform, "PC98") ? "pc98" : "dos";
        // New layout GAME/<platform>/<CODE>/ first (same game, both
        // platforms: GAME/dos/KOUKAI vs GAME/pc98/KOUKAI1); old
        // GAME/<CODE>/ and root <CODE>/ still read, never blocked.
        std::string tops[] = {"GAME/" + plat + "/" + g.code,
                              std::string("GAME/") + g.code, g.code};
        for (auto &top : tops) {
            std::string dir;
            if (dirExists(g_root + top) &&
                findDetectRecursive(top, g.detect, g.code, 4, dir)) {
                g.found = true; g.dir = dir; break;
            }
        }
        if (!g.found && ieq(g.platform, "PC98")) {
            // PC-98 media: F1 Assist extracts FDI/HDI/HDM/D88 to real files
            // in GAME/pc98/<CODE>/ (found by detect file above, engine
            // reads the extracted folder); old folders still holding
            // whole images also count as found (engine merges A/B
            // images itself); media present = launch.
            for (auto &top : tops) {
                if (!dirExists(g_root + top)) continue;
                for (auto &e : listEntries(g_root + top)) {
                    std::string u = e;
                    for (auto &c : u) c = toupper((unsigned char)c);
                    auto ends = [&](const char *x) {
                        size_t n = strlen(x);
                        return u.size() > n && u.compare(u.size() - n, n, x) == 0;
                    };
                    if (ends(".FDI") || ends(".HDI") || ends(".HDM") ||
                        ends(".D88") || ends(".DIM") || ends(".IMG") || ends(".HDF")) {
                        g.found = true; g.dir = top; break;
                    }
                }
                if (g.found) break;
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
            const char *otherPlat = ieq(g.platform, "PC98") ? "dos" : "pc98";
            if (dirExists(g_root + "GAME") &&
                findDetectRecursive("GAME", g.detect, g.code, 3, dir, otherPlat)) {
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
                if (ieq(g.code, "4R3")) g.mzOk = true;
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
    std::string platDir = ieq(g.platform, "PC98") ? "pc98" : "dos";
    auto enginePath = [&](const std::string &name) {
        std::string p = g_root + "engines/" + platDir + "/" + name;
        if (fileExists(p)) return p;
        return g_root + "engines/" + name; // old root layout compat
    };
    bool useSdlpal = ieq(g.code, "PAL") && g.palEngine == 1 &&
                     !programOverride &&
                     fileExists(enginePath("sdlpal.exe"));
    std::string engine = enginePath(useSdlpal ? "sdlpal.exe" : g.engine);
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
                 "找不到 %s 的引擎 engines\\%s。\n\n"
                 "通常是更新包漏套用，或舊更新包覆蓋了新版。\n"
                 "請套用最新的 RetroDOS 更新包（解壓到 RetroDOS "
                 "上一層整體覆蓋），再重新啟動。",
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
        if (!fileExists(engDll) && !fileExists(rootDll)) {
#ifdef _WIN32
            msgBoxUtf8(
                "找不到 SDL3.dll。\n\n"
                "請確認 RetroDOS 目錄結構完整：\n"
                "  RetroDOS\\RetroDOS.exe\n"
                "  RetroDOS\\SDL3.dll\n"
                "  RetroDOS\\engines\\SDL3.dll\n"
                "  RetroDOS\\engines\\各遊戲引擎.exe\n"
                "  RetroDOS\\GAME\\<代號>\\你的遊戲檔案\n\n"
                "更新包請解壓到 RetroDOS 的上一層目錄，"
                "讓 RetroDOS\\ 資料夾整體覆蓋，不要只覆蓋 engines\\。");
#endif
            return 4;
        }
        // Belt and braces: prepend root + engines to PATH so the child
        // process DLL search also finds SDL3.dll at the root.
        const char *oldPath = getenv("PATH");
        std::string newPath = "PATH=" + g_root + "engines;" + g_root + "engines/dos;" + g_root + "engines/pc98;" + g_root +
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
    // Per-game original-source profile (merged 2026-12-16):
    // LA/MT-32 -> munt emulation, GS/GM -> external USB MIDI,
    // FM -> built-in OPL. Auto (0) resolves from the profile.
    if (effMusic == 0) {
        if (ieq(g.musicProfile, "MT32")) effMusic = 4;
        else if (ieq(g.musicProfile, "GM") || ieq(g.musicProfile, "GS")) effMusic = 2;
        else effMusic = 1;
    }
    if (effMusic == 4) {
        // munt MT-32 emulation (LGPL; thanks to the munt project).
        // ROMs are user-supplied in engines/mt32/ (輔助 F1 imports
        // them there); missing ROM = one log line, launch NOT blocked,
        // engine falls back to FM.
        std::string romDir = g_root + "engines/rom/mt32";
        if (!dirExists(romDir)) romDir = g_root + "engines/mt32"; // old layout compat
        bool romOk = false;
        for (auto &e : listEntries(romDir)) {
            std::string u = e;
            for (auto &c : u) c = toupper((unsigned char)c);
            if (u.find("MT32") != std::string::npos || u.find("CM32") != std::string::npos) romOk = true;
        }
        putenv(strdup(("RETRO_MT32_ROM_DIR=" + romDir).c_str()));
        putenv(strdup("RETRO_MUSIC_PROFILE=MT32"));
        if (FILE *lf = fopen((g_root + "RetroDOS.log").c_str(), "ab")) {
            fprintf(lf, "music MT32 %s: munt emulation, ROM dir=%s %s\n",
                    g.code, romDir.c_str(),
                    romOk ? "(ROM found)" : "(no MT-32 ROM in engines\\rom\\mt32 -- press F1 Assist to import your own ROM; FM fallback, launch not blocked)");
            fclose(lf);
        }
    }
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
            msgBoxUtf8("saves 存檔目錄無法寫入，請確認 RetroDOS 目錄權限（不要放在唯讀位置）。");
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
    snprintf(buf, sizeof buf, "RETRODOS_CHEAT=%d",
             (g.dosv && !ieq(g.platform, "PC98")) ? 0 : g.cheat);
    putenv(strdup(buf));
    // DOS/V L1 font server (v1.61): F2 switch, default off; while
    // on, cheats are disabled (above + engine cheat gate).  Font is
    // user-supplied only: FONT.DAT/JIS.FNT in the game folder first,
    // then the RetroDOS root; never bundled with RetroDOS.
    snprintf(buf, sizeof buf, "RETRODOS_DOSV=%d",
             ieq(g.platform, "PC98") ? 0 : g.dosv);
    putenv(strdup(buf));
    if (g.dosv && !ieq(g.platform, "PC98")) {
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
    // Fonts (Chang 2026-12-16): DOS/V font engines/rom/dosv/,
    // PC-98 BIOS+font engines/rom/pc98/ (輔助 F1 imports there;
    // user-supplied only).  Old engines/font/<plat> read as fallback
    // only when the rom/ dir is empty.  Missing font = one log
    // line, launch NOT blocked.
    {
        std::string fontDir = g_root + "engines/rom/" +
            (ieq(g.platform, "PC98") ? "pc98" : "dosv");
        if (listEntries(fontDir).empty()) {
            std::string oldDir = g_root + "engines/font/" +
                (ieq(g.platform, "PC98") ? "pc98" : "dosv");
            if (!listEntries(oldDir).empty()) fontDir = oldDir;
        }
        bool fontOk = !listEntries(fontDir).empty();
        putenv(strdup(("RETRO_FONT_DIR=" + fontDir).c_str()));
        putenv(strdup(("RETRO_PLATFORM=" + std::string(g.platform)).c_str()));
        if (!fontOk)
            if (FILE *lf = fopen((g_root + "RetroDOS.log").c_str(), "ab")) {
                fprintf(lf, "font %s: no font in %s -- press F1 Assist to import your own %s font; built-in glyphs used, launch not blocked\n",
                        g.code, fontDir.c_str(), g.platform);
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
    { const char *mn[] = {"AUTO","OPL","MIDI","SB","MT32"};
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
    bool isPc98 = ieq(g.platform, "PC98");
    if (isPc98) {
        // PC-98 engine contract (rusty-bin lineage, thanks karmasugar):
        // engine.exe "<GAME dir>", entry/save/ROM via environment.
        putenv(strdup(("RETRO_GAME_ID=" + std::string(g.code)).c_str()));
        putenv(strdup(("RETRO_START_PROGRAM=" + std::string(g.program)).c_str()));
        putenv(strdup(("RETRO_GAME_TITLE=" + std::string(g.code)).c_str()));
        putenv(strdup(("RUSTY_ROM_DIR=" + g_root + "engines/rom/pc98").c_str()));
        putenv(strdup(("RUSTY_SAVE_DIR=" + overlay).c_str()));
        // F2 device rows govern PC-98 too (Chang 2026-12-17 PD2D
        // report: hard-coded USB MIDI made MT-32/physical device
        // selection unverifiable). Empty = USB MIDI default.
        putenv(strdup(("RETROPC98_MIDI_OUT_DEVICE=" +
                       (g.midi.empty() ? std::string("USB MIDI") : g.midi)).c_str()));
        putenv(strdup(("RETROPC98_MIDI_IN_DEVICE=" + g.midiIn).c_str()));
        if (ieq(g.code, "KOUKAI2P")) putenv(strdup("KOUKAI_INT7E_HDD=1"));
    }
    bool isBat = engine.size() > 4 &&
                 ieq(engine.substr(engine.size() - 4), ".bat");
    // LEGEND report 2026-12-17: `cmd /c "<bat>" "<dir>" "<overlay>"`
    // never ran the batch -- cmd /c strips the first and last quote
    // when more than two quotes are present, leaving a broken
    // command line ("filename syntax error", exit 1, log tail was
    // that cp950 line).  The documented fix is /s /c with an extra
    // pair of outer quotes, plus backslash paths for cmd.exe.
    std::string cmd = isBat ? "cmd /d /s /c \"\"" + winPath(engine) +
                              "\" \"" + winPath(gameDir) + "\" \"" +
                              winPath(overlay) + "\"\""
                      : useSdlpal ? "\"" + engine + "\""
                      : isPc98 ? "\"" + engine + "\" \"" + gameDir + "\""
                      : "\"" + engine + "\" --sdl --game-dir \"" + gameDir +
                      "\" --overlay \"" + overlay + "\" --program " +
                      (programOverride ? programOverride : g.program);
    STARTUPINFOA si = {sizeof si}; PROCESS_INFORMATION pi = {};
    std::vector<char> cmdbuf(cmd.begin(), cmd.end()); cmdbuf.push_back(0);
    std::string enginesDir = g_root + "engines";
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
                                  isPc98 ? g_root.c_str() : enginesDir.c_str(), &si, &pi);
    if (nulH != INVALID_HANDLE_VALUE) CloseHandle(nulH);
    if (logH != INVALID_HANDLE_VALUE) CloseHandle(logH);
    if (!created) {
        msgBoxUtf8("引擎啟動失敗，請看 RetroDOS.log。");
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
            ? "找不到引擎需要的 DLL（多半是 engines\\SDL3.dll 缺失或版本不符），"
              "請確認 engines 資料夾完整，或重新套用最新更新包。\n\n"
            : "可先按 F2 調整音樂來源／濾鏡／滑鼠再重試（設定一頁式）。\n\n";
        tail = logTailUtf8(tail, isPc98 ? 932 : CP_ACP);
        char msg[2048];
        snprintf(msg, sizeof msg,
                 "%s 引擎結束（錯誤碼 %lu）。\n\n%s"
                 "請看 engines\\%s.log 與 RetroDOS.log。\n\n"
                 "--- engines\\%s.log 最後幾行 ---\n%s",
                 g.zh, (unsigned long)rc, hint, g.code, g.code,
                 tail.empty() ? "（log 是空的）" : tail.c_str());
        msgBoxUtf8(msg);
    }
    return (int)rc;
#else
    pid_t pid = fork();
    if (pid == 0) {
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
    // Bounds-safe: a truncated multibyte sequence at the terminating
    // NUL (e.g. a status line read mid-write) must not read past it.
    unsigned char c = (unsigned char)*p++;
    if (c < 0x80) return c;
    auto cont = [&]() -> unsigned {
        if (!*p) return 0;
        return (unsigned char)*p++ & 0x3F;
    };
    if ((c & 0xE0) == 0xC0) { unsigned v = c & 0x1F; return (v << 6) | cont(); }
    if ((c & 0xF0) == 0xE0) { unsigned v = c & 0x0F; v = (v << 6) | cont(); return (v << 6) | cont(); }
    unsigned v = c & 0x07;
    v = (v << 6) | cont(); v = (v << 6) | cont(); v = (v << 6) | cont();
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


// ---------- F1 Assist / input work area (Chang 2026-12-16) ----------
// Dropped items are copied by Aux/aux_area.py into input/,
// classified there, and imported automatically -- no Enter
// confirmation (Chang 2026-12-17: pressing Enter felt clumsy).
// The aux runs as a detached background process
// and reports through Aux/status.txt, so closing F1 early never
// blocks the menu and never stops a running build.
static void ensureDir(const std::string &p) {
#ifdef _WIN32
    _mkdir(p.c_str());
#else
    mkdir(p.c_str(), 0755);
#endif
}
static bool spawnAux(const std::vector<std::string> &args) {
    std::string script = g_root + "Aux/aux_area.py";
    if (!fileExists(script)) return false;
    ensureDir(g_root + "input");
    ensureDir(g_root + "Aux");
#ifdef _WIN32
    auto quote = [](const std::string &a) {
        std::string q = "\"";
        for (char c : a) { if (c == '"') q += '\\'; q += c; }
        return q + "\"";
    };
    const char *interpreters[] = {"py -3 ", "python "};
    for (auto interp : interpreters) {
        std::string cmd = interp + quote(script);
        for (auto &a : args) cmd += " " + quote(a);
        std::vector<char> buf(cmd.begin(), cmd.end());
        buf.push_back(0);
        STARTUPINFOA si{}; si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (CreateProcessA(NULL, buf.data(), NULL, NULL, FALSE,
                           CREATE_NO_WINDOW | DETACHED_PROCESS,
                           NULL, g_root.c_str(), &si, &pi)) {
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
            return true;
        }
    }
    return false;
#else
    signal(SIGCHLD, SIG_IGN); // detached: no zombies, never wait
    pid_t pid = fork();
    if (pid == 0) {
        std::vector<char*> av;
        av.push_back((char*)"python3");
        av.push_back((char*)script.c_str());
        for (auto &a : args) av.push_back((char*)a.c_str());
        av.push_back(nullptr);
        execvp("python3", av.data());
        _exit(127);
    }
    return pid > 0;
#endif
}
struct AuxStatus {
    std::string state = "idle";
    std::vector<std::string> lines;
};
static AuxStatus readAuxStatus() {
    AuxStatus st;
    std::string txt = readFile(g_root + "Aux/status.txt");
    size_t pos = 0;
    while (pos < txt.size()) {
        size_t nl = txt.find('\n', pos);
        std::string line = trim(txt.substr(pos, nl == std::string::npos
                                                 ? std::string::npos : nl - pos));
        pos = nl == std::string::npos ? txt.size() : nl + 1;
        if (line.rfind("state=", 0) == 0) st.state = line.substr(6);
        else if (!line.empty()) st.lines.push_back(line);
    }
    if (st.lines.empty())
        st.lines.push_back("把遊戲目錄、zip、映像、ROM 或字型拖進來。");
    return st;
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
static const SDL_Color BAD     = {240, 130, 120, 255}; // unknown / error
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

// F4 help: one screen, player language only (zh/en). No feature
// history, no support-list wall; paused is explained in one line.
static const char *HELP_LINES_ZH[] = {
    "RetroDOS recomp 說明 (F4)",
    "DOS 與 PC-98 都是 recomp（重編譯），不是模擬器；RetroX68K EMU 才是模擬器。",
    "",
    "選單",
    "  ↑↓ 選擇，Enter 啟動，Esc 清除搜尋／離開",
    "  滑鼠點選／滾輪翻頁也可以",
    "  F1 輔助　F2 設定　F3 語言　F4 說明　F5 重新掃描",
    "  DOS 與 PC-98 同一選單，徽章標平台；Enter 直接啟動",
    "  直接打字搜尋中文名或代號（如 軒轅、swd），Backspace 刪字",
    "  PgUp/PgDn 翻頁",
    "",
    "遊戲檔案（自備）",
    "  按 F1，把遊戲、ROM、BIOS、字型拖進「輔助」，匯入到目錄並記錄 GameDB",
    "  辨識到會自動匯入，不用按 Enter；狀態欄看判定與結果，done 後按 F1 關閉；支援清單看 README.md",
    "  也可以自己放進 GAME\\dos\\<代號>\\ 或 GAME\\pc98\\<代號>\\，放好按 F5",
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
    "  MT-32 遊戲走 munt 模擬（ROM 自備放 engines\\rom\\mt32，F1 匯入）",
    "  字型放 engines\\rom\\dosv（DOS/V）或 rom\\pc98（PC98，F1 匯入，缺字型不擋啟動）",
    "  仙劍奇俠傳用 SDLPAL 引擎，MIDI 在 F2 選裝置",
    "",
    "RetroDOS 不含遊戲，請自備合法副本。Esc／F4 返回",
};
static const char *HELP_LINES_EN[] = {
    "RetroDOS recomp Help (F4)",
    "DOS and PC-98 here are recompiled engines, not an emulator; RetroX68K EMU is the emulator.",
    "",
    "Menu",
    "  Up/Down select, Enter launch, Esc clear search / quit",
    "  Mouse click / wheel paging works too",
    "  F1 Assist   F2 Settings   F3 Language   F4 Help   F5 Rescan",
    "  Type to search by name or code (e.g. swd), Backspace deletes",
    "  PgUp/PgDn page",
    "",
    "Game files (bring your own)",
    "  Press F1 Assist and drop games, ROMs, BIOS or fonts to import into folders and record GameDB",
    "  Recognised files import automatically, no Enter needed; F1 closes when done; support list in README.md",
    "  Or put games in GAME\\dos\\<CODE>\\ or GAME\\pc98\\<CODE>\\, then F5",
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
    "",
    "RetroDOS ships no games; bring your own copy. Esc/F4 back",
};

enum Screen { SCR_MENU, SCR_HELP, SCR_SETTINGS, SCR_AUX };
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
            fprintf(stderr, "RetroDOS: 未知遊戲代號 %s（支援 RICH2 SWDA SWD2 YMD PEVIL EVILAND DOR DFORCE MG1 MG2 DIF AIR DIF2 PM2 PM ANGEL ANGEL2 BATTLEEU FD FD2 PAL MAGIC MAGIC2 UK 4R3 DKS RS2 SNOW DAWNRAID SANGO2 KOUKAI KOUKAI2 SAN3 SAN4PK ETIN）\n", code.c_str());
            return 2;
        }
    }

    // GUI size unified with Flight recomp (Chang 2026-12-18): same
    // 1280x720 window, Per-Monitor DPI V2 (no bitmap stretch), centered
    // and clamped to the usable work area.  The menu still draws in its
    // 1280x800 logical coordinates; SDL letterbox presentation scales
    // uniformly (0.9x) so fonts/layout keep exact relative proportions.
#ifdef _WIN32
    {   // Per-Monitor DPI V2, same as Flight (dynamic: older Windows safe)
        HMODULE u = LoadLibraryA("user32.dll");
        typedef BOOL (WINAPI *SetCtx)(HANDLE);
        SetCtx setCtx = u ? (SetCtx)GetProcAddress(u, "SetProcessDpiAwarenessContext") : nullptr;
        if (!setCtx || !setCtx((HANDLE)-4)) SetProcessDPIAware();
    }
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK) && !SDL_Init(SDL_INIT_VIDEO)) return 1;
    int winW = 1280, winH = 720;
    SDL_Rect usable{0, 0, 1280, 720};
    SDL_DisplayID disp = SDL_GetPrimaryDisplay();
    if (disp && SDL_GetDisplayUsableBounds(disp, &usable)) {
        if (winW > usable.w) winW = usable.w;
        if (winH > usable.h) winH = usable.h;
    }
    SDL_Window *win = SDL_CreateWindow("RetroDOS recomp", winW, winH, 0);
    if (win && disp)
        SDL_SetWindowPosition(win,
            usable.x + (usable.w - winW) / 2,
            usable.y + (usable.h - winH) / 2);
    g_ren = SDL_CreateRenderer(win, nullptr);
    if (g_ren)
        SDL_SetRenderLogicalPresentation(g_ren, 1280, 800,
                                         SDL_LOGICAL_PRESENTATION_LETTERBOX);
    initFont();

    std::vector<Game*> allShown;
    for (auto &g : g_games) if (g.found || g.dirOnly) allShown.push_back(&g);
    std::vector<Game*> shown;   // allShown filtered by the search text
    std::string search;
    int sel = 0, page = 0;
    const int PER_PAGE = 10; // 10/page: larger 28px rows (help text already said 每頁十款)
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
    bool screenSpecified = getenv("RETRODOS_SCREEN") != nullptr;
    if (const char *s = getenv("RETRODOS_SCREEN")) {
        if (!strcmp(s, "help")) scr = SCR_HELP;
        else if (!strcmp(s, "settings")) scr = SCR_SETTINGS;
        else if (!strcmp(s, "aux")) scr = SCR_AUX;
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
    // F1 Assist state: status polled from Aux/status.txt;
    // the aux process is detached, so early F1 close is fine.
    AuxStatus bstat = readAuxStatus();
    Uint64 bstatTick = 0;
    std::vector<std::string> dropCollect;
    auto openAux = [&]() {
        scr = SCR_AUX;
        ensureDir(g_root + "input");
        if (!spawnAux({"--plan-input"})) { // adopt manual input/ drops
            bstat.state = "error";
            bstat.lines = {"找不到輔助匯入（Aux\\aux_area.py 或 Python），檔案沒有匯入。按 F1 返回選單。"};
        }
        bstatTick = SDL_GetTicks(); // keep the error visible one poll cycle
    };
    auto closeAux = [&]() {
        spawnAux({"--close"}); // deletes unknown input copies;
                                   // a running build keeps going
        scr = SCR_MENU;
        detectGames();
        allShown.clear();
        for (auto &gg : g_games)
            if (gg.found || gg.dirOnly) allShown.push_back(&gg);
        refilter(true);
    };
    // No games detected yet: open Assist straight away, so the
    // first thing a new player sees is where to drop their files
    // (same as pressing F1, incl. adopting manual input/ drops).
    // RETRODOS_SCREEN, when set, overrides this (dev/screenshots;
    // e.g. RETRODOS_SCREEN=menu keeps the empty menu up).
    if (!screenSpecified && allShown.empty()) openAux();
    else if (scr == SCR_AUX) { ensureDir(g_root + "input"); }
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
        if (SDL_GetTicks() - bstatTick > 200) {
            bstatTick = SDL_GetTicks();
            std::string prev = bstat.state;
            bstat = readAuxStatus();
            if (prev == "building" && bstat.state == "done") {
                detectGames();
                allShown.clear();
                for (auto &gg : g_games)
                    if (gg.found || gg.dirOnly) allShown.push_back(&gg);
                refilter(true); // new game in menu
            }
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
            if (ev.type == SDL_EVENT_DROP_BEGIN) {
                scr = SCR_AUX; dropCollect.clear(); continue;
            }
            if (ev.type == SDL_EVENT_DROP_FILE) {
                if (ev.drop.data) dropCollect.push_back(ev.drop.data);
                continue;
            }
            if (ev.type == SDL_EVENT_DROP_COMPLETE) {
                scr = SCR_AUX;
                if (!dropCollect.empty()) {
                    std::vector<std::string> args = {"--stage"};
                    args.insert(args.end(), dropCollect.begin(), dropCollect.end());
                    if (!spawnAux(args)) {
                        bstat.state = "error";
                        bstat.lines = {"找不到輔助匯入（Aux\\aux_area.py 或 Python），檔案沒有匯入。"};
                    } else {
                        bstat.state = "staging";
                        bstat.lines = {"正在複製到 input 工作區…"};
                    }
                    dropCollect.clear();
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
                else if (k == SDLK_F3) { g_lang = !g_lang; saveSettings(); }
                else if (k == SDLK_F4) { scr = SCR_HELP; helpScroll = 0; }
                else if (k == SDLK_F1) openAux();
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
            } else if (scr == SCR_AUX) {
                // No Enter confirmation: recognised drops import
                // automatically in the background (aux_area.py).
                if (k == SDLK_F1 || k == SDLK_ESCAPE) closeAux();
                else if (k == SDLK_BACKSPACE && bstat.state != "building")
                    spawnAux({"--cancel"});
            } else if (scr == SCR_HELP) {
                if (k == SDLK_ESCAPE || k == SDLK_F4) scr = SCR_MENU;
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
                    if (setSel == 0) {
                        // PC-98 has no Sound Blaster: cycle skips 3.
                        do { g->music = (g->music + dir + 5) % 5; }
                        while (ieq(g->platform, "PC98") && g->music == 3);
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
                    else if (setSel == 3 && ieq(g->platform, "PC98")) { /* PC-98 FM row: display only */ }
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
                    else if (setSel == 10 && !ieq(g->platform, "PC98")) g->bezel = (g->bezel + dir + 3) % 3;
                    else if (setSel == 11) g->pad = !g->pad;
                    else if (setSel == 12) g->cheat = !g->cheat;
                    else if (setSel == 13 && !ieq(g->platform, "PC98")) g->dosv = !g->dosv;
                    else if (setSel == 14) g->mouse = !g->mouse;
                    else if (setSel == 15) { /* save path display only */ }
                    else if (setSel == 17 && ieq(g->code, "PAL"))
                        g->palEngine = !g->palEngine;
                    else if (setSel == 16 && k == SDLK_RETURN &&
                             !ieq(g->platform, "PC98") &&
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
        drawText("RetroDOS recomp", 28, 10, 40, ui::ACCENT);
        drawText("v1.65", 28 + textWidth("RetroDOS recomp ", 40), 24, 22, ui::FAINT);
        char pageBuf[96];
        int pages = shown.empty() ? 1 : (int)((shown.size() + PER_PAGE - 1) / PER_PAGE);
        snprintf(pageBuf, sizeof pageBuf, T("第 %d / %d 頁（%d 款）    F1 輔助   F2 設定   F4 說明   繁體中文 · F3→English","Page %d / %d (%d games)    F1 Assist   F2 Settings   F4 Help   English · F3→繁體中文"),
                 page + 1, pages, (int)shown.size());
        drawText(pageBuf, 1280 - 28 - textWidth(pageBuf, 21), 22, 21, ui::MUTED);

        if (scr == SCR_HELP) {
            panel(24, 82, 1232, 668);
            int y = 98;
            const char **helpLines = g_lang ? HELP_LINES_EN : HELP_LINES_ZH;
            int total = g_lang ? (int)(sizeof(HELP_LINES_EN) / sizeof(HELP_LINES_EN[0]))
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
            drawText(T("未偵測到遊戲檔案", "No game files detected"),
                     60, 120, 36, ui::ACCENT);
            drawText(T("1. 按 F1 輔助，把自備遊戲、ROM、BIOS、字型拖進來",
                       "1. Press F1 Assist and drop your games, ROMs, BIOS or fonts"),
                     60, 196, 26, ui::TEXT);
            drawText(T("2. 放好按 F5 重新掃描（不必重開 RetroDOS）",
                       "2. Press F5 to rescan (no need to reopen)"),
                     60, 246, 26, ui::TEXT);
            drawText(T("3. 按 F4 看說明；也可以直接打字搜尋代號",
                       "3. Press F4 for help; or type to search"),
                     60, 296, 26, ui::TEXT);
            drawWrapped(T("RetroDOS 是轉換工具，不含遊戲資產；偵測到主程式後，"
                          "遊戲會以「可玩」徽章出現在選單。",
                          "RetroDOS ships no game assets; detected games "
                          "appear in the menu with a Playable badge."),
                        60, 366, 1100, 24, ui::MUTED, 36, 730);
        } else {
            // Search bar above the left list; typing anywhere in
            // the menu feeds it, so it is always visible as the hint.
            fillRect(24, 82, 560, 42, ui::PANEL2);
            strokeRect(24, 82, 560, 42, search.empty() ? ui::BORDER : ui::ACCENT);
            if (search.empty()) {
                drawText("搜尋：直接打字（中文名或代號，如 軒轅、swd）",
                         42, 91, 22, ui::FAINT);
            } else {
                drawText(fitText("搜尋：" + search + "_", 380, 22),
                         42, 91, 22, ui::ACCENT);
                char cnt[48];
                snprintf(cnt, sizeof cnt, "%d 款，Esc 清除", (int)shown.size());
                drawText(cnt, 584 - 16 - textWidth(cnt, 19), 93, 19, ui::MUTED);
            }
            if (shown.empty()) {
                panel(24, 134, 560, 616);
                drawText("沒有符合的遊戲", 52, 164, 30, ui::ACCENT);
                drawWrapped("換個中文名或代號試試，或按 Backspace 刪字、Esc 清除搜尋回到全部遊戲。",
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
                std::string slot = std::string("封面：Info\\") + g->code + ".jpg";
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
            if (gst == GS_PLAYABLE) {
                line1 = std::string(statusLabel(gst)) +
                        T(" · Enter 啟動（F2 設定）",
                          " - Enter to launch (F2 settings)");
                line2 = std::string(T("音樂：", "Music: ")) + musicLabel(*g) +
                        T("（F2 可改） · 存檔：saves\\", " (F2) - Saves: saves\\") +
                        g->code + "\\" +
                        (g->hasSave ? T("（有存檔）", " (has save)")
                                    : T("（尚無存檔）", " (no save yet)"));
                line3 = dispDir + "\\" + g->program;
            } else if (gst == GS_MISSING) {
                line1 = std::string(statusLabel(gst)) +
                        T(" — 下一步", " - next step");
                line2 = std::string(T("把自備檔案放進 GAME\\",
                                      "Put your own files in GAME\\")) +
                        g->code +
                        T("\\，放好按 F5 重新掃描",
                          "\\, then press F5 to rescan");
                line3 = std::string(T("需要主程式 ", "Needs ")) + g->detect +
                        T("（該層或子資料夾皆可） · 路徑 GAME\\",
                          " - path GAME\\") +
                        g->code + "\\" + g->detect;
            } else if (gst == GS_PAUSED) {
                line1 = std::string(statusLabel(gst)) +
                        T(" — 目前暫停支援，見 F4 說明",
                          " - support paused, see F4");
                line2 = std::string(T("音樂：", "Music: ")) + musicLabel(*g) +
                        T(" · 存檔：saves\\", " - Saves: saves\\") + g->code +
                        "\\" + (g->hasSave ? T("（有存檔）", " (has save)") : "");
                line3 = dispDir + "\\" + g->detect;
            } else { // not ready: say why
                line1 = std::string(statusLabel(gst)) + " — " +
                        (g->mixedAngel
                             ? T("目錄混入天使帝國2檔案（見下方）",
                                 "Angel 2 files mixed in (below)")
                         : g->peShadow
                             ? T("主程式被 Windows 引擎覆蓋（見下方）",
                                 "Program overwritten by engine (below)")
                         : ieq(g->code, "FD2")
                             ? T("此款目前還不能玩，引擎沒有隨包附上",
                                 "Not playable yet; engine not included")
                             : std::string(T("找不到引擎 engines\\",
                                             "Engine missing: engines\\")) +
                                   g->engine +
                                   T("，請套用最新更新包",
                                     "; apply the latest update"));
                line2 = std::string(T("放好／修好後按 F5 重新掃描",
                                      "Fix it, then press F5 to rescan"));
                line3 = dispDir + "\\" + g->detect;
            }
            drawText(fitText(line1, 584, 22), 640, 498, 22, gstCol);
            drawText(fitText(line2, 584, 21), 640, 528, 21, ui::TEXT);
            drawText(fitText(line3, 584, 17), 640, 556, 17, ui::FAINT);
            std::string hint = g->mixedAngel
                ? std::string("GAME\\ANGEL\\ 裡混入了天使帝國2的檔案（AG2.JS3 或二代 GO.EXE）。"
                  "兩代都有同名 GO.EXE，混放會覆蓋一代的 GO.EXE，點一代卻進二代畫面。"
                  "請把 GAME\\ANGEL\\ 清空，只放天使帝國1的檔案（U.EXE、TITL.EXE、GO.EXE 等），"
                  "二代檔案請改放 GAME\\ANGEL2\\，放好按 F5 重新掃描。")
                : g->peShadow
                ? std::string("GAME\\") + g->code + "\\" + g->detect +
                  " 目前是 Windows 版 RetroDOS 引擎，不是 DOS 遊戲主程式"
                  "（同名覆蓋：引擎應放在 engines\\，不要解壓到遊戲目錄）。"
                  "請從你原始的遊戲副本還原 DOS 版 " + g->detect +
                  " 到 GAME\\" + g->code + "\\，放好按 F5 重新掃描。"
                : "";
            drawWrapped(!hint.empty() ? hint
                        : g->hasInfo && !g->desc.empty() ? g->desc
                        : gst == GS_MISSING
                            ? T("放好檔案後按 F5，不必重開 RetroDOS；"
                                "不要只放未解壓的 zip，也不要只放空目錄。",
                                "Press F5 after placing files; no reopen "
                                "needed. Do not leave only a zip.")
                            : T("以下無介紹", "No description."),
                        640, 590, 584, 23,
                        ui::TEXT, 31, 744);
            }
        }

        if (scr == SCR_AUX) {
            panel(24, 82, 1232, 668);
            drawText(T("F1 輔助 — 拖檔案進來，匯入到目錄並記錄 GameDB",
                       "F1 Assist - drop files to import into folders and record GameDB"),
                     56, 98, 30, ui::ACCENT);
            const char *howZh[] = {
                "1. 把遊戲、ROM、BIOS、字型拖進來（或先放 input，再按 F1）",
                "2. 辨識到會自動匯入，不用按 Enter；下方狀態欄看判定與結果",
                "3. 完成寫 done；提早按 F1 關閉，背景繼續，選單會小提示",
                "目前支援清單看 README.md；未支援的遊戲不會匯入，原因寫進 log。",
            };
            const char *howEn[] = {
                "1. Drop games, ROMs, BIOS or fonts (or use input, then F1)",
                "2. Recognised files import automatically, no Enter needed",
                "3. Done is shown when finished; F1 may close early, it runs on",
                "Supported games are listed in README.md; unsupported ones are not imported, and the reason is written to the log.",
            };
            const char **how = g_lang ? howEn : howZh;
            const int howCount = (int)(sizeof(howZh) / sizeof(howZh[0]));
            static_assert(sizeof(howZh) == sizeof(howEn), "F1 help lines zh/en count");
            int hy = 140;
            for (int i = 0; i < howCount; i++, hy += 27)
                drawText(fitText(how[i], 1160, 21), 56, hy, 21, ui::TEXT);
            bool busy = bstat.state == "building" || bstat.state == "staging";
            fillRect(56, 252, 1168, 174, ui::PANEL2);
            strokeRect(56, 252, 1168, 174, ui::ACCENT);
            strokeRect(66, 262, 1148, 154, ui::BORDER);
            std::string dropTxt = busy ? T("匯入中…", "Importing...")
                : bstat.state == "done" ? T("匯入完成", "Import done")
                : T("把檔案拖到這裡", "Drop files here");
            drawText(dropTxt, 640 - textWidth(dropTxt, 40) / 2, 304, 40,
                     bstat.state == "done" ? ui::OK : ui::ACCENT);
            std::string dropSub = T("PC-98 映像解出檔案省空間；ROM／BIOS／字型 → engines\\rom",
                                    "PC-98 images extract to files; ROM/BIOS/fonts to engines\\rom");
            drawText(dropSub, 640 - textWidth(dropSub, 20) / 2, 360, 20, ui::MUTED);
            std::string dropSub2 = T("input 是工作區，匯入後複本會刪除",
                                     "input is a work area; copies are deleted after update");
            drawText(dropSub2, 640 - textWidth(dropSub2, 18) / 2, 388, 18, ui::FAINT);
            drawText(T("辨識結果", "Found"), 56, 442, 18, ui::FAINT);
            int sy = 470;
            size_t first = bstat.lines.size() > 7 ? bstat.lines.size() - 7 : 0;
            for (size_t i = first; i < bstat.lines.size() && sy < 690; i++, sy += 28) {
                const std::string &ln = bstat.lines[i];
                bool bad = ln.find("認不得") != std::string::npos ||
                           ln.find("用不到") != std::string::npos ||
                           ln.find("失敗") != std::string::npos ||
                           ln.find("沒有認識") != std::string::npos;
                bool good = ln.find("status: done") != std::string::npos ||
                            ln.rfind("完成", 0) == 0;
                SDL_Color c = bad ? ui::BAD : good ? ui::OK : ui::TEXT;
                statusDot(64, sy + 11, 4, c);
                drawText(fitText(ln, 1140, 21), 80, sy, 21, c);
            }
            fillRect(24, 700, 1232, 50, ui::HEADER);
            fillRect(24, 700, 1232, 1, ui::ACCENT);
            std::string bar =
                bstat.state == "awaiting-confirm"
                    ? T("狀態：自動匯入中… 可按 F1 關閉，不卡畫面",
                        "Status: auto-importing - F1 may close")
                : busy
                    ? T("狀態：背景匯入中… 可按 F1 關閉，不卡畫面",
                        "Status: importing in background - F1 may close")
                : bstat.state == "done"
                    ? T("status: done — 按 F1 關閉", "status: done - press F1 to close")
                : bstat.state == "error"
                    ? T("狀態：出錯，看上方說明，按 F1 關閉",
                        "Status: error, see above, F1 to close")
                    : T("狀態：等待拖放，辨識到自動匯入 — 按 F1 關閉",
                        "Status: waiting for a drop, auto-imports - F1 to close");
            drawText(fitText(bar, 1160, 23), 56, 712, 23,
                     bstat.state == "done" ? ui::OK : ui::ACCENT);
        }

        if (scr == SCR_SETTINGS && curGame()) {
            Game *g = curGame();
            // Dim the menu behind the settings card (same theme).
            SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_BLEND);
            fillRect(0, 0, 1280, 800, {8, 9, 12, 195});
            SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_NONE);
            panel(180, 82, 920, 668);
            std::string setTitle = std::string(T("設定 — ","Settings — ")) + g->zh +
                (ieq(g->platform, "PC98") ? "（PC-98）" : "（DOS）");
            drawText(fitText(setTitle, 760, 28), 220, 104, 28, ui::ACCENT);
            drawText(g->code, 220 + textWidth(fitText(setTitle, 760, 28), 28) + 16,
                     112, 21, ui::FAINT);
            // PAL INSTALL.EXE is the HD installer, not a setup; F2 covers it.
            bool hasSetup = !ieq(g->code, "PAL") && !ieq(g->code, "MAGIC2") && !ieq(g->code, "DFORCE") && !ieq(g->code, "UK") && !ieq(g->code, "RS2") && !ieq(g->code, "SNOW") && !ieq(g->code, "DAWNRAID") &&
                            (fileExists(g_root + g->dir + "/SETUP.EXE") ||
                            fileExists(g_root + g->dir + "/INSTALL.EXE") ||
                            fileExists(g_root + g->dir + "/SETSOUND.EXE"));
            bool pc98 = ieq(g->platform, "PC98");
            static const char *MUSICS_PC98[] = {"自動（依原音源）","FM（PC-98 內建）","MIDI 外接音源（GM/GS）","—","MT-32 模擬（munt，自備 ROM）"};
            std::string rows[18] = {
                std::string(T("音樂來源：","Music source: ")) + (pc98 ? MUSICS_PC98[g->music] : MUSICS[g->music]),
                std::string(T("MIDI 輸出裝置：","MIDI output device: ")) + (g->midi.empty() ? "（系統預設）" : g->midi),
                std::string(T("MIDI 輸入裝置（鍵盤）：","MIDI input device (keyboard): ")) +
                    ((g->midiIn.empty() || ieq(g->midiIn, "None"))
                         ? T("None（預設，不開啟）","None (default, off)")
                         : g->midiIn),
                ieq(g->code, "PAL") ? std::string(T("仙劍 MIDI 模式：","PAL MIDI mode: ")) + (g->palMidiMode == 0 ? "GS（SC-8850 原版，預設）" : g->palMidiMode == 1 ? "GM（通用音源）" : "MT-32（實驗，音色不對應）") + "（音樂來源選 OPL 時為內建 FM 對照）"
                : pc98 ? std::string(T("PC-98 FM：內建（BIOS／字型放 engines\\rom\\pc98）","PC-98 FM: built-in (BIOS/font in engines\\rom\\pc98)"))
                : std::string(T("OPL 音色：","OPL voicing: ")) + OPLS[g->opl],
                std::string(T("預設濾鏡：","Default filter: ")) + FILTERS[g->filter],
                // CRT params (indented under filter; reference-style
                // defaults 60% / 30% / on / on / on).
                std::string(T("  CRT 掃描線強度：","  CRT scanlines: ")) + std::to_string(g->crtScan) +
                    "%（0-100，←→ 每步 10；濾鏡選 CRT 時生效）",
                std::string(T("  CRT 曲率：","  CRT curvature: ")) + std::to_string(g->crtCurve) +
                    "%（0-100，←→ 每步 10）",
                std::string(T("  CRT 磷光罩：","  CRT phosphor mask: ")) + (g->crtMask ? T("開","On") : T("關","Off")),
                std::string(T("  CRT 輝光：","  CRT glow: ")) + (g->crtGlow ? T("開","On") : T("關","Off")),
                std::string(T("  CRT 暗角：","  CRT vignette: ")) + (g->crtVignette ? T("開","On") : T("關","Off")),
                pc98 ? std::string(T("全螢幕邊條：—（PC-98 不適用）","Fullscreen bezel: - (n/a on PC-98)"))
                : std::string(T("全螢幕邊條：","Fullscreen bezel: ")) + (g->bezel == 0 ? "關" : g->bezel == 1 ? "咖啡純色" : "自備圖") +
                    "（Alt+Enter 全螢幕；中央 4:3 兩側補色" +
                    (ieq(g->code, "PAL") ? "，自備圖放 Info\\PAL-left.jpg / -right.jpg）" : "，自備圖僅試點 PAL）"),
                std::string(T("手把語意鍵 (XInput)：","Gamepad (XInput): ")) + (g->pad ? "開" : "關"),
                std::string(T("金手指 (RT/LT)：","Cheats (RT/LT): ")) + ((g->dosv && !pc98) ? "停用（DOS/V 開啟中）" : g->cheat ? "開" : "關"),
                pc98 ? std::string(T("PC-98 字型：engines\\rom\\pc98（自備 FONT.ROM，缺了只提示）","PC-98 font: engines\\rom\\pc98 (own FONT.ROM)"))
                     : std::string(T("DOS/V 日文字型 L1：","DOS/V Japanese font L1: ")) + (g->dosv ? "開（停金手指；字型放 engines\\rom\\dosv）" : "關（預設；字型放 engines\\rom\\dosv）"),
                (mouseClass(g->code) == 1
                    ? std::string("滑鼠（原版 INT33，強化停用）：") + (g->mouse ? "開" : "關")
                 : mouseClass(g->code) == 0
                    ? std::string("滑鼠強化（相對方向+按鈕鍵）：") + (g->mouse ? "開" : "關")
                 : ieq(g->code, "PEVIL")
                    ? std::string("滑鼠：原版無，強化未支援")
                 : pc98
                    ? std::string("滑鼠（PC-98 原版）：") + (g->mouse ? "開" : "關")
                    : std::string("滑鼠操控：") + (g->mouse ? "開" : "關") + "（暫停，未同步）"),
                std::string(T("存檔位置：saves\\","Saves: saves\\")) + g->code + "\\（與原版分離，啟動前驗證可寫）",
                std::string(T("呼叫原版 SETUP","Run original SETUP")) + (pc98 ? "（— PC-98 無 DOS SETUP）" : hasSetup ? "（Enter 執行）" :
                    ieq(g->code, "PAL") ? "（仙劍請用上方 F2 音樂來源）" : "（此遊戲目錄無 SETUP）"),
                ieq(g->code, "PAL")
                    ? std::string(T("仙劍引擎：","PAL engine: ")) +
                      (g->palEngine ? "SDLPAL"
                                    : "pal1.exe")
                    : std::string(T("仙劍引擎：—（僅 PAL）","PAL engine: - (PAL only)")),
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
                ieq(g->code, "PAL") ? g->palMidiMode != 0 : pc98 ? false : g->opl != 0,
                g->filter != 0,
                g->crtScan != 60,
                g->crtCurve != 30,
                g->crtMask != 1,
                g->crtGlow != 1,
                g->crtVignette != 1,
                pc98 ? false : g->bezel != 1,
                g->pad != 1,
                g->cheat != 1,
                pc98 ? false : g->dosv != 0,
                g->mouse != 1,
                false, false, ieq(g->code, "PAL") && g->palEngine != 1,
            };
            int y = 140;
            for (int i = 0; i < rowCount; i++) {
                const char *group = i == 0  ? T("聲音", "Sound")
                                  : i == 4  ? T("畫面", "Display")
                                  : i == 11 ? T("操作", "Controls")
                                  : i == 15 ? T("其他", "Other")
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
                       "Everyday settings live here; a dot means changed."), 220, ny, 17, noteHi);
            drawText(T("↑↓ 選擇，←→ 變更，Esc / F2 儲存返回",
                       "Up/Down select, Left/Right change, Esc/F2 save and back"),
                     220, ny + 24, 17, ui::FAINT);
        }

        fillRect(0, 758, 1280, 42, ui::HEADER);
        fillRect(0, 758, 1280, 1, ui::BORDER);
        {
            const char *foot = T(
                "↑↓ 選擇   Enter 啟動   F1 輔助   F2 設定   F3 語言   F4 說明   F5 重新掃描   Esc 清除／離開",
                "Up/Down   Enter launch   F1 Assist   F2 Settings   F3 Language   F4 Help   F5 Rescan   Esc clear/quit");
            drawText(foot, (1280 - textWidth(foot, 20)) / 2, 768, 20, ui::MUTED);
            if (scr == SCR_MENU && bstat.state != "idle") {
                const char *hint =
                    bstat.state == "building" || bstat.state == "staging"
                        ? T("匯入中…", "Importing...")
                    : bstat.state == "awaiting-confirm"
                        ? T("匯入待確認：F1", "Update waiting: F1")
                    : bstat.state == "done"
                        ? T("匯入完成：F1", "Import done: F1")
                    : bstat.state == "error"
                        ? T("匯入出錯：F1", "Update error: F1") : "";
                if (hint[0])
                    drawText(hint, 1256 - textWidth(hint, 18), 770, 18,
                             bstat.state == "done" ? ui::OK :
                             bstat.state == "error" ? ui::BAD : ui::ACCENT);
            }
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
