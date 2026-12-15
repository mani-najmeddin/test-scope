// testscope — impact analyzer CLI and local web server.

#include "server.hpp"

#include <cstdlib>
#include <iostream>

using namespace ts;

namespace {

void usage() {
    std::cerr <<
        "testscope — find out which code your changes affect, and whether it has tests.\n\n"
        "Usage:\n"
        "  testscope scan     <path>                         print the project graph as JSON\n"
        "  testscope baseline <path>                         record the current state as the reference\n"
        "  testscope check    <path> [--json]                compare with the baseline;\n"
        "                                                    exit 1 if affected code has no test\n"
        "  testscope serve    <path> [--port N] [--web DIR]  open the UI (default port 8080)\n\n"
        "Exit codes (check): 0 ok, 1 affected code without tests, 2 error / no baseline\n";
}

fs::path executableDir(const char* argv0) {
    std::error_code ec;
    fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    if (ec) exe = fs::weakly_canonical(argv0, ec);
    return exe.parent_path();
}

fs::path findWebDir(const char* argv0, const std::string& explicitDir) {
    if (!explicitDir.empty()) return explicitDir;
    const fs::path dir = executableDir(argv0);
    for (const fs::path& c : {dir / "frontend", dir / ".." / "frontend", dir / ".." / ".." / "frontend", fs::path("frontend")})
        if (fs::exists(c / "index.html")) return fs::weakly_canonical(c);
    return {};
}

int cmdCheck(const std::string& path, bool asJson) {
    Graph g = scanProject(path);
    Baseline b = loadBaseline(g.root);
    if (!b.exists) {
        std::cerr << "No baseline found. Run `testscope baseline " << path << "` first.\n";
        return 2;
    }
    applyBaseline(g, b);
    const std::vector<int> status = analyze(g);
    const std::vector<size_t> missing = untestedImpacted(g, status);

    int counts[4] = {0, 0, 0, 0};
    for (size_t i = 0; i < g.nodes.size(); ++i)
        if (isSymbol(g.nodes[i])) ++counts[status[i]];

    if (asJson) {
        std::cout << "{\"ok\":" << jsonBool(missing.empty()) << ",\"changed\":" << counts[CHANGED]
                  << ",\"direct\":" << counts[DIRECT] << ",\"indirect\":" << counts[INDIRECT] << ",\"untested\":[";
        for (size_t i = 0; i < missing.size(); ++i) std::cout << (i ? "," : "") << jsonQuote(g.nodes[missing[i]].id);
        std::cout << "],\"graph\":" << graphJson(g, status) << "}\n";
        return missing.empty() ? 0 : 1;
    }

    std::cout << "TEST_SCOPE impact report for " << g.root << "\n"
              << "  changed: " << counts[CHANGED] << "   directly affected: " << counts[DIRECT]
              << "   indirectly affected: " << counts[INDIRECT] << "\n\n";

    for (int s : {CHANGED, DIRECT, INDIRECT}) {
        for (size_t i = 0; i < g.nodes.size(); ++i) {
            const Node& n = g.nodes[i];
            if (status[i] != s || !isSymbol(n)) continue;
            std::string label = statusName(s);
            for (auto& c : label) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            std::cout << "  [" << label << "] " << n.id << (n.tested ? "" : "   <-- no test") << "\n";
        }
    }

    if (missing.empty()) {
        std::cout << "\nOK: every affected symbol is referenced by a test.\n";
        return 0;
    }
    std::cout << "\nFAIL: " << missing.size() << " affected symbol(s) have no test. Write tests for:\n";
    for (size_t i : missing) std::cout << "  - " << g.nodes[i].id << "\n";
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        usage();
        return 2;
    }
    const std::string cmd = argv[1];
    const std::string path = argv[2];

    try {
        if (cmd == "scan") {
            Graph g = loadGraph(path);
            std::cout << graphJson(g, analyze(g)) << "\n";
            return 0;
        }
        if (cmd == "baseline") {
            Graph g = scanProject(path);
            size_t count = saveBaseline(g);
            std::cout << "Baseline saved: " << count << " symbols -> " << baselinePath(g.root).string() << "\n";
            return 0;
        }
        if (cmd == "check") {
            bool asJson = false;
            for (int i = 3; i < argc; ++i) asJson = asJson || std::string(argv[i]) == "--json";
            return cmdCheck(path, asJson);
        }
        if (cmd == "serve") {
            int port = 8080;
            std::string webDir;
            for (int i = 3; i < argc; ++i) {
                std::string a = argv[i];
                if (a == "--port" && i + 1 < argc) port = std::atoi(argv[++i]);
                else if (a == "--web" && i + 1 < argc) webDir = argv[++i];
            }
            if (port < 1 || port > 65535) {
                std::cerr << "invalid port\n";
                return 2;
            }
            fs::path web = findWebDir(argv[0], webDir);
            if (web.empty()) {
                std::cerr << "Could not find the frontend directory. Pass --web <dir>.\n";
                return 2;
            }
            Graph probe = scanProject(path);  // fail early on a bad path
            return serve(probe.root, web, port);
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 2;
    }

    usage();
    return 2;
}
