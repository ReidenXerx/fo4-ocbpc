// fo4-ocbpc: written for fo4-anatomy by ReidenXerx, 2026-09-30: the health check (Health.h).
// Licensed under the GNU General Public License, version 3 (COPYING), with the additional
// permission for F4SE stated in README.md.
#include "Health.h"

#include "ActorEntry.h"
#include "ActorUtils.h"
#include "Aim.h"
#include "FrameCost.h"
#include "Sound.h"
#include "Bones.h"
#include "CodeGuard.h"
#include "Game.h"
#include "Hook.h"
#include "INIReader.h"
#include "SimObj.h"
#include "config.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include <windows.h>

namespace
{
	using Clock = std::chrono::steady_clock;
	constexpr auto kWait = std::chrono::seconds(10);   // after the load: the actors near the player have their 3D
	constexpr int kMinFrames = 120;                    // and the physics has run a while
	const char* kFemaleBody = "Data\\Meshes\\Actors\\Character\\CharacterAssets\\FemaleBody.nif";
	const char* kPlayerPreset = "Data\\F4SE\\Plugins\\ocbp.ini";
	const char* kStamp = "Data\\F4SE\\Plugins\\Anatomy\\build.ini";
	const char* kPlugins = "Data\\F4SE\\Plugins";
	const char* kFix = "Re-run AnatomyBuilder, then build \"Anatomy Body\" in BodySlide.";

	bool armed = false;
	Clock::time_point loadedAt;
	int frames = 0;
	bool shown = false;   // the message box: once per game session
	// a check that finds a problem runs again kWait later, and only that second pass shows the box, so the box and
	// Anatomy_Health.txt always come from the same pass (alasdairn via Watcher, 2026-10-14: a box named two women's
	// breast chains, the file written by a later load said "No problems found" and the breasts looked right)
	bool confirming = false;

	// every node of that name in an actor's 3D: worn files carry their own copies of the skeleton's bones
	void FindAll(NiAVObject* a_obj, const char* a_name, std::vector<NiAVObject*>& a_out, int a_depth = 0)
	{
		if (!a_obj || a_depth > 64 || a_out.size() >= 8)
			return;
		if (G::NameIs(a_obj, a_name))
			a_out.push_back(a_obj);
		if (NiNode* node = G::AsNode(a_obj))
			for (std::uint32_t i = 0; i < G::ChildCount(node); ++i)
				FindAll(G::Child(node, i), a_name, a_out, a_depth + 1);
	}

	// who a finding is about: her name, or for a player not named yet (a New Game in the vault, 11-07: the box read
	// "'s skeleton has none...") "Your character", else her form id
	std::string Who(Actor* a_actor)
	{
		std::string n = G::RefName(a_actor);
		if (!n.empty())
			return n;
		if (a_actor && a_actor->formID == 0x14)
			return "Your character";
		char id[16];
		_snprintf_s(id, sizeof(id), _TRUNCATE, "%08X", a_actor ? a_actor->formID : 0u);
		return id;
	}

	std::string Lower(std::string s)
	{
		for (auto& c : s)
			c = (char)tolower((unsigned char)c);
		return s;
	}

	bool ReadFile(const std::filesystem::path& path, std::string& out)
	{
		std::ifstream f(path, std::ios::binary);
		if (!f)
			return false;
		std::ostringstream ss;
		ss << f.rdbuf();
		out = ss.str();
		return true;
	}

	// A NIF's header strings are a 4-byte length and the characters: the exact name, not a longer one holding it
	// (LBreast_01_skin inside LBreast_01_skin_x). Names compare without case, as the game's lookups do.
	bool NifHasName(const std::string& nif, const std::string& nifLower, const std::string& name)
	{
		const std::string want = Lower(name);
		const std::uint32_t n = (std::uint32_t)want.size();
		for (size_t at = nifLower.find(want); at != std::string::npos; at = nifLower.find(want, at + 1)) {
			std::uint32_t len = 0;
			if (at >= 4)
				memcpy(&len, nif.data() + at - 4, 4);
			if (len == n)
				return true;
		}
		return false;
	}

	std::uint32_t Fnv1a(const std::string& bytes)   // tools/builder.py stamps the same hash
	{
		std::uint32_t h = 2166136261u;
		for (unsigned char c : bytes) {
			h ^= c;
			h *= 16777619u;
		}
		return h;
	}

	std::string Hex8(std::uint32_t v)
	{
		char b[16];
		_snprintf_s(b, sizeof(b), _TRUNCATE, "%08x", v);
		return b;
	}

	std::string Form(std::uint32_t id)
	{
		char b[16];
		_snprintf_s(b, sizeof(b), _TRUNCATE, "%08X", id);
		return b;
	}

	std::string Join(const std::vector<std::string>& v, const char* sep = ", ")
	{
		std::string s;
		for (auto& x : v)
			s += (s.empty() ? "" : sep) + x;
		return s.empty() ? "-" : s;
	}

	struct Report
	{
		std::ostringstream text;
		std::vector<std::string> problems;   // one line each, for the message box
		std::vector<std::string> details;    // each problem's why + fix, for the WHAT TO DO block (Actions)
		void Problem(const std::string& line, const std::string& detail = {})
		{
			problems.push_back(line);
			details.push_back(detail);
			text << "  PROBLEM: " << line << "\n";
			if (!detail.empty())
				text << "           " << detail << "\n";
		}
		// the file only, never the box: what one mod's own NPC shows, not the player's setup
		void Note(const std::string& line, const std::string& detail = {})
		{
			text << "  NOTE: " << line << "\n";
			if (!detail.empty())
				text << "        " << detail << "\n";
		}
		void Finding(bool box, const std::string& line, const std::string& detail = {})
		{
			box ? Problem(line, detail) : Note(line, detail);
		}
	};

	// The steps in a problem's detail, for the WHAT TO DO block at the top of the file (avj2222 via Watcher, 2026-11-22:
	// a player could not read the report; "logs meant to help ID issues should have a TL;DR"): the detail's sentences,
	// and clauses after a colon, that start with a verb the fixes use. The whole detail when none does.
	std::string Actions(const std::string& detail)
	{
		static constexpr const char* kVerbs[] = { "add", "build", "check", "choose", "delete", "disable", "enable", "hide",
			"install", "keep", "let", "load", "make", "move", "open", "pick", "put", "rebuild", "reinstall", "remove", "run",
			"send", "set", "start", "tick", "try", "turn", "type", "uninstall", "untick", "update", "use" };
		std::string out;
		size_t at = 0;
		while (at < detail.size()) {
			// the next ". " or ": " outside brackets ("(in MO2: right-click ...)" stays in its step)
			size_t end = detail.size();
			int depth = 0;
			for (size_t p = at; p + 1 < detail.size(); ++p) {
				const char c = detail[p];
				depth += (c == '(' || c == '[') - (c == ')' || c == ']');
				if (depth <= 0 && (c == '.' || c == ':') && detail[p + 1] == ' ') {
					end = p + 1;
					break;
				}
			}
			std::string s = detail.substr(at, end - at);
			at = end + 1;
			const size_t lead = s.find_first_not_of(' ');
			if (lead == std::string::npos)
				continue;
			s.erase(0, lead);
			std::string word;
			for (char c : s) {
				if (!std::isalpha(static_cast<unsigned char>(c)))
					break;
				word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			}
			bool verb = false;
			for (const char* v : kVerbs)
				verb = verb || word == v;
			if (!verb)
				continue;
			s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
			if (s.back() == ':')
				s.back() = '.';
			else if (s.back() != '.')
				s += '.';
			out += (out.empty() ? "" : " ") + s;
		}
		return out.empty() ? detail : out;
	}

	// the bones the preset moves that are not Anatomy's own genital bones (those come from Anatomy's ini)
	std::vector<std::string> PresetBones()
	{
		std::vector<std::string> out;
		std::set<std::string> seen;
		for (auto& b : boneNames)
			if (!anatomyBones.count(b) && seen.insert(Lower(b)).second)
				out.push_back(b);
		return out;
	}

	std::vector<std::string> Having(const std::vector<std::string>& bones, const char* word)
	{
		std::vector<std::string> out;
		for (auto& b : bones)
			if (Lower(b).find(word) != std::string::npos)
				out.push_back(b);
		return out;
	}

	bool Attaches(const std::vector<std::string>& bones, const char* name)
	{
		for (auto& b : bones)
			if (_stricmp(b.c_str(), name) == 0)
				return true;
		return false;
	}

	void Engine(Report& r)
	{
		std::string runtime = REL::Module::get().version().string();
		std::replace(runtime.begin(), runtime.end(), '-', '.');
		r.text << "Engine: Anatomy Engine " << OCBPC_VERSION_STRING << " (Runtime Database) on Fallout 4 " << runtime << "\n";
		std::wstring self;
		HMODULE mod = nullptr;
		if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(&Health::Tick), &mod)) {
			wchar_t buf[MAX_PATH] = {};
			GetModuleFileNameW(mod, buf, MAX_PATH);
			self = buf;
		}
		std::error_code ec;
		const std::filesystem::path selfPath(self);
		r.text << "  loaded from: " << selfPath.string() << " (" << std::filesystem::file_size(selfPath, ec) << " bytes)\n";
		// another physics engine beside ours: two of them move the same bones
		std::vector<std::string> others;
		for (auto it = std::filesystem::directory_iterator(kPlugins, ec); !ec && it != std::filesystem::directory_iterator();
				it.increment(ec)) {
			const auto name = it->path().filename().string();
			const auto low = Lower(name);
			if (low.size() > 4 && low.substr(low.size() - 4) == ".dll" && low.find("cbp") != std::string::npos &&
					_wcsicmp(it->path().filename().c_str(), selfPath.filename().c_str()) != 0)
				others.push_back(name);
		}
		r.text << "  other physics plugins in Data\\F4SE\\Plugins: " << Join(others) << "\n";
		// a plugin that patched this DLL as if it were the original OCBP's (CodeGuard.h): put back, and named here
		if (const auto undone = CodeGuard::Undone(); !undone.empty()) {
			const bool hfpf = GetModuleHandleW(L"HighFPSPhysicsFix.dll") != nullptr;
			r.text << "  another plugin wrote into cbp.dll: " << undone << " (put back)\n";
			r.Problem(hfpf ? "High FPS Physics Fix's FixOCBPSpeed patched Anatomy Engine (it is made for the original OCBP)."
			               : "Another plugin patched Anatomy Engine's code as if it were the original OCBP.",
				"The engine put its code back (" + undone + "), so the game no longer closes when a scene starts. " +
				(hfpf ? std::string("Set FixOCBPSpeed=false in Data\\F4SE\\Plugins\\HighFPSPhysicsFix.ini (and "
				                    "HighFPSPhysicsFix_custom.ini): Anatomy Engine keeps its own speed at any frame rate.")
				      : std::string("cbp.log names the offsets; turn off that plugin's OCBP patch.")));
		}
		if (!others.empty())
			r.Problem("Another physics plugin is installed beside Anatomy Engine (" + Join(others) + "). Two engines move the "
				"same bones and fight: keep only Anatomy Engine's cbp.dll.");
		// mods known to break Anatomy in scenes, found by plugin files only they ship (a player, 2026-10-06: with the
		// Extended AAF Patch the vulva stayed closed behind an "invisible barrier" and the penis stretched; UAP works)
		struct Known { const char* file; const char* mod; const char* fix; };
		static const Known kKnown[] = {
			{ "Data\\EAP Moans.esp", "Extended AAF Patch (EAP, LoversLab)",
			  "in AAF scenes the genitals stay closed and the penis stretches. Use UAP (Ultimate AAF Patch) instead." },
			{ "Data\\AAF_DR_creature_EAP_patch.esp", "Extended AAF Patch (EAP, LoversLab)",
			  "in AAF scenes the genitals stay closed and the penis stretches. Use UAP (Ultimate AAF Patch) instead." },
		};
		std::string seen;
		for (const auto& k : kKnown) {
			std::error_code ec;
			if (seen != k.mod && std::filesystem::exists(k.file, ec)) {
				seen = k.mod;
				r.text << "  incompatible with Anatomy: " << k.mod << " (" << k.file << ")\n";
				r.Problem(std::string(k.mod) + " is installed, and it is incompatible with Anatomy.", std::string("With it, ") + k.fix);
			}
		}
	}

	void Preset(Report& r, const std::vector<std::string>& bones)
	{
		bool anatomys = false;
		const std::string& path = PresetInUse(anatomys);
		r.text << "\nPhysics preset: " << path << (anatomys ? " (Anatomy's: you have no ocbp.ini of your own)" : " (yours)") << "\n";
		r.text << "  whitelist: " << (useWhitelist ? "on, races " + Join(raceWhitelist) : std::string("off")) << "\n";
		r.text << "  only: " << (playerOnly ? "player " : "") << (npcOnly ? "NPCs " : "") << (femaleOnly ? "women " : "")
		       << (maleOnly ? "men " : "") << (!playerOnly && !npcOnly && !femaleOnly && !maleOnly ? "everyone" : "") << "\n";
		r.text << "  bones it moves: " << Join(bones) << "\n";
		r.text << "  Anatomy's genital bones: " << anatomyBones.size() << "\n";
		const std::string scales = PhysicsScalesText();   // 12-20: Anatomy's MCM > Physics
		r.text << "  MCM > Physics: " << (scales.empty() ? std::string("every part as the preset has it") : scales) << "\n";
		if (bones.empty())
			r.Problem("Your physics preset moves no body bones: breasts and butt stay still.",
				"Its [Attach] section is empty or missing: " + path);
		// a preset of the player's own that is not one of Anatomy's (a player, 2026-10-06: 3BBB's own ocbp.ini, and in
		// scenes the vulva stayed closed while the penis slid along it). Anatomy's presets open with a fixed header line,
		// so a collection that ships one at the player's path (Ivy) still reads as Anatomy's
		if (!anatomys) {
			std::string head;
			if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
				char buf[256] = {};
				const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
				std::fclose(f);
				head.assign(buf, n);
			}
			if (head.find("Anatomy's default physics preset") == std::string::npos) {
				r.text << "  not one of Anatomy's presets (its first line: " << head.substr(0, head.find_first_of("\r\n")) << ")\n";
				r.Problem("Your physics preset is not Anatomy's (" + path + "), and another body physics preset is "
					"incompatible with Anatomy.",
					"It replaces the preset AnatomyBuilder made for your body (Anatomy\\ocbp-body.ini): breasts move by "
					"another body's tuning and in scenes the genitals stay closed. Remove or hide it (in MO2: right-click "
					"F4SE\\Plugins\\ocbp.ini and OCBPCollisionConfig.txt in the mod that ships them, often 3BBB, and Hide), "
					"then run AnatomyBuilder again.");
			}
		}
	}

	// the women's body on disk: Anatomy's? which body? weighted to what the preset moves?
	void Body(Report& r, const std::vector<std::string>& bones, std::string& kind)
	{
		r.text << "\nWomen's body: " << kFemaleBody << "\n";
		std::string nif;
		if (!ReadFile(kFemaleBody, nif)) {
			r.text << "  not there as a loose file: women wear the one inside an archive (the game's or a body mod's)\n";
			r.Problem("Anatomy's body is not built: there is no FemaleBody.nif in Data.", std::string("In BodySlide, choose the "
				"set \"Anatomy Body\" and your preset, and Build (into your game's Data, or your BodySlide output mod)."));
			return;
		}
		const std::string low = Lower(nif);
		const bool anatomy = NifHasName(nif, low, "AnatomyGenitals");
		const bool tbbb = NifHasName(nif, low, "LBreast_01_skin");
		kind = tbbb ? "3bbb" : "cbbe";
		r.text << "  " << nif.size() << " bytes; " << (anatomy ? "Anatomy's (has AnatomyGenitals)" : "NOT Anatomy's (no AnatomyGenitals)")
		       << "; " << (tbbb ? "a 3BBB body (LBreast_01_skin)" : "a CBBE body (no 3BBB breast bones)") << "\n";
		if (!anatomy)
			r.Problem("The women's body is not Anatomy's (FemaleBody.nif has no genitals).", "Build \"Anatomy Body\" in BodySlide, "
				"and make sure no other body mod or older BodySlide output overwrites that FemaleBody.nif.");
		const char* parts[][2] = { { "breast", "breasts" }, { "butt", "butt" } };
		for (auto& part : parts) {
			const auto moved = Having(bones, part[0]);
			if (moved.empty())
				continue;
			std::vector<std::string> weighted;
			for (auto& b : moved)
				if (NifHasName(nif, low, b))
					weighted.push_back(b);
			r.text << "  " << part[1] << ": the preset moves " << Join(moved) << "; the body is weighted to " << Join(weighted) << "\n";
			if (weighted.empty())
				r.Problem(std::string("Your physics preset moves the ") + part[1] + " with bones your body is not weighted to, "
					"so they stay still.", "The preset is made for another body (3BBB against CBBE, or the reverse): use a "
					"preset for your body, or " + std::string(kFix));
		}
	}

	// The bodies' morph files against BodyGen (a player's case, 2026-10-09, Marcy Long in Obi's Cozy Classic jeans: skin
	// through at the hips, under the cheeks and at the knees). LooksMenu shapes every NPC a BodyGen template names
	// (Silhouette) through the body's .tri AND each outfit's .tri; with the body's missing, or left from an older build
	// (BodySlide writes it only with "Build Morphs" ticked), the clothes take her shape and the body keeps the preset's,
	// so it comes out through every outfit. Reproduced offline: 0 vertices through under her cheeks with both morphed,
	// 276 with the body unmorphed.
	// Plugins known to break the women's skeleton in a setup they were not made for. HumanRaceSkeletonFix.esp is a patch
	// for Pip-Boy 2000 (Nexus 32025: PiP-Boy2000.esp, PiP-Boy2000_LMCC.esp); without that mod it still overrides HumanRace,
	// and with LooksMenu Customization Compendium it left a player's breasts sinking into her chest while she ran, every
	// 3BBB bone present (sdp_phoenix via Watcher, 2026-10-12: disabling both fixed it; alasdairn named the files)
	void SkeletonPatches(Report& r)
	{
		auto* data = RE::TESDataHandler::GetSingleton();
		if (!data)
			return;
		auto loaded = [&](std::string_view name) {
			return data->LookupLoadedModByName(name) != nullptr || data->LookupLoadedLightModByName(name) != nullptr;
		};
		if (!loaded("HumanRaceSkeletonFix.esp"))
			return;
		const bool pipboy = loaded("PiP-Boy2000.esp") || loaded("PiP-Boy2000_LMCC.esp");
		r.text << "Skeleton patches: HumanRaceSkeletonFix.esp is loaded; Pip-Boy 2000 (the mod it patches) "
		       << (pipboy ? "is too\n\n" : "is NOT\n\n");
		if (!pipboy)
			r.Problem("HumanRaceSkeletonFix.esp is loaded without Pip-Boy 2000.",
				"It is a patch for Pip-Boy 2000 (Nexus 32025) and edits HumanRace, the race that picks the women's skeleton. "
				"Without that mod it breaks the 3BBB breasts (they sink into the chest while she runs), worst together with "
				"LooksMenu Customization Compendium. Disable HumanRaceSkeletonFix.esp.");
	}

	void BodyMorphs(Report& r)
	{
		const char* kBodyGen = "Data\\F4SE\\Plugins\\F4EE\\BodyGen";
		bool women = false, men = false;
		int files = 0;
		std::error_code ec;
		for (auto it = std::filesystem::recursive_directory_iterator(kBodyGen, ec);
				!ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
			const auto name = Lower(it->path().filename().string());
			if (name.size() < 10 || name.substr(name.size() - 10) != "morphs.ini")
				continue;
			std::string text;
			if (!ReadFile(it->path(), text))
				continue;
			files++;
			text = Lower(text);
			women = women || text.find("|female=") != std::string::npos;
			men = men || text.find("|male=") != std::string::npos;
		}
		r.text << "\nBody morphs (BodyGen): " << files << " morphs.ini file(s), templates for "
		       << (women && men ? "women and men" : women ? "women" : men ? "men" : "nobody") << "\n";
		if (!files)
			return;
		struct Sex { bool on; const char* who; const char* nif; const char* shape; };
		const Sex sexes[] = {
			{ women, "women", kFemaleBody, "CBBE" },
			{ men, "men", "Data\\Meshes\\Actors\\Character\\CharacterAssets\\MaleBody.nif", nullptr },
		};
		const char* fix = "In BodySlide, tick \"Build Morphs\" and build the body again (for women: \"Anatomy Body\" at your "
		                  "preset), or reinstall the prebuilt body, so that its .tri sits beside the .nif and nothing older "
		                  "overwrites it.";
		for (const auto& s : sexes) {
			std::error_code e1, e2;
			if (!s.on || !std::filesystem::exists(s.nif, e1))
				continue;   // the women's body in an archive is Body()'s problem already
			std::filesystem::path tri(s.nif);
			tri.replace_extension(".tri");
			if (!std::filesystem::exists(tri, e2)) {
				r.text << "  " << s.who << ": " << tri.string() << " MISSING\n";
				r.Problem(std::string("The ") + s.who + "'s body has no morph file (" + tri.filename().string() + "), so NPC "
					"body shapes (BodyGen, Silhouette) shape their clothes but not their body: it comes out through outfits.",
					fix);
				continue;
			}
			const auto tn = std::filesystem::last_write_time(s.nif, e1), tt = std::filesystem::last_write_time(tri, e2);
			const auto older = std::chrono::duration_cast<std::chrono::seconds>(tn - tt).count();
			std::string t;
			const bool shape = !s.shape || (ReadFile(tri, t) && [&] {
				const std::string want = s.shape;
				for (size_t at = t.find(want); at != std::string::npos; at = t.find(want, at + 1))
					if (at >= 1 && (unsigned char)t[at - 1] == want.size())   // a .tri names each shape: length byte, name
						return true;
				return false;
			}());
			r.text << "  " << s.who << ": " << tri.string() << (older > 120 ? ", " + std::to_string(older / 60) +
			          " min OLDER than the body .nif" : ", built with the body") << (shape ? "" : ", no morphs for its CBBE shape") << "\n";
			if (!e1 && !e2 && older > 120)
				r.Problem(std::string("The ") + s.who + "'s body morph file is older than the body (" + tri.filename().string() +
					"): NPC body shapes (BodyGen, Silhouette) shape their clothes but not their body, so it comes out through "
					"outfits.", "The body was rebuilt without its morphs. " + std::string(fix));
			else if (!shape)
				r.Problem(std::string("The ") + s.who + "'s body morph file (" + tri.filename().string() + ") is for another "
					"body: NPC body shapes reach their clothes but not their body.", fix);
		}
	}

	// AnatomyBuilder's stamp: the body it built and how the breasts were weighted, against the preset running now
	void Builder(Report& r, const std::vector<std::string>& bones, const std::string& kind)
	{
		r.text << "\nAnatomyBuilder: " << kStamp << "\n";
		INIReader stamp(kStamp);
		if (stamp.ParseError() < 0) {
			// a player's case (falloutfan2077 via Watcher, 2026-10-10, MO2): the builder ran, but its output never reached
			// Data, so the body was built without its physics and a foreign ocbp.ini stayed in charge; "not checked" told
			// nobody that. Every builder since 1.2.0 writes this stamp, so no stamp means its output is not in Data
			r.text << "  no stamp: AnatomyBuilder's output is not in your Data\n";
			// the same report's real cause (falloutfan2077's AnatomyBuilder.log, 10-10): a builder from before 1.2.0, which
			// writes no stamp and leaves the breasts on CBBE's cloth bones when there is no ocbp.ini
			r.Problem("AnatomyBuilder's output is not in your game's Data (no F4SE\\Plugins\\Anatomy\\build.ini).",
				"Either your AnatomyBuilder is older than Anatomy 1.2.0 (its log's first line shows no version): download "
				"the current one from the Anatomy page's Files tab. Or its output went elsewhere: run it from your mod "
				"manager. In MO2: add it as an executable and run it from MO2's list; "
				"its files land in Overwrite: right-click Overwrite > Create Mod and enable that mod. Then build \"Anatomy "
				"Body\" in BodySlide the same way.");
			return;
		}
		const std::string body = stamp.Get("Build", "body", "?"), breasts = stamp.Get("Build", "breasts", "?"),
		                  hash = stamp.Get("Build", "presetHash", "?");
		std::string preset;
		const std::string now = ReadFile(kPlayerPreset, preset) ? Hex8(Fnv1a(preset)) : "none";
		r.text << "  built " << stamp.Get("Build", "date", "?") << ": body " << body << ", breasts " << breasts
		       << "; your ocbp.ini then " << hash << ", now " << now << (hash == now ? " (unchanged)" : " (CHANGED since)") << "\n";
		if (!kind.empty() && body != kind)
			r.Problem("The builder made a " + body + " body, but the FemaleBody.nif in Data is " + kind + ".",
				"BodySlide's last build of the women's body was not \"Anatomy Body\" from this builder run. " + std::string(kFix));
		const bool drivesCbbe = Attaches(bones, "LBreast_skin") && Attaches(bones, "RBreast_skin");
		const bool drives3bbb = Attaches(bones, "LBreast_01_skin") && Attaches(bones, "RBreast_01_skin");
		std::string wrong;
		if (breasts == "3bbb" && !drives3bbb)
			wrong = "the body is 3BBB, but the preset running now does not move LBreast_01_skin/RBreast_01_skin";
		else if (breasts == "moved" && !drivesCbbe)
			wrong = "the breasts were weighted onto LBreast_skin/RBreast_skin, which the preset running now does not move";
		else if (breasts == "cloth" && drivesCbbe)
			wrong = "the preset running now moves LBreast_skin/RBreast_skin, but the breasts were left on CBBE's own bones";
		if (!wrong.empty())
			r.Problem("Your physics preset does not fit the body AnatomyBuilder built: " + wrong + ".",
				std::string("The preset changed after the builder ran. ") + kFix);
	}

	void Actors(Report& r, const std::string& kind)
	{
		r.text << "\nActors the physics runs on: " << actorEntries.size() << "\n";
		Actor* player = G::LookupActor(0x14);
		bool playerIn = false;
		std::vector<Actor*> seen;
		for (auto& e : actorEntries) {
			if (e.actor && std::find(seen.begin(), seen.end(), e.actor) == seen.end())
				seen.push_back(e.actor);
			playerIn = playerIn || e.id == 0x14;
		}
		if (player && !playerIn)
			seen.insert(seen.begin(), player);
		const int aim = AimChainState(nullptr);
		int men = 0, menChained = 0, menBroken = 0;
		bool raceTold = false;   // HumanRace's women's skeleton: one problem line, however many women show it
		for (Actor* a : seen) {
			const bool male = actorUtils::IsActorMale(a);
			const bool simulated = a != player || playerIn;
			r.text << "  " << Form(a->formID) << " " << G::RefName(a) << " (" << (male ? "man" : "woman")
			       << (simulated ? "" : ", NOT simulated") << ", race " << actorUtils::GetActorRaceEID(a) << "): ";
			// in power armor the frame's skeleton holds no penis or breast bones by design, and the physics skips the
			// wearer (SimObj): a save loaded in power armor blamed ZeX (demonjemiy via Watcher, 2026-10-22)
			if (actorUtils::IsActorInPowerArmor(a)) {
				r.text << "in power armor: the frame's skeleton, not checked\n";
				continue;
			}
			if (male) {
				const int s = AimChainState(a);
				// only a man on the human skeleton says anything about ZeX's: a robot, a dog or a feral ghoul never has
				// penis bones (a player's report, 2026-10-02: Protectron, Ravager, Bee Swarm, Codsworth, Dog blamed ZeX)
				std::string race = actorUtils::GetActorRaceEID(a);
				std::transform(race.begin(), race.end(), race.begin(), [](unsigned char c) { return (char)tolower(c); });
				// a Servitron in fo4-anatomy's male abdomen counts too: its skeleton has the penis chain (2026-10-08)
				const bool human = race.find("human") != std::string::npos || actorUtils::IsServitron(a) ||
				                   (race.find("ghoul") != std::string::npos && race.find("feral") == std::string::npos);
				if (!human) {
					r.text << "not a human skeleton: not counted\n";
					continue;
				}
				men += simulated;
				menChained += simulated && s >= 2;
				menBroken += simulated && s == 1;
				r.text << (s < 0 ? "no chain configured" : s == 0 ? "penis chain: bones missing from the skeleton" :
				           s == 1 ? "penis chain: bones do not hang one from the next" :
				           s == 2 ? "penis chain ok" : "penis chain ok (nodes between its bones, folded in)");
				if (s == 0)
					r.text << " [" << AimChainWhy(a) << "]";
				r.text << "\n";
				continue;
			}
			BodyView body;
			if (!DescribeBody(a, body)) {
				r.text << "could not read the body\n";
				continue;
			}
			const bool genitals = std::find(body.shapes.begin(), body.shapes.end(), "AnatomyGenitals") != body.shapes.end();
			r.text << (genitals ? "Anatomy's genitals" : "no Anatomy genitals (clothed, or another body)") << ", " << body.ours
			       << " of our bones in the skin; shapes " << Join(body.shapes) << "\n";
			// a mannequin (Wasteland Workshop's armor rack, DLC05ArmorRackRace) stands on its own skeleton and never moves:
			// a 3BBB outfit on it always lacks the breast bones there (killroy_was_here via Watcher, 2026-10-18: eight
			// nameless armor racks raised the box on every load). Not a woman of the setup: not checked
			{
				std::string race = actorUtils::GetActorRaceEID(a);
				std::transform(race.begin(), race.end(), race.begin(), [](unsigned char c) { return (char)tolower(c); });
				if (race.find("armorrack") != std::string::npos || race.find("mannequin") != std::string::npos) {
					r.text << "    a mannequin: its skeleton is not checked\n";
					continue;
				}
				// a race that IS power armor (The Glowing Nightmare, PowerArmorGhoulRace_Glowing: a ghoul sealed in T-45 as
				// her race's skin, on the base skeleton by design, never out of it): no frame furniture, so the check above
				// misses her (a player via alasdairn and Watcher, 2026-10-28: the box named her breast and thigh bones)
				if (race.find("powerarmor") != std::string::npos) {
					r.text << "    a power armor race: its skeleton is not checked\n";
					continue;
				}
			}
			// a woman of a race other than HumanRace stands on the skeleton her mod gave that race: what she lacks goes to
			// the file, not the box (a load-time box for one mod's NPC is heavy; the player is always told)
			const bool box = a == player || _stricmp(actorUtils::GetActorRaceEID(a).c_str(), "HumanRace") == 0;
			// body bones the skin found outside her skeleton (a Havok cloth bone of a garment is not a body bone: only
			// *_skin names count)
			std::vector<std::string> nailed, carried;
			for (const auto& bn : body.loose)
				if (bn.size() > 5 && _stricmp(bn.c_str() + bn.size() - 5, "_skin") == 0)
					(std::find(body.copied.begin(), body.copied.end(), bn) != body.copied.end() ? carried : nailed).push_back(bn);
			// bones her skeleton HAS but a worn mesh brought its own copy of: the outfit's fault, not the setup's (no box)
			if (!carried.empty())
				r.text << "    an outfit carries its own copies of " << Join(carried) << " (in " << Join(body.copiedBy)
				       << "): those pieces stay nailed. A fault of that outfit's mod, not your skeleton (it has them)\n";
			// the prewar spouse in the intro (Armor_SpouseWeddingRing, Fallout4.esm 0007C70C): a player's reports (2026-10-07/08,
			// callofthewildproductions) flagged only her, in her prewar outfit, while the same setup past the intro had no problem
			// (Ivy fine). Not a test of the setup: said so, not counted as a problem
			const bool prewarSpouse = a != player && std::any_of(body.shapes.begin(), body.shapes.end(),
				[](const std::string& s) { return s.find("0007C70C") != std::string::npos; });
			if (!nailed.empty() && prewarSpouse) {
				r.text << "    her skeleton lacks " << Join(nailed) << ", but she is the prewar spouse of the intro: not a test of "
				          "your setup (check again past the intro, with any other woman)\n";
				nailed.clear();
			}
			// which skeleton her race sends her to, and which plugin last edited that race (a player's case,
			// 2026-10-05: LooksMenu Customization Compendium and Pip-Boy 2000 overrode HumanRace after
			// DiscreteFemaleSkeleton.esp and sent women back to the base skeleton; Vortex shows no file conflict).
			// Printed for every woman since 1.2.21 (sdp_phoenix via Watcher, 2026-10-12: LMCC in the load order, every
			// bone present, breasts sinking into her chest while she ran - the report could not say which skeleton)
			std::string skel = "?", owner = "?", raceName = actorUtils::GetActorRaceEID(a);
			if (a->race) {
				const char* m = a->race->skeletonModel[1].model.c_str();
				skel = m && *m ? m : "(none)";
				if (RE::TESFile* f = a->race->GetFile(-1))
					owner = std::string(f->GetFilename());
			}
			std::string low = skel;
			for (auto& c : low)
				c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			const bool raceOk = low.find("female\\skeleton.nif") != std::string::npos ||
			                    low.find("female/skeleton.nif") != std::string::npos;
			if (!actorUtils::IsServitron(a)) {
				r.text << "    her race " << raceName << " sends women to " << skel << " (last edited by " << owner << ")"
				       << (raceOk ? "" : ": not CBBE's female\\skeleton.nif, the base skeleton every man uses") << "\n";
				// the breast chain as her skeleton hangs it: 3BBB's female\skeleton.nif hangs LBreast_01_skin under
				// LBreast_00_3B, LBreast_OFFSET and Chest. One that does not run through Chest does not lean with her
				// torso, so her breasts sink into it when she bends forward to run
				// Every copy is looked at: while an outfit goes on, the first one found can be the outfit's own
				std::vector<NiAVObject*> copies;
				FindAll(G::Root(a), "LBreast_01_skin", copies);
				// a walk of her 3D can miss her skeleton's bones that the game's own lookup finds (11-07, Ivy Rev 28: a woman
				// New Game with Ace Male Race; her body was bound to LBreast_01_skin under Chest inside her skeleton.nif,
				// and the walk found neither it nor COM: a false "skeleton has none of 3BBB's breast bones" on every load,
				// solarvelocity "only the pop up"). The game's lookup is what the physics binds by, so it decides
				std::string walkMiss;
				if (copies.empty()) {
					static const BSFixedString lb01("LBreast_01_skin");
					if (NiAVObject* n = G::SkeletonNode(G::Root(a), lb01)) {
						copies.push_back(n);
						// where the walk stopped: the first parent that is not a node to the walk, or does not list its child
						for (NiAVObject* c = n; c && c != G::Root(a); c = G::Parent(c)) {
							NiAVObject* p = G::Parent(c);
							NiNode* pn = G::AsNode(p);
							bool listed = false;
							if (pn)
								for (std::uint32_t i = 0; i < G::ChildCount(pn) && !listed; ++i)
									listed = G::Child(pn, i) == c;
							if (!pn || !listed) {
								const char* pnm = p ? G::Name(p) : nullptr;
								const char* cnm = G::Name(c);
								walkMiss = std::string(pnm && *pnm ? pnm : "(unnamed)") + (pn ? " does not list " : " is not a node above ") +
								           (cnm && *cnm ? cnm : "(unnamed)");
								break;
							}
						}
						if (walkMiss.empty())
							walkMiss = "the walk stopped early";
					}
				}
				if (!walkMiss.empty())
					r.text << "    (her breast bone found by the game's lookup, not by a walk of her 3D: " << walkMiss << ")\n";
				bool chest = false;
				std::string chain;
				for (NiAVObject* n : copies) {
					std::vector<std::string> up;
					bool under = false;
					for (NiAVObject* q = G::Parent(n); q && up.size() < 8; q = G::Parent(q)) {
						const char* qn = G::Name(q);
						up.push_back(qn ? qn : "?");
						if (qn && (_stricmp(qn, "Chest") == 0 || _stricmp(qn, "Chest_skin") == 0)) {
							under = true;
							break;
						}
						if (qn && _stricmp(qn, "COM") == 0)
							break;
					}
					if (chain.empty() || (under && !chest)) {
						chain.clear();
						for (const auto& u : up)
							chain += " <- " + u;
					}
					chest = chest || under;
				}
				if (!copies.empty()) {
					r.text << "    her left breast hangs: LBreast_01_skin" << chain << "\n";
					if (!chest)
						r.Finding(box, Who(a) + "'s breast bones do not hang under her chest.",
							"Her skeleton (" + skel + ", race last edited by " + owner + ") hangs LBreast_01_skin" + chain +
							", not under Chest: her breasts do not lean with her torso and sink into it when she runs or "
							"bends. Women need Skeletal Adjustments for CBBE's female\\skeleton.nif (3BBB).");
				}
				// no 3BBB breast bone at all, though her race names the women's skeleton and the body is 3BBB: the skeleton
				// she stands on is not that file (hockhult via Watcher, 2026-10-29: Ivy, a new character, legs, butt and breasts
				// stretched from the mirror on, the vault women fine, "No problems found"; slm 14 mended her). Clothed in a
				// CBBE-weighted suit no bone is loose, so the nailed line below cannot see it
				else if (kind == "3bbb" && raceOk && !prewarSpouse) {
					r.text << "    her skeleton has no LBreast_01_skin: not the 3BBB skeleton her race names\n";
					// where her 3D and her body's skin really hang (11-07, Ace Male Race women: the skin bound our bones,
					// no LBreast_01_skin under her 3D at all, and the body looked right): the root, its children, and the
					// nodes the skin's own entries point at
					{
						NiAVObject* root = G::Root(a);
						const char* rn = root ? G::Name(root) : nullptr;
						r.text << "    her 3D root: " << (rn && *rn ? rn : "(unnamed)") << ", children:";
						if (NiNode* rnode = G::AsNode(root))
							for (std::uint32_t i = 0; i < G::ChildCount(rnode) && i < 24; ++i) {
								NiAVObject* c = G::Child(rnode, i);
								const char* cn = c ? G::Name(c) : nullptr;
								r.text << " " << (c ? (cn && *cn ? cn : "(unnamed)") : "-");
							}
						r.text << "\n";
						for (const char* bn : { "LBreast_01_skin", "Pelvis_skin", "Chest" })
							r.text << "    " << SkinBoneWhere(a, bn) << "\n";
					}
					r.Finding(box, Who(a) + "'s skeleton has none of 3BBB's breast bones, though her race sends women to "
						"the women's skeleton.",
						a == player ?
						"Your character stands on the men's base skeleton, so the 3BBB body stretches at the legs, butt and "
						"breasts. Type slm 14 in the console (it reloads her with the women's skeleton), then save and load. If "
						"it comes back after a load, another skeleton mod overwrites " + skel + "." :
						"The file " + skel + " lacks 3BBB's bones: another skeleton mod overwrites Skeletal Adjustments for "
						"CBBE's female\\skeleton.nif. Make Skeletal Adjustments for CBBE (3BBB) win that file.");
				}
			}
			// a CBBE setup (body and preset on LBreast_skin) has no 3BBB bones by design: a worn piece weighted to them was
			// built in BodySlide for 3BBB, and the skeleton is not at fault (maikel747 via Watcher, 2026-11-07: right breast
			// still, left moving, under a VTAC set on CBBE; the box sent him hunting for a skeleton mod)
			const auto only3bbb = [](const std::string& n) {
				return n.find("Breast_0") != std::string::npos || n.find("Butt_0") != std::string::npos ||
				       n.find("Thigh_01_") != std::string::npos;
			};
			if (!nailed.empty() && kind == "cbbe" && std::all_of(nailed.begin(), nailed.end(), only3bbb)) {
				std::vector<std::string> pieces;
				for (const auto& bn : nailed)
					if (auto it = body.looseBy.find(bn); it != body.looseBy.end())
						for (const auto& s : it->second)
							if (std::find(pieces.begin(), pieces.end(), s) == pieces.end())
								pieces.push_back(s);
				r.text << "    worn pieces built for 3BBB on a CBBE setup: " << Join(pieces) << " (weighted to " << Join(nailed)
				       << ", which a CBBE skeleton never has)\n";
				r.Finding(box, Who(a) + " wears pieces built for 3BBB, but your body is CBBE (" + Join(pieces) + ").",
					"Those pieces are weighted to " + Join(nailed) + ", 3BBB's bones, which your CBBE skeleton does not have, so "
					"they stay nailed in place (one breast still, the other moving). Your skeleton is fine. Rebuild that outfit "
					"in BodySlide with the same CBBE body/preset as your body (not a 3BBB one), or leave those pieces off.");
				nailed.clear();
			}
			if (!nailed.empty()) {
				r.text << "    her skeleton lacks " << Join(nailed) << ": the skin is bound to loose copies\n";
				// the race already names the women's skeleton: then the FILE there lacks the bones (another skeleton
				// mod wins over Skeletal Adjustments), and the race's last editor is not the one to blame
				const std::string fix = raceOk ?
					"Her race " + raceName + " already sends women to " + skel + ", so that file lacks the bones: "
					"another skeleton mod overwrites Skeletal Adjustments for CBBE's female\\skeleton.nif. Make Skeletal "
					"Adjustments for CBBE (3BBB) win that file." :
					"Her race " + raceName + " sends women to " + skel + ", as last edited by " + owner + ". It must be "
					"Actors\\Character\\CharacterAssets\\female\\skeleton.nif (DiscreteFemaleSkeleton.esp sets it, and the "
					"file comes from Skeletal Adjustments for CBBE): load DiscreteFemaleSkeleton.esp after " + owner +
					", or make a patch that keeps that path.";
				r.Finding(box, Who(a) + "'s skeleton lacks bones her body is weighted to (" + Join(nailed) + ").",
					"Those parts stay nailed in place while she moves (breasts fixed at one height, worst when she sits). " + fix);
			}
			// HumanRace sends women to the base skeleton although the women's skeleton is set up (DiscreteFemaleSkeleton.esp
			// loaded, or Skeletal Adjustments' female\skeleton.nif in Data): a later HumanRace override undid it, and
			// 3BBB-weighted outfits stay nailed while the body's own bones still move, so the line above never fired
			// (dacky_4175 via Watcher, 2026-10-27: PinUpRedLipstick LMCC.esp last, "No problems found", nailed nipples).
			// Custom races (_HalfSuperMutant...) point at their own skeletons on purpose: HumanRace only
			if (!raceOk && nailed.empty() && !raceTold && _stricmp(raceName.c_str(), "HumanRace") == 0) {
				// any DiscreteFemaleSkeleton* plugin: it ships in versions (the player above ran its LMCC one)
				std::string dfsName = "DiscreteFemaleSkeleton.esp";
				bool dfs = false;
				if (auto* data = RE::TESDataHandler::GetSingleton()) {
					for (auto* list : { &data->compiledFileCollection.files, &data->compiledFileCollection.smallFiles })
						for (RE::TESFile* f : *list)
							if (!dfs && f && _strnicmp(f->filename, "DiscreteFemaleSkeleton", 22) == 0) {
								dfs = true;
								dfsName = f->filename;
							}
				}
				std::error_code ec;
				const bool file = std::filesystem::exists(
					"Data\\Meshes\\Actors\\Character\\CharacterAssets\\female\\skeleton.nif", ec);
				if (dfs || file) {
					raceTold = true;
					r.Problem("HumanRace sends women to the men's base skeleton, not the women's skeleton (last edited by " +
						owner + ").",
						(dfs ? dfsName + " is loaded, but " : std::string("The women's skeleton (female\\skeleton.nif, "
						"Skeletal Adjustments for CBBE) is installed, but ")) + owner + " overrides HumanRace after it and sends "
						"women to " + skel + ". Outfits made for 3BBB stay nailed in place (breasts and nipples fixed while she "
						"moves). " + (dfs ? "Load " + dfsName + " after " + owner + "." :
						"Enable DiscreteFemaleSkeleton.esp (or its LooksMenu Customization Compendium version) and load it "
						"after " + owner + "."));
				}
			}
		}
		if (player && !playerIn && !actorUtils::IsActorMale(player))
			r.Problem("The physics skips your character.", "The preset's [General] (playerOnly, npcOnly, maleOnly) or its race "
				"whitelist (useWhitelist) leaves her out.");
		if (aim >= 0 && men > 0 && menChained == 0)
			r.Problem(menBroken ? "The men's penis bones do not hang one from the next: the penis is not aimed." :
				"The men's skeleton has no penis bones: Anatomy cannot aim or shape the penis.",
				"Make ZeX's skeleton.nif (Meshes\\Actors\\Character\\CharacterAssets\\skeleton.nif) win over other skeleton mods.");
		r.text << "  aim: " << (AimOn() ? "on" : "off") << ", chain " << AimChainText() << "; human men simulated " << men
		       << ", with a working chain " << menChained << (men == 0 ? " (no human man loaded: the men's skeleton is "
		       "not checked)" : "") << "\n";
		// what the engine's frame costs (h_wushen, 2026-11-06: 140 fps without the engine, 70 with it)
		r.text << "  engine frame: " << FrameCost::Text() << "\n";
		// the sex sounds (A-67): the mute, the engine's own audio calls, Rapport's override and what it muted
		r.text << "\nSex sounds: the packs' SoundPlay mute " << (Sound::Hooked() ? "hooked" : "NOT hooked (this build)")
		       << "; the engine's audio calls " << (Sound::CanPlay() ? "ready" : "not resolved") << "; override "
		       << (Sound::Override() ? "ON" : "off") << " (set by " << Sound::OverrideSource()
		       << "); Rapport " << (Sound::RapportLoaded() ? "loaded (the packs' voices are muted too: Rapport voices both "
		          "partners)" : "not loaded (only the packs' body sounds are muted: their voices play)")
		       << "; pack sounds muted so far " << Sound::MutedCount() << ", the engine's own played "
		       << Sound::PlayedCount() << ", Rapport's voices played " << Sound::VoicedCount() << "\n";
	}

	// the game's message box (MessageMenuManager::Create), resolved safely: nothing shown on a runtime without the ids
	using CreateFn = void (*)(void*, const char*, const char*, void*, std::uint32_t, const char*, const char*, const char*,
		const char*, bool);

	bool ShowBoxGuarded(CreateFn create, void* manager, const char* header, const char* body)
	{
		__try {
			create(manager, header, body, nullptr, 0, "OK", nullptr, nullptr, nullptr, false);
			return true;
		} __except (1) {
			return false;
		}
	}

	bool ShowBox(const std::string& body)
	{
		const auto singleton = Hook::Resolve(Hook::IdPair{ 959572, 4796373 });
		const auto create = Hook::Resolve(Hook::IdPair{ 89563, 2249456 });
		if (!singleton || !create)
			return false;
		void* manager = *reinterpret_cast<void**>(*singleton);
		if (!manager)
			return false;
		return ShowBoxGuarded(reinterpret_cast<CreateFn>(*create), manager, "Anatomy", body.c_str());
	}

	void Run()
	{
		Report r;
		const std::time_t t = std::time(nullptr);
		std::tm tm{};
		localtime_s(&tm, &t);
		char when[32];
		std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tm);
		r.text << "Anatomy health check, " << when << " (a save loaded " << (confirming ? 2 : 1) * kWait.count() << " s ago"
		       << (confirming ? "; a second look at what the first one found" : "") << ")\n\n";
		const auto bones = PresetBones();
		std::string kind;
		Engine(r);
		Preset(r, bones);
		Body(r, bones, kind);
		BodyMorphs(r);
		SkeletonPatches(r);
		Builder(r, bones, kind);
		Actors(r, kind);
		r.text << "\n" << (r.problems.empty() ? "No problems found.\n" : std::to_string(r.problems.size()) + " problem(s) found.\n");

		// WHAT TO DO first: each problem in one line and only its steps; the full report (why, what was read) below
		std::string top;
		if (!r.problems.empty()) {
			top = "WHAT TO DO (" + std::to_string(r.problems.size()) + " problem(s); the details are further down)\n";
			for (size_t i = 0; i < r.problems.size(); ++i) {
				top += "  " + std::to_string(i + 1) + ") " + r.problems[i] + "\n";
				if (!r.details[i].empty())
					top += "     Do: " + Actions(r.details[i]) + "\n";
			}
			top += "\n";
		}
		std::string where = "Anatomy_Health.txt";
		if (auto dir = rdlog::log_directory()) {
			*dir /= "Anatomy_Health.txt"sv;
			std::ofstream out(*dir, std::ios::binary | std::ios::trunc);
			out << top << r.text.str();
			where = dir->string();
		}
		rdlog::info("health: {} problem(s); report {}{}", r.problems.size(), where, confirming ? " (second pass)" : "");
		if (r.problems.empty() || shown) {
			confirming = false;
			return;
		}
		if (!confirming) {
			// once more after kWait: an actor whose 3D was still being built is read again before anyone is told
			confirming = true;
			armed = true;
			frames = 0;
			loadedAt = Clock::now();
			return;
		}
		confirming = false;
		std::string box = "Anatomy found " + std::to_string(r.problems.size()) + " problem(s):\n";
		for (auto& p : r.problems)
			box += "\n- " + p;
		box += "\n\nWhat to do: the top of Documents\\My Games\\Fallout4\\F4SE\\Anatomy_Health.txt";
		shown = ShowBox(box);
		if (!shown)
			rdlog::warn("health: the message box could not be shown on this runtime");
	}
}

// The first AAF scene after a load, watched for a few seconds and added to the report (the owner, 2026-10-06: "make
// the health feature smarter"; a player's report was written at load, before any scene, and could not see that the
// penis never entered her). File only, never a message box: a modal box mid-scene stalls Papyrus.
namespace
{
	constexpr auto kSceneWatch = std::chrono::seconds(10);
	bool sceneArmed = false;
	bool sceneOn = false;
	Clock::time_point sceneStart;
	struct SceneSeen
	{
		std::string name;
		bool man = false;
		bool human = true;
		int chain = -1;
		int frames = 0, inside = 0, opening = 0, received = 0;
		float deepest = 0.0f;
		// every bone a skinned shape on them uses: the box its local offset swept during the watch. A skeleton bone
		// only turns, so its offset stays put; one that swings units is flung (physics) or pushed, and the skin
		// weighted to it tears into a sheet (the owner's test, 2026-10-16: "wings" off a man's hips in Cowgirl)
		struct Sweep
		{
			NiPoint3 lo, hi;
			bool ranged = false;
			// how often the skin held a copy of it outside the skeleton's COM: a copy stays where it was bound (A-14)
			int samples = 0, looseSamples = 0;
		};
		std::map<std::string, Sweep> bones;
		std::map<std::string, int> nullBones;   // a skinned shape's bone slots with no node: those vertices go nowhere
	};
	std::map<UInt32, SceneSeen> sceneSeen;
	int sceneFrame = 0;
	constexpr float kBoneSwept = 3.0f;      // units: listed in the report
	constexpr float kBoneFlung = 10.0f;     // units: a problem (breast jiggle sweeps ~5.6 in a lively scene, 10-16)

	void SweepBones(NiAVObject* a_obj, SceneSeen& s, int a_depth)
	{
		if (!a_obj || a_depth > 64)
			return;
		if (RE::BSGeometry* g = G::AsGeometry(a_obj)) {
			if (G::SkinInstance* skin = G::Skin(g)) {
				auto& list = G::SkinBones(skin);
				for (std::uint32_t i = 0; i < list.count && i < 512; i++) {
					NiNode* n = list.entries[i];
					if (!n) {
						// an empty bone entry alone is the game's own (a man's 77-bone body: 52 of them, drawn fine);
						// one whose world transform is empty too has nothing to skin by
						auto& xf = G::SkinWorldTransforms(skin);
						if (i >= xf.count || !xf.entries || !xf.entries[i]) {
							const char* gn = G::Name(g);
							s.nullBones[gn ? gn : "?"] = (std::max)(s.nullBones[gn ? gn : "?"], (int)i + 1);
						}
						continue;
					}
					if (!n->name.c_str())
						continue;
					if (std::strncmp(n->name.c_str(), "Strand", 6) == 0 || std::strncmp(n->name.c_str(), "CLOTH_", 6) == 0)
						continue;   // our fluid strands and Havok cloth: they move by design
					const NiPoint3 p = G::Local(n).pos;
					bool underCom = false;
					for (NiAVObject* q = n; q && !underCom; q = G::Parent(q)) {
						const char* qn = G::Name(q);
						underCom = qn && _stricmp(qn, "COM") == 0;
					}
					const bool rootish = _stricmp(n->name.c_str(), "COM") == 0 || _stricmp(n->name.c_str(), "Root") == 0;
					const bool looseNow = !underCom && !rootish;
					auto& w = s.bones[n->name.c_str()];
					w.samples++;
					w.looseSamples += looseNow;
					// the sweep only over the skeleton's own node: a skin rebuilt as AAF undresses holds a loose copy
					// for a sample or two before the engine repoints it (Bones.cpp), and that copy sits ~66 units away
					if (!looseNow) {
						if (!w.ranged) {
							w.lo = w.hi = p;
							w.ranged = true;
						}
						w.lo = NiPoint3((std::min)(w.lo.x, p.x), (std::min)(w.lo.y, p.y), (std::min)(w.lo.z, p.z));
						w.hi = NiPoint3((std::max)(w.hi.x, p.x), (std::max)(w.hi.y, p.y), (std::max)(w.hi.z, p.z));
					}
				}
			}
			return;
		}
		if (NiNode* node = G::AsNode(a_obj))
			for (UInt16 i = 0; i < G::ChildCount(node); i++)
				SweepBones(G::Child(node, i), s, a_depth + 1);
	}

	void SceneSample()
	{
		const auto& openings = AimOpenings();
		// a scene only counts once a human woman is in it (the owner's test, 10-07: the first "scene" after the load
		// was two Diamond City men an AAF-side mod had marked busy, so his own cowgirl scene went unrecorded)
		if (!sceneOn) {
			bool woman = false;
			for (auto& e : actorEntries) {
				Actor* a = e.actor;
				if (a && G::Root(a) && AimSeesScene(a->formID) && !actorUtils::IsActorMale(a) &&
						(actorUtils::GetActorRaceEID(a) == "HumanRace" || actorUtils::IsServitron(a)))
					woman = true;
			}
			if (!woman)
				return;
		}
		bool anyone = false;
		for (auto& e : actorEntries) {
			Actor* a = e.actor;
			if (!a || !G::Root(a) || !AimSeesScene(a->formID))
				continue;
			anyone = true;
			auto& s = sceneSeen[a->formID];
			if (s.name.empty()) {
				s.name = G::RefName(a);
				s.man = actorUtils::IsActorMale(a);
				s.human = actorUtils::GetActorRaceEID(a) == "HumanRace";   // other races (Servitron) have no genitals of ours
				s.chain = s.man ? AimChainState(a) : -1;
			}
			s.frames++;
			if (sceneFrame % 3 == 0)
				SweepBones(G::Root(a), s, 0);
			if (s.man) {
				// in anything: an opening, a mouth or a gripping hand (an oral or a handjob scene is not a miss)
				const float d = AimDepth(a->formID);
				if (d > 0.0f || AimGripDepth(a->formID) > 0.0f)
					s.inside++;
				s.deepest = (std::max)(s.deepest, d);
			} else {
				for (const auto& o : openings)
					if (o.owner == a->formID && (o.kind == 0 || o.kind == 1)) {
						s.opening++;
						break;
					}
				// her vagina or anus, or her mouth (the owner, 10-07: oral is penetration too)
				if (AimReceived(a->formID) || AimOralDepth(a->formID) > 0.0f)
					s.received++;
			}
		}
		if (anyone && !sceneOn) {
			sceneOn = true;
			sceneStart = Clock::now();
		}
		sceneFrame++;
	}

	void SceneReport()
	{
		Report r;
		const std::time_t t = std::time(nullptr);
		std::tm tm{};
		localtime_s(&tm, &t);
		char when[32];
		std::strftime(when, sizeof(when), "%H:%M:%S", &tm);
		auto pct = [](int part, int whole) { return whole ? (100 * part + whole / 2) / whole : 0; };
		r.text << "\nDuring the first scene (" << when << ", watched " << kSceneWatch.count() << " s): the penis aim "
		       << (AimOn() ? "on" : "OFF") << "\n";
		bool womanOpen = false, manInside = false, manAimed = false;
		for (auto& [id, s] : sceneSeen) {
			char hex[16];
			_snprintf_s(hex, sizeof(hex), _TRUNCATE, "%08X", id);
			if (s.man) {
				r.text << "  " << hex << " " << s.name << " (man): penis chain "
				       << (s.chain >= 2 ? "aimed" : s.chain == 1 ? "NOT one bone after the next" : s.chain == 0 ? "MISSING" : "-")
				       << "; inside her (or a mouth or hand) " << pct(s.inside, s.frames) << "% of the time, deepest "
				       << s.deepest << " units\n";
				manInside |= s.inside > 0;
				manAimed |= s.chain >= 2;
			} else {
				r.text << "  " << hex << " " << s.name << " (woman): her openings found " << pct(s.opening, s.frames)
				       << "% of the time; something inside her (vagina, anus or mouth) " << pct(s.received, s.frames) << "%\n";
				womanOpen |= s.opening > 0;
				if (s.opening == 0 && s.human)
					r.Problem(s.name + "'s vagina and anus were not found during the scene.",
						"Her body has no Anatomy genitals there: she is clothed in the scene, or her FemaleBody.nif is not "
						"Anatomy's (another body mod wins it, or a BodySlide build of another body).");
			}
		}
		// skin bound to bones outside the skeleton: they stay where they were bound while the body moves, and the skin
		// weighted to them stretches into sheets (A-14's nailed parts; the women's check above names the breasts)
		for (auto& [id, s] : sceneSeen) {
			std::vector<std::string> loose;
			for (auto& [name, w] : s.bones)
				if (w.looseSamples * 5 >= w.samples && w.looseSamples > 0)   // held, not the moment AAF undresses
					loose.push_back(name + " (" + std::to_string(w.samples ? 100 * w.looseSamples / w.samples : 0) + "%)");
			if (loose.empty())
				continue;
			std::string list;
			for (size_t i = 0; i < loose.size() && i < 12; i++)
				list += (i ? ", " : "") + loose[i];
			r.text << "  " << s.name << ": skin bound to bones outside the skeleton (they stay behind when the body moves): "
			       << list << (loose.size() > 12 ? ", ..." : "") << "\n";
			r.Problem(s.name + "'s skin is bound to " + std::to_string(loose.size()) + " bone(s) the skeleton does not move (" +
					loose.front() + (loose.size() > 1 ? ", ..." : "") + ").",
				"Those parts stay where they were bound while the body moves and stretch into sheets in scenes. The body or "
				"outfit was made for another skeleton (a skeleton mod missing, or overridden), or the engine did not add "
				"Anatomy's own bones to this actor. Send this file.");
		}
		// skinned shapes with empty bone slots: their vertices weighted there are drawn toward nothing (sheets, spikes)
		for (auto& [id, s] : sceneSeen) {
			if (s.nullBones.empty())
				continue;
			std::string list;
			for (auto& [shape, n] : s.nullBones)
				list += (list.empty() ? "" : ", ") + shape;
			r.text << "  " << s.name << ": skinned shapes with empty bone slots: " << list << "\n";
			r.Problem(s.name + "'s " + s.nullBones.begin()->first + " is skinned to a bone that is not there.",
				"Its vertices weighted to it are drawn toward nothing and stretch into sheets or spikes. The mesh names a bone "
				"this actor's skeleton lacks; send this file.");
		}
		// bones swept off their place: the skin weighted to them tears into sheets ("wings", spikes)
		for (auto& [id, s] : sceneSeen) {
			std::vector<std::pair<float, std::string>> swept;
			for (auto& [name, w] : s.bones) {
				if (_stricmp(name.c_str(), "COM") == 0 || _stricmp(name.c_str(), "Root") == 0)
					continue;   // the whole body moving: the scene's placement, not a tear (names come in any case)
				const NiPoint3 d = w.hi - w.lo;
				const float range = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
				if (range >= kBoneSwept)
					swept.emplace_back(range, name);
			}
			if (swept.empty())
				continue;
			std::sort(swept.begin(), swept.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
			r.text << "  " << s.name << ": bones that moved off their place (their skin stretches with them):";
			for (size_t i = 0; i < swept.size() && i < 6; i++) {
				char buf[96];
				_snprintf_s(buf, sizeof(buf), _TRUNCATE, " %s %.1f", swept[i].second.c_str(), swept[i].first);
				r.text << buf << (i + 1 < swept.size() && i < 5 ? "," : "");
			}
			r.text << " units\n";
			if (swept.front().first >= kBoneFlung)
				r.Problem(s.name + "'s " + swept.front().second + " moved " + std::to_string((int)swept.front().first) +
					" units off its place during the scene.",
					"The skin weighted to it stretches into a sheet or a spike. A physics setting that moves that bone "
					"(Anatomy's, your own ocbp.ini, or another physics mod) flings it; send this file if you do not know which.");
		}
		if (AimOn() && manAimed && womanOpen && !manInside)
			r.Problem("In the first scene the penis never went into her (nor a mouth or hand).",
				"If this animation was meant to be penetrative: her openings were found and the aim was on, so the "
				"animation holds the penis too far from her for the "
				"aim to correct (it fixes small misses only), or a physics preset that is not Anatomy's (see 'Physics "
				"preset' above) keeps her closed. Try another animation; if none enters, send this file.");
		r.text << (r.problems.empty() ? "  Nothing wrong seen in the scene.\n"
		                              : "  " + std::to_string(r.problems.size()) + " problem(s) seen in the scene.\n");
		if (auto dir = rdlog::log_directory()) {
			*dir /= "Anatomy_Health.txt"sv;
			std::ofstream out(*dir, std::ios::binary | std::ios::app);
			out << r.text.str();
		}
		rdlog::info("health: the first scene: {} problem(s), {} actor(s) watched", r.problems.size(), sceneSeen.size());
	}

	void SceneTick()
	{
		if (!sceneArmed || armed)          // after the load's own report, once per load
			return;
		SceneSample();
		if (sceneOn && Clock::now() - sceneStart >= kSceneWatch) {
			sceneArmed = false;
			SceneReport();
		}
	}
}

namespace Health
{
	void OnGameLoaded()
	{
		armed = true;
		confirming = false;
		frames = 0;
		loadedAt = Clock::now();
		sceneArmed = true;
		sceneOn = false;
		sceneSeen.clear();
		sceneFrame = 0;
	}

	void Tick()
	{
		try {
			SceneTick();
		} catch (const std::exception& e) {
			sceneArmed = false;
			rdlog::warn("health: the scene check stopped: {}", e.what());
		}
		if (!armed || ++frames < kMinFrames || Clock::now() - loadedAt < kWait)
			return;
		armed = false;
		try {
			Run();
		} catch (const std::exception& e) {
			rdlog::warn("health: the check stopped: {}", e.what());
		}
	}
}
