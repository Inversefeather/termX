#include "ui/App.h"

#include <winsock2.h>
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <commctrl.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/Config.h"
#include "core/Crypto.h"
#include "core/Log.h"
#include "core/ScriptEngine.h"
#include "core/StringUtil.h"
#include "core/Terminal.h"
#include "core/VbsScript.h"
#include "core/Types.h"
#include "ui/Dialogs.h"
#include "ui/InputPolicy.h"
#include "ui/LayoutPolicy.h"
#include "ui/MenuPolicy.h"
#include "ui/ReconnectPolicy.h"
#include "ui/StatusPolicy.h"
#include "ui/TerminalView.h"
#include "ui/resource.h"

namespace tx {
// Implemented by the serial protocol backend.
std::vector<std::string> listSerialPorts();
}
#include "ui/Theme.h"

namespace tx {
namespace {

constexpr UINT WM_TERM_DATA = WM_APP + 1;
constexpr UINT WM_TAB_ENDED = WM_APP + 2;
constexpr UINT WM_CONNECT_DONE = WM_APP + 3;
constexpr UINT WM_SCRIPT_DONE = WM_APP + 4;   // script finished / cancelled
constexpr UINT WM_SCRIPT_LOG = WM_APP + 5;    // script wants a line in terminal
constexpr UINT WM_SCRIPT_SEND = WM_APP + 6;   // script injects keys into a tab
constexpr UINT WM_RESIZE_SYNC = WM_APP + 7;   // late PTY size re-sync after first output

// Dragging a window produces a burst of WM_SIZE. Reflowing every message is
// both expensive and visually jumpy; commit once 150ms after the last size.
constexpr UINT_PTR kResizeDebounceTimer = 0x544D31; // "TM1"
constexpr UINT kResizeDebounceMs = 150;
constexpr UINT_PTR kBlinkTimer = 0x544D32; // "TM2" - 500ms cursor blink

constexpr int kTabLeft = 6;
constexpr int kTabWidth = 168;
constexpr int kTabGap = 2;
constexpr int kAddTabWidth = 28;

struct ConnectResult {
    bool ok = false;
    std::string err;
    int seq = 0;                     // ignores late results from older attempts
};

struct Tab {
    int id = 0;
    SessionProfile profile;
    std::shared_ptr<Protocol> proto;
    std::shared_ptr<Terminal> term;
    SessionLog log;
    std::thread reader;
    int connectSeq = 0;
    std::atomic<bool> stop{false};
    std::atomic<bool> connected{false};
    std::string status;
    Terminal::Pos selStart{};
    Terminal::Pos selEnd{};
    bool selecting = false;
    // Interactive SSH password prompt (in-terminal, no modal dialog).
    bool awaitingPassword = false;
    std::string pendingPassword;
    // A dropped link keeps this tab and its terminal buffer. Enter reconnects
    // in place instead of opening a new tab.
    bool linkLost = false;
    // Rolling output capture used by the script engine's WaitForString.
    // Shared with the script thread so closing/reconnecting a tab cannot
    // leave that thread dereferencing a destroyed Tab (use-after-free).
    std::shared_ptr<ScriptCapture> scriptCapture =
        std::make_shared<ScriptCapture>();

    // Chunk-safe byte-to-UTF-8 decoding. A socket read can end in the middle
    // of a Chinese character; the decoder carries those bytes into the next
    // read instead of dropping or garbling them.
    StreamDecoder decoder;

    // Output queue: the reader thread appends here and signals the UI thread
    // with a single notification. Posting one message per read could overflow
    // the Windows message queue under heavy output (e.g. `tail -f`), losing
    // the tail of the stream.
    std::mutex outMu;
    std::string outBuf;
    bool outPending = false;
    // Grid used when the PTY/channel was created. If the window changed while
    // connecting we re-send the size once the first output arrives, because
    // some shells cache COLUMNS/LINES before processing SIGWINCH.
    int createdCols = 0;
    int createdRows = 0;
    bool sizeSynced = false;
};

struct State {
    HINSTANCE hInst = nullptr;
    HWND hwnd = nullptr;
    HWND hwndAccel = nullptr;
    std::vector<std::unique_ptr<Tab>> tabs;
    int active = -1;
    AppConfig cfg;
    int themeIdx = 0;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
    HFONT uiFont = nullptr;
    HFONT uiBoldFont = nullptr;
    HFONT heroFont = nullptr;
    int cellW = 8;
    int cellH = 16;
    int cols = 80;
    int rows = 24;
    int tabHeight = 38;
    int statusHeight = 30;
    int hoverTab = -1;
    HWND tipWnd = nullptr;             // tooltip showing full (unclipped) tab names
    std::wstring tipText;
    bool hoverClose = false;
    bool hoverAdd = false;
    int hoverStart = -1;              // hit id on the start page, -1 = none
    std::wstring startSearch;         // filters recent sessions on the start page
    bool startSearchFocused = false;
    // Cached off-screen buffer: recreating a full-window bitmap on every paint
    // was the main source of input lag.
    HDC memDc = nullptr;
    HBITMAP memBmp = nullptr;
    int memW = 0;
    int memH = 0;
    std::atomic<int> nextId{1};
    std::wstring findQuery;
    bool findForward = true;
    int findRow = 0;
    int findPos = 0;
    bool fullscreen = false;
    RECT savedRect{};
    bool suppressChar = false;
    Utf16Input textInput;             // joins WM_CHAR surrogate pairs
    // DirectWrite/Direct2D renderer. Null when D2D/DWrite is unavailable.
    std::unique_ptr<TerminalView> termView;
    // Script engine: a single script runs at a time against the active tab.
    std::atomic<bool> scriptRunning{false};
    std::atomic<bool> scriptCancel{false};
    int scriptTabId = -1;
    std::string scriptName;
};

State* g_state = nullptr;

uint32_t toColorRef(uint32_t rgb) {
    return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}

// GDI brushes are cheap to cache and expensive to create/delete per frame.
HBRUSH colorBrush(uint32_t rgb) {
    static std::map<uint32_t, HBRUSH> cache;
    auto it = cache.find(rgb);
    if (it != cache.end()) return it->second;
    HBRUSH br = CreateSolidBrush(toColorRef(rgb));
    cache.emplace(rgb, br);
    return br;
}

bool rectsOverlap(const RECT& a, const RECT& b) {
    return a.left < b.right && a.right > b.left &&
           a.top < b.bottom && a.bottom > b.top;
}

RECT tabRectOf(State* s) {
    RECT rc{};
    GetClientRect(s->hwnd, &rc);
    return RECT{0, 0, rc.right, s->tabHeight};
}

RECT termRectOf(State* s) {
    RECT rc{};
    GetClientRect(s->hwnd, &rc);
    return RECT{0, s->tabHeight, rc.right, rc.bottom - s->statusHeight};
}

// ------------------------------------------------------------- start page
// Shown while there are no open sessions. Drawing and hit testing share this
// layout so the clickable region always matches what the user sees.
constexpr int kStartMaxSessions = 9;
constexpr int kStartSessionCols = 3;

enum StartHit {
    START_NONE = -1,
    START_LOCAL = 0,
    START_NEW = 1,
    START_SEARCH = 2,
    START_SESSION = 3
};

struct StartLayout {
    RECT title{};
    RECT localBtn{};
    RECT newBtn{};
    RECT search{};
    RECT panel{};
    RECT items[kStartMaxSessions]{};
    int itemCount = 0;
    RECT footer{};
};

std::wstring startLower(std::wstring text) {
    for (wchar_t& c : text) c = static_cast<wchar_t>(std::towlower(c));
    return text;
}

// Most recently saved first, optionally filtered by the start page search box.
std::vector<const SessionProfile*> startSessions(State* s) {
    std::wstring query = startLower(s->startSearch);
    std::vector<const SessionProfile*> out;
    for (auto it = s->cfg.sessions.rbegin();
         it != s->cfg.sessions.rend() && out.size() < kStartMaxSessions; ++it) {
        if (!query.empty()) {
            std::wstring hay = startLower(utf8ToWide(it->name)) + L" " +
                               startLower(utf8ToWide(it->host)) + L" " +
                               startLower(utf8ToWide(it->username));
            if (hay.find(query) == std::wstring::npos) continue;
        }
        out.push_back(&*it);
    }
    return out;
}

StartLayout startLayout(State* s) {
    StartLayout L{};
    RECT area = termRectOf(s);
    int cx = (area.left + area.right) / 2;
    int contentW = std::min(720, std::max(280, static_cast<int>(area.right - area.left) - 48));
    int panelW = std::min(contentW, 680);
    int left = cx - contentW / 2;
    int panelLeft = cx - panelW / 2;

    auto sessions = startSessions(s);
    L.itemCount = static_cast<int>(sessions.size());
    int rows = std::max(1, (L.itemCount + kStartSessionCols - 1) / kStartSessionCols);

    const int titleH = 48;
    const int btnH = 34, btnW = 172, btnGap = 20;
    const int searchH = 30, searchW = std::min(contentW, 470);
    const int panelH = 30 + rows * 26 + 12;
    const int footerH = 22;
    int totalH = titleH + 22 + btnH + 12 + searchH + 16 + panelH + 12 + footerH;
    int top = area.top + std::max(12, (static_cast<int>(area.bottom - area.top) - totalH) / 2 - 12);

    L.title = RECT{left, top, left + contentW, top + titleH};
    int by = L.title.bottom + 22;
    L.localBtn = RECT{cx - btnW - btnGap / 2, by, cx - btnGap / 2, by + btnH};
    L.newBtn = RECT{cx + btnGap / 2, by, cx + btnGap / 2 + btnW, by + btnH};
    int sy = by + btnH + 12;
    L.search = RECT{cx - searchW / 2, sy, cx + (searchW + 1) / 2, sy + searchH};
    int py = sy + searchH + 16;
    L.panel = RECT{panelLeft, py, panelLeft + panelW, py + panelH};

    int colW = (panelW - 20) / kStartSessionCols;
    for (int i = 0; i < L.itemCount; ++i) {
        int col = i % kStartSessionCols;
        int row = i / kStartSessionCols;
        int ix = L.panel.left + 10 + col * colW;
        int iy = L.panel.top + 32 + row * 26;
        L.items[i] = RECT{ix, iy,
                          std::min(ix + colW - 6, static_cast<int>(L.panel.right) - 8),
                          iy + 24};
    }
    L.footer = RECT{left, L.panel.bottom + 12, left + contentW, L.panel.bottom + 12 + footerH};
    return L;
}

bool startPointInRect(const RECT& r, int x, int y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

int hitStart(State* s, int x, int y) {
    if (!s->tabs.empty()) return START_NONE;
    StartLayout L = startLayout(s);
    if (startPointInRect(L.localBtn, x, y)) return START_LOCAL;
    if (startPointInRect(L.newBtn, x, y)) return START_NEW;
    if (startPointInRect(L.search, x, y)) return START_SEARCH;
    for (int i = 0; i < L.itemCount; ++i)
        if (startPointInRect(L.items[i], x, y)) return START_SESSION + i;
    return START_NONE;
}

uint32_t blendColor(uint32_t a, uint32_t b, int t) {
    t = std::max(0, std::min(100, t));
    auto mix = [&](int shift) {
        int ca = (a >> shift) & 0xFF;
        int cb = (b >> shift) & 0xFF;
        return static_cast<uint32_t>(ca + (cb - ca) * t / 100);
    };
    return (mix(16) << 16) | (mix(8) << 8) | mix(0);
}

uint32_t shadeColor(uint32_t c, int delta) {
    auto ch = [&](int shift) {
        int v = static_cast<int>((c >> shift) & 0xFF) + delta;
        return static_cast<uint32_t>(std::max(0, std::min(255, v)));
    };
    return (ch(16) << 16) | (ch(8) << 8) | ch(0);
}

void fillGradient(HDC dc, const RECT& rc, uint32_t top, uint32_t bottom) {
    int h = rc.bottom - rc.top;
    if (h <= 0 || rc.right <= rc.left) return;
    for (int y = rc.top; y < rc.bottom; ++y) {
        uint32_t c = blendColor(top, bottom, (y - rc.top) * 100 / h);
        RECT line{rc.left, y, rc.right, y + 1};
        FillRect(dc, &line, colorBrush(c));
    }
}

int textWidth(HDC dc, const wchar_t* text, HFONT font) {
    HFONT old = static_cast<HFONT>(SelectObject(dc, font));
    SIZE sz{};
    GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &sz);
    SelectObject(dc, old);
    return static_cast<int>(sz.cx);
}

void paintChip(HDC dc, const RECT& rc, const wchar_t* text, uint32_t bg,
               uint32_t fg, HFONT font) {
    HPEN pen = CreatePen(PS_SOLID, 1, toColorRef(shadeColor(bg, -14)));
    HBRUSH oldBr = static_cast<HBRUSH>(SelectObject(dc, colorBrush(bg)));
    HPEN oldPen = static_cast<HPEN>(SelectObject(dc, pen));
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, 10, 10);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBr);
    DeleteObject(pen);

    HFONT oldFont = static_cast<HFONT>(SelectObject(dc, font));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, toColorRef(fg));
    DrawTextW(dc, text, -1, const_cast<RECT*>(&rc),
              DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, oldFont);
}

Tab* activeTab(State* s) {
    if (s->active < 0 || s->active >= static_cast<int>(s->tabs.size())) return nullptr;
    return s->tabs[s->active].get();
}

Tab* findTab(State* s, int id) {
    for (auto& t : s->tabs) if (t->id == id) return t.get();
    return nullptr;
}

void setStatus(Tab* t, const std::string& status) {
    if (t) t->status = status;
}

void appendLineToTerminal(Tab* t, const std::string& text) {
    if (!t || !t->term) return;
    std::string line = text;
    line += "\r\n";
    t->term->feed(line.data(), line.size());
}

// ------------------------------------------------------------------ metrics

void releaseBuffer(State* s) {
    if (s->memBmp) { DeleteObject(s->memBmp); s->memBmp = nullptr; }
    if (s->memDc) { DeleteDC(s->memDc); s->memDc = nullptr; }
    s->memW = s->memH = 0;
}

void ensureBuffer(State* s, HDC hdc, int w, int h) {
    if (s->memDc && s->memBmp && s->memW == w && s->memH == h) return;
    releaseBuffer(s);
    s->memDc = CreateCompatibleDC(hdc);
    s->memBmp = CreateCompatibleBitmap(hdc, w, h);
    SelectObject(s->memDc, s->memBmp);
    s->memW = w;
    s->memH = h;
}

void releaseFonts(State* s) {
    releaseBuffer(s);
    if (s->font) DeleteObject(s->font);
    if (s->boldFont) DeleteObject(s->boldFont);
    if (s->uiFont) DeleteObject(s->uiFont);
    if (s->uiBoldFont) DeleteObject(s->uiBoldFont);
    if (s->heroFont) DeleteObject(s->heroFont);
    s->font = s->boldFont = nullptr;
    s->uiFont = s->uiBoldFont = s->heroFont = nullptr;
}

void recomputeMetrics(State* s) {
    releaseFonts(s);
    std::wstring face = utf8ToWide(s->cfg.fontName);
    LOGFONTW lf{};
    lf.lfHeight = -s->cfg.fontSize;
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    wcsncpy(lf.lfFaceName, face.c_str(), LF_FACESIZE - 1);
    lf.lfFaceName[LF_FACESIZE - 1] = L'\0';
    s->font = CreateFontIndirectW(&lf);
    lf.lfWeight = FW_BOLD;
    s->boldFont = CreateFontIndirectW(&lf);

    auto makeUiFont = [](int size, int weight) {
        LOGFONTW ui{};
        ui.lfHeight = -size;
        ui.lfWeight = weight;
        ui.lfCharSet = DEFAULT_CHARSET;
        ui.lfQuality = CLEARTYPE_QUALITY;
        wcscpy(ui.lfFaceName, L"Segoe UI");
        return CreateFontIndirectW(&ui);
    };
    s->uiFont = makeUiFont(11, FW_NORMAL);
    s->uiBoldFont = makeUiFont(11, FW_SEMIBOLD);
    s->heroFont = makeUiFont(30, FW_LIGHT);

    HDC dc = GetDC(s->hwnd);
    SIZE sz{};
    SelectObject(dc, s->font);
    GetTextExtentPoint32W(dc, L"M", 1, &sz);
    ReleaseDC(s->hwnd, dc);
    s->cellW = std::max(6, static_cast<int>(sz.cx));
    s->cellH = std::max(10, static_cast<int>(sz.cy));

    RECT rc{};
    GetClientRect(s->hwnd, &rc);
    const TermSize grid = termSizeFor(static_cast<int>(rc.right),
                                      static_cast<int>(rc.bottom),
                                      s->tabHeight, s->statusHeight,
                                      s->cellW, s->cellH);
    s->cols = grid.cols;
    s->rows = grid.rows;
    // Debounce the expensive buffer reflow and PTY resize. Font metrics and
    // layout above still update immediately so the window never looks stale.
    KillTimer(s->hwnd, kResizeDebounceTimer);
    SetTimer(s->hwnd, kResizeDebounceTimer, kResizeDebounceMs, nullptr);
    InvalidateRect(s->hwnd, nullptr, TRUE);
}

void syncTerminalView(State* s) {
    if (!s->termView) return;
    TerminalView::Options o = s->termView->options();
    o.cellW = s->cellW;
    o.cellH = s->cellH;
    o.fontSize = static_cast<float>(std::max(6, s->cfg.fontSize));
    o.fontFamily = utf8ToWide(s->cfg.fontName);
    o.theme = s->themeIdx == 1 ? TerminalView::Theme::Light
            : s->themeIdx == 2 ? TerminalView::Theme::Solarized
                               : TerminalView::Theme::Dark;
    s->termView->setOptions(o);
}

void applyTerminalResize(State* s) {
    for (auto& t : s->tabs) {
        if (t->term && (t->term->cols() != s->cols || t->term->rows() != s->rows))
            t->term->resize(s->cols, s->rows);
        if (t->connected && t->proto) t->proto->resize(s->cols, s->rows);
    }
    InvalidateRect(s->hwnd, nullptr, FALSE);
}

// ------------------------------------------------------------------- drawing

void drawTabs(State* s, HDC dc, const RECT& rc) {
    const Theme& th = kThemes[s->themeIdx];
    fillGradient(dc, rc, th.tabBg, shadeColor(th.tabBg, -9));

    RECT bottomLine{rc.left, rc.bottom - 1, rc.right, rc.bottom};
    FillRect(dc, &bottomLine, colorBrush(th.divider));

    int x = kTabLeft;
    HFONT oldFont = static_cast<HFONT>(SelectObject(dc, s->uiFont));
    for (size_t i = 0; i < s->tabs.size(); ++i) {
        Tab* t = s->tabs[i].get();
        RECT item{x, 5, x + kTabWidth, s->tabHeight - 4};
        bool activeTabFlag = (static_cast<int>(i) == s->active);
        bool hovered = (static_cast<int>(i) == s->hoverTab);
        uint32_t fill = activeTabFlag ? th.tabActiveBg
                                      : (hovered ? th.tabHoverBg : shadeColor(th.tabBg, 4));

        FillRect(dc, &item, colorBrush(fill));
        HPEN pen = CreatePen(PS_SOLID, 1,
                             toColorRef(activeTabFlag ? shadeColor(th.accent, -55) : th.border));
        HPEN oldPen = static_cast<HPEN>(SelectObject(dc, pen));
        HBRUSH oldBrush = static_cast<HBRUSH>(SelectObject(dc, GetStockObject(NULL_BRUSH)));
        Rectangle(dc, item.left, item.top, item.right, item.bottom);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(pen);

        if (activeTabFlag) {
            RECT bar{item.left + 1, item.top + 1, item.right - 1, item.top + 3};
            FillRect(dc, &bar, colorBrush(th.accent));
        }

        // Connection indicator: accent when live, muted when disconnected.
        uint32_t dotColor = t->connected ? th.accent : th.statusMuted;
        int cy = (item.top + item.bottom) / 2;
        RECT dot{item.left + 9, cy - 3, item.left + 15, cy + 3};
        HPEN dotPen = CreatePen(PS_SOLID, 1, toColorRef(shadeColor(dotColor, -35)));
        HBRUSH oldBr = static_cast<HBRUSH>(SelectObject(dc, colorBrush(dotColor)));
        HPEN oldPe = static_cast<HPEN>(SelectObject(dc, dotPen));
        Ellipse(dc, dot.left, dot.top, dot.right, dot.bottom);
        SelectObject(dc, oldPe);
        SelectObject(dc, oldBr);
        DeleteObject(dotPen);

        std::wstring label = utf8ToWide(t->profile.name);
        if (!t->connected) label += L" [断开]";
        RECT text = item;
        text.left += 22;
        text.right -= 24;
        SelectObject(dc, activeTabFlag ? s->uiBoldFont : s->uiFont);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, toColorRef(activeTabFlag ? th.tabActiveText : th.tabText));
        DrawTextW(dc, label.c_str(), -1, &text,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        RECT close{item.right - 22, item.top + 5, item.right - 7, item.bottom - 5};
        if (hovered && s->hoverClose)
            FillRect(dc, &close, colorBrush(shadeColor(fill, 18)));
        SelectObject(dc, s->uiFont);
        SetTextColor(dc, toColorRef(activeTabFlag ? th.tabActiveText : th.tabText));
        DrawTextW(dc, L"×", -1, &close, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        x += kTabWidth + kTabGap;
        if (x + kTabWidth + kAddTabWidth > rc.right) break;
    }

    // "+" button for creating a new session.
    RECT add{x + 2, 5, x + 2 + kAddTabWidth, s->tabHeight - 4};
    if (add.right <= rc.right - 4) {
        uint32_t addFill = s->hoverAdd ? th.tabHoverBg : shadeColor(th.tabBg, 4);
        FillRect(dc, &add, colorBrush(addFill));
        HPEN pen = CreatePen(PS_SOLID, 1, toColorRef(th.border));
        HPEN oldPen = static_cast<HPEN>(SelectObject(dc, pen));
        HBRUSH oldBrush = static_cast<HBRUSH>(SelectObject(dc, GetStockObject(NULL_BRUSH)));
        Rectangle(dc, add.left, add.top, add.right, add.bottom);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(pen);
        SetTextColor(dc, toColorRef(s->hoverAdd ? th.accent : th.tabText));
        DrawTextW(dc, L"+", -1, &add, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(dc, oldFont);
}

bool inSelection(Tab* t, int col, int row) {
    if (!t || !t->term->hasSelection()) return false;
    Terminal::Pos a = t->selStart;
    Terminal::Pos b = t->selEnd;
    if (b.y < a.y || (b.y == a.y && b.x < a.x)) std::swap(a, b);
    if (row < a.y || row > b.y) return false;
    if (a.y == b.y) return col >= a.x && col < b.x;
    if (row == a.y) return col >= a.x;
    if (row == b.y) return col < b.x;
    return true;
}

uint32_t startProtoColor(ProtocolType p) {
    switch (p) {
    case ProtocolType::SSH:    return 0x2F81F7;
    case ProtocolType::Telnet: return 0x8B5CF6;
    case ProtocolType::TCP:    return 0x14B8A6;
    case ProtocolType::Shell:  return 0x22C55E;
    case ProtocolType::Serial: return 0xF59E0B;
    case ProtocolType::Tmux:   return 0xEC4899;
    }
    return 0x64748B;
}

wchar_t startProtoLetter(ProtocolType p) {
    switch (p) {
    case ProtocolType::SSH:    return L'S';
    case ProtocolType::Telnet: return L'T';
    case ProtocolType::TCP:    return L'N';
    case ProtocolType::Shell:  return L'>';
    case ProtocolType::Serial: return L'C';
    case ProtocolType::Tmux:   return L'M';
    }
    return L'?';
}

std::wstring startSessionLabel(const SessionProfile& p) {
    std::wstring label = utf8ToWide(p.name.empty() ? p.host : p.name);
    std::wstring host = utf8ToWide(p.host);
    if (!host.empty() && label != host) label += L" (" + host + L")";
    else if (!p.username.empty()) label += L" (" + utf8ToWide(p.username) + L")";
    return label;
}

void drawStartRoundRect(HDC dc, const RECT& r, uint32_t fill, uint32_t edge,
                        int radius, int penWidth = 1) {
    HBRUSH oldBr = static_cast<HBRUSH>(SelectObject(dc, colorBrush(fill)));
    HPEN pen = CreatePen(PS_SOLID, penWidth, toColorRef(edge));
    HPEN oldPen = static_cast<HPEN>(SelectObject(dc, pen));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBr);
    DeleteObject(pen);
}

void drawStartButton(HDC dc, const RECT& r, const wchar_t* text,
                     bool primary, bool hot, const Theme& th) {
    uint32_t fill = primary ? (hot ? shadeColor(th.accent, 14) : th.accent)
                            : (hot ? th.buttonHover : th.buttonBg);
    uint32_t edge = primary ? shadeColor(th.accent, -35) : th.border;
    uint32_t fg = primary ? (th.dark ? 0x0B1116 : 0xFFFFFF) : th.buttonText;
    drawStartRoundRect(dc, r, fill, edge, 6, hot ? 2 : 1);

    RECT icon{r.left + 11, (r.top + r.bottom) / 2 - 8, r.left + 27, (r.top + r.bottom) / 2 + 8};
    uint32_t iconFill = primary ? (th.dark ? 0x0B1116 : 0xFFFFFF) : th.accent;
    if (primary) {
        HBRUSH oldBr = static_cast<HBRUSH>(SelectObject(dc, colorBrush(iconFill)));
        HPEN oldPen = static_cast<HPEN>(SelectObject(dc, GetStockObject(NULL_PEN)));
        Ellipse(dc, icon.left, icon.top, icon.right, icon.bottom);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBr);
        uint32_t plus = primary ? (th.dark ? th.accent : 0x1F6FEB) : 0xFFFFFF;
        RECT h{icon.left + 4, (icon.top + icon.bottom) / 2 - 1, icon.right - 4, (icon.top + icon.bottom) / 2 + 1};
        RECT v{(icon.left + icon.right) / 2 - 1, icon.top + 4, (icon.left + icon.right) / 2 + 1, icon.bottom - 4};
        FillRect(dc, &h, colorBrush(plus));
        FillRect(dc, &v, colorBrush(plus));
    } else {
        drawStartRoundRect(dc, icon, iconFill, iconFill, 3);
        uint32_t plus = th.dark ? 0x0B1116 : 0xFFFFFF;
        RECT h{icon.left + 4, (icon.top + icon.bottom) / 2 - 1, icon.right - 4, (icon.top + icon.bottom) / 2 + 1};
        RECT v{(icon.left + icon.right) / 2 - 1, icon.top + 4, (icon.left + icon.right) / 2 + 1, icon.bottom - 4};
        FillRect(dc, &h, colorBrush(plus));
        FillRect(dc, &v, colorBrush(plus));
    }

    RECT textRect{r.left + 34, r.top, r.right - 8, r.bottom};
    SetTextColor(dc, toColorRef(fg));
    DrawTextW(dc, text, -1, &textRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void drawEmptyState(State* s, HDC dc, const RECT& area) {
    (void)area;
    const Theme& th = kThemes[s->themeIdx];
    StartLayout L = startLayout(s);
    auto sessions = startSessions(s);
    HFONT oldFont = static_cast<HFONT>(SelectObject(dc, s->heroFont));
    SetBkMode(dc, TRANSPARENT);

    // Brand row: original icon plus product name, centred as one group.
    const int iconSize = 40;
    SIZE titleSize{};
    GetTextExtentPoint32W(dc, L"TermX", 5, &titleSize);
    int groupW = iconSize + 12 + static_cast<int>(titleSize.cx);
    int gx = (L.title.left + L.title.right - groupW) / 2;
    int gy = L.title.top + (L.title.bottom - L.title.top - iconSize) / 2;
    HICON appIcon = LoadIconW(s->hInst, MAKEINTRESOURCEW(IDI_TERM));
    if (appIcon) DrawIconEx(dc, gx, gy, appIcon, iconSize, iconSize, 0, nullptr, DI_NORMAL);
    RECT titleRect{gx + iconSize + 12, L.title.top, gx + groupW, L.title.bottom};
    SetTextColor(dc, toColorRef(th.fg));
    DrawTextW(dc, L"TermX", -1, &titleRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Primary actions.
    SelectObject(dc, s->uiFont);
    drawStartButton(dc, L.localBtn, L"启动本地终端", true, s->hoverStart == START_LOCAL, th);
    drawStartButton(dc, L.newBtn, L"新建会话", false, s->hoverStart == START_NEW, th);

    // Search field: a self-contained edit driven by WM_CHAR on this window.
    FillRect(dc, &L.search, colorBrush(th.inputBg));
    drawStartRoundRect(dc, L.search, th.inputBg,
                       s->startSearchFocused ? th.accent : th.border, 5);
    RECT hintRect{L.search.left + 10, L.search.top, L.search.right - 8, L.search.bottom};
    if (s->startSearch.empty()) {
        SetTextColor(dc, toColorRef(th.statusMuted));
        DrawTextW(dc, L"搜索会话名称或主机...", -1, &hintRect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else {
        SetTextColor(dc, toColorRef(th.inputText));
        DrawTextW(dc, s->startSearch.c_str(), -1, &hintRect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (s->startSearchFocused) {
            SIZE textExtent{};
            GetTextExtentPoint32W(dc, s->startSearch.c_str(),
                                  static_cast<int>(s->startSearch.size()), &textExtent);
            int maxTextW = L.search.right - L.search.left - 14;
            int caretX = L.search.left + 10 +
                         std::min(static_cast<int>(textExtent.cx), maxTextW);
            RECT caret{caretX, L.search.top + 6, caretX + 1, L.search.bottom - 6};
            FillRect(dc, &caret, colorBrush(th.accent));
        }
    }

    // Recent sessions panel.
    drawStartRoundRect(dc, L.panel, shadeColor(th.bg, th.dark ? 8 : -3), th.border, 8);
    SelectObject(dc, s->uiBoldFont);
    SetTextColor(dc, toColorRef(th.fg));
    RECT panelTitle{L.panel.left, L.panel.top + 4, L.panel.right, L.panel.top + 28};
    DrawTextW(dc, L"最近会话", -1, &panelTitle, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    SelectObject(dc, s->uiFont);
    if (L.itemCount == 0) {
        SetTextColor(dc, toColorRef(th.statusMuted));
        RECT empty{L.panel.left + 8, L.panel.top + 32, L.panel.right - 8, L.panel.bottom - 8};
        DrawTextW(dc, s->startSearch.empty() ? L"暂无会话，点击「新建会话」保存后显示在这里"
                                             : L"没有匹配的会话",
                  -1, &empty, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        for (int i = 0; i < L.itemCount; ++i) {
            const RECT& item = L.items[i];
            bool hot = (s->hoverStart == START_SESSION + i);
            if (hot) drawStartRoundRect(dc, item, th.accentSoft, th.accent, 4);
            const SessionProfile& profile = *sessions[static_cast<size_t>(i)];
            RECT badge{item.left + 2, item.top + 3, item.left + 20, item.top + 21};
            drawStartRoundRect(dc, badge, startProtoColor(profile.protocol),
                               startProtoColor(profile.protocol), 3);
            SetTextColor(dc, toColorRef(0xFFFFFF));
            wchar_t badgeLetter = startProtoLetter(profile.protocol);
            DrawTextW(dc, &badgeLetter, 1, &badge,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            RECT label{item.left + 24, item.top, item.right - 2, item.bottom};
            SetTextColor(dc, toColorRef(hot ? th.accent : th.fg));
            std::wstring text = startSessionLabel(profile);
            DrawTextW(dc, text.c_str(), -1, &label,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
    }

    SetTextColor(dc, toColorRef(th.statusMuted));
    DrawTextW(dc, L"Ctrl+T 新建会话     Ctrl+Shift+P 命令面板     Ctrl+Shift+S 会话管理器",
              -1, &L.footer, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, oldFont);
}

void drawTerminal(State* s, HDC dc, const RECT& area, Tab* t,
                  const RECT* clip = nullptr) {
    const Theme& th = kThemes[s->themeIdx];
    // DirectWrite/Direct2D path; falls back to the GDI renderer below when
    // the offscreen target cannot be created.
    if (s->termView && t && t->term) {
        TerminalView::Options vo = s->termView->options();
        const int style = t->term->cursorStyle();
        vo.cursorShape = (style == 3 || style == 4) ? TerminalView::CursorShape::Underline
                       : (style == 5 || style == 6) ? TerminalView::CursorShape::Bar
                                                    : TerminalView::CursorShape::Block;
        s->termView->setOptions(vo);
        if (s->termView->render(dc, area, *t->term, clip)) return;
    }
    RECT bgRect = clip ? *clip : area;
    FillRect(dc, &bgRect, colorBrush(th.bg));
    if (!t || !t->term) {
        drawEmptyState(s, dc, area);
        return;
    }

    HFONT oldFont = static_cast<HFONT>(SelectObject(dc, s->font));
    SetBkMode(dc, OPAQUE);
    int y0 = area.top;
    std::wstring run;
    // Compute selection flags once per cell instead of twice inside the
    // run-merging loop below.
    std::vector<uint8_t> selFlags(static_cast<size_t>(s->cols), 0);
    bool hasSelection = t->term->hasSelection();
    for (int row = 0; row < s->rows; ++row) {
        const int rowTop = area.top + row * s->cellH;
        if (clip && (rowTop + s->cellH <= clip->top || rowTop >= clip->bottom)) continue;
        // line() returns a snapshot: safe while the reader thread feeds text.
        const std::vector<Terminal::Cell> line = t->term->line(row);
        if (hasSelection) {
            for (int col = 0; col < s->cols; ++col)
                selFlags[static_cast<size_t>(col)] = inSelection(t, col, row) ? 1 : 0;
        }
        int x = 0;
        while (x < s->cols) {
            Terminal::Cell c = line[static_cast<size_t>(x)];
            if (c.ch == L'\0' || c.ch == 0xFFFF) c.ch = L' ';
            // The emulator keeps fixed default SGR colors; map them to the
            // active theme so light/solarized surfaces stay readable.
            uint32_t fg = c.fg == Terminal::kDefaultFg ? th.fg : c.fg;
            uint32_t bg = c.bg == Terminal::kDefaultBg ? th.bg : c.bg;
            if (c.attr & Terminal::AttrReverse) std::swap(fg, bg);
            bool sel = selFlags[static_cast<size_t>(x)] != 0;
            if (sel) bg = th.selection;
            bool bold = (c.attr & Terminal::AttrBold) != 0;
            uint8_t attr = c.attr;
            int runStart = x;
            run.clear();
            while (x < s->cols) {
                Terminal::Cell n = line[static_cast<size_t>(x)];
                if (n.ch == L'\0' || n.ch == 0xFFFF) n.ch = L' ';
                uint32_t nfg = n.fg == Terminal::kDefaultFg ? th.fg : n.fg;
                uint32_t nbg = n.bg == Terminal::kDefaultBg ? th.bg : n.bg;
                if (n.attr & Terminal::AttrReverse) std::swap(nfg, nbg);
                bool nsel = selFlags[static_cast<size_t>(x)] != 0;
                if (nsel) nbg = th.selection;
                if (nfg != fg || nbg != bg || ((n.attr & Terminal::AttrBold) != 0) != bold ||
                    nsel != sel || (n.attr & (Terminal::AttrUnderline | Terminal::AttrStrike)) !=
                                       (attr & (Terminal::AttrUnderline | Terminal::AttrStrike))) break;
                run.push_back(n.ch);
                ++x;
            }
            int rx = area.left + runStart * s->cellW;
            int ry = y0 + row * s->cellH;
            SetTextColor(dc, toColorRef(fg));
            SetBkColor(dc, toColorRef(bg));
            SelectObject(dc, bold ? s->boldFont : s->font);
            TextOutW(dc, rx, ry, run.data(), static_cast<int>(run.size()));
            if ((attr & (Terminal::AttrUnderline | Terminal::AttrStrike)) || c.linkId != 0) {
                HPEN pen = CreatePen(PS_SOLID, 1, toColorRef(fg));
                HPEN oldPen = static_cast<HPEN>(SelectObject(dc, pen));
                int ly = (attr & Terminal::AttrUnderline) ? ry + s->cellH - 2 : ry + s->cellH / 2;
                MoveToEx(dc, rx, ly, nullptr);
                LineTo(dc, rx + static_cast<int>(run.size()) * s->cellW, ly);
                SelectObject(dc, oldPen);
                DeleteObject(pen);
            }
        }
    }
    SelectObject(dc, oldFont);

    if (t->term->cursorVisible() && t->term->scrollOffset() == 0 &&
        t->term->cursorY() >= 0 && t->term->cursorY() < s->rows &&
        t->term->cursorX() >= 0 && t->term->cursorX() < s->cols) {
        int cx = area.left + t->term->cursorX() * s->cellW;
        int cy = y0 + t->term->cursorY() * s->cellH;
        if (clip && (cy + s->cellH <= clip->top || cy >= clip->bottom)) return;
        RECT cr{cx, cy, cx + s->cellW, cy + s->cellH};
        FillRect(dc, &cr, colorBrush(th.cursor));
        const auto& cell = t->term->cell(t->term->cursorX(), t->term->cursorY());
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, toColorRef(th.bg));
        std::wstring ch(1, (cell.ch == L'\0' || cell.ch == 0xFFFF) ? L' ' : cell.ch);
        TextOutW(dc, cx, cy, ch.data(), 1);
    }
}

void drawStatus(State* s, HDC dc, const RECT& rc) {
    const Theme& th = kThemes[s->themeIdx];
    fillGradient(dc, rc, th.statusBg, shadeColor(th.statusBg, -6));
    RECT topLine{rc.left, rc.top, rc.right, rc.top + 1};
    FillRect(dc, &topLine, colorBrush(th.divider));

    HFONT oldFont = static_cast<HFONT>(SelectObject(dc, s->uiFont));
    SetBkMode(dc, TRANSPARENT);
    Tab* t = activeTab(s);
    int cy = (rc.top + rc.bottom) / 2;
    int x = rc.left + 10;

    uint32_t dotColor = t && t->connected ? th.accent : th.statusMuted;
    RECT dot{x, cy - 4, x + 8, cy + 4};
    FillRect(dc, &dot, colorBrush(dotColor));
    x += 14;

    struct Chip {
        std::wstring text;
        uint32_t bg;
        uint32_t fg;
    };
    std::vector<Chip> chips;
    if (t && t->log.isOpen()) chips.push_back({L"日志中", th.accentSoft, th.accent});
    if (s->cfg.broadcastInput) chips.push_back({L"广播", th.accentSoft, th.accent});
    chips.push_back({std::to_wstring(s->cols) + L"×" + std::to_wstring(s->rows),
                     shadeColor(th.statusBg, 12), th.statusMuted});

    int reserved = 8;
    for (const auto& chip : chips)
        reserved += textWidth(dc, chip.text.c_str(), s->uiFont) + 22;

    std::wstring left;
    if (t) {
        left = utf8ToWide(statusLabel(protocolName(t->profile.protocol),
                                      t->status, t->profile.host));
    } else {
        left = L"就绪";
    }
    RECT leftRect{x, rc.top,
                  std::max(x + 20, static_cast<int>(rc.right) - reserved),
                  rc.bottom};
    SetTextColor(dc, toColorRef(t ? th.statusText : th.statusMuted));
    DrawTextW(dc, left.c_str(), -1, &leftRect,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    int rx = rc.right - 8;
    for (auto it = chips.rbegin(); it != chips.rend(); ++it) {
        int w = textWidth(dc, it->text.c_str(), s->uiFont) + 22;
        RECT chipRect{rx - w, rc.top + 5, rx, rc.bottom - 5};
        paintChip(dc, chipRect, it->text.c_str(), it->bg, it->fg, s->uiFont);
        rx -= w + 6;
    }
    SelectObject(dc, oldFont);
}

void paint(State* s) {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(s->hwnd, &ps);
    RECT rc{};
    GetClientRect(s->hwnd, &rc);
    int w = std::max(1, static_cast<int>(rc.right));
    int h = std::max(1, static_cast<int>(rc.bottom));

    ensureBuffer(s, hdc, w, h);
    HDC mem = s->memDc;
    const RECT& dirty = ps.rcPaint;
    SelectClipRgn(mem, nullptr);
    IntersectClipRect(mem, dirty.left, dirty.top, dirty.right, dirty.bottom);

    RECT tabRect{0, 0, w, s->tabHeight};
    RECT termRect{0, s->tabHeight, w, h - s->statusHeight};
    RECT statusRect{0, h - s->statusHeight, w, h};
    if (rectsOverlap(dirty, tabRect)) drawTabs(s, mem, tabRect);
    if (rectsOverlap(dirty, termRect)) drawTerminal(s, mem, termRect, activeTab(s), &dirty);
    if (rectsOverlap(dirty, statusRect)) drawStatus(s, mem, statusRect);

    BitBlt(hdc, dirty.left, dirty.top,
           dirty.right - dirty.left, dirty.bottom - dirty.top,
           mem, dirty.left, dirty.top, SRCCOPY);
    EndPaint(s->hwnd, &ps);
}

// -------------------------------------------------------------- connections

struct ConnectCtx {
    State* state = nullptr;
    int id = 0;
    int seq = 0;
    int cols = 80;
    int rows = 24;
    SessionProfile profile;
    std::shared_ptr<Protocol> proto;
};

DWORD WINAPI connectThread(LPVOID param);

// All connection attempts go through here so a stale result can never overwrite
// the state of a newer attempt on the same tab.
void startConnect(State* s, Tab* t) {
    if (!t || !t->proto) return;
    auto* ctx = new ConnectCtx();
    ctx->state = s;
    ctx->id = t->id;
    ctx->seq = ++t->connectSeq;
    // The PTY must be created at the real window size. Without this the
    // remote shell uses the 80x24 default and tools like `ls` waste the right
    // half of a wide terminal.
    ctx->cols = s->cols;
    ctx->rows = s->rows;
    ctx->profile = t->profile;
    ctx->proto = t->proto;
    // Create the PTY/NAWS with the real grid from the very start. Resizing
    // afterwards is still needed, but a correct initial size lets remote
    // shells pick up COLUMNS/LINES before they cache them.
    t->proto->setInitialSize(s->cols, s->rows);
    t->createdCols = s->cols;
    t->createdRows = s->rows;
    t->sizeSynced = false;
    HANDLE h = CreateThread(nullptr, 0, connectThread, ctx, 0, nullptr);
    if (h) CloseHandle(h); else delete ctx;
}

DWORD WINAPI connectThread(LPVOID param) {
    std::unique_ptr<ConnectCtx> ctx(static_cast<ConnectCtx*>(param));
    ConnectResult res;
    res.seq = ctx->seq;
    try {
        res.ok = ctx->proto->connect(ctx->profile, res.err);
        if (res.ok)
            ctx->proto->resize(ctx->cols, ctx->rows);
    } catch (const std::exception& e) {
        res.err = e.what();
    } catch (...) {
        res.err = "unknown exception during connect";
    }
    PostMessageW(ctx->state->hwnd, WM_CONNECT_DONE, static_cast<WPARAM>(ctx->id),
                 reinterpret_cast<LPARAM>(new ConnectResult(res)));
    return 0;
}

void readerMain(State* s, Tab* t) {
    // Give remote/local shells a moment to bring up their input loops before
    // injecting the initial command or login macros.
    Sleep(250);
    auto sendScript = [&](const std::string& raw) {
        if (raw.empty() || !t->proto) return;
        std::string cmd = raw;
        if (cmd.back() != '\r' && cmd.back() != '\n') cmd += "\r";
        t->proto->writeAll(cmd.data(), cmd.size());
    };
    if (!t->profile.initialCommand.empty()) {
        sendScript(t->profile.initialCommand);
        Sleep(150);
    }
    for (const auto& macro : t->profile.macros) {
        if (t->stop) break;
        sendScript(macro);
        Sleep(200);
    }

    char buf[8192];
    // One notification per burst, with the bytes held in a per-tab queue.
    // Posting a heap-allocated message for every read could overflow the
    // Windows message queue during `tail -f` and lose the end of the output.
    auto queueOutput = [&](const std::string& decoded) {
        if (decoded.empty()) return;
        bool notify = false;
        {
            std::lock_guard<std::mutex> lock(t->outMu);
            t->outBuf += decoded;
            if (!t->outPending) {
                t->outPending = true;
                notify = true;
            }
        }
        if (notify && PostMessageW(s->hwnd, WM_TERM_DATA,
                                   static_cast<WPARAM>(t->id), 0) == 0) {
            // Queue full: the next chunk will try to notify again.
            std::lock_guard<std::mutex> lock(t->outMu);
            t->outPending = false;
        }
    };

    bool linkDropped = false;
    while (!t->stop) {
        int n = t->proto ? t->proto->readSome(buf, sizeof(buf), 30) : -1;
        if (n > 0) {
            if (!t->sizeSynced) {
                t->sizeSynced = true;
                PostMessageW(s->hwnd, WM_RESIZE_SYNC, static_cast<WPARAM>(t->id), 0);
            }
            if (t->log.isOpen()) t->log.write(buf, static_cast<size_t>(n));
            // Never convert a raw chunk in isolation: a Chinese character can
            // straddle two socket reads.
            const std::string decoded =
                t->decoder.decode(std::string(buf, static_cast<size_t>(n)));
            // Feed the script engine's screen-echo capture before the UI paint.
            t->scriptCapture->append(decoded);
            queueOutput(decoded);
        } else if (n == 0) {
            // Timeout: the pending notification is already on its way.
        } else {
            // readSome returned -1: remote closed the channel or the socket
            // failed. If we didn't initiate a stop, that is a network drop.
            linkDropped = !t->stop;
            break;
        }
    }
    // Flush the final incomplete byte sequence before saying goodbye.
    queueOutput(t->decoder.flush());
    PostMessageW(s->hwnd, WM_TAB_ENDED, static_cast<WPARAM>(t->id),
                 linkDropped ? 1 : 0);
}

void openSession(State* s, const SessionProfile& profile) {
    auto tab = std::make_unique<Tab>();
    tab->id = s->nextId.fetch_add(1);
    tab->profile = profile;
    tab->decoder = StreamDecoder(profile.encoding);
    tab->term = std::make_shared<Terminal>(s->cols, s->rows);
    tab->term->setOsc52Enabled(s->cfg.allowOsc52);
    tab->proto = makeProtocolFor(profile);
    tab->status = "连接中...";
    if (!tab->proto) {
        tab->status = "不支持的协议";
        appendLineToTerminal(tab.get(), "[TermX] 不支持的协议");
    }
    std::string logErr;
    if (!profile.logPath.empty() && !tab->log.open(profile.logPath, logErr)) {
        appendLineToTerminal(tab.get(), "[TermX] 日志打开失败: " + logErr);
    }

    startConnect(s, tab.get());

    s->tabs.push_back(std::move(tab));
    s->active = static_cast<int>(s->tabs.size()) - 1;
    InvalidateRect(s->hwnd, nullptr, TRUE);
}

void stopScript(State* s); // defined below; used to cancel a script on tab close

void closeTab(State* s, int index) {
    if (index < 0 || index >= static_cast<int>(s->tabs.size())) return;
    std::unique_ptr<Tab> tab = std::move(s->tabs[static_cast<size_t>(index)]);
    // Stop a script bound to this tab before the Tab is destroyed. Its worker
    // owns a shared capture so it stays memory-safe, but sending further keys
    // to a closed session is wrong.
    if (s->scriptRunning.load() && s->scriptTabId == tab->id)
        stopScript(s);
    s->tabs.erase(s->tabs.begin() + index);
    tab->stop = true;
    if (tab->proto) tab->proto->close();
    if (tab->reader.joinable()) tab->reader.join();
    tab->log.close();
    if (index < s->active) --s->active;
    if (s->active >= static_cast<int>(s->tabs.size()))
        s->active = static_cast<int>(s->tabs.size()) - 1;
    InvalidateRect(s->hwnd, nullptr, TRUE);
}

void syncSavedProfile(State* s, const SessionProfile& p) {
    auto& list = s->cfg.sessions;
    auto it = std::find_if(list.begin(), list.end(),
                           [&](const SessionProfile& x) { return x.id == p.id; });
    if (it != list.end()) *it = p;
    else if (!p.id.empty()) list.push_back(p);
    std::string err;
    saveConfig(s->cfg, err);
}

void reconnectTab(State* s, Tab* t) {
    if (!t) return;
    t->stop = true;
    if (t->reader.joinable()) t->reader.join();
    if (t->proto) t->proto->close();
    // Use the profile-aware factory: Shell sessions without an explicit
    // executable must keep using the built-in virtual shell, not cmd.exe.
    t->proto = makeProtocolFor(t->profile);
    t->decoder = StreamDecoder(t->profile.encoding);
    {
        std::lock_guard<std::mutex> lock(t->outMu);
        t->outBuf.clear();
        t->outPending = false;
    }
    t->connected = false;
    t->stop = false;
    t->status = "连接中...";
    appendLineToTerminal(t, "[TermX] 正在重新连接...");
    if (!t->proto) {
        t->status = "不支持的协议";
        appendLineToTerminal(t, "[TermX] 不支持的协议");
    } else {
        startConnect(s, t);
    }
    InvalidateRect(s->hwnd, nullptr, TRUE);
}

void popUtf8Char(std::string& text) {
    if (text.empty()) return;
    size_t i = text.size() - 1;
    while (i > 0 && (static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) --i;
    text.resize(i);
}

void cancelPasswordInput(State* s, Tab* t) {
    if (!t) return;
    t->awaitingPassword = false;
    t->pendingPassword.clear();
    if (t->term) t->term->feed("^C\r\n", 4);
    appendLineToTerminal(t, "[TermX] 已取消密码输入");
    setStatus(t, "已取消");
    RECT termOnly = termRectOf(s);
    InvalidateRect(s->hwnd, &termOnly, FALSE);
}

void submitPasswordInput(State* s, Tab* t) {
    if (!t) return;
    std::string pass = t->pendingPassword;
    t->pendingPassword.clear();
    t->awaitingPassword = false;
    if (t->term) t->term->feed("\r\n", 2);
    if (pass.empty()) {
        appendLineToTerminal(t, "[TermX] 未输入密码，已取消连接");
        setStatus(t, "已取消");
        RECT termOnly = termRectOf(s);
        InvalidateRect(s->hwnd, &termOnly, FALSE);
        return;
    }
    t->profile.password = pass;
    // Only persist when the user opted in; keep it in memory for this reconnect.
    if (t->profile.savePassword) syncSavedProfile(s, t->profile);
    appendLineToTerminal(t, "[TermX] 正在使用输入的密码重新连接...");
    reconnectTab(s, t);
}

// Instead of a modal credential dialog, render an SSH-style login prompt right
// in the terminal. Password characters are collected by handleKeyDown/handleChar
// with no echo, submitted on Enter and fed back into a fresh connection.
// Returns true when the prompt was shown.
bool handleAuthFailure(State* s, Tab* t, const std::string& err) {
    if (!t || t->profile.protocol != ProtocolType::SSH) return false;
    if (err.find("authentication failed") == std::string::npos) return false;

    const std::string user = t->profile.username.empty() ? "anonymous" : t->profile.username;
    std::string prompt = "login as: " + user + "\r\n" +
                         user + "@" + t->profile.host + "'s password: ";
    if (t->term) t->term->feed(prompt.data(), prompt.size());
    t->awaitingPassword = true;
    t->pendingPassword.clear();
    s->textInput.reset();
    // Start from a clean slate: a stale suppressChar (from a previous prompt
    // or an unrelated key) would swallow the first password character.
    s->suppressChar = false;
    setStatus(t, "等待输入密码");
    RECT termOnly = termRectOf(s);
    InvalidateRect(s->hwnd, &termOnly, FALSE);
    return true;
}

void editTabParams(State* s) {
    Tab* t = activeTab(s);
    if (!t) return;
    SessionProfile p = t->profile;
    if (!showConnectionDialog(s->hInst, s->hwnd, p, true, listSerialPorts())) return;
    t->profile = p;
    syncSavedProfile(s, p);
    appendLineToTerminal(t, "[TermX] 会话参数已更新");
    InvalidateRect(s->hwnd, nullptr, TRUE);
    int answer = MessageBoxW(s->hwnd, L"会话参数已保存。是否立即用新参数重新连接？",
                             L"编辑会话参数", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
    if (answer == IDYES) reconnectTab(s, t);
}

// Open a second, independent session using a copy of the active tab's settings.
// The saved copy gets a fresh id and a "副本" name so it never collides with the
// original session, and logging is disabled to avoid two writers on one file.
void duplicateTab(State* s) {
    Tab* t = activeTab(s);
    if (!t) return;
    SessionProfile p = t->profile;
    p.id = uniqueId();
    std::string base = p.name.empty() ? "会话" : p.name;
    p.name = base + " (副本)";
    p.logPath.clear();
    s->cfg.sessions.push_back(p);
    std::string err;
    saveConfig(s->cfg, err);
    openSession(s, p);
}

void sendData(State* s, const std::string& data) {
    if (data.empty()) return;
    auto sendTo = [&](Tab* t) {
        if (!t || !t->connected || !t->proto) return;
        // Keyboard input is UTF-8. GBK sessions need CP936 bytes, otherwise
        // every Chinese character arrives at the remote as three mojibake bytes.
        const std::string payload = encodeForSession(data, t->profile.encoding,
                                                     t->decoder.prefersGbk());
        t->proto->writeAll(payload.data(), payload.size());
    };
    if (s->cfg.broadcastInput) {
        for (auto& t : s->tabs) sendTo(t.get());
        return;
    }
    sendTo(activeTab(s));
}

// ---------------------------------------------------------------- clipboard

void writeClipboardUtf8(const std::string& utf8) {
    const std::wstring text = utf8ToWide(utf8);
    if (text.empty() || !OpenClipboard(nullptr)) return;
    EmptyClipboard();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    if (mem) {
        wchar_t* p = static_cast<wchar_t*>(GlobalLock(mem));
        if (p) {
            memcpy(p, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
}

void copySelection(State* s) {
    Tab* t = activeTab(s);
    if (!t || !t->term->hasSelection()) return;
    std::wstring text = t->term->selectedText();
    if (text.empty() || !OpenClipboard(s->hwnd)) return;
    EmptyClipboard();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    if (mem) {
        wchar_t* p = static_cast<wchar_t*>(GlobalLock(mem));
        memcpy(p, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(mem);
        SetClipboardData(CF_UNICODETEXT, mem);
    }
    CloseClipboard();
}

void pasteClipboard(State* s) {
    if (!OpenClipboard(s->hwnd)) return;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    std::wstring text;
    if (h) {
        wchar_t* p = static_cast<wchar_t*>(GlobalLock(h));
        if (p) text = p;
        GlobalUnlock(h);
    }
    CloseClipboard();
    if (text.empty()) return;
    const std::string payload = wideToUtf8(text);
    Tab* t = activeTab(s);
    if (t && t->term && t->term->bracketedPasteMode())
        sendData(s, "\x1b[200~" + payload + "\x1b[201~");
    else
        sendData(s, payload);
}

// -------------------------------------------------------------------- search

void runFind(State* s) {
    Tab* t = activeTab(s);
    if (!t || s->findQuery.empty()) return;
    t->term->scrollToBottom();
    int rows = s->rows;
    for (int step = 0; step <= rows * (rows + 1); ++step) {
        int row = s->findRow;
        if (row < 0 || row >= rows) { row = 0; s->findPos = 0; }
        std::wstring line = t->term->lineText(row);
        if (s->findForward) {
            size_t pos = line.find(s->findQuery, static_cast<size_t>(std::max(0, s->findPos)));
            if (pos != std::wstring::npos) {
                Terminal::Pos a{static_cast<int>(pos), row};
                Terminal::Pos b{static_cast<int>(pos + s->findQuery.size()), row};
                t->term->setSelection(a, b);
                t->selStart = a; t->selEnd = b;
                s->findRow = row;
                s->findPos = static_cast<int>(pos) + 1;
                InvalidateRect(s->hwnd, nullptr, TRUE);
                return;
            }
            s->findRow = row + 1;
            s->findPos = 0;
            if (s->findRow >= rows) s->findRow = 0;
        } else {
            int from = std::min(s->findPos, static_cast<int>(line.size()));
            size_t pos = (from > 0) ? line.rfind(s->findQuery, static_cast<size_t>(from - 1)) : std::wstring::npos;
            if (pos != std::wstring::npos) {
                Terminal::Pos a{static_cast<int>(pos), row};
                Terminal::Pos b{static_cast<int>(pos + s->findQuery.size()), row};
                t->term->setSelection(a, b);
                t->selStart = a; t->selEnd = b;
                s->findRow = row;
                s->findPos = static_cast<int>(pos);
                InvalidateRect(s->hwnd, nullptr, TRUE);
                return;
            }
            s->findRow = row - 1;
            s->findPos = 1000000;
            if (s->findRow < 0) s->findRow = rows - 1;
        }
    }
    MessageBoxW(s->hwnd, L"未找到匹配内容", L"查找", MB_OK | MB_ICONINFORMATION);
}

// ------------------------------------------------------------ palette / menu

void setTheme(State* s, const std::string& name) {
    s->cfg.theme = name;
    s->themeIdx = themeIndex(name.c_str());
    currentThemeIndex = s->themeIdx;
    applyTitleBarTheme(s->hwnd, kThemes[s->themeIdx]);
    syncTerminalView(s);
    InvalidateRect(s->hwnd, nullptr, TRUE);
}

std::vector<std::wstring> paletteCommands(const State* s) {
    std::vector<std::wstring> cmds = {
        L"/new", L"/sessions", L"/find", L"/clear", L"/log", L"/broadcast on",
        L"/broadcast off", L"/theme dark", L"/theme light", L"/theme solarized",
        L"/disconnect", L"/about"
    };
    for (const auto& sess : s->cfg.sessions)
        cmds.push_back(L"/connect " + utf8ToWide(sess.name));
    if (s->cfg.snippets.empty()) {
        for (const char* x : {"df -h", "free -h", "uptime", "ip addr", "pwd", "ls -la", "top"})
            cmds.push_back(utf8ToWide(x));
    } else {
        for (const auto& x : s->cfg.snippets) cmds.push_back(utf8ToWide(x));
    }
    return cmds;
}

void runPaletteCommand(State* s, const std::wstring& cmdW) {
    std::string cmd = wideToUtf8(cmdW);
    if (cmd.rfind("/connect ", 0) == 0) {
        std::string name = cmd.substr(9);
        for (const auto& sess : s->cfg.sessions) {
            if (sess.name == name) { openSession(s, sess); return; }
        }
        MessageBoxW(s->hwnd, L"未找到该会话", L"命令面板", MB_OK | MB_ICONWARNING);
    } else if (cmd == "/theme dark" || cmd == "/theme light" || cmd == "/theme solarized") {
        setTheme(s, cmd.substr(7));
    } else if (cmd == "/broadcast on") {
        s->cfg.broadcastInput = true; InvalidateRect(s->hwnd, nullptr, TRUE);
    } else if (cmd == "/broadcast off") {
        s->cfg.broadcastInput = false; InvalidateRect(s->hwnd, nullptr, TRUE);
    } else if (cmd == "/new") {
        for (int i = 0; i < 1; ++i) {
            SessionProfile p;
            p.id = uniqueId();
            if (showConnectionDialog(s->hInst, s->hwnd, p, false, listSerialPorts()))
                s->cfg.sessions.push_back(p);
        }
    } else if (cmd == "/sessions") {
        SendMessageW(s->hwnd, WM_COMMAND, IDM_MANAGER, 0);
    } else if (cmd == "/find") {
        bool forward = true;
        if (showFindDialog(s->hInst, s->hwnd, s->findQuery, forward)) {
            s->findForward = forward; s->findRow = 0; s->findPos = 0; runFind(s);
        }
    } else if (cmd == "/clear") {
        Tab* t = activeTab(s);
        std::string clear = (t && t->profile.protocol == ProtocolType::Shell) ? "cls\r" : "clear\r";
        sendData(s, clear);
    } else if (cmd == "/log") {
        SendMessageW(s->hwnd, WM_COMMAND, IDM_LOG, 0);
    } else if (cmd == "/disconnect") {
        SendMessageW(s->hwnd, WM_COMMAND, IDM_DISCONNECT, 0);
    } else if (cmd == "/about") {
        showAbout(s->hInst, s->hwnd);
    } else if (!cmd.empty()) {
        sendData(s, cmd + "\r");
    }
}

std::wstring chooseFilePath(State* s, bool save, const wchar_t* filter, const wchar_t* defExt) {
    wchar_t path[MAX_PATH * 2]{};
    OPENFILENAMEW of{};
    of.lStructSize = sizeof(of);
    of.hwndOwner = s->hwnd;
    of.lpstrFilter = filter;
    of.lpstrFile = path;
    of.nMaxFile = MAX_PATH * 2;
    of.lpstrDefExt = defExt;
    of.Flags = save ? (OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST) : (OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST);
    BOOL ok = save ? GetSaveFileNameW(&of) : GetOpenFileNameW(&of);
    return ok ? std::wstring(path) : std::wstring();
}

void sessionManager(State* s) {
    int sel = s->active >= 0 && s->active < static_cast<int>(s->cfg.sessions.size())
                  ? s->active : 0;
    while (true) {
        std::string err;
        SessionAction a = showSessionManager(s->hInst, s->hwnd, s->cfg.sessions, sel, err);
        if (a == SessionAction::Close || a == SessionAction::None) break;
        if (a == SessionAction::Connect) {
            if (sel >= 0 && sel < static_cast<int>(s->cfg.sessions.size())) {
                openSession(s, s->cfg.sessions[static_cast<size_t>(sel)]);
            }
            break;
        }
        if (a == SessionAction::New) {
            SessionProfile p;
            p.id = uniqueId();
            if (showConnectionDialog(s->hInst, s->hwnd, p, false, listSerialPorts())) {
                s->cfg.sessions.push_back(p);
                sel = static_cast<int>(s->cfg.sessions.size()) - 1;
                saveConfig(s->cfg, err);
            }
        } else if (a == SessionAction::Edit) {
            if (sel >= 0 && sel < static_cast<int>(s->cfg.sessions.size())) {
                SessionProfile p = s->cfg.sessions[static_cast<size_t>(sel)];
                if (showConnectionDialog(s->hInst, s->hwnd, p, true, listSerialPorts())) {
                    s->cfg.sessions[static_cast<size_t>(sel)] = p;
                    saveConfig(s->cfg, err);
                }
            }
        } else if (a == SessionAction::Delete) {
            if (sel >= 0 && sel < static_cast<int>(s->cfg.sessions.size())) {
                s->cfg.sessions.erase(s->cfg.sessions.begin() + sel);
                sel = 0;
                saveConfig(s->cfg, err);
            }
        } else if (a == SessionAction::Import) {
            std::wstring p = chooseFilePath(s, false,
                L"JSON 文件 (*.json)\0*.json\0所有文件 (*.*)\0*.*\0\0", L"json");
            if (!p.empty() && !importSessions(wideToUtf8(p), s->cfg, err))
                MessageBoxW(s->hwnd, utf8ToWide(err).c_str(), L"导入失败", MB_OK | MB_ICONERROR);
            else if (!p.empty()) saveConfig(s->cfg, err);
        } else if (a == SessionAction::Export) {
            std::wstring p = chooseFilePath(s, true,
                L"JSON 文件 (*.json)\0*.json\0所有文件 (*.*)\0*.*\0\0", L"json");
            if (!p.empty() && !exportSessions(wideToUtf8(p), s->cfg, err))
                MessageBoxW(s->hwnd, utf8ToWide(err).c_str(), L"导出失败", MB_OK | MB_ICONERROR);
        }
    }
}

void startScript(State* s, int index);

void scriptManager(State* s) {
    int sel = 0;
    while (true) {
        std::string err;
        ScriptAction a = showScriptManager(s->hInst, s->hwnd, s->cfg.scripts, sel, err);
        if (a == ScriptAction::Close || a == ScriptAction::None) break;
        if (a == ScriptAction::Import) {
            std::wstring p = chooseFilePath(s, false,
                L"脚本文件 (*.py;*.vbs;*.js;*.sh;*.bat;*.cmd;*.ps1;*.txt)\0"
                L"*.py;*.vbs;*.js;*.sh;*.bat;*.cmd;*.ps1;*.txt\0所有文件 (*.*)\0*.*\0\0", L"py");
            if (!p.empty()) {
                ScriptProfile sp;
                sp.id = uniqueId();
                sp.path = wideToUtf8(p);
                const size_t slash = sp.path.find_last_of("\\/");
                sp.name = slash == std::string::npos ? sp.path : sp.path.substr(slash + 1);
                s->cfg.scripts.push_back(sp);
                sel = static_cast<int>(s->cfg.scripts.size()) - 1;
                saveConfig(s->cfg, err);
            }
        } else if (a == ScriptAction::Delete) {
            if (sel >= 0 && sel < static_cast<int>(s->cfg.scripts.size())) {
                s->cfg.scripts.erase(s->cfg.scripts.begin() + sel);
                sel = 0;
                saveConfig(s->cfg, err);
            }
        } else if (a == ScriptAction::Run) {
            if (sel >= 0 && sel < static_cast<int>(s->cfg.scripts.size()))
                startScript(s, sel);
            break;
        }
    }
}

// "Run script" always asks which script to use for the active tab. It used to
// start scripts[0] directly once anything was imported, so clicking the menu
// on another tab silently ran the wrong script with no chooser at all.
void runScriptPicker(State* s) {
    if (!activeTab(s)) {
        MessageBoxW(s->hwnd, L"请先打开一个会话。", L"脚本", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (scriptRunDialog(true, !s->cfg.scripts.empty()) == ScriptRunDialog::Manager) {
        scriptManager(s); // no scripts yet: let the user import one
        return;
    }
    int sel = 0;
    std::string err;
    if (showScriptPicker(s->hInst, s->hwnd, s->cfg.scripts, sel, err) != ScriptAction::Run)
        return;
    if (sel >= 0 && sel < static_cast<int>(s->cfg.scripts.size())) startScript(s, sel);
}

void toggleLog(State* s) {
    Tab* t = activeTab(s);
    if (!t) return;
    if (t->log.isOpen()) { t->log.close(); InvalidateRect(s->hwnd, nullptr, TRUE); return; }
    std::wstring def = utf8ToWide(configDir() + "\\logs\\" + t->profile.name + ".log");
    std::wstring p = chooseFilePath(s, true,
        L"日志文件 (*.log;*.txt)\0*.log;*.txt\0所有文件 (*.*)\0*.*\0\0", L"log");
    if (p.empty()) p = def;
    std::string err;
    if (!t->log.open(wideToUtf8(p), err))
        MessageBoxW(s->hwnd, utf8ToWide(err).c_str(), L"日志打开失败", MB_OK | MB_ICONERROR);
    InvalidateRect(s->hwnd, nullptr, TRUE);
}

// ------------------------------------------------------- reconnect / scripts

// Re-establish a dropped link in the SAME tab, preserving the terminal buffer.
// When the user did not opt into saving the password, the in-memory password is
// dropped so the auth-failure path asks for it again in the terminal.
void reconnectInPlace(State* s, Tab* t) {
    if (!t) return;
    if (!reusePasswordOnReconnect(t->profile.savePassword))
        t->profile.password.clear();
    t->linkLost = false;
    t->awaitingPassword = false;
    t->pendingPassword.clear();
    reconnectTab(s, t);
}

// Read a UTF-8 (or GBK) script file from an arbitrary wide path.
bool readScriptFile(const std::string& path, std::string& out) {
    const std::wstring wide = utf8ToWide(path);
    if (wide.empty()) return false;
    FILE* fp = _wfopen(wide.c_str(), L"rb");
    if (!fp) return false;
    if (std::fseek(fp, 0, SEEK_END) != 0) { std::fclose(fp); return false; }
    const long len = std::ftell(fp);
    std::rewind(fp);
    if (len < 0) { std::fclose(fp); return false; }
    out.assign(static_cast<size_t>(len), '\0');
    const bool ok = out.empty() || std::fread(&out[0], 1, out.size(), fp) == out.size();
    std::fclose(fp);
    return ok;
}

void postScriptLog(State* s, int tabId, const std::string& text) {
    PostMessageW(s->hwnd, WM_SCRIPT_LOG, static_cast<WPARAM>(tabId),
                 reinterpret_cast<LPARAM>(new std::string(text)));
}

void postScriptSend(State* s, int tabId, const std::string& text) {
    PostMessageW(s->hwnd, WM_SCRIPT_SEND, static_cast<WPARAM>(tabId),
                 reinterpret_cast<LPARAM>(new std::string(text)));
}

// Everything the script worker needs is captured by value at launch time.
// In particular it must not keep a raw Tab*: the UI thread can close or
// reconnect that tab while a script is mid-WaitForString, and dereferencing
// the freed Tab is what crashed TermX (access violation in ScriptCapture).
struct ScriptCtx {
    ScriptProfile profile;
    int tabId = -1;
    std::shared_ptr<ScriptCapture> capture;
};

// Host adapter: the VBScript interpreter performs crt.* calls here so every
// terminal write is marshalled to the UI thread and Stop stays responsive.
// `capture` is a shared copy owned by the worker, so it outlives the tab.
class TabVbsHost final : public VbsHost {
public:
    TabVbsHost(State* s, int tabId, std::shared_ptr<ScriptCapture> capture)
        : s_(s), tabId_(tabId), capture_(std::move(capture)) {}

    bool cancelled() const override { return s_->scriptCancel.load(); }

    bool send(const std::string& text) override {
        postScriptSend(s_, tabId_, text);
        ::Sleep(35); // let the UI thread deliver the keystrokes first
        return !cancelled();
    }

    bool waitFor(const std::string& text, int timeoutMs) override {
        if (!capture_) return false;
        int waited = 0;
        while (waited < timeoutMs && !cancelled()) {
            const int slice = std::min(200, timeoutMs - waited);
            if (capture_->waitFor(text, slice)) return true;
            waited += slice;
        }
        return false;
    }

    bool sleep(int ms) override {
        for (int waited = 0; waited < ms && !cancelled(); waited += 50)
            ::Sleep(std::min(50, ms - waited));
        return !cancelled();
    }

    bool print(const std::string& text) override {
        postScriptLog(s_, tabId_, text);
        return !cancelled();
    }

private:
    State* s_;
    int tabId_;
    std::shared_ptr<ScriptCapture> capture_;
};

// Worker thread: run parsed automation steps against one tab. All terminal
// writes/log lines are marshalled to the UI thread via PostMessage; waits happen
// on the tab's ScriptCapture so they don't block painting.
DWORD WINAPI scriptThreadMain(LPVOID param) {
    State* s = g_state;
    auto* ctx = static_cast<ScriptCtx*>(param);
    const int tabId = ctx->tabId;
    const ScriptProfile profile = ctx->profile;
    const std::shared_ptr<ScriptCapture> capture = ctx->capture;
    delete ctx;

    std::string src;
    if (!readScriptFile(profile.path, src)) {
        postScriptLog(s, tabId, "[TermX] 脚本读取失败: " + profile.path);
        PostMessageW(s->hwnd, WM_SCRIPT_DONE, 0, 0);
        return 0;
    }
    std::string err;
    const ScriptFormat fmt = detectScriptFormat(profile.path);
    if (fmt == ScriptFormat::VBScript) {
        // Real SecureCRT VBScript: loops, functions and string expressions are
        // executed by the interpreter, not flattened into linear steps.
        VbsProgram program;
        if (!parseVbsScript(src, program, err)) {
            postScriptLog(s, tabId, "[TermX] 脚本解析失败: " +
                                    (err.empty() ? "脚本为空" : err));
        } else {
            postScriptLog(s, tabId, "[TermX] 运行脚本 " + profile.name +
                                    " (vbscript, " +
                                    std::to_string(program.statements.size()) + " 段)");
            TabVbsHost host(s, tabId, capture);
            const VbsResult result = runVbsProgram(program, host);
            if (!result.error.empty()) postScriptLog(s, tabId, "[TermX] " + result.error);
            postScriptLog(s, tabId, "[TermX] 脚本结束: " + profile.name +
                                    " (" + std::to_string(result.steps) + " 步)");
        }
        PostMessageW(s->hwnd, WM_SCRIPT_DONE, 0, 0);
        return 0;
    }

    const std::vector<ScriptStep> steps = parseScript(src, fmt, err);
    std::string banner = "[TermX] 运行脚本 " + profile.name + " (" +
                         scriptFormatName(fmt) + ", " +
                         std::to_string(steps.size()) + " 步)";
    postScriptLog(s, tabId, banner);

    for (const ScriptStep& step : steps) {
        if (s->scriptCancel.load()) break;
        switch (step.kind) {
        case ScriptStep::Kind::Send:
            postScriptSend(s, tabId, step.text);
            Sleep(40);
            break;
        case ScriptStep::Kind::WaitForString: {
            if (capture) capture->waitFor(step.text, step.timeoutMs);
            break;
        }
        case ScriptStep::Kind::Sleep:
            for (int waited = 0; waited < step.timeoutMs && !s->scriptCancel.load(); waited += 50)
                Sleep(std::min(50, step.timeoutMs - waited));
            break;
        case ScriptStep::Kind::Print:
            postScriptLog(s, tabId, step.text);
            break;
        }
    }
    postScriptLog(s, tabId, "[TermX] 脚本结束: " + profile.name);
    PostMessageW(s->hwnd, WM_SCRIPT_DONE, 0, 0);
    return 0;
}

void startScript(State* s, int index) {
    if (index < 0 || index >= static_cast<int>(s->cfg.scripts.size())) return;
    Tab* t = activeTab(s);
    if (!t) return;
    if (s->scriptRunning.load()) {
        MessageBoxW(s->hwnd, L"已有脚本正在运行，请先停止。", L"脚本", MB_OK | MB_ICONINFORMATION);
        return;
    }
    s->scriptCancel = false;
    s->scriptRunning = true;
    s->scriptTabId = t->id;
    s->scriptName = s->cfg.scripts[static_cast<size_t>(index)].name;
    t->scriptCapture->clear();
    auto* ctx = new ScriptCtx();
    ctx->profile = s->cfg.scripts[static_cast<size_t>(index)];
    ctx->tabId = t->id;
    ctx->capture = t->scriptCapture; // shared ownership; safe if the tab goes away
    HANDLE h = CreateThread(nullptr, 0, scriptThreadMain, ctx, 0, nullptr);
    if (h) CloseHandle(h);
    else { s->scriptRunning = false; }
}

void stopScript(State* s) {
    if (!s->scriptRunning.load()) return;
    s->scriptCancel = true;
}

// ------------------------------------------------------------------- commands

void onCommand(State* s, WPARAM wParam) {
    int id = LOWORD(wParam);
    switch (id) {
    case IDM_NEW: {
        SessionProfile p;
        p.id = uniqueId();
        if (showConnectionDialog(s->hInst, s->hwnd, p, false, listSerialPorts())) {
            s->cfg.sessions.push_back(p);
            std::string err;
            saveConfig(s->cfg, err);
            openSession(s, p);
        }
        break;
    }
    case IDM_LOCAL: {
        SessionProfile p;
        p.id = uniqueId();
        p.name = "本地终端";
        p.protocol = ProtocolType::Shell;
        openSession(s, p);
        break;
    }
    case IDM_EDIT_TAB:
        editTabParams(s);
        break;
    case IDM_RECONNECT_TAB: {
        Tab* t = activeTab(s);
        if (t) reconnectInPlace(s, t);
        break;
    }
    case IDM_DUPLICATE_TAB:
        duplicateTab(s);
        break;
    case IDM_MANAGER:
        sessionManager(s);
        break;
    case IDM_SCRIPT_MANAGER:
        scriptManager(s);
        break;
    case IDM_SCRIPT_RUN:
        runScriptPicker(s);
        break;
    case IDM_SCRIPT_STOP:
        stopScript(s);
        break;
    case IDM_DISCONNECT: {
        Tab* t = activeTab(s);
        if (t && t->proto) {
            t->stop = true;
            t->proto->close();
            t->connected = false;
            setStatus(t, "已断开");
            appendLineToTerminal(t, "[TermX] 连接已断开");
            InvalidateRect(s->hwnd, nullptr, TRUE);
        }
        break;
    }
    case IDM_CLOSE_TAB:
        closeTab(s, s->active);
        break;
    case IDM_EXIT:
        DestroyWindow(s->hwnd);
        break;
    case IDM_COPY:
        copySelection(s);
        break;
    case IDM_PASTE:
        pasteClipboard(s);
        break;
    case IDM_SELECT_ALL: {
        Tab* t = activeTab(s);
        if (t) {
            t->term->selectAll();
            t->selStart = {0, 0};
            t->selEnd = {s->cols - 1, s->rows - 1};
            InvalidateRect(s->hwnd, nullptr, TRUE);
        }
        break;
    }
    case IDM_FIND: {
        bool forward = true;
        if (showFindDialog(s->hInst, s->hwnd, s->findQuery, forward)) {
            s->findForward = forward;
            s->findRow = 0; s->findPos = 0;
            runFind(s);
        }
        break;
    }
    case IDM_CLEAR:
        runPaletteCommand(s, L"/clear");
        break;
    case IDM_THEME_DARK: setTheme(s, "dark"); break;
    case IDM_THEME_LIGHT: setTheme(s, "light"); break;
    case IDM_THEME_SOLARIZED: setTheme(s, "solarized"); break;
    case IDM_FONT:
        if (showFontDialog(s->hInst, s->hwnd, s->cfg.fontName, s->cfg.fontSize)) {
            recomputeMetrics(s);
            syncTerminalView(s);
        }
        break;
    case IDM_FULLSCREEN: {
        s->fullscreen = !s->fullscreen;
        if (s->fullscreen) {
            GetWindowRect(s->hwnd, &s->savedRect);
            SetWindowLongPtrW(s->hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
            int cx = GetSystemMetrics(SM_CXSCREEN);
            int cy = GetSystemMetrics(SM_CYSCREEN);
            SetWindowPos(s->hwnd, HWND_TOP, 0, 0, cx, cy, SWP_FRAMECHANGED);
        } else {
            SetWindowLongPtrW(s->hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
            SetWindowPos(s->hwnd, HWND_TOP, s->savedRect.left, s->savedRect.top,
                         s->savedRect.right - s->savedRect.left,
                         s->savedRect.bottom - s->savedRect.top, SWP_FRAMECHANGED);
        }
        recomputeMetrics(s);
        break;
    }
    case IDM_BROADCAST:
        s->cfg.broadcastInput = !s->cfg.broadcastInput;
        InvalidateRect(s->hwnd, nullptr, TRUE);
        break;
    case IDM_OSC52:
        s->cfg.allowOsc52 = !s->cfg.allowOsc52;
        for (auto& t : s->tabs)
            if (t->term) t->term->setOsc52Enabled(s->cfg.allowOsc52);
        InvalidateRect(s->hwnd, nullptr, TRUE);
        break;
    case IDM_PALETTE: {
        std::wstring cmd = showPalette(s->hInst, s->hwnd, paletteCommands(s));
        if (!cmd.empty()) runPaletteCommand(s, cmd);
        break;
    }
    case IDM_LOG:
        toggleLog(s);
        break;
    case IDM_SNIPPETS: {
        std::wstring def;
        for (const auto& snip : s->cfg.snippets) def += utf8ToWide(snip) + L"\n";
        // Snippets are edited in sessions.json; the palette exposes them.
        MessageBoxW(s->hwnd,
            (L"快捷命令在配置文件中编辑：\n" + utf8ToWide(configPath()) +
             L"\n字段: snippets (字符串数组)").c_str(),
            L"快捷命令", MB_OK | MB_ICONINFORMATION);
        break;
    }
    case IDM_ABOUT:
        showAbout(s->hInst, s->hwnd);
        break;
    }
}

void keySequence(State* s, const std::string& seq) {
    sendData(s, seq);
}

void handleKeyDown(State* s, WPARAM wParam, bool shift) {
    Tab* t = activeTab(s);
    // A dropped link keeps its tab. Enter reconnects in the same tab, keeping
    // all previous output; any other key is ignored until reconnected.
    if (t && t->linkLost && !t->connected) {
        if (wParam == VK_RETURN) {
            reconnectInPlace(s, t);
            s->suppressChar = true;
        }
        return;
    }
    if (t && t->awaitingPassword) {
        switch (wParam) {
        case VK_RETURN:
            submitPasswordInput(s, t);
            s->suppressChar = true;
            return;
        case VK_BACK:
            popUtf8Char(t->pendingPassword);
            s->suppressChar = true;
            return;
        case VK_ESCAPE:
            cancelPasswordInput(s, t);
            s->suppressChar = true;
            return;
        default:
            // Printable characters are collected by handleChar (no echo).
            // Only keys that emit a paired WM_CHAR (e.g. Tab) should arm the
            // flag. Arrow keys, Home/End, Fn keys and modifiers emit none;
            // leaving suppressChar set for them swallows the next real
            // password character — exactly the "cannot type" symptom.
            s->suppressChar = consumesPairedChar(static_cast<unsigned int>(wParam));
            return;
        }
    }

    if (s->termView && t && t->term && shift && t->term->hasSelection() &&
        s->termView->extendSelection(*t->term, static_cast<int>(wParam), true)) {
        t->selStart = t->term->selectionStart();
        t->selEnd = t->term->selectionEnd();
        RECT termOnly = termRectOf(s);
        InvalidateRect(s->hwnd, &termOnly, FALSE);
        return;
    }

    std::string seq;
    bool handled = true;
    switch (wParam) {
    case VK_UP: seq = (t && t->term && t->term->applicationCursorKeys()) ? "\x1BOA" : "\x1B[A"; break;
    case VK_DOWN: seq = (t && t->term && t->term->applicationCursorKeys()) ? "\x1BOB" : "\x1B[B"; break;
    case VK_RIGHT: seq = (t && t->term && t->term->applicationCursorKeys()) ? "\x1BOC" : "\x1B[C"; break;
    case VK_LEFT: seq = (t && t->term && t->term->applicationCursorKeys()) ? "\x1BOD" : "\x1B[D"; break;
    case VK_HOME: seq = "\x1B[H"; break;
    case VK_END: seq = "\x1B[F"; break;
    case VK_PRIOR: seq = "\x1B[5~"; break;
    case VK_NEXT: seq = "\x1B[6~"; break;
    case VK_DELETE: seq = "\x1B[3~"; break;
    case VK_INSERT: seq = "\x1B[2~"; break;
    case VK_TAB: seq = shift ? "\x1B[Z" : "\t"; break;
    case VK_ESCAPE: seq = "\x1B"; break;
    case VK_BACK: seq = "\x7F"; break;
    case VK_RETURN: seq = "\r"; break;
    default:
        if (wParam >= VK_F1 && wParam <= VK_F4) {
            int n = static_cast<int>(wParam - VK_F1 + 1);
            seq = "\x1BO" + std::string(1, static_cast<char>('P' + n - 1));
        } else if (wParam >= VK_F5 && wParam <= VK_F12) {
            int n = static_cast<int>(wParam - VK_F5 + 5);
            seq = "\x1B[" + std::to_string(n) + "~";
        } else {
            handled = false;
        }
        break;
    }
    if (handled) {
        keySequence(s, seq);
        // Only Enter/Backspace/Escape produce a paired WM_CHAR that we must
        // swallow. Arrow/Home/End/Fn keys emit none; leaving suppressChar set
        // for them would eat the next typed character in the terminal.
        s->suppressChar = consumesPairedChar(static_cast<unsigned int>(wParam));
    }
}

void handleChar(State* s, WPARAM wParam) {
    if (s->suppressChar) { s->suppressChar = false; return; }
    if (wParam == 0) return;
    // WM_CHAR delivers UTF-16 code units; a single emoji arrives as two
    // messages. Joining them here keeps terminal input valid UTF-8.
    const std::string utf8 = s->textInput.feed(static_cast<unsigned int>(wParam));
    if (utf8.empty()) return;
    Tab* t = activeTab(s);
    if (t && t->awaitingPassword) {
        // Collect the password without echoing it back to the terminal.
        t->pendingPassword += utf8;
        return;
    }
    sendData(s, utf8);
}

// Opening a recent session from the start page also moves it to the front so
// the grid reflects actual usage rather than just save order.
void openRecentSession(State* s, size_t index) {
    auto sessions = startSessions(s);
    if (index >= sessions.size()) return;
    const SessionProfile* target = sessions[index];
    SessionProfile profile = *target;
    auto it = std::find_if(s->cfg.sessions.begin(), s->cfg.sessions.end(),
                           [target](const SessionProfile& p) { return &p == target; });
    if (it != s->cfg.sessions.end() && it != s->cfg.sessions.begin()) {
        s->cfg.sessions.erase(it);
        s->cfg.sessions.insert(s->cfg.sessions.begin(), profile);
        std::string err;
        saveConfig(s->cfg, err);
    }
    openSession(s, profile);
}

void handleMouseDown(State* s, int x, int y, bool shift) {
    if (y < s->tabHeight) {
        int stride = kTabWidth + kTabGap;
        int idx = (x - kTabLeft) / stride;
        int local = (x - kTabLeft) % stride;
        if (idx >= 0 && idx < static_cast<int>(s->tabs.size())) {
            if (local >= kTabWidth - 22) {
                closeTab(s, idx);
            } else {
                s->active = idx;
                InvalidateRect(s->hwnd, nullptr, TRUE);
            }
            return;
        }
        int addX = kTabLeft + static_cast<int>(s->tabs.size()) * stride + 2;
        if (x >= addX && x < addX + kAddTabWidth) {
            SendMessageW(s->hwnd, WM_COMMAND, IDM_NEW, 0);
        }
        return;
    }
    Tab* t = activeTab(s);
    if (!t) {
        int hit = hitStart(s, x, y);
        RECT termOnly = termRectOf(s);
        if (hit == START_LOCAL) {
            SendMessageW(s->hwnd, WM_COMMAND, IDM_LOCAL, 0);
        } else if (hit == START_NEW) {
            SendMessageW(s->hwnd, WM_COMMAND, IDM_NEW, 0);
        } else if (hit == START_SEARCH) {
            s->startSearchFocused = true;
            SetFocus(s->hwnd);
            InvalidateRect(s->hwnd, &termOnly, FALSE);
        } else {
            if (s->startSearchFocused) {
                s->startSearchFocused = false;
                InvalidateRect(s->hwnd, &termOnly, FALSE);
            }
            if (hit >= START_SESSION) openRecentSession(s, static_cast<size_t>(hit - START_SESSION));
        }
        return;
    }
    RECT rc{};
    GetClientRect(s->hwnd, &rc);
    if (y > static_cast<int>(rc.bottom) - s->statusHeight) return;
    int col = std::max(0, x / s->cellW);
    int row = std::max(0, (y - s->tabHeight) / s->cellH);
    col = std::min(col, s->cols - 1);
    row = std::min(row, s->rows - 1);
    t->selecting = true;
    if (!shift) t->term->clearSelection();
    t->selStart = {col, row};
    t->selEnd = {col + 1, row};
    t->term->setSelection(t->selStart, t->selEnd);
    SetCapture(s->hwnd);
    RECT termOnly = termRectOf(s);
    InvalidateRect(s->hwnd, &termOnly, TRUE);
}

// Gray out menu commands that cannot apply in the current state.
void applyMenuState(HMENU menu) {
    if (!menu) return;
    const State* s = g_state;
    const bool hasTab = s && s->active >= 0 &&
                        s->active < static_cast<int>(s->tabs.size());
    const int count = GetMenuItemCount(menu);
    for (int i = 0; i < count; ++i) {
        MENUITEMINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = MIIM_ID;
        if (GetMenuItemInfoW(menu, i, TRUE, &info) && info.wID != 0) {
            UINT flags = menuItemEnabled(static_cast<int>(info.wID), hasTab)
                             ? (MF_BYCOMMAND | MF_ENABLED)
                             : (MF_BYCOMMAND | MF_GRAYED);
            EnableMenuItem(menu, info.wID, flags);
            if (info.wID == IDM_BROADCAST || info.wID == IDM_OSC52) {
                const bool on = info.wID == IDM_BROADCAST ? s->cfg.broadcastInput
                                                          : s->cfg.allowOsc52;
                CheckMenuItem(menu, info.wID,
                              MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED));
            }
        }
    }
}

// X10 / SGR mouse reporting for ?1000 / ?1002 / ?1006. Returns true when the
// event was consumed by the remote application (no local selection).
bool reportTerminalMouse(State* s, UINT kind, WPARAM wp, LPARAM lp) {
    Tab* t = activeTab(s);
    if (!t || !t->term || !t->connected || !t->proto) return false;
    const int mode = t->term->mouseMode();
    if (mode == 0) return false;
    if (kind == WM_MOUSEMOVE) {
        if (mode != 1002 && mode != 1006) return false;
        if ((wp & MK_LBUTTON) == 0) return false;
    }
    const int x = static_cast<short>(LOWORD(lp));
    const int y = static_cast<short>(HIWORD(lp));
    const RECT r = termRectOf(s);
    if (x < r.left || x >= r.right || y < r.top || y >= r.bottom) return false;
    const int cx = (x - r.left) / s->cellW;
    const int cy = (y - r.top) / s->cellH;
    int button = (wp & MK_MBUTTON) ? 1 : ((wp & MK_RBUTTON) ? 2 : 0);
    int cb = (wp & MK_SHIFT) ? 4 : 0;
    if (wp & MK_CONTROL) cb |= 8;
    if (kind == WM_MOUSEMOVE) cb |= 32;
    const bool release = (kind == WM_LBUTTONUP);

    std::string seq;
    if (mode == 1006) {
        seq = "\x1b[<" + std::to_string(cb) + ';' + std::to_string(cx + 1) +
              ';' + std::to_string(cy + 1) + (release ? 'm' : 'M');
    } else {
        seq = "\x1b[M";
        seq.push_back(static_cast<char>(std::min(255, 32 + cb + button + 1)));
        seq.push_back(static_cast<char>(std::min(255, 32 + cx + 1)));
        seq.push_back(static_cast<char>(std::min(255, 32 + cy + 1)));
    }
    t->proto->writeAll(seq.data(), seq.size());
    return true;
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    State* s = g_state;
    switch (msg) {
    case WM_CREATE:
        return 0;
    case WM_INITMENUPOPUP:
        applyMenuState(reinterpret_cast<HMENU>(wParam));
        return 0;
    case WM_SIZE:
        if (s && s->hwnd == hwnd) recomputeMetrics(s);
        return 0;
    case WM_PAINT:
        if (s && s->hwnd == hwnd) paint(s);
        else { PAINTSTRUCT ps{}; BeginPaint(hwnd, &ps); EndPaint(hwnd, &ps); }
        return 0;
    case WM_COMMAND:
        if (s) onCommand(s, wParam);
        return 0;
    case WM_CHAR: {
        if (s && s->tabs.empty() && s->startSearchFocused) {
            if (wParam >= 0x20 && wParam != 0x7F)
                s->startSearch.push_back(static_cast<wchar_t>(wParam));
            RECT termOnly = termRectOf(s);
            InvalidateRect(hwnd, &termOnly, FALSE);
            return 0;
        }
        if (s) handleChar(s, wParam);
        return 0;
    }
    case WM_KEYDOWN: {
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (s && s->tabs.empty() && s->startSearchFocused) {
            if (wParam == VK_BACK) {
                if (!s->startSearch.empty()) s->startSearch.pop_back();
                s->suppressChar = true;
                RECT termOnly = termRectOf(s);
                InvalidateRect(hwnd, &termOnly, FALSE);
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                s->startSearch.clear();
                s->startSearchFocused = false;
                s->suppressChar = true;
                RECT termOnly = termRectOf(s);
                InvalidateRect(hwnd, &termOnly, FALSE);
                return 0;
            }
            if (wParam == VK_RETURN) {
                if (!startSessions(s).empty()) openRecentSession(s, 0);
                s->suppressChar = true;
                return 0;
            }
        }
        if (s) handleKeyDown(s, wParam, shift);
        return 0;
    }
    case WM_RBUTTONDOWN: {
        if (!s) return 0;
        int x = static_cast<int>(LOWORD(lParam));
        int y = static_cast<int>(HIWORD(lParam));
        if (y >= s->tabHeight) {   // terminal surface: right click pastes
            pasteClipboard(s);
            return 0;
        }
        if (y < 0) return 0;
        int stride = kTabWidth + kTabGap;
        int idx = (x - kTabLeft) / stride;
        int local = (x - kTabLeft) % stride;
        if (idx < 0 || idx >= static_cast<int>(s->tabs.size()) || local >= kTabWidth) return 0;
        if (s->active != idx) {
            s->active = idx;
            InvalidateRect(hwnd, nullptr, TRUE);
        }
        POINT pt{x, y};
        ClientToScreen(hwnd, &pt);
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, IDM_EDIT_TAB, L"编辑会话参数...");
        AppendMenuW(menu, MF_STRING, IDM_RECONNECT_TAB, L"重新连接");
        AppendMenuW(menu, MF_STRING, IDM_DUPLICATE_TAB, L"复制会话");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_SCRIPT_MANAGER, L"执行脚本...");
        AppendMenuW(menu, MF_STRING, IDM_CLOSE_TAB, L"关闭标签");
        TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        if (!s) return 0;
        const int x = static_cast<int>(LOWORD(lParam));
        const int y = static_cast<int>(HIWORD(lParam));
        Tab* t = activeTab(s);
        if (s->termView && t && t->term) {
            const std::wstring url = s->termView->hoveredLink(*t->term, termRectOf(s), x, y);
            if (!url.empty()) {
                ShellExecuteW(hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                return 0;
            }
        }
        if (!reportTerminalMouse(s, msg, wParam, lParam)) {
            handleMouseDown(s, x, y, (wParam & MK_SHIFT) != 0);
            if (s->termView && t && t->term && y >= s->tabHeight) {
                static DWORD lastDown = 0;
                static int lastX = -1000, lastY = -1000, clicks = 0;
                const DWORD now = GetTickCount();
                clicks = (now - lastDown <= GetDoubleClickTime() &&
                          std::abs(x - lastX) < s->cellW &&
                          std::abs(y - lastY) < s->cellH) ? clicks + 1 : 1;
                lastDown = now; lastX = x; lastY = y;
                const Terminal::Pos pos = s->termView->hitTest(termRectOf(s), x, y);
                if (pos.y < t->term->rows() && pos.x < t->term->cols()) {
                    if (clicks >= 3) s->termView->selectLine(*t->term, pos);
                    else if (clicks == 2) s->termView->selectWord(*t->term, pos);
                    if (clicks >= 2) {
                        t->selStart = t->term->selectionStart();
                        t->selEnd = t->term->selectionEnd();
                        RECT termOnly = termRectOf(s);
                        InvalidateRect(hwnd, &termOnly, FALSE);
                    }
                }
            }
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (s) {
            reportTerminalMouse(s, msg, wParam, lParam);
            Tab* t = activeTab(s);
            if (t && t->selecting) { t->selecting = false; ReleaseCapture(); }
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        static bool tracked = false;
        if (s) {
            reportTerminalMouse(s, msg, wParam, lParam);
            int mx = static_cast<int>(LOWORD(lParam));
            int my = static_cast<int>(HIWORD(lParam));
            int hoverTab = -1;
            bool hoverClose = false;
            bool hoverAdd = false;
            if (my >= 0 && my < s->tabHeight) {
                int stride = kTabWidth + kTabGap;
                int idx = (mx - kTabLeft) / stride;
                int local = (mx - kTabLeft) % stride;
                if (idx >= 0 && idx < static_cast<int>(s->tabs.size())) {
                    hoverTab = idx;
                    hoverClose = local >= kTabWidth - 22;
                } else {
                    int addX = kTabLeft + static_cast<int>(s->tabs.size()) * stride + 2;
                    hoverAdd = mx >= addX && mx < addX + kAddTabWidth;
                }
            }
            if (hoverTab != s->hoverTab || hoverClose != s->hoverClose ||
                hoverAdd != s->hoverAdd) {
                s->hoverTab = hoverTab;
                s->hoverClose = hoverClose;
                s->hoverAdd = hoverAdd;
                RECT tabOnly = tabRectOf(s);
                InvalidateRect(hwnd, &tabOnly, FALSE);
                // Show the full name for tabs whose label is ellipsized.
                if (s->tipWnd) {
                    if (hoverTab >= 0 && hoverTab < static_cast<int>(s->tabs.size())) {
                        s->tipText = utf8ToWide(s->tabs[static_cast<size_t>(hoverTab)]->profile.name);
                        if (!s->tipText.empty() && !s->tabs[static_cast<size_t>(hoverTab)]->connected)
                            s->tipText += L" [断开]";
                        TOOLINFOW ti{};
                        ti.cbSize = sizeof(ti);
                        ti.hwnd = hwnd;
                        ti.uId = 1;
                        ti.lpszText = const_cast<wchar_t*>(s->tipText.c_str());
                        SendMessageW(s->tipWnd, TTM_UPDATETIPTEXTW, 0,
                                     reinterpret_cast<LPARAM>(&ti));
                        SendMessageW(s->tipWnd, TTM_TRACKACTIVATE, TRUE,
                                     reinterpret_cast<LPARAM>(&ti));
                        POINT pt{mx, my};
                        ClientToScreen(hwnd, &pt);
                        SendMessageW(s->tipWnd, TTM_TRACKPOSITION, 0,
                                     MAKELPARAM(pt.x + 14, pt.y + 18));
                    } else {
                        TOOLINFOW ti{};
                        ti.cbSize = sizeof(ti);
                        ti.hwnd = hwnd;
                        ti.uId = 1;
                        SendMessageW(s->tipWnd, TTM_TRACKACTIVATE, FALSE,
                                     reinterpret_cast<LPARAM>(&ti));
                    }
                }
            }
            int hoverStart = hitStart(s, mx, my);
            if (hoverStart != s->hoverStart) {
                s->hoverStart = hoverStart;
                RECT termOnly = termRectOf(s);
                InvalidateRect(hwnd, &termOnly, FALSE);
            }
            HCURSOR cursor = LoadCursorW(nullptr, IDC_ARROW);
            if (hoverTab >= 0 || hoverClose || hoverAdd ||
                hoverStart == START_LOCAL || hoverStart == START_NEW ||
                hoverStart >= START_SESSION) {
                cursor = LoadCursorW(nullptr, IDC_HAND);
            } else if (hoverStart == START_SEARCH) {
                cursor = LoadCursorW(nullptr, IDC_IBEAM);
            }
            SetCursor(cursor);
            if (!tracked) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                tracked = true;
            }
        }
        if (s && (wParam & MK_LBUTTON)) {
            Tab* t = activeTab(s);
            if (t && t->selecting) {
                int x = static_cast<int>(LOWORD(lParam));
                int y = static_cast<int>(HIWORD(lParam));
                int col = std::min(std::max(0, x / s->cellW), s->cols - 1);
                int row = std::min(std::max(0, (y - s->tabHeight) / s->cellH), s->rows - 1);
                t->selEnd = {col + 1, row};
                t->term->setSelection(t->selStart, t->selEnd);
                RECT termOnly = termRectOf(s);
                InvalidateRect(hwnd, &termOnly, FALSE);
            }
        }
        return 0;
    }
    case WM_MOUSELEAVE: {
        if (s && s->tipWnd) {
            TOOLINFOW ti{};
            ti.cbSize = sizeof(ti);
            ti.hwnd = hwnd;
            ti.uId = 1;
            SendMessageW(s->tipWnd, TTM_TRACKACTIVATE, FALSE,
                         reinterpret_cast<LPARAM>(&ti));
        }
        if (s && (s->hoverTab != -1 || s->hoverClose || s->hoverAdd || s->hoverStart != -1)) {
            s->hoverTab = -1;
            s->hoverClose = s->hoverAdd = false;
            RECT tabOnly = tabRectOf(s);
            InvalidateRect(hwnd, &tabOnly, FALSE);
            if (s->hoverStart != -1) {
                s->hoverStart = -1;
                RECT termOnly = termRectOf(s);
                InvalidateRect(hwnd, &termOnly, FALSE);
            }
        }
        bool onLink = false;
        if (s && s->termView) {
            Tab* t = activeTab(s);
            if (t && t->term)
                onLink = !s->termView->hoveredLink(*t->term, termRectOf(s),
                    static_cast<int>(LOWORD(lParam)), static_cast<int>(HIWORD(lParam))).empty();
        }
        SetCursor(LoadCursorW(nullptr, onLink ? IDC_HAND : IDC_ARROW));
        return 0;
    }
    case WM_MOUSEWHEEL: {
        if (s) {
            Tab* t = activeTab(s);
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (t && delta != 0) {
                t->term->scrollBy(delta > 0 ? 3 : -3);
                RECT termOnly = termRectOf(s);
                InvalidateRect(hwnd, &termOnly, FALSE);
            }
        }
        return 0;
    }
    case WM_TERM_DATA: {
        Tab* t = findTab(s, static_cast<int>(wParam));
        std::string chunk;
        if (t) {
            std::lock_guard<std::mutex> lock(t->outMu);
            t->outPending = false;
            chunk.swap(t->outBuf);
            t->outBuf.clear();
        }
        if (t && t->term && !chunk.empty())
            t->term->feed(chunk.data(), chunk.size());

        // Device reports (DSR/DA/DECREQTPARM) must go back to the connected
        // protocol, never to the local terminal echo.
        if (t && t->term) {
            std::vector<std::string> replies;
            if (t->term->takeResponses(replies) > 0 && t->connected && t->proto) {
                for (const std::string& reply : replies)
                    t->proto->writeAll(reply.data(), reply.size());
            }
            std::vector<std::string> clips;
            if (t->term->takeClipboardWrites(clips) > 0) {
                for (const std::string& clip : clips) writeClipboardUtf8(clip);
            }
        }

        // Repaint only the rows the emulator reported as changed. This is the
        // difference between smooth 100MB cat output and a full-surface repaint
        // for every 8ms chunk.
        std::vector<int> changedRows;
        if (t && t->term) t->term->takeDirtyRows(changedRows);
        if (t && t == activeTab(s) && !changedRows.empty()) {
            const RECT termOnly = termRectOf(s);
            for (int row : changedRows) {
                if (row < 0 || row >= s->rows) continue;
                RECT line{termOnly.left, termOnly.top + row * s->cellH,
                          termOnly.right, termOnly.top + (row + 1) * s->cellH};
                InvalidateRect(hwnd, &line, FALSE);
            }
        } else if (!t) {
            RECT termOnly = termRectOf(s);
            InvalidateRect(hwnd, &termOnly, FALSE);
        }
        return 0;
    }
    case WM_TIMER: {
        if (s && wParam == kResizeDebounceTimer) {
            KillTimer(hwnd, kResizeDebounceTimer);
            applyTerminalResize(s);
        } else if (s && wParam == kBlinkTimer && s->termView) {
            s->termView->toggleBlink();
            RECT termOnly = termRectOf(s);
            InvalidateRect(hwnd, &termOnly, FALSE);
        }
        return 0;
    }
    case WM_RESIZE_SYNC: {
        Tab* t = findTab(s, static_cast<int>(wParam));
        if (t && t->connected && t->proto &&
            needsResizeOnFirstOutput(t->createdCols, t->createdRows, s->cols, s->rows)) {
            // The window was resized during connect; the first output has now
            // arrived, so the remote shell is ready to accept the final size.
            t->proto->resize(s->cols, s->rows);
        }
        return 0;
    }
    case WM_TAB_ENDED: {
        Tab* t = findTab(s, static_cast<int>(wParam));
        const bool linkLost = lParam != 0;
        if (t) {
            // Flush any bytes queued by the reader before appending our own
            // notice, otherwise the notice can appear before the final output.
            std::string tail;
            {
                std::lock_guard<std::mutex> lock(t->outMu);
                tail.swap(t->outBuf);
                t->outPending = false;
            }
            if (t->term && !tail.empty()) t->term->feed(tail.data(), tail.size());
            t->connected = false;
            if (t->proto) t->proto->close();
            if (linkLost) {
                // Keep this tab and every byte already rendered. Enter will
                // reconnect in place rather than opening a new tab.
                t->linkLost = true;
                t->awaitingPassword = false;
                t->pendingPassword.clear();
                setStatus(t, linkLostStatus());
                appendLineToTerminal(t, linkLostNotice());
            } else {
                t->linkLost = false;
                setStatus(t, "连接已关闭");
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_SCRIPT_LOG: {
        auto* text = reinterpret_cast<std::string*>(lParam);
        Tab* t = findTab(s, static_cast<int>(wParam));
        if (text) { if (t) appendLineToTerminal(t, *text); delete text; }
        RECT termOnly = termRectOf(s);
        InvalidateRect(hwnd, &termOnly, FALSE);
        return 0;
    }
    case WM_SCRIPT_SEND: {
        auto* text = reinterpret_cast<std::string*>(lParam);
        Tab* t = findTab(s, static_cast<int>(wParam));
        if (text) {
            if (t && t->connected && t->proto)
                t->proto->writeAll(text->data(), text->size());
            delete text;
        }
        return 0;
    }
    case WM_SCRIPT_DONE: {
        if (s) {
            s->scriptRunning = false;
            s->scriptCancel = false;
        }
        return 0;
    }
    case WM_CONNECT_DONE: {
        auto* res = reinterpret_cast<ConnectResult*>(lParam);
        Tab* t = findTab(s, static_cast<int>(wParam));
        if (res) {
            if (t && res->seq != t->connectSeq) {
                // A newer attempt is already in flight; drop this stale result.
                delete res;
                return 0;
            }
            if (t) {
                if (res->ok) {
                    t->connected = true;
                    // The window may have changed size while connecting.
                    // Keep the PTY in sync so remote tools use the full width.
                    if (t->proto) t->proto->resize(s->cols, s->rows);
                    setStatus(t, t->proto ? t->proto->status() : "已连接");
                    t->reader = std::thread(readerMain, s, t);
                } else {
                    // SSH auth failures are handled inline in the terminal.
                    if (!handleAuthFailure(s, t, res->err)) {
                        setStatus(t, "连接失败: " + res->err);
                        appendLineToTerminal(t, "[TermX] 连接失败: " + res->err);
                    }
                    if (t->proto) t->proto->close();
                }
            }
            delete res;
        }
        InvalidateRect(hwnd, nullptr, TRUE);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY: {
        if (s) {
            for (auto& t : s->tabs) {
                t->stop = true;
                if (t->proto) t->proto->close();
                if (t->reader.joinable()) t->reader.join();
                t->log.close();
            }
            s->tabs.clear();
            std::string err;
            saveConfig(s->cfg, err);
            releaseFonts(s);
            if (s->tipWnd) { DestroyWindow(s->tipWnd); s->tipWnd = nullptr; }
        }
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HMENU buildMenu() {
    HMENU menu = CreateMenu();
    HMENU file = CreatePopupMenu();
    AppendMenuW(file, MF_STRING, IDM_NEW, L"新建会话\tCtrl+T");
    AppendMenuW(file, MF_STRING, IDM_LOCAL, L"启动本地终端\tCtrl+Alt+T");
    AppendMenuW(file, MF_STRING, IDM_EDIT_TAB, L"编辑当前会话参数");
    AppendMenuW(file, MF_STRING, IDM_DUPLICATE_TAB, L"复制当前会话");
    AppendMenuW(file, MF_STRING, IDM_RECONNECT_TAB, L"重新连接当前会话");
    AppendMenuW(file, MF_STRING, IDM_MANAGER, L"会话管理器\tCtrl+Shift+S");
    AppendMenuW(file, MF_STRING, IDM_DISCONNECT, L"断开当前连接");
    AppendMenuW(file, MF_STRING, IDM_CLOSE_TAB, L"关闭标签\tCtrl+W");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file, MF_STRING, IDM_EXIT, L"退出");
    HMENU edit = CreatePopupMenu();
    AppendMenuW(edit, MF_STRING, IDM_COPY, L"复制\tCtrl+Shift+C");
    AppendMenuW(edit, MF_STRING, IDM_PASTE, L"粘贴\tCtrl+Shift+V");
    AppendMenuW(edit, MF_STRING, IDM_SELECT_ALL, L"全选\tCtrl+Shift+A");
    AppendMenuW(edit, MF_STRING, IDM_FIND, L"查找\tCtrl+Shift+F");
    AppendMenuW(edit, MF_STRING, IDM_CLEAR, L"发送清屏命令");
    HMENU view = CreatePopupMenu();
    AppendMenuW(view, MF_STRING, IDM_THEME_DARK, L"深色主题");
    AppendMenuW(view, MF_STRING, IDM_THEME_LIGHT, L"浅色主题");
    AppendMenuW(view, MF_STRING, IDM_THEME_SOLARIZED, L"Solarized");
    AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(view, MF_STRING, IDM_FONT, L"字体...");
    AppendMenuW(view, MF_STRING, IDM_FULLSCREEN, L"全屏\tF11");
    HMENU tools = CreatePopupMenu();
    AppendMenuW(tools, MF_STRING, IDM_BROADCAST, L"广播输入\tCtrl+Shift+B");
    AppendMenuW(tools, MF_STRING, IDM_PALETTE, L"命令面板\tCtrl+Shift+P");
    AppendMenuW(tools, MF_STRING, IDM_LOG, L"开始/停止日志\tCtrl+Shift+L");
    AppendMenuW(tools, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(tools, MF_STRING, IDM_SCRIPT_MANAGER, L"脚本管理器...");
    AppendMenuW(tools, MF_STRING, IDM_SCRIPT_RUN, L"运行脚本\tCtrl+Shift+R");
    AppendMenuW(tools, MF_STRING, IDM_SCRIPT_STOP, L"停止脚本\tCtrl+Shift+Q");
    AppendMenuW(tools, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(tools, MF_STRING, IDM_OSC52, L"允许 OSC 52 写入剪贴板");
    AppendMenuW(tools, MF_STRING, IDM_SNIPPETS, L"快捷命令说明");
    HMENU help = CreatePopupMenu();
    AppendMenuW(help, MF_STRING, IDM_ABOUT, L"关于 TermX");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(file), L"文件");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(edit), L"编辑");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(view), L"视图");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(tools), L"工具");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(help), L"帮助");
    return menu;
}

HACCEL buildAccelerators() {
    static ACCEL accels[] = {
        {FCONTROL | FVIRTKEY, 'T', IDM_NEW},
        {FCONTROL | FALT | FVIRTKEY, 'T', IDM_LOCAL},
        {FCONTROL | FVIRTKEY, 'W', IDM_CLOSE_TAB},
        {FCONTROL | FSHIFT | FVIRTKEY, 'S', IDM_MANAGER},
        {FCONTROL | FSHIFT | FVIRTKEY, 'C', IDM_COPY},
        {FCONTROL | FSHIFT | FVIRTKEY, 'V', IDM_PASTE},
        {FCONTROL | FSHIFT | FVIRTKEY, 'A', IDM_SELECT_ALL},
        {FCONTROL | FSHIFT | FVIRTKEY, 'F', IDM_FIND},
        {FCONTROL | FSHIFT | FVIRTKEY, 'P', IDM_PALETTE},
        {FCONTROL | FSHIFT | FVIRTKEY, 'B', IDM_BROADCAST},
        {FCONTROL | FSHIFT | FVIRTKEY, 'L', IDM_LOG},
        {FCONTROL | FSHIFT | FVIRTKEY, 'R', IDM_SCRIPT_RUN},
        {FCONTROL | FSHIFT | FVIRTKEY, 'Q', IDM_SCRIPT_STOP},
        {FVIRTKEY, VK_F11, IDM_FULLSCREEN}
    };
    return CreateAcceleratorTableW(accels, static_cast<int>(sizeof(accels) / sizeof(accels[0])));
}

} // namespace

int App::run(HINSTANCE hInst) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    State state;
    state.hInst = hInst;
    std::string err;
    loadConfig(state.cfg, err);
    state.themeIdx = themeIndex(state.cfg.theme.c_str());
    currentThemeIndex = state.themeIdx;

    HICON appIcon = LoadIconW(hInst, MAKEINTRESOURCE(IDI_TERM));
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"TermXMainWindow";
    wc.hIcon = appIcon;
    wc.hIconSm = appIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    RegisterClassExW(&wc);

    g_state = &state;
    state.hwnd = CreateWindowExW(0, L"TermXMainWindow", L"TermX",
                                 WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                 state.cfg.windowX, state.cfg.windowY,
                                 state.cfg.windowW, state.cfg.windowH,
                                 nullptr, buildMenu(), hInst, nullptr);
    if (!state.hwnd) {
        g_state = nullptr;
        WSACleanup();
        return 1;
    }
    InitCommonControls();
    state.tipWnd = CreateWindowExW(WS_EX_TRANSPARENT, TOOLTIPS_CLASSW, nullptr,
                                   WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                                   CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                   state.hwnd, nullptr, hInst, nullptr);
    if (state.tipWnd) {
        TOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.hwnd = state.hwnd;
        ti.uId = 1;
        ti.uFlags = TTF_TRACK | TTF_ABSOLUTE;
        ti.rect = RECT{0, 0, 0, 0};
        ti.lpszText = const_cast<wchar_t*>(L"");
        SendMessageW(state.tipWnd, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
        SendMessageW(state.tipWnd, TTM_SETMAXTIPWIDTH, 0, 320);
    }
    SendMessageW(state.hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(appIcon));
    SendMessageW(state.hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(appIcon));
    applyTitleBarTheme(state.hwnd, kThemes[state.themeIdx]);
    HACCEL accel = buildAccelerators();
    ShowWindow(state.hwnd, SW_SHOW);
    UpdateWindow(state.hwnd);
    recomputeMetrics(&state);

    state.termView = std::make_unique<TerminalView>();
    {
        TerminalView::Options vo;
        vo.cellW = state.cellW;
        vo.cellH = state.cellH;
        vo.fontSize = static_cast<float>(std::max(6, state.cfg.fontSize));
        vo.fontFamily = utf8ToWide(state.cfg.fontName);
        vo.theme = state.themeIdx == 1 ? TerminalView::Theme::Light
                 : state.themeIdx == 2 ? TerminalView::Theme::Solarized
                                       : TerminalView::Theme::Dark;
        std::string viewErr;
        if (!state.termView->initialize(vo, viewErr)) state.termView.reset();
    }
    SetTimer(state.hwnd, kBlinkTimer, 500, nullptr);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (!TranslateAcceleratorW(state.hwnd, accel, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    DestroyAcceleratorTable(accel);
    g_state = nullptr;
    WSACleanup();
    return 0;
}

} // namespace tx
