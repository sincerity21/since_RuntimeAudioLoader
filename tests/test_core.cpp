// Offline tests for the RuntimeAudioLoader pack map and media-id discovery.

#include "../src/config.h"
#include "../src/cues.h"
#include "../src/pack_cache.h"
#include "../src/wav_bank.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

int g_Failures = 0;
int g_Groups = 0;

void Pass(const char* name) {
    ++g_Groups;
    std::printf("[PASS] %s\n", name);
}

void Check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
        ++g_Failures;
    }
}

#define CHECK(x) Check((x), #x, __LINE__)

bool HasWarning(const ral::Config& cfg, const char* fragment) {
    for (const std::string& warning : cfg.warnings) {
        if (warning.find(fragment) != std::string::npos) {
            return true;
        }
    }
    return false;
}

void ExpectPack(const ral::Config& cfg, const char* planeString, int planeId, const char* pack) {
    std::string out = "stale";
    const bool found = ral::QueryPack(cfg, planeString, planeId, out);
    if (pack) {
        CHECK(found);
        CHECK(out == pack);
    } else {
        CHECK(!found);
        CHECK(out.empty());
    }
}

void ExpectStack(
    const ral::Config& cfg,
    const char* planeString,
    int planeId,
    const std::vector<std::string>& expected)
{
    std::vector<std::string> out;
    const bool found = ral::QueryPackStack(cfg, planeString, planeId, out);
    if (expected.empty()) {
        CHECK(!found);
        CHECK(out.empty());
        return;
    }
    CHECK(found);
    CHECK(out.size() == expected.size());
    for (std::size_t i = 0; i < expected.size() && i < out.size(); ++i) {
        CHECK(out[i] == expected[i]);
    }
}

void TestParseIntStrict() {
    int id = 99;
    CHECK(ral::ParseIntStrict("103", id) && id == 103);
    CHECK(ral::ParseIntStrict("  +42 ", id) && id == 42);
    CHECK(ral::ParseIntStrict("010", id) && id == 10);
    CHECK(ral::ParseIntStrict("0", id) && id == 0);
    CHECK(ral::ParseIntStrict("-4", id) && id == -4);
    CHECK(!ral::ParseIntStrict("", id));
    CHECK(!ral::ParseIntStrict("f18f", id));
    CHECK(!ral::ParseIntStrict("103abc", id));
    CHECK(!ral::ParseIntStrict("103.0", id));
    CHECK(!ral::ParseIntStrict("+", id));
    Pass("ParseIntStrict");
}

void TestBothForms() {
    const std::string text =
        "\xEF\xBB\xBF; sample\r\n"
        "[f18f]\r\n"
        "Pack = hornet\r\n"
        "\r\n"
        "[103]\r\n"
        "Pack = hornet\r\n";
    const ral::Config cfg = ral::ParseIniText(text);
    CHECK(cfg.warnings.empty());
    CHECK(cfg.verboseLogging);
    CHECK(ral::AssignmentCount(cfg) == 2);

    ExpectPack(cfg, "f18f", -1, "hornet");
    ExpectPack(cfg, "F18F", -1, "hornet");
    ExpectPack(cfg, "  f18f  ", -1, "hornet");
    ExpectPack(cfg, nullptr, 103, "hornet");
    ExpectPack(cfg, "f18f", 103, "hornet");
    ExpectPack(cfg, "fa18f", -1, nullptr);
    ExpectPack(cfg, nullptr, 7, nullptr);
    ExpectPack(cfg, nullptr, -1, nullptr);
    ExpectPack(cfg, "103", -1, nullptr);

    CHECK(ral::PackFolderLabel("hornet") == "configs/hornet/");

    const std::vector<ral::ListedPack> rows = ral::ListAssignments(cfg);
    CHECK(rows.size() == 2);
    CHECK(rows[0].keyLabel == "PlaneStringID f18f");
    CHECK(rows[0].packs.size() == 1);
    CHECK(rows[0].packs[0] == "hornet");
    CHECK(rows[1].keyLabel == "PlaneID 103");
    CHECK(ral::FormatAssignmentLine(rows[0]) ==
        "PlaneStringID f18f -> hornet (configs/hornet/)");
    Pass("BothForms");
}

void TestSectionSplitAndPrecedence() {
    const std::string text =
        "[General]\n"
        "VerboseLogging = 0\n"
        "[ F18F ]\n"
        "Pack = \"Hornet.BNK\" ; comment\n"
        "[+103]\n"
        "Pack = viper\n"
        "[103abc]\n"
        "Pack = other\n"
        "[f15_mtd]\n"
        "Pack = mudhen\n"
        "[f18f]\n"
        "Pack = shared\n";
    const ral::Config cfg = ral::ParseIniText(text);
    CHECK(!cfg.verboseLogging);
    CHECK(cfg.warnings.empty());
    CHECK(ral::AssignmentCount(cfg) == 4);
    // Re-entering [f18f] appends; PlaneID 103 was created later so it wins when both match.
    ExpectStack(cfg, "f18f", -1, { "hornet", "shared" });
    ExpectPack(cfg, "f18f", -1, "hornet");
    ExpectPack(cfg, "f18f", 103, "viper");
    ExpectPack(cfg, nullptr, 103, "viper");
    ExpectPack(cfg, "103abc", -1, "other");
    ExpectPack(cfg, "F15_MTD", -1, "mudhen");
    ExpectPack(cfg, "general", -1, nullptr);

    const std::string flipped =
        "[103]\n"
        "Pack = viper\n"
        "[f18f]\n"
        "Pack = hornet\n";
    const ral::Config laterString = ral::ParseIniText(flipped);
    ExpectPack(laterString, "f18f", 103, "hornet");
    ExpectStack(laterString, "f18f", 103, { "hornet" });

    const ral::Config onlyString = ral::ParseIniText("[f18f]\nPack = hornet\n");
    CHECK(ral::AssignmentCount(onlyString) == 1);
    ExpectPack(onlyString, nullptr, 103, nullptr);
    ExpectPack(onlyString, "f18f", -1, "hornet");
    Pass("SectionSplitAndPrecedence");
}

void TestRejects() {
    const std::string text =
        "Pack = hornet\n"
        "VerboseLogging = maybe\n"
        "[f18f]\n"
        "Pack = hornet\n"
        "Pack = ../game_se\n"
        "Bank = nope\n"
        "[-3]\n"
        "Pack = hornet\n"
        "[f18f : 12]\n"
        "Pack = hornet\n"
        "[2147483648]\n"
        "Pack = hornet\n"
        "[]\n"
        "[General]\n"
        "Pack = hornet\n"
        "[fa18f]\n"
        "Pack = .bnk\n"
        "Pack =\n"
        "Pack = hornet.bnk.bnk\n";
    const ral::Config cfg = ral::ParseIniText(text);
    CHECK(HasWarning(cfg, "Pack ignored outside [All] or a plane section"));
    CHECK(HasWarning(cfg, "unrecognized VerboseLogging"));
    CHECK(HasWarning(cfg, "invalid Pack in [f18f]"));
    CHECK(HasWarning(cfg, "ignored key bank in [f18f]"));
    CHECK(HasWarning(cfg, "unusable PlaneID [-3]"));
    CHECK(HasWarning(cfg, "unrecognized section [f18f : 12]"));
    CHECK(HasWarning(cfg, "unusable PlaneID [2147483648]"));
    CHECK(HasWarning(cfg, "empty section"));
    CHECK(HasWarning(cfg, "invalid Pack in [fa18f]"));
    CHECK(ral::AssignmentCount(cfg) == 1);
    ExpectPack(cfg, "f18f", -1, "hornet");
    ExpectPack(cfg, "fa18f", -1, nullptr);
    ExpectPack(cfg, nullptr, -3, nullptr);

    char buf[8] = {'x', 'x', 'x', 'x', 'x', 'x', 'x', 'x'};
    CHECK(ral::WritePackResult(false, "", buf, 8) == 0);
    CHECK(buf[0] == '\0');
    std::memcpy(buf, "xxxxxxxx", 8);
    CHECK(ral::WritePackResult(true, "hornet", buf, 6) == -1);
    CHECK(buf[0] == 'x');
    CHECK(ral::WritePackResult(true, "hornet", buf, 7) == 1);
    CHECK(std::strcmp(buf, "hornet") == 0);
    CHECK(ral::WritePackResult(true, "hornet", nullptr, 0) == -1);
    Pass("Rejects");
}

void TestConfigsOrder() {
    const bool tenBeforeTwo = ral::FileNameLess("10.ini", "2.ini");
    const bool twoBeforeTen = ral::FileNameLess("2.ini", "10.ini");
    const bool lowerBeforeUpperTie = ral::FileNameLess("A.ini", "a.ini");
    CHECK(tenBeforeTwo);
    CHECK(!twoBeforeTen);
    CHECK(lowerBeforeUpperTie);
    CHECK(ral::FileNameLess("f16c.ini", "f18f.ini"));
    CHECK(ral::FileNameLess("a.ini", "B.ini"));

    std::vector<ral::NamedIni> files;
    ral::NamedIni laterF18;
    laterF18.fileName = "m.ini";
    laterF18.text = "[f18f]\nPack = late\n";
    ral::NamedIni earlierF18;
    earlierF18.fileName = "a.ini";
    earlierF18.text = "[f18f]\nPack = viper\n[General]\nVerboseLogging = 1\n";
    ral::NamedIni ten;
    ten.fileName = "10.ini";
    ten.text = "[5]\nPack = hornet\n";
    ral::NamedIni two;
    two.fileName = "2.ini";
    two.text = "[+5]\nPack = viper\n";
    ral::NamedIni f16;
    f16.fileName = "f16c.ini";
    f16.text = "[f16c]\nPack = viper\n";
    ral::NamedIni f18example;
    f18example.fileName = "f18f.ini";
    f18example.text = "[F18F]\nPack = \"Hornet.bnk\"\n";
    files.push_back(two);
    files.push_back(f18example);
    files.push_back(ten);
    files.push_back(laterF18);
    files.push_back(f16);
    files.push_back(earlierF18);

    const ral::Config cfg = ral::LoadPackMap(
        "[General]\nVerboseLogging = 0\n[f18f]\nPack = shared\n",
        files);
    CHECK(!cfg.verboseLogging);
    CHECK(HasWarning(cfg, "VerboseLogging ignored in a configs file"));
    // main shared + a.ini viper + f18f.ini hornet + m.ini late; QueryPack is the first entry.
    ExpectStack(cfg, "f18f", -1, { "shared", "viper", "hornet", "late" });
    ExpectPack(cfg, "f18f", -1, "shared");
    // 10.ini before 2.ini by FileNameLess → hornet then viper.
    ExpectStack(cfg, nullptr, 5, { "hornet", "viper" });
    ExpectPack(cfg, nullptr, 5, "hornet");
    ExpectPack(cfg, "f16c", -1, "viper");
    ExpectPack(cfg, "F16C", -1, "viper");
    ExpectPack(cfg, "fa18f", -1, nullptr);
    ExpectPack(cfg, "103", -1, nullptr);

    // Stack append inside one section.
    std::vector<ral::NamedIni> one;
    ral::NamedIni only;
    only.fileName = "b.ini";
    only.text = "[0103]\nPack = hornet\nPack = viper\n";
    one.push_back(only);
    const ral::Config stacked = ral::LoadPackMap("", one);
    CHECK(stacked.verboseLogging);
    ExpectPack(stacked, nullptr, 103, "hornet");
    ExpectStack(stacked, nullptr, 103, { "hornet", "viper" });
    ExpectStack(stacked, "f18f", 103, { "hornet", "viper" });
    Pass("ConfigsOrder");
}

void TestStackedPacks() {
    const ral::Config cfg = ral::ParseIniText(
        "VerboseLog = off\n"
        "[0]\n"
        "Pack = hornet\n"
        "Pack = viper\n"
        "[0103]\n"
        "PACK = 'Hornet'\n"
        "Pack = weapons\n");
    CHECK(!cfg.verboseLogging);
    CHECK(cfg.warnings.empty());
    CHECK(ral::AssignmentCount(cfg) == 2);
    ExpectPack(cfg, nullptr, 0, "hornet");
    ExpectStack(cfg, nullptr, 0, { "hornet", "viper" });
    ExpectStack(cfg, nullptr, 103, { "hornet", "weapons" });

    // Later ini appends; does not wipe the earlier stack.
    std::vector<ral::NamedIni> files;
    ral::NamedIni early;
    early.fileName = "a.ini";
    early.text = "[f18f]\nPack = cockpit\nPack = weapons\n";
    ral::NamedIni late;
    late.fileName = "z.ini";
    late.text = "[f18f]\nPack = solo\n";
    files.push_back(late);
    files.push_back(early);
    const ral::Config appended = ral::LoadPackMap("", files);
    ExpectStack(appended, "f18f", -1, { "cockpit", "weapons", "solo" });
    ExpectPack(appended, "f18f", -1, "cockpit");

    // Re-entering the same section in one file appends.
    const ral::Config reset = ral::ParseIniText(
        "[f18f]\n"
        "Pack = a\n"
        "Pack = b\n"
        "[f18f]\n"
        "Pack = c\n");
    ExpectStack(reset, "f18f", -1, { "a", "b", "c" });
    Pass("StackedPacks");
}

void TestMergeStackWins() {
    std::vector<ral::PackCueView> ordered;
    ral::PackCueView a;
    a.packName = "upper";
    a.fileName = "1_10.wav";
    a.mediaId = 10;
    a.accepted = true;
    a.block = reinterpret_cast<void*>(1);
    a.size = 4;
    a.capacity = 4;
    ordered.push_back(a);

    ral::PackCueView b;
    b.packName = "upper";
    b.fileName = "2_20.wav";
    b.mediaId = 20;
    b.accepted = true;
    b.block = reinterpret_cast<void*>(2);
    b.size = 4;
    b.capacity = 4;
    ordered.push_back(b);

    ral::PackCueView c;
    c.packName = "lower";
    c.fileName = "3_10.wav";
    c.mediaId = 10;
    c.accepted = true;
    c.block = reinterpret_cast<void*>(3);
    c.size = 8;
    c.capacity = 8;
    ordered.push_back(c);

    ral::PackCueView d;
    d.packName = "lower";
    d.fileName = "4_30.wav";
    d.mediaId = 30;
    d.accepted = true;
    d.block = reinterpret_cast<void*>(4);
    d.size = 4;
    d.capacity = 4;
    ordered.push_back(d);

    // Later pack wins shared media id 10 (lower overrides upper).
    const std::vector<ral::MergedCue> merged = ral::MergePackStack(ordered);
    CHECK(merged.size() == 3);
    CHECK(merged[0].mediaId == 20);
    CHECK(merged[0].packName == "upper");
    CHECK(merged[1].mediaId == 10);
    CHECK(merged[1].block == reinterpret_cast<void*>(3));
    CHECK(merged[1].packName == "lower");
    CHECK(merged[2].mediaId == 30);
    CHECK(merged[2].packName == "lower");
    Pass("MergeStackWins");
}

void TestAllAndDropInPriority() {
    CHECK(ral::FileNameLess("hornet.ini", "~pack_b.ini"));
    CHECK(ral::FileNameLess("~pack_b.ini", "~~pack_b.ini"));
    CHECK(ral::FileNameLess("z.ini", "~a.ini"));

    const ral::Config allOnly = ral::ParseIniText(
        "[All]\n"
        "Pack = shared_alerts\n"
        "Pack = shared_alerts\n"
        "[*]\n"
        "Pack = shared_voice\n");
    CHECK(ral::AssignmentCount(allOnly) == 1);
    ExpectStack(allOnly, nullptr, -1, { "shared_alerts", "shared_voice" });
    ExpectStack(allOnly, "f22a", -1, { "shared_alerts", "shared_voice" });
    ExpectPack(allOnly, "f22a", -1, "shared_alerts");

    std::vector<ral::NamedIni> files;
    ral::NamedIni shared;
    shared.fileName = "00_shared.ini";
    shared.text = "[All]\nPack = shared_alerts\n";
    ral::NamedIni hornet;
    hornet.fileName = "hornet.ini";
    hornet.text = "[f18f]\nPack = hornet\n[f18e]\nPack = hornet\n";
    ral::NamedIni packB;
    packB.fileName = "~~pack_b.ini";
    packB.text = "[f18f]\nPack = pack_b\n[f18e]\nPack = pack_b\n";
    files.push_back(packB);
    files.push_back(hornet);
    files.push_back(shared);
    const ral::Config cfg = ral::LoadPackMap("", files);
    ExpectStack(cfg, "f18f", -1, { "shared_alerts", "hornet", "pack_b" });
    ExpectStack(cfg, "f18e", -1, { "shared_alerts", "hornet", "pack_b" });
    ExpectStack(cfg, "f16c", -1, { "shared_alerts" });
    ExpectPack(cfg, "f18f", -1, "shared_alerts");

    const std::vector<ral::ListedPack> rows = ral::ListAssignments(cfg);
    CHECK(rows.size() == 3);
    CHECK(rows[0].keyLabel == "All");
    CHECK(rows[0].packs.size() == 1);
    CHECK(rows[0].packs[0] == "shared_alerts");

    // Plane overrides All on the same media id (later in merged cue order).
    std::vector<ral::PackCueView> ordered;
    ral::PackCueView allCue;
    allCue.packName = "shared_alerts";
    allCue.fileName = "1_10.wav";
    allCue.mediaId = 10;
    allCue.accepted = true;
    allCue.block = reinterpret_cast<void*>(1);
    allCue.size = 4;
    allCue.capacity = 4;
    ordered.push_back(allCue);
    ral::PackCueView planeCue;
    planeCue.packName = "hornet";
    planeCue.fileName = "2_10.wav";
    planeCue.mediaId = 10;
    planeCue.accepted = true;
    planeCue.block = reinterpret_cast<void*>(2);
    planeCue.size = 8;
    planeCue.capacity = 8;
    ordered.push_back(planeCue);
    const std::vector<ral::MergedCue> merged = ral::MergePackStack(ordered);
    CHECK(merged.size() == 1);
    CHECK(merged[0].block == reinterpret_cast<void*>(2));
    CHECK(merged[0].packName == "hornet");
    Pass("AllAndDropInPriority");
}

bool EventIsAlert(const wchar_t* text) {
    int n = 0;
    while (text[n] != 0) {
        ++n;
    }
    return ral::IsAlertEventName(text, n);
}

void TestAlertNameAndOnce() {
    CHECK(EventIsAlert(L"HUD_MISL_ALERT_WARNING_Play"));
    CHECK(EventIsAlert(L"HUD_MISL_ALERT_DANGER_Stop"));
    CHECK(EventIsAlert(L"HUD_ALERT_ALTITUDE_Play"));
    CHECK(EventIsAlert(L"HUD_ALERT_OUT_OF_AREA_Stop"));
    CHECK(EventIsAlert(L"DLC_HUD_MISL_ALERT_CAUTION_STEALTH_Play"));
    CHECK(EventIsAlert(L"DLC_HUD_ALERT_EX01_NOISE_Play"));
    CHECK(ral::IsAlertEventName(L"HUD_MISL_ALERT_WARNING_Play", 28));

    CHECK(!EventIsAlert(L"HUD_MISL1_SEEKER_Play"));
    CHECK(!EventIsAlert(L"HUD_MISL2_LOCKON_Stop"));
    CHECK(!EventIsAlert(L"HUD_ALERT_SEEKER_Play"));
    CHECK(!EventIsAlert(L"hud_misl_alert_warning_play"));
    CHECK(!EventIsAlert(L"EHUDLoopingMachineVoiceType::MISSILE_ALERT"));
    CHECK(!ral::IsAlertEventName(nullptr, 4));
    CHECK(!ral::IsAlertEventName(L"", 0));

    std::unordered_set<std::string> requested;
    CHECK(ral::ClaimStemOnce(requested, "hornet"));
    CHECK(!ral::ClaimStemOnce(requested, "hornet"));
    CHECK(ral::ClaimStemOnce(requested, "viper"));
    CHECK(!ral::ClaimStemOnce(requested, ""));
    CHECK(requested.size() == 2);
    Pass("AlertNameAndOnce");
}

void TestMediaFileNames() {
    std::uint32_t id = 0;
    CHECK(ral::ParseMediaFileName("43_43281343.wav", id) && id == 43281343u);
    CHECK(ral::ParseMediaFileName("PULL_UP_43281343.WAV", id) && id == 43281343u);
    CHECK(ral::ParseMediaFileName("771_833713726.wav", id) && id == 833713726u);
    CHECK(ral::ParseMediaFileName("a_0.wav", id) && id == 0u);
    CHECK(ral::ParseMediaFileName("configs/viper/102_116194437.wav", id) && id == 116194437u);

    CHECK(!ral::ParseMediaFileName("pull_up.wav", id));
    CHECK(!ral::ParseMediaFileName("danger_chime.wav", id));
    CHECK(!ral::ParseMediaFileName("43_43281343.wav.bak", id));
    CHECK(!ral::ParseMediaFileName("43_.wav", id));
    CHECK(!ral::ParseMediaFileName("_43281343.wav", id));
    CHECK(!ral::ParseMediaFileName("43_43281343x.wav", id));
    CHECK(!ral::ParseMediaFileName("43_43281343", id));
    CHECK(!ral::ParseMediaFileName("", id));

    std::vector<std::string> names;
    names.push_back("z_10.wav");
    names.push_back("a_10.wav");
    names.push_back("b_20.wav");
    names.push_back("junk.wav");
    names.push_back("no_id_here.wav");
    std::vector<std::string> skipped;
    std::vector<std::string> dups;
    const std::vector<ral::CueFile> cues = ral::DiscoverPackFiles(names, &skipped, &dups);
    CHECK(cues.size() == 2);
    CHECK(cues[0].mediaId == 10u);
    CHECK(cues[0].fileName == "z_10.wav");
    CHECK(cues[1].mediaId == 20u);
    CHECK(!dups.empty());
    CHECK(skipped.size() == 2);
    CHECK(ral::WwiseChannelConfig(1) == 0x4101u);
    CHECK(ral::WwiseChannelConfig(2) == 0x3102u);
    Pass("MediaFileNames");
}

void AppendText(std::vector<std::uint8_t>& out, const char* text) {
    for (int i = 0; text[i] != 0; ++i) {
        out.push_back(static_cast<std::uint8_t>(text[i]));
    }
}

void Push16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
}

void Push32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
}

std::uint16_t Le16At(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(bytes[offset] | (static_cast<unsigned>(bytes[offset + 1]) << 8));
}

std::uint32_t Le32At(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset])
        | (static_cast<std::uint32_t>(bytes[offset + 1]) << 8)
        | (static_cast<std::uint32_t>(bytes[offset + 2]) << 16)
        | (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

std::vector<std::uint8_t> MakePcmWav(
    int channels,
    int rate,
    const std::vector<std::uint8_t>& pcm,
    bool oddListChunk)
{
    std::vector<std::uint8_t> body;
    AppendText(body, "fmt ");
    Push32(body, 16u);
    Push16(body, 1u);
    Push16(body, static_cast<std::uint16_t>(channels));
    Push32(body, static_cast<std::uint32_t>(rate));
    Push32(body, static_cast<std::uint32_t>(rate * channels * 2));
    Push16(body, static_cast<std::uint16_t>(channels * 2));
    Push16(body, 16u);
    if (oddListChunk) {
        AppendText(body, "LIST");
        Push32(body, 1u);
        body.push_back(0xABu);
        body.push_back(0x00u);
    }
    AppendText(body, "data");
    Push32(body, static_cast<std::uint32_t>(pcm.size()));
    body.insert(body.end(), pcm.begin(), pcm.end());

    std::vector<std::uint8_t> wav;
    AppendText(wav, "RIFF");
    Push32(wav, static_cast<std::uint32_t>(4u + body.size()));
    AppendText(wav, "WAVE");
    wav.insert(wav.end(), body.begin(), body.end());
    return wav;
}

void CheckBankLayout(
    const ral::BankMedia& media,
    int channels,
    int rate,
    const std::vector<std::uint8_t>& pcm)
{
    CHECK(media.kind == ral::BankKind::Wrapped);
    CHECK(media.reason.empty());
    CHECK(media.sampleRate == rate);
    CHECK(media.channelCount == channels);
    CHECK(media.bytes.size() == 64u + pcm.size());
    CHECK(std::memcmp(media.bytes.data(), "RIFF", 4) == 0);
    CHECK(std::memcmp(media.bytes.data() + 8, "WAVE", 4) == 0);
    CHECK(std::memcmp(media.bytes.data() + 12, "fmt ", 4) == 0);
    CHECK(Le32At(media.bytes, 16) == 24u);
    CHECK(Le16At(media.bytes, 20) == 0xFFFEu);
    CHECK(Le16At(media.bytes, 22) == static_cast<std::uint16_t>(channels));
    CHECK(Le32At(media.bytes, 24) == static_cast<std::uint32_t>(rate));
    CHECK(Le32At(media.bytes, 28) == static_cast<std::uint32_t>(rate * channels * 2));
    CHECK(Le16At(media.bytes, 32) == static_cast<std::uint16_t>(channels * 2));
    CHECK(Le16At(media.bytes, 34) == 16u);
    CHECK(Le16At(media.bytes, 36) == 6u);
    CHECK(std::memcmp(media.bytes.data() + 44, "JUNK", 4) == 0);
    CHECK(Le32At(media.bytes, 48) == 4u);
    CHECK(Le32At(media.bytes, 52) == 0u);
    CHECK(std::memcmp(media.bytes.data() + 56, "data", 4) == 0);
    CHECK(Le32At(media.bytes, 60) == static_cast<std::uint32_t>(pcm.size()));
    CHECK(std::memcmp(media.bytes.data() + 64, pcm.data(), pcm.size()) == 0);
    if (channels == 1) {
        CHECK(std::memcmp(media.bytes.data() + 38, "\x00\x00\x01\x41\x00\x00", 6) == 0);
    } else if (channels == 2) {
        CHECK(std::memcmp(media.bytes.data() + 38, "\x00\x00\x02\x31\x00\x00", 6) == 0);
    }
}

std::string VanillaWavPath() {
    return "D:\\Modding\\ACE7\\(PROJECT)\\since_RWRAlertLoader\\extracted\\vanilla_wav\\06EA9485.wav";
}

void TestWavBankLayout() {
    const std::vector<std::uint8_t> stereo = { 0x00, 0x01, 0xFF, 0x7F, 0x10, 0x20, 0x30, 0x40 };
    const std::vector<std::uint8_t> stereoWav = MakePcmWav(2, 44100, stereo, false);
    CheckBankLayout(ral::PrepareBankMedia(stereoWav.data(), stereoWav.size()), 2, 44100, stereo);

    const std::vector<std::uint8_t> mono = { 0x34, 0x12, 0x78, 0x56 };
    const std::vector<std::uint8_t> monoWav = MakePcmWav(1, 22050, mono, true);
    const ral::BankMedia wrapped = ral::PrepareBankMedia(monoWav.data(), monoWav.size());
    CheckBankLayout(wrapped, 1, 22050, mono);
    CHECK(wrapped.reason.empty());

    std::vector<std::uint8_t> bank;
    AppendText(bank, "RIFF");
    Push32(bank, 0u);
    AppendText(bank, "WAVEfmt ");
    Push32(bank, 16u);
    Push16(bank, 0xFFFEu);
    Push16(bank, 2u);
    Push32(bank, 44100u);
    Push32(bank, 176400u);
    Push16(bank, 4u);
    Push16(bank, 16u);
    AppendText(bank, "data");
    Push32(bank, 2u);
    bank.push_back(0xABu);
    bank.push_back(0xCDu);
    bank.push_back(0xEEu);
    const ral::BankMedia same = ral::PrepareBankMedia(bank.data(), bank.size());
    CHECK(same.kind == ral::BankKind::Unchanged);
    CHECK(same.bytes == bank);
    CHECK(same.sampleRate == 44100);
    CHECK(same.channelCount == 2);

    const std::uint8_t garbage[] = { 1, 2, 3, 4 };
    const ral::BankMedia junk = ral::PrepareBankMedia(garbage, sizeof(garbage));
    CHECK(junk.kind == ral::BankKind::Rejected);

    std::vector<std::uint8_t> eight = MakePcmWav(1, 22050, mono, false);
    eight[34] = 8;
    eight[35] = 0;
    const ral::BankMedia bits = ral::PrepareBankMedia(eight.data(), eight.size());
    CHECK(bits.kind == ral::BankKind::Rejected);
    CHECK(bits.reason.find("16-bit") != std::string::npos);

    std::vector<std::uint8_t> adpcm = MakePcmWav(1, 22050, mono, false);
    adpcm[20] = 2;
    adpcm[21] = 0;
    const ral::BankMedia adpcmMedia = ral::PrepareBankMedia(adpcm.data(), adpcm.size());
    CHECK(adpcmMedia.kind == ral::BankKind::Rejected);

    std::vector<std::uint8_t> floating = MakePcmWav(1, 22050, mono, false);
    floating[20] = 3;
    floating[21] = 0;
    const ral::BankMedia floatMedia = ral::PrepareBankMedia(floating.data(), floating.size());
    CHECK(floatMedia.kind == ral::BankKind::Rejected);

    std::ifstream vanilla(VanillaWavPath().c_str(), std::ios::binary);
    CHECK(vanilla.is_open());
    if (vanilla.is_open()) {
        vanilla.seekg(0, std::ios::end);
        const std::streamoff length = vanilla.tellg();
        vanilla.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> file(static_cast<std::size_t>(length));
        vanilla.read(reinterpret_cast<char*>(file.data()), length);
        CHECK(vanilla.gcount() == length);
        const ral::BankMedia fromVanilla = ral::PrepareBankMedia(file.data(), file.size());
        CHECK(fromVanilla.kind == ral::BankKind::Wrapped);
        CHECK(fromVanilla.channelCount == 1);
        CHECK(fromVanilla.sampleRate == 22050);
        CHECK(fromVanilla.bytes.size() > 64u);
        CHECK(Le16At(fromVanilla.bytes, 20) == 0xFFFEu);
        CHECK(std::memcmp(fromVanilla.bytes.data() + 38, "\x00\x00\x01\x41\x00\x00", 6) == 0);
        const std::uint32_t dataSize = Le32At(fromVanilla.bytes, 60);
        CHECK(static_cast<std::size_t>(dataSize) + 64u == fromVanilla.bytes.size());
        CHECK(file.size() > 44u);
        CHECK(std::memcmp(file.data() + 36, "data", 4) == 0);
        CHECK(std::memcmp(fromVanilla.bytes.data() + 64, file.data() + 44, dataSize) == 0);
    }
    Pass("WavBankLayout");
}

std::vector<std::uint8_t> LoadVanillaDanger() {
    std::ifstream vanilla(VanillaWavPath().c_str(), std::ios::binary);
    CHECK(vanilla.is_open());
    std::vector<std::uint8_t> file;
    if (!vanilla.is_open()) {
        return file;
    }
    vanilla.seekg(0, std::ios::end);
    const std::streamoff length = vanilla.tellg();
    vanilla.seekg(0, std::ios::beg);
    if (length <= 0) {
        CHECK(false);
        return file;
    }
    file.resize(static_cast<std::size_t>(length));
    vanilla.read(reinterpret_cast<char*>(file.data()), length);
    CHECK(vanilla.gcount() == length);
    return file;
}

void TestPreloadMatchesAlertWrap() {
    const std::vector<std::uint8_t> monoPcm = { 0x34, 0x12, 0x78, 0x56 };
    const std::vector<std::uint8_t> monoWav = MakePcmWav(1, 22050, monoPcm, false);
    const std::vector<std::uint8_t> stereoPcm = { 0x00, 0x01, 0xFF, 0x7F };
    const std::vector<std::uint8_t> stereoWav = MakePcmWav(2, 44100, stereoPcm, false);
    const std::vector<std::uint8_t> vanilla = LoadVanillaDanger();

    std::vector<std::uint8_t> bank;
    AppendText(bank, "RIFF");
    Push32(bank, 0u);
    AppendText(bank, "WAVEfmt ");
    Push32(bank, 16u);
    Push16(bank, 0xFFFEu);
    Push16(bank, 1u);
    Push32(bank, 22050u);
    Push32(bank, 44100u);
    Push16(bank, 2u);
    Push16(bank, 16u);
    AppendText(bank, "data");
    Push32(bank, 2u);
    bank.push_back(0x11u);
    bank.push_back(0x22u);

    std::vector<ral::CueFile> list;
    ral::CueFile terrain;
    terrain.fileName = "1_110.wav";
    terrain.mediaId = 110;
    list.push_back(terrain);
    ral::CueFile missile;
    missile.fileName = "2_120.wav";
    missile.mediaId = 120;
    list.push_back(missile);
    ral::CueFile warning;
    warning.fileName = "3_130.wav";
    warning.mediaId = 130;
    list.push_back(warning);
    ral::CueFile danger;
    danger.fileName = "4_116194437.wav";
    danger.mediaId = 116194437u;
    list.push_back(danger);
    ral::CueFile pull;
    pull.fileName = "5_43281343.wav";
    pull.mediaId = 43281343u;
    list.push_back(pull);

    int reads = 0;
    const std::vector<ral::PreparedCue> cues = ral::PreloadPackCues(list, [&](const ral::CueFile& cue) {
        ++reads;
        ral::LoadedFile file;
        if (cue.mediaId == 110) {
            file.found = true;
            file.bytes = monoWav;
        } else if (cue.mediaId == 120) {
            file.found = true;
            file.bytes = stereoWav;
        } else if (cue.mediaId == 130) {
            file.found = true;
            file.bytes = bank;
        } else if (cue.mediaId == 116194437u && !vanilla.empty()) {
            file.found = true;
            file.bytes = vanilla;
        } else if (cue.mediaId == 43281343u) {
            file.found = false;
        } else {
            file.found = true;
            file.error = "unreadable";
        }
        return file;
    });
    CHECK(reads == 5);
    CHECK(cues.size() == 5);

    const ral::BankMedia directMono = ral::PrepareBankMedia(monoWav.data(), monoWav.size());
    CHECK(cues[0].accepted);
    CHECK(cues[0].channelCount == 1);
    CHECK(cues[0].sampleRate == 22050);
    CHECK(cues[0].bytes == directMono.bytes);

    const ral::BankMedia directStereo = ral::PrepareBankMedia(stereoWav.data(), stereoWav.size());
    CHECK(cues[1].channelCount == 2);
    CHECK(cues[1].bytes == directStereo.bytes);

    const ral::BankMedia directBank = ral::PrepareBankMedia(bank.data(), bank.size());
    CHECK(directBank.kind == ral::BankKind::Unchanged);
    CHECK(cues[2].kind == ral::BankKind::Unchanged);
    CHECK(cues[2].bytes == directBank.bytes);

    if (!vanilla.empty()) {
        const ral::BankMedia directVanilla = ral::PrepareBankMedia(vanilla.data(), vanilla.size());
        CHECK(directVanilla.kind == ral::BankKind::Wrapped);
        CHECK(cues[3].channelCount == 1);
        CHECK(cues[3].bytes == directVanilla.bytes);
    }
    CHECK(!cues[4].accepted);
    CHECK(!cues[4].present);

    const int readsAfterPreload = reads;
    alignas(16) static unsigned char original[4] = { 1, 2, 3, 4 };
    std::vector<ral::LiveSlot> live(cues.size());
    std::vector<ral::SavedSlot> saved(cues.size());
    for (std::size_t i = 0; i < live.size(); ++i) {
        live[i].ptr = original;
        live[i].size = 44;
        live[i].high = 3;
    }

    int published = 0;
    for (std::size_t i = 0; i < cues.size(); ++i) {
        if (!cues[i].accepted) {
            const ral::SlotDecision restore = ral::PlanRestore(saved[i]);
            ral::ApplyDecision(live[i], restore);
            continue;
        }
        const auto size = static_cast<std::uint32_t>(cues[i].bytes.size());
        void* bytes = const_cast<std::uint8_t*>(cues[i].bytes.data());
        const ral::SlotDecision decision = ral::PlanPublish(saved[i], live[i], bytes, size, size);
        CHECK(decision.action == ral::SlotAction::Publish);
        ral::ApplyDecision(live[i], decision);
        ++published;
        CHECK(live[i].ptr == bytes);
        CHECK(live[i].size == size);
        CHECK(live[i].high == 3);
        CHECK(saved[i].originalPtr == original);
        CHECK(saved[i].originalSize == 44);
        CHECK(saved[i].originalHigh == 3);
    }
    CHECK(published == 4);
    CHECK(reads == readsAfterPreload);

    void* terrainPtr = live[0].ptr;
    const std::uint32_t terrainSize = live[0].size;
    const auto terrainBytes = static_cast<std::uint32_t>(cues[0].bytes.size());
    void* terrainBytesPtr = const_cast<std::uint8_t*>(cues[0].bytes.data());
    const ral::SlotDecision again = ral::PlanPublish(
        saved[0], live[0], terrainBytesPtr, terrainBytes, terrainBytes);
    ral::ApplyDecision(live[0], again);
    CHECK(live[0].ptr == terrainPtr);
    CHECK(live[0].size == terrainSize);
    CHECK(reads == readsAfterPreload);

    const ral::SlotDecision restored = ral::PlanRestore(saved[0]);
    CHECK(restored.ptr == static_cast<void*>(original));
    CHECK(restored.size == 44);
    CHECK(restored.high == 3);
    ral::ApplyDecision(live[0], restored);
    CHECK(live[0].ptr == static_cast<void*>(original));
    CHECK(live[0].size == 44);
    CHECK(live[0].high == 3);

    ral::SavedSlot nullSaved;
    nullSaved.saved = true;
    nullSaved.originalPtr = nullptr;
    nullSaved.originalSize = 8;
    nullSaved.originalHigh = 1;
    ral::LiveSlot nullLive;
    nullLive.ptr = const_cast<std::uint8_t*>(cues[0].bytes.data());
    nullLive.size = 99;
    nullLive.high = 4;
    const ral::SlotDecision nullDecision = ral::PlanRestore(nullSaved);
    ral::ApplyDecision(nullLive, nullDecision);
    CHECK(nullLive.ptr == nullptr);
    CHECK(nullLive.size == 8);
    CHECK(nullLive.high == 1);
    Pass("PreloadMatchesAlertWrap");
}

void TestPublishPendingHelpers() {
    CHECK(ral::DecidePublishReady(false, nullptr) == ral::PublishReady::PendingMissingEntry);
    CHECK(ral::DecidePublishReady(true, nullptr) == ral::PublishReady::Ready);
    alignas(16) static unsigned char live[4] = {};
    CHECK(ral::DecidePublishReady(true, live) == ral::PublishReady::Ready);
    CHECK(ral::IsPublishPending(ral::PublishReady::PendingMissingEntry));
    CHECK(ral::IsPublishPending(ral::PublishReady::PendingNullPointer));
    CHECK(!ral::IsPublishPending(ral::PublishReady::Ready));
    Pass("PublishPendingHelpers");
}

void TestDetachLeavesPublishedBuffer() {
    alignas(16) static unsigned char original[4] = { 4, 5, 6, 7 };
    alignas(16) static unsigned char block[32] = {};
    alignas(16) static unsigned char other[8] = {};

    ral::SavedSlot fresh;
    ral::LiveSlot live;
    live.ptr = original;
    live.size = 12;
    live.high = 2;
    const ral::SlotDecision refused = ral::PlanPublish(fresh, live, block, 100u, 32u);
    CHECK(refused.action == ral::SlotAction::RefuseShort);
    CHECK(!fresh.saved);
    ral::ApplyDecision(live, refused);
    CHECK(live.ptr == static_cast<void*>(original));
    CHECK(live.size == 12);
    CHECK(live.high == 2);

    const ral::SlotDecision published = ral::PlanPublish(fresh, live, block, 32u, 32u);
    CHECK(published.action == ral::SlotAction::Publish);
    ral::ApplyDecision(live, published);
    CHECK(live.ptr == static_cast<void*>(block));
    CHECK(live.size == 32);
    CHECK(live.high == 2);
    CHECK(fresh.originalPtr == static_cast<void*>(original));
    CHECK(fresh.originalPtr != nullptr);

    void* blocks[2] = { static_cast<void*>(block), static_cast<void*>(other) };
    const std::vector<ral::BlockFreePlan> unsafe = ral::PlanDetachFrees(
        &fresh, &live, 1, blocks, 2, nullptr, false);
    CHECK(live.ptr == static_cast<void*>(block));
    CHECK(live.size == 32);
    CHECK(unsafe.size() == 2);
    CHECK(!unsafe[0].freeIt);
    CHECK(!unsafe[1].freeIt);

    bool entryFound = false;
    const std::vector<ral::BlockFreePlan> missed = ral::PlanDetachFrees(
        &fresh, &live, 1, blocks, 2, &entryFound, true);
    CHECK(live.ptr == static_cast<void*>(block));
    CHECK(live.size == 32);
    CHECK(!missed[0].freeIt);
    CHECK(!missed[1].freeIt);

    ral::LiveSlot held;
    held.ptr = block;
    const std::vector<ral::BlockFreePlan> stillThere = ral::PlanBlockFrees(blocks, 2, &held, 1, true);
    CHECK(!stillThere[0].freeIt);
    CHECK(stillThere[1].freeIt);
    const std::vector<ral::BlockFreePlan> unknown = ral::PlanBlockFrees(blocks, 2, &held, 1, false);
    CHECK(!unknown[0].freeIt);
    CHECK(!unknown[1].freeIt);

    entryFound = true;
    const std::vector<ral::BlockFreePlan> restored = ral::PlanDetachFrees(
        &fresh, &live, 1, blocks, 2, &entryFound, true);
    CHECK(live.ptr == static_cast<void*>(original));
    CHECK(live.size == 12);
    CHECK(live.high == 2);
    CHECK(restored[0].freeIt);
    CHECK(restored[1].freeIt);
    Pass("DetachLeavesPublishedBuffer");
}

void TestGameFreeSkipsPublishedBlock() {
    alignas(16) static unsigned char publishedBlock[32] = {};
    alignas(16) static unsigned char original[16] = {};

    std::size_t capacity = 0;
    void** table = ral::AllocatePublishedSet(8, &capacity);
    CHECK(table != nullptr);
    CHECK(capacity >= 16);
    CHECK(ral::PublishedSetInsert(table, capacity, publishedBlock));

    CHECK(ral::PlanGameFree(publishedBlock, table, capacity) == ral::GameFreeAction::Skip);
    CHECK(ral::PlanGameFree(original, table, capacity) == ral::GameFreeAction::Call);
    CHECK(ral::PlanGameFree(nullptr, table, capacity) == ral::GameFreeAction::Call);

    int calls = 0;
    void* passed = nullptr;
    auto release = [&](void* ptr) {
        ++calls;
        passed = ptr;
    };
    CHECK(ral::SkipOrRelease(static_cast<void*>(publishedBlock), table, capacity, release));
    CHECK(calls == 0);
    CHECK(!ral::SkipOrRelease(static_cast<void*>(original), table, capacity, release));
    CHECK(calls == 1);
    CHECK(passed == static_cast<void*>(original));
    CHECK(!ral::SkipOrRelease(nullptr, table, capacity, release));
    CHECK(calls == 2);
    CHECK(passed == nullptr);

    // Free hook must skip published blocks past the old flat 1024 limit.
    std::vector<void*> many;
    many.reserve(1100);
    for (int i = 0; i < 1100; ++i) {
        many.push_back(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x10000u + static_cast<unsigned>(i) * 16u)));
    }
    std::size_t bigCap = 0;
    void** big = ral::AllocatePublishedSet(1100, &bigCap);
    CHECK(big != nullptr);
    CHECK(bigCap >= 2200);
    for (void* p : many) {
        CHECK(ral::PublishedSetInsert(big, bigCap, p));
    }
    CHECK(ral::PublishedSetCount(big, bigCap) == 1100);
    CHECK(ral::PlanGameFree(many[1024], big, bigCap) == ral::GameFreeAction::Skip);
    CHECK(ral::PlanGameFree(many[1099], big, bigCap) == ral::GameFreeAction::Skip);
    CHECK(ral::PlanGameFree(original, big, bigCap) == ral::GameFreeAction::Call);

    ral::FreePublishedSet(table);
    ral::FreePublishedSet(big);
    Pass("GameFreeSkipsPublishedBlock");
}

} // namespace

int main() {
    TestParseIntStrict();
    TestBothForms();
    TestSectionSplitAndPrecedence();
    TestRejects();
    TestConfigsOrder();
    TestStackedPacks();
    TestMergeStackWins();
    TestAllAndDropInPriority();
    TestAlertNameAndOnce();
    TestMediaFileNames();
    TestWavBankLayout();
    TestPreloadMatchesAlertWrap();
    TestPublishPendingHelpers();
    TestDetachLeavesPublishedBuffer();
    TestGameFreeSkipsPublishedBlock();
    std::printf("Summary: %d test group(s) completed, %d assertion failure(s).\n", g_Groups, g_Failures);
    return (g_Failures == 0) ? 0 : 1;
}
