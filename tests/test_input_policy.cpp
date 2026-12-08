#include <cstdio>

#include "ui/InputPolicy.h"

using namespace tx;

static int failures = 0;

static void check(bool ok, const char* name) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}

int main() {
    // The three control keys we handle in WM_KEYDOWN all produce a paired
    // WM_CHAR that must be swallowed.
    check(consumesPairedChar(0x0D), "Enter consumes its paired WM_CHAR");
    check(consumesPairedChar(0x08), "Backspace consumes its paired WM_CHAR");
    check(consumesPairedChar(0x1B), "Escape consumes its paired WM_CHAR");
    check(consumesPairedChar(0x09), "Tab consumes its paired WM_CHAR");

    // Regression: keys with NO paired WM_CHAR must never arm suppressChar,
    // otherwise the next typed password character is eaten.
    check(!consumesPairedChar(0x26), "Up arrow does not consume a char");
    check(!consumesPairedChar(0x28), "Down arrow does not consume a char");
    check(!consumesPairedChar(0x25), "Left arrow does not consume a char");
    check(!consumesPairedChar(0x27), "Right arrow does not consume a char");
    check(!consumesPairedChar(0x24), "Home does not consume a char");
    check(!consumesPairedChar(0x23), "End does not consume a char");
    check(!consumesPairedChar(0x10), "Shift modifier does not consume a char");
    check(!consumesPairedChar(0x11), "Ctrl modifier does not consume a char");
    check(!consumesPairedChar(0x12), "Alt modifier does not consume a char");
    check(!consumesPairedChar(0x70), "F1 function key does not consume a char");
    check(!consumesPairedChar(0x41), "printable letter does not consume a char");

    // Printable key classification used before collecting password chars.
    check(isPrintableKey(0x41), "uppercase letter is printable");
    check(isPrintableKey(0x30), "digit is printable");
    check(isPrintableKey(0x20), "space is printable");
    check(!isPrintableKey(0x0D), "Enter is not printable");
    check(!isPrintableKey(0x1B), "Escape is not printable");
    check(!isPrintableKey(0x7F), "DEL is not printable");

    // Password control keys are exactly the ones we act on inline.
    check(isPasswordControlKey(0x0D) && isPasswordControlKey(0x08) &&
              isPasswordControlKey(0x1B),
          "password control keys are Enter/Backspace/Escape");
    check(!isPasswordControlKey(0x26), "arrow key is not a password control key");

    if (failures) {
        std::printf("\n%d input policy test(s) failed.\n", failures);
        return 1;
    }
    std::printf("\nAll input policy tests passed.\n");
    return 0;
}
