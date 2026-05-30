#include "core/ini.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace sdr {

namespace {

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

} // namespace

bool Ini::load(const std::string& path) {
    std::ifstream in(path);
    if (!in) return false;

    std::string line;
    std::string section;
    while (std::getline(in, line)) {
        // Срезаем комментарии (# и ;), но не трогаем то, что до них.
        for (char marker : {'#', ';'}) {
            auto pos = line.find(marker);
            if (pos != std::string::npos) line = line.substr(0, pos);
        }
        line = trim(line);
        if (line.empty()) continue;

        if (line.front() == '[' && line.back() == ']') {
            section = trim(line.substr(1, line.size() - 2));
            continue;
        }

        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(line.substr(0, eq));
        std::string val = trim(line.substr(eq + 1));
        if (!key.empty()) data_[section][key] = val;
    }
    return true;
}

bool Ini::save(const std::string& path) const {
    std::ofstream out(path);
    if (!out) return false;
    for (const auto& [section, kv] : data_) {
        out << '[' << section << "]\n";
        for (const auto& [key, val] : kv) {
            out << key << " = " << val << '\n';
        }
        out << '\n';
    }
    return true;
}

bool Ini::has(const std::string& section, const std::string& key) const {
    auto s = data_.find(section);
    if (s == data_.end()) return false;
    return s->second.find(key) != s->second.end();
}

std::string Ini::getString(const std::string& section, const std::string& key,
                           const std::string& def) const {
    auto s = data_.find(section);
    if (s == data_.end()) return def;
    auto k = s->second.find(key);
    if (k == s->second.end()) return def;
    return k->second;
}

int Ini::getInt(const std::string& section, const std::string& key, int def) const {
    if (!has(section, key)) return def;
    try {
        return std::stoi(getString(section, key));
    } catch (...) {
        return def;
    }
}

double Ini::getDouble(const std::string& section, const std::string& key, double def) const {
    if (!has(section, key)) return def;
    try {
        return std::stod(getString(section, key));
    } catch (...) {
        return def;
    }
}

bool Ini::getBool(const std::string& section, const std::string& key, bool def) const {
    if (!has(section, key)) return def;
    std::string v = toLower(getString(section, key));
    if (v == "1" || v == "true" || v == "yes" || v == "on") return true;
    if (v == "0" || v == "false" || v == "no" || v == "off") return false;
    return def;
}

void Ini::set(const std::string& section, const std::string& key, const std::string& value) {
    data_[section][key] = value;
}

} // namespace sdr
