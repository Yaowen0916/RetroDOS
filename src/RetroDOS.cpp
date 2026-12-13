// RetroDOS v1.48 -- unified DOS recompilation launcher (ScummVM-style).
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
    // Info
    std::string title, infoYear, company, desc;
    bool hasInfo = false;
    // Settings
    int sound = 0;         // legacy mirror of music (0 OPL 1 SB 2 MIDI)
    int music = 0;         // 0 auto 1 OPL/RIX 2 MIDI 3 SB (SDLPAL-style source)
    int opl = 0;           // 0 default voicing 1 smooth (oversample request)
    long long detectSize = -1; bool mzOk = false; // signature check
    std::string midi;      // device name substring, "" = default
    int filter = 0;        // 0..5
    int pad = 1, cheat = 1;
    int mouse = -1;        // -1 = per-game default (see initMouseDefaults)
};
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
    {"BATTLEEU","坦克大決戰",         "1993", "TANKTTL.EXE","battleeu.exe","TANK.BAT"},
    {"FD",      "炎龍騎士團",         "1994", "FD.EXE",     "fd1.exe",    "FD.EXE"},
    {"PAL",     "仙劍奇俠傳",         "1995", "PAL.EXE",    "pal1.exe",   "PAL.EXE"},
    {"MAGIC",   "魔法世紀",           "1993", "MAG1.EXE",   "magic1.exe", "MAG1.EXE"},
    {"MAGIC2",  "魔法世紀2",          "1994", "MG2.EXE",    "magic2.exe", "MG2.EXE"},
};
static const char *FILTERS[] = {"Original","xBRZ","hqx","Super Eagle","CRT","ScaleFX"};
static const char *SOUNDS[] = {"OPL (FM)","Sound Blaster","MIDI"};
static const char *MUSICS[] = {"自動（依遊戲，缺裝置自動降級）","OPL FM（RIX）","MIDI 外接音源","Sound Blaster"};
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
            g.mouse = 1;
}

// ---------- settings / info ini ----------
static void loadSettings() {
    std::string cur;
    std::string text = readFile(g_root + "RetroDOS.ini");
    bool mouseV3 = text.find("MouseDefaults=v3") != std::string::npos;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        std::string line = trim(text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos));
        pos = eol == std::string::npos ? text.size() : eol + 1;
        if (line.size() > 2 && line[0] == '[') { cur = line.substr(1, line.find(']') - 1); continue; }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        for (auto &g : g_games) if (ieq(cur, g.code)) {
            if (k == "Sound") { g.sound = atoi(v.c_str());
                g.music = g.sound == 2 ? 2 : g.sound == 1 ? 3 : 0; }
            else if (k == "Music") g.music = std::min(3, std::max(0, atoi(v.c_str())));
            else if (k == "OplCore") g.opl = atoi(v.c_str()) ? 1 : 0;
            else if (k == "MidiDevice") g.midi = v;
            else if (k == "Filter") g.filter = atoi(v.c_str());
            else if (k == "Pad") g.pad = atoi(v.c_str());
            else if (k == "Cheat") g.cheat = atoi(v.c_str());
            else if (k == "Mouse") { if (mouseV3) g.mouse = atoi(v.c_str()) ? 1 : 0; }
        }
    }
}
static void saveSettings() {
    FILE *f = fopen((g_root + "RetroDOS.ini").c_str(), "wb");
    if (!f) return;
    fprintf(f, "; RetroDOS per-game settings (F2 in menu)\r\n; MouseDefaults=v3 (all games mouse ON by default, F2 to disable)\r\n");
    for (auto &g : g_games)
        fprintf(f, "[%s]\r\nMusic=%d\r\nSound=%d\r\nOplCore=%d\r\nMidiDevice=%s\r\nFilter=%d\r\nPad=%d\r\nCheat=%d\r\nMouse=%d\r\n\r\n",
                g.code, g.music, g.sound, g.opl, g.midi.c_str(), g.filter, g.pad, g.cheat, g.mouse);
    fclose(f);
}
static void loadInfo(Game &g) {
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
        if (k == "Title") { g.title = trim(line.substr(eq + 1)); inDesc = false; }
        else if (k == "Year") { g.infoYear = trim(line.substr(eq + 1)); inDesc = false; }
        else if (k == "Company") { g.company = trim(line.substr(eq + 1)); inDesc = false; }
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
                        "MG1", "MG2", "DIF", "DIF2", "PM2"};
    for (auto c : ok) if (ieq(code, c)) return true;
    return false;
}
static void detectGames() {
    for (auto &g : g_games) {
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

// ---------- launch engine ----------
static int launchGame(Game &g, const char *programOverride = nullptr) {
    std::string engine = g_root + "engines/" + g.engine;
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
    snprintf(buf, sizeof buf, "%s_GOD=%d", g.code, g.cheat ? 0 : 0); // god starts off; cheat toggle in-game
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "RETRODOS_CHEAT=%d", g.cheat);
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "RETRODOS_PAD=%d", g.pad);
    putenv(strdup(buf));
    snprintf(buf, sizeof buf, "RETRODOS_MOUSE=%d", g.mouse);
    putenv(strdup(buf));
    std::string midiEnv = "RETRODOS_MIDI_DEVICE=" + g.midi;
    putenv(strdup(midiEnv.c_str()));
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

#ifdef _WIN32
    std::string cmd = "\"" + engine + "\" --sdl --game-dir \"" + gameDir +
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
    if (logH != INVALID_HANDLE_VALUE) {
        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdOutput = logH; si.hStdError = logH;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    }
    BOOL created = CreateProcessA(NULL, cmdbuf.data(), NULL, NULL,
                                  logH != INVALID_HANDLE_VALUE, 0, NULL,
                                  enginesDir.c_str(), &si, &pi);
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
    if (rc != 0 && rc != 76) {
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
        char msg[2048];
        snprintf(msg, sizeof msg,
                 "%s 引擎結束（錯誤碼 %lu）。\n\n請看 engines\\%s.log 與 RetroDOS.log。\n"
                 "可先按 F2 調整音樂來源／濾鏡／滑鼠再重試（設定一頁式）。\n\n"
                 "--- engines\\%s.log 最後幾行 ---\n%s",
                 g.zh, (unsigned long)rc, g.code, g.code,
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
static SDL_Texture *coverFor(Game &g) {
    static std::map<std::string, SDL_Texture*> cache;
    auto it = cache.find(g.code);
    if (it != cache.end()) return it->second;
    SDL_Texture *t = loadCover(g_root + "Info/" + g.code + ".jpg");
    if (!t) t = loadCover(g_root + "Info/" + g.code + ".bmp");
    if (!t) t = loadCover(g_root + "Info/default.jpg");
    if (!t) t = loadCover(g_root + "Info/default.bmp");
    cache[g.code] = t;
    return t;
}

// ---------- UI ----------
static void fillRect(int x, int y, int w, int h, SDL_Color c) {
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, c.a);
    SDL_FRect r = {(float)x, (float)y, (float)w, (float)h};
    SDL_RenderFillRect(g_ren, &r);
}
static void drawWrapped(const std::string &s, int x, int y, int maxW, float px, SDL_Color col, int lineH) {
    // Wrap by UTF-8 codepoints (CJK friendly).
    std::string line; int cy = y;
    size_t i = 0;
    auto flush = [&]() { drawText(line, x, cy, px, col); cy += lineH; line.clear(); };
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

static const char *HELP_LINES[] = {
    "RetroDOS 說明 (F1)",
    "",
    "選單：↑↓ 選擇遊戲，Enter 啟動，F2 該遊戲設定，Esc 離開。",
    "  每頁十款：PgUp/PgDn 或滑鼠滾輪翻頁，Home/End 跳第一/最後一款。",
    "  直接打字搜尋（英文代號或中文名，如 swd、軒轅），Backspace 刪字，",
    "  Esc 先清除搜尋、再按一次才離開；搜尋後選取回到第一筆符合。",
    "直接啟動：RetroDOS -Rich2（參數為遊戲代號，不經選單）。",
    "",
    "通用功能（遊戲中）：",
    "  F10 濾鏡循環 Original→xBRZ→hqx→Super Eagle→CRT→ScaleFX",
    "  P 暫停，F5/F4 即時存檔/讀檔，Alt+Enter 全螢幕。",
    "  畫面預設 4:3，速度已校準為原版正確速度。",
    "",
    "手把（XInput）：逐款先上網查手冊/攻略鍵盤定義，",
    "  再掃描驗證定案映射（每款遊戲同原則）。",
    "  Esc 多半是選單鍵而非取消；確認鍵放 Y 手感較好。",
    "  Select=Esc，RB=濾鏡，RT/LT=金手指（藏在扳機）。",
    "  例外邪神大地：功能選單=Insert（手把 Start），",
    "  Enter=對話確認（A/Y），Esc=取消（B），Tab=地圖（Select），LB/RB=PgUp/PgDn 翻頁。",
    "",
    "金手指：RT/CAPS LOCK 無敵（HP/MP 回滿）；",
    "  LT/F8 資源全滿（金錢全滿、經驗恰升一級）。",
    "",
    "滑鼠：點地圖移動（像世紀帝國），不是滑鼠當方向鍵，",
    "  避免無意推到滑鼠造成人物抖動。F2 可逐款開關滑鼠操控，",
    "  全部遊戲滑鼠預設開啟，F2 可逐款關閉。",
    "  設定存 RetroDOS.ini 的 Mouse=。",
    "",
    "目錄擺放（根目錄保持收斂）：",
    "  RetroDOS.exe  SDL3.dll  RetroDOS.ini  README.txt",
    "  GAME\\<代號>\\  遊戲檔案（目錄名即代號，如 GAME\\SWD2\\）",
    "  Info\\<代號>.jpg 封面、Info\\<代號>.ini 介紹，",
    "  沒有封面顯示 Info\\default.jpg，沒有介紹顯示中文名稱。",
    "  engines\\ 各遊戲引擎，saves\\<代號>\\ 統一存檔，",
    "  不修改原始遊戲檔案。",
    "",
    "支援遊戲：",
    "  RICH2    大富翁2",
    "  SWDA     軒轅劍外傳 楓之舞",
    "  SWD2     軒轅劍貳",
    "  YMD      妖魔道",
    "  PEVIL    魔道子",
    "  EVILAND  邪神大地（暫停）",
    "  DOR      失落的封印",
    "  DFORCE   光明戰史（暫停）",
    "  MG1      魔神戰記1",
    "  MG2      魔神戰記2",
    "  DIF      雷射坦克",
    "  AIR      爆笑出擊",
    "  DIF2     幻象雷電",
    "  PM2      美少女夢工場2（暫停）",
    "  PM       美少女夢工場（暫停）",
    "  ANGEL    天使帝國（暫停）",
    "  BATTLEEU 坦克大決戰（暫停）",
    "  FD       炎龍騎士團",
    "  PAL      仙劍奇俠傳",
    "  MAGIC    魔法世紀",
    "  MAGIC2   魔法世紀2",
    "",
    "F2 設定一頁式（日常用 F2 即可，不必進原版 SETUP）：",
    "  音樂來源（自動／OPL FM／MIDI 外接／Sound Blaster，缺裝置自動",
    "  降級）、MIDI 輸出裝置（如 SC-8850）、OPL 音色、濾鏡、手把",
    "  （語意鍵：確認／取消／選單／金手指逐款映射）、金手指、滑鼠，",
    "  設定存 RetroDOS.ini，選單右側顯示主程式簽章與存檔位置。",
    "  引擎自動合成對應設定，不改原始檔案。",
    "  原版 SETUP 保留給語音開關、控制方式等原版選項；",
    "  若進 SETUP，建議值：Sound Blaster port 220h、IRQ 5、",
    "  DMA 1（妖魔道 IRQ 7）；MIDI (MPU-401) port 330h、IRQ 2。",
    "  引擎已依各遊戲對齊，維持建議值即可，亂改可能無聲。",
    "  MIDI 驗證紀錄：波斯王子2 非中文遊戲，已自支援清單移除；",
    "  但曾用它驗證 RetroDOS 的 MIDI 支援——F2 選 MIDI 裝置，",
    "  音樂經 MPU-401 轉發至 USB MIDI 硬體音源 SC-8850 輸出，",
    "  Chang 於 2026-12-13 實機確認 SC-8850 與 Windows 輸出皆正常。",
    "  ★ 仙劍奇俠傳 MIDI 已開啟：原版內藏 MIDI.MKF + MPU401.DRV，",
    "  F2 音樂來源選 MIDI、裝置選 SC-8850，即可聽見原版 MIDI OUT",
    "  經外接硬體音源輸出（Chang 2026-12-13 實機確認聽到）。",
    "",
    "RetroDOS 為轉換工具，不含遊戲資產，請自備合法副本。",
    "致謝前人：rusty-bin (karmasugar)、otvdm (otya128)、",
    "  SDLPAL 團隊（Wei Mingzhi 等）——F2 一頁式設定、音樂來源",
    "  fallback、資源簽章偵測、語意輸入等經驗層概念借鑑，",
    "  未複製其 GPL 程式碼。",
    "",
    "按 Esc / F1 返回選單，↑↓ 捲動。",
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
            for (auto &g : g_games)
                printf("%s %s %s dir=%s detect=%s size=%lld mz=%s\n", g.code, g.found ? "found" : g.peShadow ? "pe-shadow" : g.dirOnly ? "dir-only" : "missing", g.zh, g.dir.c_str(), g.detect, g.detectSize, g.mzOk ? "ok" : "-");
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
            fprintf(stderr, "RetroDOS: 未知遊戲代號 %s（支援 RICH2 SWDA SWD2 YMD PEVIL EVILAND DOR DFORCE MG1 MG2 DIF AIR DIF2 PM2 PM ANGEL BATTLEEU FD PAL MAGIC MAGIC2）\n", code.c_str());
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
    const int PER_PAGE = 13;
    // Rebuild the filtered list.  Any search change restarts selection
    // at the first match (page 1), so sel/page can never point past
    // the end of a shrunken list.
    auto refilter = [&]() {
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
    };
    refilter();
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
    bool running = true;
    int frames = 0;

    auto curGame = [&]() -> Game* { return shown.empty() ? nullptr : shown[sel]; };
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
                // Esc clears an active search first; only a second
                // Esc (or Esc with no search) leaves the launcher.
                if (k == SDLK_ESCAPE) {
                    if (!search.empty()) { search.clear(); refilter(); }
                    else running = false;
                }
                else if (k == SDLK_BACKSPACE && !search.empty()) {
                    popUtf8(search); refilter();
                }
                else if (k == SDLK_F1) { scr = SCR_HELP; helpScroll = 0; }
                else if (k == SDLK_F2 && curGame() && curGame()->found) { scr = SCR_SETTINGS; setSel = 0; midis = midiDevices(); }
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
                    SDL_HideWindow(win);
                    launchGame(*curGame());
                    SDL_ShowWindow(win);
                }
            } else if (scr == SCR_HELP) {
                if (k == SDLK_ESCAPE || k == SDLK_F1) scr = SCR_MENU;
                else if (k == SDLK_UP) helpScroll = std::max(0, helpScroll - 1);
                else if (k == SDLK_DOWN) helpScroll++;
            } else if (scr == SCR_SETTINGS) {
                Game *g = curGame();
                if (k == SDLK_ESCAPE || k == SDLK_F2) { saveSettings(); scr = SCR_MENU; }
                else if (k == SDLK_UP) setSel = std::max(0, setSel - 1);
                else if (k == SDLK_DOWN) setSel = std::min(8, setSel + 1);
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
                    else if (setSel == 2) g->opl = !g->opl;
                    else if (setSel == 3) g->filter = (g->filter + dir + 6) % 6;
                    else if (setSel == 4) g->pad = !g->pad;
                    else if (setSel == 5) g->cheat = !g->cheat;
                    else if (setSel == 6) g->mouse = !g->mouse;
                    else if (setSel == 7) { /* save path display only */ }
                    else if (setSel == 8 && k == SDLK_RETURN &&
                             !ieq(g->code, "PAL") && !ieq(g->code, "MAGIC2") && !ieq(g->code, "DFORCE")) {
                        // Call original SETUP if present in game dir.
                        // PAL excluded: INSTALL.EXE is Softstar's HD
                        // installer (BGI graphics, exits code 1 in an
                        // installed dir); PAL sound config is the F2
                        // music source row (synthesized SETUP.DAT).
                        const char *setups[] = {"SETUP.EXE", "INSTALL.EXE", "SETSOUND.EXE"};
                        for (auto s : setups)
                            if (fileExists(g_root + g->dir + "/" + s)) {
                                SDL_HideWindow(win);
                                launchGame(*g, s);
                                SDL_ShowWindow(win);
                                break;
                            }
                    }
                    saveSettings();
                }
            }
        }
        page = shown.empty() ? 0 : sel / PER_PAGE;

        // ---- draw ----
        fillRect(0, 0, 1280, 800, {18, 20, 28, 255});
        fillRect(0, 0, 1280, 64, {28, 32, 44, 255});
        drawText("RetroDOS v1.48", 28, 14, 36, {240, 200, 90, 255});
        char pageBuf[96];
        int pages = shown.empty() ? 1 : (int)((shown.size() + PER_PAGE - 1) / PER_PAGE);
        snprintf(pageBuf, sizeof pageBuf, "Page %d / %d（%d 款）   F1 說明  F2 設定",
                 page + 1, pages, (int)shown.size());
        drawText(pageBuf, 1280 - 28 - textWidth(pageBuf, 22), 20, 22, {170, 180, 200, 255});

        if (scr == SCR_HELP) {
            int y = 88;
            int total = sizeof(HELP_LINES) / sizeof(HELP_LINES[0]);
            helpScroll = std::min(helpScroll, std::max(0, total - 24));
            for (int i = helpScroll; i < total && y < 780; i++, y += 28)
                drawText(HELP_LINES[i], 60, y, 22, i == 0 ? SDL_Color{240,200,90,255} : SDL_Color{220,225,235,255});
        } else if (allShown.empty() && trim(search).empty()) {
            drawText("未偵測到遊戲檔案", 60, 120, 32, {240, 200, 90, 255});
            drawWrapped("請把你的遊戲檔案放進 GAME 子目錄（GAME\\RICH2\\ GAME\\SWDA\\ GAME\\SWD2\\ GAME\\YMD\\ GAME\\PEVIL\\ GAME\\EVILAND\\ GAME\\DOR\\ GAME\\DFORCE\\ GAME\\MG1\\ GAME\\MG2\\ GAME\\DIF\\ GAME\\AIR\\ GAME\\DIF2\\ GAME\\PM2\\ GAME\\PM\\ GAME\\ANGEL\\ GAME\\BATTLEEU\\ GAME\\FD\\ GAME\\PAL\\ GAME\\MAGIC\\ GAME\\MAGIC2\\），"
                        "偵測到主程式後才會呈現於選單。按 F1 看說明。",
                        60, 180, 1100, 24, {220,225,235,255}, 34);
        } else {
            // search bar above the left list; typing anywhere in the
            // menu feeds it, so it is always visible as the hint.
            fillRect(24, 76, 560, 36, {16, 18, 26, 255});
            SDL_SetRenderDrawColor(g_ren, search.empty() ? 90 : 240,
                                   search.empty() ? 100 : 200,
                                   search.empty() ? 120 : 90, 255);
            SDL_FRect sb = {24, 76, 560, 36};
            SDL_RenderRect(g_ren, &sb);
            if (search.empty()) {
                drawText("搜尋：直接打字（代號或中文名，如 swd、軒轅）",
                         40, 83, 20, {130, 140, 160, 255});
            } else {
                drawText("搜尋：" + search + "_", 40, 83, 20, {255, 230, 160, 255});
                char cnt[48];
                snprintf(cnt, sizeof cnt, "%d 款，Esc 清除", (int)shown.size());
                drawText(cnt, 584 - 16 - textWidth(cnt, 18), 85, 18,
                         {170, 180, 200, 255});
            }
            if (shown.empty()) {
                fillRect(24, 120, 560, 632, {24, 28, 38, 255});
                drawText("沒有符合的遊戲", 48, 144, 26, {240, 200, 90, 255});
                drawWrapped("換個代號或中文名試試，或按 Backspace 刪字、Esc 清除搜尋回到全部遊戲。",
                            48, 192, 512, 21, {220,225,235,255}, 30);
                fillRect(608, 84, 648, 668, {24, 28, 38, 255});
            } else {
            Game *g = curGame();
            // left list (below the search bar)
            fillRect(24, 120, 560, 632, {24, 28, 38, 255});
            // Compact rows when more than 10 games so all 13 fit
            // one page (AIR, the 13th, was hidden on page 2).
            int rowH = (int)shown.size() > 10 ? 47 : 62;
            for (int i = 0; i < PER_PAGE; i++) {
                int idx = page * PER_PAGE + i;
                if (idx >= (int)shown.size()) break;
                Game *it = shown[idx];
                int y = (rowH == 47 ? 124 : 128) + i * rowH;
                if (idx == sel) {
                    fillRect(32, y - 4, 544, rowH - 4, {52, 44, 24, 255});
                    SDL_SetRenderDrawColor(g_ren, 240, 200, 90, 255);
                    SDL_FRect br = {32, (float)y - 4, 544, (float)rowH - 4};
                    SDL_RenderRect(g_ren, &br);
                }
                char num[16]; snprintf(num, sizeof num, "[%d]", idx + 1);
                drawText(num, 48, y + (rowH == 47 ? 4 : 8), 24, {240, 200, 90, 255});
                drawText(it->hasInfo && !it->title.empty() ? it->title : it->zh,
                         110, y, rowH == 47 ? 22 : 26,
                         it->found ? SDL_Color{235, 238, 245, 255}
                                   : SDL_Color{150, 150, 160, 255});
                char sub[160];
                if (it->found)
                    snprintf(sub, sizeof sub, "%s  GAME\\%s\\%s", it->year, it->code, it->detect);
                else if (it->mixedAngel)
                    snprintf(sub, sizeof sub, "目錄混入天使帝國2檔案（見右側）");
                else if (it->peShadow)
                    snprintf(sub, sizeof sub, "%s 被 Windows 引擎覆蓋，請還原 DOS 版（見右側）", it->detect);
                else if (it->dirOnly)
                    snprintf(sub, sizeof sub, "目錄存在，未偵測到 %s（見右側說明）", it->detect);
                else
                    snprintf(sub, sizeof sub, "未偵測到 %s — 請放 GAME\\%s\\（見右側）", it->detect, it->code);
                drawText(sub, 110, y + (rowH == 47 ? 25 : 32), rowH == 47 ? 16 : 18,
                         it->found ? SDL_Color{150, 160, 180, 255}
                                   : SDL_Color{240, 170, 90, 255});
            }
            // right cover + info
            fillRect(608, 84, 648, 668, {24, 28, 38, 255});
            SDL_Texture *cov = coverFor(*g);
            if (cov) {
                float tw = 0, th = 0; SDL_GetTextureSize(cov, &tw, &th);
                float scale = std::min(400.0f / tw, 420.0f / th);
                SDL_FRect dst = {608 + (648 - tw * scale) / 2, 100, tw * scale, th * scale};
                SDL_RenderTexture(g_ren, cov, NULL, &dst);
            }
            std::string title = g->hasInfo && !g->title.empty() ? g->title : g->zh;
            drawText(title, 640, 536, 30, {240, 200, 90, 255});
            std::string meta;
            if (g->hasInfo) {
                meta = g->infoYear;
                if (!g->company.empty()) meta += (meta.empty() ? "" : "  ") + g->company;
            }
            if (!meta.empty()) drawText(meta, 640, 576, 20, {170, 180, 200, 255});
            if (g->found) {
                char sig[256];
                snprintf(sig, sizeof sig, "偵測：%s（%lld KB，MZ 簽章%s）　存檔：saves\\%s\\",
                         g->program, g->detectSize >= 0 ? g->detectSize / 1024 : 0,
                         g->mzOk ? "正常" : "異常，請確認副本", g->code);
                drawText(sig, 640, 600, 18, g->mzOk ? SDL_Color{150,200,170,255}
                                                   : SDL_Color{240,170,90,255});
            }
            std::string hint = g->mixedAngel
                ? std::string("GAME\\ANGEL\\ 裡混入了天使帝國2的檔案（AG2.JS3 或二代 GO.EXE）。"
                  "兩代都有同名 GO.EXE，混放會覆蓋一代的 GO.EXE，點一代卻進二代畫面。"
                  "請把 GAME\\ANGEL\\ 清空，只放天使帝國1的檔案（U.EXE、TITL.EXE、GO.EXE 等），"
                  "二代檔案不要放進來，再重新啟動 RetroDOS。")
                : g->peShadow
                ? std::string("GAME\\") + g->code + "\\" + g->detect +
                  " 目前是 Windows 版 RetroDOS 引擎，不是 DOS 遊戲主程式"
                  "（同名覆蓋：引擎應放在 engines\\，不要解壓到遊戲目錄）。"
                  "請從你原始的遊戲副本還原 DOS 版 " + g->detect +
                  " 到 GAME\\" + g->code + "\\，再重新啟動 RetroDOS。"
                : std::string(g->dirOnly
                ? "目錄存在，但未偵測到 " : "尚未偵測到遊戲檔案：需要 ") +
                "GAME\\" + g->code + "\\" + g->detect +
                "（必要）。請把遊戲檔案解壓後放進 GAME\\" + g->code +
                "\\（主程式 " + g->detect + " 在該層或其子資料夾內皆可，"
                "大小寫不拘；不要只放未解壓的 zip，也不要只放空目錄）。"
                "放好後重新啟動 RetroDOS。";
            drawWrapped(!g->found ? hint
                        : g->hasInfo && !g->desc.empty() ? g->desc : "以下無介紹",
                        640, 630, 584, 21, {220,225,235,255}, 28);
            }
        }

        if (scr == SCR_SETTINGS && curGame()) {
            Game *g = curGame();
            fillRect(200, 88, 880, 648, {16, 18, 26, 245});
            SDL_SetRenderDrawColor(g_ren, 240, 200, 90, 255);
            SDL_FRect br = {200, 88, 880, 648}; SDL_RenderRect(g_ren, &br);
            drawText(std::string("設定 — ") + g->zh + " (" + g->code + ")", 240, 108, 30, {240,200,90,255});
            // PAL INSTALL.EXE is the HD installer, not a setup; F2 covers it.
            bool hasSetup = !ieq(g->code, "PAL") && !ieq(g->code, "MAGIC2") && !ieq(g->code, "DFORCE") &&
                            (fileExists(g_root + g->dir + "/SETUP.EXE") ||
                            fileExists(g_root + g->dir + "/INSTALL.EXE") ||
                            fileExists(g_root + g->dir + "/SETSOUND.EXE"));
            std::string rows[9] = {
                std::string("音樂來源：") + MUSICS[g->music],
                std::string("MIDI 輸出裝置：") + (g->midi.empty() ? "（系統預設）" : g->midi),
                std::string("OPL 音色：") + OPLS[g->opl],
                std::string("預設濾鏡：") + FILTERS[g->filter],
                std::string("手把語意鍵 (XInput)：") + (g->pad ? "開" : "關"),
                std::string("金手指 (RT/LT)：") + (g->cheat ? "開" : "關"),
                std::string("滑鼠操控：") + (g->mouse ? "開" : "關") +
                    (ieq(g->code, "ANGEL") || ieq(g->code, "MAGIC") || ieq(g->code, "MAGIC2") ? "（預設關，滑鼠主操控建議開啟）" :
                     ieq(g->code, "EVILAND") ? "（預設關，戰鬥選項適合鍵盤）" :
                     ieq(g->code, "PEVIL") ? "（原版無滑鼠）" : ""),
                std::string("存檔位置：saves\\") + g->code + "\\（與原版分離，啟動前驗證可寫）",
                std::string("呼叫原版 SETUP") + (hasSetup ? "（Enter 執行）" :
                    ieq(g->code, "PAL") ? "（仙劍請用上方 F2 音樂來源）" : "（此遊戲目錄無 SETUP）"),
            };
            for (int i = 0; i < 9; i++) {
                int y = 158 + i * 36;
                if (i == setSel) fillRect(224, y - 5, 832, 34, {52, 44, 24, 255});
                drawText(rows[i], 248, y, 22, i == setSel ? SDL_Color{255,230,160,255} : SDL_Color{220,225,235,255});
            }
            // F2 vs original SETUP: division of labour + DMA/IRQ advice,
            // so players entering SETUP know what values to pick.
            SDL_Color note{165,175,195,255}, noteHi{150,200,170,255};
            drawText("說明：日常設定用 F2 即可，不必進原版 SETUP。", 240, 492, 20, noteHi);
            drawText("音效／MIDI 裝置在此選，引擎自動合成設定（不改原始檔案）；", 240, 520, 19, note);
            drawText("原版 SETUP 保留給語音開關、控制方式等原版選項。", 240, 546, 19, note);
            drawText("若進 SETUP，建議值：Sound Blaster port 220h、IRQ 5、DMA 1", 240, 578, 19, note);
            drawText("（妖魔道 IRQ 7）；MIDI (MPU-401) port 330h、IRQ 2。", 240, 604, 19, note);
            drawText("引擎已依各遊戲對齊，維持建議值即可，亂改可能無聲。", 240, 630, 19, note);
            drawText("↑↓ 選擇，←→ 變更，Esc 返回（自動存 RetroDOS.ini）",
                     240, 668, 20, {150,160,180,255});
        }

        fillRect(0, 764, 1280, 36, {28, 32, 44, 255});
        drawText("↑↓選擇 PgUp/PgDn/滾輪翻頁 Home/End首末 打字搜尋 Enter啟動 F1說明 F2設定 Esc清除/離開",
                 28, 771, 19, {170, 180, 200, 255});
        SDL_RenderPresent(g_ren);

        if (!screenshot.empty() && ++frames >= 3) {
            SDL_Surface *shot = SDL_RenderReadPixels(g_ren, NULL);
            if (shot) { SDL_SaveBMP(shot, screenshot.c_str()); SDL_DestroySurface(shot); }
            running = false;
        }
        SDL_Delay(16);
    }
    SDL_DestroyRenderer(g_ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
