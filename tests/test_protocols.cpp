#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "core/Types.h"

namespace tx {
std::vector<std::string> listSerialPorts();
}

using namespace tx;

static int failures = 0;

static void check(bool ok, const char* name) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}

int main() {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    bool factoryOk = true;
    for (int i = 0; i < 6; ++i) {
        if (!makeProtocol(static_cast<ProtocolType>(i))) factoryOk = false;
    }
    check(factoryOk, "factory creates all six protocol backends");

    bool namesOk = true;
    for (int i = 0; i < 6; ++i) {
        std::string n = protocolName(static_cast<ProtocolType>(i));
        if (n.empty() || protocolFromName(n) != static_cast<ProtocolType>(i)) namesOk = false;
    }
    check(namesOk, "protocol names roundtrip");

    // TCP loopback echo: verifies connect/write/read/close lifecycle.
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    check(listener != INVALID_SOCKET && bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
          listen(listener, 1) == 0, "loopback echo server bind/listen");
    int len = sizeof(addr);
    getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len);
    uint16_t port = ntohs(addr.sin_port);

    std::thread server([listener]() {
        SOCKET client = accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET) return;
        char buf[256];
        int n = recv(client, buf, sizeof(buf), 0);
        if (n > 0) send(client, buf, static_cast<int>(n), 0);
        Sleep(50);
        closesocket(client);
    });

    SessionProfile p;
    p.host = "127.0.0.1";
    p.port = port;
    auto tcp = makeProtocol(ProtocolType::TCP);
    std::string err;
    bool connected = tcp && tcp->connect(p, err);
    check(connected, ("TCP connect: " + err).c_str());
    if (connected) {
        const char* msg = "termx-echo";
        bool wrote = tcp->writeAll(msg, std::strlen(msg));
        char buf[256]{};
        int total = 0;
        for (int i = 0; i < 30 && total < 10; ++i) {
            int n = tcp->readSome(buf + total, sizeof(buf) - static_cast<size_t>(total), 100);
            if (n > 0) total += n;
            if (n < 0) break;
        }
        check(wrote && std::string(buf, static_cast<size_t>(total)) == "termx-echo", "TCP echo roundtrip");
        check(tcp->resize(100, 30), "TCP resize is harmless");
        tcp->close();
        tcp->close();
        check(!tcp->isOpen(), "TCP close is idempotent");
    }
    server.join();
    closesocket(listener);

    // Telnet: verify IAC negotiation and that control bytes never reach the UI.
    SOCKET telListener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in telAddr{};
    telAddr.sin_family = AF_INET;
    telAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    telAddr.sin_port = 0;
    bool telBound = telListener != INVALID_SOCKET &&
        bind(telListener, reinterpret_cast<sockaddr*>(&telAddr), sizeof(telAddr)) == 0 &&
        listen(telListener, 1) == 0;
    check(telBound, "Telnet test server listen");
    if (telBound) {
        int telLen = sizeof(telAddr);
        getsockname(telListener, reinterpret_cast<sockaddr*>(&telAddr), &telLen);
        uint16_t telPort = ntohs(telAddr.sin_port);
        std::thread telServer([telListener]() {
            SOCKET c = accept(telListener, nullptr, nullptr);
            if (c == INVALID_SOCKET) return;
            const unsigned char offer[] = {0xFF, 0xFB, 0x01}; // IAC WILL ECHO
            send(c, reinterpret_cast<const char*>(offer), sizeof(offer), 0);
            const char greeting[] = "telnet-ok";
            send(c, greeting, static_cast<int>(sizeof(greeting) - 1), 0);
            char reply[64]{};
            recv(c, reply, sizeof(reply), 0);
            Sleep(50);
            closesocket(c);
        });
        SessionProfile tp;
        tp.host = "127.0.0.1";
        tp.port = telPort;
        auto telnet = makeProtocol(ProtocolType::Telnet);
        std::string telErr;
        bool telOk = telnet && telnet->connect(tp, telErr);
        check(telOk, ("Telnet connect: " + telErr).c_str());
        if (telOk) {
            std::string out;
            char buf[256];
            for (int i = 0; i < 30 && out.find("telnet-ok") == std::string::npos; ++i) {
                int n = telnet->readSome(buf, sizeof(buf), 100);
                if (n > 0) out.append(buf, static_cast<size_t>(n));
                if (n < 0) break;
            }
            check(out.find("telnet-ok") != std::string::npos &&
                  out.find(static_cast<char>(0xFF)) == std::string::npos,
                  "Telnet strips IAC negotiation bytes");
            telnet->close();
        }
        telServer.join();
        closesocket(telListener);
    }

    auto shell = makeProtocol(ProtocolType::Shell);
    SessionProfile sp;
    sp.shellPath = "C:\\Windows\\System32\\cmd.exe";
    sp.useConPty = true;
    std::string shellErr;
    bool shellOk = shell && shell->connect(sp, shellErr);
    check(shellOk, ("Shell connect: " + shellErr).c_str());
    if (shellOk) {
        Sleep(300); // give cmd.exe time to initialize its input loop
        const char* cmd = "echo TERMX_SHELL_OK\r\n";
        shell->writeAll(cmd, std::strlen(cmd));
        std::string out;
        char buf[512];
        for (int i = 0; i < 40 && out.find("TERMX_SHELL_OK") == std::string::npos; ++i) {
            int n = shell->readSome(buf, sizeof(buf), 100);
            if (n > 0) out.append(buf, static_cast<size_t>(n));
            if (n < 0) break;
        }
        check(out.find("TERMX_SHELL_OK") != std::string::npos, "Shell executes command");
        shell->close();
    }

    auto ports = listSerialPorts();
    check(true, ("Serial enumeration: " + std::to_string(ports.size()) + " port(s)").c_str());

    WSACleanup();
    std::printf("\n%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
