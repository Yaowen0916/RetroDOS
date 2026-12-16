// RetroClab98 — native Windows menu (no Python needed).
// Menu F1 help / F2 per-game settings (before launch only; the menu hides
// while a game runs, so in-game F1/F2 speed keys never conflict).
// Settings saved per game in RetroClab98.ini and passed to the engines
// through the environment variables they already read.
// Thanks first: karmasugar's rusty-bin (MIT) is the framework both
// games are built with. No game data is included; bring your own files.
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
typedef unsigned long PROPID;
#include <gdiplus.h>
// XInput loaded dynamically (no import lib needed).
struct XINPUT_GAMEPAD { WORD wButtons; BYTE bLeftTrigger, bRightTrigger;
  SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; };
struct XINPUT_STATE { DWORD dwPacketNumber; XINPUT_GAMEPAD Gamepad; };
typedef DWORD (WINAPI *XInputGetStateFn)(DWORD, XINPUT_STATE*);
static XInputGetStateFn pXInputGetState = nullptr;
#define XINPUT_GAMEPAD_DPAD_LEFT 0x0004
#define XINPUT_GAMEPAD_DPAD_RIGHT 0x0008
#define XINPUT_GAMEPAD_START 0x0010
#define XINPUT_GAMEPAD_A 0x1000
#include <string>
#include <vector>
using namespace Gdiplus;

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

struct Game {
    const wchar_t* key;      // ini section
    const wchar_t* title;    // primary display name (Chinese first)
    const wchar_t* subtitle; // original title / descriptor + year
    const wchar_t* exe;      // engine, same folder as menu
    const wchar_t* arg;      // game entry, relative
    const wchar_t* entry;    // display name
    const wchar_t* poster;
    const wchar_t* desc;
};
// Chinese name first where one exists. Rusty has no established
// Chinese title, so it keeps its original name with a Chinese
// descriptor in the subtitle instead of an invented translation.
static const Game GAMES[2] = {
    {L"Rusty", L"Rusty", L"女吸血鬼獵人 · 1993",
     L"rusty.exe", L"games\\rusty\\BOOT.COM", L"BOOT.COM",
     L"Rusty.jpg",
     L"C-Lab 1993 年 PC-98 動作遊戲《Rusty》。玩家操作女吸血鬼獵人 Rusty，"
     L"在哥德式城堡中跳躍、鞭打敵人、挑戰十個關卡。rusty-bin 原生重編譯版。"},
    {L"TMix", L"突擊美少女", L"Totsugeki! Mix · TMix · 1994",
     L"tmix.exe", L"games\\tmix\\TM.EXE",
     L"TM.EXE", L"TMix.jpg",
     L"C-Lab 1994 年 PC-98 動作遊戲《突擊美少女》。三位少女任選一人，"
     L"十個關卡，跳躍與攻擊並進。rusty-bin 風格原生重編譯版。"},
};

static std::wstring g_base, g_ini;
static int g_sel = 0;
static HWND g_main = nullptr;
static Image* g_poster[2] = {nullptr, nullptr};
static ULONG_PTR g_gdiplus = 0;

static std::wstring IniGet(const wchar_t* sec, const wchar_t* name,
                           const wchar_t* def) {
    wchar_t buf[128];
    GetPrivateProfileStringW(sec, name, def, buf, 128, g_ini.c_str());
    return buf;
}
static void IniSet(const wchar_t* sec, const wchar_t* name,
                   const std::wstring& v) {
    WritePrivateProfileStringW(sec, name, v.c_str(), g_ini.c_str());
}

// ---------- unified dark UI palette (shared across the Retro menus) ----------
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

// ---------- drawing helpers ----------
static void FillRectC(HDC dc, RECT r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}
static void FrameRectC(HDC dc, RECT r, COLORREF c, int w) {
    HPEN pen = CreatePen(PS_SOLID, w, c);
    HGDIOBJ oldP = SelectObject(dc, pen);
    HGDIOBJ oldB = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, oldP);
    SelectObject(dc, oldB);
    DeleteObject(pen);
}
static void RoundRectC(HDC dc, RECT r, COLORREF fill, COLORREF border,
                       int radius) {
    HBRUSH b = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldB = SelectObject(dc, b);
    HGDIOBJ oldP = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, oldB);
    SelectObject(dc, oldP);
    DeleteObject(b);
    DeleteObject(pen);
}
static HFONT MakeFont(int px, bool bold) {
    return CreateFontW(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0,
                       DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                       L"Microsoft JhengHei UI");
}
static void Text(HDC dc, const std::wstring& s, RECT r, COLORREF c, int px,
                 bool bold, UINT fmt) {
    HFONT f = MakeFont(px, bold);
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, s.c_str(), -1, &r, fmt);
    SelectObject(dc, old);
    DeleteObject(f);
}

// Layout: left game list, right poster + description (1180x760 client).
// Fonts are one step larger than the old card layout throughout.
static const int LIST_X = 32, LIST_W = 420, ROW_H = 104, ROW_GAP = 16;
static const int LIST_Y = 108;
static RECT RowRect(int i) {
    int y = LIST_Y + i * (ROW_H + ROW_GAP);
    return {LIST_X, y, LIST_X + LIST_W, y + ROW_H};
}
static const RECT POSTER_RECT = {484, 108, 484 + 330, 108 + 466};

static void Paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    // Double-buffer so selection changes do not flicker.
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);

    FillRectC(dc, rc, COL_BG);
    FillRectC(dc, {0, 0, rc.right, 68}, COL_HEADER);
    FillRectC(dc, {0, 68, rc.right, 70}, COL_BORDER);
    Text(dc, L"RetroClab98", {32, 12, 340, 58}, COL_ACCENT, 30,
         true, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Text(dc, L"PC-98 · C-Lab 原生重編譯", {348, 16, 700, 54}, COL_MUTED,
         19, false, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Text(dc, L"選單 F1 說明    F2 設定", {rc.right - 380, 16, rc.right - 32, 54},
         COL_TEXT, 19, true, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // Left: game list, Chinese name first and large.
    Text(dc, L"遊戲清單", {LIST_X, 80, LIST_X + LIST_W, 104}, COL_MUTED,
         17, true, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    for (int i = 0; i < 2; i++) {
        RECT row = RowRect(i);
        bool active = i == g_sel;
        RoundRectC(dc, row, active ? COL_ROW_SEL : COL_ROW,
                   active ? COL_ACCENT : COL_BORDER, 14);
        if (active)
            FillRectC(dc, {row.left, row.top + 12, row.left + 6,
                           row.bottom - 12}, COL_ACCENT);
        Text(dc, std::to_wstring(i + 1),
             {row.left + 22, row.top, row.left + 62, row.bottom},
             active ? COL_ACCENT : COL_MUTED, 30, true,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        Text(dc, GAMES[i].title,
             {row.left + 76, row.top + 14, row.right - 18, row.top + 58},
             RGB(0xFF, 0xFF, 0xFF), 29, true,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        Text(dc, GAMES[i].subtitle,
             {row.left + 76, row.top + 58, row.right - 18, row.bottom - 12},
             COL_MUTED, 17, false,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    Text(dc, L"↑↓ / ←→ 選擇，Enter 啟動\n數字 1 / 2 直接啟動，雙擊清單亦可",
         {LIST_X, LIST_Y + 2 * ROW_H + ROW_GAP + 18, LIST_X + LIST_W,
          LIST_Y + 2 * ROW_H + ROW_GAP + 84},
         COL_MUTED, 17, false, DT_LEFT | DT_WORDBREAK);
    // Menu-function card fills the left column and mirrors F1/F2.
    RECT info = {LIST_X, 440, LIST_X + LIST_W, 640};
    RoundRectC(dc, info, COL_PANEL, COL_BORDER, 14);
    Text(dc, L"選單功能（啟動前）", {info.left + 22, info.top + 16,
         info.right - 22, info.top + 52}, COL_ACCENT, 20, true,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Text(dc,
         L"F1  說明\n"
         L"F2  該遊戲設定（逐款保存）",
         {info.left + 22, info.top + 60, info.right - 22, info.bottom - 14},
         COL_TEXT, 18, false, DT_LEFT | DT_WORDBREAK);

    // Right: selected game's poster (aspect-preserved) + description.
    const Game& gm = GAMES[g_sel];
    RECT panel = {460, 84, rc.right - 32, 640};
    RoundRectC(dc, panel, COL_PANEL, COL_BORDER, 16);
    RECT img = POSTER_RECT;
    FillRectC(dc, img, COL_POSTER);
    if (g_poster[g_sel]) {
        Graphics g(dc);
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        UINT iw = g_poster[g_sel]->GetWidth(), ih = g_poster[g_sel]->GetHeight();
        int bw = img.right - img.left, bh = img.bottom - img.top;
        int w = bw, h = ih ? (int)((long long)bw * ih / iw) : bh;
        if (h > bh) { h = bh; w = ih ? (int)((long long)bh * iw / ih) : bw; }
        g.DrawImage(g_poster[g_sel], img.left + (bw - w) / 2,
                    img.top + (bh - h) / 2, w, h);
    } else {
        Text(dc, std::wstring(L"尚無海報\n") + gm.poster +
                     L"\n（選配，376×531）",
             {img.left + 12, img.top + 180, img.right - 12, img.top + 300},
             COL_MUTED, 19, false, DT_CENTER | DT_WORDBREAK);
    }
    FrameRectC(dc, img, COL_BORDER, 1);

    int tx = img.right + 28;
    Text(dc, gm.title, {tx, 108, panel.right - 28, 160},
         RGB(0xFF, 0xFF, 0xFF), 36, true,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    Text(dc, gm.subtitle, {tx, 160, panel.right - 28, 194}, COL_ACCENT,
         18, true, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    Text(dc, gm.desc, {tx, 208, panel.right - 28, 420}, COL_TEXT, 20,
         false, DT_LEFT | DT_WORDBREAK);
    std::wstring meta = std::wstring(L"入口 ") + gm.entry + L"\n引擎 " +
                        gm.exe + L"\n海報 " + gm.poster + L"（選配）";
    Text(dc, meta, {tx, 448, panel.right - 28, 574}, COL_MUTED, 18,
         false, DT_LEFT | DT_WORDBREAK);

    Text(dc,
         L"[1/2] 啟動   |   [↑↓/←→] 選擇 + [Enter] 啟動   |   選單 [F1] 說明   "
         L"[F2] 設定   [Esc] 離開      手把: D-Pad/左搖桿 選擇，A/Start 啟動",
         {32, 668, rc.right - 32, 706}, COL_MUTED, 17, false,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    BitBlt(screen, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

// ---------- launch ----------
static void Launch(int idx) {
    const Game& gm = GAMES[idx];
    std::wstring exe = g_base + L"\\" + gm.exe;
    std::wstring arg = g_base + L"\\" + gm.arg;
    if (!Exists(exe) || !Exists(arg)) {
        std::wstring msg = L"缺少:\n";
        if (!Exists(exe)) msg += exe + L"\n";
        if (!Exists(arg)) msg += arg + L"\n";
        msg += L"\n請把你自己的遊戲檔案放進 games 資料夾，"
               L"引擎 exe 放在 RetroClab98.exe 同一層。";
        MessageBoxW(g_main, msg.c_str(), L"找不到檔案", MB_ICONERROR);
        return;
    }
    if (IniGet(gm.key, L"confirm", L"1") == L"1") {
        std::wstring msg = L"啟動 " + std::wstring(gm.title) + L"？\n\n入口: " +
                           gm.entry + L"\n選單 F1 說明 / F2 設定請在啟動前調整。";
        if (MessageBoxW(g_main, msg.c_str(), L"啟動確認",
                        MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
            return;
    }
    // Settings -> environment variables the engines already read.
    auto setenv = [](const wchar_t* name, const std::wstring& v) {
        SetEnvironmentVariableW(name, v.empty() ? nullptr : v.c_str());
    };
    setenv(L"RETRO_GAME_ID", gm.key);
    setenv(L"RETRO_GAME_TITLE", gm.key);
    setenv(L"RUSTY_ASPECT",
           IniGet(gm.key, L"aspect", L"4:3") == L"16:10" ? L"16:10" : L"");
    setenv(L"RUSTY_SCALE", IniGet(gm.key, L"scale", L""));
    setenv(L"RUSTY_RENDERER",
           IniGet(gm.key, L"renderer", L"gpu") == L"cpu" ? L"cpu" : L"");
    std::wstring filter = IniGet(gm.key, L"filter", L"sharp");
    // Complete starting-filter list: the six F10 modes plus the legacy
    // GPU presentation modes. Previously only nearest/scanlines/crt were
    // passed through, so Original/xBRZ/hqx/Super Eagle/ScaleFX looked lost
    // in F2 even though F10 could still cycle to them in game.
    setenv(L"RUSTY_FILTER",
           (filter == L"sharp" || filter == L"original" ||
            filter == L"nearest" || filter == L"scanlines" ||
            filter == L"xbrz" || filter == L"hqx" ||
            filter == L"supereagle" || filter == L"crt" ||
            filter == L"scalefx")
               ? filter : L"");
    // CRT filter parameters (SSF2T-style; defaults Scanline 60%, Curvature
    // 30%, phosphor mask / glow / vignette on). Saved per game in the ini,
    // passed to the engines as RETRO_CRT_*; they clamp to range.
    setenv(L"RETRO_CRT_SCAN", IniGet(gm.key, L"crt_scan", L"60"));
    setenv(L"RETRO_CRT_CURVE", IniGet(gm.key, L"crt_curve", L"30"));
    setenv(L"RETRO_CRT_MASK", IniGet(gm.key, L"crt_mask", L"1"));
    setenv(L"RETRO_CRT_GLOW", IniGet(gm.key, L"crt_glow", L"1"));
    setenv(L"RETRO_CRT_VIGNETTE", IniGet(gm.key, L"crt_vignette", L"1"));
    setenv(L"RUSTY_GODMODE",
           (IniGet(gm.key, L"godmode", L"0") == L"1") ? L"1" : L"");
    setenv(L"RUSTY_MUTE", IniGet(gm.key, L"mute", L"0") == L"1" ? L"1" : L"");
    setenv(L"RUSTY_NO_STARTUP",
           IniGet(gm.key, L"skip_startup", L"0") == L"1" ? L"1" : L"");

    std::wstring cmd = L"\"" + exe + L"\" \"" + arg + L"\"";
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(0);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    ShowWindow(g_main, SW_HIDE);
    if (CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, 0,
                       nullptr, g_base.c_str(), &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        MessageBoxW(g_main, (std::wstring(gm.title) + L" 啟動失敗").c_str(),
                    L"啟動失敗", MB_ICONERROR);
    }
    ShowWindow(g_main, SW_SHOW);
    SetForegroundWindow(g_main);
    SetFocus(g_main);
}

// ---------- F1 help ----------
static const wchar_t* HELP_TEXT =
    L"RetroClab98 說明\r\n\r\n"
    L"感謝 karmasugar 的 rusty-bin（MIT），本專案是它的 fork／衍生。\r\n"
    L"遊戲請自備，本包不含遊戲與 ROM。\r\n\r\n"
    L"選單：↑↓ 選擇，Enter 啟動，F1 說明，F2 設定，Esc 離開。\r\n"
    L"手把：D-Pad／左搖桿選擇，A／Start 啟動。\r\n\r\n"
    L"放法：遊戲放 games\\rusty\\ 與 games\\tmix\\，\r\n"
    L"FONT.ROM 放 RetroClab98.exe 同一層。\r\n\r\n"
    L"操作：方向鍵移動，Z 跳，X 攻擊，Enter 確認，Esc 回遊戲選單。\r\n"
    L"手把：A=Z、X=X、Y=Z+X、Start=Enter、Select=暫停。\r\n\r\n"
    L"畫面：Alt+Enter／F11 全螢幕，F10 切換濾鏡。濾鏡在 F2 設定。\r\n\r\n"
    L"金手指：CAPS 無敵開／關，F12 過關。\r\n\r\n"
    L"Esc／F1 返回選單。";

static LRESULT CALLBACK HelpProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CTLCOLOREDIT) {
        SetTextColor((HDC)wp, COL_TEXT);
        SetBkColor((HDC)wp, COL_BG);
        static HBRUSH bg = CreateSolidBrush(COL_BG);
        return (LRESULT)bg;
    }
    if (msg == WM_KEYDOWN && (wp == VK_ESCAPE || wp == VK_F1)) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) { EnableWindow(g_main, TRUE); SetFocus(g_main); }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
static void ShowHelp(HINSTANCE inst) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = HelpProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(COL_BG);
    wc.lpszClassName = L"RetroClab98Help";
    RegisterClassW(&wc);
    HWND win = CreateWindowExW(0, wc.lpszClassName, L"RetroClab98 說明（選單 F1）",
                               WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                               CW_USEDEFAULT, CW_USEDEFAULT, 860, 680,
                               g_main, nullptr, inst, nullptr);
    HWND edit = CreateWindowExW(
        0, L"EDIT", HELP_TEXT,
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
            ES_AUTOVSCROLL,
        0, 0, 860, 680, win, nullptr, inst, nullptr);
    HFONT f = MakeFont(19, false);
    SendMessageW(edit, WM_SETFONT, (WPARAM)f, TRUE);
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(18, 18));
    EnableWindow(g_main, FALSE);
    ShowWindow(win, SW_SHOW);
    SetFocus(win);
}

// ---------- F2 settings ----------
struct Row { const wchar_t* name; const wchar_t* label;
             const wchar_t* def; std::vector<const wchar_t*> values; };
static const std::vector<Row> ROWS = {
    {L"aspect", L"畫面比例", L"4:3", {L"4:3", L"16:10"}},
    {L"scale", L"視窗倍率", L"1", {L"1", L"2", L"3"}},
    {L"renderer", L"渲染", L"gpu", {L"gpu", L"cpu"}},
    {L"filter", L"起始濾鏡（Original/xBRZ/hqx/Super Eagle/CRT/ScaleFX）", L"sharp",
     {L"sharp", L"original", L"nearest", L"scanlines", L"xbrz", L"hqx",
      L"supereagle", L"crt", L"scalefx"}},
    // CRT parameters, SSF2T-style defaults: Scanline 60%, Curvature 30%,
    // phosphor mask / glow / vignette on (1).
    {L"crt_scan", L"CRT 掃描線 Scanline %", L"60",
     {L"0", L"20", L"40", L"60", L"80", L"100"}},
    {L"crt_curve", L"CRT 曲率 Curvature %", L"30",
     {L"0", L"10", L"20", L"30", L"40", L"60", L"100"}},
    {L"crt_mask", L"CRT 磷光罩 Phosphor mask（1=開）", L"1", {L"1", L"0"}},
    {L"crt_glow", L"CRT 輝光 Glow（1=開）", L"1", {L"1", L"0"}},
    {L"crt_vignette", L"CRT 暗角 Vignette（1=開）", L"1", {L"1", L"0"}},
    {L"godmode", L"啟動即無敵（含 MP 全滿）", L"0", {L"0", L"1"}},
    {L"mute", L"靜音", L"0", {L"0", L"1"}},
    {L"skip_startup", L"跳過開頭 logo (TMix)", L"0", {L"0", L"1"}},
    {L"confirm", L"啟動前確認", L"1", {L"1", L"0"}},
};
static HWND g_combo[14];
static int g_settingsGame = 0;

static std::wstring DetectionText(int idx) {
    const Game& gm = GAMES[idx];
    auto mark = [](bool ok) -> std::wstring { return ok ? L"OK " : L"缺 "; };
    std::wstring s;
    s += mark(Exists(g_base + L"\\" + gm.exe)) + L"引擎 " + gm.exe + L"\r\n";
    s += mark(Exists(g_base + L"\\" + gm.arg)) + L"遊戲 " + gm.arg + L"\r\n";
    s += mark(Exists(g_base + L"\\FONT.ROM")) +
         L"FONT.ROM (缺了選單文字空白)\r\n";
    s += mark(Exists(g_base + L"\\ym2608_adpcm_rom.bin")) +
         L"ym2608_adpcm_rom.bin (缺了鼓聲消失)\r\n";
    s += mark(Exists(g_base + L"\\" + gm.poster)) + L"海報 " + gm.poster +
         L" (選配)\r\n↑↓ 選列，←→ 循環選擇（也可點下拉），不用打字；F2/Enter 儲存，Esc 取消。";
    return s;
}
static void SaveSettings(HWND win) {
    const wchar_t* key = GAMES[g_settingsGame].key;
    for (size_t i = 0; i < ROWS.size(); i++) {
        wchar_t buf[64];
        GetWindowTextW(g_combo[i], buf, 64);
        IniSet(key, ROWS[i].name, buf);
    }
    DestroyWindow(win);
}
// F2 is pick-from-a-list, never type-it-yourself (Chang 2026-12-15):
// every row is a CBS_DROPDOWNLIST combo; Left/Right cycle choices,
// Up/Down/Tab move between rows, Esc cancels, F2/Enter saves.
static LRESULT CALLBACK SettingsChildProc(HWND h, UINT msg, WPARAM wp,
                                          LPARAM lp) {
    WNDPROC orig = (WNDPROC)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_KEYDOWN) {
        wchar_t cls[32];
        bool combo = GetClassNameW(h, cls, 32) &&
                     !lstrcmpiW(cls, L"ComboBox");
        bool dropped = combo && SendMessageW(h, CB_GETDROPPEDSTATE, 0, 0);
        if (wp == VK_ESCAPE && !dropped) {
            PostMessageW(GetParent(h), WM_COMMAND, IDCANCEL, 0);
            return 0;
        }
        if (wp == VK_F2 || (wp == VK_RETURN && !dropped)) {
            PostMessageW(GetParent(h), WM_COMMAND, IDOK, 0);
            return 0;
        }
        if (!dropped && combo && (wp == VK_LEFT || wp == VK_RIGHT)) {
            int n = (int)SendMessageW(h, CB_GETCOUNT, 0, 0);
            int cur = (int)SendMessageW(h, CB_GETCURSEL, 0, 0);
            if (n > 0)
                SendMessageW(h, CB_SETCURSEL,
                             cur < 0 ? 0
                                     : (cur + (wp == VK_LEFT ? -1 : 1) + n) % n,
                             0);
            return 0;
        }
        if (!dropped && (wp == VK_UP || wp == VK_DOWN || wp == VK_TAB)) {
            bool back = wp == VK_UP ||
                        (wp == VK_TAB && GetKeyState(VK_SHIFT) < 0);
            HWND next = GetNextDlgTabItem(GetParent(h), h, back);
            if (next) SetFocus(next);
            return 0;
        }
    }
    return CallWindowProcW(orig, h, msg, wp, lp);
}
static void SubclassSettingsChild(HWND ctl) {
    WNDPROC orig = (WNDPROC)SetWindowLongPtrW(
        ctl, GWLP_WNDPROC, (LONG_PTR)SettingsChildProc);
    SetWindowLongPtrW(ctl, GWLP_USERDATA, (LONG_PTR)orig);
}
static LRESULT CALLBACK SettingsProc(HWND hwnd, UINT msg, WPARAM wp,
                                     LPARAM lp) {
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
    if (msg == WM_DESTROY) { EnableWindow(g_main, TRUE); SetFocus(g_main); }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
static void ShowSettings(HINSTANCE inst) {
    g_settingsGame = g_sel;
    const Game& gm = GAMES[g_sel];
    WNDCLASSW wc{};
    wc.lpfnWndProc = SettingsProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(COL_BG);
    wc.lpszClassName = L"RetroClab98Settings";
    RegisterClassW(&wc);
    std::wstring title = L"選單 F2 設定（啟動前）— " + std::wstring(gm.title);
    HWND win = CreateWindowExW(0, wc.lpszClassName, title.c_str(),
                               WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                               CW_USEDEFAULT, CW_USEDEFAULT, 660, 780,
                               g_main, nullptr, inst, nullptr);
    HFONT f = MakeFont(19, false);
    for (size_t i = 0; i < ROWS.size(); i++) {
        HWND lbl = CreateWindowExW(0, L"STATIC", ROWS[i].label,
                                   WS_CHILD | WS_VISIBLE, 24, 16 + (int)i * 40,
                                   380, 30, win, nullptr, inst, nullptr);
        SendMessageW(lbl, WM_SETFONT, (WPARAM)f, TRUE);
        g_combo[i] = CreateWindowExW(
            0, L"COMBOBOX", nullptr,
            WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP, 420,
            12 + (int)i * 40, 200, 240, win, nullptr, inst, nullptr);
        SendMessageW(g_combo[i], WM_SETFONT, (WPARAM)f, TRUE);
        std::wstring cur = IniGet(gm.key, ROWS[i].name, ROWS[i].def);
        int sel = 0;
        for (size_t v = 0; v < ROWS[i].values.size(); v++) {
            SendMessageW(g_combo[i], CB_ADDSTRING, 0, (LPARAM)ROWS[i].values[v]);
            if (cur == ROWS[i].values[v]) sel = (int)v;
        }
        SendMessageW(g_combo[i], CB_SETCURSEL, sel, 0);
        SubclassSettingsChild(g_combo[i]);
    }
    HWND det = CreateWindowExW(0, L"STATIC", DetectionText(g_sel).c_str(),
                               WS_CHILD | WS_VISIBLE, 24, 584, 600, 100, win,
                               nullptr, inst, nullptr);
    SendMessageW(det, WM_SETFONT, (WPARAM)MakeFont(16, false), TRUE);
    HWND ok = CreateWindowExW(0, L"BUTTON", L"儲存 (Enter)",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 24, 692,
                              180, 42, win, (HMENU)IDOK, inst, nullptr);
    HWND cancel = CreateWindowExW(0, L"BUTTON", L"取消 (Esc)",
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP, 224, 692, 180, 42,
                                  win, (HMENU)IDCANCEL, inst, nullptr);
    SendMessageW(ok, WM_SETFONT, (WPARAM)f, TRUE);
    SendMessageW(cancel, WM_SETFONT, (WPARAM)f, TRUE);
    SubclassSettingsChild(ok);
    SubclassSettingsChild(cancel);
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
        bool left = (b & (XINPUT_GAMEPAD_DPAD_LEFT)) ||
                    st.Gamepad.sThumbLX < -16000;
        bool right = (b & (XINPUT_GAMEPAD_DPAD_RIGHT)) ||
                     st.Gamepad.sThumbLX > 16000;
        DWORD now = GetTickCount();
        if ((left || right) && now >= g_padHeldUntil) {
            g_sel = (g_sel + (right ? 1 : 1)) % 2;  // two games: toggle
            InvalidateRect(g_main, nullptr, TRUE);
            g_padHeldUntil = now + 350;
        }
        WORD pressed = b & ~g_padPrev;
        if (pressed & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START))
            Launch(g_sel);
        g_padPrev = b;
        break;
    }
}
static LRESULT CALLBACK MainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: Paint(hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_TIMER: PollPad(); return 0;
    case WM_LBUTTONDOWN: {
        POINT pt{LOWORD(lp), HIWORD(lp)};
        for (int i = 0; i < 2; i++) {
            RECT r = RowRect(i);
            if (PtInRect(&r, pt)) { g_sel = i; InvalidateRect(hwnd, nullptr, TRUE); }
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        POINT pt{LOWORD(lp), HIWORD(lp)};
        for (int i = 0; i < 2; i++) {
            RECT r = RowRect(i);
            if (PtInRect(&r, pt)) { g_sel = i; Launch(i); }
        }
        return 0;
    }
    case WM_KEYDOWN:
        switch (wp) {
        case VK_LEFT: case VK_UP:
            g_sel = (g_sel + 1) % 2; InvalidateRect(hwnd, nullptr, TRUE); break;
        case VK_RIGHT: case VK_DOWN:
            g_sel = (g_sel + 1) % 2; InvalidateRect(hwnd, nullptr, TRUE); break;
        case '1': g_sel = 0; Launch(0); break;
        case '2': g_sel = 1; Launch(1); break;
        case VK_RETURN: Launch(g_sel); break;
        case VK_F1: ShowHelp(g_inst); break;
        case VK_F2: ShowSettings(g_inst); break;
        case VK_ESCAPE: DestroyWindow(hwnd); break;
        }
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int show) {
    g_inst = inst;
    for (const wchar_t* dll : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
        if (HMODULE h = LoadLibraryW(dll)) {
            pXInputGetState = (XInputGetStateFn)GetProcAddress(h, "XInputGetState");
            if (pXInputGetState) break;
        }
    }
    g_base = BaseDir();
    g_ini = g_base + L"\\RetroClab98.ini";
    GdiplusStartupInput gsi;
    GdiplusStartup(&g_gdiplus, &gsi, nullptr);
    for (int i = 0; i < 2; i++) {
        std::wstring p = g_base + L"\\" + GAMES[i].poster;
        if (Exists(p)) g_poster[i] = new Image(p.c_str());
    }
    WNDCLASSW wc{};
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(COL_BG);
    wc.lpszClassName = L"RetroClab98";
    RegisterClassW(&wc);
    RECT wr{0, 0, 1180, 760};
    AdjustWindowRect(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                              WS_MINIMIZEBOX, FALSE);
    g_main = CreateWindowExW(0, wc.lpszClassName, L"RetroClab98",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                                 WS_MINIMIZEBOX,
                             CW_USEDEFAULT, CW_USEDEFAULT, wr.right - wr.left,
                             wr.bottom - wr.top, nullptr, nullptr, inst,
                             nullptr);
    SetTimer(g_main, 1, 50, nullptr);
    ShowWindow(g_main, show);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    for (auto* p : g_poster) delete p;
    GdiplusShutdown(g_gdiplus);
    return 0;
}
