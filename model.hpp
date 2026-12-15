#pragma once
// Data model shared by the scanner, the analysis and the JSON/HTTP layers.
// The JSON shape produced from these structs is documented in frontend/js/store.js.

#include <string>
#include <unordered_set>
#include <vector>

namespace ts {

struct Node {
    std::string id;
    std::string name;            // display name, e.g. "run()"
    std::string sym;             // bare symbol name, e.g. "run" (symbols only)
    std::string kind;            // folder | file | class | function
    std::string access = "public";
    std::string layer;           // project | components | dependencies
    std::string parent;          // id of the parent node, empty for roots
    std::string file;            // relative source file (symbols only)
    int line = 0;                // 1-based
    std::vector<std::string> deps;
    bool modified = false;
    bool tested = false;
    bool ghost = false;          // a symbol that existed in the baseline but was removed
    std::string hash;            // content hash of the lines this symbol owns
    std::unordered_set<std::string> tokens;  // identifiers used in those lines
};

struct Graph {
    std::string root;
    std::vector<Node> nodes;
    int sourceFiles = 0;
    int testFiles = 0;
    bool hasBaseline = false;
};

inline bool isSymbol(const Node& n) { return n.kind == "class" || n.kind == "function"; }

}  // namespace ts
