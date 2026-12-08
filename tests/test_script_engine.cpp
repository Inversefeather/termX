#include <cstdio>
#include <string>
#include <thread>

#include "core/ScriptEngine.h"
#include "ui/ReconnectPolicy.h"

using namespace tx;

static int failures = 0;
static void check(bool ok, const char* name) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}

int main() {
    // ---- format detection ----
    check(detectScriptFormat("a.py") == ScriptFormat::Python, "detect python");
    check(detectScriptFormat("a.vbs") == ScriptFormat::VBScript, "detect vbs");
    check(detectScriptFormat("a.js") == ScriptFormat::JavaScript, "detect js");
    check(detectScriptFormat("a.sh") == ScriptFormat::Shell, "detect shell");
    check(detectScriptFormat("a.bat") == ScriptFormat::Batch, "detect bat");
    check(detectScriptFormat("a.ps1") == ScriptFormat::PowerShell, "detect powershell");
    check(detectScriptFormat("note.txt") == ScriptFormat::Text, "detect text fallback");

    // ---- escape decoding ----
    check(decodeEscapes("a\\rb\\n") == "a\rb\n", "decode \\r \\n");
    check(decodeEscapes("\\e[31m") == "\x1b[31m", "decode \\e escape");
    check(decodeEscapes("\\x41") == "A", "decode \\xNN");

    // ---- python crt API parsing ----
    std::string err;
    const std::string py =
        "# a comment\r\n"
        "crt.Screen.Send(\"show version\\r\")\r\n"
        "crt.Screen.WaitForString(\"#\", 10)\r\n"
        "crt.Sleep(500)\r\n"
        "crt.Print(\"hello\")\r\n";
    auto steps = parseScript(py, ScriptFormat::Python, err);
    check(steps.size() == 4, "python yields four steps");
    check(steps[0].kind == ScriptStep::Kind::Send && steps[0].text == "show version\r",
          "python Send payload decoded");
    check(steps[1].kind == ScriptStep::Kind::WaitForString &&
          steps[1].text == "#" && steps[1].timeoutMs == 10000,
          "python WaitForString needle + seconds timeout");
    check(steps[2].kind == ScriptStep::Kind::Sleep && steps[2].timeoutMs == 500,
          "python Sleep milliseconds");
    check(steps[3].kind == ScriptStep::Kind::Print && steps[3].text == "hello",
          "python Print payload");

    // ---- vbs crt API parsing ----
    const std::string vbs =
        "' comment\r\n"
        "crt.Screen.Send \"enable\\r\"\r\n"
        "crt.Screen.WaitForString \"Password\", 5\r\n";
    steps = parseScript(vbs, ScriptFormat::VBScript, err);
    check(steps.size() == 2, "vbs yields two steps");
    check(steps[0].kind == ScriptStep::Kind::Send && steps[0].text == "enable\r",
          "vbs Send payload");
    check(steps[1].kind == ScriptStep::Kind::WaitForString && steps[1].text == "Password",
          "vbs WaitForString payload");

    // ---- shell line mode ----
    const std::string sh =
        "#!/bin/sh\n"
        "# comment\n"
        "echo hi\n"
        "# @wait ready\n"
        "# @sleep 100\n"
        "ls -la\n";
    steps = parseScript(sh, ScriptFormat::Shell, err);
    check(steps.size() == 4, "shell ignores shebang and comment");
    check(steps[0].kind == ScriptStep::Kind::Send && steps[0].text == "echo hi",
          "shell line becomes Send");
    check(steps[1].kind == ScriptStep::Kind::WaitForString && steps[1].text == "ready",
          "shell @wait directive");
    check(steps[2].kind == ScriptStep::Kind::Sleep && steps[2].timeoutMs == 100,
          "shell @sleep directive");
    check(steps[3].kind == ScriptStep::Kind::Send && steps[3].text == "ls -la",
          "shell trailing command becomes Send");

    // ---- bat line mode ----
    const std::string bat = "@echo off\nREM note\ndir\n";
    steps = parseScript(bat, ScriptFormat::Batch, err);
    check(steps.size() == 1, "bat skips @echo off and REM comments");
    check(steps[0].kind == ScriptStep::Kind::Send && steps[0].text == "dir",
          "bat command line becomes Send");

    // ---- findConsume ----
    check(findConsume("hello world", 0, "world") == 11, "findConsume past match");
    check(findConsume("hello world", 0, "missing") == std::string::npos,
          "findConsume no match");
    check(findConsume("abcabc", 3, "abc") == 6, "findConsume from offset");

    // ---- ScriptCapture wait / consume ----
    ScriptCapture cap;
    check(!cap.waitFor("prompt", 50), "capture wait times out when empty");
    cap.append("login: ");
    cap.append("password: ");
    check(cap.waitFor("password", 500), "capture wait finds echoed text");
    check(cap.snapshot() == ": ", "capture consumes text up to the match");
    cap.append("welcome#");
    check(cap.waitFor("welcome#", 500), "capture wait after new append");

    // ---- reconnect policy ----
    check(reusePasswordOnReconnect(true), "saved password is reused on reconnect");
    check(!reusePasswordOnReconnect(false), "unsaved password is dropped on reconnect");
    check(linkLostStatus().find("回车") != std::string::npos,
          "link-lost status mentions Enter");
    check(linkLostNotice().find("标签") != std::string::npos,
          "link-lost notice mentions same tab");

    if (failures) {
        std::printf("\n%d script engine test(s) failed.\n", failures);
        return 1;
    }
    std::printf("\nAll script engine tests passed.\n");
    return 0;
}
