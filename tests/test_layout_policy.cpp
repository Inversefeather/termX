// Terminal grid derivation, PTY size sync and ls column layout policy tests.
// Kept in the repository permanently; CMake picks up tests/*.cpp automatically.
#include "ui/LayoutPolicy.h"

#include <cstdio>

namespace {

int failures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::printf("    FAIL: %s (line %d)\n", #cond, __LINE__);           \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

void runTest(const char* name, void (*fn)()) {
    const int before = failures;
    std::printf("[ RUN ] %s\n", name);
    fn();
    if (failures == before) std::printf("[ PASS ] %s\n", name);
    else std::printf("[ FAIL ] %s\n", name);
}

void testTermSizeFor() {
    // Large window: 1200x800 with 38px tabs, 30px status, 9x18 cells.
    tx::TermSize large = tx::termSizeFor(1200, 800, 38, 30, 9, 18);
    CHECK(large.cols == 1200 / 9);         // 133
    CHECK(large.rows == (800 - 38 - 30) / 18); // 40

    // Narrow window must still keep a usable minimum grid.
    tx::TermSize tiny = tx::termSizeFor(80, 100, 38, 30, 9, 18);
    CHECK(tiny.cols >= 20);
    CHECK(tiny.rows >= 6);

    // Zero/negative cell metrics must not divide by zero.
    tx::TermSize zero = tx::termSizeFor(800, 600, 0, 0, 0, 0);
    CHECK(zero.cols > 0);
    CHECK(zero.rows > 0);
}

void testNeedsResizeOnFirstOutput() {
    // Same grid at create and now: no late resize needed.
    CHECK(!tx::needsResizeOnFirstOutput(136, 31, 136, 31));
    // Window changed while connecting: must resend the final size.
    CHECK(tx::needsResizeOnFirstOutput(80, 24, 136, 31));
    CHECK(tx::needsResizeOnFirstOutput(136, 31, 100, 40));
    // Only one dimension changed still needs a resize.
    CHECK(tx::needsResizeOnFirstOutput(136, 31, 136, 40));
    CHECK(tx::needsResizeOnFirstOutput(136, 31, 150, 31));
}

void testLsColumnCount() {
    // Wide terminal, short names: several columns.
    CHECK(tx::lsColumnCount(20, 120, 10) > 1);
    // Narrow terminal: exactly one column.
    CHECK(tx::lsColumnCount(20, 8, 10) == 1);
    // Never more columns than entries.
    CHECK(tx::lsColumnCount(3, 200, 4) <= 3);
    // Degenerate inputs stay at one column.
    CHECK(tx::lsColumnCount(0, 100, 8) == 1);
    CHECK(tx::lsColumnCount(5, 100, 0) >= 1);
}

} // namespace

int main() {
    std::printf("=== LayoutPolicy tests ===\n");
    runTest("termSizeFor", testTermSizeFor);
    runTest("needsResizeOnFirstOutput", testNeedsResizeOnFirstOutput);
    runTest("lsColumnCount", testLsColumnCount);
    if (failures) {
        std::printf("FAILED: %d check(s)\n", failures);
        return 1;
    }
    std::printf("ALL PASSED\n");
    return 0;
}
