#include "ui/App.h"

#include <windows.h>

#include <cstdint>

namespace {

// PerMonitorV2 is loaded dynamically so the binary still starts on Windows
// versions that predate the API (it simply ignores the call there).
void enablePerMonitorV2() {
    HMODULE user32 = LoadLibraryW(L"user32.dll");
    if (!user32) return;
    using SetContextFn = BOOL(WINAPI*)(void*);
    auto fn = reinterpret_cast<SetContextFn>(
        GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (fn) {
        // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == (HANDLE)-4
        fn(reinterpret_cast<void*>(static_cast<intptr_t>(-4)));
    }
    FreeLibrary(user32);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    enablePerMonitorV2();
    return tx::App::run(hInstance);
}
