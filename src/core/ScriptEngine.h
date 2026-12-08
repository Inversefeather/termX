#pragma once

#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>

namespace tx {

// Script formats TermX can import. The automation model is the same for all
// of them: crt.Screen.Send / WaitForString, crt.Sleep, crt.Print. Python/VBS/
// JS/PowerShell scripts are read for their crt API calls; shell/bat/text
// scripts treat each line as a keystroke stream with @directives.
enum class ScriptFormat {
    Python,
    VBScript,
    JavaScript,
    Shell,
    Batch,
    PowerShell,
    Text
};

ScriptFormat detectScriptFormat(const std::string& path);
const char* scriptFormatName(ScriptFormat f);

struct ScriptStep {
    enum class Kind { Send, WaitForString, Sleep, Print };
    Kind kind = Kind::Send;
    std::string text;      // payload (Send text / wait needle / print message)
    int timeoutMs = 5000;  // WaitForString timeout, Sleep duration
};

// Decode TermX script escape sequences: \r \n \t \e \xNN \\.
std::string decodeEscapes(const std::string& s);

// Parse a script source into automation steps. format-aware. Always succeeds;
// unrecognized lines are ignored rather than aborting the whole script.
std::vector<ScriptStep> parseScript(const std::string& src, ScriptFormat fmt,
                                    std::string& err);

// Pure matching helper used by WaitForString: find needle at/after `pos`.
// Returns the position just past the match, or std::string::npos.
std::string::size_type findConsume(const std::string& capture,
                                   std::string::size_type pos,
                                   const std::string& needle);

// Thread-safe rolling capture of everything written to a terminal, used by the
// script engine's WaitForString to synchronize on screen echo like SecureCRT.
class ScriptCapture {
public:
    void append(const std::string& text);
    // Wait until `needle` appears in new output or timeout elapses.
    // Consumes output up to and including the match on success.
    bool waitFor(const std::string& needle, int timeoutMs);
    void clear();
    std::string snapshot() const;

private:
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::string buf_;
    std::string::size_type pos_ = 0;
};

} // namespace tx
