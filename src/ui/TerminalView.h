#pragma once

// DirectWrite / Direct2D terminal renderer. The class owns its D2D resources,
// paints into a GDI-compatible offscreen bitmap and exposes a plain BitBlt to
// the Win32 paint path, so WM_PAINT never creates DirectX resources.
//
// It is deliberately independent of App.cpp: the emulator supplies cell
// snapshots and the view only draws them.

#include <d2d1.h>
#include <dwrite.h>
#include <windows.h>

#include <string>
#include <unordered_map>
#include <vector>

#include "core/Terminal.h"

namespace tx {

class TerminalView {
public:
    enum class Theme { Dark, Light, Solarized };
    enum class CursorShape { Block, Underline, Bar };

    struct Options {
        Theme theme = Theme::Dark;
        int cellW = 9;
        int cellH = 18;
        float fontSize = 16.0f;
        std::wstring fontFamily = L"Cascadia Mono";
        bool showCursor = true;
        CursorShape cursorShape = CursorShape::Block;
    };

    TerminalView();
    ~TerminalView();

    TerminalView(const TerminalView&) = delete;
    TerminalView& operator=(const TerminalView&) = delete;

    bool initialize(const Options& options, std::string& err);
    void setOptions(const Options& options);
    const Options& options() const { return opt_; }
    bool resize(int width, int height, std::string& err);

    // 500ms blink is driven by the caller's WM_TIMER.
    void toggleBlink() { blinkOn_ = !blinkOn_; }
    bool blinkOn() const { return blinkOn_; }

    // rect is the full terminal surface; clip, when non-null, limits both
    // painting and the final BitBlt to the dirty rows.
    bool render(HDC target, const RECT& rect, const Terminal& term,
                const RECT* clip = nullptr);

    // Input helpers shared with the Win32 window procedure.
    Terminal::Pos hitTest(const RECT& area, int x, int y) const;
    void selectWord(Terminal& term, const Terminal::Pos& pos);
    void selectLine(Terminal& term, const Terminal::Pos& pos);
    bool extendSelection(Terminal& term, int vk, bool shift);
    std::wstring hoveredLink(const Terminal& term, const RECT& area, int x, int y) const;

private:
    struct Palette {
        uint32_t bg = 0, fg = 0, cursor = 0, selection = 0;
        uint32_t ansi[16] = {};
    };

    void release();
    static Palette paletteFor(Theme theme);
    bool createTextFormats();
    bool ensureTarget(int width, int height, std::string& err);
    ID2D1SolidColorBrush* brush(uint32_t rgb, float alpha = 1.0f);
    const Palette& palette() const;
    static uint32_t color256(int index, const Palette& p);

    ID2D1Factory* factory_ = nullptr;
    IDWriteFactory* dwrite_ = nullptr;
    ID2D1DCRenderTarget* target_ = nullptr;  // D2D drawing into our offscreen DC
    HDC memDc_ = nullptr;
    HBITMAP memBmp_ = nullptr;
    ID2D1SolidColorBrush* brush_ = nullptr;
    IDWriteTextFormat* normal_ = nullptr;
    IDWriteTextFormat* bold_ = nullptr;
    IDWriteTextFormat* italic_ = nullptr;
    std::unordered_map<uint64_t, ID2D1SolidColorBrush*> brushes_;
    Options opt_;
    int width_ = 0;
    int height_ = 0;
    bool blinkOn_ = true;
};

} // namespace tx
