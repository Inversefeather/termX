#include <windows.h>

#include <cstdio>
#include <string>

#include "core/Types.h"
#include "protocols/VirtualShellProtocol.h"
#include "protocols/ShellProtocol.h"

using namespace tx;

static int failures = 0;

static void check(bool ok, const char* name) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}

static std::string drain(Protocol& p) {
    std::string out;
    char buf[4096];
    for (int i = 0; i < 100; ++i) {
        const int n = p.readSome(buf, sizeof(buf), 10);
        if (n > 0) out.append(buf, static_cast<size_t>(n));
        else if (n < 0) break;
        else if (i > 2) break;
    }
    return out;
}

static void sendLine(Protocol& p, const std::string& line) {
    const std::string data = line + "\r";
    p.writeAll(data.data(), data.size());
}

int main() {
    SessionProfile p;
    p.protocol = ProtocolType::Shell;
    p.shellPath.clear();
    p.workingDir.clear();

    auto builtIn = makeProtocolFor(p);
    check(dynamic_cast<VirtualShellProtocol*>(builtIn.get()) != nullptr,
          "empty shell path selects built-in virtual shell");

    p.shellPath = "C:\\Windows\\System32\\cmd.exe";
    auto external = makeProtocolFor(p);
    check(dynamic_cast<ShellProtocol*>(external.get()) != nullptr,
          "explicit shell path still selects external backend");

    p.shellPath.clear();
    auto shell = makeProtocolFor(p);
    std::string err;
    const bool connected = shell && shell->connect(p, err);
    check(connected, ("virtual shell connect: " + err).c_str());
    if (!connected) return failures;

    const std::string banner = drain(*shell);
    check(banner.find("built-in, no cmd.exe") == std::string::npos &&
          banner.find("Real path:") == std::string::npos,
          "virtual shell starts with no banner text");
    check(banner.find("Microsoft Windows") == std::string::npos,
          "virtual shell never prints cmd.exe banner");
    check(banner.find("/home/") != std::string::npos,
          "prompt maps user profile to /home/<user>");

    sendLine(*shell, "pwd");
    const std::string pwdOut = drain(*shell);
    check(pwdOut.find("/home/") != std::string::npos,
          "pwd reports the logical user-home path");

    sendLine(*shell, "echo termx-ok");
    const std::string echoOut = drain(*shell);
    check(echoOut.find("termx-ok") != std::string::npos,
          "echo command roundtrips through virtual shell");

    sendLine(*shell, "help");
    const std::string helpOut = drain(*shell);
    check(helpOut.find("cd [path|~|-]") != std::string::npos,
          "help lists built-in commands");

    sendLine(*shell, "mkdir termx-ls-test");
    drain(*shell);
    sendLine(*shell, "touch termx-ls-test/a");
    drain(*shell);
    sendLine(*shell, "touch termx-ls-test/very-long-name");
    drain(*shell);
    sendLine(*shell, "ls termx-ls-test");
    const std::string lsOut = drain(*shell);
    const size_t shortName = lsOut.find("a  ");
    const size_t longName = (shortName == std::string::npos)
        ? std::string::npos : lsOut.find("very-long-name", shortName);
    check(shortName != std::string::npos &&
          longName != std::string::npos && longName > shortName + 1,
          "ls pads columns so names align like Linux");
    sendLine(*shell, "rm termx-ls-test/a");
    drain(*shell);
    sendLine(*shell, "rm termx-ls-test/very-long-name");
    drain(*shell);
    sendLine(*shell, "rmdir termx-ls-test");
    drain(*shell);

    sendLine(*shell, "exit");
    drain(*shell);
    char buf[64];
    check(shell->readSome(buf, sizeof(buf), 100) == -1,
          "exit closes the virtual shell");

    std::printf("\n%d failure(s)\n", failures);
    return failures;
}
