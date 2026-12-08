#pragma once

#include <memory>
#include <string>
#include <vector>

namespace tx {

// A deliberately small VBScript interpreter for SecureCRT-style automation
// scripts. It implements the language features those scripts actually use:
//   * variables, string/number expressions, '&' concatenation
//   * Function / Sub with parameters and a return value via `name = expr`
//   * For ... Next, While ... Wend, Do While ... Loop, If ... Then ... End If
//   * built-ins: chr, asc, int, fix, rnd, randomize, len, left, right, mid,
//     ucase, lcase, trim, instr, replace, abs, sqr, cint, cstr, cdbl
//   * the crt host API: Screen.Send, Screen.WaitForString, Sleep, Print
// The host supplies the side effects, so the interpreter stays testable and
// never touches the UI or terminal directly.

struct VbsExpr;
struct VbsStmt;
using VbsExprPtr = std::shared_ptr<VbsExpr>;
using VbsStmtPtr = std::shared_ptr<VbsStmt>;

struct VbsExpr {
    enum class Kind { Number, String, Var, Call, Unary, Binary };
    Kind kind = Kind::Number;
    double number = 0;
    std::string text;                 // string literal, variable or call name
    std::string op;                   // unary / binary operator
    std::vector<VbsExprPtr> args;
    VbsExprPtr lhs;
    VbsExprPtr rhs;
};

struct VbsStmt {
    enum class Kind {
        Assign, Call, For, While, If, Function, Sub, Exit, NoOp
    };
    Kind kind = Kind::NoOp;
    std::string name;                 // assigned variable / function / sub name
    std::string callName;             // dotted call target, e.g. crt.Screen.Send
    VbsExprPtr expr;                  // rhs / condition / single argument
    std::vector<VbsExprPtr> args;     // explicit call arguments
    VbsExprPtr start, limit, step;    // For bounds
    std::string stepVar;              // For loop variable
    std::vector<std::string> params;  // Function / Sub parameters
    std::vector<VbsStmtPtr> body;
    std::vector<VbsStmtPtr> elseBody;
};

struct VbsProgram {
    std::vector<VbsStmtPtr> statements;
};

// Parse a script. Always returns a program; syntax problems are reported in
// `err` and cause false. Unrecognized statements are ignored so a newer
// SecureCRT feature does not prevent the rest of the script from running.
bool parseVbsScript(const std::string& src, VbsProgram& out, std::string& err);

// Host callbacks. Return false to abort the script immediately (user pressed
// Stop or the connection went away). `cancelled()` lets the interpreter break
// out of long loops even when a host call is idle.
struct VbsHost {
    virtual ~VbsHost() = default;
    virtual bool cancelled() const = 0;
    virtual bool send(const std::string& text) = 0;
    virtual bool waitFor(const std::string& text, int timeoutMs) = 0;
    virtual bool sleep(int ms) = 0;
    virtual bool print(const std::string& text) = 0;
};

struct VbsResult {
    bool ok = false;
    std::string error;
    long long steps = 0;
};

// Execute a parsed program. Top-level statements run first, then `Sub Main`
// if present (SecureCRT's convention). A step budget guards against runaway
// loops; the user's infinite `while 1` is stopped through VbsHost::cancelled.
VbsResult runVbsProgram(const VbsProgram& program, VbsHost& host);

// Convenience: parse then run.
VbsResult runVbsScript(const std::string& src, VbsHost& host);

} // namespace tx
