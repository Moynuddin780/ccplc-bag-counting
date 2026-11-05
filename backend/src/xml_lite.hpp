// Just enough XML for camera APIs (ONVIF SOAP, Hikvision ISAPI): find elements by local name whatever
// their namespace prefix, read attributes and text, replace a text value. Not a general parser — the
// camera responses are flat, machine-written documents.
#pragma once

#include <string>
#include <vector>

namespace ccplc::xml {

// Position of the next start tag "<prefix:name" / "<name" (followed by space, '>' or '/') at or after `from`.
inline size_t findStart(const std::string& x, const std::string& name, size_t from = 0) {
    for (size_t p = x.find('<', from); p != std::string::npos; p = x.find('<', p + 1)) {
        size_t q = p + 1;
        if (q < x.size() && (x[q] == '/' || x[q] == '?' || x[q] == '!')) continue;
        size_t e = q;
        while (e < x.size() && x[e] != ' ' && x[e] != '>' && x[e] != '/' && x[e] != '\t' && x[e] != '\r' && x[e] != '\n') ++e;
        const std::string tag = x.substr(q, e - q);
        const size_t colon = tag.find(':');
        if ((colon == std::string::npos ? tag : tag.substr(colon + 1)) == name) return p;
    }
    return std::string::npos;
}

// The whole element (start tag … matching end tag) beginning at `start`; handles nesting of the same name.
inline std::string elementAt(const std::string& x, size_t start, const std::string& name) {
    const size_t tagEnd = x.find('>', start);
    if (tagEnd == std::string::npos) return "";
    if (x[tagEnd - 1] == '/') return x.substr(start, tagEnd - start + 1);  // <empty/>
    int depth = 1;
    size_t p = tagEnd + 1;
    while (depth > 0) {
        const size_t lt = x.find('<', p);
        if (lt == std::string::npos) return "";
        const bool closing = lt + 1 < x.size() && x[lt + 1] == '/';
        size_t q = lt + (closing ? 2 : 1), e = q;
        while (e < x.size() && x[e] != ' ' && x[e] != '>' && x[e] != '/') ++e;
        std::string tag = x.substr(q, e - q);
        if (const size_t c = tag.find(':'); c != std::string::npos) tag = tag.substr(c + 1);
        const size_t gt = x.find('>', lt);
        if (gt == std::string::npos) return "";
        if (tag == name) {
            if (closing) --depth;
            else if (x[gt - 1] != '/') ++depth;
        }
        p = gt + 1;
    }
    return x.substr(start, p - start);
}

// Every element with this local name (outer XML), in document order.
inline std::vector<std::string> all(const std::string& x, const std::string& name) {
    std::vector<std::string> out;
    for (size_t p = findStart(x, name); p != std::string::npos;) {
        std::string el = elementAt(x, p, name);
        if (el.empty()) break;
        out.push_back(el);
        p = findStart(x, name, p + el.size());
    }
    return out;
}

inline std::string first(const std::string& x, const std::string& name) {
    const size_t p = findStart(x, name);
    return p == std::string::npos ? "" : elementAt(x, p, name);
}

inline std::string unescape(std::string s) {
    for (auto [from, to] : {std::pair<const char*, const char*>{"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&amp;", "&"}}) {
        for (size_t p = s.find(from); p != std::string::npos; p = s.find(from, p + 1)) s.replace(p, std::string(from).size(), to);
    }
    return s;
}

inline std::string escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c;
        }
    }
    return out;
}

// Text content of the first element with this local name (child elements included verbatim), trimmed.
inline std::string text(const std::string& x, const std::string& name) {
    const std::string el = first(x, name);
    const size_t open = el.find('>');
    const size_t close = el.rfind("</");
    if (open == std::string::npos || close == std::string::npos || close <= open) return "";
    std::string t = el.substr(open + 1, close - open - 1);
    const auto b = t.find_first_not_of(" \t\r\n"), e = t.find_last_not_of(" \t\r\n");
    return b == std::string::npos ? "" : unescape(t.substr(b, e - b + 1));
}

// Attribute of the element's start tag (element = outer XML from all()/first()).
inline std::string attr(const std::string& element, const std::string& name) {
    const std::string tag = element.substr(0, element.find('>'));
    for (size_t p = tag.find(name + "="); p != std::string::npos; p = tag.find(name + "=", p + 1)) {
        if (p > 0 && tag[p - 1] != ' ' && tag[p - 1] != '\t' && tag[p - 1] != '\n') continue;  // "xtoken=" ≠ "token="
        const size_t q = p + name.size() + 1;
        if (q >= tag.size() || (tag[q] != '"' && tag[q] != '\'')) continue;
        const size_t end = tag.find(tag[q], q + 1);
        if (end == std::string::npos) return "";
        return unescape(tag.substr(q + 1, end - q - 1));
    }
    return "";
}

// Replaces the text of the first element with this local name; false if there is none.
inline bool setText(std::string& x, const std::string& name, const std::string& value) {
    const size_t p = findStart(x, name);
    if (p == std::string::npos) return false;
    const size_t open = x.find('>', p);
    const size_t close = x.find("</", open);
    if (open == std::string::npos || close == std::string::npos || x[open - 1] == '/') return false;
    x.replace(open + 1, close - open - 1, escape(value));
    return true;
}

}  // namespace ccplc::xml
