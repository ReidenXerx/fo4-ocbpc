#pragma once
// fo4-anatomy: the Runtime Database build's view of the game. The classic code reads the game through the F4SE 0.6.23
// SDK (actor->unkF0->rootNode, obj->m_localTransform, BSSkin::Instance::bones ...); here the same reads go through
// CommonLibF4RD, with every member that CommonLibF4RD does not define measured ONCE, in this file, so the layout guard
// (Layout.cpp) checks exactly these on the running executable and turns a feature off if one differs.
#include "NiMath.h"

// the F4SE SDK's integer names, used all through the classic code
using UInt8 = std::uint8_t;
using UInt16 = std::uint16_t;
using UInt32 = std::uint32_t;
using UInt64 = std::uint64_t;
using SInt8 = std::int8_t;
using SInt16 = std::int16_t;
using SInt32 = std::int32_t;
using SInt64 = std::int64_t;

using RE::Actor;
using RE::BSFixedString;
using RE::NiAVObject;
using RE::NiNode;
using RE::TESForm;
using RE::TESNPC;
using RE::TESObjectREFR;
using RE::TESRace;
using RE::BSGeometry;

// the F4SE SDK's transform types sit on CommonLib's node memory unchanged
static_assert(offsetof(RE::NiAVObject, parent) == 0x28);
static_assert(offsetof(RE::NiAVObject, local) == 0x30);
static_assert(offsetof(RE::NiAVObject, world) == 0x70);
static_assert(sizeof(RE::NiTransform) == sizeof(NiTransform));

namespace G
{
	// ---- nodes (CommonLibF4RD's NiAVObject / NiNode)
	inline NiTransform& Local(NiAVObject* a_obj) { return *reinterpret_cast<NiTransform*>(&a_obj->local); }
	inline NiTransform& World(NiAVObject* a_obj) { return *reinterpret_cast<NiTransform*>(&a_obj->world); }
	inline const NiTransform& World(const NiAVObject* a_obj) { return *reinterpret_cast<const NiTransform*>(&a_obj->world); }
	inline NiNode* Parent(NiAVObject* a_obj) { return a_obj->parent; }
	inline const char* Name(const NiAVObject* a_obj) { return a_obj->name.c_str(); }
	// BSGeometry is only declared in CommonLibF4RD: it is a NiAVObject at offset 0 (single inheritance)
	inline const char* Name(const RE::BSGeometry* a_geo) { return Name(reinterpret_cast<const NiAVObject*>(a_geo)); }
	inline NiNode* AsNode(NiAVObject* a_obj) { return a_obj ? a_obj->IsNode() : nullptr; }

	inline NiAVObject* Find(NiAVObject* a_under, const char* a_name)
	{
		if (!a_under) {
			return nullptr;
		}
		BSFixedString name(a_name);
		return a_under->GetObjectByName(name);
	}

	// a node's children, as the classic code walked them (m_children.m_data[i] for i < m_emptyRunStart)
	inline std::uint32_t ChildCount(const NiNode* a_node) { return a_node->children.size(); }
	inline NiAVObject* Child(NiNode* a_node, std::uint32_t a_i) { return a_node->children[a_i].get(); }

	// ---- references and actors
	// the classic actor->unkF0->rootNode: the loaded 3D (LOADED_REF_DATA::data3D, +0x08 of TESObjectREFR +0xF0)
	inline NiAVObject* Root(const TESObjectREFR* a_ref)
	{
		return a_ref && a_ref->loadedData ? a_ref->loadedData->data3D.get() : nullptr;
	}
	// a body bone as the skeleton holds it: searched under COM first. A worn file can carry flat copies of bone names
	// (a robot part's skin bones; fo4-anatomy's Servitron abdomens, 2026-10-08) that a root-wide search may meet first.
	// Those copies never move: physics on them moved nothing the skin used, and colliders on them sat still
	inline NiAVObject* SkeletonNode(NiAVObject* a_root, const BSFixedString& a_name)
	{
		if (!a_root)
			return nullptr;
		static const BSFixedString com("COM");
		if (NiAVObject* c = a_root->GetObjectByName(com))
			if (NiAVObject* n = c->GetObjectByName(a_name))
				return n;
		return a_root->GetObjectByName(a_name);
	}

	// fo4-anatomy (12-24, Fo4-mcp's Diamond City: 7.3 ms a frame at 30 actors, colliders 1.8 and skirt 1.4 of it): many
	// names under one node in ONE walk. A GetObjectByName per name walked the whole subtree once per name, for every
	// actor, every frame. The answer is the same: the first node of each name in GetObjectByName's own order (the node
	// itself, then each child's subtree in turn), names compared as the game compares them (the interned pool string,
	// one entry per name whatever its case)
	class NameSet
	{
	public:
		int Add(const char* a_name)   // its slot; a name added twice keeps its first slot
		{
			BSFixedString name(a_name ? a_name : "");
			const char* key = name.c_str();
			if (auto it = slots.find(key); it != slots.end())
				return it->second;
			const int slot = static_cast<int>(names.size());
			names.push_back(name);
			slots.emplace(key, slot);
			return slot;
		}
		std::size_t Size() const { return names.size(); }
		void Clear()
		{
			names.clear();
			slots.clear();
		}
		// a_out[slot]: the first node of that name under a_under (itself included); a slot already filled is kept, so a
		// second call on a wider node fills only what the first missed. Returns how many slots are filled
		std::size_t FindUnder(NiAVObject* a_under, std::vector<NiAVObject*>& a_out) const
		{
			if (a_out.size() != names.size())
				a_out.assign(names.size(), nullptr);
			std::size_t filled = 0;
			for (auto* n : a_out)
				filled += n != nullptr;
			if (a_under && filled < names.size())
				Walk(a_under, a_out, filled, 0);
			return filled;
		}

	private:
		void Walk(NiAVObject* a_obj, std::vector<NiAVObject*>& a_out, std::size_t& a_filled, int a_depth) const
		{
			if (auto it = slots.find(a_obj->name.c_str()); it != slots.end() && !a_out[it->second]) {
				a_out[it->second] = a_obj;
				if (++a_filled == names.size())
					return;
			}
			if (a_depth > 256)
				return;                                   // a looped tree is the game's fault; never ours to hang on
			NiNode* node = a_obj->IsNode();
			if (!node)
				return;
			const std::uint32_t count = node->children.size();
			for (std::uint32_t i = 0; i < count && a_filled < names.size(); i++)
				if (NiAVObject* child = node->children[i].get())
					Walk(child, a_out, a_filled, a_depth + 1);
		}
		std::vector<BSFixedString> names;
		std::unordered_map<const char*, int> slots;
	};

	// SkeletonNode for many names at once: under COM first, then the root for those COM lacks
	inline void SkeletonNodes(NiAVObject* a_root, const NameSet& a_names, std::vector<NiAVObject*>& a_out)
	{
		a_out.assign(a_names.Size(), nullptr);
		if (!a_root || !a_names.Size())
			return;
		static const BSFixedString com("COM");
		if (NiAVObject* c = a_root->GetObjectByName(com))
			if (a_names.FindUnder(c, a_out) == a_names.Size())
				return;
		a_names.FindUnder(a_root, a_out);
	}
	inline Actor* LookupActor(std::uint32_t a_formID)
	{
		auto* form = a_formID ? TESForm::GetFormByID(a_formID) : nullptr;
		return form ? form->As<Actor>() : nullptr;
	}
	inline std::string RefName(TESObjectREFR* a_ref)
	{
		auto* base = a_ref ? a_ref->GetObjectReference() : nullptr;
		return base ? std::string{ RE::TESFullName::GetFullName(*base) } : std::string{};
	}
	// the classic code kept the SDK's const char* (GetReferenceName): a buffer per thread, valid until the next call
	inline const char* RefNameC(TESObjectREFR* a_ref)
	{
		thread_local std::string buffer;
		buffer = RefName(a_ref);
		return buffer.c_str();
	}
	// Without case, as the classic build's BSFixedString == and the game's own lookups: a node name reads back in the case the
	// engine interned FIRST ("Skeleton.nif" in some games), and a case-sensitive miss on the skeleton root stopped every
	// bone's physics (two OG players, 2026-09-30: nothing moved at all)
	inline bool NameIs(const NiAVObject* a_obj, const char* a_name) { return a_obj && _stricmp(a_obj->name.c_str(), a_name) == 0; }
	// a diagnostic line in cbp.log, once per key (the Runtime Database build's first runs on a new runtime)
	template <class... Args>
	void Once(const std::string& a_key, spdlog::format_string_t<Args...> a_fmt, Args&&... a_args)
	{
		static std::mutex lock;
		static std::unordered_map<std::string, bool> said;
		{
			std::lock_guard<std::mutex> guard(lock);
			if (said[a_key])
				return;
			said[a_key] = true;
		}
		spdlog::info(a_fmt, std::forward<Args>(a_args)...);
	}
	inline bool Deleted(const TESForm* a_form) { return (a_form->formFlags & (1u << 5)) != 0; }   // kDeleted, TESForm +0x10

	// ---- what CommonLibF4RD does not define: measured on 1.10.163 (the classic F4SE SDK's headers), checked on the
	// running executable by the layout guard before any feature that reads them is switched on
	namespace Measured
	{
		constexpr std::size_t kGeometryShaderProperty = 0x138;   // BSGeometry::shaderProperty (NiPointer)
		constexpr std::size_t kGeometrySkinInstance = 0x140;     // BSGeometry::skinInstance (NiPointer<BSSkin::Instance>)
		constexpr std::size_t kSkinBones = 0x10;                 // BSSkin::Instance::bones (tArray<NiNode*>)
		constexpr std::size_t kSkinWorldTransforms = 0x28;       // BSSkin::Instance::worldTransforms (tArray<NiTransform*>)
		constexpr std::size_t kShaderLastRenderPass = 0x2C;      // BSShaderProperty::iLastRenderPassState
		constexpr std::size_t kShaderMaterial = 0x58;            // BSShaderProperty::shaderMaterial
	}

	// the F4SE SDK's tArray: entries, capacity, count
	template <class T>
	struct Array
	{
		T* entries;
		std::uint32_t capacity;
		std::uint32_t pad0C;
		std::uint32_t count;
		std::uint32_t pad14;
	};
	static_assert(sizeof(Array<void*>) == 0x18);

	struct SkinInstance;   // BSSkin::Instance, by the offsets above

	inline RE::BSGeometry* AsGeometry(NiAVObject* a_obj) { return a_obj ? a_obj->IsGeometry() : nullptr; }
	inline SkinInstance* Skin(RE::BSGeometry* a_geo)
	{
		return *reinterpret_cast<SkinInstance**>(reinterpret_cast<std::uintptr_t>(a_geo) + Measured::kGeometrySkinInstance);
	}
	inline Array<NiNode*>& SkinBones(SkinInstance* a_skin)
	{
		return *reinterpret_cast<Array<NiNode*>*>(reinterpret_cast<std::uintptr_t>(a_skin) + Measured::kSkinBones);
	}
	inline Array<NiTransform*>& SkinWorldTransforms(SkinInstance* a_skin)
	{
		return *reinterpret_cast<Array<NiTransform*>*>(reinterpret_cast<std::uintptr_t>(a_skin) + Measured::kSkinWorldTransforms);
	}
}
