#include "core/Terminal.h"

#include <cstdio>
#include <cstring>
#include <string>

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

    if (gFailures == 0) {
        std::printf("\nAll tests passed.\n");
        return 0;
    }
    std::printf("\n%d check(s) failed.\n", gFailures);
    return 1;
}
