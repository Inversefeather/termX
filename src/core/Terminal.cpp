#include "Terminal.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace tx {
namespace {

// Noncharacter, used as the second cell of a double-width glyph so that
// selectedText()/lineText() can skip it when rebuilding text.
const wchar_t kWidePlaceholder = static_cast<wchar_t>(0xFFFF);

const uint32_t kDefaultFg = Terminal::kDefaultFg;
const uint32_t kDefaultBg = Terminal::kDefaultBg;

int clampInt(int v, int lo, int hi) {
    if (lo > hi) return lo;
    return v < lo ? lo : (v > hi ? hi : v);
}

} // namespace

Terminal::Terminal(int cols, int rows, int maxScrollback)
    : cols_(cols > 0 ? cols : 80),
      rows_(rows > 0 ? rows : 24),
      maxScrollback_(maxScrollback >= 0 ? maxScrollback : 0) {
    reset();
}

// ---------------------------------------------------------------------------
// Geometry / accessors
// ---------------------------------------------------------------------------

int Terminal::cols() const { return cols_; }
int Terminal::rows() const { return rows_; }
int Terminal::cursorX() const { return curX_; }
int Terminal::cursorY() const { return curY_; }
bool Terminal::cursorVisible() const { return cursorVisible_; }
bool Terminal::inAlternateScreen() const { return alternateActive_; }
bool Terminal::hasSelection() const { return hasSelection_; }
std::wstring Terminal::title() const { return title_; }
int Terminal::scrollOffset() const { return scrollOffset_; }

int Terminal::maxScrollOffset() const {
    // The primary screen's scrollback is preserved (never cleared) when the
    // alternate screen is active.
    return static_cast<int>(history_.size());
}

void Terminal::scrollBy(int delta) {
    if (alternateActive_) return;
    scrollOffset_ = clampInt(scrollOffset_ + delta, 0, maxScrollOffset());
}

void Terminal::scrollToBottom() {
    scrollOffset_ = 0;
}

std::vector<std::vector<Terminal::Cell> >& Terminal::active() {
    return alternateActive_ ? alternate_ : primary_;
}

const std::vector<std::vector<Terminal::Cell> >& Terminal::active() const {
    return alternateActive_ ? alternate_ : primary_;
}

const std::vector<Terminal::Cell>& Terminal::line(int viewRow) const {
    if (viewRow < 0 || viewRow >= rows_) return blankLine_;
    if (alternateActive_) {
        if (viewRow < static_cast<int>(alternate_.size())) return alternate_[viewRow];
        return blankLine_;
    }
    const int h = static_cast<int>(history_.size());
    const int idx = h - scrollOffset_ + viewRow;
    if (idx < 0) return blankLine_;
    if (idx < h) return history_[idx];
    const int screenRow = idx - h;
    if (screenRow >= 0 && screenRow < static_cast<int>(primary_.size()))
        return primary_[screenRow];
    return blankLine_;
}

const Terminal::Cell& Terminal::cell(int col, int viewRow) const {
    static const Cell empty;
    if (col < 0 || col >= cols_) return empty;
    const std::vector<Cell>& l = line(viewRow);
    if (l.empty()) return empty;
    return l[col];
}

std::wstring Terminal::lineText(int viewRow) const {
    std::wstring out;
    const std::vector<Cell>& l = line(viewRow);
    for (size_t i = 0; i < l.size(); ++i) {
        if (l[i].ch != kWidePlaceholder) out.push_back(l[i].ch);
    }
    while (!out.empty() && out.back() == L' ') out.pop_back();
    return out;
}

void Terminal::setSelection(Pos a, Pos b) {
    selA_ = a;
    selB_ = b;
    hasSelection_ = true;
}

void Terminal::clearSelection() {
    hasSelection_ = false;
}

void Terminal::selectAll() {
    selA_ = Pos{0, 0};
    selB_ = Pos{cols_ - 1, rows_ - 1};
    hasSelection_ = true;
}

std::wstring Terminal::selectedText() const {
    if (!hasSelection_) return std::wstring();

    Pos a = selA_;
    Pos b = selB_;
    if (b.y < a.y || (b.y == a.y && b.x < a.x)) std::swap(a, b);

    std::wstring out;
    for (int y = a.y; y <= b.y; ++y) {
        if (y < 0 || y >= rows_) continue;
        const std::vector<Cell>& l = line(y);
        int from = (y == a.y) ? a.x : 0;
        int to = (y == b.y) ? b.x : cols_ - 1;
        from = clampInt(from, 0, cols_ - 1);
        to = clampInt(to, 0, cols_ - 1);
        if (from > to) continue;

        std::wstring row;
        for (int x = from; x <= to; ++x) {
            wchar_t ch = (x < static_cast<int>(l.size())) ? l[x].ch : L' ';
            if (ch == kWidePlaceholder) continue;
            row.push_back(ch);
        }
        while (!row.empty() && row.back() == L' ') row.pop_back();

        out += row;
        if (y != b.y) out += L"\r\n";
    }
    return out;
}

// ---------------------------------------------------------------------------
// Buffer set-up / reset
// ---------------------------------------------------------------------------

std::vector<Terminal::Cell> Terminal::blankRow(int n) {
    return std::vector<Cell>(n > 0 ? static_cast<size_t>(n) : 0u);
}

void Terminal::resetSgr() {
    curFg_ = kDefaultFg;
    curBg_ = kDefaultBg;
    curAttr_ = 0;
}

void Terminal::reset() {
    primary_.assign(static_cast<size_t>(rows_), blankRow(cols_));
    alternate_.assign(static_cast<size_t>(rows_), blankRow(cols_));
    history_.clear();
    alternateActive_ = false;

    curX_ = 0;
    curY_ = 0;
    cursorVisible_ = true;
    marginTop_ = 0;
    marginBottom_ = rows_ - 1;
    autoWrap_ = true;
    originMode_ = false;
    wrapPending_ = false;
    resetSgr();

    scrollOffset_ = 0;
    hasSelection_ = false;
    selA_ = Pos{0, 0};
    selB_ = Pos{0, 0};
    title_.clear();
    blankLine_.assign(static_cast<size_t>(cols_), Cell());

    state_ = ParseState::Ground;
    utfCp_ = 0;
    utfNeed_ = 0;
    utfGot_ = 0;
    utfMin_ = 0;
    csiParams_.clear();
    csiValue_ = 0;
    csiHasValue_ = false;
    csiPrivate_ = false;
    oscBuf_.clear();

    savedCursor_ = SavedState();
    altSaved_ = SavedState();
}

Terminal::SavedState Terminal::capture() const {
    SavedState s;
    s.x = curX_;
    s.y = curY_;
    s.fg = curFg_;
    s.bg = curBg_;
    s.attr = curAttr_;
    s.origin = originMode_;
    s.wrap = autoWrap_;
    s.wrapPending = wrapPending_;
    s.marginTop = marginTop_;
    s.marginBottom = marginBottom_;
    return s;
}

void Terminal::restore(const SavedState& s) {
    curX_ = clampInt(s.x, 0, cols_ - 1);
    curY_ = clampInt(s.y, 0, rows_ - 1);
    curFg_ = s.fg;
    curBg_ = s.bg;
    curAttr_ = s.attr;
    originMode_ = s.origin;
    autoWrap_ = s.wrap;
    wrapPending_ = s.wrapPending;
    marginTop_ = clampInt(s.marginTop, 0, rows_ - 1);
    marginBottom_ = clampInt(s.marginBottom, 0, rows_ - 1);
    if (marginTop_ >= marginBottom_) {
        marginTop_ = 0;
        marginBottom_ = rows_ - 1;
    }
}

void Terminal::ensureCursorBounds() {
    curX_ = clampInt(curX_, 0, cols_ - 1);
    curY_ = clampInt(curY_, 0, rows_ - 1);
    marginTop_ = clampInt(marginTop_, 0, rows_ - 1);
    marginBottom_ = clampInt(marginBottom_, 0, rows_ - 1);
    if (marginTop_ >= marginBottom_) {
        marginTop_ = 0;
        marginBottom_ = rows_ - 1;
    }
}

// ---------------------------------------------------------------------------
// Resize / reflow
// ---------------------------------------------------------------------------

bool Terminal::isBlankRow(const std::vector<Cell>& row) {
    for (size_t i = 0; i < row.size(); ++i) {
        if (row[i].ch != L' ') return false;
    }
    return true;
}

std::vector<std::vector<Terminal::Cell> > Terminal::reflowLines(
    const std::vector<std::vector<Cell> >& src, int newCols) {
    std::vector<std::vector<Cell> > out;
    out.emplace_back();
    for (size_t i = 0; i < src.size(); ++i) {
        for (size_t j = 0; j < src[i].size(); ++j) {
            out.back().push_back(src[i][j]);
            if (static_cast<int>(out.back().size()) == newCols) out.emplace_back();
        }
        if (!out.back().empty()) out.emplace_back();
    }
    while (!out.empty() && out.back().empty()) out.pop_back();
    for (size_t i = 0; i < out.size(); ++i) out[i].resize(static_cast<size_t>(newCols), Cell());
    return out;
}

void Terminal::resize(int newCols, int newRows) {
    if (newCols < 1) newCols = 1;
    if (newRows < 1) newRows = 1;

    std::vector<std::vector<Cell> > logical;
    logical.reserve(history_.size() + primary_.size());
    for (size_t i = 0; i < history_.size(); ++i) logical.push_back(history_[i]);
    for (size_t i = 0; i < primary_.size(); ++i) logical.push_back(primary_[i]);
    // Trailing blank screen rows are not real content and must not turn into
    // phantom scrollback lines after reflow.
    while (!logical.empty() && isBlankRow(logical.back())) logical.pop_back();

    const std::vector<std::vector<Cell> > reflowed = reflowLines(logical, newCols);
    const size_t histCount = reflowed.size() > static_cast<size_t>(newRows)
        ? reflowed.size() - static_cast<size_t>(newRows) : 0;
    const size_t drop = histCount > static_cast<size_t>(maxScrollback_)
        ? histCount - static_cast<size_t>(maxScrollback_) : 0;
    const size_t keepHist = histCount - drop;

    history_.clear();
    for (size_t i = 0; i < keepHist; ++i) history_.push_back(reflowed[drop + i]);

    primary_.clear();
    for (size_t i = histCount; i < reflowed.size(); ++i) primary_.push_back(reflowed[i]);
    while (static_cast<int>(primary_.size()) < newRows) primary_.push_back(blankRow(newCols));
    if (static_cast<int>(primary_.size()) > newRows) primary_.resize(static_cast<size_t>(newRows));

    alternate_.resize(static_cast<size_t>(newRows));
    for (size_t i = 0; i < alternate_.size(); ++i)
        alternate_[i].resize(static_cast<size_t>(newCols), Cell());

    cols_ = newCols;
    rows_ = newRows;
    blankLine_.assign(static_cast<size_t>(cols_), Cell());

    ensureCursorBounds();
    scrollOffset_ = clampInt(scrollOffset_, 0, maxScrollOffset());
    wrapPending_ = false;
    if (hasSelection_) {
        selA_.x = clampInt(selA_.x, 0, cols_ - 1);
        selA_.y = clampInt(selA_.y, 0, rows_ - 1);
        selB_.x = clampInt(selB_.x, 0, cols_ - 1);
        selB_.y = clampInt(selB_.y, 0, rows_ - 1);
    }
}

// ---------------------------------------------------------------------------
// Pen / writing
// ---------------------------------------------------------------------------

Terminal::Cell Terminal::penCell(wchar_t ch) const {
    Cell c;
    c.ch = ch;
    c.fg = curFg_;
    c.bg = curBg_;
    c.attr = curAttr_;
    return c;
}

bool Terminal::isWide(uint32_t cp) {
    return (cp >= 0x1100 && cp <= 0x115F) ||
           (cp >= 0x2329 && cp <= 0x232A) ||
           (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F) ||
           (cp >= 0xAC00 && cp <= 0xD7A3) ||
           (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0xFE10 && cp <= 0xFE19) ||
           (cp >= 0xFE30 && cp <= 0xFE6F) ||
           (cp >= 0xFF00 && cp <= 0xFF60) ||
           (cp >= 0xFFE0 && cp <= 0xFFE6) ||
           (cp >= 0x1F300 && cp <= 0x1F64F) ||
           (cp >= 0x1F900 && cp <= 0x1F9FF) ||
           (cp >= 0x20000 && cp <= 0x3FFFD);
}

void Terminal::prepareForWrite(int width) {
    if (wrapPending_) {
        if (autoWrap_) {
            lineFeed();
            curX_ = 0;
        }
        wrapPending_ = false;
    }
    if (curX_ + width > cols_) {
        if (autoWrap_) {
            lineFeed();
            curX_ = 0;
        } else {
            curX_ = cols_ - 1;
        }
    }
    ensureCursorBounds();
}

void Terminal::advanceCursor(int width) {
    curX_ += width;
    if (curX_ >= cols_) {
        curX_ = cols_ - 1;
        wrapPending_ = autoWrap_;
    } else {
        wrapPending_ = false;
    }
}

void Terminal::writeChar(wchar_t ch, bool wide) {
    const int width = wide ? 2 : 1;
    prepareForWrite(width);
    std::vector<Cell>& row = active()[static_cast<size_t>(curY_)];
    row[static_cast<size_t>(curX_)] = penCell(ch);
    if (wide && curX_ + 1 < cols_)
        row[static_cast<size_t>(curX_ + 1)] = penCell(kWidePlaceholder);
    advanceCursor(width);
}

void Terminal::putCodepoint(uint32_t cp) {
    if (cp == 0 || cp == 0xFFFF) cp = 0xFFFD;
    if (cp <= 0xFFFF) {
        writeChar(static_cast<wchar_t>(cp), isWide(cp));
    } else {
        // UTF-16 surrogate pair on Windows (wchar_t is 16-bit).
        const uint32_t v = cp - 0x10000;
        const wchar_t hi = static_cast<wchar_t>(0xD800 + (v >> 10));
        const wchar_t lo = static_cast<wchar_t>(0xDC00 + (v & 0x3FF));
        prepareForWrite(2);
        std::vector<Cell>& row = active()[static_cast<size_t>(curY_)];
        row[static_cast<size_t>(curX_)] = penCell(hi);
        if (curX_ + 1 < cols_) row[static_cast<size_t>(curX_ + 1)] = penCell(lo);
        advanceCursor(2);
    }
}

void Terminal::emitReplacement() {
    putCodepoint(0xFFFD);
}

// ---------------------------------------------------------------------------
// Scrolling / clearing
// ---------------------------------------------------------------------------

void Terminal::pushHistoryLine(const std::vector<Cell>& row) {
    if (maxScrollback_ <= 0) return;
    history_.push_back(row);
    while (static_cast<int>(history_.size()) > maxScrollback_) history_.pop_front();
}

void Terminal::scrollRegionUp(int n) {
    if (n <= 0) return;
    std::vector<std::vector<Cell> >& buf = active();
    const bool fullScreen = (marginTop_ == 0 && marginBottom_ == rows_ - 1);
    for (int k = 0; k < n; ++k) {
        if (fullScreen && !alternateActive_ && !buf.empty())
            pushHistoryLine(buf[0]);
        for (int y = marginTop_; y < marginBottom_; ++y)
            buf[static_cast<size_t>(y)] = buf[static_cast<size_t>(y + 1)];
        buf[static_cast<size_t>(marginBottom_)] = blankRow(cols_);
    }
}

void Terminal::scrollRegionDown(int n) {
    if (n <= 0) return;
    std::vector<std::vector<Cell> >& buf = active();
    for (int k = 0; k < n; ++k) {
        for (int y = marginBottom_; y > marginTop_; --y)
            buf[static_cast<size_t>(y)] = buf[static_cast<size_t>(y - 1)];
        buf[static_cast<size_t>(marginTop_)] = blankRow(cols_);
    }
}

void Terminal::lineFeed() {
    if (curY_ >= marginBottom_) {
        scrollRegionUp(1);
        curY_ = marginBottom_;
    } else {
        ++curY_;
    }
    wrapPending_ = false;
}

void Terminal::reverseIndex() {
    if (curY_ <= marginTop_) {
        scrollRegionDown(1);
        curY_ = marginTop_;
    } else {
        --curY_;
    }
    wrapPending_ = false;
}

void Terminal::clearRegion(int x1, int y1, int x2, int y2) {
    std::vector<std::vector<Cell> >& buf = active();
    for (int y = y1; y <= y2; ++y) {
        if (y < 0 || y >= rows_) continue;
        for (int x = x1; x <= x2; ++x) {
            if (x < 0 || x >= cols_) continue;
            Cell c;
            c.ch = L' ';
            c.fg = kDefaultFg;
            c.bg = curBg_;
            c.attr = 0;
            buf[static_cast<size_t>(y)][static_cast<size_t>(x)] = c;
        }
    }
}

void Terminal::clearBuffer(std::vector<std::vector<Cell> >& buf) {
    for (size_t y = 0; y < buf.size(); ++y) {
        for (size_t x = 0; x < buf[y].size(); ++x) {
            Cell c;
            c.ch = L' ';
            c.fg = kDefaultFg;
            c.bg = curBg_;
            c.attr = 0;
            buf[y][x] = c;
        }
    }
}

// ---------------------------------------------------------------------------
// Alternate screen
// ---------------------------------------------------------------------------

void Terminal::enterAlternateScreen() {
    if (alternateActive_) return;
    altSaved_ = capture();
    alternate_.assign(static_cast<size_t>(rows_), blankRow(cols_));
    alternateActive_ = true;
    curX_ = 0;
    curY_ = 0;
    wrapPending_ = false;
    scrollOffset_ = 0;
    hasSelection_ = false;
}

void Terminal::leaveAlternateScreen() {
    if (!alternateActive_) return;
    alternateActive_ = false;
    restore(altSaved_);
    scrollOffset_ = 0;
    hasSelection_ = false;
}

// ---------------------------------------------------------------------------
// UTF-8 / OSC decoding
// ---------------------------------------------------------------------------

std::wstring Terminal::decodeUtf8(const std::string& s) {
    std::wstring out;
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        uint32_t cp = 0;
        int need = 1;
        uint32_t mincp = 0;
        bool ok = true;
        if (b < 0x80) {
            cp = b;
        } else if (b >= 0xC2 && b < 0xE0) {
            cp = b & 0x1F; need = 2; mincp = 0x80;
        } else if (b >= 0xE0 && b < 0xF0) {
            cp = b & 0x0F; need = 3; mincp = 0x800;
        } else if (b >= 0xF0 && b < 0xF5) {
            cp = b & 0x07; need = 4; mincp = 0x10000;
        } else {
            cp = 0xFFFD;
        }
        if (need > 1) {
            if (i + static_cast<size_t>(need) > s.size()) {
                out.push_back(static_cast<wchar_t>(0xFFFD));
                break;
            }
            for (int k = 1; k < need; ++k) {
                const unsigned char c = static_cast<unsigned char>(s[i + static_cast<size_t>(k)]);
                if ((c & 0xC0) != 0x80) { ok = false; break; }
                cp = (cp << 6) | (c & 0x3F);
            }
            if (!ok || cp < mincp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
                cp = 0xFFFD;
            i += static_cast<size_t>(need);
        } else {
            ++i;
        }
        if (cp <= 0xFFFF) {
            out.push_back(static_cast<wchar_t>(cp));
        } else {
            cp -= 0x10000;
            out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
        }
    }
    return out;
}

void Terminal::finishOsc() {
    state_ = ParseState::Ground;
    const std::string s = oscBuf_;
    oscBuf_.clear();

    int code = 0;
    std::string text = s;
    const size_t semi = s.find(';');
    if (semi != std::string::npos) {
        code = std::atoi(s.substr(0, semi).c_str());
        text = s.substr(semi + 1);
    }
    if (code == 0 || code == 2) title_ = decodeUtf8(text);
}

void Terminal::groundByte(unsigned char b) {
    if (utfNeed_ > 0) {
        if ((b & 0xC0) != 0x80) {
            emitReplacement();
            utfCp_ = 0;
            utfNeed_ = 0;
            utfGot_ = 0;
            // Re-dispatch this byte as a fresh ground byte.
            groundByte(b);
            return;
        }
        utfCp_ = (utfCp_ << 6) | (b & 0x3F);
        ++utfGot_;
        if (utfGot_ == utfNeed_ - 1) {
            uint32_t cp = utfCp_;
            utfCp_ = 0;
            utfNeed_ = 0;
            utfGot_ = 0;
            if (cp < utfMin_ || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
                cp = 0xFFFD;
            putCodepoint(cp);
        }
        return;
    }

    if (b < 0x80) {
        if (b < 0x20 || b == 0x7F) handleControl(b);
        else putCodepoint(b);
    } else if (b >= 0xC2 && b < 0xE0) {
        utfCp_ = b & 0x1F; utfNeed_ = 2; utfGot_ = 0; utfMin_ = 0x80;
    } else if (b >= 0xE0 && b < 0xF0) {
        utfCp_ = b & 0x0F; utfNeed_ = 3; utfGot_ = 0; utfMin_ = 0x800;
    } else if (b >= 0xF0 && b < 0xF5) {
        utfCp_ = b & 0x07; utfNeed_ = 4; utfGot_ = 0; utfMin_ = 0x10000;
    } else {
        emitReplacement();
    }
}

void Terminal::handleControl(unsigned char b) {
    switch (b) {
        case 0x00: // NUL
            break;
        case 0x07: // BEL
            break;
        case 0x08: // BS
            curX_ = std::max(0, curX_ - 1);
            wrapPending_ = false;
            break;
        case 0x09: { // TAB - next multiple of 8
            int t = (curX_ / 8 + 1) * 8;
            if (t > cols_ - 1) t = cols_ - 1;
            curX_ = t;
            wrapPending_ = false;
            break;
        }
        case 0x0A: // LF
        case 0x0B: // VT
        case 0x0C: // FF
            lineFeed();
            break;
        case 0x0D: // CR
            curX_ = 0;
            wrapPending_ = false;
            break;
        case 0x0E: // SO
        case 0x0F: // SI
        case 0x7F: // DEL
            break;
        case 0x1B: // ESC
            state_ = ParseState::Escape;
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// Color tables / SGR
// ---------------------------------------------------------------------------

uint32_t Terminal::palette16(int idx) {
    static const uint32_t p[16] = {
        0x000000, 0xCD0000, 0x00CD00, 0xCDCD00,
        0x0000CD, 0xCD00CD, 0x00CDCD, 0xE5E5E5,
        0x4D4D4D, 0xFF0000, 0x00FF00, 0xFFFF00,
        0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF
    };
    return p[clampInt(idx, 0, 15)];
}

uint32_t Terminal::palette256(int idx) {
    if (idx < 16) return palette16(idx);
    if (idx < 232) {
        static const int levels[6] = {0, 95, 135, 175, 215, 255};
        const int v = idx - 16;
        const int r = v / 36;
        const int g = (v % 36) / 6;
        const int b = v % 6;
        return (static_cast<uint32_t>(levels[r]) << 16) |
               (static_cast<uint32_t>(levels[g]) << 8) |
               static_cast<uint32_t>(levels[b]);
    }
    const int v = clampInt(idx - 232, 0, 23);
    const int g = 8 + 10 * v;
    return (static_cast<uint32_t>(g) << 16) |
           (static_cast<uint32_t>(g) << 8) |
           static_cast<uint32_t>(g);
}

void Terminal::applySgr(const std::vector<int>& params) {
    if (params.empty()) {
        resetSgr();
        return;
    }
    for (size_t i = 0; i < params.size(); ++i) {
        const int v = params[i] < 0 ? 0 : params[i];
        switch (v) {
            case 0:  resetSgr(); break;
            case 1:  curAttr_ |= AttrBold; break;
            case 3:  curAttr_ |= AttrItalic; break;
            case 4:  curAttr_ |= AttrUnderline; break;
            case 7:  curAttr_ |= AttrReverse; break;
            case 9:  curAttr_ |= AttrStrike; break;
            case 22: curAttr_ &= static_cast<uint8_t>(~AttrBold); break;
            case 23: curAttr_ &= static_cast<uint8_t>(~AttrItalic); break;
            case 24: curAttr_ &= static_cast<uint8_t>(~AttrUnderline); break;
            case 27: curAttr_ &= static_cast<uint8_t>(~AttrReverse); break;
            case 29: curAttr_ &= static_cast<uint8_t>(~AttrStrike); break;
            case 39: curFg_ = kDefaultFg; break;
            case 49: curBg_ = kDefaultBg; break;
            case 38:
            case 48: {
                const bool fg = (v == 38);
                if (i + 1 >= params.size()) break;
                const int mode = params[i + 1] < 0 ? 0 : params[i + 1];
                if (mode == 5) {
                    if (i + 2 < params.size()) {
                        const int idx = params[i + 2] < 0 ? 0 : params[i + 2];
                        if (fg) curFg_ = palette256(idx);
                        else curBg_ = palette256(idx);
                        i += 2;
                    }
                } else if (mode == 2) {
                    if (i + 4 < params.size()) {
                        const int r = clampInt(params[i + 2], 0, 255);
                        const int g = clampInt(params[i + 3], 0, 255);
                        const int b = clampInt(params[i + 4], 0, 255);
                        const uint32_t color = (static_cast<uint32_t>(r) << 16) |
                                               (static_cast<uint32_t>(g) << 8) |
                                               static_cast<uint32_t>(b);
                        if (fg) curFg_ = color;
                        else curBg_ = color;
                        i += 4;
                    }
                }
                break;
            }
            default:
                if (v >= 30 && v <= 37) curFg_ = palette16(v - 30);
                else if (v >= 90 && v <= 97) curFg_ = palette16(v - 90 + 8);
                else if (v >= 40 && v <= 47) curBg_ = palette16(v - 40);
                else if (v >= 100 && v <= 107) curBg_ = palette16(v - 100 + 8);
                break;
        }
    }
}

// ---------------------------------------------------------------------------
// CSI / ESC dispatch
// ---------------------------------------------------------------------------

void Terminal::handleCsi(char final) {
    const auto P = [&](size_t i, int def) -> int {
        if (i >= csiParams_.size()) return def;
        return csiParams_[i] < 0 ? def : csiParams_[i];
    };

    switch (final) {
        case 'A': { // CUU
            const int n = std::max(1, P(0, 1));
            curY_ = std::max(marginTop_, curY_ - n);
            wrapPending_ = false;
            break;
        }
        case 'B': { // CUD
            const int n = std::max(1, P(0, 1));
            curY_ = std::min(marginBottom_, curY_ + n);
            wrapPending_ = false;
            break;
        }
        case 'C': { // CUF
            const int n = std::max(1, P(0, 1));
            curX_ = std::min(cols_ - 1, curX_ + n);
            wrapPending_ = false;
            break;
        }
        case 'D': { // CUB
            const int n = std::max(1, P(0, 1));
            curX_ = std::max(0, curX_ - n);
            wrapPending_ = false;
            break;
        }
        case 'E': { // CNL
            const int n = std::max(1, P(0, 1));
            curY_ = std::min(marginBottom_, curY_ + n);
            curX_ = 0;
            wrapPending_ = false;
            break;
        }
        case 'F': { // CPL
            const int n = std::max(1, P(0, 1));
            curY_ = std::max(marginTop_, curY_ - n);
            curX_ = 0;
            wrapPending_ = false;
            break;
        }
        case 'G': { // CHA
            const int n = std::max(1, P(0, 1));
            curX_ = clampInt(n - 1, 0, cols_ - 1);
            wrapPending_ = false;
            break;
        }
        case 'H': // CUP
        case 'f': { // HVP
            const int r = std::max(1, P(0, 1));
            const int c = std::max(1, P(1, 1));
            int row = clampInt(r - 1, 0, rows_ - 1);
            if (originMode_)
                row = marginTop_ + clampInt(r - 1, 0, marginBottom_ - marginTop_);
            curY_ = row;
            curX_ = clampInt(c - 1, 0, cols_ - 1);
            wrapPending_ = false;
            break;
        }
        case 'J': { // ED
            const int v = P(0, 0);
            if (v == 0) clearRegion(curX_, curY_, cols_ - 1, rows_ - 1);
            else if (v == 1) clearRegion(0, 0, curX_, curY_);
            else if (v == 2) clearBuffer(active());
            else if (v == 3) history_.clear();
            break;
        }
        case 'K': { // EL
            const int v = P(0, 0);
            if (v == 0) clearRegion(curX_, curY_, cols_ - 1, curY_);
            else if (v == 1) clearRegion(0, curY_, curX_, curY_);
            else if (v == 2) clearRegion(0, curY_, cols_ - 1, curY_);
            break;
        }
        case 'L': { // IL
            const int n = std::max(1, P(0, 1));
            if (curY_ < marginTop_ || curY_ > marginBottom_) break;
            std::vector<std::vector<Cell> >& buf = active();
            for (int k = 0; k < n; ++k) {
                for (int y = marginBottom_; y > curY_; --y)
                    buf[static_cast<size_t>(y)] = buf[static_cast<size_t>(y - 1)];
                buf[static_cast<size_t>(curY_)] = blankRow(cols_);
            }
            break;
        }
        case 'M': { // DL
            const int n = std::max(1, P(0, 1));
            if (curY_ < marginTop_ || curY_ > marginBottom_) break;
            std::vector<std::vector<Cell> >& buf = active();
            for (int k = 0; k < n; ++k) {
                for (int y = curY_; y < marginBottom_; ++y)
                    buf[static_cast<size_t>(y)] = buf[static_cast<size_t>(y + 1)];
                buf[static_cast<size_t>(marginBottom_)] = blankRow(cols_);
            }
            break;
        }
        case '@': { // ICH
            const int n = std::max(1, P(0, 1));
            std::vector<Cell>& row = active()[static_cast<size_t>(curY_)];
            const int move = std::min(n, cols_ - curX_);
            for (int x = cols_ - 1; x >= curX_ + move; --x)
                row[static_cast<size_t>(x)] = row[static_cast<size_t>(x - move)];
            for (int x = curX_; x < curX_ + move; ++x) {
                Cell c;
                c.fg = curFg_;
                c.bg = curBg_;
                c.attr = curAttr_;
                row[static_cast<size_t>(x)] = c;
            }
            break;
        }
        case 'P': { // DCH
            const int n = std::max(1, P(0, 1));
            std::vector<Cell>& row = active()[static_cast<size_t>(curY_)];
            const int move = std::min(n, cols_ - curX_);
            for (int x = curX_; x + move < cols_; ++x)
                row[static_cast<size_t>(x)] = row[static_cast<size_t>(x + move)];
            for (int x = cols_ - move; x < cols_; ++x) {
                Cell c;
                c.fg = curFg_;
                c.bg = curBg_;
                c.attr = curAttr_;
                row[static_cast<size_t>(x)] = c;
            }
            break;
        }
        case 'X': { // ECH
            const int n = std::max(1, P(0, 1));
            std::vector<Cell>& row = active()[static_cast<size_t>(curY_)];
            const int end = std::min(cols_, curX_ + n);
            for (int x = curX_; x < end; ++x) {
                Cell c;
                c.fg = curFg_;
                c.bg = curBg_;
                c.attr = curAttr_;
                row[static_cast<size_t>(x)] = c;
            }
            break;
        }
        case 'm': // SGR
            applySgr(csiParams_);
            break;
        case 'S': // SU
            scrollRegionUp(std::max(1, P(0, 1)));
            break;
        case 'T': // SD
            scrollRegionDown(std::max(1, P(0, 1)));
            break;
        case 'r': { // DECSTBM
            const int t = std::max(1, P(0, 1)) - 1;
            const int b = std::max(1, P(1, rows_)) - 1;
            if (t < b && t >= 0 && b < rows_) {
                marginTop_ = t;
                marginBottom_ = b;
            } else {
                marginTop_ = 0;
                marginBottom_ = rows_ - 1;
            }
            curX_ = 0;
            curY_ = originMode_ ? marginTop_ : 0;
            wrapPending_ = false;
            break;
        }
        case 'n': // DSR - no output channel available; consume silently.
            break;
        case 'c': // DA - consume silently.
            break;
        case 'h':
        case 'l': {
            if (!csiPrivate_) break;
            const int mode = P(0, 0);
            const bool set = (final == 'h');
            switch (mode) {
                case 25: cursorVisible_ = set; break;
                case 7:  autoWrap_ = set; break;
                case 6:  originMode_ = set; break;
                case 47:
                case 1047:
                case 1049:
                    if (set) enterAlternateScreen();
                    else leaveAlternateScreen();
                    break;
                default:
                    break;
            }
            break;
        }
        default:
            break;
    }
}

void Terminal::handleEsc(unsigned char ch) {
    switch (ch) {
        case '[':
            state_ = ParseState::Csi;
            csiParams_.clear();
            csiValue_ = 0;
            csiHasValue_ = false;
            csiPrivate_ = false;
            break;
        case ']':
            state_ = ParseState::Osc;
            oscBuf_.clear();
            break;
        case '7': // DECSC
            savedCursor_ = capture();
            state_ = ParseState::Ground;
            break;
        case '8': // DECRC
            restore(savedCursor_);
            state_ = ParseState::Ground;
            break;
        case 'M': // RI
            reverseIndex();
            state_ = ParseState::Ground;
            break;
        case 'D': // IND
            lineFeed();
            state_ = ParseState::Ground;
            break;
        case 'c': // RIS
            reset();
            break;
        case '(': // charset designation - ignore the next byte
        case ')':
        case '*':
        case '+':
            state_ = ParseState::Charset;
            break;
        case '=': // keypad modes
        case '>':
        default:
            state_ = ParseState::Ground;
            break;
    }
}

void Terminal::feed(const char* data, size_t len) {
    if (data == nullptr || len == 0) return;
    if (scrollOffset_ != 0) scrollToBottom();

    for (size_t i = 0; i < len; ++i) {
        const unsigned char b = static_cast<unsigned char>(data[i]);
        switch (state_) {
            case ParseState::Ground:
                groundByte(b);
                break;
            case ParseState::Escape:
                handleEsc(b);
                break;
            case ParseState::Charset:
                state_ = ParseState::Ground;
                break;
            case ParseState::Csi:
                if (b == 0x1B) {
                    state_ = ParseState::Escape;
                } else if (b == '?') {
                    csiPrivate_ = true;
                } else if (b == '>' || b == '<') {
                    // private marker - ignore
                } else if (b == ';' || b == ':') {
                    csiParams_.push_back(csiHasValue_ ? csiValue_ : -1);
                    csiValue_ = 0;
                    csiHasValue_ = false;
                } else if (b >= '0' && b <= '9') {
                    csiValue_ = csiValue_ * 10 + (b - '0');
                    if (csiValue_ > 1000000) csiValue_ = 1000000;
                    csiHasValue_ = true;
                } else if (b >= 0x20 && b <= 0x3F) {
                    // intermediate bytes - ignore
                } else if (b >= 0x40 && b <= 0x7E) {
                    csiParams_.push_back(csiHasValue_ ? csiValue_ : -1);
                    const char final = static_cast<char>(b);
                    handleCsi(final);
                    csiParams_.clear();
                    csiValue_ = 0;
                    csiHasValue_ = false;
                    csiPrivate_ = false;
                    state_ = ParseState::Ground;
                } else {
                    state_ = ParseState::Ground;
                }
                break;
            case ParseState::Osc:
                if (b == 0x07) finishOsc();
                else if (b == 0x1B) state_ = ParseState::OscEsc;
                else oscBuf_.push_back(static_cast<char>(b));
                break;
            case ParseState::OscEsc:
                if (b == '\\') {
                    finishOsc();
                } else {
                    oscBuf_.push_back(static_cast<char>(0x1B));
                    oscBuf_.push_back(static_cast<char>(b));
                    state_ = ParseState::Osc;
                }
                break;
        }
    }
}

} // namespace tx
