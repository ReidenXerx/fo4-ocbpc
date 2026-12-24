// fo4-ocbpc: modified by fo4-anatomy (ReidenXerx), 2026-09-23: [Props], [Mouth] and [Bones]; fo4-anatomy's own ocbp.ini and collision file read after the player's.
// The original OpenCBP_FO4 / OCBPC code is under the MIT licence (LICENSE); these changes
// are under the GNU General Public License, version 3 (COPYING), with the additional
// permission for F4SE stated in README.md.
#include "Skirt.h"
#include "Canal.h"
#include "Strands.h"
#include "Fluid.h"
#include "config.h"
#include "Game.h"
#include "INIReader.h"
#include "log.h"
#include "Bones.h"
#include "Mouth.h"
#include "Aim.h"
#include "Eyes.h"
#include "TubeCollide.h"
#include "SimObj.h"
#include "Thing.h"
#include "Utility.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>

#include "CollisionHub.h"
#include "Sound.h"
#include "BoneOffsets.h"

// fo4-anatomy (A-46): Anatomy's own default preset and collision, for a player who has none (tools/default_preset.py)
static const char* kDefaultPreset = "Data\\F4SE\\Plugins\\Anatomy\\ocbp-default.ini";
// A-47: the default collision only with the default preset. Its spheres (hands on breasts and butt) were sized for our
// preset's small offsets; beside a player's own preset (an AE profile with an ocbp.ini but no collision file, 2026-09-26)
// a hand pushed ButtFat as far as that preset allows and tore a flat facet into the cheek.
static bool usingDefaultPreset = false;
static const char* kDefaultCollision = "Data\\F4SE\\Plugins\\Anatomy\\OCBPCollisionConfig-default.txt";
// A-57: written by the builder for the body it built (CBBE or 3BBB); preferred over the shipped default when present
static const char* kBodyPreset = "Data\\F4SE\\Plugins\\Anatomy\\ocbp-body.ini";
static const char* kBodyCollision = "Data\\F4SE\\Plugins\\Anatomy\\OCBPCollisionConfig-body.txt";
static const char* defaultCollision = kDefaultCollision;
static std::string presetInUse;

const std::string& PresetInUse(bool& anatomys)
{
    anatomys = usingDefaultPreset;
    return presetInUse;
}

// fo4-anatomy (12-20, ZniLOpe67 asked for a jiggle editor; alasdairn approved via Watcher): Anatomy's MCM > Physics
// scales the BODY bones of whatever preset runs, by part: bounce scales linearX/Y/Z (how far a part moves), stiffness
// scales stiffness and stiffness2 (how fast it springs back), damping scales damping (how quickly it settles). Our
// genital bones (anatomyBones) are never scaled. The preset as read stays in base*, so a slider always scales the
// preset, never its own last result. MCM writes Data\MCM\Settings\Anatomy.ini when a slider moves; the file is read
// again when the pause menu (where MCM lives) closes, never polled.
namespace
{
    struct PartScale { float bounce = 1.0f, stiffness = 1.0f, damping = 1.0f; };
    constexpr const char* kParts[] = { "Breasts", "Butt", "Belly", "Thighs" };
    constexpr size_t kPartCount = sizeof(kParts) / sizeof(kParts[0]);
    std::array<PartScale, kPartCount> partScales;
    config_t baseConfig, baseConfigArmor;
    std::atomic<bool> physicsSettingsStale{ false };
    std::filesystem::file_time_type physicsStamp{};

    int PartOf(const std::string& bone)
    {
        std::string b = bone;
        std::transform(b.begin(), b.end(), b.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (b.find("breast") != std::string::npos) return 0;
        if (b.find("butt") != std::string::npos) return 1;
        if (b.find("belly") != std::string::npos) return 2;
        if (b.find("thigh") != std::string::npos) return 3;
        return -1;
    }

    float Clamped(double v, float lo, float hi)
    {
        return std::isfinite(v) ? (std::min)(hi, (std::max)(lo, (float)v)) : 1.0f;
    }

    // the shipped defaults (MCM\Config\Anatomy\settings.ini), then the player's (MCM\Settings\Anatomy.ini); a key
    // missing from both, or no MCM at all, leaves the part at x1
    std::array<PartScale, kPartCount> ReadPartScales()
    {
        std::array<PartScale, kPartCount> out{};
        const std::filesystem::path mcm = std::filesystem::path("Data") / "MCM";
        for (const auto& path : { mcm / "Config" / "Anatomy" / "settings.ini", mcm / "Settings" / "Anatomy.ini" }) {
            INIReader ini(path.string());
            if (ini.ParseError() != 0)
                continue;
            for (size_t i = 0; i < kPartCount; i++) {
                const std::string p = kParts[i];
                const double b = ini.GetReal("Physics", "f" + p + "Bounce", -1.0);
                const double s = ini.GetReal("Physics", "f" + p + "Stiffness", -1.0);
                const double d = ini.GetReal("Physics", "f" + p + "Damping", -1.0);
                if (b >= 0.0) out[i].bounce = Clamped(b, 0.0f, 3.0f);
                if (s > 0.0) out[i].stiffness = Clamped(s, 0.25f, 3.0f);
                if (d > 0.0) out[i].damping = Clamped(d, 0.25f, 3.0f);
            }
        }
        return out;
    }

    void ScaleEntries(config_t& target, const config_t& base)
    {
        target = base;
        for (auto& [bone, entry] : target) {
            if (anatomyBones.count(bone))
                continue;
            const int part = PartOf(bone);
            if (part < 0)
                continue;
            const PartScale& s = partScales[part];
            for (const char* key : { "linearX", "linearY", "linearZ" })
                if (auto it = entry.find(key); it != entry.end())
                    it->second *= s.bounce;
            for (const char* key : { "stiffness", "stiffness2" })
                if (auto it = entry.find(key); it != entry.end())
                    it->second *= s.stiffness;
            if (auto it = entry.find("damping"); it != entry.end())
                it->second *= s.damping;
        }
    }

    void ApplyPartScales(bool everyChange)
    {
        ScaleEntries(config, baseConfig);
        ScaleEntries(configArmor, baseConfigArmor);
        std::string line = "[physics] Anatomy's MCM > Physics:";
        bool any = false;
        for (size_t i = 0; i < kPartCount; i++) {
            const PartScale& s = partScales[i];
            char part[128];
            _snprintf_s(part, sizeof(part), _TRUNCATE, " %s bounce x%.2f, stiffness x%.2f, damping x%.2f;", kParts[i],
                s.bounce, s.stiffness, s.damping);
            line += part;
            any = any || s.bounce != 1.0f || s.stiffness != 1.0f || s.damping != 1.0f;
        }
        if (!any)
            line = "[physics] Anatomy's MCM > Physics: every part as the preset has it (x1)";
        // the log keeps one line per key: a slider change (rare, the player's own) gets its own key every time, so
        // going back to a value seen before is logged too (Fo4-mcp 12-20: x3 -> x0 -> x1 printed nothing); a reload
        // ([Tuning] rate re-reads the preset every second) prints each state once
        static unsigned changes = 0;
        const std::string key = everyChange ? "physics|mcm|change|" + std::to_string(++changes) : "physics|mcm|" + line;
        AnatomyLogLine(key, (line + "\n").c_str());
    }
}

// fo4-anatomy (12-24, Dudu via Watcher: "On MCM user can pick tier they want, 15 or 25"): MCM > Physics "NPC physics
// range", [Physics] iNpcRange: 0 = 15 m, 1 = 25 m (the default; the old fixed cut was 2048 units, ~29 m). Full
// physics inside it, none past it (scan.cpp puts a leaving NPC's bones back at rest). The player is always inside.
namespace
{
    constexpr float kUnitsPerMetre = 70.0f;   // the game's unit: 1/70 m (2048 units = ~29.3 m)
    constexpr int kRangeMetres[] = { 15, 25 };
    constexpr int kRangeCount = (int)(sizeof(kRangeMetres) / sizeof(kRangeMetres[0]));
    constexpr int kRangeDefault = 1;
    int npcRange = -1;

    int ReadNpcRange()
    {
        int out = kRangeDefault;
        const std::filesystem::path mcm = std::filesystem::path("Data") / "MCM";
        for (const auto& path : { mcm / "Config" / "Anatomy" / "settings.ini", mcm / "Settings" / "Anatomy.ini" }) {
            INIReader ini(path.string());
            if (ini.ParseError() != 0)
                continue;
            const long v = ini.GetInteger("Physics", "iNpcRange", -1);
            if (v >= 0 && v < kRangeCount)
                out = (int)v;
        }
        return out;
    }

    void ApplyNpcRange(int a_range)
    {
        if (a_range == npcRange)
            return;
        npcRange = a_range;
        const float units = kRangeMetres[a_range] * kUnitsPerMetre;
        const float keep = units + 2.0f * kUnitsPerMetre;   // 2 m of slack: an NPC on the line does not bind every frame
        actorDistance = units * units;
        actorDistanceKeep = keep * keep;
        char line[160];
        _snprintf_s(line, sizeof(line), _TRUNCATE, "[physics] Anatomy's MCM > Physics: NPC physics range %d m (%.0f units)\n",
            kRangeMetres[a_range], units);
        static unsigned changes = 0;   // one key per change, so going back to a range seen before is logged too
        AnatomyLogLine("physics|range|" + std::to_string(++changes), line);
    }
}

void PhysicsSettingsMayHaveChanged()
{
    physicsSettingsStale.store(true);
}

namespace
{
    // MCM lives inside the pause menu: when that closes, the player may have moved a slider
    class PauseMenuSink : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent& evn,
            RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
        {
            const char* name = evn.menuName.c_str();
            if (!evn.opening && name && _stricmp(name, "PauseMenu") == 0)
                PhysicsSettingsMayHaveChanged();
            return RE::BSEventNotifyControl::kContinue;
        }
    };
    PauseMenuSink pauseMenuSink;
    bool watchingPauseMenu = false;
}

void WatchPhysicsSettings()
{
    if (watchingPauseMenu)
        return;
    if (auto* ui = RE::UI::GetSingleton()) {
        ui->RegisterSink<RE::MenuOpenCloseEvent>(&pauseMenuSink);
        watchingPauseMenu = true;
        AnatomyLogLine("physics|watch", "[physics] Anatomy's MCM > Physics is read again whenever the pause menu closes\n");
    }
}

void ReloadPhysicsSettingsIfChanged()
{
    if (!physicsSettingsStale.exchange(false))
        return;
    std::error_code ec;
    auto stamp = std::filesystem::last_write_time(std::filesystem::path("Data") / "MCM" / "Settings" / "Anatomy.ini", ec);
    if (ec)
        stamp = std::filesystem::file_time_type{};
    if (stamp == physicsStamp)
        return;
    physicsStamp = stamp;
    ApplyNpcRange(ReadNpcRange());   // takes effect on the next scan; nothing to rebind
    const auto scales = ReadPartScales();
    bool same = true;
    for (size_t i = 0; i < kPartCount; i++)
        same = same && scales[i].bounce == partScales[i].bounce && scales[i].stiffness == partScales[i].stiffness &&
               scales[i].damping == partScales[i].damping;
    if (same)
        return;
    partScales = scales;
    ApplyPartScales(true);
    configGeneration++;   // every simulated actor takes the new settings on its next frame (SimObj::ConfigDue)
}

std::string PhysicsScalesText()
{
    std::string out;
    for (size_t i = 0; i < kPartCount; i++) {
        const PartScale& s = partScales[i];
        if (s.bounce == 1.0f && s.stiffness == 1.0f && s.damping == 1.0f)
            continue;
        char part[128];
        _snprintf_s(part, sizeof(part), _TRUNCATE, "%s%s bounce x%.2f, stiffness x%.2f, damping x%.2f",
            out.empty() ? "" : "; ", kParts[i], s.bounce, s.stiffness, s.damping);
        out += part;
    }
    return out;
}


//#define DEBUG 0
#pragma warning(disable : 4996)

int configReloadCount = 60;
bool playerOnly = false;
bool femaleOnly = false;
bool maleOnly = false;
bool npcOnly = false;
bool detectArmor = false;
bool useWhitelist = false;
bool contactConstraint = true;
std::set<std::string> anatomyBones;   // A-49, see config.h

config_t config;
config_t configArmor;
configOverrides_t configOverrides;
configOverrides_t configArmorOverrides;

// TODO data structure these
whitelist_t whitelist;
std::vector<std::string> raceWhitelist;
std::unordered_map<UInt32, bool> armorIgnore;

std::vector<std::string> AffectedNodeLines;
std::vector<std::string> ColliderNodeLines;
std::vector<ConfigLine> AffectedNodesList; //Nodes that can be collided with
std::vector<ConfigLine> ColliderNodesList; //Nodes that can collide nodes

int collisionSkipFrames = 0; //0
int gridsize = 25;
int adjacencyValue = 0;
int tuningModeCollision = 0;
float actorDistance = 4194304.0f;       // squared units; set from MCM > Physics iNpcRange (ApplyNpcRange)
float actorDistanceKeep = 4194304.0f;   // squared: an NPC already simulated stays until past this
int logging = 0;

float collisionX = 1.0;
float collisionY = 1.0;
float collisionZ = 1.0;

// fo4-anatomy props (ocbp.ini [Props]): what an animation puts in a hand collides along its length
std::vector<std::string> propNodes;
float propRadius = 1.6f;
float propSpacing = 1.5f;
float propMaxLength = 40.0f;
float propMinBound = 1.0f;
std::vector<std::string> propTargets;
bool discoverNodes = false;

bool PropReaches(const char* bone)
{
    if (propTargets.empty())
        return true;
    for (auto& t : propTargets)
        if (bone && _stricmp(t.c_str(), bone) == 0)
            return true;
    return false;
}

// [Attach] / [Attach.A] / [Whitelist] / [Override:*] from one ini. fo4-anatomy (A-21): run on the
// player's ocbp.ini and then on ours (Data\F4SE\Plugins\Anatomy\ocbp.ini), so our bones need no
// line in theirs and nothing of theirs is overwritten. Ours has no whitelist.
static void ReadBoneSections(INIReader& configReader, bool anatomy)
{
    auto sections = configReader.Sections();
    for (auto sectionsIter = sections.begin(); sectionsIter != sections.end(); ++sectionsIter) {

        // Split for override section check
        auto overrideStr = std::string("Override:");
        auto splitStr = std::mismatch(overrideStr.begin(), overrideStr.end(), sectionsIter->begin());

        auto overrideAStr = std::string("Override.A:");
        auto splitAStr = std::mismatch(overrideAStr.begin(), overrideAStr.end(), sectionsIter->begin());

        if (*sectionsIter == std::string("Attach")) {
            // Get section contents
            auto sectionMap = configReader.Section(*sectionsIter);
            for (auto& valuesIter : sectionMap) {
                auto& boneName = valuesIter.first;
                auto& attachName = valuesIter.second;
                boneNames.push_back(boneName);
                if (anatomy)
                    anatomyBones.insert(boneName);
                // Find specified bone section and insert map values into config
                if (sections.find(attachName) != sections.end()) {
                    auto attachMapSection = configReader.Section(attachName);
                    for (auto& attachIter : attachMapSection) {
                        auto& keyName = attachIter.first;
                        config[boneName][keyName] = configReader.GetFloat(attachName, keyName, 0.0);
                    }
                }
            }
        }
        else if (*sectionsIter == std::string("Attach.A") && detectArmor) {
            // Get section contents
            auto sectionMap = configReader.Section(*sectionsIter);
            for (auto &valuesIter : sectionMap) {
                auto &boneName = valuesIter.first;
                auto &attachName = valuesIter.second;
                boneNames.push_back(boneName);
                if (anatomy)
                    anatomyBones.insert(boneName);
                // Find specified bone section and insert map values into configArmor
                if (sections.find(attachName) != sections.end()) {
                    auto attachMapSection = configReader.Section(attachName);
                    for (auto &attachIter : attachMapSection) {
                        auto& keyName = attachIter.first;
                        configArmor[boneName][keyName] = configReader.GetFloat(attachName, keyName, 0.0);
                    }
                }
            }
        }
        else if (*sectionsIter == std::string("Whitelist") && useWhitelist && !anatomy) {
            whitelist.clear();
            raceWhitelist.clear();

            // Get section contents
            auto sectionMap = configReader.Section(*sectionsIter);
            for (auto& valuesIter : sectionMap) {
                auto& boneName      = valuesIter.first;
                auto& whitelistName = valuesIter.second;

                size_t commaPos;
                do {
                    commaPos = whitelistName.find_first_of(",");
                    auto token = whitelistName.substr(0, commaPos);
                    size_t colonPos = token.find_last_of(":");
                    auto raceName = token.substr(0, colonPos);
                    auto genderStr = token.substr(colonPos + 1);

                    if (colonPos == -1) {
                        whitelist[boneName][token].male = true;
                        whitelist[boneName][token].female = true;
                        raceWhitelist.push_back(token);
                    }
                    else if (genderStr == "male") {
                        whitelist[boneName][raceName].male = true;
                        raceWhitelist.push_back(raceName);
                    }
                    else if (genderStr == "female") {
                        whitelist[boneName][raceName].female = true;
                        raceWhitelist.push_back(raceName);
                    }
                    whitelistName = whitelistName.substr(commaPos + 1);

                    //logger.Info("<token:> %s, <rest:> %s, <commaPos:> %d, <colonPos:> %d\n", token.c_str(), whitelistName.c_str(), commaPos >= 0, colonPos < 0);
                } while (commaPos != -1);
            }
        }
        else if (splitStr.first == overrideStr.end()) {
            // If section name is prefixed with "Override:", grab other half of name for bone
            auto boneName = std::string(splitStr.second, sectionsIter->end());

            // Get section contents
            auto sectionMap = configReader.Section(*sectionsIter); 
            for (auto &valuesIt : sectionMap) {
                configOverrides[boneName][valuesIt.first] = configReader.GetFloat(*sectionsIter, valuesIt.first, 0.0);
            }
        }
        else if (splitAStr.first == overrideAStr.end()) {
            // If section name is prefixed with "Override:", grab other half of name for bone
            auto boneName = std::string(splitAStr.second, sectionsIter->end());

            // Get section contents
            auto sectionMap = configReader.Section(*sectionsIter);
            for (auto& valuesIt : sectionMap) {
                configArmorOverrides[boneName][valuesIt.first] = configReader.GetFloat(*sectionsIter, valuesIt.first, 0.0);
            }
        }
    }

}

unsigned configGeneration = 0;

bool LoadConfig() {
    logger.Info("loadConfig\n");
    configGeneration++;

    std::set<std::string> bonesSet;

    bool reloadActors = false;
    auto playerOnlyOld = playerOnly;
    auto femaleOnlyOld = femaleOnly;
    auto maleOnlyOld = maleOnly;
    auto npcOnlyOld = npcOnly;
    auto useWhitelistOld = useWhitelist;

    boneNames.clear();
    anatomyBones.clear();
    config.clear();
    configArmor.clear();
    configOverrides.clear();
    configArmorOverrides.clear();
    armorIgnore.clear();

    // Note: Using INIReader results in a slight double read
    // fo4-anatomy (A-46): the player's physics preset, else Anatomy's own default (read only when theirs is missing,
    // so nobody's preset is ever overwritten or mixed with ours)
    const char* presetPath = "Data\\F4SE\\Plugins\\ocbp.ini";
    usingDefaultPreset = false;
    {
        INIReader theirs(presetPath);
        if (theirs.ParseError() < 0) {
            // A-57: the builder writes the preset for the body it built (CBBE's or 3BBB's bones); the shipped default
            // (CBBE) serves until the builder has run
            INIReader body(kBodyPreset);
            INIReader ours(kDefaultPreset);
            if (body.ParseError() >= 0) {
                presetPath = kBodyPreset;
                usingDefaultPreset = true;
                defaultCollision = kBodyCollision;
                AnatomyLogLine("config|default", "[config] no ocbp.ini of the player's: Anatomy's preset for the built "
                    "body (F4SE\\Plugins\\Anatomy\\ocbp-body.ini)\n");
            }
            else if (ours.ParseError() >= 0) {
                presetPath = kDefaultPreset;
                usingDefaultPreset = true;
                defaultCollision = kDefaultCollision;
                AnatomyLogLine("config|default", "[config] no ocbp.ini of the player's: Anatomy's default preset "
                    "(F4SE\\Plugins\\Anatomy\\ocbp-default.ini)\n");
            }
        }
    }
    presetInUse = presetPath;   // the health check (Health.cpp)
    INIReader configReader(presetPath);
    if (configReader.ParseError() < 0) {
        logger.Error("Can't load 'ocbp.ini'\n");
    }
    logger.Error("Reading CBP Config\n");

    // Read general settings
    playerOnly = configReader.GetBoolean("General", "playerOnly", false);
    npcOnly    = configReader.GetBoolean("General", "npcOnly", false);
    useWhitelist = configReader.GetBoolean("General", "useWhitelist", false);

    if (useWhitelist) {
        maleOnly = false;
        femaleOnly = false;
    }
    else {
        femaleOnly = configReader.GetBoolean("General", "femaleOnly", false);
        maleOnly = configReader.GetBoolean("General", "maleOnly", false);
    }

    reloadActors = (playerOnly ^ playerOnlyOld) ||
                    (femaleOnly ^ femaleOnlyOld) ||
                    (maleOnly ^ maleOnlyOld) ||
                    (npcOnly ^ npcOnlyOld) ||
                    (useWhitelist ^ useWhitelistOld);

    detectArmor = configReader.GetBoolean("General", "detectArmor", false);
    contactConstraint = configReader.GetBoolean("General", "contactConstraint", true);
    configReloadCount = configReader.GetInteger("Tuning", "rate", 0);

    // fo4-anatomy: [Props], [Mouth] and [Bones] come from our own ini when it is there
    INIReader anatomyExtras("Data\\F4SE\\Plugins\\Anatomy\\ocbp.ini");
    auto extrasSections = anatomyExtras.ParseError() >= 0 ? anatomyExtras.Sections() : std::set<std::string>();
    INIReader& propsReader = extrasSections.count("Props") ? anatomyExtras : configReader;
    // fo4-anatomy props: attach nodes, comma-separated; none listed = the feature is off
    propNodes.clear();
    {
        std::stringstream nodes(propsReader.Get("Props", "nodes", ""));
        std::string node;
        while (std::getline(nodes, node, ',')) {
            node.erase(0, node.find_first_not_of(" \t"));
            node.erase(node.find_last_not_of(" \t") + 1);
            if (!node.empty())
                propNodes.push_back(node);
        }
    }
    propRadius = (float)propsReader.GetReal("Props", "radius", 1.6);
    propSpacing = (float)propsReader.GetReal("Props", "spacing", 1.5);
    propMaxLength = (float)propsReader.GetReal("Props", "maxLength", 40.0);
    propMinBound = (float)propsReader.GetReal("Props", "minBound", 1.0);
    propTargets.clear();
    {
        // targets2 continues the list: the INI reader cuts a line at 200 bytes (Servitron's rings, 2026-10-08, crossed it)
        std::stringstream targets(propsReader.Get("Props", "targets", "") + "," + propsReader.Get("Props", "targets2", ""));
        std::string target;
        while (std::getline(targets, target, ',')) {
            target.erase(0, target.find_first_not_of(" \t"));
            target.erase(target.find_last_not_of(" \t") + 1);
            if (!target.empty())
                propTargets.push_back(target);
        }
    }
    if (propSpacing < 0.25f)
        propSpacing = 0.25f;
    // the discovery scan (release logging audit, 2026-09-26): it walked every nearby actor's whole scene
    // graph every 2 s by default, lowercasing each node's name against 12 words, and after the first pass
    // it logged nothing new. Players pay for a developer's tool only when they ask for it.
    discoverNodes = (extrasSections.count("Log") ? anatomyExtras : configReader).GetBoolean("Log", "discover", false);

    //Read armorIgnore
    auto armorIgnoreStr = configReader.Get("General", "armorIgnore", "");
    {
        size_t commaPos;
        do {
            commaPos = armorIgnoreStr.find_first_of(",");
            auto token = armorIgnoreStr.substr(0, commaPos);
            UInt32 formID;
            std::stringstream ss;
            ss << std::hex << token;
            ss >> formID;
            armorIgnore[formID] = true;
            armorIgnoreStr = armorIgnoreStr.substr(commaPos + 1);

            //logger.Info("<token:> %s, <rest:> %s, <commaPos:> %d, <colonPos:> %d\n", token.c_str(), whitelistName.c_str(), commaPos >= 0, colonPos < 0);
        } while (commaPos != -1);
    }

    ReadBoneSections(configReader, false);
    if (!extrasSections.empty())
        ReadBoneSections(anatomyExtras, true);

    // replace configs with override settings (if any)
    for (auto &boneIter : configOverrides) {
        if (config.count(boneIter.first) > 0) {
            for (auto settingIter : boneIter.second) {
                config[boneIter.first][settingIter.first] = settingIter.second;
            }
        }
    }

    // replace armor configs with override settings (if any)
    for (auto& boneIter : configArmorOverrides) {
        if (configArmor.count(boneIter.first) > 0) {
            for (auto settingIter : boneIter.second) {
                configArmor[boneIter.first][settingIter.first] = settingIter.second;
            }
        }
    }

    // fo4-anatomy (12-20): Anatomy's MCM > Physics on top of the preset as read
    baseConfig = config;
    baseConfigArmor = configArmor;
    {
        std::error_code ec;
        physicsStamp = std::filesystem::last_write_time(std::filesystem::path("Data") / "MCM" / "Settings" / "Anatomy.ini", ec);
        if (ec)
            physicsStamp = std::filesystem::file_time_type{};
    }
    partScales = ReadPartScales();
    ApplyPartScales(false);
    ApplyNpcRange(ReadNpcRange());

    // Remove duplicate entries
    bonesSet = std::set<std::string>(boneNames.begin(), boneNames.end());
    boneNames.assign(bonesSet.begin(), bonesSet.end());

    logger.Error("Finished CBP Config\n");
    LoadMouthConfig(extrasSections.count("Mouth") ? anatomyExtras : configReader);
    LoadFaceConfig(extrasSections.count("Face") ? anatomyExtras : configReader);
    LoadBonesConfig(extrasSections.count("Bones") ? anatomyExtras : configReader);
    LoadServitronMouthConfig(extrasSections.count("ServitronMouth") ? anatomyExtras : configReader);
    LoadBoneOffsets();   // fo4-anatomy (2026-11-23): Data\F4SE\Plugins\AnatomyBoneOffsets\*.ini
    LoadAimConfig(extrasSections.count("Aim") ? anatomyExtras : configReader);
    LoadEyeConfig(extrasSections.count("Eyes") ? anatomyExtras : configReader);
    LoadSkirtConfig(extrasSections.count("Skirt") ? anatomyExtras : configReader);   // roadmap 5
    LoadCanalConfig(extrasSections.count("Canal") ? anatomyExtras : configReader);
    Strands::LoadConfig(extrasSections.count("Strands") ? anatomyExtras : configReader);
    Fluid::LoadConfig(extrasSections.count("Fluid") ? anatomyExtras : configReader);   // ROADMAP 6
    LoadTubeConfig(extrasSections.count("Tube") ? anatomyExtras : configReader);
    Sound::LoadConfig(extrasSections.count("Sound") ? anatomyExtras : configReader);   // A-67

    return reloadActors;
}

// One collision file, APPENDED to what is loaded: a node already listed keeps its entry and gains
// the new file's spheres (fo4-anatomy A-21: the player's file first, then ours).
static bool ParseCollisionFile(std::string filepath)
{
    std::ifstream file(filepath);

    if (!file.is_open())
    {
        transform(filepath.begin(), filepath.end(), filepath.begin(), ::tolower);
        file.open(filepath);
    }

    if (file.is_open())
    {
        std::string line;
        std::string currentSetting;
        while (std::getline(file, line))
        {
            //trim(line);
            skipComments(line);
            trim(line);
            if (line.length() > 0)
            {
                if (line.substr(0, 1) == "[")
                {
                    //newsetting
                    currentSetting = line;
                }
                else
                {
                    if (currentSetting == "[ExtraOptions]")
                    {
                        std::string variableName;
                        float variableValue = GetConfigSettingsFloatValue(line, variableName);
                        if (variableName == "collisionX")
                        {
                            collisionX = variableValue;
                        }
                        else if (variableName == "collisionY")
                        {
                            collisionY = variableValue;
                        }
                        else if (variableName == "collisionZ")
                        {
                            collisionZ = variableValue;
                        }
                        else if (variableName == "adjacencyValue")
                        {
                            adjacencyValue = variableValue;
                        }
                    }
                    else if (currentSetting == "[AffectedNodes]")
                    {
                        if (std::find(AffectedNodeLines.begin(), AffectedNodeLines.end(), line) == AffectedNodeLines.end())
                        {
                            AffectedNodeLines.emplace_back(line);
                            ConfigLine newConfigLine;
                            newConfigLine.NodeName = line;
                            AffectedNodesList.emplace_back(newConfigLine);
                        }
                    }
                    else if (currentSetting == "[ColliderNodes]")
                    {
                        if (std::find(ColliderNodeLines.begin(), ColliderNodeLines.end(), line) == ColliderNodeLines.end())
                        {
                            ColliderNodeLines.emplace_back(line);
                            ConfigLine newConfigLine;
                            newConfigLine.NodeName = line;
                            ColliderNodesList.emplace_back(newConfigLine);
                        }
                    }
                    else
                    {
                        Sphere newSphere;
                        ConfigLineSplitter(line, newSphere);

                        std::string trimmedSetting = gettrimmed(currentSetting);
                        if (std::find(AffectedNodeLines.begin(), AffectedNodeLines.end(), trimmedSetting) != AffectedNodeLines.end())
                        {
                            for (int i = 0; i < AffectedNodesList.size(); i++)
                            {
                                if (AffectedNodesList[i].NodeName == trimmedSetting)
                                {
                                    newSphere.NodeName = AffectedNodesList[i].NodeName;
                                    AffectedNodesList[i].CollisionSpheres.emplace_back(newSphere);
                                    break;
                                }
                            }
                        }
                        if (std::find(ColliderNodeLines.begin(), ColliderNodeLines.end(), trimmedSetting) != ColliderNodeLines.end())
                        {
                            for (int i = 0; i < ColliderNodesList.size(); i++)
                            {
                                if (ColliderNodesList[i].NodeName == trimmedSetting)
                                {
                                    newSphere.NodeName = ColliderNodesList[i].NodeName;
                                    ColliderNodesList[i].CollisionSpheres.emplace_back(newSphere);
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }
        return true;
    }
    return false;
}

void LoadCollisionConfig()
{
    AffectedNodeLines.clear();
    ColliderNodeLines.clear();
    AffectedNodesList.clear();
    ColliderNodesList.clear();

    bool theirs = ParseCollisionFile("Data\\F4SE\\Plugins\\OCBPCollisionConfig.txt");
    if (!theirs && usingDefaultPreset && ParseCollisionFile(defaultCollision)) {   // fo4-anatomy (A-46, A-47): ours, with our preset only
        theirs = true;
        AnatomyLogLine("config|defaultcollision", (std::string("[config] no OCBPCollisionConfig.txt of the player's: "
            "Anatomy's (") + defaultCollision + ")\n").c_str());
    }
    bool ours = ParseCollisionFile("Data\\F4SE\\Plugins\\Anatomy\\OCBPCollisionConfig.txt");
    if (theirs || ours)
    {
        DumpCollisionConfigsToLog();
        logger.Info("Collision Config file is loaded successfully.\n");
        return;
    }
    logger.Info("Collision Config file is not loaded.\n");
}

void ConfigLineSplitter(std::string& line, Sphere& newSphere)
{
    std::vector<std::string> splittedFloats = split(line, ',');
    if (splittedFloats.size() > 0)
    {
        newSphere.offset.x = strtof(splittedFloats[0].c_str(), 0);
    }
    if (splittedFloats.size() > 1)
    {
        newSphere.offset.y = strtof(splittedFloats[1].c_str(), 0);
    }
    if (splittedFloats.size() > 2)
    {
        newSphere.offset.z = strtof(splittedFloats[2].c_str(), 0);
    }
    if (splittedFloats.size() > 3)
    {
        newSphere.radius = strtof(splittedFloats[3].c_str(), 0);
    }
}

int GetConfigSettingsValue(std::string line, std::string& variable)
{
    int value = 0;
    std::vector<std::string> splittedLine = split(line, '=');
    variable = "";
    if (splittedLine.size() > 1)
    {
        variable = splittedLine[0];
        trim(variable);

        std::string valuestr = splittedLine[1];
        trim(valuestr);
        value = std::stoi(valuestr);
    }

    return value;
}

float GetConfigSettingsFloatValue(std::string line, std::string& variable)
{
    float value = 0;
    std::vector<std::string> splittedLine = split(line, '=');
    variable = "";
    if (splittedLine.size() > 1)
    {
        variable = splittedLine[0];
        trim(variable);

        std::string valuestr = splittedLine[1];
        trim(valuestr);
        value = strtof(valuestr.c_str(), 0);
    }

    return value;
}

std::string GetConfigSettingsStringValue(std::string line, std::string& variable)
{
    std::string valuestr = "";
    std::vector<std::string> splittedLine = split(line, '=');
    variable = "";
    if (splittedLine.size() > 0)
    {
        variable = splittedLine[0];
        trim(variable);
    }

    if (splittedLine.size() > 1)
    {
        valuestr = splittedLine[1];
        trim(valuestr);
    }

    return valuestr;
}

void printSpheresMessage(std::string message, std::vector<Sphere> spheres)
{
    for (int i = 0; i < spheres.size(); i++)
    {
        message += " Spheres: ";
        message += std::to_string(spheres[i].offset.x);
        message += ",";
        message += std::to_string(spheres[i].offset.y);
        message += ",";
        message += std::to_string(spheres[i].offset.z);
        message += ",";
        message += std::to_string(spheres[i].radius);
    }
    logger.Info("%s\n", message.c_str());
}

std::vector<std::string> ConfigLineVectorToStringVector(std::vector<ConfigLine> linesList)
{
    std::vector<std::string> outVector;

    for (int i = 0; i < linesList.size(); i++)
    {
        std::string str = linesList[i].NodeName;
        trim(str);
        outVector.emplace_back(str);
    }
    return outVector;
}

void DumpConfigsToLog()
{
    // Log contents of config
    logger.Info("***** Config Dump *****\n");
    for (auto section : config) {
        logger.Info("[%s]\n", section.first.c_str());
        for (auto setting : section.second) {
            logger.Info("%s=%f\n", setting.first.c_str(), setting.second);
        }
    }

    logger.Info("***** ConfigArmor Dump *****\n");
    for (auto section : configArmor) {
        logger.Info("[%s]\n", section.first.c_str());
        for (auto setting : section.second) {
            logger.Info("%s=%f\n", setting.first.c_str(), setting.second);
        }
    }
}

void DumpWhitelistToLog() {
    logger.Info("***** Whitelist Dump *****\n");
    for (auto section : whitelist) {
        logger.Info("[%s]\n", section.first.c_str());
        for (auto setting : section.second) {
            logger.Info("%s= female: %d, male: %d\n", setting.first.c_str(), setting.second.female, setting.second.male);
        }
    }
}

void DumpCollisionConfigsToLog() {

    logger.Info("***** Affected Node Lines Dump *****\n");
    for (auto line : AffectedNodeLines)
    {
        logger.Info("%s\n", line.c_str());
    }

    logger.Info("***** Collider Node Lines Dump *****\n");
    for (auto line : ColliderNodeLines)
    {
        logger.Info("%s\n", line.c_str());
    }

    logger.Info("***** Affected Nodes Dump *****\n");
    for (auto node : AffectedNodesList)
    {
        logger.Info("%s\n", node.NodeName.c_str());
        printSpheresMessage("", node.CollisionSpheres);
    }

    logger.Info("***** Collider Nodes Dump *****\n");
    for (auto node : ColliderNodesList)
    {
        logger.Info("%s\n", node.NodeName.c_str());
        printSpheresMessage("", node.CollisionSpheres);
    }
}