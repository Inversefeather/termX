// Chunk-safe UTF-8/GBK decoding and input tests.
// Kept in the repository permanently; CMake picks up tests/*.cpp automatically.
#include "core/StringUtil.h"

#include <cstdio>
#include <string>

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

void testStrictUtf8() {
    CHECK(tx::isValidUtf8(""));
    CHECK(tx::isValidUtf8("plain ascii"));
    CHECK(tx::isValidUtf8("\xE4\xB8\xAD\xE6\x96\x87")); // 中文
    CHECK(tx::isValidUtf8("\xF0\x9F\x98\x80"));          // 😀
    CHECK(!tx::isValidUtf8("\xC3"));                     // truncated
    CHECK(!tx::isValidUtf8("\x80"));                     // stray continuation
    CHECK(!tx::isValidUtf8("\xED\xA0\x80"));             // UTF-16 surrogate
    CHECK(!tx::isValidUtf8("\xC0\xAF"));                 // overlong encoding
}

void testSplitUtf8Output() {
    const std::string cn = "\xE4\xB8\xAD\xE6\x96\x87"; // 中文
    tx::StreamDecoder d("utf-8");
    std::string out;
    for (size_t i = 0; i < cn.size(); ++i)
        out += d.decode(cn.substr(i, 1));
    out += d.flush();
    CHECK(out == cn);
    CHECK(!d.prefersGbk());
}

void testSplitGbkOutput() {
    const std::string gbk("\xD6\xD0\xCE\xC4"); // 中文 in CP936
    const std::string utf8("\xE4\xB8\xAD\xE6\x96\x87");

    tx::StreamDecoder forced("gbk");
    std::string out = forced.decode(gbk.substr(0, 3));
    out += forced.decode(gbk.substr(3));
    CHECK(out == utf8);
    CHECK(forced.flush().empty());
    CHECK(forced.prefersGbk());

    // Session configured as UTF-8 but the peer actually sends GBK.
    tx::StreamDecoder fallback("utf-8");
    std::string detected = fallback.decode(gbk.substr(0, 1));
    detected += fallback.decode(gbk.substr(1));
    detected += fallback.flush();
    CHECK(detected == utf8);
    CHECK(fallback.prefersGbk());
}

void testAutoDetection() {
    tx::StreamDecoder d("auto");
    const std::string gbk("\xD6\xD0\xCE\xC4");
    CHECK(d.decode(gbk.substr(0, 2)) == "\xE4\xB8\xAD");
    CHECK(d.decode(gbk.substr(2)) == "\xE6\x96\x87");
    CHECK(d.prefersGbk());
}

void testEncodeForSession() {
    const std::string utf8 = "\xE4\xB8\xAD\xE6\x96\x87";
    CHECK(tx::encodeForSession(utf8, "utf-8") == utf8);
    CHECK(tx::encodeForSession(utf8, "gbk") == std::string("\xD6\xD0\xCE\xC4", 4));
    CHECK(tx::encodeForSession(utf8, "auto", true) ==
          std::string("\xD6\xD0\xCE\xC4", 4));
    CHECK(tx::encodeForSession("hello", "gbk") == "hello");
}

void testSurrogateInput() {
    tx::Utf16Input in;
    CHECK(in.feed(0xD83D).empty());                      // high surrogate waits
    CHECK(in.feed(0xDE00) == "\xF0\x9F\x98\x80");        // 😀 as one UTF-8 char
    CHECK(in.feed(0x4E2D) == "\xE4\xB8\xAD");            // 中
    CHECK(in.feed(0xDC00) == "\xEF\xBF\xBD");            // lone low surrogate
    CHECK(in.feed(0x0041) == "A");
}

void testFlushIncompleteTail() {
    tx::StreamDecoder d("utf-8");
    CHECK(d.decode("\xE4\xB8").empty());
    CHECK(d.flush() == "\xEF\xBF\xBD");                  // U+FFFD, no byte lost
}

} // namespace

int main() {
    runTest("严格 UTF-8 校验 (strict UTF-8)", testStrictUtf8);
    runTest("跨读取分片的 UTF-8 输出", testSplitUtf8Output);
    runTest("跨读取分片的 GBK 输出", testSplitGbkOutput);
    runTest("编码自动探测", testAutoDetection);
    runTest("按会话编码发送输入", testEncodeForSession);
    runTest("WM_CHAR 代理对输入", testSurrogateInput);
    runTest("流结束时冲刷残字节", testFlushIncompleteTail);

    if (failures == 0) {
        std::printf("\nAll tests passed.\n");
        return 0;
    }
    std::printf("\n%d check(s) failed.\n", failures);
    return 1;
}
