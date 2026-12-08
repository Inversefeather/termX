#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "core/ScriptEngine.h"
#include "core/StringUtil.h"
#include "core/VbsScript.h"

using namespace tx;

static int failures = 0;
static void check(bool ok, const char* name) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}

class RecordingHost final : public VbsHost {
public:
    bool cancelled() const override { return cancel; }
    bool send(const std::string& text) override {
        ++sends;
        log.push_back("S:" + text);
        if (cancelAfter > 0 && sends >= cancelAfter) cancel = true;
        return !cancel;
    }
    bool waitFor(const std::string& text, int timeoutMs) override {
        log.push_back("W:" + text + "/" + std::to_string(timeoutMs));
        return !cancel;
    }
    bool sleep(int ms) override {
        log.push_back("P:" + std::to_string(ms));
        return !cancel;
    }
    bool print(const std::string& text) override {
        log.push_back("O:" + text);
        return !cancel;
    }

    bool cancel = false;
    int cancelAfter = 0;
    int sends = 0;
    std::vector<std::string> log;
};

static bool hasLine(const std::vector<std::string>& log, const std::string& v) {
    for (const auto& s : log) if (s == v) return true;
    return false;
}

static std::string sourceDir() {
    const std::string f(__FILE__);
    const size_t p = f.find_last_of("\\/");
    return p == std::string::npos ? std::string(".") : f.substr(0, p);
}

// A faithful subset of the SecureCRT stress script: header, comments,
// Function with Randomize/Rnd/Int, For...Next, While...Wend, '&' concatenation
// and chr(13), WaitForString, and crt.sleep.
static const char* kScriptSubset = R"VBS(#$language = "VBScript"
#$interface = "1.0"
crt.Screen.Synchronous = True
' a comment that must be ignored
Public Function GetRandNumber(min, max)
	Randomize
	GetRandNumber = Int((max-min+1)*Rnd+min)
End Function
Sub Main
  while 1
    crt.Screen.Send "end" & chr(13)
    crt.Screen.WaitForString "# "
    for x=1 to 3
      crt.Screen.Send "policy move "&x&" after "&GetRandNumber(5, 500) &chr(13)
      crt.Screen.WaitForString "# "
    next
    crt.sleep 60000
    exit while
  Wend
End Sub
)VBS";

int main() {
    // ---- parse ----
    VbsProgram program;
    std::string err;
    check(parseVbsScript(kScriptSubset, program, err), "parse SecureCRT VBScript subset");
    check(err.empty(), "parse reports no error");
    check(program.statements.size() == 3, "header/comments ignored, 3 top-level statements");

    // ---- loops, function calls, concatenation, chr(13) ----
    RecordingHost host;
    const VbsResult r = runVbsProgram(program, host);
    check(r.ok, "script runs to completion");
    check(host.sends == 4, "1 initial Send + 3 For-loop Sends");
    check(hasLine(host.log, "S:end\r"), "Send with & chr(13) becomes CR-terminated command");
    check(hasLine(host.log, "W:# /30000"), "WaitForString uses prompt and default timeout");
    check(hasLine(host.log, "P:60000"), "crt.sleep 60000 parsed as milliseconds");
    int moveCount = 0;
    for (const auto& line : host.log)
        if (line.compare(0, 15, "S:policy move 1") == 0 ||
            line.compare(0, 15, "S:policy move 2") == 0 ||
            line.compare(0, 15, "S:policy move 3") == 0) ++moveCount;
    check(moveCount == 3, "For variable is substituted into the sent command");

    // ---- cancellation of an infinite loop (the real script uses while 1) ----
    RecordingHost stopHost;
    stopHost.cancelAfter = 3; // the subset emits 4 Sends before `exit while`
    const VbsResult stopped = runVbsScript(kScriptSubset, stopHost);
    check(!stopped.ok && stopped.error == "script cancelled", "infinite loop is stoppable");
    check(stopHost.sends == 3, "cancel takes effect immediately");

    // ---- explicit timeout, string helpers and If ----
    const char* more = R"VBS(
x = 0
Sub Main
  crt.Screen.WaitForString "Password", 10
  If x = 0 Then
    crt.Screen.Send "hello" & vbCrLf
  Else
    crt.Screen.Send "bye"
  End If
  crt.Sleep 250
End Sub
)VBS";
    RecordingHost h2;
    check(runVbsScript(more, h2).ok, "WaitForString seconds, If/Else and vbCrLf run");
    check(hasLine(h2.log, "W:Password/10000"), "explicit 10-second timeout converted to ms");
    check(hasLine(h2.log, "S:hello\r\n"), "vbCrLf constant and If branch work");
    check(hasLine(h2.log, "P:250"), "crt.Sleep alias works");

    // ---- shared capture outlives the tab (crash regression) ----
    // TermX used to let the script thread access Tab::scriptCapture through a
    // raw pointer; closing the tab while WaitForString was in flight freed the
    // Tab and caused an access violation. The worker now owns a shared_ptr.
    std::shared_ptr<ScriptCapture> shared = std::make_shared<ScriptCapture>();
    std::shared_ptr<ScriptCapture> workerCopy = shared; // script thread's copy
    shared.reset();                                     // "tab" destroyed
    workerCopy->append("prompt> ");
    check(workerCopy->waitFor("prompt", 200), "captured output survives owner destruction");
    check(workerCopy->snapshot() == "> ", "surviving capture still consumes matches");

    // ---- the actual user-supplied script, read through its wide path ----
    const std::string utf8Path = sourceDir() + "/../稳定性抖动脚本.vbs";
    const std::wstring widePath = utf8ToWide(utf8Path);
    FILE* fp = widePath.empty() ? nullptr : _wfopen(widePath.c_str(), L"rb");
    if (fp) {
        std::fseek(fp, 0, SEEK_END);
        const long len = std::ftell(fp);
        std::rewind(fp);
        std::string src(len > 0 ? static_cast<size_t>(len) : 0, '\0');
        if (len > 0) std::fread(&src[0], 1, src.size(), fp);
        std::fclose(fp);
        VbsProgram real;
        std::string realErr;
        const bool parsed = parseVbsScript(src, real, realErr);
        check(parsed, "actual 稳定性抖动脚本.vbs parses");
        if (parsed) {
            check(real.statements.size() >= 3, "actual script has Function, Sub and property line");
            RecordingHost realHost;
            realHost.cancelAfter = 8;
            const VbsResult realResult = runVbsProgram(real, realHost);
            check(realHost.sends == 8 && realResult.error == "script cancelled",
                  "actual script executes Send/WaitForString and stops on cancel");
            bool sawPrompt = false, sawCpu = false;
            for (const auto& line : realHost.log) {
                if (line == "W:# /30000") sawPrompt = true;
                if (line == "S:show cpu usage\r") sawCpu = true;
            }
            check(sawPrompt, "actual script waits for the '#' prompt");
            check(sawCpu, "actual script sends 'show cpu usage' with CR");
        }
    } else {
        std::printf("[SKIP] actual 稳定性抖动脚本.vbs not found next to source tree\n");
    }

    if (failures) {
        std::printf("\n%d VBScript interpreter test(s) failed.\n", failures);
        return 1;
    }
    std::printf("\nAll VBScript interpreter tests passed.\n");
    return 0;
}
