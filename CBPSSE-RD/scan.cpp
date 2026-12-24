// fo4-ocbpc: modified by fo4-anatomy (ReidenXerx), 2026-09-23: the run-time bones and the mouths, each frame.
// The original OpenCBP_FO4 / OCBPC code is under the MIT licence (LICENSE); these changes
// are under the GNU General Public License, version 3 (COPYING), with the additional
// permission for F4SE stated in README.md.
#pragma once
#define DEBUG

#include <cstdlib>
#include <cstdio>

#include <typeinfo>

#include <memory>
#include <vector>
#include <chrono>
#include <algorithm>
#include <cassert>
#include <atomic>
#include <string>
#include <sstream>
#include <iterator>
#include <algorithm>
#include <atomic>
#include <functional>

#include <unordered_set>
#include <unordered_map>

#include "ActorEntry.h"
#include "Game.h"
#include "ActorUtils.h"
#include "Skirt.h"
#include "Canal.h"
#include "Health.h"
#include "Strands.h"
#include "Fluid.h"
#include "log.h"
#include "Thing.h"
#include "config.h"
#include "PapyrusOCBP.h"
#include "SimObj.h"
#include "BoneOffsets.h"
#include "Bones.h"
#include "Mouth.h"
#include "Aim.h"
#include "Sound.h"
#include "TubeCollide.h"
#include "Utility.hpp"
#include "FrameCost.h"

#pragma warning(disable : 4996)

using actorUtils::IsActorMale;
using actorUtils::IsActorTorsoArmorEquipped;
using actorUtils::IsActorTrackable;
using actorUtils::IsActorValid;


//void UpdateWorldDataToChild(NiAVObject)
void DumpTransform(NiTransform) {}   // the classic build printed to the console; nothing reads it


bool visitObjects(NiAVObject  *parent, std::function<bool(NiAVObject*, int)> functor, int depth = 0) {
    if (!parent) return false;
    NiNode * node = G::AsNode(parent);
    if (node) {
        if (functor(parent, depth))
            return true;

        for (UInt32 i = 0; i < G::ChildCount(node); i++) {
            NiAVObject * object = G::Child(node, i);
            if (object) {
                if (visitObjects(object, functor, depth+1))
                    return true;
            }
        }
    }
    else if (functor(parent, depth))
        return true;

    return false;
}

std::string spaces(int n) {
    auto s = std::string(n , ' ');
    return s;
}

bool printStuff(NiAVObject *avObj, int depth) {
    std::string sss = spaces(depth);
    const char *ss = sss.c_str();
    //logger.info("%savObj Name = %s, RTTI = %s\n", ss, avObj->m_name, avObj->GetRTTI()->name);

    //NiNode *node = G::AsNode(avObj);
    //if (node) {
    //	logger.info("%snode %s, RTTI %s\n", ss, node->m_name, node->GetRTTI()->name);
    //}
    //return false;
}

template<class T>
inline void safe_delete(T*& in) {
    if (in) {
        delete in;
        in = NULL;
    }
}



std::unordered_map<UInt32, SimObj> actors;
RE::TESObjectCELL* curCell = nullptr;


void UpdateActors() {
    //LARGE_INTEGER startingTime, endingTime, elapsedMicroseconds;
    //LARGE_INTEGER frequency;

    //QueryPerformanceFrequency(&frequency);
    //QueryPerformanceCounter(&startingTime);

    // We scan the cell and build the list every time - only look up things by ID once
    // we retain all state by actor ID, in a map - it's cleared on cell change
    actorEntries.clear();
    FrameCost::BeginFrame();   // fo4-anatomy (2026-11-06): what this frame costs, by part (FrameCost.h)


	//if (tuningModeCollision != 0)
	//{
	//	frameCount++;
	//	if (frameCount % (120 * tuningModeCollision) == 0)
	//	{
	//		loadMasterConfig();
	//		loadCollisionConfig();
	//		loadExtraCollisionConfig();

	//		actors.clear();
	//	}
	//	if (frameCount >= 1000000)
	//		frameCount = 0;
	//}

    //logger.error("scan Cell\n");
    NiPoint3 actorPos;

    // If no player then return
    auto player = G::LookupActor(0x14);
    G::Once("scan|enter", "diag: UpdateActors runs; player {} root {}", (void*)player, (void*)(player ? G::Root(player) : nullptr));
    if (!player || !G::Root(player)) return;

    // If player has no cell then return
    auto cell = player->parentCell;
    if (!cell) return;

	callCount = 0;

    float xLow = 9999999.0; 
    float xHigh = -9999999.0;
    float yLow = 9999999.0;
    float yHigh = -9999999.0;
    float zLow = 9999999.0;
    float zHigh = -9999999.0;

    if (cell != curCell) {
        logger.Error("cell change %d\n", cell->formID);
        curCell = cell;
        actors.clear();
        actorEntries.clear();
        RefreshHeldFaces();   // fo4-anatomy: no scan this frame; the held faces are found again by form
    } else {
        // fo4-anatomy (Runtime Database): the actors the game is simulating near the player (ProcessLists, the player
        // first), not the object list of the player's cell: TESObjectCELL has no layout in CommonLibF4RD, and the
        // cell's list left out everyone one exterior cell over (A-44). The distance filter below is unchanged, so
        // the physics still runs on the same radius.
        std::vector<Actor*> candidates;
        candidates.push_back(player);
        if (auto* lists = RE::ProcessLists::GetSingleton()) {
            for (const auto& handle : lists->highActorHandles) {
                if (auto actorPtr = handle.get(); actorPtr && actorPtr.get() != player)
                    candidates.push_back(actorPtr.get());
            }
        }
        G::Once("scan|cand|" + std::to_string(candidates.size() > 1), "diag: scan candidates {} (player + high actors), "
            "process lists {}", candidates.size(), (void*)RE::ProcessLists::GetSingleton());
        for (Actor* actor : candidates) {
            {
                if (actor && G::Root(actor)) {

                    if (G::Root(actor))
                    {
                        //Getting border values;
                        actorPos = G::World(G::Root(actor)).pos;

                        // fo4-anatomy (12-24): the range is MCM > Physics' (15 or 25 m); one already simulated keeps
                        // 2 m of slack, and on leaving its bones go back to rest (the animation alone shows them, not a
                        // frozen bounce) and it is dropped: coming back binds it afresh
                        auto tracked = actor != player ? actors.find(actor->formID) : actors.end();
                        const float limit = tracked != actors.end() ? actorDistanceKeep : actorDistance;
                        if (actor != player && distanceNoSqrt(G::World(G::Root(player)).pos, actorPos) > limit) {
                            logger.Info("Actor with form ID %08x too far away\n", actor->formID);
                            if (tracked != actors.end()) {
                                tracked->second.Rest(actor);
                                actors.erase(tracked);
                            }
                            continue;
                        }

                        if (xLow > actorPos.x)
                            xLow = actorPos.x;
                        if (xHigh < actorPos.x)
                            xHigh = actorPos.x;
                        if (yLow > actorPos.y)
                            yLow = actorPos.y;
                        if (yHigh < actorPos.y)
                            yHigh = actorPos.y;
                        if (zLow > actorPos.z)
                            zLow = actorPos.z;
                        if (zHigh < actorPos.z)
                            zHigh = actorPos.z;
                    }

                    // Find if actors is already being tracked
                    auto soIt = actors.find(actor->formID);
                    // fo4-anatomy (A-69): left out only by the preset's sex filter -> tracked for our bones alone
                    const bool full = soIt == actors.end() && IsActorTrackable(actor);
                    const bool ours = soIt == actors.end() && !full && !anatomyBones.empty() &&
                                      actorUtils::IsActorTrackableForAnatomy(actor);
                    if (full || ours) {
                        // Make SimObj and place new element in Things
                        auto obj = SimObj(actor, config);
                        obj.anatomyOnly = ours;
                        if (IsActorValid(actor)) {
                            actors.emplace(actor->formID, obj);
                            actorEntries.emplace_back(ActorEntry{ actor->formID, actor });
                        }
                    }
                    else if (IsActorValid(actor)) {
                        actorEntries.emplace_back(ActorEntry{ actor->formID, actor });
                    }
                }
            }
        }
    }

    UpdateBoneOffsets();   // fo4-anatomy (2026-11-23): per-actor bone lengths, after the animation, before the aim and physics

    // If valid actorPos?
    if (xLow < 9999999 && yLow < 9999999 && zLow < 9999999 && xHigh > -9999999 && yHigh > -9999999 && zHigh > -9999999)
    {
        xLow -= 100.0;
        yLow -= 100.0;
        zLow -= 100.0;
        xHigh += 100.0;
        yHigh += 100.0;
        zHigh += 100.0;

        //SaveLastColliderPositions();
        FrameCost::Lap(FrameCost::kScan);

        UpdateAims();     // fo4-anatomy (A-28): every shaft onto its opening, before the colliders are built from it
        FrameCost::Lap(FrameCost::kAim);
        Sound::Update();  // fo4-anatomy (A-67): the engine's own sex sounds and Rapport's events, from those depths
        FrameCost::Lap(FrameCost::kSound);

        otherColliders.clear();

        CreateOtherColliders();

        UpdateColliderPositions(otherColliders);
        FrameCost::Lap(FrameCost::kColliders);

        UpdateMouths();   // fo4-anatomy: every mouth against every penis chain, after the colliders moved
        FrameCost::Lap(FrameCost::kMouth);

        BuildTubes();     // fo4-anatomy: the penis chains as tubes for this frame's collisions ([Tube])
        FrameCost::Lap(FrameCost::kTubes);

        //LoadLastColliderPositions();

        //Spatial Hashing
        hashSize = floor((xHigh - xLow) / gridsize) * floor((yHigh - yLow) / gridsize) * floor((zHigh - zLow) / gridsize);

        /*if (frameCount % 45 == 0)
        LOG_INFO("Hashsize=%d", hashSize);*/

        partitions.clear();

        //logger.Info("Starting collider hashing\n");

        std::vector<long> ids;
        std::vector<long> hashIdList;
        for (int i = 0; i < otherColliders.size(); i++)
        {
            //LOG_INFO("otherColliders[%d]: %s",i, otherColliders[i].CollisionObject->m_name);

            ids.clear();
            for (int j = 0; j < otherColliders[i].collisionSpheres.size(); j++)
            {
                hashIdList = GetHashIdsFromPos(otherColliders[i].collisionSpheres[j].worldPos, otherColliders[i].collisionSpheres[j].radius, hashSize);

                for (int m = 0; m < hashIdList.size(); m++)
                {
                    // Place all unfound IDs into ids and partitions
                    if (std::find(ids.begin(), ids.end(), hashIdList[m]) != ids.end())
                        continue;
                    else
                    {
                        //LOG_INFO("ids.emplace_back(%d)", hashIdList[m]);
                        ids.emplace_back(hashIdList[m]);
                        partitions[hashIdList[m]].partitionCollisions.emplace_back(otherColliders[i]);
                    }
                }
            }
        }
        //LOG_INFO("End of collider hashing");
        //LOG_INFO("Partitions size=%d", partitions.size());
        FrameCost::Lap(FrameCost::kHash);
    }
    FrameCost::Lap(FrameCost::kScan);   // no actor in reach: the scan alone

    //static bool done = false;
    //if (!done && player->loadedState->node) {
    //	visitObjects(player->loadedState->node, printStuff);
    //	BSFixedString cs("UUNP");
    //	auto bodyAV = player->loadedState->node->GetObjectByName(cs.data);
    //	BSTriShape *body = bodyAV->GetAsBSTriShape();
    //	logger.info("GetAsBSTriShape returned  %lld\n", body);
    //	auto geometryData = body->geometryData;
    //	//logger.info("Num verts = %d\n", geometryData->m_usVertices);


    //	done = true;
    //}

    ReloadPhysicsSettingsIfChanged();   // fo4-anatomy (12-20): Anatomy's MCM > Physics, after the pause menu closed

    // Reload config
    static int count = 0;
    if (configReloadCount && count++ > configReloadCount) {
        count = 0;
        auto reloadActors = LoadConfig();
        for (auto& a : actorEntries) {
            auto objIterator = actors.find(a.id);
            if (objIterator == actors.end()) {
                //logger.error("Sim Object not found in tracked actors\n");
            }
            else {
                objIterator->second.UpdateConfig(a.actor, boneNames, config);
            }
        }

        // Clear actors
        if (reloadActors) {
            actors.clear();
            actorEntries.clear();
        }
    }

    // fo4-anatomy (A-44, A-45): our bones on every loaded actor, not only this cell's, and at rest on those
    // OCBPC does not move this frame
    FrameCost::Lap(FrameCost::kOther);
    {
        std::vector<UInt32> simulated;
        for (auto& a : actorEntries)
            simulated.push_back(a.id);
        EnsureLoadedActors(12, simulated);
        UpdateServitronMouths();   // fo4-anatomy (2026-11-22): a Servitron head's mouth panel
        SampleBoneOffsets();       // fo4-anatomy (2026-11-23): [Log] samples, after the aim and the physics
    }
    FrameCost::Lap(FrameCost::kLoaded);

    //logger.error("Updating %d entities\n", actorEntries.size());
    G::Once("scan|entries|" + std::to_string(actorEntries.size() > 1), "diag: actor entries {} (cell {})",
        actorEntries.size(), (void*)curCell);
    Health::Tick();   // fo4-anatomy: the health check after a save load (Health.h)
    Strands::Tick();   // fo4-anatomy (2026-10-16): fluid strands after a pull-out (Strands.h)
    Fluid::Tick();     // and the climax fluid (Fluid.h)
    FrameCost::Lap(FrameCost::kTicks);
    // fo4-anatomy (A-57): what the physics costs per frame, to put numbers on a 3BBB body against CBBE's
    double physUs = 0.0;
    size_t physActors = 0, physBones = 0;
    for (auto &a : actorEntries) {
        EnsureAnatomyBones(a.actor);   // fo4-anatomy (A-21): our bones exist before OCBPC looks them up by name
        FrameCost::Lap(FrameCost::kBones);
        auto objIterator = actors.find(a.id);
        if (objIterator == actors.end()) {
            //logger.error("Sim Object not found in tracked actors\n");
        }
        else {
            auto &simObj = objIterator->second;
            if (simObj.IsBound()) {
                // fo4-anatomy (h_wushen, 2026-11-06): the config only when it changed or every 30 frames
                // (SimObj::ConfigDue); detectArmor first, so the armor walk runs only where it is on
                const bool armorNow = detectArmor && IsActorTorsoArmorEquipped(a.actor);
                if (simObj.ConfigDue(configGeneration, armorNow, a.id))
                    simObj.UpdateConfig(a.actor, boneNames, armorNow ? configArmor : config);
                FrameCost::Lap(FrameCost::kConfig);
                const auto t0 = std::chrono::steady_clock::now();
                simObj.Update(a.actor);
                physUs += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
                physActors++;
                physBones += simObj.things.size();
            }
            else {
                if (IsActorTorsoArmorEquipped(a.actor) && detectArmor) {
  //                  logger.Info("torso armor detected on actor %x\n", a.actor->formID);
                    simObj.Bind(a.actor, boneNames, configArmor);
                }
                else {
                    simObj.Bind(a.actor, boneNames, config);
                }
            }
        }
        FrameCost::Lap(FrameCost::kPhysics);
        UpdateSkirt(a.actor);   // fo4-anatomy (roadmap 5): the skirt nodes, after the body's own physics
        FrameCost::Lap(FrameCost::kSkirt);
        UpdateCanal(a.actor);   // fo4-anatomy (2026-10-07): the canal wraps the shaft UpdateAims laid in her
        FrameCost::Lap(FrameCost::kCanal);
    }
    FrameCost::EndFrame(actorEntries.size());
    {
        // every 1800 frames (~30 s at 60 fps): the physics' average and worst cost per frame, and what it moved
        static size_t frames = 0, actorSum = 0, boneSum = 0;
        static double usSum = 0.0, usWorst = 0.0;
        if (physActors > 0) {
            frames++;
            actorSum += physActors;
            boneSum += physBones;
            usSum += physUs;
            usWorst = (std::max)(usWorst, physUs);
            if (frames >= 1800) {
                spdlog::info("physics: {:.0f} us per frame on average, worst {:.0f} us, over {} frames; {:.1f} actors and "
                             "{:.0f} bones simulated per frame", usSum / frames, usWorst, frames,
                             (double)actorSum / frames, (double)boneSum / frames);
                frames = actorSum = boneSum = 0;
                usSum = usWorst = 0.0;
            }
        }
    }

FAILED:
    return;
    //QueryPerformanceCounter(&endingTime);
    //elapsedMicroseconds.QuadPart = endingTime.QuadPart - startingTime.QuadPart;
    //elapsedMicroseconds.QuadPart *= 1000000000LL;
    //elapsedMicroseconds.QuadPart /= frequency.QuadPart;
    //logger.info("Update Time = %lld ns\n", elapsedMicroseconds.QuadPart);
}

