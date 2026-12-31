#include "sync/files.h"
#define XXH_NAMESPACE LZ4_             // samma kod som i LZ4, som redan är med
#include <xxhash.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>

namespace fs = std::filesystem;

namespace netsync {

std::string mark_of(const std::string& path, uint64_t& size) {
    struct Known { uint64_t size; fs::file_time_type when; std::string mark; };
    static std::mutex lock;
    static std::map<std::string, Known> known;
    std::error_code ec;
    const fs::path p = fs::u8path(path);
    if (!fs::is_regular_file(p, ec)) return {};
    size = fs::file_size(p, ec);
    if (ec) return {};
    const auto when = fs::last_write_time(p, ec);
    {
        std::lock_guard<std::mutex> l(lock);
        if (const auto it = known.find(path); it != known.end() && it->second.size == size && it->second.when == when) return it->second.mark;
    }
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    constexpr uint64_t PART = 256 * 1024, PARTS = 24;
    std::vector<char> buf(PART);
    uint64_t h = size;
    // Små filer läses hela. I stora tas prov, alltid från början och slutet.
    const uint64_t parts = size <= PART * PARTS ? (size + PART - 1) / PART : PARTS;
    for (uint64_t k = 0; k < parts; ++k) {
        const uint64_t at = size <= PART * PARTS ? k * PART : (size - PART) / (PARTS - 1) * k + (k == PARTS - 1 ? (size - PART) % (PARTS - 1) : 0);
        const uint64_t n = std::min<uint64_t>(PART, size - at);
        f.seekg(std::streamoff(at));
        if (!f.read(buf.data(), std::streamsize(n))) return {};
        h = XXH64(buf.data(), size_t(n), h);
    }
    char text[40];
    std::snprintf(text, sizeof text, "%llx-%016llx", static_cast<unsigned long long>(size), static_cast<unsigned long long>(h));
    std::lock_guard<std::mutex> l(lock);
    known[path] = {size, when, text};
    return text;
}

bool safe_name(const std::string& n) {
    if (n.empty() || n.size() > 240 || n[0] == '.' || n.back() == '.' || n.back() == ' ') return false;
    return std::none_of(n.begin(), n.end(), [](unsigned char c) { return c < 32 || std::string("/\\:*?\"<>|").find(char(c)) != std::string::npos; });
}

std::vector<File> name_files(const std::vector<std::string>& paths, std::map<std::string, std::string>& names) {
    std::vector<File> out;
    std::set<std::string> taken, seen;
    // Windows och Mac skiljer inte på stora och små bokstäver.
    auto low = [](std::string s) { for (char& c : s) if (static_cast<unsigned char>(c) < 128) c = char(std::tolower(c)); return s; };
    for (const auto& [path, name] : names) taken.insert(low(name));
    for (const std::string& path : paths) {
        if (path.empty() || !seen.insert(path).second) continue;
        const fs::path p = fs::u8path(path);
        std::string stem = p.stem().u8string(), ext = p.extension().u8string();
        // Namnet ska gå att använda på både Windows och Mac.
        for (std::string* s : {&stem, &ext}) for (char& c : *s) if (static_cast<unsigned char>(c) < 32 || std::string("/\\:*?\"<>|").find(c) != std::string::npos) c = '_';
        if (stem.empty() || stem[0] == '.') stem = "_" + stem;
        File f;
        f.path = path;
        if (const auto it = names.find(path); it != names.end()) { f.name = it->second; out.push_back(std::move(f)); continue; }
        for (int n = 1;; ++n) {
            f.name = stem + (n > 1 ? " (" + std::to_string(n) + ")" : "") + ext;
            if (taken.insert(low(f.name)).second) break;
        }
        names[path] = f.name;
        out.push_back(std::move(f));
    }
    return out;
}

}
