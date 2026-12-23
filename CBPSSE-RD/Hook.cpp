// fo4-anatomy: the hooks of the Runtime Database build. The classic build patched fixed 1.10.163 addresses; here every
// hook is a call site found the way Runtime Database validates it (REL::resolve_callsites: owner and target resolved
// by Address Library id, then the unique direct call to the target inside the owner's logical function), checked
// again the classic way (a direct E8 whose rel32 lands on the target), and only then patched. An id not proven for
// a runtime is 0 (Hook.h): the feature stays off there, with one line in cbp.log, never a guessed address.
//
// The per-frame hook: the classic build detoured the entry of 1.10.163's ProcessEventQueue_Internal (0x211CF80).
// That function has exactly one direct caller in 1.10.163 (the call at 0x20432C0, in 0x2042430; scanned 2026-09-26),
// so hooking that call is the same thing.
#include "PCH.h"
#include "Hook.h"
#include "CodeGuard.h"

#include <windows.h>

void UpdateActors();

namespace
{
	// 1.10.163 0x211CF80 is a 4-instruction reset (xor eax,eax; mov [rcx+0Ch],rax; mov [rcx+4],rax; ret) whose one
	// direct caller runs once per frame. Its bytes are unique in both executables (tools/rd/bytecallers.py), with one
	// caller each: AE 1.11.240 0x1B1E2F0, called once at 0x1A815BC in 0x1A80610. AE ids from f4rd-runtime.bin and the
	// AE Address Library agree; both records also know NG 1.10.984.
	constexpr Hook::IdPair kFrameOwner{ 239710, 2284754 };    // 0x2042430 / AE 0x1A80610: the only caller of the one below
	constexpr Hook::IdPair kFrameTarget{ 967097, 2287625 };   // 0x211CF80 / AE 0x1B1E2F0: the classic "ProcessEventQueue_Internal"

	// The reset's own 11 bytes (xor eax,eax; mov [rcx+0Ch],rax; mov [rcx+4],rax; ret), the same in 1.10.163 and 1.11.240:
	// checked before its entry is patched, and done again here, whole, before the physics.
	constexpr std::uint8_t kReset[11] = { 0x33, 0xC0, 0x48, 0x89, 0x41, 0x0C, 0x48, 0x89, 0x41, 0x04, 0xC3 };

	// fo4-anatomy (12-24, Fo4-mcp's CPU profile of Ivy Rev 46): with the game paused under a modal box the physics still
	// took 18.5% of the main thread, moving bones of a world that stands still. While one of the game's own PAUSING
	// menus is open, the frame pass is skipped. They are named, not read off a menu-mode counter: another mod's menu
	// (an overlay UI drawn all the time) must never freeze the physics in play. Opens and closes arrive as events
	// (MenuOpenCloseEvent), nothing is polled; Thing.cpp's longGap (> 250 ms) settles the bones on the first frame after.
	constexpr const char* kPausingMenus[] = { "PauseMenu", "PipboyMenu", "MessageBoxMenu", "Console", "LoadingMenu" };
	constexpr std::size_t kPausingCount = std::size(kPausingMenus);
	std::array<std::atomic<bool>, kPausingCount> pausingOpen{};

	[[nodiscard]] bool Paused()
	{
		for (const auto& open : pausingOpen)
			if (open.load(std::memory_order_relaxed))
				return true;
		return false;
	}

	class PausingMenuSink : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent& a_event,
			RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
		{
			const char* name = a_event.menuName.c_str();
			if (!name)
				return RE::BSEventNotifyControl::kContinue;
			for (std::size_t i = 0; i < kPausingCount; ++i) {
				if (_stricmp(name, kPausingMenus[i]) == 0) {
					const bool was = Paused();
					pausingOpen[i].store(a_event.opening, std::memory_order_relaxed);
					if (was != Paused())
						rdlog::info("frame: physics {} ({} {})", was ? "resumes" : "paused", name,
							a_event.opening ? "opened" : "closed");
					break;
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};
	PausingMenuSink pausingMenuSink;

	std::uint64_t Frame(void* a_this)
	{
		*reinterpret_cast<std::uint64_t*>(static_cast<char*>(a_this) + 0x0C) = 0;
		*reinterpret_cast<std::uint64_t*>(static_cast<char*>(a_this) + 0x04) = 0;
		CodeGuard::Check("frame");   // before any of our code a stray patch may sit in runs (CodeGuard.h)
		if (!Paused())
			UpdateActors();
		return 0;   // the reset's xor eax,eax
	}

	// ONCE: AllocTrampoline replaces the trampoline region on every call (CommonLibF4RD src/F4SE/API.cpp), which would
	// strand the stubs of the hooks written before. 1 KB holds this plugin's hooks many times over.
	void EnsureTrampoline()
	{
		static const bool allocated = [] {
			F4SE::AllocTrampoline(1 << 10);
			return true;
		}();
		(void)allocated;
	}

	[[nodiscard]] bool Known(const Hook::IdPair& a_id) { return Hook::OgFamily() ? a_id.og != 0 : a_id.ae != 0; }
	[[nodiscard]] REL::ID Id(const Hook::IdPair& a_id) { return REL::ID(a_id.og, a_id.ae); }

	// On 1.10.163 IDDatabase::resolve(ID) tries the AE id's runtime pattern FIRST and takes whatever it matches; the OG
	// address library offset comes only after (CommonLibF4RD src/REL/Relocation.cpp, IDDatabase::resolve). An OG-only
	// id (no AE id) skips the pattern and lands on the address library: the classic build's ground truth. A player's
	// OG 1.10.163 report (2026-10-02): "SoundPlay mute NOT hooked", while the GOG 1.10.163 exe holds exactly the two
	// measured calls at the address library's offsets (handler 0x16C210, calls at 0x16C2DB and 0x16C484).
	[[nodiscard]] REL::ID OgOnly(const Hook::IdPair& a_id) { return REL::ID(a_id.og, REL::ID::INVALID_ID); }

	[[nodiscard]] std::optional<std::uintptr_t> ResolveId(const REL::ID& a_id)
	{
		const auto result = REL::IDDatabase::get().resolve(a_id);
		if (!result) {
			return std::nullopt;
		}
		return REL::Module::get().base() + *result.rva;
	}

	// The OG offset only when the address library itself answered: without its file, resolve_impl asks the runtime
	// table by the OG number, which is not an id that table knows.
	[[nodiscard]] std::optional<std::uintptr_t> Library(const Hook::IdPair& a_id)
	{
		const auto result = REL::IDDatabase::get().resolve(OgOnly(a_id));
		if (!result || result.status != REL::IDResolveStatus::kResolvedLegacy) {
			return std::nullopt;
		}
		return REL::Module::get().base() + *result.rva;
	}

	// The direct calls to `target` inside `owner`, exactly `expected` of them, each a direct E8 whose rel32 lands on the
	// target; or nothing, with why in `why`.
	std::vector<std::uintptr_t> Scan(const REL::ID& a_owner, const REL::ID& a_target, std::size_t a_expected,
		std::string& a_why)
	{
		const auto sites = REL::resolve_callsites(a_owner, a_target);
		if (sites.rvas.size() != a_expected) {
			a_why = std::format("{} call site(s), {} measured ({})", sites.rvas.size(), a_expected,
				REL::id_resolve_status_text(sites.status));
			return {};
		}
		const auto target = ResolveId(a_target);
		std::vector<std::uintptr_t> out;
		for (const auto rva : sites.rvas) {
			const auto site = REL::Module::get().base() + rva;
			const auto* bytes = reinterpret_cast<const std::uint8_t*>(site);
			if (!target || bytes[0] != 0xE8 || site + 5 + *reinterpret_cast<const std::int32_t*>(bytes + 1) != *target) {
				a_why = std::format("the call at +{:X} is not a direct call to the target", rva);
				return {};
			}
			out.push_back(site);
		}
		return out;
	}

	// 1.10.163: the address library first, then the runtime pattern; elsewhere the runtime's own order.
	std::vector<std::uintptr_t> Find(const Hook::IdPair& a_owner, const Hook::IdPair& a_target, const char* a_what,
		std::size_t a_expected)
	{
		const auto version = REL::Module::get().version().string();
		if (!Known(a_owner) || !Known(a_target)) {
			rdlog::warn("{}: no proven id for Fallout 4 {} yet: off on this runtime", a_what, version);
			return {};
		}
		std::string libraryWhy;
		if (Hook::OgFamily() && (!Library(a_owner) || !Library(a_target))) {
			libraryWhy = "no address library offset";
		} else if (Hook::OgFamily()) {
			auto out = Scan(OgOnly(a_owner), OgOnly(a_target), a_expected, libraryWhy);
			if (!out.empty()) {
				return out;
			}
		}
		std::string why;
		auto out = Scan(Id(a_owner), Id(a_target), a_expected, why);
		if (out.empty()) {
			rdlog::warn("{}: {} on {}{}: off", a_what, why, version,
				libraryWhy.empty() ? std::string() : std::format(" (address library: {})", libraryWhy));
		} else if (!libraryWhy.empty()) {
			rdlog::info("{}: found by the runtime pattern on {} (address library: {})", a_what, version, libraryWhy);
		}
		return out;
	}
}

namespace Hook
{
	bool OgFamily() { return REL::Module::get().version() < REL::Version(1, 10, 980, 0); }

	std::optional<std::uintptr_t> Resolve(const IdPair& a_id)
	{
		if (!Known(a_id)) {
			return std::nullopt;
		}
		// the same order as Find, so a call site and the target it is checked against come from one source
		if (OgFamily()) {
			if (const auto library = Library(a_id)) {
				return library;
			}
		}
		return ResolveId(Id(a_id));
	}

	std::optional<std::uintptr_t> CallSite(const IdPair& a_owner, const IdPair& a_target, const char* a_what)
	{
		const auto sites = Find(a_owner, a_target, a_what, 1);
		if (sites.empty()) {
			return std::nullopt;
		}
		return sites.front();
	}

	std::vector<std::uintptr_t> CallSites(const IdPair& a_owner, const IdPair& a_target, const char* a_what,
		std::size_t a_expected)
	{
		return Find(a_owner, a_target, a_what, a_expected);
	}

	Slot CheckSlot(std::uintptr_t a_table, std::size_t a_slot, const IdPair& a_tableId, const IdPair& a_fnId,
		std::string& a_why)
	{
		const std::uintptr_t base = REL::Module::get().base();
		const auto table = Resolve(a_tableId);
		if (!table) {
			a_why = "the class table has no id on this runtime";
			return Slot::kNo;
		}
		if (*table != a_table) {
			a_why = std::format("the object's table +{:X} is not the class's +{:X}", a_table - base, *table - base);
			return Slot::kNo;
		}
		const std::uintptr_t now = *reinterpret_cast<const std::uintptr_t*>(a_table + a_slot * sizeof(void*));
		MEMORY_BASIC_INFORMATION info{};
		constexpr DWORD kExec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
		const bool live = VirtualQuery(reinterpret_cast<const void*>(now), &info, sizeof(info)) && info.State == MEM_COMMIT &&
			(info.Protect & kExec) && !(info.Protect & PAGE_GUARD);
		const auto text = REL::Module::get().segment(REL::Segment::text);
		const bool inGame = now >= text.address() && now < text.address() + text.size();
		if (const auto fn = Resolve(a_fnId)) {
			if (now == *fn)
				return Slot::kOwn;
			if (live && !inGame)
				return Slot::kChained;
			a_why = std::format("slot {:X} holds +{:X}, not the measured +{:X}", a_slot, now - base, *fn - base);
			return Slot::kNo;
		}
		if (!OgFamily()) {
			a_why = "the slot's function has no id on this runtime";
			return Slot::kNo;
		}
		if (live && inGame)
			return Slot::kOwn;
		if (live)
			return Slot::kChained;
		a_why = std::format("slot {:X} holds +{:X}, not executable code", a_slot, now - base);
		return Slot::kNo;
	}

	std::uintptr_t WriteCall(std::uintptr_t a_site, std::uintptr_t a_fn)
	{
		// ONCE: AllocTrampoline replaces the trampoline region on every call (CommonLibF4RD src/F4SE/API.cpp), which
		// would strand the stubs of the hooks written before. 1 KB holds this plugin's four call sites many times over.
		EnsureTrampoline();
		return F4SE::GetTrampoline().write_call<5>(a_site, a_fn);
	}

	// On the reset's ENTRY, as the classic build detoured it - not on its one call: F4SE hooks that call itself (its task
	// queue: measured in the running AE game 2026-09-26, the call at +1A815BC led into f4se_1_11_240.dll+0x16310, and our
	// call hook installed before it was silently replaced, so the physics never ran). F4SE's hook still ends in the
	// reset, so the entry is reached every frame whoever owns the call. The owner's call is still resolved first, to
	// prove the target is the reset this build was matched on.
	void WatchPausingMenus()
	{
		static bool watching = false;
		if (watching)
			return;
		if (auto* ui = RE::UI::GetSingleton()) {
			ui->RegisterSink<RE::MenuOpenCloseEvent>(&pausingMenuSink);
			watching = true;
			rdlog::info("frame: the physics pauses while the pause menu, Pip-Boy, a message box, the console or a loading "
			            "screen is open");
		}
	}

	bool InstallFrame()
	{
		const auto version = REL::Module::get().version().string();
		const auto target = Resolve(kFrameTarget);
		if (!target || !CallSite(kFrameOwner, kFrameTarget, "per-frame hook (the physics)")) {
			if (!target)
				rdlog::warn("per-frame hook: the reset does not resolve on {}: physics OFF", version);
			return false;
		}
		if (std::memcmp(reinterpret_cast<const void*>(*target), kReset, sizeof(kReset)) != 0) {
			rdlog::warn("per-frame hook: the reset's bytes are not the ones matched on {}: physics OFF", version);
			return false;
		}
		EnsureTrampoline();
		F4SE::GetTrampoline().write_branch<5>(*target, reinterpret_cast<std::uintptr_t>(&Frame));
		rdlog::info("per-frame hook: installed on the reset's entry at +{:X} on Fallout 4 {}", *target - REL::Module::get().base(),
			version);
		return true;
	}
}
