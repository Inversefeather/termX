#include "ui/Theme.h"

#include <windows.h>
#include <dwmapi.h>

#include <cstring>

namespace tx {

const Theme kThemes[3] = {
    // dark — deep slate with a cyan accent
    {"dark",      0x14171C, 0xD7DEE9,
                  0x1B2028, 0x222934, 0x9AA7B8, 0xF2F6FC, 0x262E3A,
                  0x4CC2FF, 0x21465C,
                  0x10141A, 0xC6D2E2, 0x7B8899,
                  0x2D4A63, 0x4CC2FF, 0x2E3744, 0x242B35,
                  0x1B2028, 0xD7DEE9, 0x11151A, 0xE6EDF6,
                  0x2A3240, 0x354054, 0xD7DEE9, true},
    // light — clean office style
    {"light",     0xFBFCFE, 0x1F2937,
                  0xECEFF4, 0xFFFFFF, 0x667085, 0x111827, 0xE3E8F0,
                  0x2563EB, 0xE5EEFF,
                  0xF1F4F9, 0x344054, 0x7A869A,
                  0xD1E5FF, 0x2563EB, 0xD5DCE6, 0xE4E9F0,
                  0xF7F9FC, 0x1F2937, 0xFFFFFF, 0x1F2937,
                  0xFFFFFF, 0xEEF3FB, 0x243044, false},
    // solarized — classic solarized dark with a teal accent
    {"solarized", 0x002B36, 0xEEE8D5,
                  0x073642, 0x0B3B48, 0x93A1A1, 0xFDF6E3, 0x10515F,
                  0x2AA198, 0x0E4F52,
                  0x00212B, 0xC4CFD2, 0x7E9498,
                  0x155A63, 0x2AA198, 0x17505C, 0x0E3B45,
                  0x073642, 0xEEE8D5, 0x002B36, 0xFDF6E3,
                  0x0E4B58, 0x135D6B, 0xEEE8D5, true}
};

int currentThemeIndex = 0;

int themeIndex(const char* name) {
    if (!name) return 0;
    for (int i = 0; i < 3; ++i) {
        if (std::strcmp(name, kThemes[i].name) == 0) return i;
    }
    return 0;
}

void applyTitleBarTheme(void* hwnd, const Theme& th) {
    if (!hwnd) return;
    HWND h = static_cast<HWND>(hwnd);
    BOOL dark = th.dark ? TRUE : FALSE;
    // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE (Windows 10 1809+);
    // 19 is the earlier, undocumented value used by 1804.
    if (FAILED(DwmSetWindowAttribute(h, 20, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(h, 19, &dark, sizeof(dark));
    }
    // Let the client area own its background instead of the system brush.
    SetWindowPos(h, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
}

} // namespace tx
