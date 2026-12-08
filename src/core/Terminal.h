#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace tx {

// VT100/ANSI terminal emulator core: parses a UTF-8 byte stream and keeps a
// screen buffer plus scrollback history. No GUI / IO dependencies.
class Terminal {
public:
    // The emulator stores default SGR colors in a fixed palette; the UI maps
    // these two sentinels to the active theme when painting.
    static constexpr uint32_t kDefaultFg = 0xD4D4D4;
    static constexpr uint32_t kDefaultBg = 0x1E1E1E;

    struct Cell {
        wchar_t ch = L' ';
        uint32_t fg = kDefaultFg;
        uint32_t bg = kDefaultBg;
        uint8_t attr = 0;
    };

    struct Pos {
        int x = 0;
        int y = 0;
    };

    enum AttrBits {
        AttrBold      = 1,
        AttrUnderline = 2,
        AttrReverse   = 4,
        AttrItalic    = 8,
        AttrStrike    = 16
    };

    explicit Terminal(int cols = 80, int rows = 24, int maxScrollback = 10000);

    // Feed a UTF-8 byte stream. Escapes and partial UTF-8 sequences are kept
    // across calls. No IO is performed here.
    void feed(const char* data, size_t len);

    void resize(int cols, int rows);
    int cols() const;
    int rows() const;

    // View coordinates (0..rows-1); scrollOffset is already applied.
    const std::vector<Cell>& line(int viewRow) const;
    const Cell& cell(int col, int viewRow) const;

    int cursorX() const;
    int cursorY() const;
    bool cursorVisible() const;
    bool inAlternateScreen() const;

    int scrollOffset() const;      // 0 = newest content
    int maxScrollOffset() const;
    void scrollBy(int delta);      // delta > 0 : look further into history
    void scrollToBottom();

    bool hasSelection() const;
    void setSelection(Pos a, Pos b);   // view coordinates
    void clearSelection();
    std::wstring selectedText() const;
    void selectAll();

    std::wstring title() const;        // OSC 0 / OSC 2
    std::wstring lineText(int viewRow) const;
    void reset();

private:
    enum class ParseState { Ground, Escape, Csi, Osc, OscEsc, Charset };

    struct SavedState {
        int x = 0, y = 0;
        uint32_t fg = kDefaultFg, bg = kDefaultBg;
        uint8_t attr = 0;
        bool origin = false;
        bool wrap = true;
        bool wrapPending = false;
        int marginTop = 0, marginBottom = 0;
    };

    // Buffer geometry.
    int cols_;
    int rows_;
    int maxScrollback_;

    std::vector<std::vector<Cell> > primary_;
    std::vector<std::vector<Cell> > alternate_;
    std::deque<std::vector<Cell> > history_;
    bool alternateActive_ = false;

    // Cursor / pen state.
    int curX_ = 0;
    int curY_ = 0;
    bool cursorVisible_ = true;
    uint32_t curFg_ = 0xD4D4D4;
    uint32_t curBg_ = 0x1E1E1E;
    uint8_t curAttr_ = 0;
    bool autoWrap_ = true;
    bool originMode_ = false;
    bool wrapPending_ = false;
    int marginTop_ = 0;
    int marginBottom_ = 0;

    int scrollOffset_ = 0;

    bool hasSelection_ = false;
    Pos selA_;
    Pos selB_;

    std::wstring title_;
    std::vector<Cell> blankLine_;

    // Parser state.
    ParseState state_ = ParseState::Ground;
    uint32_t utfCp_ = 0;
    int utfNeed_ = 0;
    int utfGot_ = 0;
    uint32_t utfMin_ = 0;

    std::vector<int> csiParams_;
    int csiValue_ = 0;
    bool csiHasValue_ = false;
    bool csiPrivate_ = false;
    std::string oscBuf_;

    SavedState savedCursor_;
    SavedState altSaved_;

    // Helpers.
    static bool isWide(uint32_t cp);
    static uint32_t palette16(int idx);
    static uint32_t palette256(int idx);
    static std::wstring decodeUtf8(const std::string& bytes);
    static std::vector<Cell> blankRow(int n);
    static bool isBlankRow(const std::vector<Cell>& row);
    static std::vector<std::vector<Cell> > reflowLines(
        const std::vector<std::vector<Cell> >& src, int newCols);

    std::vector<std::vector<Cell> >& active();
    const std::vector<std::vector<Cell> >& active() const;
    Cell penCell(wchar_t ch) const;

    void resetSgr();
    SavedState capture() const;
    void restore(const SavedState& s);
    void ensureCursorBounds();
    void prepareForWrite(int width);
    void advanceCursor(int width);
    void writeChar(wchar_t ch, bool wide);
    void putCodepoint(uint32_t cp);
    void emitReplacement();

    void lineFeed();
    void reverseIndex();
    void scrollRegionUp(int n);
    void scrollRegionDown(int n);
    void pushHistoryLine(const std::vector<Cell>& row);
    void clearRegion(int x1, int y1, int x2, int y2);
    void clearBuffer(std::vector<std::vector<Cell> >& buf);

    void groundByte(unsigned char b);
    void finishOsc();
    void applySgr(const std::vector<int>& p);
    void handleCsi(char final);
    void handleEsc(unsigned char ch);
    void handleControl(unsigned char b);
    void enterAlternateScreen();
    void leaveAlternateScreen();
};

} // namespace tx
