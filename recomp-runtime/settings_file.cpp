/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "settings_file.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#endif
#include "atomic_file.h"

#include <cctype>
#include <fstream>
#include <sstream>

namespace {

struct Parser {
    const std::string &text;
    std::size_t at = 0u;

    void space()
    {
        while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at]))) ++at;
    }
    bool string(std::string *out)
    {
        if (at >= text.size() || text[at] != '"') return false;
        const std::size_t start = at++;
        while (at < text.size() && text[at] != '"') at += text[at] == '\\' ? 2u : 1u;
        if (at >= text.size()) return false;
        ++at;
        if (out != nullptr) *out = text.substr(start, at - start);
        return true;
    }
    /* A value's source text: a string, a nested object or array, or a scalar. */
    bool value(std::string *out)
    {
        const std::size_t start = at;
        if (at < text.size() && text[at] == '"') return string(out);
        int depth = 0;
        while (at < text.size()) {
            const char c = text[at];
            if (c == '"') {
                if (!string(nullptr)) return false;
                continue;
            }
            if (c == '{' || c == '[') ++depth;
            else if (c == '}' || c == ']') {
                if (depth == 0) break;
                --depth;
            } else if (c == ',' && depth == 0) break;
            ++at;
        }
        std::size_t end = at;
        while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1u]))) --end;
        *out = text.substr(start, end - start);
        return end > start;
    }
    /* The object's closing brace, with nothing after it. */
    bool end()
    {
        if (at >= text.size() || text[at] != '}') return false;
        ++at;
        space();
        return at == text.size();
    }
};

} // namespace

bool recomp_settings_read(const std::string &path, std::string *out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream s;
    s << in.rdbuf();
    *out = s.str();
    return !in.bad();
}

bool recomp_settings_parse(const std::string &text, RecompSettingsEntries *entries)
{
    Parser p{text};
    p.space();
    if (p.at >= text.size() || text[p.at] != '{') return false;
    ++p.at;
    p.space();
    if (p.at < text.size() && text[p.at] == '}') return p.end();
    for (;;) {
        std::string key, value;
        p.space();
        if (!p.string(&key)) return false;
        p.space();
        if (p.at >= text.size() || text[p.at] != ':') return false;
        ++p.at;
        p.space();
        if (!p.value(&value)) return false;
        entries->emplace_back(key.substr(1u, key.size() - 2u), value);
        p.space();
        if (p.at < text.size() && text[p.at] == ',') {
            ++p.at;
            continue;
        }
        return p.end();
    }
}

bool recomp_settings_string(const std::string &value, std::string *out)
{
    if (value.size() < 2u || value.front() != '"' || value.back() != '"' ||
        value.find('\\') != std::string::npos) return false;
    *out = value.substr(1u, value.size() - 2u);
    return true;
}

const std::string *recomp_settings_find(const RecompSettingsEntries &entries, const std::string &key)
{
    for (const auto &entry : entries)
        if (entry.first == key) return &entry.second;
    return nullptr;
}

void recomp_settings_put(RecompSettingsEntries *entries, const std::string &key, std::string value)
{
    for (auto &entry : *entries)
        if (entry.first == key) {
            entry.second = std::move(value);
            return;
        }
    entries->emplace_back(key, std::move(value));
}

bool recomp_settings_write(const std::string &path, const RecompSettingsEntries &entries)
{
    std::string out = "{";
    for (std::size_t i = 0u; i < entries.size(); ++i)
        out += (i == 0u ? "\n  \"" : ",\n  \"") + entries[i].first + "\": " + entries[i].second;
    out += "\n}\n";
    char temporary[1024];
    FILE *file = recomp_atomic_open(path.c_str(), temporary, sizeof temporary);
    return file != nullptr &&
        recomp_atomic_commit(file, temporary, path.c_str(), std::fwrite(out.data(), 1u, out.size(), file) == out.size());
}
