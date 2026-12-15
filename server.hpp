#pragma once
// Tiny HTTP server (POSIX sockets, no dependencies) that serves the frontend and
// a small JSON API. It binds to 127.0.0.1 only and rejects foreign Host headers,
// because it exposes the contents of a local directory.
//
//   GET  /api/graph      scan the project, apply the baseline, return the graph
//   POST /api/baseline   record the current state as the new baseline
//   GET  /*              static files from the frontend directory

#include "report.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <iostream>
#include <thread>

namespace ts {

struct Request {
    std::string method, path, host;
};

inline std::string urlDecode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

inline bool parseRequest(const std::string& raw, Request& req) {
    size_t eol = raw.find("\r\n");
    if (eol == std::string::npos) return false;
    std::istringstream first(raw.substr(0, eol));
    std::string target, version;
    if (!(first >> req.method >> target >> version)) return false;
    size_t q = target.find('?');
    req.path = urlDecode(q == std::string::npos ? target : target.substr(0, q));

    std::istringstream headers(raw.substr(eol + 2));
    std::string line;
    while (std::getline(headers, line) && line != "\r" && !line.empty()) {
        if (lowerCopy(line.substr(0, 5)) == "host:") req.host = lowerCopy(trim(line.substr(5)));
    }
    return true;
}

inline std::string contentType(const fs::path& p) {
    static const std::map<std::string, std::string> types = {
        {".html", "text/html; charset=utf-8"}, {".css", "text/css; charset=utf-8"},
        {".js", "text/javascript; charset=utf-8"}, {".json", "application/json"},
        {".svg", "image/svg+xml"}, {".png", "image/png"}, {".ico", "image/x-icon"}};
    auto it = types.find(lowerCopy(p.extension().string()));
    return it == types.end() ? "application/octet-stream" : it->second;
}

inline void sendAll(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, 0);
        if (n <= 0) return;
        sent += static_cast<size_t>(n);
    }
}

inline void respond(int fd, int code, const std::string& type, const std::string& body) {
    const char* text = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 403 ? "Forbidden"
                     : code == 404 ? "Not Found" : code == 405 ? "Method Not Allowed" : "Internal Server Error";
    std::ostringstream h;
    h << "HTTP/1.1 " << code << ' ' << text << "\r\nContent-Type: " << type << "\r\nContent-Length: " << body.size()
      << "\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n";
    sendAll(fd, h.str() + body);
}

inline void respondJson(int fd, int code, const std::string& json) { respond(fd, code, "application/json", json); }

inline void serveStatic(int fd, const fs::path& web, std::string path) {
    if (path == "/") path = "/index.html";
    if (path.find("..") != std::string::npos || path.find('\\') != std::string::npos || path.find('\0') != std::string::npos)
        return respond(fd, 403, "text/plain", "forbidden");

    fs::path file = web / path.substr(1);
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) return respond(fd, 404, "text/plain", "not found");

    std::ifstream in(file, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    respond(fd, 200, contentType(file), ss.str());
}

inline void handleClient(int fd, const std::string& root, const fs::path& web, int port) {
    std::string raw;
    char buf[4096];
    while (raw.find("\r\n\r\n") == std::string::npos && raw.size() < 16384) {
        ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<size_t>(n));
    }

    Request req;
    if (!parseRequest(raw, req)) {
        respond(fd, 400, "text/plain", "bad request");
        ::close(fd);
        return;
    }

    const std::string p = std::to_string(port);
    if (req.host != "127.0.0.1:" + p && req.host != "localhost:" + p) {
        respond(fd, 403, "text/plain", "forbidden host");
        ::close(fd);
        return;
    }

    try {
        if (req.path == "/api/graph" && req.method == "GET") {
            Graph g = loadGraph(root);
            respondJson(fd, 200, graphJson(g, analyze(g)));
        } else if (req.path == "/api/baseline" && req.method == "POST") {
            Graph g = scanProject(root);
            size_t count = saveBaseline(g);
            respondJson(fd, 200, "{\"ok\":true,\"symbols\":" + std::to_string(count) + "}");
        } else if (req.path.rfind("/api/", 0) == 0) {
            respondJson(fd, 404, "{\"error\":\"unknown endpoint\"}");
        } else if (req.method == "GET") {
            serveStatic(fd, web, req.path);
        } else {
            respond(fd, 405, "text/plain", "method not allowed");
        }
    } catch (const std::exception& e) {
        respondJson(fd, 500, std::string("{\"error\":") + jsonQuote(e.what()) + "}");
    }
    ::close(fd);
}

inline int serve(const std::string& root, const fs::path& web, int port) {
    ::signal(SIGPIPE, SIG_IGN);

    int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { std::perror("socket"); return 1; }
    int yes = 1;
    ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) { std::perror("bind"); return 1; }
    if (::listen(srv, 16) < 0) { std::perror("listen"); return 1; }

    std::cout << "TEST_SCOPE serving " << root << "\n  UI: http://127.0.0.1:" << port << "/   (Ctrl+C to stop)\n" << std::flush;

    for (;;) {
        int fd = ::accept(srv, nullptr, nullptr);
        if (fd < 0) continue;
        std::thread([fd, root, web, port] { handleClient(fd, root, web, port); }).detach();
    }
}

}  // namespace ts
