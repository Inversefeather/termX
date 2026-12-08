#include "ui/Dialogs.h"

#include <windows.h>
#include <commdlg.h>

#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <cstring>
#include <string>
#include <vector>

#include "Version.h"
#include "core/ScriptEngine.h"
#include "core/StringUtil.h"
#include "ui/Theme.h"
#include "ui/resource.h"

namespace tx {

// Implemented by the serial protocol backend.
std::vector<std::string> listSerialPorts();

namespace {

struct DlgBase {
    HINSTANCE hInst = nullptr;
    HWND parent = nullptr;
    bool done = false;
};

HFONT dialogFont() {
    static HFONT font = [] {
        LOGFONTW lf{};
        lf.lfHeight = -14;
        lf.lfWeight = FW_NORMAL;
        lf.lfCharSet = DEFAULT_CHARSET;
        lf.lfQuality = CLEARTYPE_QUALITY;
        wcscpy(lf.lfFaceName, L"Segoe UI");
        return CreateFontIndirectW(&lf);
    }();
    return font;
}

HFONT dialogBoldFont() {
    static HFONT font = [] {
        LOGFONTW lf{};
        lf.lfHeight = -14;
        lf.lfWeight = FW_SEMIBOLD;
        lf.lfCharSet = DEFAULT_CHARSET;
        lf.lfQuality = CLEARTYPE_QUALITY;
        wcscpy(lf.lfFaceName, L"Segoe UI");
        return CreateFontIndirectW(&lf);
    }();
    return font;
}

uint32_t dialogColorRef(uint32_t rgb) {
    return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}

uint32_t dialogShade(uint32_t c, int delta) {
    auto ch = [&](int shift) {
        int v = static_cast<int>((c >> shift) & 0xFF) + delta;
        return static_cast<uint32_t>(std::max(0, std::min(255, v)));
    };
    return (ch(16) << 16) | (ch(8) << 8) | ch(0);
}

HBRUSH dialogBrush(uint32_t color) {
    static HBRUSH brush = nullptr;
    static uint32_t cached = 0;
    if (!brush || cached != color) {
        if (brush) DeleteObject(brush);
        brush = CreateSolidBrush(dialogColorRef(color));
        cached = color;
    }
    return brush;
}

// Shared background/control colors for every dialog.
bool dialogColors(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT& out) {
    const Theme& th = kThemes[currentThemeIndex];
    if (msg == WM_ERASEBKGND) {
        HDC dc = reinterpret_cast<HDC>(wParam);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(dialogColorRef(th.dialogBg));
        FillRect(dc, &rc, br);
        DeleteObject(br);
        RECT accent{rc.left, rc.top, rc.right, rc.top + 3};
        HBRUSH ab = CreateSolidBrush(dialogColorRef(th.accent));
        FillRect(dc, &accent, ab);
        DeleteObject(ab);
        out = 1;
        return true;
    }
    if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORBTN) {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, dialogColorRef(th.dialogText));
        // A real brush is required: NULL_BRUSH leaves stale gray pixels behind
        // static controls on some Windows versions.
        out = reinterpret_cast<LRESULT>(dialogBrush(th.dialogBg));
        return true;
    }
    if (msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX) {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetBkColor(dc, dialogColorRef(th.inputBg));
        SetTextColor(dc, dialogColorRef(th.inputText));
        out = reinterpret_cast<LRESULT>(dialogBrush(th.inputBg));
        return true;
    }
    (void)lParam;
    return false;
}

void drawDialogButton(DRAWITEMSTRUCT* dis) {
    if (!dis || dis->CtlType != ODT_BUTTON) return;
    const Theme& th = kThemes[currentThemeIndex];
    bool isDefault = (GetWindowLongPtrW(dis->hwndItem, GWL_STYLE) & BS_DEFPUSHBUTTON) != 0;
    bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    bool hot = (dis->itemState & ODS_HOTLIGHT) != 0;
    bool pressed = (dis->itemState & ODS_SELECTED) != 0;

    uint32_t bg = isDefault ? th.accent : th.buttonBg;
    uint32_t fg = isDefault ? (th.dark ? 0x0B1116 : 0xFFFFFF) : th.buttonText;
    if (hot && !isDefault) bg = th.buttonHover;
    if (pressed) bg = dialogShade(bg, -18);
    if (disabled) { bg = dialogShade(bg, 12); fg = th.statusMuted; }

    HBRUSH br = CreateSolidBrush(dialogColorRef(bg));
    FillRect(dis->hDC, &dis->rcItem, br);
    DeleteObject(br);
    HPEN pen = CreatePen(PS_SOLID, 1, dialogColorRef(dialogShade(bg, -18)));
    HPEN oldPen = static_cast<HPEN>(SelectObject(dis->hDC, pen));
    HBRUSH oldBrush = static_cast<HBRUSH>(SelectObject(dis->hDC, GetStockObject(NULL_BRUSH)));
    Rectangle(dis->hDC, dis->rcItem.left, dis->rcItem.top,
              dis->rcItem.right, dis->rcItem.bottom);
    SelectObject(dis->hDC, oldBrush);
    SelectObject(dis->hDC, oldPen);
    DeleteObject(pen);

    wchar_t text[256]{};
    GetWindowTextW(dis->hwndItem, text, 256);
    HFONT oldFont = static_cast<HFONT>(SelectObject(dis->hDC, dialogFont()));
    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, dialogColorRef(fg));
    DrawTextW(dis->hDC, text, -1, &dis->rcItem,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dis->hDC, oldFont);
    if (dis->itemState & ODS_FOCUS) DrawFocusRect(dis->hDC, &dis->rcItem);
}

HWND makeControl(HINSTANCE hInst, HWND parent, const wchar_t* cls,
                 const wchar_t* text, int x, int y, int w, int h,
                 DWORD style, int id, DWORD ex = 0) {
    // Push buttons get an owner-draw pass so their colors follow the theme;
    // checkboxes keep their native look.
    int buttonType = style & 0x0F;
    if (wcscmp(cls, L"Button") == 0 && (buttonType == 0 || buttonType == BS_DEFPUSHBUTTON))
        style |= BS_OWNERDRAW;
    // Static labels are not input targets — leaving WS_TABSTOP on them makes
    // IsDialogMessage land on a label and Tab appears to "skip"/stall.
    DWORD tabStop = (wcscmp(cls, L"Static") == 0) ? 0 : WS_TABSTOP;
    HWND hwnd = CreateWindowExW(ex, cls, text,
                                WS_CHILD | WS_VISIBLE | tabStop | style,
                                x, y, w, h, parent,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                hInst, nullptr);
    SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(dialogFont()), TRUE);
    return hwnd;
}

void setText(HWND h, const std::string& s) {
    SetWindowTextW(h, utf8ToWide(s).c_str());
}

std::string getText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring buf(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) GetWindowTextW(h, buf.data(), n + 1);
    return wideToUtf8(buf);
}

int comboIndex(HWND h) {
    return static_cast<int>(SendMessageW(h, CB_GETCURSEL, 0, 0));
}

void centerOnParent(HWND hwnd, HWND parent) {
    RECT rc{}, pr{};
    GetWindowRect(hwnd, &rc);
    if (parent && IsWindow(parent)) GetWindowRect(parent, &pr);
    int w = static_cast<int>(rc.right - rc.left);
    int h = static_cast<int>(rc.bottom - rc.top);
    int x = (pr.left + pr.right) / 2 - w / 2;
    int y = (pr.top + pr.bottom) / 2 - h / 2;
    SetWindowPos(hwnd, nullptr, x < 0 ? 0 : x, y < 0 ? 0 : y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

// Each dialog uses its own class so it can have a dedicated WndProc.
HWND createDialogWindow(HINSTANCE hInst, HWND parent, const wchar_t* className,
                        WNDPROC proc, const wchar_t* title, int w, int h, void* state) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = hInst;
    wc.lpszClassName = className;
    wc.hbrBackground = nullptr;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    static std::vector<ATOM> atoms;
    if (!GetClassInfoExW(hInst, className, &wc)) {
        wc.lpfnWndProc = proc;
        RegisterClassExW(&wc);
    }
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT,
                                className, title, WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                                0, 0, w, h, parent, nullptr, hInst, state);
    HICON icon = LoadIconW(hInst, MAKEINTRESOURCE(IDI_TERM));
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
    SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(dialogFont()), TRUE);
    applyTitleBarTheme(hwnd, kThemes[currentThemeIndex]);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    centerOnParent(hwnd, parent);
    return hwnd;
}

void runModal(HWND hwnd, HWND parent) {
    EnableWindow(parent, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    // Give focus to the first real tab stop so Tab/Shift+Tab have a starting
    // point and typing goes straight into the first editable field.
    HWND first = GetNextDlgTabItem(hwnd, nullptr, FALSE);
    if (first) SetFocus(first);
    MSG msg{};
    while (IsWindow(hwnd) && GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (IsWindow(parent)) {
        EnableWindow(parent, TRUE);
        SetForegroundWindow(parent);
    }
}

void addLabel(HINSTANCE hInst, HWND parent, int x, int y, int w, const wchar_t* text) {
    makeControl(hInst, parent, L"Static", text, x, y, w, 20, 0, 0);
}

// ---------------------------------------------------------------- Connection

enum ConnField {
    CF_PROTO = 1, CF_NAME, CF_HOST, CF_PORT, CF_USER, CF_PASS, CF_KEY, CF_KEYPASS,
    CF_SHELL, CF_WORKDIR, CF_COM, CF_BAUD, CF_PARITY, CF_DATABITS, CF_STOPBITS, CF_FLOW,
    CF_TMUX_TRANSPORT, CF_TMUX_SESSION, CF_INITIAL, CF_MACROS, CF_LOG,
    CF_SAVEPWD, CF_CONPTY, CF_TMUXCC, CF_OK, CF_CANCEL, CF_REFRESH, CF_COUNT
};

enum ConnGroup {
    CG_ALWAYS = 0, CG_NET, CG_SSH, CG_LOCAL, CG_SHELL,
    CG_SERIAL, CG_TMUX, CG_COMMON
};

struct PlacedControl {
    HWND hwnd = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
};

struct ConnRow {
    int group = CG_ALWAYS;
    int height = 28;
    std::vector<PlacedControl> controls;
};

struct ConnState : DlgBase {
    HWND fields[CF_COUNT]{};
    SessionProfile profile;
    bool editing = false;
    std::vector<std::string> ports;
    bool result = false;
    std::vector<ConnRow> rows;
};

void fillSerialPorts(ConnState* s, bool keepCurrent) {
    HWND combo = s->fields[CF_COM];
    if (!combo) return;
    std::string current;
    if (keepCurrent) current = getText(combo);
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    s->ports = listSerialPorts();
    for (const auto& port : s->ports) {
        SendMessageW(combo, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(utf8ToWide(port).c_str()));
    }
    if (!current.empty()) {
        SetWindowTextW(combo, utf8ToWide(current).c_str());
    } else if (!s->ports.empty()) {
        SendMessageW(combo, CB_SETCURSEL, 0, 0);
    }
}

// Show only the fields that belong to the selected protocol and pack them
// into consecutive rows, so the dialog stays compact and tidy.
void layoutConn(ConnState* s) {
    ProtocolType p = static_cast<ProtocolType>(comboIndex(s->fields[CF_PROTO]));
    bool net = (p == ProtocolType::SSH || p == ProtocolType::Telnet || p == ProtocolType::TCP);
    bool ssh = (p == ProtocolType::SSH);
    bool localShell = (p == ProtocolType::Shell);
    bool serial = (p == ProtocolType::Serial);
    bool tmux = (p == ProtocolType::Tmux);
    bool remoteTmux = tmux && getText(s->fields[CF_TMUX_TRANSPORT]) == "ssh";

    auto visible = [&](int group) {
        switch (group) {
        case CG_NET:    return net || remoteTmux;
        case CG_SSH:    return ssh || remoteTmux;
        case CG_LOCAL:  return localShell;
        case CG_SHELL:  return localShell || (tmux && !remoteTmux);
        case CG_SERIAL: return serial;
        case CG_TMUX:   return tmux;
        default:        return true;
        }
    };

    int y = 42; // leave room for the accent strip at the top
    for (const auto& row : s->rows) {
        bool show = visible(row.group);
        for (const auto& c : row.controls) {
            if (!c.hwnd) continue;
            ShowWindow(c.hwnd, show ? SW_SHOW : SW_HIDE);
            if (show) SetWindowPos(c.hwnd, nullptr, c.x, y + c.y, c.w, c.h, SWP_NOZORDER);
        }
        if (show) y += row.height;
    }

    // y is in client coordinates; convert the desired client size to the
    // outer window size, otherwise the title bar / border non-client area
    // eats into the buttons at the bottom and clips them.
    int neededClient = std::max(360, y + 14);
    HWND dlg = s->fields[CF_OK] ? GetParent(s->fields[CF_OK]) : nullptr;
    if (dlg) {
        RECT rc{};
        GetClientRect(dlg, &rc);          // keep the current client width (534)
        rc.bottom = neededClient;         // only adjust the client height
        AdjustWindowRectEx(&rc, static_cast<DWORD>(GetWindowLongW(dlg, GWL_STYLE)), FALSE, 0);
        SetWindowPos(dlg, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        centerOnParent(dlg, s->parent);
        InvalidateRect(dlg, nullptr, TRUE);
    }
}

std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t end = s.find('\n', start);
        if (end == std::string::npos) end = s.size();
        std::string line = s.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) out.push_back(line);
        if (end == s.size()) break;
        start = end + 1;
    }
    return out;
}

std::string joinLines(const std::vector<std::string>& lines) {
    std::string out;
    for (const auto& l : lines) { out += l; out += '\n'; }
    return out;
}

LRESULT CALLBACK connProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ConnState* s = reinterpret_cast<ConnState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
    LRESULT themed = 0;
    if (dialogColors(hwnd, msg, wParam, lParam, themed)) return themed;
    if (msg == WM_DRAWITEM) { drawDialogButton(reinterpret_cast<DRAWITEMSTRUCT*>(lParam)); return 0; }
    switch (msg) {
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);
        if (code == CBN_SELCHANGE && id == CF_PROTO) {
            if (static_cast<ProtocolType>(comboIndex(s->fields[CF_PROTO])) == ProtocolType::Serial)
                fillSerialPorts(s, true);
            layoutConn(s);
            return 0;
        }
        if (code == CBN_SELCHANGE && id == CF_TMUX_TRANSPORT) { layoutConn(s); return 0; }
        if (id == CF_REFRESH) {
            fillSerialPorts(s, true);
            MessageBoxW(hwnd, (L"已找到 " + std::to_wstring(s->ports.size()) + L" 个串口").c_str(),
                        L"刷新串口", MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        if (id == CF_OK) {
            SessionProfile& p = s->profile;
            p.protocol = static_cast<ProtocolType>(comboIndex(s->fields[CF_PROTO]));
            p.name = getText(s->fields[CF_NAME]);
            p.host = getText(s->fields[CF_HOST]);
            p.port = static_cast<uint16_t>(std::strtoul(getText(s->fields[CF_PORT]).c_str(), nullptr, 10));
            p.username = getText(s->fields[CF_USER]);
            p.password = getText(s->fields[CF_PASS]);
            p.savePassword = IsDlgButtonChecked(hwnd, CF_SAVEPWD) == BST_CHECKED;
            p.privateKeyPath = getText(s->fields[CF_KEY]);
            p.privateKeyPassphrase = getText(s->fields[CF_KEYPASS]);
            p.shellPath = getText(s->fields[CF_SHELL]);
            p.workingDir = getText(s->fields[CF_WORKDIR]);
            p.useConPty = IsDlgButtonChecked(hwnd, CF_CONPTY) == BST_CHECKED;
            p.comPort = getText(s->fields[CF_COM]);
            p.baudRate = std::strtoul(getText(s->fields[CF_BAUD]).c_str(), nullptr, 10);
            p.dataBits = std::atoi(getText(s->fields[CF_DATABITS]).c_str());
            p.stopBits = std::atoi(getText(s->fields[CF_STOPBITS]).c_str());
            p.parity = getText(s->fields[CF_PARITY]);
            p.flowControl = getText(s->fields[CF_FLOW]);
            p.tmuxTransport = getText(s->fields[CF_TMUX_TRANSPORT]);
            p.tmuxSession = getText(s->fields[CF_TMUX_SESSION]);
            p.tmuxControlMode = IsDlgButtonChecked(hwnd, CF_TMUXCC) == BST_CHECKED;
            p.initialCommand = getText(s->fields[CF_INITIAL]);
            p.macros = splitLines(getText(s->fields[CF_MACROS]));
            p.logPath = getText(s->fields[CF_LOG]);
            if (p.name.empty()) {
                p.name = p.host.empty() ? protocolName(p.protocol) : p.host;
            }
            s->result = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == CF_CANCEL) { DestroyWindow(hwnd); return 0; }
        break;
    }
    case WM_KEYDOWN:
        // IsDialogMessage normally owns Tab, but fall back to explicit tab-stop
        // traversal in case it was not consumed (e.g. focus on the dialog itself).
        if (wParam == VK_TAB) {
            HWND cur = GetFocus();
            HWND next = GetNextDlgTabItem(hwnd, cur, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            if (next) SetFocus(next);
            return 0;
        }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ----------------------------------------------------------- Session manager

enum SMField { SM_LIST = 100, SM_CONNECT, SM_NEW, SM_EDIT, SM_DELETE,
               SM_IMPORT, SM_EXPORT, SM_CLOSE };

struct SMState : DlgBase {
    const std::vector<SessionProfile>* sessions = nullptr;
    int selected = -1;
    SessionAction action = SessionAction::Close;
    std::string err;
};

LRESULT CALLBACK smProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SMState* s = reinterpret_cast<SMState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
    LRESULT themed = 0;
    if (dialogColors(hwnd, msg, wParam, lParam, themed)) return themed;
    if (msg == WM_DRAWITEM) { drawDialogButton(reinterpret_cast<DRAWITEMSTRUCT*>(lParam)); return 0; }
    switch (msg) {
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);
        if (id == SM_LIST && code == LBN_SELCHANGE) {
            HWND list = GetDlgItem(hwnd, SM_LIST);
            s->selected = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
            return 0;
        }
        if (id == SM_LIST && code == LBN_DBLCLK) {
            HWND list = GetDlgItem(hwnd, SM_LIST);
            s->selected = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
            s->action = SessionAction::Connect;
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == SM_CONNECT) { s->action = SessionAction::Connect; DestroyWindow(hwnd); return 0; }
        if (id == SM_NEW) { s->action = SessionAction::New; DestroyWindow(hwnd); return 0; }
        if (id == SM_EDIT) { s->action = SessionAction::Edit; DestroyWindow(hwnd); return 0; }
        if (id == SM_DELETE) { s->action = SessionAction::Delete; DestroyWindow(hwnd); return 0; }
        if (id == SM_IMPORT) { s->action = SessionAction::Import; DestroyWindow(hwnd); return 0; }
        if (id == SM_EXPORT) { s->action = SessionAction::Export; DestroyWindow(hwnd); return 0; }
        if (id == SM_CLOSE) { s->action = SessionAction::Close; DestroyWindow(hwnd); return 0; }
        break;
    }
    case WM_CLOSE:
        s->action = SessionAction::Close;
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------- Find dialog

enum FindField { FD_EDIT = 200, FD_NEXT, FD_PREV, FD_CLOSE };

struct FindState : DlgBase {
    std::wstring query;
    bool forward = true;
};

LRESULT CALLBACK findProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    FindState* s = reinterpret_cast<FindState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
    LRESULT themed = 0;
    if (dialogColors(hwnd, msg, wParam, lParam, themed)) return themed;
    if (msg == WM_DRAWITEM) { drawDialogButton(reinterpret_cast<DRAWITEMSTRUCT*>(lParam)); return 0; }
    if (msg == WM_COMMAND) {
        int id = LOWORD(wParam);
        if (id == FD_NEXT || id == (FD_NEXT + 1)) {
            int n = GetWindowTextLengthW(GetDlgItem(hwnd, FD_EDIT));
            std::wstring buf(static_cast<size_t>(n > 0 ? n : 0), L'\0');
            if (n > 0) GetWindowTextW(GetDlgItem(hwnd, FD_EDIT), buf.data(), n + 1);
            s->query = buf;
            s->forward = (id == FD_NEXT);
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == FD_CLOSE) { DestroyWindow(hwnd); return 0; }
    }
    if (msg == WM_CLOSE) { DestroyWindow(hwnd); return 0; }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// -------------------------------------------------------------- Command palette

enum PalField { PAL_EDIT = 300, PAL_LIST };

struct PalState : DlgBase {
    std::vector<std::wstring> all;
    std::wstring result;
};

void palFilter(PalState* s, HWND hwnd, const std::wstring& q) {
    HWND list = GetDlgItem(hwnd, PAL_LIST);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    std::wstring lower;
    for (wchar_t c : q) lower += static_cast<wchar_t>(towlower(c));
    for (const auto& cmd : s->all) {
        std::wstring cl;
        for (wchar_t c : cmd) cl += static_cast<wchar_t>(towlower(c));
        if (lower.empty() || cl.find(lower) != std::wstring::npos) {
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(cmd.c_str()));
        }
    }
    if (SendMessageW(list, LB_GETCOUNT, 0, 0) > 0) SendMessageW(list, LB_SETCURSEL, 0, 0);
}

LRESULT CALLBACK palProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PalState* s = reinterpret_cast<PalState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
    LRESULT themed = 0;
    if (dialogColors(hwnd, msg, wParam, lParam, themed)) return themed;
    if (msg == WM_DRAWITEM) { drawDialogButton(reinterpret_cast<DRAWITEMSTRUCT*>(lParam)); return 0; }
    switch (msg) {
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);
        if (id == PAL_EDIT && code == EN_CHANGE) {
            int n = GetWindowTextLengthW(GetDlgItem(hwnd, PAL_EDIT));
            std::wstring buf(static_cast<size_t>(n > 0 ? n : 0), L'\0');
            if (n > 0) GetWindowTextW(GetDlgItem(hwnd, PAL_EDIT), buf.data(), n + 1);
            palFilter(s, hwnd, buf);
            return 0;
        }
        if (id == PAL_EDIT && code == 0) { // Enter pressed in edit control
            HWND list = GetDlgItem(hwnd, PAL_LIST);
            int sel = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
            if (sel >= 0) {
                int len = static_cast<int>(SendMessageW(list, LB_GETTEXTLEN, sel, 0));
                std::wstring buf(static_cast<size_t>(len), L'\0');
                SendMessageW(list, LB_GETTEXT, sel, reinterpret_cast<LPARAM>(buf.data()));
                s->result = buf;
            }
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == PAL_LIST && code == LBN_DBLCLK) {
            HWND list = GetDlgItem(hwnd, PAL_LIST);
            int sel = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
            if (sel >= 0) {
                int len = static_cast<int>(SendMessageW(list, LB_GETTEXTLEN, sel, 0));
                std::wstring buf(static_cast<size_t>(len), L'\0');
                SendMessageW(list, LB_GETTEXT, sel, reinterpret_cast<LPARAM>(buf.data()));
                s->result = buf;
            }
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

bool showConnectionDialog(HINSTANCE hInst, HWND parent, SessionProfile& profile,
                          bool editing, const std::vector<std::string>& serialPorts) {
    ConnState s;
    s.hInst = hInst; s.parent = parent; s.profile = profile; s.editing = editing; s.ports = serialPorts;
    HWND hwnd = createDialogWindow(hInst, parent, L"TermXConnDlg", connProc,
                                   editing ? L"编辑会话" : L"新建会话", 540, 560, &s);

    auto beginRow = [&](int group, int height) {
        s.rows.push_back({group, height, {}});
        return static_cast<int>(s.rows.size()) - 1;
    };
    auto place = [&](int rowIndex, HWND ctrl, int x, int y, int w, int hgt) {
        s.rows[rowIndex].controls.push_back({ctrl, x, y, w, hgt});
    };
    auto addStatic = [&](int rowIndex, const wchar_t* text, int x, int w) {
        HWND h = makeControl(hInst, hwnd, L"Static", text, x, 0, w, 20, 0, 0);
        place(rowIndex, h, x, 3, w, 20);
        return h;
    };
    auto addField = [&](int rowIndex, const wchar_t* cls, const wchar_t* text,
                        int x, int y, int w, int h, DWORD style, ConnField id,
                        DWORD ex = 0) {
        HWND field = makeControl(hInst, hwnd, cls, text, x, 0, w, h, style, id, ex);
        if (id > 0 && id < CF_COUNT) s.fields[id] = field;
        place(rowIndex, field, x, y, w, h);
        return field;
    };
    auto addSection = [&](const wchar_t* text) {
        int r = beginRow(CG_ALWAYS, 26);
        HWND h = addStatic(r, text, 12, 300);
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(dialogBoldFont()), TRUE);
    };

    int r = beginRow(CG_ALWAYS, 30);
    addStatic(r, L"协议", 12, 96);
    // Combo height determines the drop-down list height; a 22px combo has no
    // visible rows when opened.
    addField(r, L"ComboBox", L"", 112, 0, 200, 120,
             CBS_DROPDOWNLIST | WS_VSCROLL, CF_PROTO);
    for (int i = 0; i < 6; ++i)
        SendMessageW(s.fields[CF_PROTO], CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(utf8ToWide(protocolName(static_cast<ProtocolType>(i))).c_str()));
    SendMessageW(s.fields[CF_PROTO], CB_SETCURSEL,
                 static_cast<WPARAM>(static_cast<int>(profile.protocol)), 0);

    r = beginRow(CG_ALWAYS, 28);
    addStatic(r, L"会话名称", 12, 96);
    addField(r, L"Edit", L"", 112, 0, 400, 22, 0, CF_NAME);
    setText(s.fields[CF_NAME], profile.name);

    addSection(L"连接参数");

    r = beginRow(CG_NET, 28);
    addStatic(r, L"主机", 12, 96);
    addField(r, L"Edit", L"", 112, 0, 230, 22, 0, CF_HOST);
    setText(s.fields[CF_HOST], profile.host);
    addStatic(r, L"端口", 356, 40);
    addField(r, L"Edit", L"", 396, 0, 110, 22, 0, CF_PORT);
    setText(s.fields[CF_PORT], std::to_string(profile.port));

    r = beginRow(CG_SSH, 28);
    addStatic(r, L"用户名", 12, 96);
    addField(r, L"Edit", L"", 112, 0, 178, 22, 0, CF_USER);  // 112..290
    setText(s.fields[CF_USER], profile.username);
    addStatic(r, L"密码", 300, 50);  // no overlap with the user-name field
    addField(r, L"Edit", L"", 352, 0, 158, 22, ES_PASSWORD, CF_PASS);
    setText(s.fields[CF_PASS], profile.password);

    r = beginRow(CG_SSH, 28);
    addStatic(r, L"私钥路径", 12, 96);
    addField(r, L"Edit", L"", 112, 0, 400, 22, 0, CF_KEY);
    setText(s.fields[CF_KEY], profile.privateKeyPath);

    r = beginRow(CG_SSH, 28);
    addStatic(r, L"私钥口令", 12, 96);
    addField(r, L"Edit", L"", 112, 0, 400, 22, 0, CF_KEYPASS);
    setText(s.fields[CF_KEYPASS], profile.privateKeyPassphrase);

    r = beginRow(CG_SSH, 26);
    addField(r, L"Button", L"保存密码 (DPAPI 加密)", 112, 2, 200, 22,
             BS_AUTOCHECKBOX, CF_SAVEPWD);

    r = beginRow(CG_SHELL, 28);
    addStatic(r, L"外部 Shell", 12, 96);
    addField(r, L"Edit", L"", 112, 0, 400, 22, 0, CF_SHELL);
    setText(s.fields[CF_SHELL], profile.shellPath);

    r = beginRow(CG_LOCAL, 20);
    addStatic(r, L"留空使用 TermX 内置虚拟 Shell；填写路径则启动外部 Shell", 12, 400);

    r = beginRow(CG_LOCAL, 28);
    addStatic(r, L"工作目录", 12, 96);
    addField(r, L"Edit", L"", 112, 0, 400, 22, 0, CF_WORKDIR);
    setText(s.fields[CF_WORKDIR], profile.workingDir);

    r = beginRow(CG_LOCAL, 26);
    addField(r, L"Button", L"使用 ConPTY", 112, 2, 140, 22,
             BS_AUTOCHECKBOX, CF_CONPTY);

    r = beginRow(CG_SERIAL, 28);
    addStatic(r, L"串口", 12, 96);
    addField(r, L"ComboBox", L"", 112, 0, 110, 120,
             CBS_DROPDOWN | WS_VSCROLL, CF_COM);
    int comSelected = -1;
    for (size_t i = 0; i < serialPorts.size(); ++i) {
        SendMessageW(s.fields[CF_COM], CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(utf8ToWide(serialPorts[i]).c_str()));
        if (serialPorts[i] == profile.comPort) comSelected = static_cast<int>(i);
    }
    if (comSelected < 0 && !serialPorts.empty()) comSelected = 0;
    if (comSelected >= 0) SendMessageW(s.fields[CF_COM], CB_SETCURSEL, comSelected, 0);
    addField(r, L"Button", L"刷新", 226, 0, 40, 22, 0, CF_REFRESH);
    addStatic(r, L"波特率", 270, 56);
    addField(r, L"Edit", L"", 330, 0, 66, 22, 0, CF_BAUD);
    setText(s.fields[CF_BAUD], std::to_string(profile.baudRate));
    addStatic(r, L"校验", 400, 40);
    addField(r, L"ComboBox", L"", 444, 0, 72, 120,
             CBS_DROPDOWNLIST | WS_VSCROLL, CF_PARITY);
    int parityCount = 0;
    for (const wchar_t* p : {L"none", L"odd", L"even", L"mark", L"space"}) {
        SendMessageW(s.fields[CF_PARITY], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(p));
        if (profile.parity == wideToUtf8(p)) SendMessageW(s.fields[CF_PARITY], CB_SETCURSEL, parityCount, 0);
        ++parityCount;
    }

    r = beginRow(CG_SERIAL, 28);
    addStatic(r, L"数据位", 12, 96);
    addField(r, L"Edit", L"", 112, 0, 80, 22, 0, CF_DATABITS);
    setText(s.fields[CF_DATABITS], profile.dataBits ? std::to_string(profile.dataBits) : "8");
    addStatic(r, L"停止位", 210, 60);
    addField(r, L"Edit", L"", 274, 0, 80, 22, 0, CF_STOPBITS);
    setText(s.fields[CF_STOPBITS], profile.stopBits ? std::to_string(profile.stopBits) : "1");
    addStatic(r, L"流控", 366, 40);
    addField(r, L"ComboBox", L"", 410, 0, 100, 120,
             CBS_DROPDOWNLIST | WS_VSCROLL, CF_FLOW);
    int flowCount = 0;
    for (const wchar_t* f : {L"none", L"rtscts", L"xonxoff"}) {
        SendMessageW(s.fields[CF_FLOW], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(f));
        if (profile.flowControl == wideToUtf8(f)) SendMessageW(s.fields[CF_FLOW], CB_SETCURSEL, flowCount, 0);
        ++flowCount;
    }

    r = beginRow(CG_TMUX, 28);
    addStatic(r, L"Tmux 通道", 12, 96);
    addField(r, L"ComboBox", L"", 112, 0, 120, 120,
             CBS_DROPDOWNLIST | WS_VSCROLL, CF_TMUX_TRANSPORT);
    SendMessageW(s.fields[CF_TMUX_TRANSPORT], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"ssh"));
    SendMessageW(s.fields[CF_TMUX_TRANSPORT], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"local"));
    SendMessageW(s.fields[CF_TMUX_TRANSPORT], CB_SETCURSEL,
                 profile.tmuxTransport == "local" ? 1 : 0, 0);
    addStatic(r, L"会话名", 246, 60);
    addField(r, L"Edit", L"", 310, 0, 200, 22, 0, CF_TMUX_SESSION);
    setText(s.fields[CF_TMUX_SESSION], profile.tmuxSession.empty() ? "main" : profile.tmuxSession);

    r = beginRow(CG_TMUX, 26);
    addField(r, L"Button", L"tmux 控制模式", 112, 2, 150, 22,
             BS_AUTOCHECKBOX, CF_TMUXCC);

    addSection(L"通用设置");

    r = beginRow(CG_COMMON, 28);
    addStatic(r, L"初始命令", 12, 96);
    addField(r, L"Edit", L"", 112, 0, 400, 22, 0, CF_INITIAL);
    setText(s.fields[CF_INITIAL], profile.initialCommand);

    r = beginRow(CG_COMMON, 68);
    addStatic(r, L"登录后宏", 12, 96);
    addField(r, L"Edit", L"", 112, 0, 400, 60,
             ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, CF_MACROS);
    setText(s.fields[CF_MACROS], joinLines(profile.macros));

    r = beginRow(CG_COMMON, 28);
    addStatic(r, L"会话日志", 12, 96);
    addField(r, L"Edit", L"", 112, 0, 400, 22, 0, CF_LOG);
    setText(s.fields[CF_LOG], profile.logPath);

    r = beginRow(CG_ALWAYS, 38);
    addField(r, L"Button", L"确定", 330, 6, 80, 26, BS_DEFPUSHBUTTON, CF_OK);
    addField(r, L"Button", L"取消", 424, 6, 80, 26, 0, CF_CANCEL);

    CheckDlgButton(hwnd, CF_SAVEPWD, profile.savePassword ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, CF_CONPTY, profile.useConPty ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, CF_TMUXCC, profile.tmuxControlMode ? BST_CHECKED : BST_UNCHECKED);

    layoutConn(&s);
    runModal(hwnd, parent);
    if (s.result) profile = s.profile;
    return s.result;
}

SessionAction showSessionManager(HINSTANCE hInst, HWND parent,
                                 const std::vector<SessionProfile>& sessions,
                                 int& selectedIndex, std::string& err) {
    SMState s;
    s.hInst = hInst; s.parent = parent; s.sessions = &sessions;
    HWND hwnd = createDialogWindow(hInst, parent, L"TermXSessionDlg", smProc,
                                   L"会话管理器", 620, 440, &s);
    HWND list = makeControl(hInst, hwnd, L"ListBox", L"", 12, 12, 596, 330,
                            LBS_NOTIFY | LBS_HASSTRINGS | WS_BORDER | WS_VSCROLL, SM_LIST);
    for (const auto& p : sessions) {
        std::string line = p.name + "  [" + protocolName(p.protocol) + "]  " +
                           (p.host.empty() ? p.comPort : p.host + ":" + std::to_string(p.port));
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(utf8ToWide(line).c_str()));
    }
    if (selectedIndex >= 0 && selectedIndex < static_cast<int>(sessions.size()))
        SendMessageW(list, LB_SETCURSEL, selectedIndex, 0);
    else if (!sessions.empty())
        SendMessageW(list, LB_SETCURSEL, 0, 0);
    s.selected = selectedIndex;

    struct Btn { const wchar_t* text; int id; int x; };
    const Btn buttons[] = {{L"连接", SM_CONNECT, 12}, {L"新建", SM_NEW, 96},
                           {L"编辑", SM_EDIT, 180}, {L"删除", SM_DELETE, 264},
                           {L"导入", SM_IMPORT, 348}, {L"导出", SM_EXPORT, 432},
                           {L"关闭", SM_CLOSE, 516}};
    for (const auto& b : buttons)
        makeControl(hInst, hwnd, L"Button", b.text, b.x, 356, 78, 28, 0, b.id);

    runModal(hwnd, parent);
    selectedIndex = s.selected;
    err = s.err;
    return s.action;
}

// ------------------------------------------------------------ Script manager

enum ScriptField { SFLD_LIST = 300, SFLD_IMPORT, SFLD_DELETE, SFLD_RUN, SFLD_CLOSE };

struct ScriptState : DlgBase {
    std::vector<ScriptProfile>* scripts = nullptr;
    int selected = -1;
    ScriptAction action = ScriptAction::Close;
};

LRESULT CALLBACK scriptProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ScriptState* st = reinterpret_cast<ScriptState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);
    LRESULT themed = 0;
    if (dialogColors(hwnd, msg, wParam, lParam, themed)) return themed;
    if (msg == WM_DRAWITEM) { drawDialogButton(reinterpret_cast<DRAWITEMSTRUCT*>(lParam)); return 0; }
    if (msg == WM_COMMAND) {
        const int id = LOWORD(wParam);
        const int code = HIWORD(wParam);
        if (id == SFLD_LIST && code == LBN_SELCHANGE) {
            st->selected = static_cast<int>(SendMessageW(GetDlgItem(hwnd, SFLD_LIST), LB_GETCURSEL, 0, 0));
            return 0;
        }
        if (id == SFLD_LIST && code == LBN_DBLCLK) {
            st->selected = static_cast<int>(SendMessageW(GetDlgItem(hwnd, SFLD_LIST), LB_GETCURSEL, 0, 0));
            st->action = ScriptAction::Run;
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == SFLD_IMPORT) { st->action = ScriptAction::Import; DestroyWindow(hwnd); return 0; }
        if (id == SFLD_DELETE) { st->action = ScriptAction::Delete; DestroyWindow(hwnd); return 0; }
        if (id == SFLD_RUN) { st->action = ScriptAction::Run; DestroyWindow(hwnd); return 0; }
        if (id == SFLD_CLOSE) { st->action = ScriptAction::Close; DestroyWindow(hwnd); return 0; }
    }
    if (msg == WM_CLOSE) { st->action = ScriptAction::Close; DestroyWindow(hwnd); return 0; }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

namespace {
ScriptAction showScriptDialog(HINSTANCE hInst, HWND parent,
                              std::vector<ScriptProfile>& scripts,
                              int& selectedIndex, std::string& err, bool picker) {
    ScriptState st;
    st.hInst = hInst; st.parent = parent; st.scripts = &scripts;
    HWND hwnd = createDialogWindow(hInst, parent, L"TermXScriptDlg", scriptProc,
                                   picker ? L"选择脚本" : L"脚本管理器", 620, 440, &st);
    HWND list = makeControl(hInst, hwnd, L"ListBox", L"", 12, 12, 596, 330,
                            LBS_NOTIFY | LBS_HASSTRINGS | WS_BORDER | WS_VSCROLL, SFLD_LIST);
    for (const auto& sp : scripts) {
        const std::string line = sp.name + "  [" +
                                 scriptFormatName(detectScriptFormat(sp.path)) + "]  " +
                                 sp.path;
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(utf8ToWide(line).c_str()));
    }
    if (selectedIndex >= 0 && selectedIndex < static_cast<int>(scripts.size()))
        SendMessageW(list, LB_SETCURSEL, selectedIndex, 0);
    else if (!scripts.empty())
        SendMessageW(list, LB_SETCURSEL, 0, 0);
    st.selected = selectedIndex;

    struct Btn { const wchar_t* text; int id; int x; };
    const Btn managerButtons[] = {{L"导入脚本", SFLD_IMPORT, 12}, {L"删除", SFLD_DELETE, 108},
                                  {L"运行", SFLD_RUN, 204}, {L"关闭", SFLD_CLOSE, 516}};
    const Btn pickerButtons[] = {{L"运行", SFLD_RUN, 260}, {L"取消", SFLD_CLOSE, 448}};
    const Btn* buttons = picker ? pickerButtons : managerButtons;
    const size_t count = picker ? 2 : 4;
    for (size_t i = 0; i < count; ++i) {
        const Btn& b = buttons[i];
        makeControl(hInst, hwnd, L"Button", b.text, b.x, 356, 88, 28, 0, b.id);
    }

    runModal(hwnd, parent);
    selectedIndex = st.selected;
    err.clear();
    return st.action;
}
} // namespace

ScriptAction showScriptManager(HINSTANCE hInst, HWND parent,
                               std::vector<ScriptProfile>& scripts,
                               int& selectedIndex, std::string& err) {
    return showScriptDialog(hInst, parent, scripts, selectedIndex, err, false);
}

ScriptAction showScriptPicker(HINSTANCE hInst, HWND parent,
                              std::vector<ScriptProfile>& scripts,
                              int& selectedIndex, std::string& err) {
    return showScriptDialog(hInst, parent, scripts, selectedIndex, err, true);
}

bool showFindDialog(HINSTANCE hInst, HWND parent, std::wstring& query, bool& forward) {
    FindState s;
    s.hInst = hInst; s.parent = parent;
    HWND hwnd = createDialogWindow(hInst, parent, L"TermXFindDlg", findProc,
                                   L"查找终端内容", 420, 128, &s);
    addLabel(hInst, hwnd, 12, 18, 50, L"查找:");
    HWND edit = makeControl(hInst, hwnd, L"Edit", L"", 62, 14, 340, 24, 0, FD_EDIT);
    SetWindowTextW(edit, query.c_str());
    makeControl(hInst, hwnd, L"Button", L"下一个", 62, 50, 100, 26, BS_DEFPUSHBUTTON, FD_NEXT);
    makeControl(hInst, hwnd, L"Button", L"上一个", 172, 50, 100, 26, 0, FD_PREV);
    makeControl(hInst, hwnd, L"Button", L"关闭", 302, 50, 100, 26, 0, FD_CLOSE);
    runModal(hwnd, parent);
    if (!s.query.empty()) { query = s.query; forward = s.forward; }
    return !s.query.empty();
}

// -------------------------------------------------------------- Credentials

enum CredField { CD_USER = 400, CD_PASS, CD_SAVE, CD_OK, CD_CANCEL };

struct CredState : DlgBase {
    std::wstring username;
    std::wstring password;
    bool savePassword = false;
    bool result = false;
};

LRESULT CALLBACK credProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    CredState* s = reinterpret_cast<CredState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
    LRESULT themed = 0;
    if (dialogColors(hwnd, msg, wParam, lParam, themed)) return themed;
    if (msg == WM_DRAWITEM) { drawDialogButton(reinterpret_cast<DRAWITEMSTRUCT*>(lParam)); return 0; }
    if (msg == WM_COMMAND) {
        int id = LOWORD(wParam);
        if (id == CD_OK || id == CD_CANCEL) {
            if (id == CD_OK) {
                auto fieldText = [&](int field) {
                    HWND h = GetDlgItem(hwnd, field);
                    int n = GetWindowTextLengthW(h);
                    std::wstring value(static_cast<size_t>(n > 0 ? n : 0), L'\0');
                    if (n > 0) GetWindowTextW(h, value.data(), n + 1);
                    return value;
                };
                s->username = fieldText(CD_USER);
                s->password = fieldText(CD_PASS);
                s->savePassword = IsDlgButtonChecked(hwnd, CD_SAVE) == BST_CHECKED;
                s->result = true;
            }
            DestroyWindow(hwnd);
            return 0;
        }
    }
    if (msg == WM_CLOSE) { DestroyWindow(hwnd); return 0; }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool showCredentialsDialog(HINSTANCE hInst, HWND parent,
                           const std::wstring& prompt,
                           std::wstring& username, std::wstring& password,
                           bool& savePassword) {
    CredState s;
    s.hInst = hInst;
    s.parent = parent;
    s.username = username;
    s.password = password;
    s.savePassword = savePassword;
    HWND hwnd = createDialogWindow(hInst, parent, L"TermXCredDlg", credProc,
                                   L"SSH 登录凭据", 430, 200, &s);

    HWND promptLabel = makeControl(hInst, hwnd, L"Static", L"", 16, 16, 398, 34, 0, 0);
    SetWindowTextW(promptLabel, prompt.c_str());
    addLabel(hInst, hwnd, 16, 58, 62, L"用户名");
    makeControl(hInst, hwnd, L"Edit", L"", 84, 54, 330, 24, ES_AUTOHSCROLL, CD_USER);
    addLabel(hInst, hwnd, 16, 90, 62, L"密码");
    HWND passEdit = makeControl(hInst, hwnd, L"Edit", L"", 84, 86, 330, 24,
                                ES_PASSWORD | ES_AUTOHSCROLL, CD_PASS);
    makeControl(hInst, hwnd, L"Button", L"保存密码（DPAPI 加密）", 84, 119, 220, 22,
                BS_AUTOCHECKBOX, CD_SAVE);
    makeControl(hInst, hwnd, L"Button", L"确定", 244, 153, 80, 28, BS_DEFPUSHBUTTON, CD_OK);
    makeControl(hInst, hwnd, L"Button", L"取消", 334, 153, 80, 28, 0, CD_CANCEL);

    SetWindowTextW(GetDlgItem(hwnd, CD_USER), username.c_str());
    CheckDlgButton(hwnd, CD_SAVE, savePassword ? BST_CHECKED : BST_UNCHECKED);
    SetFocus(username.empty() ? GetDlgItem(hwnd, CD_USER) : passEdit);
    runModal(hwnd, parent);

    if (s.result) {
        username = s.username;
        password = s.password;
        savePassword = s.savePassword;
    }
    return s.result;
}

std::wstring showPalette(HINSTANCE hInst, HWND parent, const std::vector<std::wstring>& commands) {
    PalState s;
    s.hInst = hInst; s.parent = parent; s.all = commands;
    HWND hwnd = createDialogWindow(hInst, parent, L"TermXPaletteDlg", palProc,
                                   L"命令面板", 620, 360, &s);
    makeControl(hInst, hwnd, L"Edit", L"", 10, 10, 596, 26, 0, PAL_EDIT);
    makeControl(hInst, hwnd, L"ListBox", L"", 10, 44, 596, 276,
                LBS_NOTIFY | LBS_HASSTRINGS | WS_BORDER | WS_VSCROLL, PAL_LIST);
    palFilter(&s, hwnd, L"");
    HWND edit = GetDlgItem(hwnd, PAL_EDIT);
    SetFocus(edit);
    runModal(hwnd, parent);
    return s.result;
}

bool showFontDialog(HINSTANCE hInst, HWND parent, std::string& fontName, int& fontSize) {
    CHOOSEFONTW cf{};
    LOGFONTW lf{};
    cf.lStructSize = sizeof(cf);
    cf.hwndOwner = parent;
    cf.Flags = CF_SCREENFONTS | CF_FIXEDPITCHONLY | CF_FORCEFONTEXIST;
    std::wstring nameW = utf8ToWide(fontName);
    wcsncpy(lf.lfFaceName, nameW.c_str(), LF_FACESIZE - 1);
    lf.lfFaceName[LF_FACESIZE - 1] = L'\0';
    lf.lfHeight = -fontSize;
    cf.lpLogFont = &lf;
    if (!ChooseFontW(&cf)) return false;
    fontName = wideToUtf8(lf.lfFaceName);
    fontSize = std::max(10, std::min(32, static_cast<int>(-lf.lfHeight)));
    return true;
}

void showAbout(HINSTANCE hInst, HWND parent) {
    MessageBoxW(parent,
        L"TermX v" TX_VERSION_W L" — 六协议运维终端\n\n"
        L"SSH / Telnet / TCP / Shell / Serial / Tmux\n"
        L"C++17 + Win32 + libssh2\n\n"
        L"增强：多标签广播输入、命令面板、终端查找、会话日志、DPAPI 凭据加密、导入导出。",
        L"关于 TermX", MB_OK | MB_ICONINFORMATION);
}

} // namespace tx
