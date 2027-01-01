// Offline tests for the RuntimeAudioLoader pack map and media-id discovery.

#include "../src/config.h"
#include "../src/cues.h"
#include "../src/game_rva.h"
#include "../src/pack_cache.h"
#include "../src/wav_bank.h"
#ifdef AC7_ENABLE_PORTABLE
#include "../src/ral_resolver.h"
#include "../src/portable/hde64_reloc.h"
#include "../src/portable/trampoline_v2.h"
#endif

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
        "VerboseLog = 0\n"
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
    // Re-entering [f18f] appends; mixed [f18f] and [103] merge in INI load/line order.
    ExpectStack(cfg, "f18f", -1, { "hornet", "shared" });
    ExpectPack(cfg, "f18f", -1, "hornet");
    ExpectStack(cfg, "f18f", 103, { "hornet", "viper", "shared" });
    ExpectPack(cfg, "f18f", 103, "hornet");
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
    ExpectPack(laterString, "f18f", 103, "viper");
    ExpectStack(laterString, "f18f", 103, { "viper", "hornet" });

    const ral::Config onlyString = ral::ParseIniText("[f18f]\nPack = hornet\n");
    CHECK(ral::AssignmentCount(onlyString) == 1);
    ExpectPack(onlyString, nullptr, 103, nullptr);
    ExpectPack(onlyString, "f18f", -1, "hornet");
    Pass("SectionSplitAndPrecedence");
}

void TestMixedPlaneStringAndIdDropIns() {
    std::vector<ral::NamedIni> files;
    ral::NamedIni shared;
    shared.fileName = "00_shared.ini";
    shared.text = "[All]\nPack = shared_alerts\n";
    ral::NamedIni hornetBase;
    hornetBase.fileName = "01_hornet.ini";
    hornetBase.text = "[f18f]\nPack = hornet_base\n";
    ral::NamedIni hornetNum;
    hornetNum.fileName = "02_numeric.ini";
    hornetNum.text = "[103]\nPack = hornet_base\nPack = hornet_103\n";
    ral::NamedIni hornetLate;
    hornetLate.fileName = "~99_override.ini";
    hornetLate.text = "[f18f]\nPack = hornet_override\n";
    files.push_back(hornetLate);
    files.push_back(hornetNum);
    files.push_back(hornetBase);
    files.push_back(shared);

    const ral::Config cfg = ral::LoadPackMap("", files);
    ExpectStack(cfg, "f18f", 103, { "shared_alerts", "hornet_base", "hornet_103", "hornet_override" });
    ExpectStack(cfg, "f18f", -1, { "shared_alerts", "hornet_base", "hornet_override" });
    ExpectStack(cfg, nullptr, 103, { "shared_alerts", "hornet_base", "hornet_103" });
    Pass("MixedPlaneStringAndIdDropIns");
}

void TestRejects() {
    const std::string text =
        "Pack = hornet\n"
        "VerboseLog = maybe\n"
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
    CHECK(HasWarning(cfg, "unrecognized VerboseLog"));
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
    earlierF18.text = "[f18f]\nPack = viper\n[General]\nVerboseLog = 1\n";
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
        "[General]\nVerboseLog = 0\n[f18f]\nPack = shared\n",
        files);
    CHECK(!cfg.verboseLogging);
    CHECK(HasWarning(cfg, "VerboseLog ignored in a configs file"));

    // Clean break: legacy VerboseLogging in main INI warns and leaves VerboseLog at default.
    const ral::Config legacyCfg = ral::ParseIniText("[General]\nVerboseLogging = 0\n");
    CHECK(legacyCfg.verboseLogging);
    CHECK(HasWarning(legacyCfg, "Outdated RuntimeAudioLoader.ini key 'VerboseLogging'"));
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
    CHECK(EventIsAlert(L"MachineV_0001_Play"));
    CHECK(EventIsAlert(L"MachineV_0001_Stop"));
    CHECK(EventIsAlert(L"MachineV_0002_Play"));
    CHECK(EventIsAlert(L"MachineV_0003_Play"));
    CHECK(EventIsAlert(L"MachineV_0004_Play"));
    CHECK(EventIsAlert(L"MachineV_0005_Play"));
    CHECK(EventIsAlert(L"MachineV_0005_Stop"));
    CHECK(EventIsAlert(L"MachineV_0006_Play"));
    CHECK(ral::IsAlertEventName(L"HUD_MISL_ALERT_WARNING_Play", 28));

    CHECK(!EventIsAlert(L"HUD_MISL1_SEEKER_Play"));
    CHECK(!EventIsAlert(L"HUD_MISL2_LOCKON_Stop"));
    CHECK(!EventIsAlert(L"HUD_ALERT_SEEKER_Play"));
    CHECK(!EventIsAlert(L"hud_misl_alert_warning_play"));
    CHECK(!EventIsAlert(L"machinev_0006_play"));
    CHECK(!EventIsAlert(L"MachineV"));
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
    CHECK(ral::ParseMediaFileName("43_43281343.wem", id) && id == 43281343u);
    CHECK(ral::ParseMediaFileName("PULL_UP_43281343.WEM", id) && id == 43281343u);
    CHECK(ral::ParseMediaFileName("configs/viper/102_116194437.wem", id) && id == 116194437u);

    CHECK(!ral::ParseMediaFileName("pull_up.wav", id));
    CHECK(!ral::ParseMediaFileName("danger_chime.wav", id));
    CHECK(!ral::ParseMediaFileName("43_43281343.wav.bak", id));
    CHECK(!ral::ParseMediaFileName("43_43281343.ogg", id));
    CHECK(!ral::ParseMediaFileName("43_43281343.mp3", id));
    CHECK(!ral::ParseMediaFileName("43_.wav", id));
    CHECK(!ral::ParseMediaFileName("43_.wem", id));
    CHECK(!ral::ParseMediaFileName("_43281343.wav", id));
    CHECK(!ral::ParseMediaFileName("_43281343.wem", id));
    CHECK(!ral::ParseMediaFileName("43_43281343x.wav", id));
    CHECK(!ral::ParseMediaFileName("43_4294967296.wem", id));
    CHECK(!ral::ParseMediaFileName("43_43281343", id));
    CHECK(!ral::ParseMediaFileName("", id));

    std::vector<std::string> names;
    names.push_back("z_10.wav");
    names.push_back("a_10.wav");
    names.push_back("b_20.wav");
    names.push_back("10_555.wem");
    names.push_back("10_555.wav");
    names.push_back("junk.wav");
    names.push_back("no_id_here.wem");
    std::vector<std::string> skipped;
    std::vector<std::string> dups;
    const std::vector<ral::CueFile> cues = ral::DiscoverPackFiles(names, &skipped, &dups);
    CHECK(cues.size() == 3);
    CHECK(cues[0].mediaId == 555u);
    CHECK(cues[0].fileName == "10_555.wem");
    CHECK(cues[1].mediaId == 10u);
    CHECK(cues[1].fileName == "z_10.wav");
    CHECK(cues[2].mediaId == 20u);
    CHECK(dups.size() == 2);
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

std::vector<std::uint8_t> MakeSyntheticVanillaDangerWav() {
    std::vector<std::uint8_t> pcm(64u, 0u);
    for (std::size_t i = 0; i < pcm.size(); i += 2u) {
        const std::int16_t sample = static_cast<std::int16_t>((i * 512u) - 16384);
        pcm[i] = static_cast<std::uint8_t>(sample & 0xFF);
        pcm[i + 1u] = static_cast<std::uint8_t>((sample >> 8) & 0xFF);
    }
    return MakePcmWav(1, 22050, pcm, false);
}

std::vector<std::uint8_t> MakeWwiseBankPcm(
    int channels,
    int rate,
    const std::vector<std::uint8_t>& pcm)
{
    std::vector<std::uint8_t> body;
    AppendText(body, "fmt ");
    Push32(body, 24u);
    Push16(body, 0xFFFEu);
    Push16(body, static_cast<std::uint16_t>(channels));
    Push32(body, static_cast<std::uint32_t>(rate));
    Push32(body, static_cast<std::uint32_t>(rate * channels * 2));
    Push16(body, static_cast<std::uint16_t>(channels * 2));
    Push16(body, 16u);
    Push16(body, 6u);
    Push16(body, 0u);
    Push32(body, ral::WwiseChannelConfig(static_cast<unsigned>(channels)));
    AppendText(body, "JUNK");
    Push32(body, 4u);
    Push32(body, 0u);
    AppendText(body, "data");
    Push32(body, static_cast<std::uint32_t>(pcm.size()));
    body.insert(body.end(), pcm.begin(), pcm.end());

    std::vector<std::uint8_t> out;
    AppendText(out, "RIFF");
    Push32(out, static_cast<std::uint32_t>(4u + body.size()));
    AppendText(out, "WAVE");
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

std::vector<std::uint8_t> MakeExtensibleWav(
    int channels,
    int rate,
    int bits,
    const std::uint8_t subformatGuid[16],
    const std::vector<std::uint8_t>& pcm)
{
    const int align = channels * (bits / 8);
    std::vector<std::uint8_t> body;
    AppendText(body, "fmt ");
    Push32(body, 40u);
    Push16(body, 0xFFFEu);
    Push16(body, static_cast<std::uint16_t>(channels));
    Push32(body, static_cast<std::uint32_t>(rate));
    Push32(body, static_cast<std::uint32_t>(rate * align));
    Push16(body, static_cast<std::uint16_t>(align));
    Push16(body, static_cast<std::uint16_t>(bits));
    Push16(body, 22u);
    Push16(body, static_cast<std::uint16_t>(bits));
    Push32(body, (channels == 1) ? 4u : 3u);
    for (int i = 0; i < 16; ++i) {
        body.push_back(subformatGuid[i]);
    }
    AppendText(body, "data");
    Push32(body, static_cast<std::uint32_t>(pcm.size()));
    body.insert(body.end(), pcm.begin(), pcm.end());

    std::vector<std::uint8_t> out;
    AppendText(out, "RIFF");
    Push32(out, static_cast<std::uint32_t>(4u + body.size()));
    AppendText(out, "WAVE");
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

std::vector<std::uint8_t> MakePcmWavWithSmpl(
    int channels,
    int rate,
    const std::vector<std::uint8_t>& pcm,
    const std::vector<std::uint8_t>& smplPayload)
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
    AppendText(body, "smpl");
    Push32(body, static_cast<std::uint32_t>(smplPayload.size()));
    body.insert(body.end(), smplPayload.begin(), smplPayload.end());
    if ((smplPayload.size() & 1u) != 0) {
        body.push_back(0u);
    }
    AppendText(body, "data");
    Push32(body, static_cast<std::uint32_t>(pcm.size()));
    body.insert(body.end(), pcm.begin(), pcm.end());

    std::vector<std::uint8_t> out;
    AppendText(out, "RIFF");
    Push32(out, static_cast<std::uint32_t>(4u + body.size()));
    AppendText(out, "WAVE");
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

std::vector<std::uint8_t> MakeWwiseCompressed(
    std::uint16_t tag,
    std::uint32_t fmtSize,
    int channels,
    int rate,
    const std::vector<std::uint8_t>& payload)
{
    std::vector<std::uint8_t> body;
    AppendText(body, "fmt ");
    Push32(body, fmtSize);
    Push16(body, tag);
    Push16(body, static_cast<std::uint16_t>(channels));
    Push32(body, static_cast<std::uint32_t>(rate));
    Push32(body, static_cast<std::uint32_t>(rate * channels));
    Push16(body, 0u);
    Push16(body, 0u);
    if (fmtSize >= 18u) {
        Push16(body, static_cast<std::uint16_t>(fmtSize - 18u));
        for (std::uint32_t i = 18u; i < fmtSize; ++i) {
            body.push_back(static_cast<std::uint8_t>(i & 0xFFu));
        }
    }
    AppendText(body, "data");
    Push32(body, static_cast<std::uint32_t>(payload.size()));
    body.insert(body.end(), payload.begin(), payload.end());

    std::vector<std::uint8_t> out;
    AppendText(out, "RIFF");
    Push32(out, static_cast<std::uint32_t>(4u + body.size()));
    AppendText(out, "WAVE");
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

void TestWavBankLayout() {
    const std::vector<std::uint8_t> stereo = { 0x00, 0x01, 0xFF, 0x7F, 0x10, 0x20, 0x30, 0x40 };
    const std::vector<std::uint8_t> stereoWav = MakePcmWav(2, 44100, stereo, false);
    const ral::BankMedia stereoWrapped = ral::PrepareBankMedia(stereoWav.data(), stereoWav.size());
    CheckBankLayout(stereoWrapped, 2, 44100, stereo);
    CHECK(stereoWrapped.codec == ral::BankCodec::PcmWrapped);
    CHECK(!stereoWrapped.hasSmpl);

    const std::vector<std::uint8_t> mono = { 0x34, 0x12, 0x78, 0x56 };
    const std::vector<std::uint8_t> monoWav = MakePcmWav(1, 22050, mono, true);
    const ral::BankMedia wrapped = ral::PrepareBankMedia(monoWav.data(), monoWav.size());
    CheckBankLayout(wrapped, 1, 22050, mono);
    CHECK(wrapped.reason.empty());

    // Valid 24-byte Wwise 0xFFFE bank PCM passes through unchanged.
    const std::vector<std::uint8_t> bank = MakeWwiseBankPcm(2, 44100, stereo);
    const ral::BankMedia same = ral::PrepareBankMedia(bank.data(), bank.size());
    CHECK(same.kind == ral::BankKind::Unchanged);
    CHECK(same.codec == ral::BankCodec::BankPcm);
    CHECK(same.bytes == bank);
    CHECK(same.sampleRate == 44100);
    CHECK(same.channelCount == 2);

    // Truncated 16-byte 0xFFFE fmt chunk MUST be rejected (Wwise AkFileParser reads [fmt+0x14]).
    std::vector<std::uint8_t> shortFffe;
    AppendText(shortFffe, "RIFF");
    Push32(shortFffe, 0u);
    AppendText(shortFffe, "WAVEfmt ");
    Push32(shortFffe, 16u);
    Push16(shortFffe, 0xFFFEu);
    Push16(shortFffe, 2u);
    Push32(shortFffe, 44100u);
    Push32(shortFffe, 176400u);
    Push16(shortFffe, 4u);
    Push16(shortFffe, 16u);
    AppendText(shortFffe, "data");
    Push32(shortFffe, 4u);
    Push32(shortFffe, 0x11223344u);
    const ral::BankMedia badFffe = ral::PrepareBankMedia(shortFffe.data(), shortFffe.size());
    CHECK(badFffe.kind == ral::BankKind::Rejected);

    // Standard 40-byte Windows 16-bit WAVE_FORMAT_EXTENSIBLE PCM wraps into 24-byte Wwise PCM.
    static const std::uint8_t kPcmGuid[16] = {
        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
        0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
    };
    static const std::uint8_t kFloatGuid[16] = {
        0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
        0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
    };
    const std::vector<std::uint8_t> ext16 = MakeExtensibleWav(2, 44100, 16, kPcmGuid, stereo);
    const ral::BankMedia ext16Media = ral::PrepareBankMedia(ext16.data(), ext16.size());
    CheckBankLayout(ext16Media, 2, 44100, stereo);
    CHECK(ext16Media.codec == ral::BankCodec::PcmWrapped);

    const std::vector<std::uint8_t> pcm24 = { 1, 2, 3, 4, 5, 6 };
    const std::vector<std::uint8_t> ext24 = MakeExtensibleWav(1, 44100, 24, kPcmGuid, pcm24);
    CHECK(ral::PrepareBankMedia(ext24.data(), ext24.size()).kind == ral::BankKind::Rejected);

    const std::vector<std::uint8_t> pcmFloat = { 0, 0, 0, 0, 0, 0, 0, 0 };
    const std::vector<std::uint8_t> extFloat = MakeExtensibleWav(1, 44100, 32, kFloatGuid, pcmFloat);
    CHECK(ral::PrepareBankMedia(extFloat.data(), extFloat.size()).kind == ral::BankKind::Rejected);

    // smpl loop chunk preservation (both even 60-byte and odd 61-byte payload).
    std::vector<std::uint8_t> smplEven(60u, 0u);
    smplEven[28] = 1u; // cSampleLoops = 1
    smplEven[44] = 0x10u; // loop start
    smplEven[48] = 0x20u; // loop end
    const std::vector<std::uint8_t> loopWavEven = MakePcmWavWithSmpl(1, 22050, mono, smplEven);
    const ral::BankMedia loopEven = ral::PrepareBankMedia(loopWavEven.data(), loopWavEven.size());
    CHECK(loopEven.kind == ral::BankKind::Wrapped);
    CHECK(loopEven.codec == ral::BankCodec::PcmWrapped);
    CHECK(loopEven.hasSmpl);
    CHECK(loopEven.bytes.size() == 64u + 8u + smplEven.size() + mono.size());
    CHECK(Le32At(loopEven.bytes, 4) == static_cast<std::uint32_t>(loopEven.bytes.size() - 8u));
    CHECK(std::memcmp(loopEven.bytes.data() + 56, "smpl", 4) == 0);
    CHECK(Le32At(loopEven.bytes, 60) == static_cast<std::uint32_t>(smplEven.size()));
    CHECK(std::memcmp(loopEven.bytes.data() + 64, smplEven.data(), smplEven.size()) == 0);
    CHECK(std::memcmp(loopEven.bytes.data() + 64 + smplEven.size(), "data", 4) == 0);
    CHECK(std::memcmp(loopEven.bytes.data() + 64 + smplEven.size() + 8, mono.data(), mono.size()) == 0);

    std::vector<std::uint8_t> smplOdd(61u, 0x5Au);
    const std::vector<std::uint8_t> loopWavOdd = MakePcmWavWithSmpl(1, 22050, mono, smplOdd);
    const ral::BankMedia loopOdd = ral::PrepareBankMedia(loopWavOdd.data(), loopWavOdd.size());
    CHECK(loopOdd.kind == ral::BankKind::Wrapped);
    CHECK(loopOdd.hasSmpl);
    CHECK(loopOdd.bytes.size() == 64u + 8u + smplOdd.size() + 1u + mono.size());
    CHECK(Le32At(loopOdd.bytes, 4) == static_cast<std::uint32_t>(loopOdd.bytes.size() - 8u));
    CHECK(loopOdd.bytes[64u + smplOdd.size()] == 0u);
    CHECK(std::memcmp(loopOdd.bytes.data() + 64 + smplOdd.size() + 1, "data", 4) == 0);
    CHECK(std::memcmp(loopOdd.bytes.data() + 64 + smplOdd.size() + 9, mono.data(), mono.size()) == 0);

    // Wwise Vorbis (0xFFFF) and ADPCM (0x0002) with fmt >= 24 B pass through unchanged.
    const std::vector<std::uint8_t> vorbisPayload = { 0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02 };
    const std::vector<std::uint8_t> vorbisWem = MakeWwiseCompressed(0xFFFFu, 66u, 2, 48000, vorbisPayload);
    const ral::BankMedia vorbisMedia = ral::PrepareBankMedia(vorbisWem.data(), vorbisWem.size());
    CHECK(vorbisMedia.kind == ral::BankKind::Unchanged);
    CHECK(vorbisMedia.codec == ral::BankCodec::BankVorbis);
    CHECK(vorbisMedia.sampleRate == 48000);
    CHECK(vorbisMedia.channelCount == 2);
    CHECK(vorbisMedia.bytes == vorbisWem);

    const std::vector<std::uint8_t> adpcmWem = MakeWwiseCompressed(0x0002u, 24u, 1, 22050, vorbisPayload);
    const ral::BankMedia adpcmValid = ral::PrepareBankMedia(adpcmWem.data(), adpcmWem.size());
    CHECK(adpcmValid.kind == ral::BankKind::Unchanged);
    CHECK(adpcmValid.codec == ral::BankCodec::BankAdpcm);
    CHECK(adpcmValid.sampleRate == 22050);
    CHECK(adpcmValid.channelCount == 1);
    CHECK(adpcmValid.bytes == adpcmWem);

    // Truncated <24-byte Vorbis / ADPCM must be rejected.
    const std::vector<std::uint8_t> shortVorbis = MakeWwiseCompressed(0xFFFFu, 16u, 2, 48000, vorbisPayload);
    CHECK(ral::PrepareBankMedia(shortVorbis.data(), shortVorbis.size()).kind == ral::BankKind::Rejected);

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

    const std::vector<std::uint8_t> file = MakeSyntheticVanillaDangerWav();
    {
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
    return MakeSyntheticVanillaDangerWav();
}

void TestPreloadMatchesAlertWrap() {
    const std::vector<std::uint8_t> monoPcm = { 0x34, 0x12, 0x78, 0x56 };
    const std::vector<std::uint8_t> monoWav = MakePcmWav(1, 22050, monoPcm, false);
    const std::vector<std::uint8_t> stereoPcm = { 0x00, 0x01, 0xFF, 0x7F };
    const std::vector<std::uint8_t> stereoWav = MakePcmWav(2, 44100, stereoPcm, false);
    const std::vector<std::uint8_t> vanilla = LoadVanillaDanger();

    const std::vector<std::uint8_t> bank = MakeWwiseBankPcm(1, 22050, monoPcm);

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

void TestBankReloadSlotSafety() {
    alignas(16) static unsigned char stock1[8] = { 1 };
    alignas(16) static unsigned char stock2[8] = { 2 };
    alignas(16) static unsigned char packA[16] = { 3 };
    alignas(16) static unsigned char packB[16] = { 4 };

    ral::SavedSlot saved;
    ral::LiveSlot live;
    live.ptr = stock1;
    live.size = 100;
    live.high = 7;

    // First publish captures stock1.
    ral::RefreshSavedOnBankReload(saved, false);
    const ral::SlotDecision pubA = ral::PlanPublish(saved, live, packA, 16u, 16u);
    CHECK(pubA.action == ral::SlotAction::Publish);
    ral::ApplyDecision(live, pubA);
    CHECK(saved.saved && saved.originalPtr == stock1 && saved.originalSize == 100 && saved.originalHigh == 7);
    CHECK(live.ptr == packA && live.size == 16);

    // Switching to packB while live still points to packA (ours) keeps stock1 as original.
    ral::RefreshSavedOnBankReload(saved, true);
    const ral::SlotDecision pubB = ral::PlanPublish(saved, live, packB, 16u, 16u);
    CHECK(pubB.action == ral::SlotAction::Publish);
    ral::ApplyDecision(live, pubB);
    CHECK(saved.saved && saved.originalPtr == stock1 && saved.originalSize == 100);
    CHECK(live.ptr == packB);

    // Simulated bank reload replaces live slot with stock2 (not ours):
    // PlanRestoreLive must NOT overwrite stock2 with stale stock1, and must clear saved.
    live.ptr = stock2;
    live.size = 200;
    live.high = 9;
    const ral::SlotDecision skipRestore = ral::PlanRestoreLive(saved, false);
    CHECK(skipRestore.action == ral::SlotAction::Leave);
    CHECK(!saved.saved);
    CHECK(live.ptr == stock2 && live.size == 200 && live.high == 9);

    // Next publish after bank reload captures fresh stock2 as original.
    ral::RefreshSavedOnBankReload(saved, false);
    const ral::SlotDecision pubAfterReload = ral::PlanPublish(saved, live, packA, 16u, 16u);
    CHECK(pubAfterReload.action == ral::SlotAction::Publish);
    ral::ApplyDecision(live, pubAfterReload);
    CHECK(saved.saved && saved.originalPtr == stock2 && saved.originalSize == 200 && saved.originalHigh == 9);

    // Normal restore while live still points to packA (ours) restores stock2.
    const ral::SlotDecision normalRestore = ral::PlanRestoreLive(saved, true);
    CHECK(normalRestore.action == ral::SlotAction::Restore);
    ral::ApplyDecision(live, normalRestore);
    CHECK(live.ptr == stock2 && live.size == 200 && live.high == 9);
    Pass("BankReloadSlotSafety");
}

void TestSlabRangeAndGameFree() {
    CHECK(ral::AlignUp16(0u) == 0u);
    CHECK(ral::AlignUp16(1u) == 16u);
    CHECK(ral::AlignUp16(15u) == 16u);
    CHECK(ral::AlignUp16(16u) == 16u);
    CHECK(ral::AlignUp16(17u) == 32u);
    CHECK(ral::AlignUp16(64u) == 64u);
    CHECK(ral::AlignUp16(65u) == 80u);

    ral::SlabRange slabs[2];
    slabs[0].base = 0x100000u;
    slabs[0].size = 0x400000u;
    slabs[1].base = 0x900000u;
    slabs[1].size = 0x1000u;

    CHECK(!ral::IsInSlabs(nullptr, slabs, 2));
    CHECK(!ral::IsInSlabs(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x100000u)), nullptr, 2));
    CHECK(!ral::IsInSlabs(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x100000u)), slabs, 0));

    CHECK(ral::PlanGameFreeSlab(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x0FFFFFu)), slabs, 2) == ral::GameFreeAction::Call);
    CHECK(ral::PlanGameFreeSlab(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x100000u)), slabs, 2) == ral::GameFreeAction::Skip);
    CHECK(ral::PlanGameFreeSlab(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x100010u)), slabs, 2) == ral::GameFreeAction::Skip);
    CHECK(ral::PlanGameFreeSlab(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x4FFFFFu)), slabs, 2) == ral::GameFreeAction::Skip);
    CHECK(ral::PlanGameFreeSlab(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x500000u)), slabs, 2) == ral::GameFreeAction::Call);

    CHECK(ral::PlanGameFreeSlab(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x8FFFFFu)), slabs, 2) == ral::GameFreeAction::Call);
    CHECK(ral::PlanGameFreeSlab(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x900000u)), slabs, 2) == ral::GameFreeAction::Skip);
    CHECK(ral::PlanGameFreeSlab(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x900FFFu)), slabs, 2) == ral::GameFreeAction::Skip);
    CHECK(ral::PlanGameFreeSlab(reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x901000u)), slabs, 2) == ral::GameFreeAction::Call);
    Pass("SlabRangeAndGameFree");
}

void TestShutdownRefCountSafety() {
    ral::SlabRange slab;
    slab.base = 0x200000u;
    slab.size = 0x10000u;

    ral::SlotShutdownState clean[2];
    clean[0].entryFound = true;
    clean[0].saved = false;
    clean[0].livePtr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x800000u));
    clean[0].numSources = 1;
    clean[0].refCount = 1;
    clean[1].entryFound = true;
    clean[1].saved = false;
    clean[1].livePtr = nullptr;
    clean[1].numSources = 0;
    clean[1].refCount = 0;
    CHECK(ral::CanFreeSlabsOnShutdown(&slab, 1, clean, 2, true));
    CHECK(!ral::CanFreeSlabsOnShutdown(&slab, 1, clean, 2, false));
    CHECK(!ral::CanFreeSlabsOnShutdown(&slab, 0, clean, 2, true));

    // Active playing voice (refCount > numSources) blocks slab free.
    ral::SlotShutdownState activeVoice = clean[0];
    activeVoice.refCount = 2;
    CHECK(!ral::CanFreeSlabsOnShutdown(&slab, 1, &activeVoice, 1, true));

    // Slot still pointing inside our slab blocks slab free.
    ral::SlotShutdownState stillInSlab = clean[0];
    stillInSlab.livePtr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x200040u));
    CHECK(!ral::CanFreeSlabsOnShutdown(&slab, 1, &stillInSlab, 1, true));

    // Missing saved slot blocks slab free; missing unsaved slot does not.
    ral::SlotShutdownState missingSaved;
    missingSaved.entryFound = false;
    missingSaved.saved = true;
    CHECK(!ral::CanFreeSlabsOnShutdown(&slab, 1, &missingSaved, 1, true));

    ral::SlotShutdownState missingUnsaved;
    missingUnsaved.entryFound = false;
    missingUnsaved.saved = false;
    CHECK(ral::CanFreeSlabsOnShutdown(&slab, 1, &missingUnsaved, 1, true));
    Pass("ShutdownRefCountSafety");
}

void TestPackFileStampsDirtyCheck() {
    ral::PackFileStamp a;
    a.fileName = "10_555.wav";
    a.fileSize = 4096;
    a.writeTimeLow = 100;
    a.writeTimeHigh = 200;

    ral::PackFileStamp b;
    b.fileName = "10_555.wem";
    b.fileSize = 2048;
    b.writeTimeLow = 300;
    b.writeTimeHigh = 400;

    CHECK(ral::PackStampLess(a, b));
    CHECK(!ral::PackStampLess(b, a));

    std::vector<ral::PackFileStamp> v1 = { a, b };
    std::vector<ral::PackFileStamp> v2 = { a, b };
    CHECK(ral::PackStampsEqual(v1, v2));

    v2[0].fileSize = 4097;
    CHECK(!ral::PackStampsEqual(v1, v2));
    v2 = v1;
    v2[1].writeTimeLow = 301;
    CHECK(!ral::PackStampsEqual(v1, v2));
    v2 = v1;
    v2[1].writeTimeHigh = 401;
    CHECK(!ral::PackStampsEqual(v1, v2));
    v2 = v1;
    v2[0].fileName = "11_555.wav";
    CHECK(!ral::PackStampsEqual(v1, v2));
    v2 = v1;
    v2.pop_back();
    CHECK(!ral::PackStampsEqual(v1, v2));
    Pass("PackFileStampsDirtyCheck");
}

void CheckImageBytes(
    const std::vector<std::uint8_t>& image,
    std::uint32_t rva,
    const std::uint8_t* expected,
    std::size_t len)
{
    CHECK(static_cast<std::size_t>(rva) + len <= image.size());
    if (static_cast<std::size_t>(rva) + len <= image.size()) {
        CHECK(std::memcmp(image.data() + rva, expected, len) == 0);
    }
}

void TestReferenceImagePrologues(const char* imagePath) {
    std::ifstream ifs(imagePath, std::ios::binary);
    CHECK(ifs.is_open());
    if (!ifs.is_open()) {
        return;
    }
    ifs.seekg(0, std::ios::end);
    const std::streamoff length = ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    CHECK(length == static_cast<std::streamoff>(rwrgame::kExpectedSizeOfImage));
    if (length <= 0) {
        return;
    }
    std::vector<std::uint8_t> image(static_cast<std::size_t>(length));
    ifs.read(reinterpret_cast<char*>(image.data()), length);
    CHECK(ifs.gcount() == length);

    CHECK(image.size() >= 0x400u);
    CHECK(image[0] == 'M' && image[1] == 'Z');
    const std::uint32_t peOff = Le32At(image, 0x3Cu);
    CHECK(peOff >= 0x40u && peOff <= 0x1000u && peOff + 0x108u <= image.size());
    if (peOff + 0x108u <= image.size()) {
        CHECK(Le32At(image, peOff) == 0x00004550u);
        CHECK(Le16At(image, peOff + 4u) == 0x8664u);
        CHECK(Le32At(image, peOff + 8u) == rwrgame::kExpectedTimeDateStamp);
        CHECK(Le16At(image, peOff + 24u) == 0x020Bu);
        CHECK(Le32At(image, peOff + 24u + 56u) == rwrgame::kExpectedSizeOfImage);
    }

    CheckImageBytes(image, rwrgame::kAlertPost, rwrgame::kAlertPostPrologue, sizeof(rwrgame::kAlertPostPrologue));
    CheckImageBytes(image, rwrgame::kHudWidgetInit, rwrgame::kHudWidgetInitPrologue, sizeof(rwrgame::kHudWidgetInitPrologue));
    CheckImageBytes(image, rwrgame::kGameFree, rwrgame::kGameFreePrologue, sizeof(rwrgame::kGameFreePrologue));
    CheckImageBytes(
        image,
        rwrgame::kGameFree + rwrgame::kGameFreeNullEpilogue,
        rwrgame::kGameFreeNullBytes,
        sizeof(rwrgame::kGameFreeNullBytes));
    Pass("ReferenceImagePrologues");

#ifdef AC7_ENABLE_PORTABLE
    {
        const rwrgame::ResolvedSymbols sym = rwrgame::ResolveSymbolsHybrid(image.data(), image.size(), true);
        CHECK(sym.valid && !sym.isFastPath);
        CHECK(sym.alertPost == rwrgame::kAlertPost);
        CHECK(sym.hudWidgetInit == rwrgame::kHudWidgetInit);
        CHECK(sym.gameFree == rwrgame::kGameFree);
        CHECK(sym.mediaGetter == rwrgame::kMediaGetter);
        CHECK(sym.mediaIndex == rwrgame::kMediaIndex);
        CHECK(sym.mediaLockObject == rwrgame::kMediaLockObject);
        CHECK(sym.mediaLockFn == rwrgame::kMediaLockFn);
        CHECK(sym.mediaUnlockFn == rwrgame::kMediaUnlockFn);
        CHECK(sym.planeIdToPlaneStringId == rwrgame::kPlaneIdToPlaneStringId);
        CHECK(sym.playerPlaneStaticClass == rwrgame::kPlayerPlaneStaticClass);
        CHECK(sym.fstringResize == rwrgame::kFStringResizeUninitialized);
        CHECK(sym.releaseFStringData == rwrgame::kReleaseFStringData);
        CHECK(sym.gameDataManager == rwrgame::kGameDataManager);
        CHECK(sym.widgetPlayerPlaneOff == rwrgame::kWidgetPlayerPlane);
        CHECK(sym.mediaIndexLockOff == rwrgame::kMediaIndexLock);
        CHECK(sym.mediaBucketsOff == rwrgame::kMediaBuckets);
        CHECK(sym.mediaBucketCountOff == rwrgame::kMediaBucketCount);

        // Verify HDE64 stealLen on all 3 hook targets (including kGameFree's short `74 50` jump).
        std::size_t s1 = 0u, s2 = 0u, s3 = 0u;
        CHECK(ac7p::ComputeSafeStealLen(image.data() + sym.alertPost, 32u, 14u, 32u, s1) && s1 >= 14u);
        CHECK(ac7p::ComputeSafeStealLen(image.data() + sym.hudWidgetInit, 32u, 14u, 32u, s2) && s2 >= 14u);
        CHECK(ac7p::ComputeSafeStealLen(image.data() + sym.gameFree, 32u, 14u, 32u, s3) && s3 == 14u);

        // Chained-hook simulation: patch entry +0x00..+0x0F of all 3 hooked functions with FF 25
        // and verify body-anchored resolution still achieves 100% exact parity.
        const std::uint32_t hooks[3] = { sym.alertPost, sym.hudWidgetInit, sym.gameFree };
        std::uint8_t saved[3][16];
        for (int i = 0; i < 3; ++i) {
            std::memcpy(saved[i], image.data() + hooks[i], 16u);
            ac7p::WriteAbsJump(image.data() + hooks[i], reinterpret_cast<const void*>(0x123456789ABCDEF0ull));
            image[hooks[i] + 14u] = 0x90u;
            image[hooks[i] + 15u] = 0x90u;
        }
        const rwrgame::ResolvedSymbols chained = rwrgame::ResolveSymbolsHybrid(image.data(), image.size(), true);
        CHECK(chained.valid &&
              chained.alertPost == rwrgame::kAlertPost &&
              chained.hudWidgetInit == rwrgame::kHudWidgetInit &&
              chained.gameFree == rwrgame::kGameFree &&
              chained.mediaIndex == rwrgame::kMediaIndex);
        for (int i = 0; i < 3; ++i) {
            std::memcpy(image.data() + hooks[i], saved[i], 16u);
        }
        Pass("ForcedPortableParityAndChainedHookResilience");
    }
#endif
}

} // namespace

int main(int argc, char** argv) {
    TestParseIntStrict();
    TestBothForms();
    TestSectionSplitAndPrecedence();
    TestMixedPlaneStringAndIdDropIns();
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
    TestBankReloadSlotSafety();
    TestSlabRangeAndGameFree();
    TestShutdownRefCountSafety();
    TestPackFileStampsDirtyCheck();
    if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
        TestReferenceImagePrologues(argv[1]);
    }
    std::printf("Summary: %d test group(s) completed, %d assertion failure(s).\n", g_Groups, g_Failures);
    return (g_Failures == 0) ? 0 : 1;
}
