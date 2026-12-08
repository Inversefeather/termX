#include "Terminal.h"

#include "UnicodeWidthTable.h"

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

bool isClusterExtension(uint32_t cp) {
    return unicode::isZeroWidth(cp) || unicode::isEmojiModifier(cp) ||
           unicode::isRegionalIndicator(cp);
}

} // namespace

Terminal::Terminal(int cols, int rows, int maxScrollback)
    : cols_(cols > 0 ? cols : 80),
      rows_(rows > 0 ? rows : 24),
      maxScrollback_(maxScrollback >= 0 ? maxScrollback : 0) {
    reset();
}

// ---------------------------------------------------------------------------
// Geometry / accessors (all snapshots)
// ---------------------------------------------------------------------------

int Terminal::cols() const { std::lock_guard<std::recursive_mutex> l(mu_); return cols_; }
int Terminal::rows() const { std::lock_guard<std::recursive_mutex> l(mu_); return rows_; }
int Terminal::cursorX() const { std::lock_guard<std::recursive_mutex> l(mu_); return curX_; }
int Terminal::cursorY() const { std::lock_guard<std::recursive_mutex> l(mu_); return curY_; }
bool Terminal::cursorVisible() const { std::lock_guard<std::recursive_mutex> l(mu_); return cursorVisible_; }
bool Terminal::inAlternateScreen() const { std::lock_guard<std::recursive_mutex> l(mu_); return alternateActive_; }
bool Terminal::hasSelection() const { std::lock_guard<std::recursive_mutex> l(mu_); return hasSelection_; }
std::wstring Terminal::title() const { std::lock_guard<std::recursive_mutex> l(mu_); return title_; }
int Terminal::scrollOffset() const { std::lock_guard<std::recursive_mutex> l(mu_); return scrollOffset_; }
int Terminal::mouseMode() const { std::lock_guard<std::recursive_mutex> l(mu_); return mouseMode_; }
bool Terminal::bracketedPasteMode() const { std::lock_guard<std::recursive_mutex> l(mu_); return bracketedPaste_; }
bool Terminal::applicationCursorKeys() const { std::lock_guard<std::recursive_mutex> l(mu_); return appCursorKeys_; }
bool Terminal::cursorBlinkEnabled() const { std::lock_guard<std::recursive_mutex> l(mu_); return cursorBlink_; }
int Terminal::cursorStyle() const { std::lock_guard<std::recursive_mutex> l(mu_); return cursorStyle_; }

int Terminal::maxScrollOffset() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    // The primary screen's scrollback is preserved (never cleared) when the
    // alternate screen is active.
    return static_cast<int>(history_.size());
}

void Terminal::scrollBy(int delta) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (alternateActive_) return;
    const int before = scrollOffset_;
    scrollOffset_ = clampInt(scrollOffset_ + delta, 0, maxScrollOffset());
    if (before != scrollOffset_) markAllDirty();
}

void Terminal::scrollToBottom() {
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (scrollOffset_ != 0) { scrollOffset_ = 0; markAllDirty(); }
}

void Terminal::setOsc52Enabled(bool on) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    osc52Enabled_ = on;
}

bool Terminal::osc52Enabled() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return osc52Enabled_;
}

int Terminal::takeResponses(std::vector<std::string>& out) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    out.insert(out.end(), responses_.begin(), responses_.end());
    const int n = static_cast<int>(responses_.size());
    responses_.clear();
    return n;
}

int Terminal::takeClipboardWrites(std::vector<std::string>& out) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    out.insert(out.end(), clipboardWrites_.begin(), clipboardWrites_.end());
    const int n = static_cast<int>(clipboardWrites_.size());
    clipboardWrites_.clear();
    return n;
}

uint64_t Terminal::dirtyGeneration() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return dirtyGen_;
}

int Terminal::takeDirtyRows(std::vector<int>& rows) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    for (int y = 0; y < static_cast<int>(dirtyRows_.size()); ++y)
        if (dirtyRows_[static_cast<size_t>(y)]) rows.push_back(y);
    std::fill(dirtyRows_.begin(), dirtyRows_.end(), false);
    return static_cast<int>(rows.size());
}

std::vector<std::vector<Terminal::Cell> >& Terminal::active() {
    return alternateActive_ ? alternate_ : primary_;
}

const std::vector<std::vector<Terminal::Cell> >& Terminal::active() const {
    return alternateActive_ ? alternate_ : primary_;
}

const std::vector<Terminal::Cell>& Terminal::lineUnsafe(int viewRow) const {
    if (viewRow < 0 || viewRow >= rows_) return blankLine_;
    if (alternateActive_) {
        if (viewRow < static_cast<int>(alternate_.size())) return alternate_[static_cast<size_t>(viewRow)];
        return blankLine_;
    }
    const int h = static_cast<int>(history_.size());
    const int idx = h - scrollOffset_ + viewRow;
    if (idx < 0) return blankLine_;
    if (idx < h) return history_[static_cast<size_t>(idx)];
    const int screenRow = idx - h;
    if (screenRow >= 0 && screenRow < static_cast<int>(primary_.size()))
        return primary_[static_cast<size_t>(screenRow)];
    return blankLine_;
}

std::vector<Terminal::Cell> Terminal::line(int viewRow) const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return lineUnsafe(viewRow);
}

Terminal::Cell Terminal::cell(int col, int viewRow) const {
    std::lock_guard<std::recursive_mutex> lock(mu_);
    static const Cell empty;
    if (col < 0 || col >= cols_) return empty;
    const std::vector<Cell>& row = lineUnsafe(viewRow);
    if (row.empty()) return empty;
    return row[static_cast<size_t>(col)];
}

std::wstring Terminal::cellLink(int col, int viewRow) const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    const Cell c = cell(col, viewRow);
    if (c.linkId == 0) return std::wstring();
    const auto it = links_.find(c.linkId);
    return it == links_.end() ? std::wstring() : it->second;
}

std::wstring Terminal::lineTextUnsafe(int viewRow) const {
    std::wstring out;
    const std::vector<Cell>& l = lineUnsafe(viewRow);
    for (size_t i = 0; i < l.size(); ++i) {
        if (l[i].ch != kWidePlaceholder) out.push_back(l[i].ch);
    }
    while (!out.empty() && out.back() == L' ') out.pop_back();
    return out;
}

std::wstring Terminal::lineText(int viewRow) const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return lineTextUnsafe(viewRow);
}

void Terminal::setSelection(Pos a, Pos b) {
    std::lock_guard<std::recursive_mutex> l(mu_);
    selA_ = a;
    selB_ = b;
    hasSelection_ = true;
    markAllDirty();
}

void Terminal::clearSelection() {
    std::lock_guard<std::recursive_mutex> l(mu_);
    hasSelection_ = false;
    markAllDirty();
}

void Terminal::selectAll() {
    std::lock_guard<std::recursive_mutex> l(mu_);
    selA_ = Pos{0, 0};
    selB_ = Pos{cols_ - 1, rows_ - 1};
    hasSelection_ = true;
    markAllDirty();
}

std::wstring Terminal::selectedTextUnsafe() const {
    if (!hasSelection_) return std::wstring();

    Pos a = selA_;
    Pos b = selB_;
    if (b.y < a.y || (b.y == a.y && b.x < a.x)) std::swap(a, b);

    std::wstring out;
    for (int y = a.y; y <= b.y; ++y) {
        if (y < 0 || y >= rows_) continue;
        const std::vector<Cell>& l = lineUnsafe(y);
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

std::wstring Terminal::selectedText() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return selectedTextUnsafe();
}

Terminal::Pos Terminal::selectionStart() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return selA_;
}

Terminal::Pos Terminal::selectionEnd() const {
    std::lock_guard<std::recursive_mutex> l(mu_);
    return selB_;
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
    activeLinkId_ = 0;
}

void Terminal::markDirty(int y) {
    if (y < 0 || y >= static_cast<int>(dirtyRows_.size())) return;
    if (!dirtyRows_[static_cast<size_t>(y)]) {
        dirtyRows_[static_cast<size_t>(y)] = true;
        ++dirtyGen_;
    }
}

void Terminal::markAllDirty() {
    std::fill(dirtyRows_.begin(), dirtyRows_.end(), true);
    ++dirtyGen_;
}

void Terminal::reset() {
    primary_.assign(static_cast<size_t>(rows_), blankRow(cols_));
    alternate_.assign(static_cast<size_t>(rows_), blankRow(cols_));
    history_.clear();
    alternateActive_ = false;

    curX_ = 0;
    curY_ = 0;
    cursorVisible_ = true;
    cursorBlink_ = true;
    cursorStyle_ = 0;
    marginTop_ = 0;
    marginBottom_ = rows_ - 1;
    autoWrap_ = true;
    originMode_ = false;
    insertMode_ = false;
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
    cluster_.clear();
    csiParams_.clear();
    csiValue_ = 0;
    csiHasValue_ = false;
    csiPrivate_ = false;
    csiIntermediate_ = 0;
    oscBuf_.clear();
    responses_.clear();
    clipboardWrites_.clear();
    links_.clear();
    nextLinkId_ = 1;
    mouseMode_ = 0;
    bracketedPaste_ = false;
    appCursorKeys_ = false;

    savedCursor_ = SavedState();
    altSaved_ = SavedState();
    dirtyRows_.assign(static_cast<size_t>(rows_), true);
    ++dirtyGen_;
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
    s.insert = insertMode_;
    s.linkId = activeLinkId_;
    s.cursorStyle = cursorStyle_;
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
    insertMode_ = s.insert;
    activeLinkId_ = s.linkId;
    cursorStyle_ = s.cursorStyle;
    marginTop_ = clampInt(s.marginTop, 0, rows_ - 1);
    marginBottom_ = clampInt(s.marginBottom, 0, rows_ - 1);
    if (marginTop_ >= marginBottom_) {
        marginTop_ = 0;
        marginBottom_ = rows_ - 1;
    }
    markAllDirty();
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
        if (row[i].ch != L' ' || row[i].linkId != 0) return false;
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
    std::lock_guard<std::recursive_mutex> l(mu_);
    if (newCols < 1) newCols = 1;
    if (newRows < 1) newRows = 1;
    if (newCols == cols_ && newRows == rows_) return;

    if (!alternateActive_) {
        std::vector<std::vector<Cell> > logical;
        logical.reserve(history_.size() + primary_.size());
        for (size_t i = 0; i < history_.size(); ++i) logical.push_back(history_[i]);
        for (size_t i = 0; i < primary_.size(); ++i) logical.push_back(primary_[i]);
        // Trailing blank screen rows are not real content and must not turn
        // into phantom scrollback lines after reflow.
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
    } else {
        // Alternate screen active: never reflow the primary scrollback here.
        // It is reflowed lazily when ?1049 is released.
        std::vector<std::vector<Cell> > reflowed = reflowLines(alternate_, newCols);
        while (static_cast<int>(reflowed.size()) < newRows) reflowed.push_back(blankRow(newCols));
        if (static_cast<int>(reflowed.size()) > newRows) reflowed.resize(static_cast<size_t>(newRows));
        alternate_ = reflowed;
    }

    cols_ = newCols;
    rows_ = newRows;
    blankLine_.assign(static_cast<size_t>(cols_), Cell());
    dirtyRows_.assign(static_cast<size_t>(rows_), true);
    ++dirtyGen_;

    ensureCursorBounds();
    scrollOffset_ = clampInt(scrollOffset_, 0, maxScrollOffset());
    wrapPending_ = false;
    marginTop_ = 0;
    marginBottom_ = rows_ - 1;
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
    c.linkId = activeLinkId_;
    return c;
}

int Terminal::glyphWidth(uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFF) return 1;
    return unicode::eastAsianWidth(cp);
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
    if (insertMode_ && curX_ + width < cols_) {
        const int from = curX_, to = cols_ - 1;
        for (int x = to; x >= from + width; --x)
            row[static_cast<size_t>(x)] = row[static_cast<size_t>(x - width)];
    }
    row[static_cast<size_t>(curX_)] = penCell(ch);
    if (wide && curX_ + 1 < cols_)
        row[static_cast<size_t>(curX_ + 1)] = penCell(kWidePlaceholder);
    markDirty(curY_);
    advanceCursor(width);
}

void Terminal::flushCluster() {
    if (cluster_.empty()) return;

    uint32_t base = 0;
    bool hasBase = false;
    bool vs15 = false, vs16 = false;
    int regionalCount = 0;
    for (uint32_t cp : cluster_) {
        if (!hasBase && !unicode::isZeroWidth(cp) && !unicode::isEmojiModifier(cp)) {
            base = cp;
            hasBase = true;
        }
        if (cp == 0xFE0E) vs15 = true;
        if (cp == 0xFE0F) vs16 = true;
        if (unicode::isRegionalIndicator(cp)) ++regionalCount;
    }
    cluster_.clear();
    if (!hasBase) return;

    int width = glyphWidth(base);
    if (regionalCount >= 2) width = 2;
    else if (vs16) width = 2;
    else if (vs15) width = 1;
    if (width < 1) width = 1;

    if (base <= 0xFFFF) {
        writeChar(static_cast<wchar_t>(base), width == 2);
    } else {
        // UTF-16 surrogate pair on Windows (wchar_t is 16-bit).
        prepareForWrite(2);
        std::vector<Cell>& row = active()[static_cast<size_t>(curY_)];
        const uint32_t v = base - 0x10000;
        const wchar_t hi = static_cast<wchar_t>(0xD800 + (v >> 10));
        const wchar_t lo = static_cast<wchar_t>(0xDC00 + (v & 0x3FF));
        row[static_cast<size_t>(curX_)] = penCell(hi);
        if (curX_ + 1 < cols_) row[static_cast<size_t>(curX_ + 1)] = penCell(lo);
        markDirty(curY_);
        advanceCursor(2);
    }
}

void Terminal::putCodepoint(uint32_t cp) {
    if (cp == 0 || cp == 0xFFFF) cp = 0xFFFD;
    if (isClusterExtension(cp)) {
        cluster_.push_back(cp);
        if (cluster_.size() >= 16) flushCluster();
        return;
    }
    if (!cluster_.empty() && !unicode::isZwj(cluster_.back())) flushCluster();
    cluster_.push_back(cp);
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
        if (fullScreen && !alternateActive_) pushHistoryLine(buf[0]);
        for (int y = marginTop_; y < marginBottom_; ++y)
            buf[static_cast<size_t>(y)] = buf[static_cast<size_t>(y + 1)];
        buf[static_cast<size_t>(marginBottom_)] = blankRow(cols_);
    }
    markAllDirty();
}

void Terminal::scrollRegionDown(int n) {
    if (n <= 0) return;
    std::vector<std::vector<Cell> >& buf = active();
    for (int k = 0; k < n; ++k) {
        for (int y = marginBottom_; y > marginTop_; --y)
            buf[static_cast<size_t>(y)] = buf[static_cast<size_t>(y - 1)];
        buf[static_cast<size_t>(marginTop_)] = blankRow(cols_);
    }
    markAllDirty();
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
        markDirty(y);
    }
}

void Terminal::clearRegionSelective(int x1, int y1, int x2, int y2) {
    // DECSED / DECSEL: cells with AttrProtected survive; everything else is
    // erased with the current background (no reverse-video side effects).
    std::vector<std::vector<Cell> >& buf = active();
    for (int y = y1; y <= y2; ++y) {
        if (y < 0 || y >= rows_) continue;
        for (int x = x1; x <= x2; ++x) {
            if (x < 0 || x >= cols_) continue;
            Cell& c = buf[static_cast<size_t>(y)][static_cast<size_t>(x)];
            if (c.attr & AttrProtected) continue;
            c = Cell();
            c.bg = curBg_;
        }
        markDirty(y);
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
    markAllDirty();
}

// ---------------------------------------------------------------------------
// Alternate screen / DECCOLM
// ---------------------------------------------------------------------------

void Terminal::enterAlternateScreen() {
    if (alternateActive_) return;
    flushCluster();
    altSaved_ = capture();
    alternate_.assign(static_cast<size_t>(rows_), blankRow(cols_));
    alternateActive_ = true;
    curX_ = 0;
    curY_ = 0;
    wrapPending_ = false;
    scrollOffset_ = 0;
    hasSelection_ = false;
    markAllDirty();
}

void Terminal::leaveAlternateScreen() {
    if (!alternateActive_) return;
    flushCluster();
    alternateActive_ = false;
    // If a resize happened while the alternate screen was active, primary
    // buffers still use the old column count. Reflow them now, not during
    // the alternate session, so scrollback is preserved until exit.
    if (!primary_.empty() && !primary_[0].empty() &&
        static_cast<int>(primary_[0].size()) != cols_) {
        std::vector<std::vector<Cell> > logical;
        logical.reserve(history_.size() + primary_.size());
        for (size_t i = 0; i < history_.size(); ++i) logical.push_back(history_[i]);
        for (size_t i = 0; i < primary_.size(); ++i) logical.push_back(primary_[i]);
        while (!logical.empty() && isBlankRow(logical.back())) logical.pop_back();
        const std::vector<std::vector<Cell> > reflowed = reflowLines(logical, cols_);
        const size_t histCount = reflowed.size() > static_cast<size_t>(rows_)
            ? reflowed.size() - static_cast<size_t>(rows_) : 0;
        history_.clear();
        for (size_t i = 0; i < histCount; ++i) history_.push_back(reflowed[i]);
        primary_.assign(static_cast<size_t>(rows_), blankRow(cols_));
        for (size_t i = histCount; i < reflowed.size() && i - histCount < primary_.size(); ++i)
            primary_[i - histCount] = reflowed[i];
    }
    restore(altSaved_);
    scrollOffset_ = 0;
    hasSelection_ = false;
    markAllDirty();
}

void Terminal::setDeccolm(int columns) {
    if (columns == cols_) return;
    flushCluster();
    cols_ = columns;
    primary_.assign(static_cast<size_t>(rows_), blankRow(cols_));
    alternate_.assign(static_cast<size_t>(rows_), blankRow(cols_));
    history_.clear();
    curX_ = 0;
    curY_ = 0;
    marginTop_ = 0;
    marginBottom_ = rows_ - 1;
    wrapPending_ = false;
    blankLine_.assign(static_cast<size_t>(cols_), Cell());
    dirtyRows_.assign(static_cast<size_t>(rows_), true);
    ++dirtyGen_;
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

std::string Terminal::decodeBase64(const std::string& text) {
    auto value = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string out;
    uint32_t acc = 0;
    int bits = 0;
    for (unsigned char c : text) {
        const int v = value(c);
        if (v < 0) continue;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFF));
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
    if (code == 0 || code == 2) {
        title_ = decodeUtf8(text);
    } else if (code == 8) {
        // OSC 8 ; params ; URI ST. An empty URI ends the current hyperlink.
        const size_t second = text.find(';');
        const std::string uri = second == std::string::npos ? text : text.substr(second + 1);
        if (uri.empty()) {
            activeLinkId_ = 0;
        } else {
            activeLinkId_ = nextLinkId_++;
            links_[activeLinkId_] = decodeUtf8(uri);
        }
    } else if (code == 52 && osc52Enabled_) {
        // OSC 52 ; Pd ; Pt - Pd is the clipboard selection ("c"/"p"/"s"),
        // Pt is the base64 payload. Strip Pd before decoding: 'c' itself is
        // a valid base64 character and would corrupt the payload.
        const size_t second = text.find(';');
        const std::string payload = second == std::string::npos ? text : text.substr(second + 1);
        clipboardWrites_.push_back(decodeBase64(payload));
    }
    markAllDirty();
}

void Terminal::groundByte(unsigned char b) {
    if (utfNeed_ > 0) {
        if ((b & 0xC0) != 0x80) {
            emitReplacement();
            utfCp_ = 0;
            utfNeed_ = 0;
            utfGot_ = 0;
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
        if (b < 0x20 || b == 0x7F) {
            flushCluster();
            handleControl(b);
        } else {
            putCodepoint(b);
        }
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
            csiIntermediate_ = 0;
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
            case 2:  curAttr_ |= AttrFaint; break;
            case 3:  curAttr_ |= AttrItalic; break;
            case 4:  curAttr_ |= AttrUnderline; break;
            case 5:  curAttr_ |= AttrBlink; break;
            case 6:  curAttr_ |= AttrBlink; break;
            case 7:  curAttr_ |= AttrReverse; break;
            case 8:  curAttr_ |= AttrHidden; break;
            case 9:  curAttr_ |= AttrStrike; break;
            case 21: curAttr_ &= static_cast<uint16_t>(~AttrBold); break;
            case 22: curAttr_ &= static_cast<uint16_t>(~(AttrBold | AttrFaint)); break;
            case 23: curAttr_ &= static_cast<uint16_t>(~AttrItalic); break;
            case 24: curAttr_ &= static_cast<uint16_t>(~AttrUnderline); break;
            case 25: curAttr_ &= static_cast<uint16_t>(~AttrBlink); break;
            case 27: curAttr_ &= static_cast<uint16_t>(~AttrReverse); break;
            case 28: curAttr_ &= static_cast<uint16_t>(~AttrHidden); break;
            case 29: curAttr_ &= static_cast<uint16_t>(~AttrStrike); break;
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
        case '`': { // HPA
            const int n = std::max(1, P(0, 1));
            curX_ = clampInt(n - 1, 0, cols_ - 1);
            wrapPending_ = false;
            break;
        }
        case 'd': { // VPA
            const int n = std::max(1, P(0, 1));
            curY_ = clampInt(n - 1, 0, rows_ - 1);
            wrapPending_ = false;
            break;
        }
        case 'e': { // VPR
            const int n = std::max(1, P(0, 1));
            curY_ = std::min(marginBottom_, curY_ + n);
            wrapPending_ = false;
            break;
        }
        case 'I': { // CHT
            const int n = std::max(1, P(0, 1));
            for (int k = 0; k < n; ++k)
                curX_ = std::min(cols_ - 1, (curX_ / 8 + 1) * 8);
            wrapPending_ = false;
            break;
        }
        case 'Z': { // CBT
            const int n = std::max(1, P(0, 1));
            for (int k = 0; k < n; ++k)
                curX_ = std::max(0, ((curX_ - 1) / 8) * 8);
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
        case 'J': { // ED / DECSED
            const int v = P(0, 0);
            if (csiPrivate_) {
                if (v == 0) clearRegionSelective(curX_, curY_, cols_ - 1, rows_ - 1);
                else if (v == 1) clearRegionSelective(0, 0, curX_, curY_);
                else if (v >= 2) clearRegionSelective(0, 0, cols_ - 1, rows_ - 1);
            } else {
                if (v == 0) clearRegion(curX_, curY_, cols_ - 1, rows_ - 1);
                else if (v == 1) clearRegion(0, 0, curX_, curY_);
                else if (v == 2) clearBuffer(active());
                else if (v == 3) history_.clear();
            }
            break;
        }
        case 'K': { // EL / DECSEL
            const int v = P(0, 0);
            if (csiPrivate_) {
                if (v == 0) clearRegionSelective(curX_, curY_, cols_ - 1, curY_);
                else if (v == 1) clearRegionSelective(0, curY_, curX_, curY_);
                else if (v == 2) clearRegionSelective(0, curY_, cols_ - 1, curY_);
            } else {
                if (v == 0) clearRegion(curX_, curY_, cols_ - 1, curY_);
                else if (v == 1) clearRegion(0, curY_, curX_, curY_);
                else if (v == 2) clearRegion(0, curY_, cols_ - 1, curY_);
            }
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
            markAllDirty();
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
            markAllDirty();
            break;
        }
        case '@': { // ICH
            const int n = std::max(1, P(0, 1));
            std::vector<Cell>& row = active()[static_cast<size_t>(curY_)];
            const int move = std::min(n, cols_ - curX_);
            for (int x = cols_ - 1; x >= curX_ + move; --x)
                row[static_cast<size_t>(x)] = row[static_cast<size_t>(x - move)];
            for (int x = curX_; x < curX_ + move; ++x) row[static_cast<size_t>(x)] = Cell();
            markDirty(curY_);
            break;
        }
        case 'P': { // DCH
            const int n = std::max(1, P(0, 1));
            std::vector<Cell>& row = active()[static_cast<size_t>(curY_)];
            const int move = std::min(n, cols_ - curX_);
            for (int x = curX_; x + move < cols_; ++x)
                row[static_cast<size_t>(x)] = row[static_cast<size_t>(x + move)];
            for (int x = cols_ - move; x < cols_; ++x) row[static_cast<size_t>(x)] = Cell();
            markDirty(curY_);
            break;
        }
        case 'X': { // ECH
            const int n = std::max(1, P(0, 1));
            std::vector<Cell>& row = active()[static_cast<size_t>(curY_)];
            const int end = std::min(cols_, curX_ + n);
            for (int x = curX_; x < end; ++x) row[static_cast<size_t>(x)] = Cell();
            markDirty(curY_);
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
        case 's': // save cursor (ANSI.SYS)
            savedCursor_ = capture();
            break;
        case 'u': // restore cursor (ANSI.SYS)
            restore(savedCursor_);
            break;
        case 'n': { // DSR
            const int v = P(0, 0);
            if (v == 6) {
                const int row = originMode_ ? curY_ - marginTop_ + 1 : curY_ + 1;
                responses_.push_back("\x1b[" + std::to_string(std::max(1, row)) + ";" +
                                     std::to_string(curX_ + 1) + "R");
            } else if (v == 5) {
                responses_.push_back("\x1b[0n");
            }
            break;
        }
        case 'c': // DA - VT100 with advanced video option
            responses_.push_back("\x1b[?1;2c");
            break;
        case 'x': // DECREQTPARM
            responses_.push_back("\x1b[1;2;1;1;0;0;0y");
            break;
        case 'q': // DECSCUSR - cursor shape (odd = blinking, even = steady)
            cursorStyle_ = clampInt(P(0, 0), 0, 6);
            break;
        case 'h':
        case 'l': {
            const bool set = (final == 'h');
            if (!csiPrivate_) {
                if (P(0, 0) == 4) insertMode_ = set;
                break;
            }
            const int mode = P(0, 0);
            switch (mode) {
                case 1:  appCursorKeys_ = set; break;
                case 3:  setDeccolm(set ? 132 : 80); break;
                case 6:  originMode_ = set; break;
                case 7:  autoWrap_ = set; break;
                case 12: cursorBlink_ = set; break;
                case 25: cursorVisible_ = set; break;
                case 47:
                case 1047:
                case 1049:
                    if (set) enterAlternateScreen();
                    else leaveAlternateScreen();
                    break;
                case 1048:
                    if (set) savedCursor_ = capture();
                    else restore(savedCursor_);
                    break;
                case 1000:
                case 1001:
                case 1002:
                case 1003:
                case 1006:
                case 1015:
                    mouseMode_ = set ? mode : 0;
                    break;
                case 2004:
                    bracketedPaste_ = set;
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
    // ECMA-48 permits one or more intermediate bytes (0x20-0x2F) between ESC
    // and the final byte. Keep the six-state machine and remember it here.
    if (ch >= 0x20 && ch <= 0x2F) {
        csiIntermediate_ = static_cast<char>(ch);
        return;
    }
    const char intermediate = csiIntermediate_;
    csiIntermediate_ = 0;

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
        case 'E': // NEL
            lineFeed();
            curX_ = 0;
            state_ = ParseState::Ground;
            break;
        case 'H': // HTS - tab stops are uniform, nothing to do
            state_ = ParseState::Ground;
            break;
        case 'c': // RIS
            reset();
            break;
        case '(': // charset designation - ignore the next byte
        case ')':
        case '*':
        case '+':
        case '#':
        case '%':
            state_ = ParseState::Charset;
            break;
        case '=': // keypad modes
        case '>':
        default:
            (void)intermediate;
            state_ = ParseState::Ground;
            break;
    }
}

void Terminal::feed(const char* data, size_t len) {
    if (data == nullptr || len == 0) return;
    std::lock_guard<std::recursive_mutex> l(mu_);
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
                    flushCluster();
                    state_ = ParseState::Escape;
                    csiIntermediate_ = 0;
                } else if (b == '?' || b == '>' || b == '<') {
                    csiPrivate_ = true;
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
                    handleCsi(static_cast<char>(b));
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
    flushCluster();
}

} // namespace tx
