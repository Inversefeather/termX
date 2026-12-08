#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace tx {

// VT100/ANSI terminal emulator core: parses a UTF-8 byte stream and keeps a
// screen buffer plus scrollback history. No GUI / IO dependencies.
//
// Thread model: the receiver thread calls feed() while the UI thread calls
// line()/cell()/cursor*(). Every public entry point is guarded by mu_, and
// line()/cell() return copies instead of references into the live buffers, so
// a renderer can never read memory that feed() is mutating. Devices reports
// (DSR/DA) and OSC 52 clipboard payloads are queued and drained on the UI
// thread through takeResponses()/takeClipboardWrites().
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
        uint16_t attr = 0;
        // OSC 8 hyperlink id. 0 means no link; resolve with cellLink().
        // Stored as an id (not a string) so a 10000-row history stays compact.
        uint32_t linkId = 0;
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
        AttrStrike    = 16,
        AttrFaint     = 32,
        AttrBlink     = 64,
        AttrHidden    = 128,
        AttrProtected = 256   // DECSED/DECSEL preserve these cells
    };

    explicit Terminal(int cols = 80, int rows = 24, int maxScrollback = 10000);

    // Feed a UTF-8 byte stream. Escapes and partial UTF-8 sequences are kept
    // across calls. No IO is performed here.
    void feed(const char* data, size_t len);

    void resize(int cols, int rows);
    int cols() const;
    int rows() const;

    // Snapshots (by value) - safe to use on the UI thread while feed() runs.
    std::vector<Cell> line(int viewRow) const;
    Cell cell(int col, int viewRow) const;
    std::wstring cellLink(int col, int viewRow) const;

    // Dirty-row tracking: returns the number of rows changed since the last
    // call and clears the set, so the renderer only repaints those rows.
    uint64_t dirtyGeneration() const;
    int takeDirtyRows(std::vector<int>& rows);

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
    Pos selectionStart() const;
    Pos selectionEnd() const;
    void selectAll();

    std::wstring title() const;        // OSC 0 / OSC 2
    std::wstring lineText(int viewRow) const;
    void reset();

    // Terminal reports queued for the protocol writer (DSR 6n, DA cs,
    // DECREQTPARM). The UI thread drains and writes them after feed().
    int takeResponses(std::vector<std::string>& out);

    // OSC 52 is disabled by default. When enabled, decoded UTF-8 payloads are
    // queued here; no clipboard API is called from the terminal core.
    void setOsc52Enabled(bool on);
    bool osc52Enabled() const;
    int takeClipboardWrites(std::vector<std::string>& out);

    // Modes the Win32 input layer must honour.
    int mouseMode() const;             // 0, 1000, 1002 or 1006
    bool bracketedPasteMode() const;   // ?2004
    bool applicationCursorKeys() const;// ?1
    bool cursorBlinkEnabled() const;   // ?12
    int cursorStyle() const;           // DECSCUSR: 0/1/2 block, 3/4 underline, 5/6 bar

private:
    enum class ParseState { Ground, Escape, Csi, Osc, OscEsc, Charset };

    struct SavedState {
        int x = 0, y = 0;
        uint32_t fg = kDefaultFg, bg = kDefaultBg;
        uint16_t attr = 0;
        bool origin = false;
        bool wrap = true;
        bool wrapPending = false;
        int marginTop = 0, marginBottom = 0;
        bool insert = false;
        uint32_t linkId = 0;
        int cursorStyle = 0;
    };

    mutable std::recursive_mutex mu_;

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
    bool cursorBlink_ = true;
    int cursorStyle_ = 0;
    uint32_t curFg_ = kDefaultFg;
    uint32_t curBg_ = kDefaultBg;
    uint16_t curAttr_ = 0;
    bool autoWrap_ = true;
    bool originMode_ = false;
    bool wrapPending_ = false;
    bool insertMode_ = false;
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
    char csiIntermediate_ = 0;   // ECMA-48 ESC intermediate byte
    std::string oscBuf_;

    SavedState savedCursor_;
    SavedState altSaved_;

    // OSC 8 / device reports / OSC 52.
    uint32_t activeLinkId_ = 0;
    uint32_t nextLinkId_ = 1;
    std::unordered_map<uint32_t, std::wstring> links_;
    std::vector<std::string> responses_;
    std::vector<std::string> clipboardWrites_;
    bool osc52Enabled_ = false;

    // Input modes reported to the Win32 layer.
    int mouseMode_ = 0;
    bool bracketedPaste_ = false;
    bool appCursorKeys_ = false;

    // Incremental grapheme cluster (VS / ZWJ / combining marks).
    std::vector<uint32_t> cluster_;

    // Dirty rows.
    std::vector<bool> dirtyRows_;
    uint64_t dirtyGen_ = 0;

    // Helpers. All of these run with mu_ held; public methods take the lock.
    static int glyphWidth(uint32_t cp);
    static uint32_t palette16(int idx);
    static uint32_t palette256(int idx);
    static std::wstring decodeUtf8(const std::string& bytes);
    static std::string decodeBase64(const std::string& text);
    static std::vector<Cell> blankRow(int n);
    static bool isBlankRow(const std::vector<Cell>& row);
    static std::vector<std::vector<Cell> > reflowLines(
        const std::vector<std::vector<Cell> >& src, int newCols);

    std::vector<std::vector<Cell> >& active();
    const std::vector<std::vector<Cell> >& active() const;
    const std::vector<Cell>& lineUnsafe(int viewRow) const;
    std::wstring lineTextUnsafe(int viewRow) const;
    std::wstring selectedTextUnsafe() const;
    Cell penCell(wchar_t ch) const;

    void markDirty(int y);
    void markAllDirty();
    void resetSgr();
    SavedState capture() const;
    void restore(const SavedState& s);
    void ensureCursorBounds();
    void prepareForWrite(int width);
    void advanceCursor(int width);
    void writeChar(wchar_t ch, bool wide);
    void putCodepoint(uint32_t cp);
    void flushCluster();
    void emitReplacement();

    void lineFeed();
    void reverseIndex();
    void scrollRegionUp(int n);
    void scrollRegionDown(int n);
    void pushHistoryLine(const std::vector<Cell>& row);
    void clearRegion(int x1, int y1, int x2, int y2);
    void clearRegionSelective(int x1, int y1, int x2, int y2);
    void clearBuffer(std::vector<std::vector<Cell> >& buf);
    void shiftCells(int y, int from, int to);

    void groundByte(unsigned char b);
    void finishOsc();
    void applySgr(const std::vector<int>& p);
    void handleCsi(char final);
    void handleEsc(unsigned char ch);
    void handleControl(unsigned char b);
    void enterAlternateScreen();
    void leaveAlternateScreen();
    void setDeccolm(int columns);
};

} // namespace tx
