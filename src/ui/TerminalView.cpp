#include "TerminalView.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace tx {
namespace {

D2D1_COLOR_F colorF(uint32_t rgb, float alpha = 1.0f) {
    return D2D1::ColorF(static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
                        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
                        static_cast<float>(rgb & 0xFF) / 255.0f, alpha);
}

bool rectsIntersect(const RECT& a, const RECT& b) {
    return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
}

bool isWordChar(wchar_t ch) {
    return (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'z') ||
           (ch >= L'A' && ch <= L'Z') || ch == L'_' || ch >= 0x80;
}

} // namespace

TerminalView::TerminalView() = default;

TerminalView::~TerminalView() { release(); }

void TerminalView::release() {
    for (auto& kv : brushes_) if (kv.second) kv.second->Release();
    brushes_.clear();
    if (normal_) { normal_->Release(); normal_ = nullptr; }
    if (bold_) { bold_->Release(); bold_ = nullptr; }
    if (italic_) { italic_->Release(); italic_ = nullptr; }
    if (target_) { target_->Release(); target_ = nullptr; }
    if (memBmp_) { DeleteObject(memBmp_); memBmp_ = nullptr; }
    if (memDc_) { DeleteDC(memDc_); memDc_ = nullptr; }
    if (brush_) { brush_->Release(); brush_ = nullptr; }
    if (dwrite_) { dwrite_->Release(); dwrite_ = nullptr; }
    if (factory_) { factory_->Release(); factory_ = nullptr; }
    width_ = height_ = 0;
}

bool TerminalView::initialize(const Options& options, std::string& err) {
    release();
    opt_ = options;
    D2D1_FACTORY_OPTIONS factoryOpts{};
    const HRESULT hf = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                         __uuidof(ID2D1Factory), &factoryOpts,
                                         reinterpret_cast<void**>(&factory_));
    if (FAILED(hf) || !factory_) {
        err = "D2D1CreateFactory failed";
        release();
        return false;
    }
    const HRESULT hw = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                                           __uuidof(IDWriteFactory),
                                           reinterpret_cast<IUnknown**>(&dwrite_));
    if (FAILED(hw) || !dwrite_) {
        err = "DWriteCreateFactory failed";
        release();
        return false;
    }
    if (!createTextFormats()) {
        err = "cannot create DirectWrite text formats";
        release();
        return false;
    }
    D2D1_RENDER_TARGET_PROPERTIES props{};
    props.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_IGNORE;
    props.dpiX = 96.0f;
    props.dpiY = 96.0f;
    if (FAILED(factory_->CreateDCRenderTarget(&props, &target_)) || !target_) {
        err = "CreateDCRenderTarget failed";
        release();
        return false;
    }
    return true;
}

bool TerminalView::createTextFormats() {
    auto make = [&](DWRITE_FONT_WEIGHT weight, DWRITE_FONT_STYLE style,
                    IDWriteTextFormat** out) -> bool {
        const HRESULT hr = dwrite_->CreateTextFormat(
            opt_.fontFamily.c_str(), nullptr, weight, style,
            DWRITE_FONT_STRETCH_NORMAL, opt_.fontSize, L"en-US", out);
        if (FAILED(hr) || !*out) return false;
        (*out)->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        (*out)->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM,
                               static_cast<float>(opt_.cellH),
                               static_cast<float>(opt_.cellH) * 0.8f);
        return true;
    };
    return make(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, &normal_) &&
           make(DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, &bold_) &&
           make(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_ITALIC, &italic_);
}

void TerminalView::setOptions(const Options& options) {
    const bool fontChanged = options.fontFamily != opt_.fontFamily ||
                             options.fontSize != opt_.fontSize ||
                             options.cellH != opt_.cellH;
    opt_ = options;
    if (fontChanged && dwrite_) {
        if (normal_) { normal_->Release(); normal_ = nullptr; }
        if (bold_) { bold_->Release(); bold_ = nullptr; }
        if (italic_) { italic_->Release(); italic_ = nullptr; }
        createTextFormats();
    }
}

bool TerminalView::ensureTarget(int width, int height, std::string& err) {
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    if (target_ && memDc_ && width == width_ && height == height_) return true;
    if (memBmp_) { DeleteObject(memBmp_); memBmp_ = nullptr; }
    if (memDc_) { DeleteDC(memDc_); memDc_ = nullptr; }

    // Offscreen DIB section: Direct2D paints into this DC and WM_PAINT only
    // BitBlt's the dirty rows out of it.
    memDc_ = CreateCompatibleDC(nullptr);
    if (!memDc_) { err = "CreateCompatibleDC failed"; return false; }
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -height;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    memBmp_ = CreateDIBSection(memDc_, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!memBmp_) { err = "CreateDIBSection failed"; return false; }
    SelectObject(memDc_, memBmp_);
    RECT r{0, 0, width, height};
    if (FAILED(target_->BindDC(memDc_, &r))) {
        err = "BindDC failed";
        return false;
    }
    width_ = width;
    height_ = height;
    return true;
}

TerminalView::Palette TerminalView::paletteFor(Theme theme) {
    Palette p;
    if (theme == Theme::Light) {
        p.bg = 0xFAFAFA; p.fg = 0x1E1E1E; p.cursor = 0x333333; p.selection = 0xC9D6EB;
        const uint32_t a[16] = {0x000000,0xCD0000,0x00A800,0xA85400,0x0000CD,0xA800A8,
                                0x008686,0xD4D4D4,0x545454,0xFF5555,0x00D200,0xFFFF00,
                                0x5555FF,0xFF55FF,0x00D2D2,0xFFFFFF};
        std::copy(a, a + 16, p.ansi);
    } else if (theme == Theme::Solarized) {
        p.bg = 0x002B36; p.fg = 0x93A1A1; p.cursor = 0x93A1A1; p.selection = 0x073642;
        const uint32_t a[16] = {0x073642,0xDC322F,0x859900,0xB58900,0x268BD2,0xD33682,
                                0x2AA198,0xEEE8D5,0x002B36,0xCB4B16,0x586E75,0x657B83,
                                0x839496,0x6C71C4,0x93A1A1,0xFDF6E3};
        std::copy(a, a + 16, p.ansi);
    } else {
        p.bg = 0x1E1E1E; p.fg = 0xD4D4D4; p.cursor = 0xE0E0E0; p.selection = 0x264F78;
        const uint32_t a[16] = {0x000000,0xCD0000,0x00CD00,0xCDCD00,0x0000CD,0xCD00CD,
                                0x00CDCD,0xE5E5E5,0x4D4D4D,0xFF0000,0x00FF00,0xFFFF00,
                                0x0000FF,0xFF00FF,0x00FFFF,0xFFFFFF};
        std::copy(a, a + 16, p.ansi);
    }
    return p;
}

const TerminalView::Palette& TerminalView::palette() const {
    static const Palette p = paletteFor(opt_.theme);
    // Palette depends on the theme; callers use paletteFor directly.
    (void)p;
    return p;
}

ID2D1SolidColorBrush* TerminalView::brush(uint32_t rgb, float alpha) {
    const uint64_t key = (static_cast<uint64_t>(rgb) << 8) |
                         static_cast<uint64_t>(static_cast<unsigned>(alpha * 255.0f));
    auto it = brushes_.find(key);
    if (it != brushes_.end()) return it->second;
    ID2D1SolidColorBrush* b = nullptr;
    if (FAILED(target_->CreateSolidColorBrush(colorF(rgb, alpha), &b)) || !b) return nullptr;
    brushes_[key] = b;
    return b;
}

uint32_t TerminalView::color256(int index, const Palette& p) {
    if (index < 0) return p.fg;
    if (index < 16) return p.ansi[index];
    if (index < 232) {
        static const int levels[6] = {0, 95, 135, 175, 215, 255};
        const int v = index - 16;
        const int r = levels[v / 36];
        const int g = levels[(v % 36) / 6];
        const int b = levels[v % 6];
        return (static_cast<uint32_t>(r) << 16) |
               (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
    }
    const int g = 8 + 10 * std::min(23, index - 232);
    return (static_cast<uint32_t>(g) << 16) |
           (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(g);
}

bool TerminalView::render(HDC target, const RECT& rect, const Terminal& term,
                          const RECT* clip) {
    if (!target || !factory_ || !dwrite_ || !normal_) return false;
    const int w = rect.right - rect.left;
    const int h = rect.bottom - rect.top;
    std::string err;
    if (!ensureTarget(w, h, err)) return false;

    RECT draw = clip ? *clip : rect;
    draw.left = std::max(draw.left, rect.left);
    draw.top = std::max(draw.top, rect.top);
    draw.right = std::min(draw.right, rect.right);
    draw.bottom = std::min(draw.bottom, rect.bottom);
    if (!rectsIntersect(draw, rect)) return true;
    const int dx = draw.left - rect.left;
    const int dy = draw.top - rect.top;
    const int dw = draw.right - draw.left;
    const int dh = draw.bottom - draw.top;

    const Palette p = paletteFor(opt_.theme);
    target_->BeginDraw();
    ID2D1SolidColorBrush* bgBrush = brush(p.bg);
    if (!clip) target_->Clear(colorF(p.bg));
    else if (bgBrush)
        target_->FillRectangle(D2D1::RectF(static_cast<float>(dx), static_cast<float>(dy),
                                           static_cast<float>(dx + dw),
                                           static_cast<float>(dy + dh)), bgBrush);

    const int cols = term.cols();
    const int rows = term.rows();
    const bool hasSel = term.hasSelection();
    const Terminal::Pos sa = hasSel ? term.selectionStart() : Terminal::Pos{};
    const Terminal::Pos sb = hasSel ? term.selectionEnd() : Terminal::Pos{};
    const Terminal::Pos selA = (sa.y < sb.y || (sa.y == sb.y && sa.x <= sb.x)) ? sa : sb;
    const Terminal::Pos selB = (sa.y < sb.y || (sa.y == sb.y && sa.x <= sb.x)) ? sb : sa;

    auto selected = [&](int x, int y) {
        if (!hasSel) return false;
        if (y < selA.y || y > selB.y) return false;
        if (y == selA.y && x < selA.x) return false;
        if (y == selB.y && x > selB.x) return false;
        return true;
    };

    for (int row = 0; row < rows; ++row) {
        const int ry = row * opt_.cellH;
        if (ry + opt_.cellH <= dy || ry >= dy + dh) continue;
        // Snapshot: never hold references into the live emulator buffer.
        const std::vector<Terminal::Cell> cells = term.line(row);

        int x = 0;
        while (x < cols) {
            const Terminal::Cell first = cells[static_cast<size_t>(x)];
            if (first.ch == 0xFFFF) { ++x; continue; } // wide-char continuation
            const bool firstSel = selected(x, row);
            uint32_t fg = first.fg == Terminal::kDefaultFg ? p.fg : first.fg;
            uint32_t bg = first.bg == Terminal::kDefaultBg ? p.bg : first.bg;
            const bool reverse = (first.attr & Terminal::AttrReverse) != 0;
            if (reverse) std::swap(fg, bg);
            if (firstSel) bg = p.selection;
            const bool hidden = (first.attr & Terminal::AttrHidden) != 0;
            const bool blink = (first.attr & Terminal::AttrBlink) != 0 && !blinkOn_;
            const bool faint = (first.attr & Terminal::AttrFaint) != 0;
            const bool bold = (first.attr & Terminal::AttrBold) != 0;
            const bool italic = (first.attr & Terminal::AttrItalic) != 0;
            const uint32_t link = first.linkId;
            const uint16_t decor = static_cast<uint16_t>(first.attr &
                (Terminal::AttrUnderline | Terminal::AttrStrike));

            std::wstring run;
            int runStart = x;
            while (x < cols) {
                const Terminal::Cell c = cells[static_cast<size_t>(x)];
                if (c.ch == 0xFFFF) { ++x; continue; }
                uint32_t cfg = c.fg == Terminal::kDefaultFg ? p.fg : c.fg;
                uint32_t cbg = c.bg == Terminal::kDefaultBg ? p.bg : c.bg;
                if (c.attr & Terminal::AttrReverse) std::swap(cfg, cbg);
                if (selected(x, row)) cbg = p.selection;
                if (cfg != fg || cbg != bg || ((c.attr & Terminal::AttrBold) != 0) != bold ||
                    ((c.attr & Terminal::AttrItalic) != 0) != italic ||
                    ((c.attr & Terminal::AttrHidden) != 0) != hidden ||
                    ((c.attr & Terminal::AttrBlink) != 0) != blink || c.linkId != link ||
                    (c.attr & (Terminal::AttrUnderline | Terminal::AttrStrike)) != decor) break;
                run.push_back(static_cast<wchar_t>(c.ch));
                ++x;
            }
            const int runW = (x - runStart) * opt_.cellW;
            const float rx = static_cast<float>(runStart * opt_.cellW);
            const float fy = static_cast<float>(ry);

            if (ID2D1SolidColorBrush* b = brush(bg))
                target_->FillRectangle(D2D1::RectF(rx, fy, rx + runW, fy + opt_.cellH), b);

            if (!hidden && !blink && !run.empty()) {
                IDWriteTextFormat* fmt = italic ? italic_ : (bold ? bold_ : normal_);
                IDWriteTextLayout* layout = nullptr;
                if (SUCCEEDED(dwrite_->CreateTextLayout(
                        run.data(), static_cast<UINT32>(run.size()), fmt,
                        static_cast<float>(std::max(1, runW)),
                        static_cast<float>(opt_.cellH * 2), &layout)) && layout) {
                    if (ID2D1SolidColorBrush* fb = brush(fg, faint ? 0.6f : 1.0f))
                        target_->DrawTextLayout(D2D1::Point2F(rx, fy), layout, fb,
                                                D2D1_DRAW_TEXT_OPTIONS_NONE);
                    layout->Release();
                }
                if ((decor & Terminal::AttrUnderline) || link != 0) {
                    if (ID2D1SolidColorBrush* fb = brush(fg))
                        target_->FillRectangle(D2D1::RectF(rx, fy + opt_.cellH - 1,
                                                           rx + runW, fy + opt_.cellH), fb);
                }
                if (decor & Terminal::AttrStrike) {
                    if (ID2D1SolidColorBrush* fb = brush(fg))
                        target_->FillRectangle(D2D1::RectF(rx, fy + opt_.cellH / 2,
                                                           rx + runW, fy + opt_.cellH / 2 + 1), fb);
                }
            }
        }
    }

    if (opt_.showCursor && term.cursorVisible() && term.scrollOffset() == 0 &&
        term.cursorX() >= 0 && term.cursorX() < cols &&
        term.cursorY() >= 0 && term.cursorY() < rows) {
        const int cx = term.cursorX() * opt_.cellW;
        const int cy = term.cursorY() * opt_.cellH;
        if (cy + opt_.cellH > dy && cy < dy + dh) {
            const std::vector<Terminal::Cell> line = term.line(term.cursorY());
            const wchar_t ch = static_cast<size_t>(term.cursorX()) < line.size()
                ? line[static_cast<size_t>(term.cursorX())].ch : L' ';
            if (ID2D1SolidColorBrush* cb = brush(p.cursor)) {
                if (opt_.cursorShape == CursorShape::Block)
                    target_->FillRectangle(D2D1::RectF(static_cast<float>(cx), static_cast<float>(cy),
                        static_cast<float>(cx + opt_.cellW), static_cast<float>(cy + opt_.cellH)), cb);
                else if (opt_.cursorShape == CursorShape::Underline)
                    target_->FillRectangle(D2D1::RectF(static_cast<float>(cx),
                        static_cast<float>(cy + opt_.cellH - 2),
                        static_cast<float>(cx + opt_.cellW), static_cast<float>(cy + opt_.cellH)), cb);
                else
                    target_->FillRectangle(D2D1::RectF(static_cast<float>(cx), static_cast<float>(cy),
                        static_cast<float>(cx + 2), static_cast<float>(cy + opt_.cellH)), cb);
            }
            if (opt_.cursorShape == CursorShape::Block && ch != 0xFFFF && ch != 0) {
                IDWriteTextLayout* layout = nullptr;
                std::wstring one(1, ch);
                if (SUCCEEDED(dwrite_->CreateTextLayout(one.data(), 1, normal_,
                        static_cast<float>(opt_.cellW), static_cast<float>(opt_.cellH * 2),
                        &layout)) && layout) {
                    if (ID2D1SolidColorBrush* fb = brush(p.bg))
                        target_->DrawTextLayout(D2D1::Point2F(static_cast<float>(cx),
                            static_cast<float>(cy)), layout, fb, D2D1_DRAW_TEXT_OPTIONS_NONE);
                    layout->Release();
                }
            }
        }
    }

    const HRESULT hr = target_->EndDraw();
    if (FAILED(hr)) return false;

    ::BitBlt(target, draw.left, draw.top, dw, dh, memDc_, dx, dy, SRCCOPY);
    return true;
}

Terminal::Pos TerminalView::hitTest(const RECT& area, int x, int y) const {
    Terminal::Pos p;
    p.x = std::clamp(static_cast<int>((x - area.left) / std::max(1, opt_.cellW)), 0, 10000);
    p.y = std::clamp(static_cast<int>((y - area.top) / std::max(1, opt_.cellH)), 0, 10000);
    return p;
}

void TerminalView::selectWord(Terminal& term, const Terminal::Pos& pos) {
    const std::vector<Terminal::Cell> cells = term.line(pos.y);
    const auto at = [&](int x) -> wchar_t {
        return (x >= 0 && static_cast<size_t>(x) < cells.size()) ? cells[static_cast<size_t>(x)].ch : L' ';
    };
    int a = pos.x;
    int b = pos.x;
    while (a > 0 && isWordChar(at(a - 1))) --a;
    while (b + 1 < term.cols() && isWordChar(at(b + 1))) ++b;
    term.setSelection(Terminal::Pos{a, pos.y}, Terminal::Pos{b, pos.y});
}

void TerminalView::selectLine(Terminal& term, const Terminal::Pos& pos) {
    term.setSelection(Terminal::Pos{0, pos.y}, Terminal::Pos{term.cols() - 1, pos.y});
}

bool TerminalView::extendSelection(Terminal& term, int vk, bool shift) {
    if (!shift) return false;
    Terminal::Pos a = term.selectionStart();
    Terminal::Pos b = term.selectionEnd();
    if (b.y < a.y || (b.y == a.y && b.x < a.x)) std::swap(a, b);
    switch (vk) {
        case VK_LEFT:  if (b.x > 0) --b.x; break;
        case VK_RIGHT: if (b.x < term.cols() - 1) ++b.x; break;
        case VK_UP:    if (b.y > 0) --b.y; break;
        case VK_DOWN:  if (b.y < term.rows() - 1) ++b.y; break;
        case VK_HOME:  b.x = 0; break;
        case VK_END:   b.x = term.cols() - 1; break;
        default: return false;
    }
    term.setSelection(a, b);
    return true;
}

std::wstring TerminalView::hoveredLink(const Terminal& term, const RECT& area,
                                       int x, int y) const {
    if (x < area.left || x >= area.right || y < area.top || y >= area.bottom)
        return std::wstring();
    const Terminal::Pos p = hitTest(area, x, y);
    if (p.y >= term.rows() || p.x >= term.cols()) return std::wstring();
    return term.cellLink(p.x, p.y);
}

} // namespace tx
