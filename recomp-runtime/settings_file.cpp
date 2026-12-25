/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "settings_file.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#endif
#include "atomic_file.h"

#include <cctype>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

namespace {

struct Parser {
    const std::string &text;
    std::size_t at = 0u;

    void space()
    {
        while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at]))) ++at;
    }
    bool take(char c)
    {
        if (at >= text.size() || text[at] != c) return false;
        ++at;
        return true;
    }
    bool digits()
    {
        const std::size_t start = at;
        while (at < text.size() && std::isdigit(static_cast<unsigned char>(text[at]))) ++at;
        return at > start;
    }
    bool string(std::string *out)
    {
        const std::size_t start = at;
        if (!take('"')) return false;
        while (!take('"')) {
            if (at >= text.size() || static_cast<unsigned char>(text[at]) < 0x20u) return false;
            if (text[at++] != '\\') continue;
            if (take('u')) {
                for (int i = 0; i < 4; ++i, ++at)
                    if (at >= text.size() || !std::isxdigit(static_cast<unsigned char>(text[at]))) return false;
            } else if (at >= text.size() || std::string("\"\\/bfnrt").find(text[at++]) == std::string::npos) return false;
        }
        if (out != nullptr) *out = text.substr(start, at - start);
        return true;
    }
    bool number()
    {
        take('-');
        if (!take('0') && !digits()) return false;
        if (take('.') && !digits()) return false;
        if (!take('e') && !take('E')) return true;
        if (!take('+')) take('-');
        return digits();
    }
    bool nested(char close, int depth)
    {
        ++at;
        space();
        if (take(close)) return true;
        do {
            space();
            if (close == '}') {
                if (!string(nullptr)) return false;
                space();
                if (!take(':')) return false;
                space();
            }
            if (!value(nullptr, depth + 1)) return false;
            space();
        } while (take(','));
        return take(close);
    }
    /* A value's source text. */
    bool value(std::string *out, int depth = 0)
    {
        const std::size_t start = at;
        if (at >= text.size() || depth > 32) return false;
        bool ok = false;
        if (text[at] == '"') ok = string(nullptr);
        else if (text[at] == '{') ok = nested('}', depth);
        else if (text[at] == '[') ok = nested(']', depth);
        else {
            for (const char *word : {"true", "false", "null"})
                if (text.compare(at, std::strlen(word), word) == 0) {
                    at += std::strlen(word);
                    ok = true;
                    break;
                }
            ok = ok || number();
        }
        if (ok && out != nullptr) *out = text.substr(start, at - start);
        return ok;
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
    RecompSettingsEntries parsed;
    Parser p{text};
    p.space();
    if (p.at >= text.size() || text[p.at] != '{') return false;
    ++p.at;
    p.space();
    if (p.at < text.size() && text[p.at] == '}') {
        if (!p.end()) return false;
        *entries = std::move(parsed);
        return true;
    }
    for (;;) {
        std::string key, value;
        p.space();
        if (!p.string(&key)) return false;
        p.space();
        if (p.at >= text.size() || text[p.at] != ':') return false;
        ++p.at;
        p.space();
        if (!p.value(&value)) return false;
        parsed.emplace_back(key.substr(1u, key.size() - 2u), value);
        p.space();
        if (p.at < text.size() && text[p.at] == ',') {
            ++p.at;
            continue;
        }
        if (!p.end()) return false;
        *entries = std::move(parsed);
        return true;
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
    std::vector<char> temporary(path.size() + 64u);
    FILE *file = recomp_atomic_open(path.c_str(), temporary.data(), temporary.size());
    return file != nullptr &&
        recomp_atomic_commit(file, temporary.data(), path.c_str(), std::fwrite(out.data(), 1u, out.size(), file) == out.size());
}
