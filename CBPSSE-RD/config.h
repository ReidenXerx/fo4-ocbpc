// fo4-ocbpc: modified by fo4-anatomy (ReidenXerx), 2026-09-23: [Props] settings and targets.
// The original OpenCBP_FO4 / OCBPC code is under the MIT licence (LICENSE); these changes
// are under the GNU General Public License, version 3 (COPYING), with the additional
// permission for F4SE stated in README.md.
#pragma once
#include <unordered_map>
#include <vector>


enum eLogLevels
{
	LOGLEVEL_ERR = 0,
	LOGLEVEL_WARN,
	LOGLEVEL_INFO,
};

class Configuration {
};

struct whitelistSex {
    bool male;
    bool female;
};

typedef std::unordered_map<std::string, float> configEntry_t;
typedef std::unordered_map<std::string, configEntry_t> config_t;
typedef std::unordered_map<std::string, configEntry_t> configOverrides_t;
typedef std::unordered_map<std::string, std::unordered_map<std::string, whitelistSex>> whitelist_t;

extern bool playerOnly;
extern bool femaleOnly;
extern bool maleOnly;
extern bool npcOnly;
extern bool detectArmor;
extern bool useWhitelist;
// fo4-anatomy (A-55): [General] contactConstraint, on unless 0: a collider holds a body bone on its surface
extern bool contactConstraint;
// fo4-anatomy (A-49): the bones Anatomy's own [Attach] names. A player's preset with useWhitelist=1 simulates only the
// bones ITS [Whitelist] lists, which never name ours (a player's report, 2026-09-28: no genital movement at all), so
// ours pass the per-bone whitelist; the actor must still pass the preset's race whitelist.
#include <set>
extern std::set<std::string> anatomyBones;

extern int configReloadCount;
extern config_t config;
extern config_t configArmor;
extern whitelist_t whitelist;
extern std::vector<std::string> raceWhitelist;
extern std::unordered_map<UInt32, bool> armorIgnore;
bool LoadConfig();
extern unsigned configGeneration;   // fo4-anatomy: +1 on every LoadConfig (SimObj::ConfigDue)
// the health check (Health.cpp): the preset LoadConfig read last, and whether it is Anatomy's own (no ocbp.ini)
const std::string& PresetInUse(bool& anatomys);
void DumpWhitelistToLog();
// fo4-anatomy (12-20): Anatomy's MCM > Physics (bounce, stiffness, damping per body part). The menu-close sink marks the
// settings stale (any thread); the scan thread re-reads them once, and only when MCM wrote the file since
void PhysicsSettingsMayHaveChanged();
void ReloadPhysicsSettingsIfChanged();
void WatchPhysicsSettings();       // at kGameDataReady: the pause menu's close event
std::string PhysicsScalesText();   // "" when every part is x1 (the health check)


//void Log(const int msgLogLevel, const char* fmt, ...);

//#define LOG(fmt, ...) Log(LOGLEVEL_WARN, fmt, ##__VA_ARGS__)
//#define LOG_ERR(fmt, ...) Log(LOGLEVEL_ERR, fmt, ##__VA_ARGS__)
//#define LOG_INFO(fmt, ...) Log(LOGLEVEL_INFO, fmt, ##__VA_ARGS__)

//Collision Stuff

struct Sphere
{
	NiPoint3 offset = NiPoint3(0, 0, 0);
	double radius = 4.0;
	double radiuspwr2 = 16.0;
	NiPoint3 worldPos = NiPoint3(0, 0, 0);
	std::string NodeName;
};

struct ConfigLine
{
	std::vector<Sphere> CollisionSpheres;
	std::string NodeName;
};

extern int collisionSkipFrames;

extern int gridsize;
extern int adjacencyValue;
extern int tuningModeCollision;
extern float actorDistance;
extern float actorDistanceKeep;

extern float collisionX;
extern float collisionY;
extern float collisionZ;

// fo4-anatomy props (ocbp.ini [Props])
extern std::vector<std::string> propNodes;
extern float propRadius;
extern float propSpacing;
extern float propMaxLength;
extern float propMinBound;
// [Props] targets: the only bones a prop may push (empty = every affected bone, OCBPC's own rule).
// fo4-anatomy lists its genital and anus bones: a mug held at the chest must not push her breasts.
extern std::vector<std::string> propTargets;
// fo4-anatomy: [Log] discover=1 walks nearby actors' scene graphs every 2 s for genital-looking nodes
// (the discovery log's [node] lines). A developer's tool: off unless an ini turns it on.
extern bool discoverNodes;
bool PropReaches(const char* bone);

extern std::vector<std::string> AffectedNodeLines;
extern std::vector<std::string> ColliderNodeLines;

extern std::vector<ConfigLine> AffectedNodesList; //Nodes that can be collided with
extern std::vector<ConfigLine> ColliderNodesList; //Nodes that can collide nodes

void LoadCollisionConfig();

void ConfigLineSplitter(std::string &line, Sphere &newSphere);

int GetConfigSettingsValue(std::string line, std::string &variable);
std::string GetConfigSettingsStringValue(std::string line, std::string &variable);

float GetConfigSettingsFloatValue(std::string line, std::string &variable);

void printSpheresMessage(std::string message, std::vector<Sphere> spheres);

std::vector<std::string> ConfigLineVectorToStringVector(std::vector<ConfigLine> linesList);

void DumpCollisionConfigsToLog();

//bool IsActorMale(Actor* actor);

//bool RegisterFuncs(VMClassRegistry* registry);
//BSFixedString GetVersion(StaticFunctionTag* base);
//BSFixedString GetVersionMinor(StaticFunctionTag* base);
//BSFixedString GetVersionBeta(StaticFunctionTag* base);