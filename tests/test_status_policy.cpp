#include <cstdio>
#include <string>

#include "ui/StatusPolicy.h"

using namespace tx;

static int failures = 0;

static void check(bool ok, const char* name) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}

int main() {
    check(statusLabel("Shell", "TermX Virtual Shell - /home/admin", "") ==
              "shell \xc2\xb7 /home/admin",
          "built-in shell shows lowercase protocol and logical path only");

    check(statusLabel("Shell", "TermX Virtual Shell - /home/admin/a/b", "") ==
              "shell \xc2\xb7 /home/admin/a/b",
          "nested shell path is kept intact");

    check(statusLabel("Shell", "TermX Virtual Shell - ", "") ==
              "shell \xc2\xb7 /",
          "empty shell status falls back to root path");

    check(statusLabel("SSH", "connected", "10.40.21.2") ==
              "ssh \xc2\xb7 10.40.21.2",
          "network protocols show host instead of status text");

    check(statusLabel("Telnet", "", "") == "telnet \xc2\xb7 -",
          "missing host falls back to a dash");

    check(statusLabel("", "", "") == "session \xc2\xb7 -",
          "empty protocol name falls back to session");

    if (failures) {
        std::printf("\n%d status policy test(s) failed.\n", failures);
        return 1;
    }
    std::printf("\nAll status policy tests passed.\n");
    return 0;
}
