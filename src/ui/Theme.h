#pragma once

#include <cstdint>

namespace tx {

// All colors are 0xRRGGBB. The UI layer converts them to COLORREF as needed.
struct Theme {
    const char* name;

    // Terminal surface
    uint32_t bg;
    uint32_t fg;

    // Tab strip
    uint32_t tabBg;
    uint32_t tabActiveBg;
    uint32_t tabText;
    uint32_t tabActiveText;
    uint32_t tabHoverBg;

    // Shared accent
    uint32_t accent;
    uint32_t accentSoft;

    // Status bar
    uint32_t statusBg;
    uint32_t statusText;
    uint32_t statusMuted;

    // Terminal decorations
    uint32_t selection;
    uint32_t cursor;
    uint32_t border;
    uint32_t divider;

    // Dialogs
    uint32_t dialogBg;
    uint32_t dialogText;
    uint32_t inputBg;
    uint32_t inputText;
    uint32_t buttonBg;
    uint32_t buttonHover;
    uint32_t buttonText;

    // Whether native title bars should use Windows dark mode.
    bool dark;
};

// 0 = dark, 1 = light, 2 = solarized dark
extern const Theme kThemes[3];
extern int currentThemeIndex;
int themeIndex(const char* name);

// Best-effort dark title bar for top-level windows (Windows 10 1809+).
void applyTitleBarTheme(void* hwnd, const Theme& th);

} // namespace tx
