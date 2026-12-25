#pragma once

// RuntimeAudioLoader pack map. Pure C++14, no Win32, so the DLL and the offline tests share one parser.
 // A section is [All]/[*], a PlaneStringID, or a decimal PlaneID. Pack is the folder name under configs.
 // A trailing .bnk is stripped once, so Pack = viper.bnk is the folder viper.
 // Drop-in files under configs/ are merged in case-insensitive filename order (~ sorts after z,
 // same feel as ACE7 ~mods / TrueOrdnance). This header does not read wavs and does not install a hook.
 //
 // Pack= always APPENDS (re-entering a section does not wipe). Duplicate pack folder names in the
 // same stack are skipped. QueryPackStack is All packs, then the plane stack. MergePackStack uses
 // later-wins on a shared media id (plane overrides All; later ini / later Pack overrides earlier).

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ral {

// Folder under the mod directory. Nothing here opens the directory.
inline std::string PackFolderLabel(const std::string& pack) {
    return std::string("configs/") + pack + "/";
}

inline std::string Trim(const std::string& s) {
    std::size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) {
        ++a;
    }
    std::size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) {
        --b;
    }
    return s.substr(a, b - a);
}

inline std::string ToLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

inline std::string StripUtf8Bom(const std::string& s) {
    if (s.size() >= 3
        && static_cast<unsigned char>(s[0]) == 0xEF
        && static_cast<unsigned char>(s[1]) == 0xBB
        && static_cast<unsigned char>(s[2]) == 0xBF)
    {
        return s.substr(3);
    }
    return s;
}

inline std::string StripQuotes(const std::string& s) {
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

// Same distinction as TrueOrdnance: the whole token is a base-10 integer (strtol, base 10), or it is not.
 // Leading zeros stay decimal. A trailing junk character makes the token not an integer.
inline bool ParseIntStrict(const std::string& raw, int& out) {
    const std::string s = Trim(raw);
    if (s.empty()) {
        return false;
    }
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (!end || *end != '\0') {
        return false;
    }
    out = static_cast<int>(v);
    return true;
}

inline bool ParseBoolToken(const std::string& raw, bool fallback, bool* outValid) {
    const std::string v = ToLowerAscii(Trim(StripQuotes(Trim(raw))));
    if (outValid) {
        *outValid = true;
    }
    if (v == "1" || v == "true" || v == "yes" || v == "on") {
        return true;
    }
    if (v == "0" || v == "false" || v == "no" || v == "off") {
        return false;
    }
    if (outValid) {
        *outValid = false;
    }
    return fallback;
}

// PlaneStringID token: letters, digits, underscore. Not a path and not a skin-slot header.
inline bool IsPlaneStringToken(const std::string& lower) {
    if (lower.empty()) {
        return false;
    }
    for (char c : lower) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (!(std::isalnum(uc) || c == '_')) {
            return false;
        }
    }
    return true;
}

// Pack folder name under configs. A trailing .bnk is stripped once.
 // Rejects empty names and anything that is not a single folder name (slashes, dots, colon).
inline bool NormalizePackId(const std::string& raw, std::string& out) {
    std::string s = ToLowerAscii(Trim(StripQuotes(Trim(raw))));
    if (s.size() >= 4 && s.compare(s.size() - 4, 4, ".bnk") == 0) {
        s.resize(s.size() - 4);
    }
    if (s.empty()) {
        return false;
    }
    const unsigned char first = static_cast<unsigned char>(s[0]);
    if (!(std::isalnum(first) || s[0] == '_')) {
        return false;
    }
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const unsigned char uc = static_cast<unsigned char>(c);
        if (!(std::isalnum(uc) || c == '_' || c == '-')) {
            return false;
        }
    }
    out = s;
    return true;
}

enum class SectionKind {
    General = 0,
    PlaneString = 1,
    PlaneId = 2,
    All = 3,
    Invalid = 4
};

struct SectionRef {
    SectionKind kind = SectionKind::Invalid;
    std::string planeString;
    int planeId = -1;
};

inline std::string ShortToken(const std::string& s) {
    if (s.size() <= 80) {
        return s;
    }
    return s.substr(0, 80);
}

// General is reserved for VerboseLogging. [All] / [*] is the universal pack stack.
 // A usable PlaneID is a strict base-10 integer >= 0. Any other letter/digit/underscore token
 // is a PlaneStringID (* is only valid as the All alias, not as a plane string).
inline SectionRef ClassifySection(const std::string& rawHeader, std::string& outWarning) {
    SectionRef ref;
    outWarning.clear();
    const std::string trimmed = Trim(rawHeader);
    if (trimmed.empty()) {
        outWarning = "empty section";
        return ref;
    }
    const std::string lower = ToLowerAscii(trimmed);
    if (lower == "general") {
        ref.kind = SectionKind::General;
        return ref;
    }
    if (lower == "all" || lower == "*") {
        ref.kind = SectionKind::All;
        return ref;
    }

    errno = 0;
    int id = 0;
    if (ParseIntStrict(trimmed, id)) {
        if (errno == ERANGE || id < 0) {
            outWarning = "unusable PlaneID [" + ShortToken(trimmed) + "]";
            return ref;
        }
        ref.kind = SectionKind::PlaneId;
        ref.planeId = id;
        return ref;
    }
    if (IsPlaneStringToken(lower)) {
        ref.kind = SectionKind::PlaneString;
        ref.planeString = lower;
        return ref;
    }
    outWarning = "unrecognized section [" + ShortToken(trimmed) + "]";
    return ref;
}

struct PackEntry {
    std::string pack;
    int seq = 0;
};

struct Assignment {
    std::vector<std::string> packs;
    std::vector<PackEntry> entries;
    int order = 0;
};

struct Config {
    bool verboseLogging = true;
    Assignment all;
    std::unordered_map<std::string, Assignment> byString;
    std::unordered_map<int, Assignment> byId;
    std::vector<std::string> warnings;
    int nextOrder = 1;
    int nextSeq = 1;
};

inline std::size_t AssignmentCount(const Config& cfg) {
    std::size_t n = 0;
    if (!cfg.all.packs.empty()) {
        ++n;
    }
    for (const auto& kv : cfg.byString) {
        if (!kv.second.packs.empty()) {
            ++n;
        }
    }
    for (const auto& kv : cfg.byId) {
        if (!kv.second.packs.empty()) {
            ++n;
        }
    }
    return n;
}

inline std::string SectionLabel(const SectionRef& section) {
    if (section.kind == SectionKind::All) {
        return "All";
    }
    if (section.kind == SectionKind::PlaneString) {
        return section.planeString;
    }
    if (section.kind == SectionKind::PlaneId) {
        char buf[32] = {};
        std::snprintf(buf, sizeof(buf), "%d", section.planeId);
        return buf;
    }
    if (section.kind == SectionKind::General) {
        return "General";
    }
    return "?";
}

inline std::string FormatPackStack(const std::vector<std::string>& packs) {
    if (packs.empty()) {
        return {};
    }
    std::string out = packs[0];
    for (std::size_t i = 1; i < packs.size(); ++i) {
        out += ", ";
        out += packs[i];
    }
    return out;
}

inline bool PackListContains(const std::vector<std::string>& packs, const std::string& pack) {
    for (const std::string& existing : packs) {
        if (existing == pack) {
            return true;
        }
    }
    return false;
}

// First visit creates the assignment. Re-entry keeps packs and order (drop-in append model).
inline void EnsureAssignment(Config& cfg, const SectionRef& section) {
    if (section.kind == SectionKind::All) {
        if (cfg.all.order == 0) {
            cfg.all.order = cfg.nextOrder++;
        }
        return;
    }
    if (section.kind == SectionKind::PlaneString) {
        if (cfg.byString.find(section.planeString) == cfg.byString.end()) {
            Assignment row;
            row.order = cfg.nextOrder++;
            cfg.byString[section.planeString] = row;
        }
        return;
    }
    if (section.kind == SectionKind::PlaneId) {
        if (cfg.byId.find(section.planeId) == cfg.byId.end()) {
            Assignment row;
            row.order = cfg.nextOrder++;
            cfg.byId[section.planeId] = row;
        }
    }
}

// Valid Pack APPENDS when the folder id is new in that stack. Invalid Pack is skipped by the caller.
inline void AppendPack(Config& cfg, const SectionRef& section, const std::string& pack) {
    if (section.kind == SectionKind::All) {
        if (!PackListContains(cfg.all.packs, pack)) {
            cfg.all.packs.push_back(pack);
            PackEntry entry;
            entry.pack = pack;
            entry.seq = cfg.nextSeq++;
            cfg.all.entries.push_back(entry);
        }
        return;
    }
    if (section.kind == SectionKind::PlaneString) {
        const auto it = cfg.byString.find(section.planeString);
        if (it == cfg.byString.end()) {
            return;
        }
        if (!PackListContains(it->second.packs, pack)) {
            it->second.packs.push_back(pack);
            PackEntry entry;
            entry.pack = pack;
            entry.seq = cfg.nextSeq++;
            it->second.entries.push_back(entry);
        }
        return;
    }
    if (section.kind == SectionKind::PlaneId) {
        const auto it = cfg.byId.find(section.planeId);
        if (it == cfg.byId.end()) {
            return;
        }
        if (!PackListContains(it->second.packs, pack)) {
            it->second.packs.push_back(pack);
            PackEntry entry;
            entry.pack = pack;
            entry.seq = cfg.nextSeq++;
            it->second.entries.push_back(entry);
        }
    }
}

inline void AddWarning(Config& cfg, const std::string& sourceName, const std::string& message) {
    if (sourceName.empty()) {
        cfg.warnings.push_back(message);
    } else {
        cfg.warnings.push_back(sourceName + ": " + message);
    }
}

// Case-insensitive filename order, then raw bytes when the names differ only by case.
 // Same key TrueOrdnance / ACE7 ~mods use: ~ sorts after z, so a later name wins conflicts.
inline bool FileNameLess(const std::string& a, const std::string& b) {
    const std::size_t n = (a.size() < b.size()) ? a.size() : b.size();
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char ca = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(a[i])));
        const unsigned char cb = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(b[i])));
        if (ca != cb) {
            return ca < cb;
        }
    }
    if (a.size() != b.size()) {
        return a.size() < b.size();
    }
    return a < b;
}

// applyGeneral is for RuntimeAudioLoader.ini. A configs file only contributes plane sections.
inline void ParseIniInto(Config& cfg, const std::string& text, const std::string& sourceName, bool applyGeneral) {
    std::istringstream iss(text);
    std::string line;
    bool first = true;
    bool haveSection = false;
    SectionRef section;
    section.kind = SectionKind::General;

    while (std::getline(iss, line)) {
        if (first) {
            line = StripUtf8Bom(line);
            first = false;
        }
        const std::size_t cpos = line.find_first_of(";#");
        if (cpos != std::string::npos) {
            line.erase(cpos);
        }
        line = Trim(line);
        if (line.empty()) {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            std::string warning;
            section = ClassifySection(line.substr(1, line.size() - 2), warning);
            haveSection = true;
            if (!warning.empty()) {
                AddWarning(cfg, sourceName, warning);
            }
            if (section.kind == SectionKind::PlaneString
                || section.kind == SectionKind::PlaneId
                || section.kind == SectionKind::All)
            {
                EnsureAssignment(cfg, section);
            }
            continue;
        }

        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = ToLowerAscii(Trim(line.substr(0, eq)));
        const std::string val = Trim(line.substr(eq + 1));
        if (key.empty()) {
            continue;
        }

        const bool inGeneral = !haveSection || section.kind == SectionKind::General;
        if (inGeneral) {
            if (key == "verboselog") {
                if (applyGeneral) {
                    bool ok = true;
                    cfg.verboseLogging = ParseBoolToken(val, cfg.verboseLogging, &ok);
                    if (!ok) {
                        AddWarning(cfg, sourceName, "unrecognized VerboseLog");
                    }
                } else {
                    AddWarning(cfg, sourceName, "VerboseLog ignored in a configs file");
                }
            } else if (key == "verboselogging") {
                if (applyGeneral) {
                    AddWarning(cfg, sourceName,
                        "Outdated RuntimeAudioLoader.ini key 'VerboseLogging' detected — replace RuntimeAudioLoader.ini with the latest template (use VerboseLog under [General]).");
                } else {
                    AddWarning(cfg, sourceName, "VerboseLog ignored in a configs file");
                }
            } else if (key == "pack") {
                AddWarning(cfg, sourceName, "Pack ignored outside [All] or a plane section");
            }
            continue;
        }
        if (section.kind == SectionKind::Invalid) {
            continue;
        }
        if (key != "pack") {
            AddWarning(cfg, sourceName, "ignored key " + key + " in [" + SectionLabel(section) + "]");
            continue;
        }

        std::string pack;
        if (!NormalizePackId(val, pack)) {
            AddWarning(cfg, sourceName, "invalid Pack in [" + SectionLabel(section) + "]");
            continue;
        }
        AppendPack(cfg, section, pack);
    }
}

inline Config ParseIniText(const std::string& text) {
    Config cfg;
    ParseIniInto(cfg, text, "", true);
    return cfg;
}

struct NamedIni {
    std::string fileName;
    std::string text;
};

// mainText is RuntimeAudioLoader.ini (VerboseLogging, and any All/plane section written there).
 // dropins are configs\*.ini. Sorted by FileNameLess (~ after z); Pack lines append across files.
inline Config LoadPackMap(const std::string& mainText, std::vector<NamedIni> dropins) {
    Config cfg;
    ParseIniInto(cfg, mainText, "RuntimeAudioLoader.ini", true);
    std::sort(dropins.begin(), dropins.end(), [](const NamedIni& a, const NamedIni& b) {
        return FileNameLess(a.fileName, b.fileName);
    });
    for (const NamedIni& file : dropins) {
        ParseIniInto(cfg, file.text, file.fileName, false);
    }
    return cfg;
}

inline const Assignment* ResolveAssignment(const Config& cfg, const char* planeStringId, int planeId) {
    const Assignment* best = nullptr;
    if (planeStringId && planeStringId[0] != '\0') {
        const std::string key = ToLowerAscii(Trim(std::string(planeStringId)));
        if (!key.empty()) {
            const auto it = cfg.byString.find(key);
            if (it != cfg.byString.end()) {
                best = &it->second;
            }
        }
    }
    if (planeId >= 0) {
        const auto it = cfg.byId.find(planeId);
        if (it != cfg.byId.end()) {
            if (!best || it->second.order > best->order) {
                best = &it->second;
            }
        }
    }
    return best;
}

inline void AppendUniquePacks(std::vector<std::string>& out, const std::vector<std::string>& packs) {
    for (const std::string& pack : packs) {
        if (!PackListContains(out, pack)) {
            out.push_back(pack);
        }
    }
}

// All packs first, then [PlaneStringID] and [PlaneID] entries merged in INI load/line order.
// Empty only when none match.
inline bool QueryPackStack(
    const Config& cfg,
    const char* planeStringId,
    int planeId,
    std::vector<std::string>& outPacks)
{
    outPacks.clear();
    AppendUniquePacks(outPacks, cfg.all.packs);

    std::vector<PackEntry> planeEntries;
    if (planeStringId && planeStringId[0] != '\0') {
        const std::string key = ToLowerAscii(Trim(std::string(planeStringId)));
        if (!key.empty()) {
            const auto it = cfg.byString.find(key);
            if (it != cfg.byString.end()) {
                planeEntries.insert(planeEntries.end(), it->second.entries.begin(), it->second.entries.end());
            }
        }
    }
    if (planeId >= 0) {
        const auto it = cfg.byId.find(planeId);
        if (it != cfg.byId.end()) {
            planeEntries.insert(planeEntries.end(), it->second.entries.begin(), it->second.entries.end());
        }
    }
    std::sort(planeEntries.begin(), planeEntries.end(), [](const PackEntry& a, const PackEntry& b) {
        return a.seq < b.seq;
    });
    for (const PackEntry& entry : planeEntries) {
        if (!PackListContains(outPacks, entry.pack)) {
            outPacks.push_back(entry.pack);
        }
    }
    return !outPacks.empty();
}

// ABI helper: primary/first pack only.
inline bool QueryPack(const Config& cfg, const char* planeStringId, int planeId, std::string& outPack) {
    std::vector<std::string> packs;
    if (!QueryPackStack(cfg, planeStringId, planeId, packs) || packs.empty()) {
        outPack.clear();
        return false;
    }
    outPack = packs.front();
    return true;
}

// 1 = stem copied, 0 = original cue, -1 = a pack is recorded but outPack cannot hold stem + NUL.
inline int WritePackResult(bool found, const std::string& pack, char* outPack, int outCap) {
    if (!found) {
        if (outPack && outCap > 0) {
            outPack[0] = '\0';
        }
        return 0;
    }
    if (!outPack || outCap <= 0 || static_cast<std::size_t>(outCap) <= pack.size()) {
        return -1;
    }
    std::memcpy(outPack, pack.data(), pack.size());
    outPack[pack.size()] = '\0';
    return 1;
}

struct ListedPack {
    std::string keyLabel;
    std::vector<std::string> packs;
    int order = 0;
};

inline std::vector<ListedPack> ListAssignments(const Config& cfg) {
    std::vector<ListedPack> rows;
    rows.reserve(1 + cfg.byString.size() + cfg.byId.size());
    if (!cfg.all.packs.empty()) {
        ListedPack row;
        row.keyLabel = "All";
        row.packs = cfg.all.packs;
        row.order = cfg.all.order;
        rows.push_back(row);
    }
    for (const auto& kv : cfg.byString) {
        if (kv.second.packs.empty()) {
            continue;
        }
        ListedPack row;
        row.keyLabel = "PlaneStringID " + kv.first;
        row.packs = kv.second.packs;
        row.order = kv.second.order;
        rows.push_back(row);
    }
    for (const auto& kv : cfg.byId) {
        if (kv.second.packs.empty()) {
            continue;
        }
        char buf[32] = {};
        std::snprintf(buf, sizeof(buf), "%d", kv.first);
        ListedPack row;
        row.keyLabel = std::string("PlaneID ") + buf;
        row.packs = kv.second.packs;
        row.order = kv.second.order;
        rows.push_back(row);
    }
    std::sort(rows.begin(), rows.end(), [](const ListedPack& a, const ListedPack& b) {
        if (a.order != b.order) {
            return a.order < b.order;
        }
        return a.keyLabel < b.keyLabel;
    });
    return rows;
}

inline std::string FormatAssignmentLine(const ListedPack& row) {
    const std::string stack = FormatPackStack(row.packs);
    if (stack.empty()) {
        return row.keyLabel + " -> (empty stack)";
    }
    std::string folders;
    for (std::size_t i = 0; i < row.packs.size(); ++i) {
        if (i > 0) {
            folders += ", ";
        }
        folders += PackFolderLabel(row.packs[i]);
    }
    return row.keyLabel + " -> " + stack + " (" + folders + ")";
}

inline bool WideRegionStarts(const wchar_t* chars, int count, const wchar_t* lit) {
    int i = 0;
    for (; lit[i] != 0; ++i) {
        if (i >= count || chars[i] != lit[i]) {
            return false;
        }
    }
    return true;
}

inline bool WideRegionHas(const wchar_t* chars, int count, const wchar_t* lit) {
    int n = 0;
    while (lit[n] != 0) {
        ++n;
    }
    if (n == 0 || n > count) {
        return false;
    }
    for (int i = 0; i + n <= count; ++i) {
        int j = 0;
        for (; j < n; ++j) {
            if (chars[i + j] != lit[j]) {
                break;
            }
        }
        if (j == n) {
            return true;
        }
    }
    return false;
}

// Alert and machine-voice names posted with APlayerPlane* in rdx:
// HUD_ / DLC_HUD_ events containing ALERT, plus MachineV_ voice cues (MachineV_0001..0006).
// SEEKER and LOCKON posts do not carry the player plane in rdx, so they are rejected here.
inline bool IsAlertEventName(const wchar_t* chars, int count) {
    if (!chars || count <= 0) {
        return false;
    }
    while (count > 0 && chars[count - 1] == 0) {
        --count;
    }
    if (count <= 0) {
        return false;
    }
    if (WideRegionStarts(chars, count, L"MachineV_")) {
        return true;
    }
    const bool hud = WideRegionStarts(chars, count, L"HUD_")
        || WideRegionStarts(chars, count, L"DLC_HUD_");
    if (!hud || !WideRegionHas(chars, count, L"ALERT")) {
        return false;
    }
    if (WideRegionHas(chars, count, L"SEEKER") || WideRegionHas(chars, count, L"LOCKON")) {
        return false;
    }
    return true;
}

// True the first time this stem is claimed. An empty stem is never claimed.
inline bool ClaimStemOnce(std::unordered_set<std::string>& requested, const std::string& stem) {
    if (stem.empty()) {
        return false;
    }
    return requested.insert(stem).second;
}

inline bool PackStacksEqual(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

} // namespace ral
