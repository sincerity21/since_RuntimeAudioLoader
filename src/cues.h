#pragma once

// Media-id filenames for one pack folder. A file counts when its basename matches
// {prefix}_{digits}.wav or {prefix}_{digits}.wem (case-insensitive). Digits after the
// LAST underscore before the extension are the media id (strict base-10, fits uint32).
// The prefix is ignored. Any other name is skipped. Two files with the same decimal:
// sort names case-insensitively and keep the later one.

#include "config.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

namespace ral {

struct CueFile {
    std::string fileName;
    std::uint32_t mediaId = 0;
};

inline std::string CueFileBase(const std::string& name) {
    const std::size_t slash = name.find_last_of("\\/");
    const std::string base = (slash == std::string::npos) ? name : name.substr(slash + 1);
    return ToLowerAscii(base);
}

inline bool HasSupportedAudioExt(const std::string& lower) {
    if (lower.size() < 4) {
        return false;
    }
    return lower.compare(lower.size() - 4, 4, ".wav") == 0
        || lower.compare(lower.size() - 4, 4, ".wem") == 0;
}

// True when basename is {anything}_{digits}.wav or {anything}_{digits}.wem. Digits must be
// non-empty, base-10, and fit in uint32 (strtoul, end at NUL after the digit run).
inline bool ParseMediaFileName(const std::string& name, std::uint32_t& outId) {
    const std::string key = CueFileBase(name);
    if (key.size() < 6) {
        return false;
    }
    if (!HasSupportedAudioExt(key)) {
        return false;
    }
    const std::string stem = key.substr(0, key.size() - 4);
    const std::size_t us = stem.find_last_of('_');
    // Require a non-empty prefix before the last underscore.
    if (us == std::string::npos || us == 0 || us + 1 >= stem.size()) {
        return false;
    }
    const std::string digits = stem.substr(us + 1);
    if (digits.empty()) {
        return false;
    }
    for (char c : digits) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long v = std::strtoul(digits.c_str(), &end, 10);
    if (!end || *end != '\0' || errno == ERANGE || v > 0xFFFFFFFFul) {
        return false;
    }
    outId = static_cast<std::uint32_t>(v);
    return true;
}

// Sort names case-insensitively (FileNameLess), parse, skip bad names into *skipped,
// and for a shared media id keep the later sorted name (log into *dupNotes).
inline std::vector<CueFile> DiscoverPackFiles(
    const std::vector<std::string>& names,
    std::vector<std::string>* skipped,
    std::vector<std::string>* dupNotes)
{
    std::vector<std::string> sorted = names;
    std::sort(sorted.begin(), sorted.end(), [](const std::string& a, const std::string& b) {
        return FileNameLess(CueFileBase(a), CueFileBase(b));
    });

    std::unordered_map<std::uint32_t, CueFile> byId;
    std::vector<std::uint32_t> order;
    order.reserve(sorted.size());

    for (const std::string& raw : sorted) {
        const std::string base = CueFileBase(raw);
        if (base.empty()) {
            continue;
        }
        std::uint32_t id = 0;
        if (!ParseMediaFileName(base, id)) {
            if (skipped) {
                skipped->push_back(base);
            }
            continue;
        }
        const auto it = byId.find(id);
        if (it != byId.end()) {
            if (dupNotes) {
                dupNotes->push_back(
                    "duplicate media id " + base + " replaces " + it->second.fileName);
            }
            it->second.fileName = base;
            continue;
        }
        CueFile row;
        row.fileName = base;
        row.mediaId = id;
        byId[id] = row;
        order.push_back(id);
    }

    std::vector<CueFile> out;
    out.reserve(order.size());
    for (std::uint32_t id : order) {
        out.push_back(byId[id]);
    }
    return out;
}

} // namespace ral
