#pragma once
// Minimal JSON writer (output only — the backend never needs to parse JSON).

#include "model.hpp"

#include <cstdio>
#include <sstream>

namespace ts {

inline std::string jsonQuote(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out + "\"";
}

inline std::string jsonBool(bool b) { return b ? "true" : "false"; }

inline std::string nodeJson(const Node& n, const char* status) {
    std::ostringstream o;
    o << "{\"id\":" << jsonQuote(n.id) << ",\"name\":" << jsonQuote(n.name) << ",\"kind\":" << jsonQuote(n.kind)
      << ",\"access\":" << jsonQuote(n.access) << ",\"layer\":" << jsonQuote(n.layer)
      << ",\"parent\":" << (n.parent.empty() ? "null" : jsonQuote(n.parent)) << ",\"file\":" << jsonQuote(n.file)
      << ",\"line\":" << n.line << ",\"deps\":[";
    for (size_t i = 0; i < n.deps.size(); ++i) o << (i ? "," : "") << jsonQuote(n.deps[i]);
    o << "],\"modified\":" << jsonBool(n.modified) << ",\"tested\":" << jsonBool(n.tested)
      << ",\"status\":" << jsonQuote(status) << "}";
    return o.str();
}

}  // namespace ts
