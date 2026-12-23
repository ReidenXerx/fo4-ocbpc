#pragma once

#include <vector>
// fo4-anatomy: the Runtime Database build's hooks (Hook.cpp). Each installs only where its Address Library ids are
// proven for the running executable, and says in cbp.log what it did.

namespace Hook
{
	// (OG 1.10.163, AE 1.11.x) Address Library ids. OG from version-1-10-163-0.bin (tools/rd/addrlib.py); AE from the
	// matched function's AE address (tools/rd/xmatch.py) through version-1-11-240-0.bin; NG resolves through Runtime
	// Database's own record for the AE id. 0 = not proven for that family: whatever needs it stays off there.
	struct IdPair
	{
		std::uint64_t og;
		std::uint64_t ae;
	};

	[[nodiscard]] bool OgFamily();                                          // 1.10.163 (the classic build's game)
	[[nodiscard]] std::optional<std::uintptr_t> Resolve(const IdPair& a_id);   // an absolute address, or nothing
	// The one direct call to `target` inside `owner` (REL::resolve_callsites, then the E8/rel32 check), or nothing,
	// with a cbp.log line saying why, prefixed with `a_what`.
	[[nodiscard]] std::optional<std::uintptr_t> CallSite(const IdPair& a_owner, const IdPair& a_target, const char* a_what);
	// Every direct call to `target` inside `owner`, when there are exactly `a_expected` (the count measured on the
	// executables) and each passes the E8/rel32 check; else none, with a cbp.log line why.
	[[nodiscard]] std::vector<std::uintptr_t> CallSites(const IdPair& a_owner, const IdPair& a_target, const char* a_what,
		std::size_t a_expected);
	// Points a call at `a_fn` through F4SE's trampoline; returns the function it called before.
	std::uintptr_t WriteCall(std::uintptr_t a_site, std::uintptr_t a_fn);

	bool InstallFrame();   // UpdateActors once per frame (the classic ProcessEventQueue_Internal detour)
	void WatchPausingMenus();   // at kGameDataReady: the frame pass is skipped while a game-pausing menu is open

	// A live object's class table and one of its slots, checked before that slot is hooked: the table must be the one
	// `a_tableId` resolves to on this runtime, and the slot must hold the function `a_fnId` resolves to (kOwn), or live
	// executable code another plugin chained in front of it (kChained). Where the function has no id for the runtime
	// (1.10.163: the AE-era ids have no OG twin) a slot inside the game's own executable code counts as its own.
	// kNo, with why in `a_why`, anywhere else.
	enum class Slot
	{
		kNo,
		kOwn,
		kChained
	};
	[[nodiscard]] Slot CheckSlot(std::uintptr_t a_table, std::size_t a_slot, const IdPair& a_tableId, const IdPair& a_fnId,
		std::string& a_why);

	// Actor / PlayerCharacter: the class table and the UpdateAnimation (slot 0x9F) each runtime holds. Vtable ids are one
	// number in both Address Library families (1.10.163 2D3F3B8 / 2D438E8; 1.11.240 25683B0 / 256C938; 1.11.221
	// 25602C0 / 2564848; 1.10.984 2365540 / 2369AD8); the functions are AE-era ids only (240 C67750 / D61DD0, 221
	// C673C0, 984 BE1780 / CDBDA0), measured from the .bin files 2026-12-05.
	inline constexpr std::size_t kUpdateAnimation = 0x9F;
	inline constexpr IdPair kActorTable{ 1455516, 1455516 };
	inline constexpr IdPair kActorAnimate{ 0, 2229769 };
	inline constexpr IdPair kPlayerTable{ 1400465, 1400465 };
	inline constexpr IdPair kPlayerAnimate{ 0, 2233005 };
}

namespace Layout
{
	// The members CommonLibF4RD does not define (Game.h, G::Measured), checked on the running executable before the
	// bones and the collisions trust them: a body's skin instance, read once under SEH, must hold real nodes in its
	// bone slots and, in its transform slots, pointers to exactly those nodes' world transforms. Unchecked until the
	// first skinned body is seen; a mismatch or a fault turns the skin work off for the session (never half on).
	enum class State
	{
		kUnchecked,
		kGood,
		kBad
	};
	State Skin();
	void CheckSkin(RE::BSGeometry* a_geometry);
}
