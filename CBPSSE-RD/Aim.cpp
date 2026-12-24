// fo4-ocbpc: written for fo4-anatomy by ReidenXerx, 2026-09-24 (A-28). What it does and why: Aim.h.
// Licensed under the GNU General Public License, version 3 (COPYING), with the additional
// permission for F4SE stated in README.md.
#include "Aim.h"

#include "Game.h"
#include "Hook.h"
#include "ActorEntry.h"
#include "ActorUtils.h"
#include "AimSolve.h"
#include "Bones.h"
#include "CollisionHub.h"
#include "FaceAuthority.h"
#include "Mouth.h"
#include "SimObj.h"
#include "Strands.h"
#include "Fluid.h"


#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
	using AimSolve::V3;

	bool enabled = false;
	std::vector<std::string> chainNames;          // root first, tip last
	std::vector<std::string> handNames;           // knuckle bones: a hand there holds a shaft
	std::vector<std::string> gripSides;           // LArm, RArm: <side>_Finger21..53 make a grip
	AimSolve::Params params;
	// Her openings, in Pelvis_skin's frame (physics_config.py writes them): entrance, inward axis, the
	// path inside. The throat per sex, the entrance [Mouth]'s mouth: its part in the mouth in HEAD's frame,
	// its part down the neck in Neck's, so it bends where her neck bends (her head thrown back swung a
	// HEAD-only path forward out of her throat: the owner's x-ray, 2026-09-25).
	NiPoint3 vaginaAt, vaginaIn, anusAt, anusIn;
	bool anusMale = false;                        // A-69: a man's anus ([Aim] anusM, anusInM, anusPathM)
	NiPoint3 anusAtM, anusInM;
	std::vector<NiPoint3> anusPathM;
	// Servitron (Nexus 32801, 2026-10-08): its own rubber openings sit elsewhere than ours; a Servitron wearing
	// fo4-anatomy's rigged rubber abdomen (servitronBone) is aimed at them ([Aim] vaginaS, vaginaInS, vaginaPathS, anusS...)
	std::string servitronBone = "AnatSrvVag_F";
	bool vaginaSrv = false, anusSrv = false;
	NiPoint3 vaginaAtS, vaginaInS, anusAtS, anusInS;
	std::vector<NiPoint3> vaginaPathS, anusPathS;
	std::vector<NiPoint3> vaginaPath, anusPath, throatF, throatM, throatNeckF, throatNeckM;
	bool vagina = false, anus = false, mouths = true;
	// The shaft enters a mouth this far BELOW the line where her lips meet: centred on that line its upper
	// half rode over her upper lip and into her cheek and nose (the owner's look, 2026-09-24). With its axis
	// a radius down, its top runs under her upper lip and the contact mouth drops her jaw around the rest.
	float mouthDrop = 1.3f;
	// ... and it turns onto her mouth's own axis this far IN FRONT of her lips (A-32): straight from his hips
	// to her lips, a shaft crossed them at the animation's slant, cutting an oval wider than her mouth opens,
	// and her mouth's corner clipped it (the owner's look, 2026-09-25). Along the axis it cuts a circle.
	float mouthLead = 1.5f;
	// [Aim] probe=1 (dev): once a second per shaft and mouth in reach, what a new lock would say, and where the
	// animation's tip is against her mouth (the owner's lying blowjob, 2026-09-26: the shaft through her chin)
	bool probe = false;
	std::unordered_map<std::uint64_t, std::pair<ULONGLONG, int>> probed;   // pair -> (last line, lines)
	std::string anatomyBone = "AnatVulva";        // an actor carries our openings only with our bones
	const char* kPelvis = "Pelvis_skin";
	// The shape ([Shape], A-31): every chain's shaft this thin and its head this big, one head size per man
	bool shapeOn = false;
	float shaftScale = 1.0f, headLo = 1.0f, headHi = 1.0f;

	// AAF's busy actors, from Anatomy:Arousal's tick (AnatomyAim.SetBusy); old news counts as none
	std::mutex busyLock;
	std::unordered_map<UInt32, float> depths;      // AimDepth: this frame's (the scan thread's own, like UpdateMouths)
	std::unordered_map<UInt32, UInt32> partners;   // AimPartner: who the depth is with this frame (A-67's events)
	std::unordered_map<UInt32, float> orals;       // AimOralDepth: a shaft in this actor's MOUTH (A-67's oral sounds)
	std::unordered_map<UInt32, UInt32> oralPartners;   // AimOralPartner: whose shaft that is
	std::unordered_map<UInt32, bool> inMouth;      // AimInMouth: this actor's own shaft is locked in a mouth
	std::unordered_map<UInt32, bool> received;     // AimReceived: this actor's vagina or anus holds a shaft
	std::unordered_map<UInt32, unsigned> receivedKinds;   // AimReceivedKinds: bit 0 her vagina, bit 1 her anus holds a shaft
	std::unordered_map<UInt32, int> depthKinds;    // AimDepthKind: which opening that depth is in (AimSolve::Kind)
	std::unordered_map<UInt32, float> grips;       // AimGripDepth: this actor's shaft through a gripping hand
	std::unordered_map<UInt32, UInt32> gripPartners;   // AimGripPartner: whose hand
	std::vector<AimOpening> openings;              // AimOpenings: this frame's vaginas, anuses and mouths
	// AimShaft: the shaft locked in her opening this frame, its chain's world points root to tip (key: owner << 8 | kind)
	std::unordered_map<std::uint64_t, std::vector<NiPoint3>> shafts;
	std::unordered_set<UInt32> busy;
	ULONGLONG busyAt = 0;
	const ULONGLONG kBusyStaleMs = 10000;

	// What touched the chain between our frames (cad7753, 2026-11-06): counted per man, logged every 2 s in a scene.
	// "moved" = not exactly what we wrote; "near" = within the tolerance below, so still taken as ours.
	struct Flap
	{
		unsigned frames = 0, rotMoved = 0, rotNear = 0, posMoved = 0, posNear = 0, scaleMoved = 0, scaleNear = 0;
		unsigned locks = 0, releases = 0;
		float rotDevMax = 0.0f, posDevMax = 0.0f, scaleDevMax = 0.0f;
		float baseScaleMin = 1e9f, baseScaleMax = -1e9f;   // the tip's "animation" scale this window
		unsigned relaid = 0;                               // the player: re-laid after his own animation update (Relay)
		ULONGLONG since = 0;
		int lines = 0;
	};
	// 0 = exact, as before 1.2.31: cad7753's own flap counts showed the chain re-keyed in full every frame (near 0,
	// worst 0.69), so a tolerance fixed nothing there; kept at 0 to change nothing else (the counters stay)
	const float kRotNear = 0.0f;
	const float kPosNear = 0.0f;
	const float kScaleNear = 0.0f;

	float RotDev(const NiMatrix43& a, const NiMatrix43& b)
	{
		float d = 0.0f;
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++)
				d = (std::max)(d, std::fabs(a.data[i][j] - b.data[i][j]));
		return d;
	}

	float PosDev(const NiPoint3& a, const NiPoint3& b)
	{
		return (std::max)({ std::fabs(a.x - b.x), std::fabs(a.y - b.y), std::fabs(a.z - b.z) });
	}

	struct Held
	{
		AimSolve::State state;
		Flap flap;
		std::vector<NiMatrix43> baseRot, wroteRot;   // per joint but the tip: the animation's, and ours
		std::vector<NiPoint3> basePos, wrotePos;     // per joint after the root: its offset, the same way
		std::vector<float> baseScale, wroteScale;    // per node: its local scale, the same way (the shape)
		bool wrote = false;
		bool toldKeyed = false;
		ULONGLONG seenAt = 0;
		ULONGLONG freeSince = 0, whyAt = 0;          // in a scene with no opening taken: since when; last "why not"
	};
	std::unordered_map<UInt32, Held> held;
	// Someone the scan no longer lists this long (out of OCBPC's reach, or unloaded) gets the animation's
	// pose back, found by form, and is let go. Not at once: a cell change skips one frame's scan.
	const ULONGLONG kUnseenMs = 500;

	LARGE_INTEGER lastTick{};

	// milliseconds from the performance counter (GetTickCount64 is past this project's Windows target)
	ULONGLONG NowMs()
	{
		LARGE_INTEGER c, f;
		QueryPerformanceCounter(&c);
		QueryPerformanceFrequency(&f);
		return (ULONGLONG)(c.QuadPart / (f.QuadPart / 1000));
	}

	void Note(const std::string& key, const char* fmt, ...)
	{
		if (AnatomyLogSeen(key))
			return;
		char line[512];
		va_list args;
		va_start(args, fmt);
		_vsnprintf_s(line, sizeof(line), _TRUNCATE, fmt, args);
		va_end(args);
		AnatomyLogLine(key, line);
	}

	std::vector<std::string> Split(const std::string& text, char sep)
	{
		std::vector<std::string> out;
		std::stringstream in(text);
		std::string part;
		while (std::getline(in, part, sep)) {
			part.erase(0, part.find_first_not_of(" \t"));
			part.erase(part.find_last_not_of(" \t") + 1);
			if (!part.empty())
				out.push_back(part);
		}
		return out;
	}

	bool ParsePoint(const std::string& text, NiPoint3& out)
	{
		auto parts = Split(text, ',');
		if (parts.size() != 3)
			return false;
		out = NiPoint3(strtof(parts[0].c_str(), nullptr), strtof(parts[1].c_str(), nullptr), strtof(parts[2].c_str(), nullptr));
		return true;
	}

	bool ReadPoint(INIReader& reader, const char* key, NiPoint3& out)
	{
		return ParsePoint(reader.Get("Aim", key, ""), out);
	}

	// x,y,z;x,y,z;... (a malformed point ends the list there)
	std::vector<NiPoint3> ReadPath(INIReader& reader, const char* key)
	{
		std::vector<NiPoint3> out;
		for (auto& p : Split(reader.Get("Aim", key, ""), ';')) {
			NiPoint3 q;
			if (!ParsePoint(p, q))
				break;
			out.push_back(q);
		}
		return out;
	}

	float Radians(INIReader& reader, const char* key, float fallbackRadians)
	{
		return (float)reader.GetReal("Aim", key, fallbackRadians * 57.29578) / 57.29578f;
	}

	// The engine stores a rotation transposed: a local vector reaches the parent as stored^T * v (the
	// fork's Thing.cpp). AimSolve's matrices are the plain ones.
	AimSolve::M3 Actual(const NiMatrix43& stored)
	{
		AimSolve::M3 a;
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++)
				a.m[i][j] = stored.data[j][i];
		return a;
	}

	NiMatrix43 Stored(const AimSolve::M3& a)
	{
		NiMatrix43 s{};
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++)
				s.data[i][j] = a.m[j][i];
			s.data[i][3] = 0.0f;
		}
		return s;
	}

	AimSolve::M3 Mul(const AimSolve::M3& a, const AimSolve::M3& b)
	{
		AimSolve::M3 r;
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++)
				r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
		return r;
	}

	V3 ToV3(const NiPoint3& p) { return { p.x, p.y, p.z }; }

	bool SameRot(const NiMatrix43& a, const NiMatrix43& b)
	{
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++)
				if (a.data[i][j] != b.data[i][j])
					return false;
		return true;
	}

	bool SamePos(const NiPoint3& a, const NiPoint3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

	// The world transform of a node from its parent's and its own local one, as the engine computes it,
	// then the same down its children: the colliders built right after, and the skin, see the new pose.
	void UpdateWorldFrom(NiAVObject* node, const NiTransform& parent, int depth = 0)
	{
		if (!node || depth > 32)
			return;
		NiTransform& w = G::World(node);
		const NiTransform& l = G::Local(node);
		w.rot = l.rot * parent.rot;
		w.pos = parent.pos + parent.rot.Transpose() * (l.pos * parent.scale);
		w.scale = parent.scale * l.scale;
		if (NiNode* n = G::AsNode(node))
			for (UInt16 i = 0; i < G::ChildCount(n); i++)
				UpdateWorldFrom(G::Child(n, i), w, depth + 1);
	}

	bool InScene(UInt32 formID, ULONGLONG now)
	{
		std::lock_guard<std::mutex> l(busyLock);
		return busyAt && now - busyAt < kBusyStaleMs && busy.count(formID) > 0;
	}

	NiAVObject* Find(NiAVObject* under, const std::string& name)
	{
		BSFixedString n(name.c_str());
		return under ? under->GetObjectByName(n) : nullptr;
	}

	// a body node of an actor (head, neck, fingers, pelvis), the skeleton's own (G::SkeletonNode: worn files carry copies)
	NiAVObject* FindBody(Actor* a, const std::string& name)
	{
		BSFixedString n(name.c_str());
		return G::SkeletonNode(G::Root(a), n);
	}

	// A node's local point in the world.
	V3 WorldPoint(const NiTransform& t, const NiPoint3& local)
	{
		return ToV3(t.pos + t.rot.Transpose() * (local * t.scale));
	}

	std::vector<V3> WorldPath(const NiTransform& t, const std::vector<NiPoint3>& local)
	{
		std::vector<V3> out;
		for (auto& p : local)
			out.push_back(WorldPoint(t, p));
		return out;
	}

	// Our openings on a woman with our bones: entrance, inward axis and path from her Pelvis_skin.
	void AddAnatomyTargets(Actor* a, bool inScene, std::vector<AimSolve::Target>& out)
	{
		const bool male = actorUtils::IsActorMale(a);
		BSFixedString pelvisName(kPelvis);
		NiAVObject* pelvis = G::SkeletonNode(G::Root(a), pelvisName);
		if (!pelvis)
			return;
		// a Servitron in our rigged rubber abdomen: its own openings. By race: [Bones] creates every node of ours on any
		// woman whose skin names one, so servitronBone exists on our women too; on a Servitron it says ours is worn
		const bool servitron = !male && (vaginaSrv || anusSrv) && actorUtils::IsServitron(a) && Find(pelvis, servitronBone);
		if (!servitron && (male ? !anusMale : (!vagina && !anus)))
			return;
		// one of ours: her vulva bone, or on a man (A-69) his anus bones (our men's body names them)
		if (!servitron && !Find(pelvis, male ? "AnatAnus_F" : anatomyBone.c_str()))
			return;                                   // not one of ours: no opening to aim at
		const NiTransform& t = G::World(pelvis);
		NiMatrix43 toWorld = t.rot.Transpose();
		auto add = [&](int kind, const NiPoint3& at, const NiPoint3& in, const std::vector<NiPoint3>& path,
				const NiPoint3& shift = NiPoint3(0.0f, 0.0f, 0.0f)) {
			AimSolve::Target g;
			g.owner = a->formID;
			g.kind = kind;
			g.point = WorldPoint(t, at + shift);
			g.in = AimSolve::Normalized(ToV3(toWorld * in));
			std::vector<NiPoint3> moved(path);
			for (auto& q : moved)
				q = q + shift;
			g.path = WorldPath(t, moved);
			g.inScene = inScene;
			out.push_back(g);
		};
		// 11-23: a body binding our bones elsewhere (Ilham's own genitals, ~2 units lower) carries its openings there: the
		// vagina by her vulva bone's shift, the anus by its ring's mean shift (the axes stay)
		NiPoint3 vulvaShift(0.0f, 0.0f, 0.0f), anusShift(0.0f, 0.0f, 0.0f);
		if (!servitron && AnatomyBoundRests(a->formID)) {
			auto shiftOf = [&](std::initializer_list<const char*> names) {
				NiPoint3 sum(0.0f, 0.0f, 0.0f);
				int k = 0;
				for (const char* n : names) {
					NiPoint3 bound, table;
					if (AnatomyBoneRest(n, male, bound, a->formID) && AnatomyBoneRest(n, male, table)) {
						sum = sum + (bound - table);
						k++;
					}
				}
				return k ? sum * (1.0f / k) : sum;
			};
			vulvaShift = shiftOf({ "AnatVulva" });
			anusShift = shiftOf({ "AnatAnus_F", "AnatAnus_B", "AnatAnus_L", "AnatAnus_R" });
			Note("aim|bound|" + std::to_string(a->formID) + "|" + std::to_string((int)(vulvaShift.x * 10)) + "|" +
				std::to_string((int)(anusShift.x * 10)),
				"[aim] %08X: her body binds our bones elsewhere: vagina moved (%+.2f, %+.2f, %+.2f), anus (%+.2f, %+.2f, %+.2f) "
				"in Pelvis_skin\n", a->formID, vulvaShift.x, vulvaShift.y, vulvaShift.z, anusShift.x, anusShift.y, anusShift.z);
		}
		if (male) {
			add(AimSolve::kAnus, anusAtM, anusInM, anusPathM, anusShift);   // a man: his anus only
			return;
		}
		if (servitron) {
			if (vaginaSrv)
				add(AimSolve::kVagina, vaginaAtS, vaginaInS, vaginaPathS);
			if (anusSrv)
				add(AimSolve::kAnus, anusAtS, anusInS, anusPathS);
			return;
		}
		if (vagina)
			add(AimSolve::kVagina, vaginaAt, vaginaIn, vaginaPath, vulvaShift);
		if (anus)
			add(AimSolve::kAnus, anusAt, anusIn, anusPath, anusShift);
	}

	void AddMouthTarget(Actor* a, bool inScene, std::vector<AimSolve::Target>& out)
	{
		NiPoint3 m, outward, up;
		if (!mouths || !MouthOpening(a, m, outward, &up))
			return;
		V3 down = AimSolve::Scale(ToV3(up), -mouthDrop);
		AimSolve::Target g;
		g.owner = a->formID;
		g.kind = AimSolve::kMouth;
		V3 lips = AimSolve::Add(ToV3(m), down);
		g.in = AimSolve::Normalized(ToV3(outward * -1.0f));
		g.point = AimSolve::Add(lips, AimSolve::Scale(g.in, -mouthLead));   // in front of her lips, on her axis
		if (mouthLead > 0.0f)
			g.path.push_back(lips);                     // then through them along it
		bool male = actorUtils::IsActorMale(a);
		if (NiAVObject* head = FindBody(a, "HEAD")) {
			for (auto& q : WorldPath(G::World(head), male ? throatM : throatF))
				g.path.push_back(AimSolve::Add(q, down));   // in the mouth, lowered with the entrance
			if (NiAVObject* neck = FindBody(a, "Neck"))
				for (auto& q : WorldPath(G::World(neck), male ? throatNeckM : throatNeckF))
					g.path.push_back(q);                    // down the neck: where the neck is, not the head
		}
		g.inScene = inScene;
		out.push_back(g);
	}

	// A hand as an opening: the grip is the centre its curled fingers wrap around (AimSolve::GripCentre),
	// along the line of its knuckles, index to little finger. Entered either way (AimSolve).
	const float kGripMaxRadius = 4.0f;               // a finger around a shaft (1.55) curls far tighter
	void AddGripTargets(Actor* a, bool inScene, std::vector<AimSolve::Target>& out)
	{
		for (auto& side : gripSides) {
			V3 joints[4][3];
			int found = 0;
			for (int f = 2; f <= 5; f++) {
				for (int j = 1; j <= 3; j++) {
					NiAVObject* n = FindBody(a, side + "_Finger" + std::to_string(f * 10 + j));
					if (!n)
						continue;
					joints[f - 2][j - 1] = ToV3(G::World(n).pos);
					found++;
				}
			}
			V3 centre;
			if (found != 12 || !AimSolve::GripCentre(joints, kGripMaxRadius, centre))
				continue;                                 // an open hand is not a grip
			AimSolve::Target g;
			g.owner = a->formID;
			g.kind = AimSolve::kHand;
			g.point = centre;
			g.in = AimSolve::Normalized(AimSolve::Sub(joints[3][0], joints[0][0]));
			g.inScene = inScene;
			out.push_back(g);
		}
	}

	// A woman whose skeleton carries the penis chain (a unified skeleton: kaide via Watcher, 2026-10-11, Connie Abernathy
	// "shaft onto" her partner's anus in an NPC x NPC scene) has no penis unless something she wears is weighted to the
	// chain (a futa body, a strap-on rigged to it). Asked once per 3D, and again every few hundred asks, since she
	// undresses under the same root
	bool WearsChain(Actor* a)
	{
		struct Seen { void* root; bool wears; int asks; };
		static std::unordered_map<std::uint32_t, Seen> seen;
		NiAVObject* root = G::Root(a);
		if (!root)
			return false;
		auto it = seen.find(a->formID);
		if (it != seen.end() && it->second.root == root && ++it->second.asks < 600)
			return it->second.wears;
		const bool wears = SkinUsesBone(a, chainNames);
		if (it == seen.end() || it->second.wears != wears)
			Note("aim|woman|" + std::to_string(a->formID) + (wears ? "|1" : "|0"), wears ?
				"[aim] %08X: a woman wearing a mesh on the penis chain: aimed\n" :
				"[aim] %08X: a woman whose skeleton carries the penis chain, nothing worn on it: not aimed\n", a->formID);
		seen[a->formID] = Seen{ root, wears, 0 };
		if (seen.size() > 4096)
			seen.clear();
		return wears;
	}

	// The chain's nodes under an actor's skeleton, root first; false unless every one is there.
	bool FindChain(Actor* a, std::vector<NiAVObject*>& nodes)
	{
		nodes.clear();
		if (!a || !G::Root(a) || !G::Root(a) || chainNames.size() < 2)
			return false;
		// 11-23: the chain under her Pelvis first ([BonesChain] makes a woman's under Pelvis_skin; a worn penis nif carries
		// its own NESTED copy, which a search from the root can meet first - stranded, it bends nothing she shows)
		NiAVObject* pelvisFirst = FindBody(a, "Pelvis");
		NiAVObject* root = pelvisFirst ? Find(pelvisFirst, chainNames.front()) : nullptr;
		if (!root || !Find(root, chainNames[1]))
			root = Find(G::Root(a), chainNames.front());
		// the skeleton's own chain, not a worn file's copy of its first bone: fo4-anatomy's male Servitron abdomen
		// (2026-10-08) carries Penis_00..05 as flat nodes, the first found, with nothing below them - the chain was "not
		// there" and never aimed (the owner's photo: the penis went straight through her ring). The skeleton hangs it
		// under Pelvis
		if (root && !Find(root, chainNames[1]))
			if (NiAVObject* pelvisBone = FindBody(a, "Pelvis"))
				root = Find(pelvisBone, chainNames.front());
		if (!root || !G::Parent(root))
			return false;
		nodes.push_back(root);
		for (size_t k = 1; k < chainNames.size(); k++) {
			NiAVObject* node = Find(root, chainNames[k]);   // below the root: a sibling chain is not ours
			if (!node)
				return false;
			nodes.push_back(node);
		}
		return true;
	}

	// The pose is walked root -> nodes[1] -> nodes[2] ...: true if each hangs BELOW the previous. A skeleton may
	// put nodes between them (an erection mod's, another skeleton's _OFFSET nodes: asu, 2026-09-30, every man said
	// "do not hang one from the next"); their transforms are folded into the link (Gap) and the chain is aimed.
	bool Linear(const std::vector<NiAVObject*>& nodes)
	{
		for (size_t k = 1; k < nodes.size(); k++) {
			NiAVObject* x = G::Parent(nodes[k]);
			int hops = 0;
			while (x && x != nodes[k - 1] && hops++ < 16)
				x = G::Parent(x);
			if (x != nodes[k - 1])
				return false;
		}
		return true;
	}

	// The transform of the nodes strictly between `upper` and `lower` (lower's parent up to upper's child), as one:
	// a point in lower's parent frame reaches upper's frame as p + r * (s * v). Identity when lower hangs from upper.
	struct Gap
	{
		AimSolve::M3 r;
		NiPoint3 p{ 0.0f, 0.0f, 0.0f };
		float s = 1.0f;
	};

	Gap GapBetween(NiAVObject* upper, NiAVObject* lower)
	{
		Gap g;
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++)
				g.r.m[i][j] = i == j ? 1.0f : 0.0f;
		int hops = 0;
		for (NiAVObject* x = G::Parent(lower); x && x != upper && hops++ < 16; x = G::Parent(x)) {
			const NiTransform& l = G::Local(x);
			AimSolve::M3 rx = Actual(l.rot);
			NiPoint3 q;                                   // rx * (scale * g.p)
			q.x = (rx.m[0][0] * g.p.x + rx.m[0][1] * g.p.y + rx.m[0][2] * g.p.z) * l.scale;
			q.y = (rx.m[1][0] * g.p.x + rx.m[1][1] * g.p.y + rx.m[1][2] * g.p.z) * l.scale;
			q.z = (rx.m[2][0] * g.p.x + rx.m[2][1] * g.p.y + rx.m[2][2] * g.p.z) * l.scale;
			g.p = l.pos + q;
			g.r = Mul(rx, g.r);
			g.s *= l.scale;
		}
		return g;
	}

	AimSolve::M3 Transposed(const AimSolve::M3& a)
	{
		AimSolve::M3 t;
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++)
				t.m[i][j] = a.m[j][i];
		return t;
	}

	void PutBack(Held& h, const std::vector<NiAVObject*>& nodes)
	{
		for (size_t i = 0; i + 1 < nodes.size() && i < h.baseRot.size(); i++)
			G::Local(nodes[i]).rot = h.baseRot[i];
		for (size_t k = 1; k < nodes.size() && k - 1 < h.basePos.size(); k++)
			G::Local(nodes[k]).pos = h.basePos[k - 1];
		for (size_t i = 0; i < nodes.size() && i < h.baseScale.size(); i++)
			G::Local(nodes[i]).scale = h.baseScale[i];
		UpdateWorldFrom(nodes[0], G::World(G::Parent(nodes[0])));
		h.wrote = false;
	}

	// MouthFluid(Actor akActor) -> Int: her mouth's fluid for faces (Fluid.h MouthState: 0 none, 1 full, 2 running out,
	// 3 swallowing)
	// Inside(Actor akHim) -> Int: the opening his shaft is in now, as a climax counts it (Strands::InsideOf: 0 vagina,
	// 1 anus, 2 mouth, -1 none); Anatomy:DebugScene waits for it before the climax
	std::int32_t Inside(std::monostate, Actor* actor)
	{
		return actor ? Strands::InsideOf(actor->formID) : -1;
	}

	std::int32_t MouthFluid(std::monostate, Actor* actor)
	{
		return actor ? Fluid::MouthState(actor->formID) : 0;
	}

	// Climax(Actor[] akActors): a stage tagged CLIMAX began (Anatomy:Arousal, AAF's animation events); fluid strands
	void Climax(std::monostate, std::vector<Actor*> actors)
	{
		std::vector<unsigned int> ids;
		for (Actor* a : actors)
			if (a)
				ids.push_back(a->formID);
		if (!ids.empty())
			Strands::Climax(ids);
	}

	// SetBusy(Actor[] akBusy): everyone in an AAF scene near the player, from Anatomy:Arousal's tick.
	void SetBusy(std::monostate, std::vector<Actor*> actors)
	{
		std::unordered_set<UInt32> next;
		for (Actor* a : actors) {
			if (a)
				next.insert(a->formID);
		}
		std::lock_guard<std::mutex> l(busyLock);
		busy.swap(next);
		busyAt = NowMs();
	}
}

namespace
{
	// basileus8742's report (2026-11-30, 1.2.37, [UAP] Leito - Doggy): with the PLAYER as the man the aimed shaft
	// snapped back to the animation's straight pose on random frames - all the time at ~157 fps, less at 60, never with
	// two NPCs - while the log held one lock, corrected every frame. The aim is laid on once a frame from the frame hook;
	// the player's animation runs on its own schedule (PlayerCharacter has its own UpdateAnimation, vtable slot 0x9F:
	// table rva 256C938 -> D61DD0 on AE 1.11.240, measured from the exe + the address library 11-30, where Actor's read
	// back the +25683B0 -> C67750 BoneOffsets measured) and on those frames keyed the chain AFTER us, before the draw.
	// So the player's last correction is laid on again right after his animation update, and the pose that update keyed
	// is kept as the animation's for the next frame pass (it would otherwise find our own write there and keep an old
	// base). NPCs keep the frame pass alone: none flickered, and their updates run off the main thread.
	struct Relay
	{
		bool on = false;
		UInt32 id = 0;
		NiAVObject* root = nullptr;                   // the 3D the snapshot belongs to
		std::vector<NiMatrix43> rot, baseRot;        // per joint but the tip: ours, and the animation's
		std::vector<NiPoint3> pos, basePos;          // per joint after the root
		std::vector<float> scale, baseScale;         // per node
		bool fresh = false;                          // base* holds a pose his update keyed after the last frame pass
		unsigned relaid = 0;                         // since the last frame pass took it
	};
	std::mutex relayLock;
	Relay relay;
	using AnimFn = void(RE::Actor*, float);
	std::atomic<AnimFn*> playerAnimate{ nullptr };
	bool relayHookTried = false;
	const UInt32 kPlayerId = 0x14;

	// the chain as his update left it -> the animation's pose where it differs from ours, then ours laid back on. No
	// C++ objects here: a fault while his 3D changes skips this update (A-51's rule)
	bool RelayOnto(NiAVObject* const* nodes, size_t n, Relay& r)
	{
		__try {
			bool keyed = false;
			for (size_t i = 0; i + 1 < n; i++) {
				const NiMatrix43& cur = G::Local(nodes[i]).rot;
				if (RotDev(cur, r.rot[i]) > kRotNear) {
					r.baseRot[i] = cur;
					keyed = true;
				}
			}
			for (size_t k = 1; k < n; k++) {
				const NiPoint3& cur = G::Local(nodes[k]).pos;
				if (PosDev(cur, r.pos[k - 1]) > kPosNear) {
					r.basePos[k - 1] = cur;
					keyed = true;
				}
			}
			for (size_t i = 0; i < n; i++) {
				const float cur = G::Local(nodes[i]).scale;
				if (std::fabs(cur - r.scale[i]) > kScaleNear) {
					r.baseScale[i] = cur;
					keyed = true;
				}
			}
			if (!keyed)
				return true;                          // his update did not touch the chain: ours is still there
			for (size_t i = 0; i + 1 < n; i++)
				G::Local(nodes[i]).rot = r.rot[i];
			for (size_t k = 1; k < n; k++)
				G::Local(nodes[k]).pos = r.pos[k - 1];
			for (size_t i = 0; i < n; i++)
				G::Local(nodes[i]).scale = r.scale[i];
			UpdateWorldFrom(nodes[0], G::World(G::Parent(nodes[0])));
			r.fresh = true;
			r.relaid++;
			return true;
		} __except (1) {
			return false;
		}
	}

	void PlayerAnimated(RE::Actor* a_this, float a_delta)
	{
		if (AnimFn* original = playerAnimate.load(std::memory_order_acquire))
			original(a_this, a_delta);
		if (!a_this)
			return;
		std::lock_guard<std::mutex> guard(relayLock);
		if (!relay.on || a_this->formID != relay.id || G::Root(a_this) != relay.root)
			return;
		std::vector<NiAVObject*> nodes;
		const size_t n = relay.scale.size();
		if (!FindChain(a_this, nodes) || nodes.size() != n || n < 2 || relay.rot.size() != n - 1 ||
			relay.pos.size() != n - 1 || relay.baseRot.size() != n - 1 || relay.basePos.size() != n - 1 ||
			relay.baseScale.size() != n)
			return;
		if (!RelayOnto(nodes.data(), n, relay))
			relay.on = false;                         // his 3D was changing: the next frame pass snapshots afresh
	}

	// on the first frame the player is in the scan: his class's animation slot, only where it was measured (or where
	// another plugin already chained it to live code); anywhere else the frame pass stays alone, as before
	void InstallRelay(Actor* player)
	{
		relayHookTried = true;
		// 1.2.39: every runtime, by Address Library id (Hook::CheckSlot); 1.2.38 knew only AE 1.11.240's addresses, so on
		// 1.10.163 the player's shaft still flickered (energetic_unicorn_73041, 12-08)
		const std::uintptr_t base = REL::Module::get().base();
		const std::uintptr_t table = *reinterpret_cast<std::uintptr_t*>(player);
		AnimFn** slot = reinterpret_cast<AnimFn**>(table + Hook::kUpdateAnimation * sizeof(void*));
		std::string why;
		const Hook::Slot check = Hook::CheckSlot(table, Hook::kUpdateAnimation, Hook::kPlayerTable, Hook::kPlayerAnimate, why);
		const bool chained = check == Hook::Slot::kChained;
		if (check == Hook::Slot::kNo) {
			Note("aim|relay|no", "[aim] the player's animation update is not hooked on Fallout 4 %s (%s): his correction is "
				"laid on once a frame only (it may flicker at high frame rates)\n", REL::Module::get().version().string().c_str(),
				why.c_str());
			return;
		}
		playerAnimate.store(*slot, std::memory_order_release);
		REL::Relocation<std::uintptr_t> vtbl{ table };
		vtbl.write_vfunc(Hook::kUpdateAnimation, &PlayerAnimated);
		Note("aim|relay|yes", "[aim] the player's correction is laid on again after his own animation update (table +%llX, "
			"slot 0x9F%s)\n", (unsigned long long)(table - base), chained ? ", chained after another plugin's hook" : "");
	}
}

void LoadAimConfig(INIReader& reader)
{
	enabled = reader.GetBoolean("Aim", "enabled", false);
	chainNames = Split(reader.Get("Aim", "chain", ""), '|');
	handNames = Split(reader.Get("Aim", "hands", "LArm_Finger31|RArm_Finger31"), '|');
	gripSides = Split(reader.Get("Aim", "grips", "LArm|RArm"), '|');
	params.requireScene = reader.GetBoolean("Aim", "requireScene", true);
	params.captureAngle = Radians(reader, "captureAngle", params.captureAngle);
	params.keepAngle = (std::max)(params.captureAngle, Radians(reader, "keepAngle", params.keepAngle));
	params.captureMiss = (float)reader.GetReal("Aim", "captureMiss", params.captureMiss);
	params.keepMiss = (std::max)(params.captureMiss, (float)reader.GetReal("Aim", "keepMiss", params.keepMiss));
	params.entryAngle = Radians(reader, "entryAngle", params.entryAngle);
	params.reach = (std::max)(0.1f, (float)reader.GetReal("Aim", "reach", params.reach));
	params.minReach = (float)reader.GetReal("Aim", "minReach", params.minReach);
	params.depth = (float)reader.GetReal("Aim", "depth", params.depth);
	params.minInside = (float)reader.GetReal("Aim", "minInside", params.minInside);
	params.maxStretch = (std::max)(1.0f, (float)reader.GetReal("Aim", "maxStretch", params.maxStretch));
	params.deep = reader.GetBoolean("Aim", "deep", params.deep);
	params.deepIn = (float)reader.GetReal("Aim", "deepIn", params.deepIn);
	params.deepRadius = (float)reader.GetReal("Aim", "deepRadius", params.deepRadius);
	params.deepMax = (float)reader.GetReal("Aim", "deepMax", params.deepMax);
	params.deepAngle = Radians(reader, "deepAngle", AimSolve::Params{}.deepAngle);
	params.deepKeepAngle = (std::max)(params.deepAngle, Radians(reader, "deepKeepAngle", AimSolve::Params{}.deepKeepAngle));
	params.rate = (std::max)(0.5f, (float)reader.GetReal("Aim", "rate", params.rate));
	params.handRadius = (float)reader.GetReal("Aim", "handRadius", params.handRadius);
	params.handHold = (std::max)(0.0f, (float)reader.GetReal("Aim", "handHold", params.handHold));
	vagina = ReadPoint(reader, "vagina", vaginaAt) && ReadPoint(reader, "vaginaIn", vaginaIn);
	anus = ReadPoint(reader, "anus", anusAt) && ReadPoint(reader, "anusIn", anusIn);
	vaginaPath = ReadPath(reader, "vaginaPath");
	anusPath = ReadPath(reader, "anusPath");
	anusMale = ReadPoint(reader, "anusM", anusAtM) && ReadPoint(reader, "anusInM", anusInM);
	anusPathM = ReadPath(reader, "anusPathM");
	vaginaSrv = ReadPoint(reader, "vaginaS", vaginaAtS) && ReadPoint(reader, "vaginaInS", vaginaInS);
	anusSrv = ReadPoint(reader, "anusS", anusAtS) && ReadPoint(reader, "anusInS", anusInS);
	vaginaPathS = ReadPath(reader, "vaginaPathS");
	anusPathS = ReadPath(reader, "anusPathS");
	servitronBone = reader.Get("Aim", "servitronBone", servitronBone);
	throatF = ReadPath(reader, "throatF");
	throatM = ReadPath(reader, "throatM");
	throatNeckF = ReadPath(reader, "throatNeckF");
	throatNeckM = ReadPath(reader, "throatNeckM");
	mouths = reader.GetBoolean("Aim", "mouths", true);
	mouthDrop = (float)reader.GetReal("Aim", "mouthDrop", mouthDrop);
	mouthLead = (std::max)(0.0f, (float)reader.GetReal("Aim", "mouthLead", mouthLead));
	probe = reader.GetBoolean("Aim", "probe", false);
	anatomyBone = reader.Get("Aim", "anatomyBone", anatomyBone);
	shaftScale = (float)reader.GetReal("Shape", "shaft", 1.0);
	headLo = (float)reader.GetReal("Shape", "headMin", 1.0);
	headHi = (std::max)(headLo, (float)reader.GetReal("Shape", "headMax", headLo));
	shapeOn = reader.GetBoolean("Shape", "enabled", false) && chainNames.size() >= 2 && shaftScale >= 0.5f &&
		shaftScale <= 1.5f && headLo >= 0.5f && headHi <= 2.0f;   // sane or nothing: a typo must not deform him
	Note("aim|shapecfg|" + std::to_string((int)shapeOn), shapeOn ? "[aim] shape on: shaft x%.2f, head x%.2f .. %.2f per man\n"
		: "[aim] shape off (shaft x%.2f, head x%.2f .. %.2f)\n", shaftScale, headLo, headHi);
	if (chainNames.size() < 2)
		enabled = false;                              // a root and at least a tip
	for (auto& n : chainNames) {
		for (auto& b : boneNames) {
			if (_stricmp(n.c_str(), b.c_str()) == 0)
				Note("aim|physics|" + n, "[aim] %s is also a physics bone ([Attach]): OCBPC writes it after the aim "
					"each frame, so the aim cannot show on it\n", n.c_str());
		}
	}
	char key[128];
	_snprintf_s(key, sizeof(key), _TRUNCATE, "aim|config|%d|%d|%d|%d|%d|%d|%d|%d", (int)enabled, (int)chainNames.size(),
		(int)vagina, (int)anus, (int)mouths, (int)vaginaPath.size(), (int)anusPath.size(), (int)throatF.size());
	Note(key, "[aim] %s: chain of %d (%s ... %s), vagina %d (path %d), anus %d (path %d), mouths %d (throat %d/%d), "
		"knuckles %d, grips %d, scene required %d; capture %.0f / keep %.0f degrees, miss %.1f / %.1f, entry %.0f, reach %.2f x, "
		"stretch up to %.2f; from inside her %s, up to %.0f / %.0f degrees off her canal\n", enabled ? "on" : "off", (int)chainNames.size(), chainNames.empty() ? "-" : chainNames.front().c_str(),
		chainNames.empty() ? "-" : chainNames.back().c_str(), (int)vagina, (int)vaginaPath.size(), (int)anus, (int)anusPath.size(),
		(int)mouths, (int)(throatF.size() + throatNeckF.size()), (int)(throatM.size() + throatNeckM.size()), (int)handNames.size(), (int)gripSides.size(), (int)params.requireScene,
		params.captureAngle * 57.29578f, params.keepAngle * 57.29578f, params.captureMiss, params.keepMiss,
		params.entryAngle * 57.29578f, params.reach, params.maxStretch, params.deep ? "on" : "off",
		params.deepAngle * 57.29578f, params.deepKeepAngle * 57.29578f);
}

void ResetAims()
{
	held.clear();
	depths.clear();
	partners.clear();
	orals.clear();
	oralPartners.clear();
	inMouth.clear();
	received.clear();
	depthKinds.clear();
	receivedKinds.clear();
	grips.clear();
	gripPartners.clear();
	openings.clear();
	shafts.clear();
	{
		std::lock_guard<std::mutex> r(relayLock);
		relay.on = false;
		relay.fresh = false;
		relay.relaid = 0;
	}
	std::lock_guard<std::mutex> l(busyLock);
	busy.clear();
	busyAt = 0;
}

void UpdateAims()
{
	depths.clear();
	partners.clear();
	orals.clear();
	oralPartners.clear();
	inMouth.clear();
	received.clear();
	depthKinds.clear();
	receivedKinds.clear();
	grips.clear();
	gripPartners.clear();
	openings.clear();
	shafts.clear();
	// Rapport's MCM (RFAK): switches aim or shape off, and retunes the shape; none heard, the ini's
	FaceAuthority::Knobs knobs;
	const bool knobsHeard = FaceAuthority::CurrentKnobs(knobs);
	const bool aimOn = enabled && (!knobsHeard || (knobs.enabled & FaceAuthority::kKnobAim));
	const bool shapeNow = shapeOn && (!knobsHeard || (knobs.enabled & FaceAuthority::kKnobShape));
	const float shaftNow = knobsHeard ? knobs.shaftScale : shaftScale;
	const float headLoNow = knobsHeard ? knobs.headMin : headLo, headHiNow = knobsHeard ? knobs.headMax : headHi;
	if (!aimOn && !shapeNow && held.empty())
		return;
	LARGE_INTEGER now, freq;
	QueryPerformanceCounter(&now);
	QueryPerformanceFrequency(&freq);
	float dt = lastTick.QuadPart ? (float)(now.QuadPart - lastTick.QuadPart) / (float)freq.QuadPart : 0.0f;
	lastTick = now;
	dt = (std::min)((std::max)(dt, 0.0f), 0.1f);
	ULONGLONG ms = NowMs();

	// who is in a scene: read once per actor this frame, so the openings and the chains agree
	std::unordered_map<UInt32, bool> sceneNow;
	auto inSceneNow = [&](UInt32 formID) {
		auto it = sceneNow.find(formID);
		if (it != sceneNow.end())
			return it->second;
		bool v = InScene(formID, ms);
		sceneNow[formID] = v;
		return v;
	};

	// every opening in reach (ours on the women, every mouth) and every hand
	std::vector<AimSolve::Target> targets;
	std::vector<AimSolve::Hand> hands;
	if (aimOn) {
		for (auto& e : actorEntries) {
			Actor* a = e.actor;
			if (!a || !G::Root(a) || !G::Root(a))
				continue;
			bool inScene = inSceneNow(a->formID);
			AddAnatomyTargets(a, inScene, targets);
			AddMouthTarget(a, inScene, targets);
			if (!inScene && params.requireScene)
				continue;                             // a hand out of a scene holds nobody's shaft here
			AddGripTargets(a, inScene, targets);
			for (auto& n : handNames)
				if (NiAVObject* h = FindBody(a, n))
					hands.push_back(AimSolve::Hand{ a->formID, ToV3(G::World(h).pos) });
		}
	}

	for (const AimSolve::Target& t : targets)       // A-67's contacts (Sound.cpp): licking, fingers, toys
		if (t.kind != AimSolve::kHand)
			openings.push_back(AimOpening{ t.owner, t.kind, NiPoint3(t.point.x, t.point.y, t.point.z),
				NiPoint3(t.in.x, t.in.y, t.in.z), t.inScene });

	// every chain: the animation's pose, the corrections on top, written back
	for (auto& e : actorEntries) {
		Actor* a = e.actor;
		std::vector<NiAVObject*> nodes;
		if (!FindChain(a, nodes))
			continue;
		// every Servitron's skeleton carries the penis chain, a woman's too: hers aimed a penis she does not have at her
		// partner's anus (the owner's test, 2026-10-09, BP70 Romantic Cowgirl). Only the male abdomen has one
		if (actorUtils::IsServitron(a) ? !actorUtils::ServitronIsMale(a) : !actorUtils::IsActorMale(a) && !WearsChain(a)) {
			auto it = held.find(a->formID);
			if (it != held.end()) {
				if (it->second.wrote)
					PutBack(it->second, nodes);
				held.erase(it);
			}
			continue;
		}
		if (!Linear(nodes)) {
			Note("aim|shape|" + std::to_string(a->formID), "[aim] %08X: %s ... %s do not hang one from the next - "
				"that chain is not aimed\n", a->formID, chainNames.front().c_str(), chainNames.back().c_str());
			held.erase(a->formID);
			continue;
		}
		auto found = held.find(a->formID);
		if (!aimOn && !shapeNow && found == held.end())
			continue;
		Held& h = held[a->formID];
		h.seenAt = ms;
		size_t n = nodes.size();

		// the animation's pose: what is there now, unless it is still what we wrote (then the animation did not
		// key it this frame, and ours must not be taken for the animation's). NEAR what we wrote counts as ours
		// (cad7753, 2026-11-06: UAP keys no penis bone, and with the aim or the shape alone the penis flapped
		// between bent and straight and between sizes in every animation, both off calm): taking a nudged copy
		// of our own output for the animation's pose stacks the shape and the turns on themselves every frame.
		h.baseRot.resize(n - 1);
		h.basePos.resize(n - 1);
		if (a->formID == kPlayerId) {
			if (!relayHookTried)
				InstallRelay(a);
			// his own update keyed the chain after the last pass and Relay laid ours back on: what it keyed is the
			// animation's pose (what the loops below find is our write, which they rightly do not take)
			std::lock_guard<std::mutex> guard(relayLock);
			if (relay.on && relay.fresh && relay.root == G::Root(a) && relay.baseRot.size() == n - 1 &&
				relay.basePos.size() == n - 1 && relay.baseScale.size() == n) {
				h.baseRot = relay.baseRot;
				h.basePos = relay.basePos;
				h.baseScale = relay.baseScale;
			}
			h.flap.relaid += relay.relaid;
			relay.relaid = 0;
			relay.fresh = false;
		}
		bool keyed = false;
		Flap& fl = h.flap;
		fl.frames++;
		for (size_t i = 0; i + 1 < n; i++) {
			const NiMatrix43& cur = G::Local(nodes[i]).rot;
			const bool mine = h.wrote && i < h.wroteRot.size();
			const float dev = mine ? RotDev(cur, h.wroteRot[i]) : 0.0f;
			if (mine && dev > 0.0f) {
				fl.rotMoved++;
				fl.rotDevMax = (std::max)(fl.rotDevMax, dev);
				if (dev <= kRotNear)
					fl.rotNear++;
			}
			if (!(mine && dev <= kRotNear)) {
				keyed = keyed || h.wrote;
				h.baseRot[i] = cur;
			}
		}
		for (size_t k = 1; k < n; k++) {
			const NiPoint3& cur = G::Local(nodes[k]).pos;
			const bool mine = h.wrote && k - 1 < h.wrotePos.size();
			const float dev = mine ? PosDev(cur, h.wrotePos[k - 1]) : 0.0f;
			if (mine && dev > 0.0f) {
				fl.posMoved++;
				fl.posDevMax = (std::max)(fl.posDevMax, dev);
				if (dev <= kPosNear)
					fl.posNear++;
			}
			if (!(mine && dev <= kPosNear))
				h.basePos[k - 1] = cur;
		}
		h.baseScale.resize(n, 1.0f);
		for (size_t i = 0; i < n; i++) {
			float cur = G::Local(nodes[i]).scale;
			const bool mine = h.wrote && i < h.wroteScale.size();
			const float dev = mine ? std::fabs(cur - h.wroteScale[i]) : 0.0f;
			if (mine && dev > 0.0f) {
				fl.scaleMoved++;
				fl.scaleDevMax = (std::max)(fl.scaleDevMax, dev);
				if (dev <= kScaleNear)
					fl.scaleNear++;
			}
			if (!(mine && dev <= kScaleNear))
				h.baseScale[i] = cur;
		}
		fl.baseScaleMin = (std::min)(fl.baseScaleMin, h.baseScale.back());
		fl.baseScaleMax = (std::max)(fl.baseScaleMax, h.baseScale.back());
		if (h.wrote && !h.toldKeyed) {
			Note("aim|keyed|" + std::to_string(a->formID) + (keyed ? "|1" : "|0"), keyed ?
				"[aim] %08X: the animation keys %s every frame - the correction is laid on its pose each frame\n" :
				"[aim] %08X: nothing keys %s between frames - the correction rides on the pose the animation last set\n",
				a->formID, chainNames.front().c_str());
			h.toldKeyed = true;
		}

		if (!aimOn && !shapeNow) {                    // switched off: put the animation's pose back, once
			if (h.wrote)
				PutBack(h, nodes);
			held.erase(a->formID);
			continue;
		}

		// the chain as the animation put it: locals, and offsets in world units
		const NiTransform& parent = G::World(G::Parent(nodes[0]));
		AimSolve::Chain c;
		c.owner = a->formID;
		c.inScene = inSceneNow(a->formID);
		c.parent = AimSolve::FromMatrix(Actual(parent.rot));
		c.root = WorldPoint(parent, G::Local(nodes[0]).pos);
		c.locals.resize(n);
		c.offsets.assign(n, V3{});
		// nodes a skeleton puts between the chain's own (identity for a clean chain such as ZeX's)
		std::vector<Gap> gaps(n);
		for (size_t i = 1; i < n; i++)
			gaps[i] = GapBetween(nodes[i - 1], nodes[i]);
		// the animation's scales, not the shape's: the shape keeps every joint where the animation put it
		float scale = parent.scale * h.baseScale[0];
		for (size_t i = 0; i < n; i++) {
			const NiMatrix43& rot = i + 1 < n ? h.baseRot[i] : G::Local(nodes[i]).rot;
			c.locals[i] = AimSolve::FromMatrix(i > 0 ? Mul(gaps[i].r, Actual(rot)) : Actual(rot));
			if (i > 0) {
				const NiPoint3& bp = h.basePos[i - 1];      // node i in the gap's frame -> in node i-1's frame
				const AimSolve::M3& gr = gaps[i].r;
				NiPoint3 eff;
				eff.x = gaps[i].p.x + gaps[i].s * (gr.m[0][0] * bp.x + gr.m[0][1] * bp.y + gr.m[0][2] * bp.z);
				eff.y = gaps[i].p.y + gaps[i].s * (gr.m[1][0] * bp.x + gr.m[1][1] * bp.y + gr.m[1][2] * bp.z);
				eff.z = gaps[i].p.z + gaps[i].s * (gr.m[2][0] * bp.x + gr.m[2][1] * bp.y + gr.m[2][2] * bp.z);
				c.offsets[i] = AimSolve::Scale(ToV3(eff), scale);
				scale *= gaps[i].s * h.baseScale[i];
			}
		}

		// fo4-anatomy (2026-11-22, Ilham test2): a male Servitron's skeleton has no penis track in its animations ("nothing
		// keys Penis_00"), so his shaft never points where the scene means it: the aim judged a shaft lying at its bind
		// pose, took her anus only because his root sat near it, and let go ("the turn it needs is too wide"). In a scene,
		// his root is first turned toward his partner's nearest opening (her vagina preferred), as an animation would
		// have put it; the aim then locks and follows as on a man whose animation keys the chain
		// Ilham test3 (11-23): the turn went toward her vagina, yet the aim still caught her anus first (his root sits by
		// it) and the animation's hand "held" a shaft the animation never placed. So the robot's aim gets only the
		// opening the turn chose, and no hands
		std::vector<AimSolve::Target> seekOnly;
		bool seeking = false;
		// the turn in the root's parent frame. The rerun on 3b0ff562 (11-23) let go on "the turn it needs is too wide"
		// and "passes too far" (the man's limits): two faults. (1) This turn went only into the solver's view of the
		// chain: the bend was laid from the turned root but written onto the unturned one, so the drawn shaft missed by
		// the whole turn (117-146 degrees). It is now written with the bend, faded in and out with the lock. (2) Some
		// stages DO key a robot's chain ("turns 300" a second), and `!keyed` then dropped him back onto a man's aim with
		// a man's limits: a robot's keyed shaft lies on a man's bind, not his, so he seeks whether keyed or not
		AimSolve::Quat preTurn{};
		// rerun 2 on b5eb2eae (11-23): in a kneel-behind stage her vagina went out of his reach, he fell back onto a
		// man's aim, the stage's hand on his shaft suspended it, and nothing aimed him for the rest of the scene. A robot
		// in a scene now stays on the robot's aim: no opening in reach = no lock (and a line saying how far it was)
		bool robot = false;
		if (aimOn && c.inScene && h.wrote && n >= 2 && actorUtils::IsServitron(a)) {
			robot = true;
			std::vector<V3> joints;
			std::vector<AimSolve::Quat> world;
			AimSolve::Pose(c, c.locals, 1.0f, joints, world);
			const float length = AimSolve::ChainLength(c);
			const AimSolve::Target* best = nullptr;
			const AimSolve::Target* nearest = nullptr;
			float bestScore = 1e9f, nearestDist = 1e9f;
			for (const AimSolve::Target& t : targets) {
				if (t.owner == a->formID || !t.inScene || (t.kind != AimSolve::kVagina && t.kind != AimSolve::kAnus))
					continue;
				const float dist = AimSolve::Length(AimSolve::Sub(t.point, joints.front()));
				if (dist < nearestDist) {
					nearest = &t;
					nearestDist = dist;
				}
				// the aim run on b6af307a (11-23): as the scene laid them together the turn chose her anus, the next
				// frame her vagina, and the lock went with it. The opening held stays chosen while it is in reach
				const bool isHeld = h.state.locked && h.state.lockedOwner == t.owner && h.state.lockedKind == t.kind;
				const float score = dist * (t.kind == AimSolve::kVagina ? 1.0f : 1.5f) * (isHeld ? 0.4f : 1.0f);
				if (dist <= length * params.reach && score < bestScore) {
					best = &t;
					bestScore = score;
				}
			}
			if (best) {
				const V3 u = AimSolve::Normalized(AimSolve::Sub(joints.back(), joints.front()));
				const V3 goal = AimSolve::Add(best->point, AimSolve::Scale(best->in, params.depth));
				const V3 d = AimSolve::Normalized(AimSolve::Sub(goal, joints.front()));
				const AimSolve::Quat turn = AimSolve::FromTo(u, d);
				preTurn = AimSolve::Mul(AimSolve::Conj(c.parent), AimSolve::Mul(turn, c.parent));
				c.locals[0] = AimSolve::Mul(preTurn, c.locals[0]);
				seekOnly.push_back(*best);
				seeking = true;
				char key[96];
				_snprintf_s(key, sizeof(key), _TRUNCATE, "aim|srvseek|%08X|%08X|%d", a->formID, best->owner, best->kind);
				Note(key, "[aim] %08X: a robot's unkeyed shaft turned toward %08X's %s (%.0f degrees) before the aim\n",
					a->formID, best->owner, AimSolve::KindName(best->kind),
					std::acos((std::max)(-1.0f, (std::min)(1.0f, AimSolve::Dot(u, d)))) * 57.29578f);
			}
			else if (nearest) {   // the first 40 per robot, at most one a second
				static std::unordered_map<std::uint32_t, std::pair<std::uint64_t, int>> srvFar;
				auto& farLog = srvFar[a->formID];
				if (farLog.second < 40 && (!farLog.first || ms - farLog.first >= 1000)) {
					const V3 rel = AimSolve::Sub(joints.front(), nearest->point);
					const float along = AimSolve::Dot(rel, nearest->in);
					const float off = AimSolve::Length(AimSolve::Sub(rel, AimSolve::Scale(nearest->in, along)));
					char key[96];
					_snprintf_s(key, sizeof(key), _TRUNCATE, "aim|srvfar|%08X|%d", a->formID, farLog.second);
					Note(key, "[aim] %08X: robot far %d: no opening in reach; nearest %08X's %s, entrance %.1f = %.2f x the "
						"shaft %.1f (reach %.2f x); root %+.1f along its axis, %.1f off it\n", a->formID, farLog.second + 1,
						nearest->owner, AimSolve::KindName(nearest->kind), nearestDist,
						length > 0.0f ? nearestDist / length : 0.0f, length, params.reach, along, off);
					farLog.first = ms;
					farLog.second++;
				}
			}
		}

		if (probe && aimOn) {
			std::vector<V3> joints;
			std::vector<AimSolve::Quat> world;
			AimSolve::Pose(c, c.locals, 1.0f, joints, world);
			for (const AimSolve::Target& t : targets) {
				if (t.kind != AimSolve::kMouth || t.owner == a->formID || joints.empty())
					continue;
				V3 tip = joints.back();
				V3 rel = AimSolve::Sub(tip, t.point);
				float depth = AimSolve::Dot(rel, t.in) - mouthLead;     // past her lips (+) or short of them
				float aside = AimSolve::Length(AimSolve::Sub(rel, AimSolve::Scale(t.in, AimSolve::Dot(rel, t.in))));
				if (AimSolve::Length(rel) > 40.0f)
					continue;
				// every 2 s per pair, and whenever the verdict changes; no per-pair cap (the first probe's 120 went
				// on a kneeling blowjob and the owner's lying one never showed), 3000 lines in all
				AimSolve::Fit f = AimSolve::Judge(c, joints, t, params, h.state.locked && h.state.lockedOwner == t.owner &&
					h.state.lockedKind == AimSolve::kMouth);
				std::uint64_t pairKey = ((std::uint64_t)a->formID << 32) | t.owner;
				auto& seen = probed[pairKey];
				static const char* lastWhy = nullptr;
				static int total = 0;
				const char* why = f.ok ? "would lock" : f.why;
				bool changed = why != lastWhy;
				if (total >= 3000 || (!changed && seen.first && ms - seen.first < 2000))
					continue;
				lastWhy = why;
				seen.first = ms;
				int line = seen.second++;
				total++;
				float length = AimSolve::ChainLength(c);
				float entrance = AimSolve::Length(AimSolve::Sub(t.point, joints.front()));
				char key[64];
				_snprintf_s(key, sizeof(key), _TRUNCATE, "aim|probe|%08X|%08X|%d", a->formID, t.owner, line);
				Note(key, "[aim] probe %08X -> %08X's mouth: %s (miss %.1f, turn %.0f deg, entrance %.1f = %.2f x the shaft "
					"%.1f, reach %.2f); the tip %.1f %s her lips, %.1f off her mouth's axis; locked %d\n", a->formID, t.owner,
					why, f.miss, f.angle * 57.29578f, entrance, length > 0.0f ? entrance / length : 0.0f, length, params.reach,
					std::fabs(depth), depth >= 0.0f ? "past" : "short of", aside,
					(int)(h.state.locked && h.state.lockedOwner == t.owner));
			}
		}

		std::uint32_t wasOwner = h.state.lockedOwner;
		int wasKind = h.state.lockedKind;
		AimSolve::Result r;
		// Ilham Servitron rerun (11-23): the robot locked onto her vagina from inside her canal (a deep lock), and when a
		// stroke drew his root back out it let go twice ("the turn it needs is too wide", "the animation's shaft passes
		// too far from it"). Both judge where the animation meant the shaft to point, and on a robot no animation
		// does: the turn above is the only meaning there is. So his lock is judged on reach and entry side alone
		AimSolve::Params seekParams = params;
		if (robot) {
			seekParams.captureAngle = seekParams.keepAngle = 3.1416f;
			seekParams.captureMiss = seekParams.keepMiss = 1e6f;
			// the aim run on b6af307a (11-23): he held her vagina 16 s, then from her climax on took and let go 4 times
			// a second ("from the side or from inside"): the climax drives his root deeper or wider than a man's hilt
			// (6 units in, 4.5 off). A robot's root past her entrance is laid along her canal however deep it goes
			seekParams.deepMax = 20.0f;
			seekParams.deepRadius = 8.0f;
			seekParams.entryAngle = 1.57f;
		}
		if (aimOn)
			r = robot ? AimSolve::Update(h.state, c, seekOnly, std::vector<AimSolve::Hand>{}, seekParams, dt)
				: AimSolve::Update(h.state, c, targets, hands, params, dt);
		if (r.released) {
			char key[128];
			_snprintf_s(key, sizeof(key), _TRUNCATE, "aim|release|%08X|%08X|%d|%s", a->formID, wasOwner, wasKind, r.why);
			Note(key, "[aim] %08X: let go of %08X's %s: %s\n", a->formID, wasOwner, AimSolve::KindName(wasKind), r.why);
			// a robot's releases with where his root was (the first 40 per robot; the line above prints once per
			// reason, so the climax's flapping never showed how far off it was)
			static std::unordered_map<std::uint32_t, int> srvReleases;
			int& count = srvReleases[a->formID];
			if (robot && count < 40) {
				std::vector<V3> joints;
				std::vector<AimSolve::Quat> world;
				AimSolve::Pose(c, c.locals, 1.0f, joints, world);
				for (const AimSolve::Target& t : targets) {
					if (t.owner != wasOwner || t.kind != wasKind || joints.size() < 2)
						continue;
					const V3 rel = AimSolve::Sub(joints.front(), t.point);
					const float in = AimSolve::Dot(rel, t.in);
					const float off = AimSolve::Length(AimSolve::Sub(rel, AimSolve::Scale(t.in, in)));
					const V3 d = AimSolve::Normalized(AimSolve::Sub(AimSolve::Add(t.point, AimSolve::Scale(t.in,
						seekParams.depth)), joints.front()));
					const float entry = std::acos((std::max)(-1.0f, (std::min)(1.0f, AimSolve::Dot(d, t.in)))) * 57.29578f;
					const float length = AimSolve::ChainLength(c);
					_snprintf_s(key, sizeof(key), _TRUNCATE, "aim|srvrelease|%08X|%d", a->formID, count);
					Note(key, "[aim] %08X: robot release %d (%s): root %+.1f along her %s's axis, %.1f off it; entry %.0f deg; "
						"entrance %.1f = %.2f x the shaft %.1f\n", a->formID, count + 1, r.why, in, AimSolve::KindName(wasKind),
						off, entry, AimSolve::Length(rel), length > 0.0f ? AimSolve::Length(rel) / length : 0.0f, length);
					count++;
					break;
				}
			}
		}
		if (r.held) {
			Note("aim|held|" + std::to_string(a->formID), "[aim] %08X: a hand holds the shaft - it is not aimed while "
				"held\n", a->formID);
		}
		if (r.newLock) {
			char key[96];
			_snprintf_s(key, sizeof(key), _TRUNCATE, "aim|lock|%08X|%08X|%d", a->formID, r.targetOwner, r.targetKind);
			if (r.deep)
				Note(key, "[aim] %08X: shaft onto %08X's %s from inside her, %.1f degrees off her canal, root %.1f in and %.1f "
					"off its axis, stretch %.2f\n", a->formID, r.targetOwner, AimSolve::KindName(r.targetKind),
					r.angle * 57.29578f, r.rootIn, r.rootOff, r.stretch);
			else
				Note(key, "[aim] %08X: shaft onto %08X's %s, %.1f degrees and %.1f off, stretch %.2f\n", a->formID,
					r.targetOwner, AimSolve::KindName(r.targetKind), r.angle * 57.29578f, r.miss, r.stretch);
		}
		{
			// every 2 s in a scene, 30 lines per man: how often the chain was not as we left it, by how much, and how
			// often the aim took and let go (a flapping penis shows hundreds of either per window); fl is h.flap
			fl.locks += r.newLock ? 1u : 0u;
			fl.releases += r.released ? 1u : 0u;
			if (!fl.since)
				fl.since = ms;
			if (ms - fl.since >= 2000) {
				if (c.inScene && fl.lines < 30) {
					char key[64];
					_snprintf_s(key, sizeof(key), _TRUNCATE, "aim|flap|%08X|%d", a->formID, fl.lines++);
					Note(key, "[aim] %08X flap: %u frames; not as we left it: turns %u (%u near, worst %.5f), offsets %u "
						"(%u near, worst %.4f), scales %u (%u near, worst %.5f); tip scale taken %.4f .. %.4f; locks %u, "
						"releases %u; re-laid after his own animation %u\n", a->formID, fl.frames, fl.rotMoved, fl.rotNear,
						fl.rotDevMax, fl.posMoved, fl.posNear, fl.posDevMax, fl.scaleMoved, fl.scaleNear, fl.scaleDevMax,
						fl.baseScaleMin, fl.baseScaleMax, fl.locks, fl.releases, fl.relaid);
				}
				const int lines = fl.lines;
				fl = Flap{};
				fl.lines = lines;
				fl.since = ms;
			}
		}
		// In a scene with no opening taken for 3 s: why not, every 5 s, for the nearest vagina or anus (the owner,
		// 2026-10-09: BP70 Romantic Cowgirl kept the penis straight past both holes for two minutes, and the log only
		// says when a lock is LOST, never why none is taken). The numbers are Judge's: miss against captureMiss, the
		// turn against captureAngle, the entry against entryAngle, the entrance against the shaft's reach.
		if (aimOn && c.inScene && !h.state.locked && !r.held) {
			static int whyLines = 0;
			if (!h.freeSince)
				h.freeSince = ms;
			if (ms - h.freeSince >= 3000 && ms - h.whyAt >= 5000 && whyLines < 400) {
				h.whyAt = ms;
				std::vector<V3> joints;
				std::vector<AimSolve::Quat> world;
				AimSolve::Pose(c, c.locals, 1.0f, joints, world);
				const AimSolve::Target* nearT = nullptr;
				float nearD = 1e9f;
				for (const AimSolve::Target& t : targets) {
					if ((t.kind != AimSolve::kVagina && t.kind != AimSolve::kAnus) || t.owner == a->formID || !t.inScene ||
							joints.size() < 2)
						continue;
					const float d = AimSolve::Length(AimSolve::Sub(t.point, joints.front()));
					if (d < nearD) {
						nearD = d;
						nearT = &t;
					}
				}
				if (nearT) {
					const AimSolve::Fit f = AimSolve::Judge(c, joints, *nearT, params, false);
					const V3 base = joints.front();
					const V3 u = AimSolve::Normalized(AimSolve::Sub(joints.back(), base));
					const V3 q = AimSolve::Sub(nearT->point, base);
					const float miss = AimSolve::Length(AimSolve::Sub(q, AimSolve::Scale(u, AimSolve::Dot(q, u))));
					const V3 d = AimSolve::Normalized(AimSolve::Sub(AimSolve::Add(nearT->point, AimSolve::Scale(nearT->in,
						params.depth)), base));
					auto deg = [](float c) { return std::acos((std::max)(-1.0f, (std::min)(1.0f, c))) * 57.29578f; };
					char key[64];
					_snprintf_s(key, sizeof(key), _TRUNCATE, "aim|why|%08X|%d", a->formID, whyLines++);
					// where his root and tip are against her canal (10-17 sweep: the root sat 3-5 units from her entrance at
					// 70-150 degrees in most vaginal animations; hilted on another body's vulva, or through her?)
					const V3 rootRel = AimSolve::Sub(base, nearT->point), tipRel = AimSolve::Sub(joints.back(), nearT->point);
					const float rootIn = AimSolve::Dot(rootRel, nearT->in), tipIn = AimSolve::Dot(tipRel, nearT->in);
					const float rootOff = AimSolve::Length(AimSolve::Sub(rootRel, AimSolve::Scale(nearT->in, rootIn)));
					const float tipOff = AimSolve::Length(AimSolve::Sub(tipRel, AimSolve::Scale(nearT->in, tipIn)));
					Note(key, "[aim] %08X: no opening taken; nearest %08X's %s: %s (miss %.1f of %.1f, turn %.0f of %.0f deg, "
						"entry %.0f of %.0f deg, entrance %.1f, shaft %.1f x reach %.2f); along her canal root %+.1f (%.1f off), "
						"tip %+.1f (%.1f off), shaft vs canal %.0f deg\n", a->formID, nearT->owner,
						AimSolve::KindName(nearT->kind), f.ok ? "would lock now" : f.why, miss, params.captureMiss,
						deg(AimSolve::Dot(u, d)), params.captureAngle * 57.29578f, deg(AimSolve::Dot(d, nearT->in)),
						params.entryAngle * 57.29578f, nearD, AimSolve::ChainLength(c), params.reach, rootIn, rootOff, tipIn, tipOff,
						deg(AimSolve::Dot(u, nearT->in)));
				}
			}
		}
		else
			h.freeSince = 0;
		// The shape only in a scene (the owner's photo, 2026-10-03: any nude man's flaccid penis kinked). It scales
		// about the chain's bones, which lie on the erect line; a flaccid penis hangs off that line, so its skin was
		// pulled to the bones and its glans pushed out. In a scene the penis is erect along them, as A-31 measured.
		const bool shapeHere = shapeNow && c.inScene;
		if (r.active || shapeHere) {
			// the aim's turns (or the animation's own), its stretch, and the shape on top
			std::vector<float> scaleMul, offsetMul;
			if (shapeHere)
				AimSolve::ShapeFactors(n, shaftNow, AimSolve::HeadFor(a->formID, headLoNow, headHiNow), scaleMul, offsetMul);
			else
				AimSolve::ShapeFactors(n, 1.0f, 1.0f, scaleMul, offsetMul);
			float stretch = r.active ? r.stretch : 1.0f;
			h.wroteRot.resize(n - 1);
			h.wrotePos.resize(n - 1);
			h.wroteScale.resize(n);
			for (size_t i = 0; i + 1 < n; i++) {
				// the solver turns the link's effective local (gap x own); the node's own local takes that turn
				// seen through the gap: G^T D G (D itself for a clean chain)
				// the solver's turns only when it ran: with the aim off (enabled=0, or Rapport's switch) the shape still
				// runs in a scene and r.local is EMPTY - reading it crashed every scene (a player, 2026-10-06,
				// cbp.dll+89B06 AimSolve::ToMatrix on a null read)
				if (r.active && i < r.local.size()) {
					// a robot's root: the bend was laid from the turned root, so the turn goes under it (see preTurn)
					AimSolve::M3 d = AimSolve::ToMatrix(i == 0 && seeking ?
						AimSolve::Mul(r.local[0], AimSolve::Slerp(AimSolve::Quat{}, preTurn, h.state.weight)) : r.local[i]);
					if (i > 0)
						d = Mul(Transposed(gaps[i].r), Mul(d, gaps[i].r));
					G::Local(nodes[i]).rot = Stored(Mul(d, Actual(h.baseRot[i])));
				}
				else
					G::Local(nodes[i]).rot = h.baseRot[i];
				h.wroteRot[i] = G::Local(nodes[i]).rot;
			}
			for (size_t k = 1; k < n; k++) {
				G::Local(nodes[k]).pos = h.basePos[k - 1] * (stretch * offsetMul[k]);
				h.wrotePos[k - 1] = G::Local(nodes[k]).pos;
			}
			for (size_t i = 0; i < n; i++) {
				G::Local(nodes[i]).scale = h.baseScale[i] * scaleMul[i];
				h.wroteScale[i] = G::Local(nodes[i]).scale;
			}
			h.wrote = true;
			UpdateWorldFrom(nodes[0], parent);
			// the genital depth (A-33), from the tip as just written. It lives INSIDE the write: 5217f05 put
			// it between the write and its else, which then hung off this if - so PutBack undid the write the
			// same frame unless the shaft was locked in a vagina, anus or mouth: the shape showed only there,
			// every release snapped instead of fading, and a grip never bent the shaft (release review)
			if (r.locked && r.targetKind == AimSolve::kHand) {   // A-67: a handjob's stroke, the tip past the grip
				for (const AimSolve::Target& t : targets) {
					if (t.owner != r.targetOwner || t.kind != AimSolve::kHand)
						continue;
					V3 tip = ToV3(G::World(nodes.back()).pos);
					float d = std::fabs(AimSolve::Dot(AimSolve::Sub(tip, t.point), t.in));   // entered either way
					grips[a->formID] = (std::max)(grips[a->formID], d);
					gripPartners[a->formID] = t.owner;
					break;
				}
			}
			if (r.locked && r.targetKind != AimSolve::kHand) {
				for (const AimSolve::Target& t : targets) {
					if (t.owner != r.targetOwner || t.kind != r.targetKind)
						continue;
					V3 tip = ToV3(G::World(nodes.back()).pos);
					float d = AimSolve::Dot(AimSolve::Sub(tip, t.point), t.in);
					if (t.kind == AimSolve::kMouth)
						d -= mouthLead;                   // its entrance sits mouthLead in front of her lips
					d = (std::max)(0.0f, d);
					depths[a->formID] = (std::max)(depths[a->formID], d);
					partners[a->formID] = t.owner;
					depthKinds[a->formID] = t.kind;
					if (t.kind != AimSolve::kMouth) {     // a mouth's own depth is the contact mouth's (Mouth.cpp)
						depths[t.owner] = (std::max)(depths[t.owner], d);
						partners[t.owner] = a->formID;
						received[t.owner] = true;
						receivedKinds[t.owner] |= 1u << t.kind;
						depthKinds[t.owner] = t.kind;
						auto& sh = shafts[((std::uint64_t)t.owner << 8) | (unsigned)t.kind];   // the canal's wrap (Canal.h)
						sh.clear();
						for (NiAVObject* nd : nodes)
							sh.push_back(G::World(nd).pos);
					}
					else {                                // kept apart for the sounds: the deep face keeps Mouth.cpp's
						orals[t.owner] = (std::max)(orals[t.owner], d);
						oralPartners[t.owner] = a->formID;
						inMouth[a->formID] = true;
					}
					break;
				}
			}
		}
		else if (h.wrote) {
			PutBack(h, nodes);
		}
	}

	for (auto it = held.begin(); it != held.end();) {
		if (ms - it->second.seenAt <= kUnseenMs) {
			++it;
			continue;
		}
		if (it->second.wrote) {
			Actor* a = G::LookupActor(it->first);
			std::vector<NiAVObject*> nodes;
			if (FindChain(a, nodes) && Linear(nodes)) {
				PutBack(it->second, nodes);
				Note("aim|unseen|" + std::to_string(it->first), "[aim] %08X: out of the scan with a correction on - the "
					"animation's pose put back\n", it->first);
			}
		}
		it = held.erase(it);                           // unloaded: its next skeleton is a fresh one
	}

	// the player's correction as just written, for Relay to lay on again after his own animation update
	if (playerAnimate.load(std::memory_order_acquire)) {
		std::lock_guard<std::mutex> guard(relayLock);
		auto it = held.find(kPlayerId);
		Actor* p = it != held.end() && it->second.wrote ? G::LookupActor(kPlayerId) : nullptr;
		NiAVObject* root = p && !G::Deleted(p) ? G::Root(p) : nullptr;
		relay.on = root != nullptr;
		if (relay.on) {
			const Held& h = it->second;
			relay.id = kPlayerId;
			relay.root = root;
			relay.rot = h.wroteRot;
			relay.pos = h.wrotePos;
			relay.scale = h.wroteScale;
			relay.baseRot = h.baseRot;
			relay.basePos = h.basePos;
			relay.baseScale = h.baseScale;
			relay.fresh = false;
		}
	}
}

float AimDepth(unsigned int formID)
{
	auto it = depths.find(formID);
	return it != depths.end() ? it->second : 0.0f;
}

unsigned int AimPartner(unsigned int formID)
{
	auto it = partners.find(formID);
	return it != partners.end() ? it->second : 0u;
}

float AimOralDepth(unsigned int formID)
{
	auto it = orals.find(formID);
	return it != orals.end() ? it->second : 0.0f;
}

unsigned int AimOralPartner(unsigned int formID)
{
	auto it = oralPartners.find(formID);
	return it != oralPartners.end() ? it->second : 0u;
}

bool AimInMouth(unsigned int formID)
{
	return inMouth.count(formID) != 0;
}

bool AimReceived(unsigned int formID)
{
	return received.count(formID) != 0;
}

unsigned AimReceivedKinds(unsigned int formID)
{
	auto it = receivedKinds.find(formID);
	return it != receivedKinds.end() ? it->second : 0u;
}

int AimDepthKind(unsigned int formID)
{
	auto it = depthKinds.find(formID);
	return it != depthKinds.end() ? it->second : -1;
}

float AimGripDepth(unsigned int formID)
{
	auto it = grips.find(formID);
	return it != grips.end() ? it->second : 0.0f;
}

unsigned int AimGripPartner(unsigned int formID)
{
	auto it = gripPartners.find(formID);
	return it != gripPartners.end() ? it->second : 0u;
}

const std::vector<AimOpening>& AimOpenings()
{
	return openings;
}

bool AimShaft(unsigned int owner, int kind, std::vector<NiPoint3>& joints)
{
	auto it = shafts.find(((std::uint64_t)owner << 8) | (unsigned)kind);
	if (it == shafts.end())
		return false;
	joints = it->second;
	return true;
}

bool AimChain(Actor* a, std::vector<NiAVObject*>& nodes)
{
	return FindChain(a, nodes);
}

bool AimSeesScene(unsigned int formID)
{
	return InScene(formID, NowMs());
}

// fo4-anatomy (2026-11-22): ServitronMouth(Actor akActor, Float afSeconds): hold a Servitron head's mouth panel open
// (Ilham's laser, General-mods' script); 0 closes it now
static void ServitronMouth(std::monostate, Actor* actor, float seconds)
{
	HoldServitronMouth(actor, seconds);
}

bool RegisterAimFuncs(RE::BSScript::IVirtualMachine* vm)
{
	vm->BindNativeMethod("AnatomyAim"sv, "SetBusy"sv, SetBusy, true);   // true: NoWait, as the classic flag
	vm->BindNativeMethod("AnatomyAim"sv, "Climax"sv, Climax, true);
	vm->BindNativeMethod("AnatomyAim"sv, "MouthFluid"sv, MouthFluid, true);
	vm->BindNativeMethod("AnatomyAim"sv, "Inside"sv, Inside, true);
	vm->BindNativeMethod("AnatomyAim"sv, "ServitronMouth"sv, ServitronMouth, true);
	return true;
}

// The health check (Health.cpp): -1 no chain in [Aim]; 0 a bone of it is missing from the actor's skeleton; 1 its
// bones do not hang one below the next; 2 aimed; 3 aimed, with nodes between its bones folded into the links.
int AimChainState(Actor* a)
{
	if (chainNames.size() < 2)
		return -1;
	std::vector<NiAVObject*> nodes;
	if (!FindChain(a, nodes))
		return 0;
	if (!Linear(nodes))
		return 1;
	for (size_t k = 1; k < nodes.size(); k++)
		if (G::Parent(nodes[k]) != nodes[k - 1])
			return 3;
	return 2;
}

// why FindChain found no chain, step by step (Health: a man's "bones missing" said nothing about where the search
// stopped; 12-24 the player in Ivy, ZeX's skeleton.nif with Penis_00..05 winning)
std::string AimChainWhy(Actor* a)
{
	if (!a || !G::Root(a))
		return "no 3D";
	if (chainNames.size() < 2)
		return "no chain configured";
	NiAVObject* root3d = G::Root(a);
	NiAVObject* pelvis = FindBody(a, "Pelvis");
	NiAVObject* underPelvis = pelvis ? Find(pelvis, chainNames.front()) : nullptr;
	NiAVObject* underRoot = Find(root3d, chainNames.front());
	std::string why = std::string("3D '") + root3d->name.c_str() + "', Pelvis " + (pelvis ? "found" : "MISSING") + ", " +
	                  chainNames.front() + (underPelvis ? " under Pelvis" : underRoot ? " under the root only" : " MISSING");
	// a node's path up to the 3D, nearest parent first, with its child count (a worn or attached model's copy shows
	// its own nodes on the way up)
	auto path = [&](NiAVObject* o) {
		std::string p;
		for (int hops = 0; o && hops < 12; hops++, o = G::Parent(o)) {
			const NiNode* nd = o->IsNode();
			p += std::string(hops ? " < " : "") + o->name.c_str() + (nd ? "/" + std::to_string(nd->children.size()) : "");
		}
		return p;
	};
	NiAVObject* first = underPelvis ? underPelvis : underRoot;
	if (first) {
		why += " (" + path(first) + ")";
		for (size_t k = 1; k < chainNames.size(); k++)
			if (!Find(first, chainNames[k])) {
				NiAVObject* other = Find(root3d, chainNames[k]);
				why += ", " + chainNames[k] + " not below it" + (other ? " but at " + path(other) : std::string(", nor in the 3D"));
				break;
			}
	}
	return why;
}

bool AimOn()
{
	return enabled;
}

std::string AimChainText()
{
	return chainNames.size() < 2 ? std::string("-") : chainNames.front() + " ... " + chainNames.back();
}
