#pragma once
// Project scanner: walks a directory, finds classes/functions in Python and
// JavaScript/TypeScript files, links them by identifier usage and detects which
// symbols are referenced by test files.
//
// The parsers are line-based heuristics, not real ASTs. They are deliberately
// conservative: a name collision creates an extra dependency (a false positive)
// rather than silently dropping one.

#include "model.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace ts {

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// String helpers
// ---------------------------------------------------------------------------

inline std::string ltrim(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r')) ++i;
    return s.substr(i);
}
inline std::string rtrim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
    return s;
}
inline std::string trim(const std::string& s) { return rtrim(ltrim(s)); }

inline bool startsWith(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}
inline bool endsWith(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

inline bool isIdStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '$' || static_cast<unsigned char>(c) >= 0x80;
}
inline bool isIdChar(char c) { return isIdStart(c) || std::isdigit(static_cast<unsigned char>(c)); }

inline int indentOf(const std::string& s) {
    int n = 0;
    for (char c : s) {
        if (c == ' ') n += 1;
        else if (c == '\t') n += 4;
        else break;
    }
    return n;
}

inline std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::string cur;
    for (char c : text) {
        if (c == '\n') {
            if (!cur.empty() && cur.back() == '\r') cur.pop_back();
            lines.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) lines.push_back(cur);
    return lines;
}

inline std::string fnv1a(const std::string& s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

inline std::vector<std::string> tokenize(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        if (isIdStart(s[i])) {
            size_t j = i;
            while (j < s.size() && isIdChar(s[j])) ++j;
            out.push_back(s.substr(i, j - i));
            i = j;
        } else if (std::isdigit(static_cast<unsigned char>(s[i]))) {
            while (i < s.size() && isIdChar(s[i])) ++i;  // skip numbers like 0x1f, 1e5
        } else {
            ++i;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Cleaners: blank out comments and string contents, keep line structure.
// ---------------------------------------------------------------------------

inline std::vector<std::string> cleanPython(const std::vector<std::string>& lines) {
    std::vector<std::string> out;
    out.reserve(lines.size());
    std::string triple;  // active triple-quote delimiter, spans lines
    for (const auto& line : lines) {
        std::string r = line;
        size_t i = 0;
        char quote = 0;
        while (i < line.size()) {
            char c = line[i];
            if (!triple.empty()) {
                if (line.compare(i, 3, triple) == 0) {
                    r[i] = r[i + 1] = r[i + 2] = ' ';
                    i += 3;
                    triple.clear();
                } else {
                    if (c == '\\' && i + 1 < line.size()) { r[i] = ' '; ++i; }
                    r[i] = ' ';
                    ++i;
                }
                continue;
            }
            if (quote) {
                if (c == '\\' && i + 1 < line.size()) { r[i] = r[i + 1] = ' '; i += 2; continue; }
                if (c == quote) quote = 0;
                r[i] = ' ';
                ++i;
                continue;
            }
            if (c == '#') {
                for (size_t k = i; k < r.size(); ++k) r[k] = ' ';
                break;
            }
            if (c == '"' || c == '\'') {
                if (line.compare(i, 3, std::string(3, c)) == 0) {
                    triple = std::string(3, c);
                    r[i] = r[i + 1] = r[i + 2] = ' ';
                    i += 3;
                    continue;
                }
                quote = c;
                r[i] = ' ';
                ++i;
                continue;
            }
            ++i;
        }
        out.push_back(r);
    }
    return out;
}

inline std::vector<std::string> cleanJs(const std::vector<std::string>& lines) {
    std::vector<std::string> out;
    out.reserve(lines.size());
    bool inBlock = false, inTemplate = false;
    std::vector<int> exprStack;  // brace depth of each open ${ ... } expression
    for (const auto& line : lines) {
        std::string r = line;
        size_t i = 0;
        char quote = 0;
        while (i < line.size()) {
            char c = line[i];
            if (inBlock) {
                if (c == '*' && i + 1 < line.size() && line[i + 1] == '/') {
                    r[i] = r[i + 1] = ' ';
                    i += 2;
                    inBlock = false;
                } else {
                    r[i] = ' ';
                    ++i;
                }
                continue;
            }
            if (inTemplate) {
                if (c == '\\' && i + 1 < line.size()) { r[i] = r[i + 1] = ' '; i += 2; continue; }
                if (c == '$' && i + 1 < line.size() && line[i + 1] == '{') {
                    // Code inside ${...} is real code: keep it so its identifiers are seen.
                    r[i] = r[i + 1] = ' ';
                    i += 2;
                    inTemplate = false;
                    exprStack.push_back(1);
                    continue;
                }
                if (c == '`') inTemplate = false;
                r[i] = ' ';
                ++i;
                continue;
            }
            if (!exprStack.empty() && !quote) {
                if (c == '{') {
                    ++exprStack.back();
                } else if (c == '}' && --exprStack.back() == 0) {
                    exprStack.pop_back();
                    inTemplate = true;  // back inside the template text
                    r[i] = ' ';
                    ++i;
                    continue;
                }
            }
            if (quote) {
                if (c == '\\' && i + 1 < line.size()) { r[i] = r[i + 1] = ' '; i += 2; continue; }
                if (c == quote) quote = 0;
                r[i] = ' ';
                ++i;
                continue;
            }
            if (c == '/' && i + 1 < line.size() && line[i + 1] == '/') {
                for (size_t k = i; k < r.size(); ++k) r[k] = ' ';
                break;
            }
            if (c == '/' && i + 1 < line.size() && line[i + 1] == '*') {
                r[i] = r[i + 1] = ' ';
                i += 2;
                inBlock = true;
                continue;
            }
            if (c == '`') { inTemplate = true; r[i] = ' '; ++i; continue; }
            if (c == '"' || c == '\'') { quote = c; r[i] = ' '; ++i; continue; }
            ++i;
        }
        out.push_back(r);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Parsers: find symbols and their line ranges [start, end).
// ---------------------------------------------------------------------------

struct RawSym {
    std::string name, kind, access = "public";
    int start = 0;     // first line owned (includes Python decorators)
    int end = 0;       // exclusive
    int nameLine = 0;  // line where the name is declared
};

inline std::string pythonAccess(const std::string& name) {
    if (startsWith(name, "__") && !endsWith(name, "__")) return "private";
    if (startsWith(name, "_") && !startsWith(name, "__")) return "protected";
    return "public";
}

inline std::vector<RawSym> parsePython(const std::vector<std::string>& cl) {
    std::vector<RawSym> out;
    const int n = static_cast<int>(cl.size());
    for (int i = 0; i < n; ++i) {
        std::string t = ltrim(cl[i]);
        std::string kind, rest;
        if (startsWith(t, "async def ")) { kind = "function"; rest = t.substr(10); }
        else if (startsWith(t, "def "))  { kind = "function"; rest = t.substr(4); }
        else if (startsWith(t, "class ")) { kind = "class";    rest = t.substr(6); }
        else continue;

        rest = ltrim(rest);
        if (rest.empty() || !isIdStart(rest[0])) continue;
        size_t k = 0;
        while (k < rest.size() && isIdChar(rest[k])) ++k;
        std::string name = rest.substr(0, k);

        // Dunder methods (__init__, ...) stay part of the enclosing class: a change
        // there must mark the class itself as changed.
        if (kind == "function" && startsWith(name, "__") && endsWith(name, "__")) continue;

        const int ind = indentOf(cl[i]);

        // The header may span several lines (balanced brackets).
        int depth = 0, h = i;
        for (; h < n && h - i <= 200; ++h) {
            for (char c : cl[h]) {
                if (c == '(' || c == '[' || c == '{') ++depth;
                else if (c == ')' || c == ']' || c == '}') --depth;
            }
            if (depth <= 0) break;
        }

        int e = h + 1;
        while (e < n) {
            if (!trim(cl[e]).empty() && indentOf(cl[e]) <= ind) break;
            ++e;
        }

        int s = i;
        while (s > 0 && startsWith(ltrim(cl[s - 1]), "@") && indentOf(cl[s - 1]) == ind) --s;

        RawSym sym;
        sym.name = name;
        sym.kind = kind;
        sym.access = pythonAccess(name);
        sym.start = s;
        sym.end = e;
        sym.nameLine = i;
        out.push_back(sym);
    }
    return out;
}

inline std::vector<RawSym> parseJs(const std::vector<std::string>& cl) {
    static const std::set<std::string> modifiers = {
        "export", "default", "declare", "async", "static", "public", "private",
        "protected", "readonly", "override", "abstract"};
    static const std::set<std::string> notMethods = {
        "if", "for", "while", "switch", "catch", "return", "function", "else", "do", "try",
        "new", "typeof", "await", "throw", "delete", "void", "in", "of", "with", "yield",
        "super", "import", "const", "let", "var"};

    const int n = static_cast<int>(cl.size());

    // Brace depth at the start of each line.
    std::vector<int> depthAt(n + 1, 0);
    for (int i = 0; i < n; ++i) {
        int d = depthAt[i];
        for (char c : cl[i]) {
            if (c == '{') ++d;
            else if (c == '}') --d;
        }
        depthAt[i + 1] = d;
    }

    auto blockEnd = [&](int i) -> int {
        int depth = 0;
        bool seen = false;
        for (int j = i; j < n && j < i + 20000; ++j) {
            for (char c : cl[j]) {
                if (c == '{') { ++depth; seen = true; }
                else if (c == '}') {
                    --depth;
                    if (seen && depth <= 0) return j + 1;
                }
            }
            if (!seen) {
                std::string t = rtrim(cl[j]);
                if (!t.empty() && t.back() == ';') return j + 1;
                if (t.find("=>") != std::string::npos && !endsWith(t, "=>") && !t.empty() &&
                    t.back() != '(' && t.back() != ',')
                    return j + 1;
                if (j - i > 60) return i + 1;
            }
        }
        return std::min(n, i + 1);
    };

    // Is the right-hand side of "name = <rhs>" a function?
    auto rhsIsFunction = [](const std::string& rhsIn) -> bool {
        std::string rhs = ltrim(rhsIn);
        if (startsWith(rhs, "function") || startsWith(rhs, "async function")) return true;
        size_t arrow = rhs.find("=>");
        if (arrow == std::string::npos) return false;
        std::string before = rhs.substr(0, arrow);
        if (startsWith(before, "async ")) before = ltrim(before.substr(6));
        before = rtrim(before);
        if (before.empty()) return false;
        if (before[0] == '(') {  // (a, b) =>  — parentheses must balance before the arrow
            int bal = 0;
            for (char c : before) {
                if (c == '(') ++bal;
                else if (c == ')') --bal;
            }
            return bal == 0;
        }
        for (char c : before)  // single param: x =>
            if (!isIdChar(c)) return false;
        return true;
    };

    struct OpenClass { int end; int bodyDepth; };
    std::vector<OpenClass> classes;
    std::vector<RawSym> out;

    auto push = [&](const std::string& name, const std::string& kind, const std::string& access, int i) {
        RawSym s;
        s.name = name;
        s.kind = kind;
        s.start = s.nameLine = i;
        s.end = blockEnd(i);
        s.access = access;
        if (access == "public") {
            if (!name.empty() && name[0] == '#') s.access = "private";
            else if (!name.empty() && name[0] == '_') s.access = "protected";
        }
        out.push_back(s);
        return s.end;
    };

    for (int i = 0; i < n; ++i) {
        while (!classes.empty() && i >= classes.back().end) classes.pop_back();

        const std::string& line = cl[i];
        size_t p = 0;
        auto skipWs = [&] { while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p; };
        auto readWord = [&]() -> std::string {
            size_t q = p;
            if (q < line.size() && line[q] == '#') ++q;
            while (q < line.size() && isIdChar(line[q])) ++q;
            return line.substr(p, q - p);
        };

        skipWs();
        std::string access = "public";
        std::string word;
        for (;;) {
            word = readWord();
            if (word.empty()) break;
            if (modifiers.count(word)) {
                size_t save = p;
                p += word.size();
                skipWs();
                if (p >= line.size() || line[p] == '(' || line[p] == '=' || line[p] == ':') { p = save; break; }
                if (word == "private" || word == "protected") access = word;
                continue;
            }
            if (word == "get" || word == "set") {
                size_t save = p;
                p += word.size();
                skipWs();
                if (p < line.size() && isIdStart(line[p])) continue;
                p = save;
            }
            break;
        }
        if (word.empty()) continue;

        if (word == "function") {
            p += word.size();
            skipWs();
            if (p < line.size() && line[p] == '*') { ++p; skipWs(); }
            std::string name = readWord();
            if (!name.empty()) push(name, "function", access, i);
            continue;
        }

        if (word == "class") {
            p += word.size();
            skipWs();
            std::string name = readWord();
            if (name.empty()) continue;
            int end = push(name, "class", access, i);
            classes.push_back({end, depthAt[i] + 1});
            continue;
        }

        if (word == "const" || word == "let" || word == "var") {
            p += word.size();
            skipWs();
            std::string name = readWord();
            if (name.empty()) continue;
            size_t eq = line.find('=', p + name.size());
            if (eq == std::string::npos || (eq + 1 < line.size() && (line[eq + 1] == '=' || line[eq + 1] == '>'))) continue;
            if (rhsIsFunction(line.substr(eq + 1))) push(name, "function", access, i);
            continue;
        }

        // Members directly inside a class body.
        if (!classes.empty() && depthAt[i] == classes.back().bodyDepth) {
            if (notMethods.count(word) || word == "constructor") continue;
            p += word.size();
            skipWs();
            if (p < line.size() && line[p] == '?') { ++p; skipWs(); }
            if (p < line.size() && line[p] == '<') {
                size_t q = line.find('>', p);
                if (q == std::string::npos) continue;
                p = q + 1;
                skipWs();
            }
            if (p >= line.size()) continue;
            if (line[p] == '(') {
                push(word, "function", access, i);
            } else if (line[p] == '=' && p + 1 < line.size() && line[p + 1] != '=' && rhsIsFunction(line.substr(p + 1))) {
                push(word, "function", access, i);  // class field arrow function
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Scanner
// ---------------------------------------------------------------------------

inline std::string lowerCopy(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline bool isTestPath(const fs::path& rel) {
    for (const auto& part : rel.parent_path()) {
        std::string p = lowerCopy(part.string());
        if (p == "test" || p == "tests" || p == "__tests__" || p == "spec" || p == "specs") return true;
    }
    std::string f = lowerCopy(rel.filename().string());
    return startsWith(f, "test_") || startsWith(f, "conftest") || f.find("_test.") != std::string::npos ||
           f.find(".test.") != std::string::npos || f.find(".spec.") != std::string::npos;
}

inline bool isIgnoredDir(const std::string& name) {
    static const std::set<std::string> skip = {"node_modules", "__pycache__", "venv", "build", "dist", "target", "site-packages"};
    return (!name.empty() && name[0] == '.') || skip.count(name) > 0;
}

// 'p' python, 'j' javascript/typescript, 0 unsupported
inline char languageOf(const fs::path& p) {
    std::string e = lowerCopy(p.extension().string());
    if (e == ".py") return 'p';
    if (e == ".js" || e == ".jsx" || e == ".mjs" || e == ".cjs" || e == ".ts" || e == ".tsx") return 'j';
    return 0;
}

class Scanner {
public:
    Graph scan(const fs::path& rootIn) {
        std::error_code ec;
        fs::path root = fs::weakly_canonical(rootIn, ec);
        if (ec || !fs::is_directory(root)) throw std::runtime_error("not a directory: " + rootIn.string());

        g_.root = root.string();
        Node rootNode;
        rootNode.id = ".";
        rootNode.name = (root.filename().empty() ? root.string() : root.filename().string()) + "/";
        rootNode.kind = "folder";
        rootNode.layer = "project";
        addNode(rootNode);

        std::vector<fs::path> files;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) break;
            if (it->is_directory(ec)) {
                if (isIgnoredDir(it->path().filename().string())) it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec) || !languageOf(it->path())) continue;
            if (it->file_size(ec) > 2 * 1024 * 1024) continue;
            files.push_back(fs::relative(it->path(), root, ec));
        }
        std::sort(files.begin(), files.end());

        for (const auto& rel : files) processFile(root, rel);
        finish();
        return std::move(g_);
    }

private:
    Graph g_;
    std::unordered_map<std::string, size_t> idx_;
    std::unordered_set<std::string> testTokens_;

    size_t addNode(const Node& n) {
        idx_[n.id] = g_.nodes.size();
        g_.nodes.push_back(n);
        return g_.nodes.size() - 1;
    }

    std::string ensureFolder(const std::string& dirRel) {
        if (dirRel.empty()) return ".";
        if (idx_.count(dirRel)) return dirRel;
        size_t slash = dirRel.rfind('/');
        std::string parentRel = slash == std::string::npos ? "" : dirRel.substr(0, slash);
        Node n;
        n.id = dirRel;
        n.name = (slash == std::string::npos ? dirRel : dirRel.substr(slash + 1)) + "/";
        n.kind = "folder";
        n.layer = "project";
        n.parent = ensureFolder(parentRel);
        addNode(n);
        return dirRel;
    }

    void processFile(const fs::path& root, const fs::path& rel) {
        std::ifstream in(root / rel, std::ios::binary);
        if (!in) return;
        std::stringstream ss;
        ss << in.rdbuf();
        const std::vector<std::string> orig = splitLines(ss.str());

        const char lang = languageOf(rel);
        const std::vector<std::string> clean = lang == 'p' ? cleanPython(orig) : cleanJs(orig);

        if (isTestPath(rel)) {
            ++g_.testFiles;
            for (const auto& line : clean)
                for (auto& t : tokenize(line)) testTokens_.insert(t);
            return;
        }
        ++g_.sourceFiles;

        const std::string relFile = rel.generic_string();
        size_t slash = relFile.rfind('/');
        std::string dirRel = slash == std::string::npos ? "" : relFile.substr(0, slash);

        Node fileNode;
        fileNode.id = relFile;
        fileNode.name = rel.filename().string();
        fileNode.kind = "file";
        fileNode.layer = "project";
        fileNode.file = relFile;
        fileNode.parent = ensureFolder(dirRel);
        addNode(fileNode);

        std::vector<RawSym> syms = lang == 'p' ? parsePython(clean) : parseJs(clean);
        const int n = static_cast<int>(orig.size());
        const std::string commentPrefix = lang == 'p' ? "#" : "//";

        struct Open { int end; std::string id, qual; };
        std::vector<Open> stack;
        std::vector<size_t> nodeOf;      // k-th symbol -> node index
        std::vector<int> owner(n, -1);   // line -> k-th symbol that owns it

        for (const auto& s : syms) {
            while (!stack.empty() && stack.back().end <= s.start) stack.pop_back();

            Node nd;
            const std::string parentId = stack.empty() ? relFile : stack.back().id;
            const std::string qual = stack.empty() ? s.name : stack.back().qual + "." + s.name;
            nd.id = relFile + "::" + qual;
            for (int dup = 2; idx_.count(nd.id); ++dup) nd.id = relFile + "::" + qual + "#" + std::to_string(dup);
            nd.sym = s.name;
            nd.name = s.kind == "function" ? s.name + "()" : s.name;
            nd.kind = s.kind;
            nd.access = s.access;
            nd.layer = stack.empty() ? "components" : "dependencies";
            nd.parent = parentId;
            nd.file = relFile;
            nd.line = s.nameLine + 1;

            const int end = stack.empty() ? s.end : std::min(s.end, stack.back().end);
            nodeOf.push_back(addNode(nd));
            const int k = static_cast<int>(nodeOf.size()) - 1;
            for (int l = s.start; l < end && l < n; ++l) owner[l] = k;
            stack.push_back({end, nd.id, qual});
        }

        std::vector<std::string> body(syms.size());
        for (int l = 0; l < n; ++l) {
            const int k = owner[l];
            if (k < 0) continue;
            const std::string line = rtrim(orig[l]);
            const std::string t = ltrim(line);
            if (!t.empty() && !startsWith(t, commentPrefix)) body[k] += line + "\n";

            Node& node = g_.nodes[nodeOf[k]];
            bool skippedOwnName = l != syms[k].nameLine;  // drop the declaration's own name once
            for (auto& tok : tokenize(clean[l])) {
                if (!skippedOwnName && tok == syms[k].name) { skippedOwnName = true; continue; }
                node.tokens.insert(tok);
            }
        }
        for (size_t k = 0; k < syms.size(); ++k) g_.nodes[nodeOf[k]].hash = fnv1a(body[k]);
    }

    void finish() {
        // name -> symbol nodes. Names shorter than 3 chars are ignored: they collide too often.
        std::unordered_map<std::string, std::vector<size_t>> bySym;
        for (size_t i = 0; i < g_.nodes.size(); ++i)
            if (isSymbol(g_.nodes[i]) && g_.nodes[i].sym.size() >= 3) bySym[g_.nodes[i].sym].push_back(i);

        for (size_t i = 0; i < g_.nodes.size(); ++i) {
            Node& n = g_.nodes[i];
            if (!isSymbol(n)) continue;
            n.tested = testTokens_.count(n.sym) > 0;
            std::set<std::string> deps;
            for (const auto& tok : n.tokens) {
                auto it = bySym.find(tok);
                if (it == bySym.end()) continue;
                for (size_t j : it->second)
                    if (j != i) deps.insert(g_.nodes[j].id);
            }
            n.deps.assign(deps.begin(), deps.end());
        }
    }
};

inline Graph scanProject(const fs::path& root) { return Scanner().scan(root); }

}  // namespace ts
