#include "VbsScript.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <map>
#include <random>
#include <sstream>

namespace tx {
namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool startsWithWord(const std::string& l, const char* word) {
    const std::string w(word);
    return l.compare(0, w.size(), w) == 0 &&
           (l.size() == w.size() || std::isspace(static_cast<unsigned char>(l[w.size()])) ||
            l[w.size()] == '(');
}

// Remove a trailing VBScript comment, but never inside a quoted string.
std::string stripComment(const std::string& line) {
    bool inStr = false;
    for (size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '"') {
            if (inStr && i + 1 < line.size() && line[i + 1] == '"') { ++i; continue; }
            inStr = !inStr;
            continue;
        }
        if (!inStr && line[i] == '\'') return line.substr(0, i);
    }
    return line;
}

// Top-level comma split (ignores commas inside quotes and parentheses).
std::vector<std::string> splitArgs(const std::string& s) {
    std::vector<std::string> out;
    int depth = 0;
    bool inStr = false;
    size_t begin = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"') {
            if (inStr && i + 1 < s.size() && s[i + 1] == '"') { ++i; continue; }
            inStr = !inStr;
        } else if (!inStr) {
            if (c == '(') ++depth;
            else if (c == ')' && depth > 0) --depth;
            else if (c == ',' && depth == 0) {
                out.push_back(trim(s.substr(begin, i - begin)));
                begin = i + 1;
            }
        }
    }
    const std::string last = trim(s.substr(begin));
    if (!last.empty() || !out.empty()) out.push_back(last);
    return out;
}

// Locate an assignment '=' that is not part of a comparison or a string.
size_t topLevelAssign(const std::string& s) {
    int depth = 0;
    bool inStr = false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"') {
            if (inStr && i + 1 < s.size() && s[i + 1] == '"') { ++i; continue; }
            inStr = !inStr;
        } else if (!inStr) {
            if (c == '(') ++depth;
            else if (c == ')' && depth > 0) --depth;
            else if (c == '=' && depth == 0) return i;
        }
    }
    return std::string::npos;
}

bool isDottedIdent(const std::string& s, size_t& end) {
    if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_'))
        return false;
    size_t i = 0;
    while (i < s.size()) {
        const char c = s[i];
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.') { ++i; continue; }
        break;
    }
    end = i;
    return true;
}

// ------------------------------------------------------------- expressions

class ExprParser {
public:
    explicit ExprParser(std::string s) : s_(std::move(s)) {}

    VbsExprPtr parse() {
        auto lhs = concat();
        skip();
        std::string op;
        if (p_ < s_.size()) {
            const char c = s_[p_];
            if (c == '=') { op = "="; ++p_; }
            else if (c == '<' && p_ + 1 < s_.size() &&
                     (s_[p_ + 1] == '>' || s_[p_ + 1] == '=')) {
                op = s_[p_ + 1] == '>' ? "<>" : "<="; p_ += 2;
            } else if (c == '>' && p_ + 1 < s_.size() && s_[p_ + 1] == '=') {
                op = ">="; p_ += 2;
            } else if (c == '<') { op = "<"; ++p_; }
            else if (c == '>') { op = ">"; ++p_; }
            else if (c == '!' && p_ + 1 < s_.size() && s_[p_ + 1] == '=') {
                op = "!="; p_ += 2;
            }
        }
        if (op.empty()) return lhs;
        auto rhs = concat();
        auto n = std::make_shared<VbsExpr>();
        n->kind = VbsExpr::Kind::Binary; n->op = op; n->lhs = lhs; n->rhs = rhs;
        return n;
    }

private:
    std::string s_;
    size_t p_ = 0;

    void skip() {
        while (p_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[p_]))) ++p_;
    }
    bool eat(char c) {
        skip();
        if (p_ < s_.size() && s_[p_] == c) { ++p_; return true; }
        return false;
    }
    bool peekWord(const char* w) {
        skip();
        const std::string word(w);
        if (s_.compare(p_, word.size(), word) != 0) return false;
        const size_t after = p_ + word.size();
        return after >= s_.size() ||
               (!std::isalnum(static_cast<unsigned char>(s_[after])) && s_[after] != '_');
    }

    VbsExprPtr concat() {
        auto lhs = add();
        for (;;) {
            if (!eat('&')) break;
            auto rhs = add();
            auto n = std::make_shared<VbsExpr>();
            n->kind = VbsExpr::Kind::Binary; n->op = "&"; n->lhs = lhs; n->rhs = rhs;
            lhs = n;
        }
        return lhs;
    }
    VbsExprPtr add() {
        auto lhs = mul();
        for (;;) {
            skip();
            if (p_ >= s_.size() || (s_[p_] != '+' && s_[p_] != '-')) break;
            const std::string op(1, s_[p_++]);
            auto rhs = mul();
            auto n = std::make_shared<VbsExpr>();
            n->kind = VbsExpr::Kind::Binary; n->op = op; n->lhs = lhs; n->rhs = rhs;
            lhs = n;
        }
        return lhs;
    }
    VbsExprPtr mul() {
        auto lhs = unary();
        for (;;) {
            skip();
            if (p_ >= s_.size()) break;
            std::string op;
            if (s_[p_] == '*') op = "*";
            else if (s_[p_] == '/') op = "/";
            else if (s_[p_] == '\\') op = "\\";
            else if (peekWord("mod")) { op = "mod"; p_ += 3; }
            else break;
            auto rhs = unary();
            auto n = std::make_shared<VbsExpr>();
            n->kind = VbsExpr::Kind::Binary; n->op = op; n->lhs = lhs; n->rhs = rhs;
            lhs = n;
        }
        return lhs;
    }
    VbsExprPtr unary() {
        skip();
        if (p_ < s_.size() && (s_[p_] == '-' || s_[p_] == '+')) {
            const std::string op(1, s_[p_++]);
            auto n = std::make_shared<VbsExpr>();
            n->kind = VbsExpr::Kind::Unary; n->op = op; n->lhs = unary();
            return n;
        }
        if (peekWord("not")) {
            p_ += 3;
            auto n = std::make_shared<VbsExpr>();
            n->kind = VbsExpr::Kind::Unary; n->op = "not"; n->lhs = unary();
            return n;
        }
        return primary();
    }
    VbsExprPtr primary() {
        skip();
        if (p_ >= s_.size()) {
            auto n = std::make_shared<VbsExpr>();
            n->kind = VbsExpr::Kind::Number;
            return n;
        }
        // &H1F hexadecimal literal.
        if (s_[p_] == '&' && p_ + 1 < s_.size() && (s_[p_ + 1] == 'h' || s_[p_ + 1] == 'H')) {
            p_ += 2;
            const size_t b = p_;
            while (p_ < s_.size() && std::isxdigit(static_cast<unsigned char>(s_[p_]))) ++p_;
            auto n = std::make_shared<VbsExpr>();
            n->kind = VbsExpr::Kind::Number;
            n->number = static_cast<double>(std::strtoll(s_.substr(b, p_ - b).c_str(), nullptr, 16));
            return n;
        }
        if (std::isdigit(static_cast<unsigned char>(s_[p_])) || s_[p_] == '.') {
            const size_t b = p_;
            while (p_ < s_.size() &&
                   (std::isdigit(static_cast<unsigned char>(s_[p_])) || s_[p_] == '.' ||
                    s_[p_] == 'e' || s_[p_] == 'E' ||
                    ((s_[p_] == '+' || s_[p_] == '-') && p_ > b &&
                     (s_[p_ - 1] == 'e' || s_[p_ - 1] == 'E')))) ++p_;
            auto n = std::make_shared<VbsExpr>();
            n->kind = VbsExpr::Kind::Number;
            n->number = std::strtod(s_.substr(b, p_ - b).c_str(), nullptr);
            return n;
        }
        if (s_[p_] == '"') {
            ++p_;
            std::string res;
            while (p_ < s_.size()) {
                if (s_[p_] == '"') {
                    if (p_ + 1 < s_.size() && s_[p_ + 1] == '"') { res.push_back('"'); p_ += 2; continue; }
                    ++p_;
                    break;
                }
                res.push_back(s_[p_++]);
            }
            auto n = std::make_shared<VbsExpr>();
            n->kind = VbsExpr::Kind::String; n->text = res;
            return n;
        }
        if (s_[p_] == '(') {
            ++p_;
            auto inner = concat();
            eat(')');
            return inner;
        }
        size_t end = 0;
        if (isDottedIdent(s_.substr(p_), end)) {
            std::string name = s_.substr(p_, end);
            p_ += end;
            const std::string lname = lower(name);
            if (lname == "true" || lname == "false") {
                auto n = std::make_shared<VbsExpr>();
                n->kind = VbsExpr::Kind::Number; n->number = (lname == "true") ? -1 : 0;
                return n;
            }
            if (lname == "vbcr" || lname == "vbcrlf" || lname == "vblf" || lname == "vbtab") {
                auto n = std::make_shared<VbsExpr>();
                n->kind = VbsExpr::Kind::String;
                n->text = lname == "vbcr" ? "\r" : lname == "vblf" ? "\n" :
                          lname == "vbcrlf" ? "\r\n" : "\t";
                return n;
            }
            if (lname == "empty" || lname == "null") {
                auto n = std::make_shared<VbsExpr>();
                n->kind = VbsExpr::Kind::String;
                return n;
            }
            std::vector<VbsExprPtr> args;
            skip();
            if (p_ < s_.size() && s_[p_] == '(') {
                ++p_;
                const size_t b = p_;
                int depth = 1;
                bool inStr = false;
                while (p_ < s_.size() && depth > 0) {
                    if (s_[p_] == '"') { inStr = !inStr; ++p_; continue; }
                    if (!inStr && s_[p_] == '(') ++depth;
                    else if (!inStr && s_[p_] == ')') --depth;
                    if (depth > 0) ++p_;
                }
                const std::string inside = s_.substr(b, p_ - b);
                if (p_ < s_.size()) ++p_;
                for (const auto& a : splitArgs(inside)) {
                    if (!a.empty()) args.push_back(ExprParser(a).parse());
                }
            }
            auto n = std::make_shared<VbsExpr>();
            if (!args.empty() || lname == "rnd" || lname == "randomize" || lname == "timer" ||
                lname == "now") {
                n->kind = VbsExpr::Kind::Call; n->text = name; n->args = args;
            } else {
                n->kind = VbsExpr::Kind::Var; n->text = name;
            }
            return n;
        }
        ++p_;
        auto n = std::make_shared<VbsExpr>();
        n->kind = VbsExpr::Kind::Number;
        return n;
    }
};

VbsExprPtr parseExpr(const std::string& s) { return ExprParser(s).parse(); }

// -------------------------------------------------------------- statements

bool isStop(const std::string& l, const char* word) {
    return lower(l) == word;
}

std::vector<VbsStmtPtr> parseBlock(const std::vector<std::string>& lines,
                                   size_t& pos,
                                   bool (*stop)(const std::string&));

VbsStmtPtr parseStatement(const std::vector<std::string>& lines, size_t& pos) {
    const std::string raw = trim(stripComment(lines[pos]));
    const std::string l = lower(raw);

    if (l.empty()) { ++pos; return nullptr; }

    // Block openers. Each consumes its terminator before returning.
    if (startsWithWord(l, "for")) {
        const size_t eq = raw.find('=');
        if (eq == std::string::npos) { ++pos; return nullptr; }
        const std::string var = trim(raw.substr(3, eq - 3));
        const std::string rest = trim(raw.substr(eq + 1));
        const std::string lr = lower(rest);
        const size_t to = lr.find(" to ");
        if (to == std::string::npos) { ++pos; return nullptr; }
        VbsExprPtr start = parseExpr(rest.substr(0, to));
        const std::string tail = trim(rest.substr(to + 4));
        const size_t sp = lower(tail).find(" step ");
        VbsExprPtr limit = parseExpr(sp == std::string::npos ? tail : tail.substr(0, sp));
        VbsExprPtr stepExpr = sp == std::string::npos ? nullptr :
                              parseExpr(tail.substr(sp + 6));
        auto s = std::make_shared<VbsStmt>();
        s->kind = VbsStmt::Kind::For; s->stepVar = var;
        s->start = start; s->limit = limit; s->step = stepExpr;
        ++pos;
        s->body = parseBlock(lines, pos, [](const std::string& x) { return isStop(x, "next"); });
        if (pos < lines.size()) ++pos; // consume Next
        return s;
    }
    if (startsWithWord(l, "while")) {
        auto s = std::make_shared<VbsStmt>();
        s->kind = VbsStmt::Kind::While;
        s->expr = parseExpr(raw.substr(5));
        ++pos;
        s->body = parseBlock(lines, pos, [](const std::string& x) { return isStop(x, "wend"); });
        if (pos < lines.size()) ++pos; // consume Wend
        return s;
    }
    if (startsWithWord(l, "do while")) {
        auto s = std::make_shared<VbsStmt>();
        s->kind = VbsStmt::Kind::While;
        s->expr = parseExpr(raw.substr(8));
        ++pos;
        s->body = parseBlock(lines, pos, [](const std::string& x) { return isStop(x, "loop"); });
        if (pos < lines.size()) ++pos; // consume Loop
        return s;
    }
    if (startsWithWord(l, "if") && l.find(" then") != std::string::npos) {
        const size_t thenPos = lower(raw).find(" then");
        const std::string cond = trim(raw.substr(2, thenPos - 2));
        const std::string after = trim(raw.substr(thenPos + 5));
        auto s = std::make_shared<VbsStmt>();
        s->kind = VbsStmt::Kind::If; s->expr = parseExpr(cond);
        ++pos;
        if (!after.empty()) {
            // Single-line If: treat the remainder as one statement.
            std::vector<std::string> one{after};
            size_t p = 0;
            if (auto inner = parseStatement(one, p)) s->body.push_back(inner);
        } else {
            s->body = parseBlock(lines, pos, [](const std::string& x) {
                return isStop(x, "else") || isStop(x, "end if");
            });
            if (pos < lines.size() && isStop(trim(lines[pos]), "else")) {
                ++pos;
                s->elseBody = parseBlock(lines, pos, [](const std::string& x) {
                    return isStop(x, "end if");
                });
            }
            if (pos < lines.size()) ++pos; // consume End If
        }
        return s;
    }
    if (startsWithWord(l, "public function") || startsWithWord(l, "function")) {
        const size_t sp = l.find(' ');
        const std::string head = raw.substr(l.find(' ') + 1);
        auto s = std::make_shared<VbsStmt>();
        s->kind = VbsStmt::Kind::Function;
        const size_t par = head.find('(');
        s->name = trim(par == std::string::npos ? head : head.substr(0, par));
        if (par != std::string::npos) {
            const size_t close = head.rfind(')');
            const std::string params = close == std::string::npos
                ? head.substr(par + 1) : head.substr(par + 1, close - par - 1);
            for (auto& p : splitArgs(params)) if (!p.empty()) s->params.push_back(p);
        }
        (void)sp;
        ++pos;
        s->body = parseBlock(lines, pos, [](const std::string& x) {
            return isStop(x, "end function");
        });
        if (pos < lines.size()) ++pos;
        return s;
    }
    if (startsWithWord(l, "public sub") || startsWithWord(l, "sub")) {
        const std::string head = raw.substr(l.find(' ') + 1);
        auto s = std::make_shared<VbsStmt>();
        s->kind = VbsStmt::Kind::Sub;
        const size_t par = head.find('(');
        s->name = trim(par == std::string::npos ? head : head.substr(0, par));
        if (par != std::string::npos) {
            const size_t close = head.rfind(')');
            const std::string params = close == std::string::npos
                ? head.substr(par + 1) : head.substr(par + 1, close - par - 1);
            for (auto& p : splitArgs(params)) if (!p.empty()) s->params.push_back(p);
        }
        ++pos;
        s->body = parseBlock(lines, pos, [](const std::string& x) {
            return isStop(x, "end sub");
        });
        if (pos < lines.size()) ++pos;
        return s;
    }

    // Stray block terminators are harmless at top level.
    if (isStop(l, "next") || isStop(l, "wend") || isStop(l, "loop") ||
        isStop(l, "end if") || isStop(l, "else") || isStop(l, "end sub") ||
        isStop(l, "end function")) { ++pos; return nullptr; }

    if (startsWithWord(l, "exit")) {
        auto s = std::make_shared<VbsStmt>();
        s->kind = VbsStmt::Kind::Exit;
        s->name = raw.substr(4);
        ++pos;
        return s;
    }

    // Assignment: `name = expr`. Dotted names (crt.Screen.Synchronous) are
    // accepted and simply stored, which makes property assignments no-ops.
    const size_t eq = topLevelAssign(raw);
    if (eq != std::string::npos && eq > 0) {
        size_t end = 0;
        if (isDottedIdent(trim(raw.substr(0, eq)), end)) {
            auto s = std::make_shared<VbsStmt>();
            s->kind = VbsStmt::Kind::Assign;
            s->name = trim(raw.substr(0, eq));
            s->expr = parseExpr(raw.substr(eq + 1));
            ++pos;
            return s;
        }
    }

    // Call statement: `crt.Screen.Send "text" & chr(13)`.
    {
        size_t end = 0;
        if (isDottedIdent(raw, end)) {
            auto s = std::make_shared<VbsStmt>();
            s->kind = VbsStmt::Kind::Call;
            s->callName = raw.substr(0, end);
            const std::string rest = trim(raw.substr(end));
            if (!rest.empty() && rest[0] == '(') {
                const size_t close = rest.rfind(')');
                const std::string inside = close == std::string::npos
                    ? rest.substr(1) : rest.substr(1, close - 1);
                for (auto& a : splitArgs(inside)) if (!a.empty()) s->args.push_back(parseExpr(a));
            } else if (!rest.empty()) {
                for (auto& a : splitArgs(rest)) if (!a.empty()) s->args.push_back(parseExpr(a));
            }
            ++pos;
            return s;
        }
    }

    ++pos;
    return nullptr;
}

std::vector<VbsStmtPtr> parseBlock(const std::vector<std::string>& lines,
                                   size_t& pos,
                                   bool (*stop)(const std::string&)) {
    std::vector<VbsStmtPtr> out;
    while (pos < lines.size()) {
        const std::string cur = trim(stripComment(lines[pos]));
        if (stop(lower(cur))) break;
        const size_t before = pos;
        if (auto s = parseStatement(lines, pos)) out.push_back(s);
        if (pos == before) ++pos; // defensive: never spin on an unparsed line
    }
    return out;
}

std::vector<std::string> splitLines(const std::string& src) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= src.size()) {
        size_t nl = src.find('\n', start);
        std::string line = src.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (start == 0 && line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) line.erase(0, 3);
        lines.push_back(line);
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return lines;
}

// ----------------------------------------------------------------- runtime

struct Value {
    bool isStr = false;
    std::string s;
    double n = 0;

    static Value str(std::string v) { Value x; x.isStr = true; x.s = std::move(v); return x; }
    static Value num(double v) { Value x; x.n = v; return x; }
};

std::string numToString(double v) {
    if (std::isfinite(v) && v == std::floor(v) && std::fabs(v) < 1e15)
        return std::to_string(static_cast<long long>(v));
    std::ostringstream os;
    os << std::setprecision(15) << v;
    return os.str();
}

std::string asText(const Value& v) { return v.isStr ? v.s : numToString(v.n); }
double asNum(const Value& v) {
    if (!v.isStr) return v.n;
    return std::strtod(v.s.c_str(), nullptr);
}
bool truthy(const Value& v) { return v.isStr ? !v.s.empty() : v.n != 0; }

struct Proc {
    std::vector<std::string> params;
    std::vector<VbsStmtPtr> body;
    bool isFunction = false;
};

enum class Flow { Normal, ExitLoop, ExitProc };

struct Runtime {
    VbsHost& host;
    std::map<std::string, Value> vars;
    std::map<std::string, Proc> procs;
    std::string currentProc;
    std::mt19937 rng{std::random_device{}()};
    long long steps = 0;
    static constexpr long long kMaxSteps = 5000000;

    explicit Runtime(VbsHost& h) : host(h) {}

    std::string key(const std::string& name) { return lower(name); }

    Value builtin(const std::string& name, const std::vector<Value>& a) {
        const std::string l = lower(name);
        auto text = [&](size_t i) { return i < a.size() ? asText(a[i]) : std::string(); };
        auto number = [&](size_t i) { return i < a.size() ? asNum(a[i]) : 0.0; };
        if (l == "chr" || l == "chrw") {
            const int cp = static_cast<int>(number(0));
            if (cp < 0 || cp > 255) return Value::str("");
            return Value::str(std::string(1, static_cast<char>(cp)));
        }
        if (l == "asc") return Value::num(text(0).empty() ? 0 : static_cast<unsigned char>(text(0)[0]));
        if (l == "int") return Value::num(std::floor(number(0)));
        if (l == "fix") return Value::num(std::trunc(number(0)));
        if (l == "abs") return Value::num(std::fabs(number(0)));
        if (l == "sqr") return Value::num(std::sqrt(number(0)));
        if (l == "cint" || l == "clng" || l == "cdbl" || l == "csng")
            return Value::num(number(0));
        if (l == "cstr") return Value::str(text(0));
        if (l == "isnumeric") return Value::num(!text(0).empty() &&
            std::strtod(text(0).c_str(), nullptr) != 0.0 ? -1 : 0);
        if (l == "randomize") { rng.seed(std::random_device{}()); return Value::num(0); }
        if (l == "rnd") {
            std::uniform_real_distribution<double> dist(0.0, 1.0);
            return Value::num(dist(rng));
        }
        if (l == "len") return Value::num(static_cast<double>(text(0).size()));
        if (l == "ucase") { std::string s = text(0); std::transform(s.begin(), s.end(), s.begin(),
            [](unsigned char c) { return static_cast<char>(std::toupper(c)); }); return Value::str(s); }
        if (l == "lcase") { std::string s = text(0); std::transform(s.begin(), s.end(), s.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); }); return Value::str(s); }
        if (l == "trim" || l == "ltrim" || l == "rtrim") {
            const std::string s = text(0);
            size_t b = 0, e = s.size();
            if (l != "rtrim") while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
            if (l != "ltrim") while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
            return Value::str(s.substr(b, e - b));
        }
        if (l == "left") {
            const std::string s = text(0);
            const int n = std::max(0, static_cast<int>(number(1)));
            return Value::str(s.substr(0, static_cast<size_t>(std::min(n, static_cast<int>(s.size())))));
        }
        if (l == "right") {
            const std::string s = text(0);
            const int n = std::max(0, static_cast<int>(number(1)));
            return Value::str(s.substr(s.size() - static_cast<size_t>(std::min(n, static_cast<int>(s.size())))));
        }
        if (l == "mid") {
            const std::string s = text(0);
            const int from = std::max(1, static_cast<int>(number(1))) - 1;
            const int count = a.size() > 2 ? static_cast<int>(number(2)) : static_cast<int>(s.size());
            if (from >= static_cast<int>(s.size())) return Value::str("");
            return Value::str(s.substr(static_cast<size_t>(from),
                                       static_cast<size_t>(std::max(0, std::min(count, static_cast<int>(s.size()) - from)))));
        }
        if (l == "instr") {
            const std::string hay = a.size() >= 3 ? text(1) : text(0);
            const std::string needle = a.size() >= 3 ? text(2) : text(1);
            const size_t from = a.size() >= 3 ? static_cast<size_t>(std::max(1.0, number(0))) - 1 : 0;
            if (!a.size()) return Value::num(0);
            const size_t at = hay.find(needle, from);
            return Value::num(at == std::string::npos ? 0 : static_cast<double>(at + 1));
        }
        if (l == "replace") {
            std::string s = text(0);
            const std::string from = text(1), to = text(2);
            if (from.empty()) return Value::str(s);
            size_t at = 0;
            while ((at = s.find(from, at)) != std::string::npos) {
                s.replace(at, from.size(), to);
                at += to.size();
            }
            return Value::str(s);
        }
        return Value::str("");
    }

    Value eval(const VbsExprPtr& e) {
        if (!e) return Value::str("");
        switch (e->kind) {
        case VbsExpr::Kind::Number: return Value::num(e->number);
        case VbsExpr::Kind::String: return Value::str(e->text);
        case VbsExpr::Kind::Var: {
            const auto it = vars.find(key(e->text));
            if (it != vars.end()) return it->second;
            const auto pit = procs.find(key(e->text));
            if (pit != procs.end() && pit->second.isFunction) return call(pit->second, e->text, {});
            return Value::str("");
        }
        case VbsExpr::Kind::Call: {
            std::vector<Value> args;
            for (const auto& a : e->args) args.push_back(eval(a));
            const std::string l = lower(e->text);
            if (l == "randomize" || l == "rnd" || l == "chr" || l == "asc" ||
                l == "int" || l == "fix" || l == "abs" || l == "sqr" ||
                l == "len" || l == "ucase" || l == "lcase" || l == "trim" ||
                l == "ltrim" || l == "rtrim" || l == "left" || l == "right" ||
                l == "mid" || l == "instr" || l == "replace" || l == "cint" ||
                l == "clng" || l == "cdbl" || l == "csng" || l == "cstr" ||
                l == "isnumeric")
                return builtin(l, args);
            const auto it = procs.find(l);
            if (it != procs.end()) return call(it->second, e->text, args);
            return Value::str("");
        }
        case VbsExpr::Kind::Unary: {
            const Value v = eval(e->lhs);
            if (e->op == "not") return Value::num(truthy(v) ? 0 : -1);
            return Value::num(e->op == "-" ? -asNum(v) : asNum(v));
        }
        case VbsExpr::Kind::Binary: {
            const Value a = eval(e->lhs), b = eval(e->rhs);
            const std::string op = lower(e->op);
            if (op == "&") return Value::str(asText(a) + asText(b));
            if (op == "+" && (a.isStr || b.isStr)) return Value::str(asText(a) + asText(b));
            if (op == "=") return Value::num(asText(a) == asText(b) ? -1 : 0);
            if (op == "<>" || op == "!=") return Value::num(asText(a) != asText(b) ? -1 : 0);
            const double x = asNum(a), y = asNum(b);
            if (op == "+") return Value::num(x + y);
            if (op == "-") return Value::num(x - y);
            if (op == "*") return Value::num(x * y);
            if (op == "/") return Value::num(y == 0 ? 0 : x / y);
            if (op == "\\") return Value::num(y == 0 ? 0 : std::floor(x / y));
            if (op == "mod") return Value::num(y == 0 ? 0 : std::fmod(std::floor(x), std::floor(y)));
            if (op == "<") return Value::num(x < y ? -1 : 0);
            if (op == ">") return Value::num(x > y ? -1 : 0);
            if (op == "<=") return Value::num(x <= y ? -1 : 0);
            if (op == ">=") return Value::num(x >= y ? -1 : 0);
            return Value::num(0);
        }
        }
        return Value::str("");
    }

    Value call(const Proc& proc, const std::string& name, const std::vector<Value>& args) {
        std::vector<std::pair<std::string, Value>> saved;
        for (size_t i = 0; i < proc.params.size(); ++i) {
            const std::string k = key(proc.params[i]);
            const auto it = vars.find(k);
            if (it != vars.end()) saved.emplace_back(k, it->second);
            vars[k] = i < args.size() ? args[i] : Value::str("");
        }
        const std::string prev = currentProc;
        currentProc = key(name);
        const Value ret = Value::str("");
        exec(proc.body);
        Value result = vars.find(key(name)) != vars.end() ? vars[key(name)] : ret;
        currentProc = prev;
        for (const auto& kv : saved) vars[kv.first] = kv.second;
        return result;
    }

    Flow callStatement(const std::string& name, const std::vector<Value>& args) {
        const std::string l = lower(name);
        if (l == "crt.screen.send" || l == "screen.send" || l == ".send") {
            return host.send(args.empty() ? "" : asText(args[0])) ? Flow::Normal : Flow::ExitProc;
        }
        if (l == "crt.screen.waitforstring" || l == "screen.waitforstring") {
            int ms = 30000; // SecureCRT scripts generally wait for a device prompt.
            if (args.size() > 1) {
                const double secs = asNum(args[1]);
                ms = secs > 0 ? static_cast<int>(secs * 1000) : 30000;
            }
            return host.waitFor(args.empty() ? "" : asText(args[0]), ms)
                       ? Flow::Normal : Flow::ExitProc;
        }
        if (l == "crt.sleep" || l == "wscript.sleep" || l == "sleep") {
            return host.sleep(args.empty() ? 0 : static_cast<int>(asNum(args[0])))
                       ? Flow::Normal : Flow::ExitProc;
        }
        if (l == "crt.print" || l == "print" || l.find("messagebox") != std::string::npos) {
            return host.print(args.empty() ? "" : asText(args[0])) ? Flow::Normal : Flow::ExitProc;
        }
        const auto it = procs.find(l);
        if (it != procs.end()) { call(it->second, name, args); return Flow::Normal; }
        if (l == "randomize") { builtin("randomize", {}); return Flow::Normal; }
        return Flow::Normal; // unknown host capability: ignore, don't abort
    }

    Flow exec(const std::vector<VbsStmtPtr>& stmts) {
        for (const auto& stmt : stmts) {
            if (!stmt || host.cancelled()) return Flow::ExitProc;
            if (++steps > kMaxSteps) return Flow::ExitProc;
            switch (stmt->kind) {
            case VbsStmt::Kind::NoOp: break;
            case VbsStmt::Kind::Assign: {
                const Value v = eval(stmt->expr);
                vars[key(stmt->name)] = v;
                break;
            }
            case VbsStmt::Kind::Call: {
                std::vector<Value> args;
                for (const auto& a : stmt->args) args.push_back(eval(a));
                if (callStatement(stmt->callName, args) == Flow::ExitProc) return Flow::ExitProc;
                break;
            }
            case VbsStmt::Kind::Function:
            case VbsStmt::Kind::Sub: {
                Proc p;
                p.params = stmt->params;
                p.body = stmt->body;
                p.isFunction = stmt->kind == VbsStmt::Kind::Function;
                procs[key(stmt->name)] = p;
                break;
            }
            case VbsStmt::Kind::If: {
                const Flow f = exec(truthy(eval(stmt->expr)) ? stmt->body : stmt->elseBody);
                if (f != Flow::Normal) return f;
                break;
            }
            case VbsStmt::Kind::For: {
                Value from = eval(stmt->start), to = eval(stmt->limit);
                double step = stmt->step ? asNum(eval(stmt->step)) : 1;
                if (step == 0) step = 1;
                double cur = asNum(from), end = asNum(to);
                const std::string k = key(stmt->stepVar);
                for (int guard = 0; guard < 1000000; ++guard) {
                    if (host.cancelled() || ++steps > kMaxSteps) return Flow::ExitProc;
                    if (step > 0 ? cur > end : cur < end) break;
                    vars[k] = Value::num(cur);
                    const Flow f = exec(stmt->body);
                    if (f == Flow::ExitProc) return f;
                    if (f == Flow::ExitLoop) break;
                    cur += step;
                }
                break;
            }
            case VbsStmt::Kind::While: {
                for (int guard = 0; guard < 1000000; ++guard) {
                    if (host.cancelled() || ++steps > kMaxSteps) return Flow::ExitProc;
                    if (!truthy(eval(stmt->expr))) break;
                    const Flow f = exec(stmt->body);
                    if (f == Flow::ExitProc) return f;
                    if (f == Flow::ExitLoop) break;
                }
                break;
            }
            case VbsStmt::Kind::Exit: {
                const std::string l = lower(trim(stmt->name));
                if (l.find("for") != std::string::npos || l.find("while") != std::string::npos ||
                    l.find("do") != std::string::npos)
                    return Flow::ExitLoop;
                return Flow::ExitProc;
            }
            }
        }
        return Flow::Normal;
    }
};

} // namespace

bool parseVbsScript(const std::string& src, VbsProgram& out, std::string& err) {
    err.clear();
    out = VbsProgram();
    const auto lines = splitLines(src);
    size_t pos = 0;
    out.statements = parseBlock(lines, pos, [](const std::string&) { return false; });
    return !out.statements.empty();
}

VbsResult runVbsProgram(const VbsProgram& program, VbsHost& host) {
    VbsResult r;
    Runtime rt(host);
    const Flow top = rt.exec(program.statements);
    if (top == Flow::ExitProc && host.cancelled()) {
        r.steps = rt.steps;
        r.error = "script cancelled";
        return r;
    }
    const auto it = rt.procs.find("main");
    if (top == Flow::Normal && it != rt.procs.end()) {
        rt.call(it->second, "Main", {});
    }
    r.steps = rt.steps;
    r.ok = !host.cancelled() && rt.steps <= Runtime::kMaxSteps;
    if (!r.ok) r.error = host.cancelled() ? "script cancelled" : "step budget exceeded";
    return r;
}

VbsResult runVbsScript(const std::string& src, VbsHost& host) {
    VbsProgram program;
    std::string err;
    if (!parseVbsScript(src, program, err)) {
        VbsResult r;
        r.error = err.empty() ? "empty script" : err;
        return r;
    }
    return runVbsProgram(program, host);
}

} // namespace tx
