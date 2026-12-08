#include "core/Terminal.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

int gFailures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("    FAIL: %s (line %d)\n", #cond, __LINE__);           \
            ++gFailures;                                                       \
        }                                                                      \
    } while (0)

void runTest(const char* name, void (*fn)()) {
    const int before = gFailures;
    std::printf("[ RUN ] %s\n", name);
    fn();
    if (gFailures == before) std::printf("[ PASS ] %s\n", name);
    else std::printf("[ FAIL ] %s\n", name);
}

void feedStr(tx::Terminal& t, const char* s) {
    t.feed(s, std::strlen(s));
}

// ---------------------------------------------------------------------------

void testColorSgr() {
    tx::Terminal t(10, 2);
    feedStr(t, "\x1b[31;1mA\x1b[0mB");

    CHECK(t.cell(0, 0).ch == L'A');
    CHECK(t.cell(0, 0).fg == 0xCD0000u);
    CHECK((t.cell(0, 0).attr & tx::Terminal::AttrBold) != 0);

    CHECK(t.cell(1, 0).ch == L'B');
    CHECK(t.cell(1, 0).fg == 0xD4D4D4u);
    CHECK(t.cell(1, 0).attr == 0);

    // 256-color and true color.
    tx::Terminal t2(10, 2);
    feedStr(t2, "\x1b[38;5;196mX\x1b[48;2;1;2;3mY");
    CHECK(t2.cell(0, 0).fg == 0xFF0000u);
    CHECK(t2.cell(1, 0).bg == 0x010203u);

    tx::Terminal t3(10, 2);
    feedStr(t3, "\x1b[7;4;9mZ\x1b[27;24;29mW");
    const uint8_t expected = tx::Terminal::AttrReverse |
                             tx::Terminal::AttrUnderline |
                             tx::Terminal::AttrStrike;
    CHECK(t3.cell(0, 0).attr == expected);
    CHECK(t3.cell(1, 0).attr == 0);
}

void testCursorPositioning() {
    tx::Terminal t(40, 20);
    feedStr(t, "\x1b[5;10H");
    CHECK(t.cursorX() == 9);
    CHECK(t.cursorY() == 4);

    feedStr(t, "\x1b[2A");
    CHECK(t.cursorY() == 2);
    feedStr(t, "\x1b[3C");
    CHECK(t.cursorX() == 12);
    feedStr(t, "\x1b[3B");
    CHECK(t.cursorY() == 5);
    feedStr(t, "\x1b[2D");
    CHECK(t.cursorX() == 10);
    feedStr(t, "\r");
    CHECK(t.cursorX() == 0);
    feedStr(t, "\x1b[8G");
    CHECK(t.cursorX() == 7);
    feedStr(t, "\x1b[H");
    CHECK(t.cursorX() == 0);
    CHECK(t.cursorY() == 0);
}

void testClearScreen() {
    tx::Terminal t(6, 3);
    feedStr(t, "abcdef\r\nghijkl");
    CHECK(t.lineText(0) == L"abcdef");
    CHECK(t.lineText(1) == L"ghijkl");

    feedStr(t, "\x1b[2J");
    CHECK(t.lineText(0).empty());
    CHECK(t.lineText(1).empty());

    tx::Terminal t2(6, 2);
    feedStr(t2, "abcdef\x1b[H\x1b[K");
    CHECK(t2.lineText(0).empty());

    tx::Terminal t3(6, 2);
    feedStr(t3, "abcdef\r\nxy");
    feedStr(t3, "\x1b[1;2H\x1b[1K");
    CHECK(t3.lineText(0) == L"  cdef");
}

void testScrollback() {
    tx::Terminal t(4, 2, 100);
    feedStr(t, "AAA\r\nBBB\r\nCCC\r\nDDD");

    CHECK(t.lineText(0) == L"CCC");
    CHECK(t.lineText(1) == L"DDD");
    CHECK(t.maxScrollOffset() == 2);
    CHECK(t.scrollOffset() == 0);

    t.scrollBy(1);
    CHECK(t.scrollOffset() == 1);
    CHECK(t.lineText(0) == L"BBB");
    CHECK(t.lineText(1) == L"CCC");
    CHECK(t.cell(0, 0).ch == L'B');

    t.scrollBy(99);
    CHECK(t.scrollOffset() == 2);
    CHECK(t.lineText(0) == L"AAA");
    CHECK(t.lineText(1) == L"BBB");

    t.scrollBy(-1);
    CHECK(t.scrollOffset() == 1);

    t.scrollToBottom();
    CHECK(t.scrollOffset() == 0);
    t.scrollBy(1);
    feedStr(t, "X"); // new output snaps to bottom
    CHECK(t.scrollOffset() == 0);
}

void testWideChars() {
    tx::Terminal t(8, 3);
    // U+4E2D (CJK, double width) followed by ASCII.
    feedStr(t, "\xE4\xB8\xAD" "AB");
    CHECK(t.cell(0, 0).ch == static_cast<wchar_t>(0x4E2D));
    CHECK(t.cell(1, 0).ch == static_cast<wchar_t>(0xFFFF));
    CHECK(t.cell(2, 0).ch == L'A');
    CHECK(t.cell(3, 0).ch == L'B');
    CHECK(t.lineText(0) == std::wstring(1, static_cast<wchar_t>(0x4E2D)) + L"AB");

    // 4-byte UTF-8 -> UTF-16 surrogate pair in two cells.
    tx::Terminal t2(8, 2);
    feedStr(t2, "\xF0\x9F\x98\x80"); // U+1F600
    CHECK(t2.cell(0, 0).ch == static_cast<wchar_t>(0xD83D));
    CHECK(t2.cell(1, 0).ch == static_cast<wchar_t>(0xDE00));

    // Invalid byte produces U+FFFD.
    tx::Terminal t3(8, 2);
    feedStr(t3, "\xFF");
    CHECK(t3.cell(0, 0).ch == static_cast<wchar_t>(0xFFFD));

    // UTF-8 fed one byte at a time must decode identically.
    tx::Terminal t4(8, 2);
    const char* utf = "\xE4\xB8\xAD";
    for (int i = 0; i < 3; ++i) t4.feed(utf + i, 1);
    CHECK(t4.cell(0, 0).ch == static_cast<wchar_t>(0x4E2D));
}

void testOscTitle() {
    tx::Terminal t;
    CHECK(t.title().empty());

    feedStr(t, "\x1b]0;Hello\x07");
    CHECK(t.title() == L"Hello");

    feedStr(t, "\x1b]2;World\x1b\\");
    CHECK(t.title() == L"World");

    feedStr(t, "\x1b]2;\xE4\xB8\xAD\x07");
    CHECK(t.title() == std::wstring(1, static_cast<wchar_t>(0x4E2D)));

    feedStr(t, "\x1b" "c");
    CHECK(t.title().empty());
}

void testSelection() {
    tx::Terminal t(6, 3);
    feedStr(t, "abcdef\r\nghijkl");

    CHECK(!t.hasSelection());
    t.setSelection(tx::Terminal::Pos{1, 0}, tx::Terminal::Pos{4, 1});
    CHECK(t.hasSelection());
    CHECK(t.selectedText() == L"bcdef\r\nghijk");

    // Reversed endpoints are normalised.
    t.setSelection(tx::Terminal::Pos{4, 1}, tx::Terminal::Pos{1, 0});
    CHECK(t.selectedText() == L"bcdef\r\nghijk");

    // Wide-char placeholders must not be emitted twice.
    tx::Terminal t2(8, 2);
    feedStr(t2, "\xE4\xB8\xAD" "XY");
    t2.setSelection(tx::Terminal::Pos{0, 0}, tx::Terminal::Pos{3, 0});
    CHECK(t2.selectedText() == std::wstring(1, static_cast<wchar_t>(0x4E2D)) + L"XY");

    t2.clearSelection();
    CHECK(!t2.hasSelection());
    CHECK(t2.selectedText().empty());

    feedStr(t2, "\r\nPQ");
    t2.selectAll();
    CHECK(t2.hasSelection());
    CHECK(t2.selectedText() == std::wstring(1, static_cast<wchar_t>(0x4E2D)) + L"XY\r\nPQ");
}

void testAlternateScreen() {
    tx::Terminal t(4, 2, 100);
    feedStr(t, "AAA\r\nBBB\r\nCCC");
    CHECK(t.maxScrollOffset() == 1);

    feedStr(t, "\x1b[?1049h");
    CHECK(t.inAlternateScreen());
    CHECK(t.lineText(0).empty());
    CHECK(t.lineText(1).empty());
    CHECK(t.maxScrollOffset() == 1); // primary scrollback is preserved, not cleared

    feedStr(t, "ALT");
    CHECK(t.lineText(0) == L"ALT");
    CHECK(t.lineText(1).empty()); // alternate screen must NOT show primary content

    feedStr(t, "\x1b[?1049l");
    CHECK(!t.inAlternateScreen());
    CHECK(t.lineText(0) == L"BBB");
    CHECK(t.lineText(1) == L"CCC");
    CHECK(t.maxScrollOffset() == 1); // primary scrollback preserved

    feedStr(t, "\x1b[?25l");
    CHECK(!t.cursorVisible());
    feedStr(t, "\x1b[?25h");
    CHECK(t.cursorVisible());
}

void testUtf8AndTabs() {
    tx::Terminal t(20, 2);
    feedStr(t, "A\tB");
    CHECK(t.cell(0, 0).ch == L'A');
    CHECK(t.cell(1, 0).ch == L' ');
    CHECK(t.cell(8, 0).ch == L'B');

    feedStr(t, "\x1b[2J\x1b[H");
    feedStr(t, "\xC3\xA9"); // U+00E9
    CHECK(t.cell(0, 0).ch == static_cast<wchar_t>(0x00E9));
}

void testResize() {
    tx::Terminal t(6, 3, 100);
    feedStr(t, "abcdef\r\nghijkl");

    t.resize(4, 3);
    CHECK(t.cols() == 4);
    CHECK(t.rows() == 3);
    CHECK(t.lineText(0) == L"ef");
    CHECK(t.lineText(1) == L"ghij");
    CHECK(t.lineText(2) == L"kl");
    CHECK(t.maxScrollOffset() == 1);

    t.scrollBy(1);
    CHECK(t.lineText(0) == L"abcd");
    CHECK(t.cell(0, 0).ch == L'a');
    CHECK(t.cursorX() < t.cols());
    CHECK(t.cursorY() < t.rows());
}

void testLongLineNoLoss() {
    // A long `tail` line must wrap into scrollback instead of being cut off.
    tx::Terminal t(20, 3, 100);
    const std::string longLine(45, 'X');
    feedStr(t, (longLine + "\r\nEND").c_str());
    CHECK(t.lineText(2) == L"END");

    t.scrollBy(1);
    CHECK(t.lineText(0) == std::wstring(20, L'X'));
    CHECK(t.lineText(1) == std::wstring(20, L'X'));
    CHECK(t.lineText(2) == std::wstring(5, L'X'));

    // Double-width Chinese text wraps on cell boundaries without dropping cells.
    tx::Terminal c(6, 2, 100);
    const std::string chinese = "\xE4\xB8\xAD\xE6\x96\x87\xE6\xB5\x8B\xE8\xAF\x95"; // 中文测试
    feedStr(c, chinese.c_str());
    CHECK(c.cell(0, 0).ch == static_cast<wchar_t>(0x4E2D));
    CHECK(c.cell(2, 0).ch == static_cast<wchar_t>(0x6587));
    CHECK(c.cell(4, 0).ch == static_cast<wchar_t>(0x6D4B));
    CHECK(c.cell(0, 1).ch == static_cast<wchar_t>(0x8BD5));
}

void testDecPrivateAndModes() {
    tx::Terminal t(4, 4, 50);
    feedStr(t, "abc\x1b[1;4r");
    CHECK(t.cursorY() == 0);

    // CUU/CUD must respect the scrolling region.
    feedStr(t, "\x1b[2B");
    CHECK(t.cursorY() == 2);
    feedStr(t, "\x1b[9B");
    CHECK(t.cursorY() == 3);

    // ESC 7 / ESC 8 save and restore the cursor.
    feedStr(t, "\x1b[2;2H\x1b" "7\x1b[4;4H\x1b" "8");
    CHECK(t.cursorX() == 1);
    CHECK(t.cursorY() == 1);

    // DECSTBM margin reset via ESC c.
    feedStr(t, "\x1b" "c");
    CHECK(t.cursorX() == 0);
    CHECK(t.cursorY() == 0);
    CHECK(t.title().empty());
}

void testFullCsiSet() {
    tx::Terminal t(10, 10, 50);
    feedStr(t, "\x1b[3;7H");
    CHECK(t.cursorX() == 6 && t.cursorY() == 2);

    // VPA (`d`) / HPA (`) / VPR (`e`) / CHA (`G`)
    feedStr(t, "\x1b[2d\x1b[4`\x1b[2e\x1b[2G");
    CHECK(t.cursorX() == 1 && t.cursorY() == 3);

    // ECH (`X`) blanks cells without moving the cursor.
    feedStr(t, "\x1b[Habcd\x1b[1;2H\x1b[2X");
    CHECK(t.cell(0, 0).ch == L'a');
    CHECK(t.cell(1, 0).ch == L' ');
    CHECK(t.cell(2, 0).ch == L' ');
    CHECK(t.cell(3, 0).ch == L'd');

    // ICH (`@`) inserts, DCH (`P`) deletes.
    tx::Terminal t2(8, 2);
    feedStr(t2, "abcdefgh\x1b[1;3H\x1b[2@");
    CHECK(t2.lineText(0) == L"ab  cdef");
    feedStr(t2, "\x1b[1;3H\x1b[2P");
    CHECK(t2.lineText(0) == L"abcdef");

    // IL (`L`) / DL (`M`) operate inside the scrolling region.
    tx::Terminal t3(6, 4);
    feedStr(t3, "AAAAAA\r\nBBBBBB\r\nCCCCCC");
    feedStr(t3, "\x1b[2;2H\x1b[L");
    CHECK(t3.lineText(1).empty());
    feedStr(t3, "\x1b[M");
    CHECK(t3.lineText(1) == L"BBBBBB");

    // SU (`S`) / SD (`T`)
    tx::Terminal t4(4, 3, 20);
    feedStr(t4, "AAAA\r\nBBBB\r\nCCCC");
    feedStr(t4, "\x1b[1S");
    CHECK(t4.lineText(0) == L"BBBB");
    feedStr(t4, "\x1b[1T");
    CHECK(t4.lineText(2) == L"CCCC");

    // DEC private selective erase preserves protected cells only; without
    // protected cells it behaves exactly like a normal erase.
    tx::Terminal t5(6, 2);
    feedStr(t5, "abcdef\x1b[H\x1b[?1K");
    CHECK(t5.lineText(0) == L" bcdef");

    // DECCOLM: 80 <-> 132 columns, screen cleared and cursor homed.
    tx::Terminal t6(80, 3);
    feedStr(t6, "hello\x1b[?3h");
    CHECK(t6.cols() == 132);
    CHECK(t6.cursorX() == 0 && t6.cursorY() == 0);
    CHECK(t6.lineText(0).empty());
    feedStr(t6, "\x1b[?3l");
    CHECK(t6.cols() == 80);

    // DECSCUSR: CSI Ps SP q selects block / underline / bar.
    feedStr(t6, "\x1b[3 q");
    CHECK(t6.cursorStyle() == 3);
    feedStr(t6, "\x1b[5 q");
    CHECK(t6.cursorStyle() == 5);
}

void testDeviceReports() {
    tx::Terminal t(20, 10);
    feedStr(t, "\x1b[3;5H\x1b[6n");
    std::vector<std::string> out;
    CHECK(t.takeResponses(out) == 1);
    CHECK(out[0] == "\x1b[3;5R");

    feedStr(t, "\x1b[c");
    out.clear();
    t.takeResponses(out);
    CHECK(out.size() == 1 && out[0] == "\x1b[?1;2c");

    feedStr(t, "\x1b[x");
    out.clear();
    t.takeResponses(out);
    CHECK(out.size() == 1 && out[0] == "\x1b[1;2;1;1;0;0;0y");
}

void testSgrExtensions() {
    tx::Terminal t(4, 2);
    feedStr(t, "\x1b[1;2;4;5;7;8;9mA");
    const uint16_t all = tx::Terminal::AttrBold | tx::Terminal::AttrFaint |
                         tx::Terminal::AttrUnderline | tx::Terminal::AttrBlink |
                         tx::Terminal::AttrReverse | tx::Terminal::AttrHidden |
                         tx::Terminal::AttrStrike;
    CHECK(t.cell(0, 0).attr == all);
    feedStr(t, "\x1b[21;22;24;25;27;28;29mB");
    CHECK(t.cell(1, 0).attr == 0);
}

void testOscLinkAndClipboard() {
    tx::Terminal t(20, 2);
    feedStr(t, "\x1b]8;;https://example.com\x07link\x1b]8;;\x07tail");
    CHECK(t.cell(0, 0).linkId != 0);
    CHECK(t.cellLink(0, 0) == L"https://example.com");
    CHECK(t.cell(4, 0).linkId == 0);
    CHECK(t.cellLink(4, 0).empty());
    CHECK(t.lineText(0) == L"linktail");

    tx::Terminal c(4, 2);
    std::vector<std::string> out;
    feedStr(c, "\x1b]52;c;aGVsbG8=\x07");
    CHECK(c.takeClipboardWrites(out) == 0); // off by default
    c.setOsc52Enabled(true);
    feedStr(c, "\x1b]52;c;aGVsbG8=\x07");
    CHECK(c.takeClipboardWrites(out) == 1);
    CHECK(out.size() == 1 && out[0] == "hello");
}

void testGraphemeWidths() {
    // VS16 forces emoji presentation (wide) on the preceding code point.
    tx::Terminal t(10, 2);
    feedStr(t, "A\xEF\xB8\x8F" "B");
    CHECK(t.cell(0, 0).ch == L'A');
    CHECK(t.cell(2, 0).ch == L'B');

    // VS15 forces text presentation (narrow) on a CJK ideograph.
    tx::Terminal t2(10, 2);
    feedStr(t2, "\xE4\xB8\xAD\xEF\xB8\x8E" "B");
    CHECK(t2.cell(1, 0).ch == L'B');

    // ZWJ emoji sequence occupies one wide cluster; trailing 'X' follows it.
    tx::Terminal t3(10, 2);
    feedStr(t3, "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9" "X");
    CHECK(t3.cell(0, 0).ch == static_cast<wchar_t>(0xD83D));
    CHECK(t3.cell(2, 0).ch == L'X');

    // Two regional indicators form one wide flag.
    tx::Terminal t4(10, 2);
    feedStr(t4, "\xF0\x9F\x87\xA8\xF0\x9F\x87\xB3" "X");
    CHECK(t4.cell(2, 0).ch == L'X');
}

void testDirtyRowsAndSnapshots() {
    tx::Terminal t(8, 4, 50);
    std::vector<int> rows;
    t.takeDirtyRows(rows); // clear the initial all-dirty set
    feedStr(t, "A\r\nB");
    rows.clear();
    CHECK(t.takeDirtyRows(rows) == 2);
    CHECK(rows[0] == 0 && rows[1] == 1);
    rows.clear();
    CHECK(t.takeDirtyRows(rows) == 0);

    // line() returns a snapshot: mutating the returned vector cannot affect
    // the emulator, which is what makes UI-thread rendering race-free.
    std::vector<tx::Terminal::Cell> copy = t.line(0);
    copy[0].ch = L'Z';
    CHECK(t.cell(0, 0).ch == L'A');

    // Feed from a worker thread while the UI thread takes snapshots.
    tx::Terminal r(40, 10, 500);
    std::atomic<bool> done{false};
    std::thread writer([&]() {
        for (int i = 0; i < 500; ++i) {
            const std::string s = "row" + std::to_string(i) + "\r\n";
            r.feed(s.data(), s.size());
        }
        done = true;
    });
    while (!done.load()) {
        for (int y = 0; y < 10; ++y) {
            const std::vector<tx::Terminal::Cell> snapshot = r.line(y);
            (void)snapshot.size();
        }
    }
    writer.join();
    CHECK(r.scrollOffset() == 0);
}

void testResizeAlternatePreservesScrollback() {
    tx::Terminal t(4, 2, 50);
    feedStr(t, "AAAA\r\nBBBB\r\nCCCC");
    CHECK(t.maxScrollOffset() == 1);
    feedStr(t, "\x1b[?1049h");
    feedStr(t, "ALT");
    t.resize(8, 2);
    CHECK(t.lineText(0) == L"ALT");
    CHECK(t.maxScrollOffset() == 1);
    feedStr(t, "\x1b[?1049l");
    CHECK(t.lineText(0) == L"BBBB");
    CHECK(t.lineText(1) == L"CCCC");
    CHECK(t.cols() == 8);
}

} // namespace

int main() {
    runTest("颜色 SGR (color SGR)", testColorSgr);
    runTest("光标定位 (cursor positioning)", testCursorPositioning);
    runTest("清屏 (clear screen)", testClearScreen);
    runTest("换行回滚 (newline + scrollback)", testScrollback);
    runTest("宽字符与 UTF-8 (wide chars)", testWideChars);
    runTest("OSC 标题 (OSC title)", testOscTitle);
    runTest("选择文本 (selection text)", testSelection);
    runTest("备用屏幕 (alternate screen)", testAlternateScreen);
    runTest("UTF-8 与 Tab", testUtf8AndTabs);
    runTest("resize 重排", testResize);
    runTest("长行折行不丢字节 (long line wrap)", testLongLineNoLoss);
    runTest("DEC 私有模式与 ESC 序列", testDecPrivateAndModes);
    runTest("完整 CSI 指令集", testFullCsiSet);
    runTest("设备应答 (DSR/DA/DECREQTPARM)", testDeviceReports);
    runTest("扩展 SGR 属性", testSgrExtensions);
    runTest("OSC 8 链接与 OSC 52 剪贴板", testOscLinkAndClipboard);
    runTest("字形簇宽度 (VS/ZWJ/RI)", testGraphemeWidths);
    runTest("脏行追踪与线程安全快照", testDirtyRowsAndSnapshots);
    runTest("备用屏 resize 保留回滚", testResizeAlternatePreservesScrollback);

    if (gFailures == 0) {
        std::printf("\nAll tests passed.\n");
        return 0;
    }
    std::printf("\n%d check(s) failed.\n", gFailures);
    return 1;
}
