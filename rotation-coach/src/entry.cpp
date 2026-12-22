// Rotation Coach - a Raidcore Nexus addon that shows which skill to press next.
//
// It only *displays* the rotation. It never presses keys or sends input to the game.
// "What did the player just cast" comes from three passive sources:
//   1. ArcDPS combat events relayed by the "ArcDPS Integration" Nexus addon
//   2. Skill-begin events from the RealTime API addon (if installed)
//   3. The player's own key presses, for skills that leave no combat event

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "nexus/Nexus.h"
#include "mumble/Mumble.h"
#include "arcdps/ArcDPS.h"
#include "rtapi/RTAPI.hpp"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"

#include "rotation.h"
#include "default_rotation.inc" // generated: kDefaultRotation[]

using json = nlohmann::json;
namespace fs = std::filesystem;

#define ADDON_NAME "Rotation Coach"
#define ADDON_DIR  "RotationCoach"
#define LOG_CH     "RotationCoach"

#define KB_TOGGLE "KB_ROTACOACH_TOGGLE"
#define KB_RESET  "KB_ROTACOACH_RESET"
#define KB_SKIP   "KB_ROTACOACH_SKIP"
#define KB_BACK   "KB_ROTACOACH_BACK"
#define KB_LOCK   "KB_ROTACOACH_LOCK"

#define EV_ARC_LOCAL "EV_ARCDPS_COMBATEVENT_LOCAL_RAW"
#define EV_ARC_SQUAD "EV_ARCDPS_COMBATEVENT_SQUAD_RAW"

// Payload of the EV_ARCDPS_COMBATEVENT_* events (defined by the ArcDPS Integration addon).
struct EvCombatData
{
	ArcDPS::CombatEvent* ev;
	ArcDPS::AgentShort*  src;
	ArcDPS::AgentShort*  dst;
	char*                skillname;
	uint64_t             id;
	uint64_t             revision;
};

///----------------------------------------------------------------------------------------------------
/// Globals
///----------------------------------------------------------------------------------------------------
static AddonDefinition_t AddonDef{};
static AddonAPI_t*       APIDefs    = nullptr;
static NexusLinkData_t*  NexusLink  = nullptr;
static Mumble::Data*     MumbleLink = nullptr;
static Mumble::Identity* MumbleId   = nullptr;

static const char* const kSlots[]       = { "w1", "w2", "w3", "w4", "w5", "heal", "util1", "util2", "util3", "elite", "f1", "f2", "f3", "f4", "swap" };
static const char* const kSlotLabels[]  = { "Weapon 1", "Weapon 2", "Weapon 3", "Weapon 4", "Weapon 5", "Heal", "Utility 1", "Utility 2", "Utility 3", "Elite", "Profession 1 (F1)", "Profession 2 (F2)", "Profession 3 (F3)", "Profession 4 (F4)", "Weapon swap" };
static const char* const kDefaultKeys[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "F1", "F2", "F3", "F4", "`" };
static const int         kSlotCount     = sizeof(kSlots) / sizeof(kSlots[0]);

struct Settings_t
{
	bool        Enabled          = true;
	bool        Locked           = false;
	bool        OnlyMatchingSpec = true;
	bool        HideOutOfCombat  = false;
	bool        ShowPrevious     = true;
	bool        ShowText         = true;
	bool        ShowKeys         = true;
	bool        KeyAdvance       = true;
	bool        LogBuffs         = false;
	float       Scale            = 1.0f;
	float       BackgroundAlpha  = 0.35f;
	int         Upcoming         = 4;
	int         Lookahead        = 4;
	float       ResetDelay       = 4.0f;
	std::string RotationFile;    // empty = pick automatically by profession / specialization
	char        Keys[kSlotCount][32];
};
static Settings_t Settings;
static bool       SettingsDirty   = false;
static uint64_t   SettingsDirtyAt = 0;

struct KeyBind_t
{
	UINT Vk    = 0;   // virtual key, or VK_MBUTTON / VK_XBUTTON1 / VK_XBUTTON2 for mouse
	bool Shift = false, Ctrl = false, Alt = false;
};
static KeyBind_t ParsedKeys[kSlotCount];

struct LogEntry
{
	uint64_t    Time;
	const char* Source;
	const char* Kind;
	uint32_t    Id;
	std::string Name;
	rc::Match   Result;
	int         Count;
};

// Everything below Mutex is touched by event callbacks (other threads) and by the render thread.
static std::mutex                Mutex;
static rc::Engine                Engine;
static std::vector<rc::Rotation> Rotations;
static int                       ActiveRotation = -1;
static std::deque<LogEntry>      EventLog;
static uint64_t                  ArcEventsSeen  = 0;
static uint64_t                  RtEventsSeen   = 0;
static uint32_t                  RtSelfId       = 0;
static std::map<uint32_t, std::string> RtSkillNames;

static std::vector<std::string>  LoadErrors;
static bool                      ShowLogWindow  = false;
static bool                      InCombat       = false;
static uint64_t                  LastCombatMs   = 0;
static uint32_t                  LastProf = 0, LastSpec = 0;
static bool                      ReselectRotation = true;

struct IconTex { Texture_t* Tex = nullptr; uint64_t LastTry = 0; };
static std::map<std::string, IconTex> Icons;

static uint64_t Now() { return GetTickCount64(); }

static void Log(ELogLevel aLevel, const std::string& aMsg)
{
	if (APIDefs) { APIDefs->Log(aLevel, LOG_CH, aMsg.c_str()); }
}

///----------------------------------------------------------------------------------------------------
/// Key parsing
///----------------------------------------------------------------------------------------------------
static std::string Upper(std::string aStr)
{
	for (char& c : aStr) { c = (char)toupper((unsigned char)c); }
	return aStr;
}

static KeyBind_t ParseKey(const char* aText)
{
	KeyBind_t kb;
	std::string rest = aText ? aText : "";
	rest.erase(std::remove(rest.begin(), rest.end(), ' '), rest.end());

	// modifiers: "Shift+", "Ctrl+", "Alt+" in any order (a trailing lone "+" is the key itself)
	for (;;)
	{
		std::string up = Upper(rest);
		if (up.rfind("SHIFT+", 0) == 0 && rest.size() > 6)     { kb.Shift = true; rest = rest.substr(6); }
		else if (up.rfind("CTRL+", 0) == 0 && rest.size() > 5) { kb.Ctrl  = true; rest = rest.substr(5); }
		else if (up.rfind("ALT+", 0) == 0 && rest.size() > 4)  { kb.Alt   = true; rest = rest.substr(4); }
		else { break; }
	}

	std::string up = Upper(rest);
	if (up.empty()) { return kb; }

	if (up.size() == 1)
	{
		char c = up[0];
		if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) { kb.Vk = (UINT)c; }
		else
		{
			SHORT scan = VkKeyScanA(rest[0]); // layout aware: `, -, =, [, ], ...
			if (scan != -1) { kb.Vk = (UINT)(scan & 0xFF); }
		}
		return kb;
	}

	if (up[0] == 'F' && up.size() <= 3)
	{
		int n = atoi(up.c_str() + 1);
		if (n >= 1 && n <= 24) { kb.Vk = VK_F1 + (n - 1); return kb; }
	}
	if (up.rfind("NUM", 0) == 0 && up.size() == 4 && up[3] >= '0' && up[3] <= '9') { kb.Vk = VK_NUMPAD0 + (up[3] - '0'); return kb; }

	static const struct { const char* Name; UINT Vk; } named[] = {
		{ "SPACE", VK_SPACE }, { "TAB", VK_TAB }, { "CAPS", VK_CAPITAL }, { "CAPSLOCK", VK_CAPITAL },
		{ "ENTER", VK_RETURN }, { "BACKSPACE", VK_BACK }, { "INSERT", VK_INSERT }, { "DELETE", VK_DELETE },
		{ "HOME", VK_HOME }, { "END", VK_END }, { "PGUP", VK_PRIOR }, { "PGDN", VK_NEXT },
		{ "UP", VK_UP }, { "DOWN", VK_DOWN }, { "LEFT", VK_LEFT }, { "RIGHT", VK_RIGHT },
		{ "MMB", VK_MBUTTON }, { "MOUSE3", VK_MBUTTON }, { "MOUSE4", VK_XBUTTON1 }, { "MOUSE5", VK_XBUTTON2 },
		{ "M3", VK_MBUTTON }, { "M4", VK_XBUTTON1 }, { "M5", VK_XBUTTON2 },
	};
	for (const auto& n : named)
	{
		if (up == n.Name) { kb.Vk = n.Vk; return kb; }
	}
	return kb;
}

static void ReparseKeys()
{
	for (int i = 0; i < kSlotCount; i++) { ParsedKeys[i] = ParseKey(Settings.Keys[i]); }
}

static const char* KeyLabelForSlot(const std::string& aSlot)
{
	for (int i = 0; i < kSlotCount; i++)
	{
		if (aSlot == kSlots[i]) { return Settings.Keys[i]; }
	}
	return "";
}

///----------------------------------------------------------------------------------------------------
/// Settings
///----------------------------------------------------------------------------------------------------
static fs::path AddonDir()
{
	const char* dir = APIDefs ? APIDefs->Paths_GetAddonDirectory(ADDON_DIR) : nullptr;
	return dir ? fs::path(dir) : fs::path("addons") / ADDON_DIR;
}

static void ResetKeysToDefault()
{
	for (int i = 0; i < kSlotCount; i++) { snprintf(Settings.Keys[i], sizeof(Settings.Keys[i]), "%s", kDefaultKeys[i]); }
}

static void LoadSettings()
{
	ResetKeysToDefault();
	try
	{
		std::ifstream file(AddonDir() / "settings.json");
		if (file)
		{
			json j = json::parse(file, nullptr, true, true);
			Settings.Enabled          = j.value("enabled", Settings.Enabled);
			Settings.Locked           = j.value("locked", Settings.Locked);
			Settings.OnlyMatchingSpec = j.value("only_matching_spec", Settings.OnlyMatchingSpec);
			Settings.HideOutOfCombat  = j.value("hide_out_of_combat", Settings.HideOutOfCombat);
			Settings.ShowPrevious     = j.value("show_previous", Settings.ShowPrevious);
			Settings.ShowText         = j.value("show_text", Settings.ShowText);
			Settings.ShowKeys         = j.value("show_keys", Settings.ShowKeys);
			Settings.KeyAdvance       = j.value("key_advance", Settings.KeyAdvance);
			Settings.LogBuffs         = j.value("log_buffs", Settings.LogBuffs);
			Settings.Scale            = j.value("scale", Settings.Scale);
			Settings.BackgroundAlpha  = j.value("background_alpha", Settings.BackgroundAlpha);
			Settings.Upcoming         = j.value("upcoming", Settings.Upcoming);
			Settings.Lookahead        = j.value("lookahead", Settings.Lookahead);
			Settings.ResetDelay       = j.value("reset_delay", Settings.ResetDelay);
			Settings.RotationFile     = j.value("rotation_file", Settings.RotationFile);
			if (j.contains("keys") && j["keys"].is_object())
			{
				for (int i = 0; i < kSlotCount; i++)
				{
					std::string key = j["keys"].value(kSlots[i], std::string(Settings.Keys[i]));
					snprintf(Settings.Keys[i], sizeof(Settings.Keys[i]), "%s", key.c_str());
				}
			}
		}
	}
	catch (const std::exception& e)
	{
		Log(LOGL_WARNING, std::string("Could not read settings.json: ") + e.what());
	}
	Settings.Scale     = std::clamp(Settings.Scale, 0.5f, 3.0f);
	Settings.Upcoming  = std::clamp(Settings.Upcoming, 0, 10);
	Settings.Lookahead = std::clamp(Settings.Lookahead, 0, 8);
	ReparseKeys();
}

static void SaveSettings()
{
	try
	{
		json j;
		j["enabled"]            = Settings.Enabled;
		j["locked"]             = Settings.Locked;
		j["only_matching_spec"] = Settings.OnlyMatchingSpec;
		j["hide_out_of_combat"] = Settings.HideOutOfCombat;
		j["show_previous"]      = Settings.ShowPrevious;
		j["show_text"]          = Settings.ShowText;
		j["show_keys"]          = Settings.ShowKeys;
		j["key_advance"]        = Settings.KeyAdvance;
		j["log_buffs"]          = Settings.LogBuffs;
		j["scale"]              = Settings.Scale;
		j["background_alpha"]   = Settings.BackgroundAlpha;
		j["upcoming"]           = Settings.Upcoming;
		j["lookahead"]          = Settings.Lookahead;
		j["reset_delay"]        = Settings.ResetDelay;
		j["rotation_file"]      = Settings.RotationFile;
		for (int i = 0; i < kSlotCount; i++) { j["keys"][kSlots[i]] = Settings.Keys[i]; }

		std::error_code ec;
		fs::create_directories(AddonDir(), ec);
		std::ofstream file(AddonDir() / "settings.json", std::ios::trunc);
		file << j.dump(2);
	}
	catch (const std::exception& e)
	{
		Log(LOGL_WARNING, std::string("Could not write settings.json: ") + e.what());
	}
	SettingsDirty = false;
}

static void MarkDirty()
{
	SettingsDirty   = true;
	SettingsDirtyAt = Now();
}

///----------------------------------------------------------------------------------------------------
/// Rotations
///----------------------------------------------------------------------------------------------------
static void WriteDefaultRotation(bool aOverwrite)
{
	std::error_code ec;
	fs::path dir = AddonDir() / "rotations";
	fs::create_directories(dir, ec);
	fs::path file = dir / "power_luminary.json";
	if (!aOverwrite && fs::exists(file, ec)) { return; }
	std::ofstream out(file, std::ios::binary | std::ios::trunc);
	out.write((const char*)kDefaultRotation, sizeof(kDefaultRotation));
}

// Caller must hold Mutex.
static void LoadRotationsLocked()
{
	Engine.SetRotation(nullptr);
	ActiveRotation = -1;
	Rotations.clear();
	LoadErrors.clear();

	std::error_code ec;
	std::vector<fs::path> files;
	for (const auto& entry : fs::directory_iterator(AddonDir() / "rotations", ec))
	{
		if (entry.path().extension() == ".json") { files.push_back(entry.path()); }
	}
	std::sort(files.begin(), files.end());

	for (const fs::path& path : files)
	{
		std::ifstream in(path, std::ios::binary);
		std::stringstream buffer;
		buffer << in.rdbuf();

		rc::Rotation rot;
		std::string  err;
		if (rot.Parse(buffer.str(), err))
		{
			rot.File = path.filename().string();
			Rotations.push_back(std::move(rot));
		}
		else
		{
			LoadErrors.push_back(path.filename().string() + ": " + err);
			Log(LOGL_WARNING, "Rotation " + path.filename().string() + " failed to load: " + err);
		}
	}
	ReselectRotation = true;
}

// Caller must hold Mutex.
static void SelectRotationLocked(uint32_t aProf, uint32_t aSpec)
{
	int pick = -1;
	if (!Settings.RotationFile.empty())
	{
		for (size_t i = 0; i < Rotations.size(); i++)
		{
			if (Rotations[i].File == Settings.RotationFile) { pick = (int)i; break; }
		}
	}
	else
	{
		for (size_t i = 0; i < Rotations.size(); i++)
		{
			if (Rotations[i].Profession == aProf && Rotations[i].Specialization == aSpec) { pick = (int)i; break; }
		}
	}

	if (pick != ActiveRotation)
	{
		ActiveRotation = pick;
		Engine.SetRotation(pick >= 0 ? &Rotations[pick] : nullptr);
	}
	Engine.Lookahead = Settings.Lookahead;
}

///----------------------------------------------------------------------------------------------------
/// Cast detection
///----------------------------------------------------------------------------------------------------
static void PushLog(const char* aSource, const char* aKind, uint32_t aId, const char* aName, rc::Match aResult)
{
	if (!EventLog.empty())
	{
		LogEntry& last = EventLog.back();
		if (last.Id == aId && last.Source == aSource && last.Kind == aKind && last.Result == aResult)
		{
			last.Count++;
			last.Time = Now();
			return;
		}
	}
	EventLog.push_back(LogEntry{ Now(), aSource, aKind, aId, aName ? aName : "", aResult, 1 });
	if (EventLog.size() > 300) { EventLog.pop_front(); }
}

static void FeedCombat(const char* aSource, const char* aKind, uint32_t aId, const char* aName, bool aIsBuff)
{
	std::lock_guard<std::mutex> lock(Mutex);
	rc::Match result = Engine.OnCombat(aId, Now());
	if (aIsBuff && result == rc::Match::None && !Settings.LogBuffs) { return; }
	PushLog(aSource, aKind, aId, aName, result);
}

static void OnArcEvent(void* aArgs, const char* aSource)
{
	EvCombatData* data = (EvCombatData*)aArgs;
	if (!data || !data->ev || !data->src || !data->src->IsSelf) { return; }
	ArcDPS::CombatEvent* ev = data->ev;
	ArcEventsSeen++;

	if (ev->IsStatechange)
	{
		if (ev->IsStatechange == ArcDPS::CBTS_WEAPSWAP) { FeedCombat(aSource, "swap", rc::ID_WEAPON_SWAP, "Weapon Swap", false); }
		return;
	}
	if (ev->IsActivation)
	{
		if (ev->IsActivation == ArcDPS::ACTV_START) { FeedCombat(aSource, "cast", ev->SkillID, data->skillname, false); }
		return;
	}
	if (ev->IsBuffRemove) { return; }
	if (ev->Buff)
	{
		if (ev->BuffDamage) { return; } // condition tick
		FeedCombat(aSource, "buff", ev->SkillID, data->skillname, true);
		return;
	}
	FeedCombat(aSource, "hit", ev->SkillID, data->skillname, false);
}

static void OnArcLocal(void* aArgs) { OnArcEvent(aArgs, "arc-local"); }
static void OnArcSquad(void* aArgs) { OnArcEvent(aArgs, "arc-area"); }

static void OnRtAgent(void* aArgs)
{
	RTAPI::CombatAgent* agent = (RTAPI::CombatAgent*)aArgs;
	if (!agent || !agent->IsSelf) { return; }
	std::lock_guard<std::mutex> lock(Mutex);
	RtSelfId = agent->ID;
}

static void OnRtAgentRemoved(void* aArgs)
{
	RTAPI::CombatAgent* agent = (RTAPI::CombatAgent*)aArgs;
	if (!agent) { return; }
	std::lock_guard<std::mutex> lock(Mutex);
	if (agent->ID == RtSelfId) { RtSelfId = 0; }
}

static void OnRtSkill(void* aArgs)
{
	RTAPI::CombatSkill* skill = (RTAPI::CombatSkill*)aArgs;
	if (!skill) { return; }
	std::lock_guard<std::mutex> lock(Mutex);
	if (RtSkillNames.size() > 4000) { RtSkillNames.clear(); }
	RtSkillNames[skill->ID] = std::string(skill->Name, strnlen(skill->Name, sizeof(skill->Name)));
}

static void OnRtSkillBegin(void* aArgs)
{
	RTAPI::CombatEvent* ev = (RTAPI::CombatEvent*)aArgs;
	if (!ev || !ev->SkillID) { return; }

	std::string name;
	{
		std::lock_guard<std::mutex> lock(Mutex);
		if (!RtSelfId || ev->SourceID != RtSelfId) { return; }
		RtEventsSeen++;
		auto it = RtSkillNames.find(ev->SkillID);
		if (it != RtSkillNames.end()) { name = it->second; }
	}
	FeedCombat("rtapi", "cast", ev->SkillID, name.c_str(), false);
}

static bool ModifiersMatch(const KeyBind_t& aBind)
{
	bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
	bool ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
	bool alt   = (GetKeyState(VK_MENU) & 0x8000) != 0;
	return shift == aBind.Shift && ctrl == aBind.Ctrl && alt == aBind.Alt;
}

// Purely observes input. Returning non-zero tells Nexus "not consumed", so the game still gets every message.
static UINT OnWndProc(HWND, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
	UINT vk = 0;
	switch (uMsg)
	{
		case WM_KEYDOWN:
		case WM_SYSKEYDOWN:
			if (lParam & (1 << 30)) { return 1; } // auto-repeat while held
			vk = (UINT)wParam;
			break;
		case WM_MBUTTONDOWN:
			vk = VK_MBUTTON;
			break;
		case WM_XBUTTONDOWN:
			vk = GET_XBUTTON_WPARAM(wParam) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2;
			break;
		default:
			return 1;
	}

	if (!Settings.Enabled || !Settings.KeyAdvance || !InCombat || !MumbleLink) { return 1; }
	if (MumbleLink->Context.IsTextboxFocused || MumbleLink->Context.IsMapOpen) { return 1; }

	for (int i = 0; i < kSlotCount; i++)
	{
		if (ParsedKeys[i].Vk != vk || !ModifiersMatch(ParsedKeys[i])) { continue; }

		std::lock_guard<std::mutex> lock(Mutex);
		rc::Match result = Engine.OnKey(kSlots[i], Now());
		if (result != rc::Match::None) { PushLog("key", "press", 0, kSlotLabels[i], result); }
	}
	return 1;
}

///----------------------------------------------------------------------------------------------------
/// Keybinds (Nexus input binds)
///----------------------------------------------------------------------------------------------------
static void OnInputBind(const char* aIdentifier, bool aIsRelease)
{
	if (aIsRelease || !aIdentifier) { return; }
	std::string id = aIdentifier;

	if (id == KB_TOGGLE)    { Settings.Enabled = !Settings.Enabled; MarkDirty(); }
	else if (id == KB_LOCK) { Settings.Locked = !Settings.Locked; MarkDirty(); }
	else
	{
		std::lock_guard<std::mutex> lock(Mutex);
		if (id == KB_RESET)     { Engine.Reset(); }
		else if (id == KB_SKIP) { Engine.Skip(Now()); }
		else if (id == KB_BACK) { Engine.Back(Now()); }
	}
}

///----------------------------------------------------------------------------------------------------
/// Drawing
///----------------------------------------------------------------------------------------------------
static ImU32 SetColor(const std::string& aSet, float aAlpha)
{
	ImVec4 c(0.75f, 0.75f, 0.75f, aAlpha);
	if (aSet == "gs")           { c = ImVec4(0.35f, 0.68f, 1.00f, aAlpha); }
	else if (aSet == "hammer")  { c = ImVec4(1.00f, 0.58f, 0.20f, aAlpha); }
	else if (aSet == "forge")   { c = ImVec4(1.00f, 0.86f, 0.30f, aAlpha); }
	else if (aSet == "instant") { c = ImVec4(0.78f, 0.52f, 1.00f, aAlpha); }
	else if (aSet == "swap")    { c = ImVec4(0.92f, 0.92f, 0.92f, aAlpha); }
	else if (!aSet.empty())
	{
		// stable colour for sets this addon does not know about
		uint32_t h = 2166136261u;
		for (char ch : aSet) { h = (h ^ (uint8_t)ch) * 16777619u; }
		ImGui::ColorConvertHSVtoRGB((h % 360) / 360.0f, 0.55f, 1.0f, c.x, c.y, c.z);
	}
	return ImGui::ColorConvertFloat4ToU32(c);
}

static Texture_t* GetIcon(const std::string& aIcon)
{
	if (aIcon.empty() || !APIDefs) { return nullptr; }
	IconTex& icon = Icons[aIcon];
	if (icon.Tex && icon.Tex->Resource) { return icon.Tex; }

	uint64_t now = Now();
	if (now - icon.LastTry < 500) { return nullptr; }
	icon.LastTry = now;

	std::string id       = "ROTACOACH_" + aIcon;
	std::string endpoint = "/file/" + aIcon;
	icon.Tex = APIDefs->Textures_GetOrCreateFromURL(id.c_str(), "https://render.guildwars2.com", endpoint.c_str());
	return (icon.Tex && icon.Tex->Resource) ? icon.Tex : nullptr;
}

static void OutlinedText(ImDrawList* aDl, float aSize, ImVec2 aPos, ImU32 aCol, const char* aText, float aAlpha)
{
	ImFont* font   = ImGui::GetFont();
	ImU32   shadow = IM_COL32(0, 0, 0, (int)(230 * aAlpha));
	float   o      = std::max(1.0f, aSize / 14.0f);
	aDl->AddText(font, aSize, ImVec2(aPos.x - o, aPos.y), shadow, aText);
	aDl->AddText(font, aSize, ImVec2(aPos.x + o, aPos.y), shadow, aText);
	aDl->AddText(font, aSize, ImVec2(aPos.x, aPos.y - o), shadow, aText);
	aDl->AddText(font, aSize, ImVec2(aPos.x, aPos.y + o), shadow, aText);
	aDl->AddText(font, aSize, aPos, aCol, aText);
}

struct IconStyle
{
	float Alpha     = 1.0f;
	float Border    = 2.0f;
	bool  ShowKey   = true;
	bool  Optional  = false;
	bool  Done      = false;
};

static void DrawSkill(ImDrawList* aDl, const rc::Skill& aSkill, ImVec2 aPos, float aSize, const IconStyle& aStyle)
{
	ImVec2 max(aPos.x + aSize, aPos.y + aSize);
	float  rounding = aSize * 0.10f;
	float  alpha    = aStyle.Done ? aStyle.Alpha * 0.45f : aStyle.Alpha;
	ImU32  tint     = IM_COL32(255, 255, 255, (int)(255 * alpha));

	Texture_t* tex = GetIcon(aSkill.Icon);
	if (tex)
	{
		// trim the dark frame that is baked into GW2 skill icons
		aDl->AddImageRounded((ImTextureID)tex->Resource, aPos, max, ImVec2(0.07f, 0.07f), ImVec2(0.93f, 0.93f), tint, rounding);
	}
	else
	{
		aDl->AddRectFilled(aPos, max, IM_COL32(20, 22, 28, (int)(220 * alpha)), rounding);
		std::string label = aSkill.Set == "swap" ? "SWAP" : aSkill.Name.substr(0, 4);
		float  fontSize = aSize * 0.30f;
		ImVec2 size     = ImGui::GetFont()->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label.c_str());
		aDl->AddText(ImGui::GetFont(), fontSize, ImVec2(aPos.x + (aSize - size.x) * 0.5f, aPos.y + (aSize - size.y) * 0.5f),
					 SetColor(aSkill.Set, alpha), label.c_str());
	}

	aDl->AddRect(aPos, max, SetColor(aSkill.Set, alpha), rounding, ImDrawCornerFlags_All, aStyle.Border);

	if (aStyle.ShowKey && Settings.ShowKeys)
	{
		const char* key = KeyLabelForSlot(aSkill.Slot);
		if (key && key[0])
		{
			float fontSize = std::max(11.0f, aSize * 0.34f);
			OutlinedText(aDl, fontSize, ImVec2(aPos.x + aSize * 0.08f, aPos.y + aSize * 0.03f), tint, key, alpha);
		}
	}

	if (aStyle.Optional)
	{
		float fontSize = std::max(10.0f, aSize * 0.30f);
		OutlinedText(aDl, fontSize, ImVec2(max.x - fontSize * 0.75f, max.y - fontSize * 1.1f),
					 IM_COL32(255, 220, 120, (int)(255 * alpha)), "?", alpha);
	}

	if (aStyle.Done)
	{
		ImU32 green = IM_COL32(110, 255, 130, (int)(255 * aStyle.Alpha));
		float t     = std::max(2.0f, aSize * 0.09f);
		aDl->AddLine(ImVec2(aPos.x + aSize * 0.22f, aPos.y + aSize * 0.55f), ImVec2(aPos.x + aSize * 0.42f, aPos.y + aSize * 0.75f), green, t);
		aDl->AddLine(ImVec2(aPos.x + aSize * 0.42f, aPos.y + aSize * 0.75f), ImVec2(aPos.x + aSize * 0.80f, aPos.y + aSize * 0.28f), green, t);
	}
}

static void RenderOverlay()
{
	std::lock_guard<std::mutex> lock(Mutex);
	const rc::Rotation* rot = Engine.GetRotation();
	if (!rot) { return; }

	const float scale = Settings.Scale * (NexusLink && NexusLink->Scaling > 0.1f ? NexusLink->Scaling : 1.0f);
	const float big   = 64.0f * scale;
	const float small = 44.0f * scale;
	const float inst  = 30.0f * scale;
	const float gap   = 7.0f * scale;
	const uint64_t now = Now();

	ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoScrollbar |
							 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
	if (Settings.Locked) { flags |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove; }

	ImGuiIO& io = ImGui::GetIO();
	ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.62f), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.0f));
	ImGui::SetNextWindowBgAlpha(Settings.Locked ? Settings.BackgroundAlpha : std::max(Settings.BackgroundAlpha, 0.55f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, Settings.Locked ? 0.0f : 1.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(gap, gap));

	if (ImGui::Begin("Rotation Coach##overlay", nullptr, flags))
	{
		ImDrawList* dl     = ImGui::GetWindowDrawList();
		ImVec2      origin = ImGui::GetCursorScreenPos();
		size_t      pos    = Engine.Position();

		// columns: [previous] [CURRENT] [next] [next] ...
		struct Column { size_t Pos; const rc::Step* Step; float Icon; float Width; int Kind; };
		std::vector<Column> columns;
		auto addColumn = [&](size_t aPos, int aKind)
		{
			const rc::Step* step = Engine.StepAt(aPos);
			if (!step) { return; }
			float icon      = aKind == 0 ? big : small;
			float instSize  = aKind == 0 ? inst : inst * 0.72f;
			float withWidth = step->With.empty() ? 0.0f : step->With.size() * instSize + (step->With.size() - 1) * gap * 0.5f;
			columns.push_back(Column{ aPos, step, icon, std::max(icon, withWidth), aKind });
		};
		if (Settings.ShowPrevious && pos > 0) { addColumn(pos - 1, -1); }
		addColumn(pos, 0);
		for (int i = 1; i <= Settings.Upcoming; i++) { addColumn(pos + i, 1); }

		float x = origin.x;
		float instRowY = origin.y + big + gap * 0.7f;
		bool  anyWith  = false;

		for (const Column& col : columns)
		{
			const rc::Skill& skill = rot->Skills[col.Step->Skill];
			IconStyle style;
			style.Optional = col.Step->Optional;
			style.Alpha    = col.Kind < 0 ? 0.30f : col.Kind == 0 ? 1.0f : 0.80f;
			style.Border   = col.Kind == 0 ? 3.0f * scale : 1.5f * scale;

			if (col.Kind == 0)
			{
				// short pulse whenever the rotation moves forward
				uint64_t since = now - Engine.LastAdvanceMs();
				if (Engine.LastAdvanceMs() && since < 300) { style.Border += (1.0f - since / 300.0f) * 4.0f * scale; }
			}

			ImVec2 iconPos(x + (col.Width - col.Icon) * 0.5f, origin.y + (big - col.Icon) * 0.5f);
			DrawSkill(dl, skill, iconPos, col.Icon, style);

			if (!col.Step->With.empty())
			{
				anyWith = true;
				float instSize  = col.Kind == 0 ? inst : inst * 0.72f;
				float withWidth = col.Step->With.size() * instSize + (col.Step->With.size() - 1) * gap * 0.5f;
				float wx        = x + (col.Width - withWidth) * 0.5f;
				for (size_t w = 0; w < col.Step->With.size(); w++)
				{
					IconStyle wstyle;
					wstyle.Alpha  = style.Alpha;
					wstyle.Border = 1.5f * scale;
					wstyle.Done   = Engine.IsWithDone(col.Pos, w);
					DrawSkill(dl, rot->Skills[col.Step->With[w]], ImVec2(wx, instRowY), instSize, wstyle);
					wx += instSize + gap * 0.5f;
				}
			}
			x += col.Width + gap;
		}

		float width  = std::max(x - gap - origin.x, big);
		float height = big + (anyWith ? gap * 0.7f + inst : 0.0f);
		ImGui::Dummy(ImVec2(width, height));

		const rc::Step* current = Engine.StepAt(pos);
		if (!current)
		{
			ImGui::TextDisabled("Rotation complete");
		}
		else if (Settings.ShowText)
		{
			const rc::Skill& skill = rot->Skills[current->Skill];
			const char*      key   = KeyLabelForSlot(skill.Slot);
			ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(SetColor(skill.Set, 1.0f)));
			if (key[0]) { ImGui::Text("[%s] %s", key, skill.Name.c_str()); }
			else        { ImGui::TextUnformatted(skill.Name.c_str()); }
			ImGui::PopStyleColor();

			std::string extra;
			for (size_t w = 0; w < current->With.size(); w++)
			{
				const rc::Skill& ws   = rot->Skills[current->With[w]];
				const char*      wkey = KeyLabelForSlot(ws.Slot);
				extra += std::string(extra.empty() ? "+ " : " + ") + (wkey[0] ? std::string("[") + wkey + "] " : "") + ws.Name;
			}
			if (!extra.empty()) { ImGui::TextUnformatted(extra.c_str()); }
			if (!current->Note.empty()) { ImGui::TextDisabled("%s", current->Note.c_str()); }
		}

		if (!Settings.Locked) { ImGui::TextDisabled("Drag to move - lock it in the addon options"); }
	}
	ImGui::End();
	ImGui::PopStyleVar(2);
}

static const char* MatchLabel(rc::Match aMatch)
{
	switch (aMatch)
	{
		case rc::Match::Advanced:  return "advanced";
		case rc::Match::Instant:   return "instant ok";
		case rc::Match::Duplicate: return "repeat";
		default:                   return "-";
	}
}

static void RenderLogWindow()
{
	if (!ShowLogWindow) { return; }
	ImGui::SetNextWindowSize(ImVec2(560, 360), ImGuiCond_FirstUseEver);
	if (ImGui::Begin("Rotation Coach - Event Log", &ShowLogWindow, ImGuiWindowFlags_NoCollapse))
	{
		std::lock_guard<std::mutex> lock(Mutex);
		ImGui::TextWrapped("Everything the addon sees you do, newest first. If a skill you cast shows '-' in the Result column, "
						   "add its ID to that skill's \"ids\" list in the rotation file.");
		if (ImGui::Checkbox("Also list buff applications", &Settings.LogBuffs)) { MarkDirty(); }
		ImGui::SameLine();
		if (ImGui::Button("Clear")) { EventLog.clear(); }
		ImGui::Separator();

		ImGui::BeginChild("##log");
		ImGui::Columns(6, "##logcols");
		ImGui::Text("Age");    ImGui::NextColumn();
		ImGui::Text("Source"); ImGui::NextColumn();
		ImGui::Text("Kind");   ImGui::NextColumn();
		ImGui::Text("ID");     ImGui::NextColumn();
		ImGui::Text("Skill");  ImGui::NextColumn();
		ImGui::Text("Result"); ImGui::NextColumn();
		ImGui::Separator();

		uint64_t now = Now();
		for (auto it = EventLog.rbegin(); it != EventLog.rend(); ++it)
		{
			ImGui::Text("%.1fs", (now - it->Time) / 1000.0f); ImGui::NextColumn();
			ImGui::TextUnformatted(it->Source);               ImGui::NextColumn();
			ImGui::TextUnformatted(it->Kind);                 ImGui::NextColumn();
			if (it->Id == rc::ID_WEAPON_SWAP) { ImGui::TextUnformatted("weapon_swap"); }
			else if (it->Id)                  { ImGui::Text("%u", it->Id); }
			else                              { ImGui::TextUnformatted(""); }
			ImGui::NextColumn();
			if (it->Count > 1) { ImGui::Text("%s x%d", it->Name.c_str(), it->Count); }
			else               { ImGui::TextUnformatted(it->Name.c_str()); }
			ImGui::NextColumn();
			ImGui::TextUnformatted(MatchLabel(it->Result));   ImGui::NextColumn();
		}
		ImGui::Columns(1);
		ImGui::EndChild();
	}
	ImGui::End();
}

static void AddonRender()
{
	uint64_t now = Now();
	if (SettingsDirty && now - SettingsDirtyAt > 1500) { SaveSettings(); }

	uint32_t prof = MumbleId ? (uint32_t)MumbleId->Profession : 0;
	uint32_t spec = MumbleId ? MumbleId->Specialization : 0;
	InCombat = MumbleLink && MumbleLink->Context.IsInCombat;
	if (InCombat) { LastCombatMs = now; }

	{
		std::lock_guard<std::mutex> lock(Mutex);
		if (ReselectRotation || prof != LastProf || spec != LastSpec)
		{
			LastProf = prof;
			LastSpec = spec;
			ReselectRotation = false;
			SelectRotationLocked(prof, spec);
		}
		// back to the start once the fight is over
		if (!InCombat && Engine.Started() && now - LastCombatMs > (uint64_t)(Settings.ResetDelay * 1000.0f)) { Engine.Reset(); }
	}

	RenderLogWindow();

	if (!Settings.Enabled || !NexusLink || !NexusLink->IsGameplay) { return; }
	if (MumbleLink && MumbleLink->Context.IsMapOpen) { return; }
	if (Settings.HideOutOfCombat && Settings.Locked && !InCombat && now - LastCombatMs > 3000) { return; }

	const rc::Rotation* rot = Engine.GetRotation();
	if (!rot) { return; }
	if (Settings.OnlyMatchingSpec && Settings.RotationFile.empty() && (rot->Profession != prof || rot->Specialization != spec)) { return; }

	RenderOverlay();
}

static void AddonOptions()
{
	bool changed = false;

	ImGui::TextDisabled("Display");
	changed |= ImGui::Checkbox("Show the rotation overlay", &Settings.Enabled);
	changed |= ImGui::Checkbox("Lock position (click-through)", &Settings.Locked);
	changed |= ImGui::Checkbox("Hide when out of combat (only while locked)", &Settings.HideOutOfCombat);
	changed |= ImGui::Checkbox("Show the step you just did", &Settings.ShowPrevious);
	changed |= ImGui::Checkbox("Show skill name and tips under the icons", &Settings.ShowText);
	changed |= ImGui::Checkbox("Show key labels on icons", &Settings.ShowKeys);
	changed |= ImGui::SliderFloat("Size", &Settings.Scale, 0.5f, 3.0f, "%.2f");
	changed |= ImGui::SliderFloat("Background", &Settings.BackgroundAlpha, 0.0f, 1.0f, "%.2f");
	changed |= ImGui::SliderInt("Upcoming skills shown", &Settings.Upcoming, 0, 10);

	ImGui::Separator();
	ImGui::TextDisabled("Rotation");
	{
		std::lock_guard<std::mutex> lock(Mutex);
		const rc::Rotation* active = Engine.GetRotation();
		std::string preview = Settings.RotationFile.empty()
			? std::string("Automatic") + (active ? " - " + active->Name : " - none for this character")
			: Settings.RotationFile;
		if (ImGui::BeginCombo("Rotation", preview.c_str()))
		{
			if (ImGui::Selectable("Automatic (match my profession and elite spec)", Settings.RotationFile.empty()))
			{
				Settings.RotationFile.clear(); ReselectRotation = true; changed = true;
			}
			for (const rc::Rotation& rot : Rotations)
			{
				std::string label = rot.Name + "##" + rot.File;
				if (ImGui::Selectable(label.c_str(), Settings.RotationFile == rot.File))
				{
					Settings.RotationFile = rot.File; ReselectRotation = true; changed = true;
				}
			}
			ImGui::EndCombo();
		}
		if (Settings.RotationFile.empty())
		{
			changed |= ImGui::Checkbox("Only show on the matching profession / elite spec", &Settings.OnlyMatchingSpec);
		}
		if (ImGui::Button("Reload rotation files")) { LoadRotationsLocked(); }
		ImGui::SameLine();
		if (ImGui::Button("Restart rotation")) { Engine.Reset(); }
		ImGui::SameLine();
		if (ImGui::Button("Restore default Luminary file")) { WriteDefaultRotation(true); LoadRotationsLocked(); }
		for (const std::string& err : LoadErrors) { ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", err.c_str()); }
		ImGui::TextDisabled("Rotation files: %s", (AddonDir() / "rotations").string().c_str());
	}

	ImGui::Separator();
	ImGui::TextDisabled("Tracking");
	if (ImGui::SliderInt("Catch-up window (steps)", &Settings.Lookahead, 0, 8)) { changed = true; ReselectRotation = true; }
	if (ImGui::IsItemHovered()) { ImGui::SetTooltip("If you skip ahead, a cast that matches one of the next N steps jumps the rotation forward to it."); }
	changed |= ImGui::SliderFloat("Restart after leaving combat (s)", &Settings.ResetDelay, 0.5f, 30.0f, "%.1f");
	changed |= ImGui::Checkbox("Use my key presses for skills that leave no combat event", &Settings.KeyAdvance);
	if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Weapon swap, Enter/Exit Forge, stances and virtues. The addon only watches the keys below; it never presses anything."); }

	{
		std::lock_guard<std::mutex> lock(Mutex);
		if (ArcEventsSeen) { ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.55f, 1.0f), "ArcDPS events: receiving (%llu)", (unsigned long long)ArcEventsSeen); }
		else               { ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "ArcDPS events: none yet - needs ArcDPS and the 'ArcDPS Integration' addon; hit something to test"); }
		if (RtEventsSeen)  { ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.55f, 1.0f), "RealTime API casts: receiving (%llu)", (unsigned long long)RtEventsSeen); }
		else               { ImGui::TextDisabled("RealTime API casts: none yet (optional addon)"); }
	}
	if (ImGui::Button("Open event log")) { ShowLogWindow = true; }

	ImGui::Separator();
	ImGui::TextDisabled("Your skill keys (shown on the icons, and used for key-press tracking)");
	ImGui::TextDisabled("Examples: 1   F4   `   Shift+2   Mouse4   Space");
	bool keysChanged = false;
	ImGui::Columns(3, "##keycols", false);
	for (int i = 0; i < kSlotCount; i++)
	{
		ImGui::PushID(i);
		ImGui::PushItemWidth(70.0f);
		keysChanged |= ImGui::InputText(kSlotLabels[i], Settings.Keys[i], sizeof(Settings.Keys[i]));
		ImGui::PopItemWidth();
		if (Settings.Keys[i][0] && !ParsedKeys[i].Vk)
		{
			ImGui::SameLine();
			ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "?");
			if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Not a key name the addon recognises. It is still shown as a label."); }
		}
		ImGui::PopID();
		ImGui::NextColumn();
	}
	ImGui::Columns(1);
	if (ImGui::Button("Reset keys to defaults")) { ResetKeysToDefault(); keysChanged = true; }
	if (keysChanged) { ReparseKeys(); changed = true; }

	if (changed) { MarkDirty(); }
}

///----------------------------------------------------------------------------------------------------
/// Addon lifecycle
///----------------------------------------------------------------------------------------------------
static void AddonLoad(AddonAPI_t* aApi)
{
	APIDefs = aApi;
	ImGui::SetCurrentContext((ImGuiContext*)APIDefs->ImguiContext);
	ImGui::SetAllocatorFunctions((void* (*)(size_t, void*))APIDefs->ImguiMalloc, (void (*)(void*, void*))APIDefs->ImguiFree);

	NexusLink  = (NexusLinkData_t*)APIDefs->DataLink_Get(DL_NEXUS_LINK);
	MumbleLink = (Mumble::Data*)APIDefs->DataLink_Get(DL_MUMBLE_LINK);
	MumbleId   = (Mumble::Identity*)APIDefs->DataLink_Get(DL_MUMBLE_LINK_IDENTITY);

	LoadSettings();
	WriteDefaultRotation(false);
	{
		std::lock_guard<std::mutex> lock(Mutex);
		LoadRotationsLocked();
	}

	APIDefs->Events_Subscribe(EV_ARC_LOCAL, OnArcLocal);
	APIDefs->Events_Subscribe(EV_ARC_SQUAD, OnArcSquad);
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_AGENT_ADDED, OnRtAgent);
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_AGENT_UPDATED, OnRtAgent);
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_AGENT_REMOVED, OnRtAgentRemoved);
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_SKILL_ADDED, OnRtSkill);
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_SKILL_UPDATED, OnRtSkill);
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_SKILL_BEGIN, OnRtSkillBegin);

	APIDefs->WndProc_Register(OnWndProc);

	APIDefs->InputBinds_RegisterWithString(KB_TOGGLE, OnInputBind, "(null)");
	APIDefs->InputBinds_RegisterWithString(KB_RESET, OnInputBind, "(null)");
	APIDefs->InputBinds_RegisterWithString(KB_SKIP, OnInputBind, "(null)");
	APIDefs->InputBinds_RegisterWithString(KB_BACK, OnInputBind, "(null)");
	APIDefs->InputBinds_RegisterWithString(KB_LOCK, OnInputBind, "(null)");

	APIDefs->GUI_Register(RT_Render, AddonRender);
	APIDefs->GUI_Register(RT_OptionsRender, AddonOptions);

	Log(LOGL_INFO, "Loaded with " + std::to_string(Rotations.size()) + " rotation(s).");
}

static void AddonUnload()
{
	APIDefs->GUI_Deregister(AddonRender);
	APIDefs->GUI_Deregister(AddonOptions);

	APIDefs->WndProc_Deregister(OnWndProc);

	APIDefs->InputBinds_Deregister(KB_TOGGLE);
	APIDefs->InputBinds_Deregister(KB_RESET);
	APIDefs->InputBinds_Deregister(KB_SKIP);
	APIDefs->InputBinds_Deregister(KB_BACK);
	APIDefs->InputBinds_Deregister(KB_LOCK);

	APIDefs->Events_Unsubscribe(EV_ARC_LOCAL, OnArcLocal);
	APIDefs->Events_Unsubscribe(EV_ARC_SQUAD, OnArcSquad);
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_AGENT_ADDED, OnRtAgent);
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_AGENT_UPDATED, OnRtAgent);
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_AGENT_REMOVED, OnRtAgentRemoved);
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_SKILL_ADDED, OnRtSkill);
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_SKILL_UPDATED, OnRtSkill);
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_SKILL_BEGIN, OnRtSkillBegin);

	SaveSettings();

	std::lock_guard<std::mutex> lock(Mutex);
	Engine.SetRotation(nullptr);
	Rotations.clear();
	Icons.clear();
	EventLog.clear();
}

extern "C" __declspec(dllexport) AddonDefinition_t* GetAddonDef()
{
	AddonDef.Signature   = (uint32_t)-71908452; // unofficial addons use a random negative number
	AddonDef.APIVersion  = NEXUS_API_VERSION;
	AddonDef.Name        = ADDON_NAME;
	// The version comes from the VERSION file (see Makefile). Nexus compares it with the release tag.
	AddonDef.Version.Major    = ADDON_VER_MAJOR;
	AddonDef.Version.Minor    = ADDON_VER_MINOR;
	AddonDef.Version.Build    = ADDON_VER_BUILD;
	AddonDef.Version.Revision = 0;
	AddonDef.Author      = "Rotation Coach";
	AddonDef.Description = "Shows which skill to press next in your rotation, and follows along as you cast.";
	AddonDef.Load        = AddonLoad;
	AddonDef.Unload      = AddonUnload;
	AddonDef.Flags       = AF_None;
	// Nexus looks at this repo's GitHub releases for a higher version tag with a .dll attached.
	AddonDef.Provider    = UP_GitHub;
	AddonDef.UpdateLink  = "https://github.com/fabston/gw2-nexus-addons";
	return &AddonDef;
}

BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID)
{
	return TRUE;
}
