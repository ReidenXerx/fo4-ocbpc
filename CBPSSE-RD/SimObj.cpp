// fo4-ocbpc: modified by fo4-anatomy (ReidenXerx), 2026-09-23: stretch groups.
// The original OpenCBP_FO4 / OCBPC code is under the MIT licence (LICENSE); these changes
// are under the GNU General Public License, version 3 (COPYING), with the additional
// permission for F4SE stated in README.md.

#include "ActorUtils.h"
#include "Game.h"
#include "config.h"
#include "log.h"
#include "PapyrusOCBP.h"
#include "SimObj.h"

using actorUtils::IsBoneInWhitelist;
using actorUtils::IsActorInPowerArmor;

// Note we don't ref count the nodes becasue it's ignored when the Actor is deleted, and calling Release after that can corrupt memory
std::vector<std::string> boneNames;

SimObj::SimObj(Actor *actor, config_t &config)
    : things(4) {
    id = actor->formID;
}

SimObj::~SimObj() {
}


bool SimObj::Bind(Actor *actor, std::vector<std::string>& boneNames, config_t &config)
{
//	logger.error("bind\n");

    if (!actor) {
        return false;
    }
    auto loadedData = G::Root(actor);
    if (loadedData) {
        bound = true;

        things.clear();
        for (std::string b : boneNames) {
            if (anatomyOnly && !anatomyBones.count(b))
                continue;
            const char* bone_c_str = b.c_str();
            BSFixedString cs(bone_c_str);
            auto bone = G::SkeletonNode(loadedData, cs);
            if (!bone) {
                logger.Info("Failed to find Bone %s for actor %08x\n", b.c_str(), actor->formID);
            } else {
                //logger.info("Doing Bone %s for actor %08x\n", b, actor->formID);
                things.emplace(b, Thing(actor, bone, cs));
            }
        }
        { std::vector<std::string> none; UpdateConfig(actor, none, config); }
        return  true;
    }
    return false;
}

// fo4-anatomy (12-24, Dudu's MCM > Physics range): an NPC past the range leaves the simulation; its bones go back to
// their rest so the animation alone shows them, not the last frame's bounce frozen in place
void SimObj::Rest(Actor *actor) {
    if (!bound || !actor)
        return;
    for (auto &t : things)
        t.second.Reset(actor);
}

void SimObj::Update(Actor *actor) {
    if (!bound)
        return;
    logger.Error("SimObj::Update\n");
    for (auto &t : things) {
        logger.Info("SimObj update: doing thing %s\n", t.first.c_str());
        
        // Might be a better way to do this
        // fo4-anatomy (2026-11-06): by reference; the copy was made per bone, per frame
        if (auto ign = boneIgnores.find(actor->formID); ign != boneIgnores.end()) {
            auto it = ign->second.find(t.first);
            if (it != ign->second.end() && it->second)
                continue;
        }

        if (!useWhitelist || ((IsBoneInWhitelist(actor, t.first) || anatomyBones.count(t.first)) && useWhitelist) &&
            !IsActorInPowerArmor(actor))
        {
            logger.Error("SimObj::Update - calling Thing::Update\n");
            t.second.Update(actor);
        }
    }
    UpdateStretch(actor);
    //logger.error("end SimObj update\n");
}

static float Length(const NiPoint3& p) {
    return std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
}

// The part of a bone's push across its opening's axis (the whole push when no axis is set).
static NiPoint3 Across(const Thing& t) {
    const NiPoint3& d = t.lastLocalDiff;
    const NiPoint3& a = t.stretchAxis;
    float along = d.x * a.x + d.y * a.y + d.z * a.z;
    return d - a * along;
}

// fo4-anatomy stretch groups (see Thing.h): per group, the SMALLEST push across the opening among its
// bones says how big the object in the opening is; past the knee, every member moves its "<bone>_Stretch"
// child further out along its own push across the axis. A group needs two members on this actor: one bone
// alone cannot tell a big object from a small one beside it.
void SimObj::UpdateStretch(Actor* actor) {
    std::unordered_map<int, float> smallest;
    std::unordered_map<int, int> members;
    for (auto& t : things) {
        int g = (int)t.second.stretchGroup;
        if (g <= 0)
            continue;
        float d = Length(Across(t.second));
        auto it = smallest.find(g);
        if (it == smallest.end() || d < it->second)
            smallest[g] = d;
        members[g] += 1;
    }
    if (smallest.empty() || !actor || !G::Root(actor) || !G::Root(actor))
        return;
    auto root = G::Root(actor);
    for (auto& t : things) {
        int g = (int)t.second.stretchGroup;
        if (g <= 0)
            continue;
        BSFixedString childName((t.first + "_Stretch").c_str());
        NiAVObject* child = G::SkeletonNode(root, childName);
        // only OUR stretch node, the child of the simulated bone. After a sexchange round trip (Fo4-mcp 11-15) the
        // game leaves the re-made body skin half-bound, Bones waits, our nodes are never made, and the name search
        // falls back to the body's own stranded copy hanging off the actor's root: zeroing ITS position put it at the
        // feet and drew the vertices weighted to it as a rod to the floor (with the engine off, none)
        NiAVObject* parent = child ? G::Parent(child) : nullptr;
        if (!parent || !G::Name(parent) || _stricmp(G::Name(parent), t.first.c_str()) != 0)
            continue;
        float extra = t.second.stretchGain * (smallest[g] - t.second.stretchKnee);
        if (members[g] < 2 || extra < 0.0f)
            extra = 0.0f;
        if (t.second.stretchMax > 0.0f && extra > t.second.stretchMax)
            extra = t.second.stretchMax;
        NiPoint3 across = Across(t.second);
        float m = Length(across);
        G::Local(child).pos = (m > 1e-4f && extra > 0.0f) ? across * (extra / m) : NiPoint3(0, 0, 0);
    }
}

bool SimObj::ConfigDue(unsigned a_generation, bool a_armor, UInt32 a_formID) {
    if (cfgGeneration != a_generation || cfgArmor != a_armor) {
        if (cfgGeneration == ~0u)
            cfgFrames = a_formID % kConfigEvery;   // first time: spread the actors' refreshes over the frames
        cfgGeneration = a_generation;
        cfgArmor = a_armor;
        return true;
    }
    if (++cfgFrames >= kConfigEvery) {
        cfgFrames = 0;
        return true;
    }
    return false;
}

bool SimObj::UpdateConfig(Actor* actor, std::vector<std::string>& boneNames, config_t& config) {
    logger.Error("SimObj::UpdateConfig\n");
    if (!actor) {
        return false;
    }
    auto loadedData = G::Root(actor);
    if (loadedData) {
        for (std::string b : boneNames) {
            if (anatomyOnly && !anatomyBones.count(b))
                continue;
            logger.Error("SimObj::UpdateConfig - adding bone %s\n", b.c_str());
            BSFixedString cs(b.c_str());
            auto bone = G::SkeletonNode(loadedData, cs);
            auto findBone = things.find(b);
            if (!bone) {
                logger.Info("Failed to find Bone %s for actor %08x\n", b.c_str(), actor->formID);
            }
            else if (findBone == things.end()) {
                //logger.info("Doing Bone %s for actor %08x\n", b, actor->formID);
                things.emplace(b, Thing(actor, bone, cs));
            }
        }
    }
    for (auto &thing : things) {
        thing.second.UpdateConfig(config[std::string(thing.first)]);
    }
    return true;
}