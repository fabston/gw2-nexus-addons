// Rotation Coach - a Raidcore Nexus addon that shows which skill to press next.
//
// It only *displays* the rotation. It never presses keys or sends input to the game.
// "What did the player just cast" comes from three passive sources:
//   1. ArcDPS combat events relayed by the "ArcDPS Integration" Nexus addon
//   2. Skill-begin events from the RealTime API addon (if installed)
//   3. The player's own key presses, for skills that leave no combat event

#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <wininet.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <atomic>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "nexus/Nexus.h"
#include "mumble/Mumble.h"
#include "arcdps/ArcDPS.h"
#include "rtapi/RTAPI.hpp"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"

#include "rotation.h"
#include "gamebinds.h"
#include "evtc.h"
#include "sound.h"
#include "rotations.inc" // generated: kBuiltIn[] = every file in rotations/

using json = nlohmann::json;
namespace fs = std::filesystem;

#define ADDON_NAME "Fabston Rotation Coach"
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
	bool        AutoKeys         = true;  // read skill keys from the game's bind files
	bool        RestartOnKill    = true;  // new target: restart on the best step right away
	bool        AssumeAlacrity   = false; // start estimates at 80% of the listed recharge (groups with alacrity); off = listed value
	bool        LowHealthAlert   = true;
	int         LowHealthPct     = 0;     // 0 = use the rotation file's threshold
	bool        ScreenFlash      = true;  // red screen edges while health is low
	bool        Sounds           = true;
	float       SoundVolume      = 0.5f;
	bool        ShowReport       = true;  // summary window after each fight
	bool        PracticeMode     = false; // streak counter and mistake call-outs
	bool        LearnIds         = true;  // suggest skill IDs seen right after a key press
	bool        ShowAllBuilds    = false; // list other professions' rotations in the picker too
	bool        SkipRecharging   = true;  // move past steps whose skill is estimated to be recharging
	bool        InstantsInline   = true;  // instants sit in the main row after their skill, not in a second row
	std::map<std::string, int> BestStreaks; // rotation file -> best streak ever
	bool        LogBuffs         = false;
	float       Scale            = 1.0f;
	float       BackgroundAlpha  = 0.35f;
	int         Upcoming         = 3;
	int         Lookahead        = 4;
	float       ResetDelay       = 4.0f;
	std::map<std::string, uint64_t> BuiltInHashes; // file -> fingerprint of the built-in version last written to disk
	std::map<std::string, std::string> SpecChoice;   // "profession:spec" -> rotation file the player picked for it
	std::map<std::string, std::map<std::string, std::string>> SlotOverride; // rotation file -> skill key -> bar slot
	std::map<std::string, std::map<std::string, std::vector<uint32_t>>> LearnedIds; // rotation file -> skill key -> extra event IDs
	bool        AutoSlots        = true;  // work out which utility slot a skill is in from the keys actually pressed
	bool        DynamicMode      = true;  // pick the best ready skill from the rotation's priorities, where it has them
	bool        PrefightOpener   = false; // show "enter the Forge before the pull" as the first step
	int         MaxHealth        = 0;     // the player's full health, for the health estimate; 0 = not given
	int         BurstPct         = 35;    // warn when this share of health was lost within four seconds
	std::map<std::string, std::map<std::string, float>> LearnedCd; // rotation file -> skill key -> learned recharge (s)
	std::vector<uint32_t> BarSpecies;      // enemy kinds seen with a break bar: called out at the start of the next fight
	bool        ReadArcLogs      = true;  // after a fight, read the ArcDPS log file for the casts the live feed lacks
	bool        QuickAccess      = true;  // an icon in the Nexus bar with a right-click menu
	std::string LastVersion;               // for the one-time "what's new" note
	bool        InstantStrip     = true;  // instants each have a fixed spot under the row and light up when wanted
	bool        BigKeys          = false; // the key large on each tile, the icon faint behind it
	bool        AutoBuild        = true;  // switch between builds of one elite spec by the weapon skills actually used
	bool        ShowInOpen       = true;  // show the overlay in open world maps and cities
	bool        ShowInInstance   = true;  // ... and in instances (fractals, raids, strikes, dungeons, story)
	bool        LayoutPerProf    = false; // position and size remembered per profession
	std::map<std::string, float> ScaleByProf;            // profession id -> size, when LayoutPerProf is on
	std::map<std::string, std::vector<int>> History;     // rotation file -> "in order" percent of the last fights
	bool        DynOpen          = true;  // dynamic mode in open world (and anywhere that is not an instance)
	bool        DynInstance      = true;  // dynamic mode in instances
	int         ModeChoice       = 1;     // 0 = follow the guide's order, 1 = dynamic, 2 = by kind of map (the two above)
	bool        TimingBar        = false; // bar under the tile to press that fills while the last skill casts
	bool        ReportOnlyWorse  = true;  // open the fight report by itself only after a fight below the recent average
	bool        CheckGuides      = true;  // once a day, ask the build guide's page whether it has changed
	std::map<std::string, std::map<std::string, float>> LearnedCast; // rotation file -> skill key -> the player's pace (s)
	std::map<std::string, std::string> GuideSeen;        // guide address -> its "last modified" stamp when last asked
	std::map<std::string, int64_t>     GuideAskedAt;     // guide address -> when it was last asked (unix seconds)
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

// Keys read from the game's bind files. While a slot's label is still the imported text, the imported key
// is used as-is: it can be a key the text parser cannot express (non-US layouts, numpad, ...).
static KeyBind_t   ImportedKeys[kSlotCount];
static char        ImportedLabels[kSlotCount][32];
static std::string KeySource;                      // file the keys were last read from
static const int   kSlotGameBind[kSlotCount] = { 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 17 };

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

// Live state for alerts and smart restarts (guarded by Mutex).
static float                     SelfHealth     = -1.0f; // percent; -1 = the game never reported it
static bool                      SelfDown       = false;
static uint64_t                  SelfDownAt     = 0;
static uint32_t                  RtTarget       = 0;     // enemy the player last damaged (RealTime API id)
static uint64_t                  LastKillMs     = 0;
static RTAPI::RealTimeData*      RtData         = nullptr;
static uint64_t                  RtCastAt       = 0;     // last cast start reported by the RealTime API
static uint64_t                  RtCasts = 0, RtHealthEvents = 0, RtFailed = 0;
static uint64_t                  RtCastsRaw = 0;         // cast-start events of anyone, before knowing which agent is the player
// The RealTime API mirrors the player's own combat log, so the player is on one side of every event in it.
// Counting which agent that is finds the player when its announcement was missed (this addon loaded later).
static std::map<uint32_t, uint32_t> RtAgentSeen;
static std::map<std::string, uint64_t> RtEventCounts;    // every kind of RealTime API combat event, for the diagnostics
static uint64_t                  BreakbarAt     = 0;     // last time one of the player's hits damaged a defiance bar
static float                     RtEnergy       = -1.0f; // last energy value reported (adrenaline and the like), if any
static uint32_t                  RtAgentEvents  = 0;

// Boons on the player, from ArcDPS's (delayed) feed. Alacrity shortens every recharge, quickness every cast.
// What ArcDPS actually sends, per feed (0 = local, 1 = area) and kind: a diagnostics paste then shows which
// event types exist at all on this setup. Written from the event thread, read when the paste is built.
static std::atomic<uint32_t>     ArcStateCounts[2][256];
static std::atomic<uint32_t>     ArcResultCounts[2][32];
static std::atomic<uint32_t>     ArcBuffCounts[2];        // old-format buff events (no state change)
static std::atomic<uint32_t>     ArcActivationCounts[2];
static std::atomic<uint32_t>     ArcTargetMsgs[2];        // "new target" messages (no event attached)
static std::atomic<uint32_t>     ArcAgeMs[2];             // how old the last combat event was when it arrived
static std::atomic<uint32_t>     ArcAgeMaxMs[2];
static std::atomic<uint32_t>     AreaDelayMs{ 0 };        // how far the slow feed runs behind the fast one
static std::atomic<int64_t>      ArcClockOffset{ INT64_MAX }; // ArcDPS's event clock against this process's, see OnArcEvent
static std::atomic<int64_t>      ArcRawDelta[2];          // clock now minus the event's own time field, last combat event (diagnostics)
static uint64_t                  ArcTargetId    = 0;      // enemy the player last hit (ArcDPS id)
static uint32_t                  ArcTargetSpecies = 0;
static std::map<uint64_t, uint64_t> BarAnnounced;         // enemy id -> when its break bar was last called out
static uint64_t                  BoonSeenAt     = 0;     // any boon event on the player: the feed carries them
static uint64_t                  AlacrityUntil  = 0;
static uint64_t                  QuicknessUntil = 0;

// A short notice on the overlay: a cast that did not happen.
static std::string               NoticeText;
static uint64_t                  NoticeAt       = 0;

// Cues (guarded by Mutex).
static bool                      LowHealthNow   = false;
static std::string               HealthAlertText;        // what the alert line says right now

// The game does not report health itself. What can be seen: every hit taken (ArcDPS), and with the RealTime API
// addon every change in health including healing, which adds up to an estimate once full health is known.
static std::deque<std::pair<uint64_t, float>> DamageTaken; // time, amount; last few seconds
static float                     EstHealth      = -1.0f; // absolute; -1 = no estimate
static uint64_t                  EstHealthAt    = 0;     // last health change seen from the RealTime API
static float                     BurstTaken     = 0.0f;  // damage taken in the last four seconds
static uint64_t                  LowHealthCueAt = 0;
static uint64_t                  MistakeSeenAt  = 0;
static std::vector<bool>         Recharging;             // per skill, for "came off cooldown" cues
static int                       ReadySkill     = -1;    // skill that just came off cooldown
static uint64_t                  ReadyAt        = 0;

// Report of the last fight, already turned into text.
static bool                      ReportWorse    = true;  // the last fight was below the recent average
static std::vector<std::string>  ReportLines;
static bool                      ReportOpen     = false;
static bool                      ReportAutoOpened = false;
static uint32_t                  LastMapId      = 0;

// Learning skill IDs: a key press for an expected skill, then a cast event with an ID no rotation skill has.
struct IdSuggestion
{
	std::string File;     // rotation file
	std::string SkillKey; // skill inside it
	std::string SkillName;
	uint32_t    Id;
	std::string EventName;
	int         Count;
	bool        Ignored;
};
// Working out the player's real bar layout: when each slot's key was last pressed, and how much evidence
// there is that a skill sits in a different utility slot than the rotation file says.
static uint64_t                  LastSlotPress[kSlotCount] = {};
static std::map<std::string, std::map<std::string, int>> SlotEvidence; // skill key -> slot -> score
static std::string               PendingAlert;                         // shown from the render thread

static int                       PendingKeySkill = -1;
static uint64_t                  PendingKeyAt    = 0;
static std::vector<IdSuggestion> Suggestions;
static uint64_t                  RtDataTriedAt  = 0;
static std::map<uint32_t, std::string> RtSkillNames;

static std::vector<std::string>  LoadErrors;
static bool                      ShowLogWindow  = false;
static bool                      InCombat       = false;
static uint64_t                  LastCombatMs   = 0;
static uint32_t                  LastProf = 0, LastSpec = 0;
static bool                      ReselectRotation = true;

struct IconTex { Texture_t* Tex = nullptr; uint64_t LastTry = 0; };
static std::map<std::string, IconTex> Icons;

#define RC_STR2(x) #x
#define RC_STR(x) RC_STR2(x)
static const char* const kVersionText = RC_STR(ADDON_VER_MAJOR) "." RC_STR(ADDON_VER_MINOR) "." RC_STR(ADDON_VER_BUILD);
static const char* const kWhatsNew    = "choose on the General tab: follow the guide's order, or dynamic. Key presses now move the queue in the guide's order too, and nothing asked for goes away on a timer.";
static std::string PrefightText;                  // shown for a few seconds as a fight starts (guarded by Mutex)
static uint64_t    PrefightAt = 0;
static bool        WasInCombat = false;
static std::map<int, uint64_t> CarriedInstants;   // instant -> since when it has been owed and not pressed (guarded by Mutex)
static std::string GuideNote;                     // the build guide has changed (guarded by Mutex)
static std::thread GuideThread;
static std::atomic<bool> GuideBusy{ false };
static std::atomic<uint64_t> WrongKeyAt{ 0 };     // a weapon key that was not the one asked for (red edge on the tile)
static std::map<int, uint64_t> TileSeen;          // skill -> when its tile first showed in the preview (fade-in)
static std::map<int, std::pair<int, uint64_t>> ForeignHits; // other build -> hits with its weapon skills, and since when
static std::atomic<bool> TypingInOverlay{ false }; // an ImGui text field has the keyboard (set each frame)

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
	for (int i = 0; i < kSlotCount; i++)
	{
		bool imported = ImportedLabels[i][0] && strcmp(ImportedLabels[i], Settings.Keys[i]) == 0;
		ParsedKeys[i] = imported ? ImportedKeys[i] : ParseKey(Settings.Keys[i]);
	}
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
			Settings.AutoKeys         = j.value("keys_auto", Settings.AutoKeys);
			Settings.RestartOnKill    = j.value("restart_on_kill", Settings.RestartOnKill);
			// The old "assume_alacrity" defaulted to on, which showed skills as ready about 20% early for anyone
			// without alacrity. The setting starts over, off; estimates now begin at the listed recharge and only
			// get shorter when the player is seen casting sooner.
			Settings.AssumeAlacrity   = j.value("start_with_alacrity", Settings.AssumeAlacrity);
			Settings.LowHealthAlert   = j.value("low_health_alert", Settings.LowHealthAlert);
			Settings.LowHealthPct     = std::clamp(j.value("low_health_pct", Settings.LowHealthPct), 0, 90);
			Settings.ScreenFlash      = j.value("screen_flash", Settings.ScreenFlash);
			Settings.Sounds           = j.value("sounds", Settings.Sounds);
			Settings.SoundVolume      = std::clamp(j.value("sound_volume", Settings.SoundVolume), 0.0f, 1.0f);
			Settings.ShowReport       = j.value("show_report", Settings.ShowReport);
			Settings.PracticeMode     = j.value("practice_mode", Settings.PracticeMode);
			Settings.LearnIds         = j.value("learn_ids", Settings.LearnIds);
			Settings.ShowAllBuilds    = j.value("show_all_builds", Settings.ShowAllBuilds);
			Settings.SkipRecharging   = j.value("skip_recharging", Settings.SkipRecharging);
			Settings.InstantsInline   = j.value("instants_inline", Settings.InstantsInline);
			if (j.contains("best_streaks") && j["best_streaks"].is_object())
			{
				for (auto it = j["best_streaks"].begin(); it != j["best_streaks"].end(); ++it) { Settings.BestStreaks[it.key()] = it.value().get<int>(); }
			}
			Settings.LogBuffs         = j.value("log_buffs", Settings.LogBuffs);
			Settings.Scale            = j.value("scale", Settings.Scale);
			Settings.BackgroundAlpha  = j.value("background_alpha", Settings.BackgroundAlpha);
			Settings.Upcoming         = j.value("upcoming", Settings.Upcoming);
			Settings.Lookahead        = j.value("lookahead", Settings.Lookahead);
			Settings.ResetDelay       = j.value("reset_delay", Settings.ResetDelay);
			Settings.RotationFile     = j.value("rotation_file", Settings.RotationFile);
			// older versions tracked only the Luminary file
			uint64_t legacy = strtoull(j.value("default_rotation_hash", std::string("0")).c_str(), nullptr, 16);
			if (legacy) { Settings.BuiltInHashes["power_luminary.json"] = legacy; }
			if (j.contains("built_in_hashes") && j["built_in_hashes"].is_object())
			{
				for (auto it = j["built_in_hashes"].begin(); it != j["built_in_hashes"].end(); ++it)
				{
					Settings.BuiltInHashes[it.key()] = strtoull(it.value().get<std::string>().c_str(), nullptr, 16);
				}
			}
			if (j.contains("slot_override") && j["slot_override"].is_object())
			{
				for (auto file = j["slot_override"].begin(); file != j["slot_override"].end(); ++file)
				{
					if (!file.value().is_object()) { continue; }
					for (auto skill = file.value().begin(); skill != file.value().end(); ++skill) { Settings.SlotOverride[file.key()][skill.key()] = skill.value().get<std::string>(); }
				}
			}
			Settings.AutoSlots = j.value("auto_slots", Settings.AutoSlots);
			Settings.DynamicMode = j.value("dynamic_mode", Settings.DynamicMode);
			Settings.PrefightOpener = j.value("prefight_opener", Settings.PrefightOpener);
			Settings.MaxHealth   = std::clamp(j.value("max_health", Settings.MaxHealth), 0, 100000);
			Settings.BurstPct    = std::clamp(j.value("burst_pct", Settings.BurstPct), 10, 90);
			Settings.ReadArcLogs = j.value("read_arc_logs", Settings.ReadArcLogs);
			Settings.QuickAccess = j.value("quick_access", Settings.QuickAccess);
			Settings.LastVersion = j.value("last_version", std::string());
			// Dynamic mode was switched off by accident through the bar icon's menu more than once. That tick is gone;
			// once, on this update, the mode is put back on. It is now set per kind of map on the General tab.
			if (j.value("dyn_rev", 1) >= 2)
			{
				Settings.DynOpen     = j.value("dyn_open", Settings.DynOpen);
				Settings.DynInstance = j.value("dyn_instance", Settings.DynInstance);
			}
			// which of the three the player picked; settings from before the choice existed keep their per-place ticks
			Settings.ModeChoice      = std::clamp(j.value("mode_choice", j.value("dyn_rev", 1) >= 2 ? 2 : 1), 0, 2);
			Settings.TimingBar       = j.value("timing_bar", Settings.TimingBar);
			Settings.ReportOnlyWorse = j.value("report_only_worse", Settings.ReportOnlyWorse);
			Settings.CheckGuides     = j.value("check_guides", Settings.CheckGuides);
			if (j.contains("learned_cast") && j["learned_cast"].is_object())
			{
				for (auto file = j["learned_cast"].begin(); file != j["learned_cast"].end(); ++file)
				{
					if (!file.value().is_object()) { continue; }
					for (auto skill = file.value().begin(); skill != file.value().end(); ++skill)
					{
						if (skill.value().is_number()) { Settings.LearnedCast[file.key()][skill.key()] = std::clamp(skill.value().get<float>(), 0.2f, 4.0f); }
					}
				}
			}
			if (j.contains("guide_seen") && j["guide_seen"].is_object())
			{
				for (auto it = j["guide_seen"].begin(); it != j["guide_seen"].end(); ++it) { if (it.value().is_string()) { Settings.GuideSeen[it.key()] = it.value().get<std::string>(); } }
			}
			if (j.contains("guide_asked_at") && j["guide_asked_at"].is_object())
			{
				for (auto it = j["guide_asked_at"].begin(); it != j["guide_asked_at"].end(); ++it) { if (it.value().is_number_integer()) { Settings.GuideAskedAt[it.key()] = it.value().get<int64_t>(); } }
			}
			Settings.InstantStrip   = j.value("instant_strip", Settings.InstantStrip);
			Settings.BigKeys        = j.value("big_keys", Settings.BigKeys);
			Settings.AutoBuild      = j.value("auto_build", Settings.AutoBuild);
			Settings.ShowInOpen     = j.value("show_in_open", Settings.ShowInOpen);
			Settings.ShowInInstance = j.value("show_in_instance", Settings.ShowInInstance);
			Settings.LayoutPerProf  = j.value("layout_per_prof", Settings.LayoutPerProf);
			if (j.contains("scale_by_prof") && j["scale_by_prof"].is_object())
			{
				for (auto it = j["scale_by_prof"].begin(); it != j["scale_by_prof"].end(); ++it)
				{
					if (it.value().is_number()) { Settings.ScaleByProf[it.key()] = std::clamp(it.value().get<float>(), 0.5f, 3.0f); }
				}
			}
			if (j.contains("history") && j["history"].is_object())
			{
				for (auto it = j["history"].begin(); it != j["history"].end(); ++it)
				{
					if (!it.value().is_array()) { continue; }
					std::vector<int>& list = Settings.History[it.key()];
					for (const auto& v : it.value()) { if (v.is_number_integer() && list.size() < 30) { list.push_back(std::clamp(v.get<int>(), 0, 100)); } }
				}
			}
			Settings.BarSpecies.clear();
			if (j.contains("bar_species") && j["bar_species"].is_array())
			{
				for (const auto& species : j["bar_species"])
				{
					if (species.is_number_unsigned() && Settings.BarSpecies.size() < 400) { Settings.BarSpecies.push_back(species.get<uint32_t>()); }
				}
			}
			// recharge learned by older versions could be wrong (duplicate feed, or inflated by slow play): start over once
			if (j.value("learned_cd_rev", 1) >= 4 && j.contains("learned_cd") && j["learned_cd"].is_object())
			{
				for (auto file = j["learned_cd"].begin(); file != j["learned_cd"].end(); ++file)
				{
					if (!file.value().is_object()) { continue; }
					for (auto skill = file.value().begin(); skill != file.value().end(); ++skill) { Settings.LearnedCd[file.key()][skill.key()] = skill.value().get<float>(); }
				}
			}
			// IDs learned from buff names in 0.5.17 - 0.5.20 are dropped once; the real ones are learned again from hits
			if (j.value("learned_ids_rev", 1) >= 2 && j.contains("learned_ids") && j["learned_ids"].is_object())
			{
				for (auto file = j["learned_ids"].begin(); file != j["learned_ids"].end(); ++file)
				{
					if (!file.value().is_object()) { continue; }
					for (auto skill = file.value().begin(); skill != file.value().end(); ++skill)
					{
						for (const json& id : skill.value()) { Settings.LearnedIds[file.key()][skill.key()].push_back(id.get<uint32_t>()); }
					}
				}
			}
			if (j.contains("spec_choice") && j["spec_choice"].is_object())
			{
				for (auto it = j["spec_choice"].begin(); it != j["spec_choice"].end(); ++it) { Settings.SpecChoice[it.key()] = it.value().get<std::string>(); }
			}
			if (j.contains("keys") && j["keys"].is_object())
			{
				for (int i = 0; i < kSlotCount; i++)
				{
					std::string key = j["keys"].value(kSlots[i], std::string(Settings.Keys[i]));
					snprintf(Settings.Keys[i], sizeof(Settings.Keys[i]), "%s", key.c_str());
				}
			}
			if (j.contains("keys_imported") && j["keys_imported"].is_object())
			{
				for (int i = 0; i < kSlotCount; i++)
				{
					if (!j["keys_imported"].contains(kSlots[i])) { continue; }
					const json& k = j["keys_imported"][kSlots[i]];
					snprintf(ImportedLabels[i], sizeof(ImportedLabels[i]), "%s", k.value("label", std::string()).c_str());
					ImportedKeys[i].Vk    = k.value("vk", 0u);
					ImportedKeys[i].Shift = k.value("shift", false);
					ImportedKeys[i].Ctrl  = k.value("ctrl", false);
					ImportedKeys[i].Alt   = k.value("alt", false);
				}
			}
			KeySource = j.value("keys_source", std::string());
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
		j["keys_auto"]          = Settings.AutoKeys;
		j["restart_on_kill"]    = Settings.RestartOnKill;
		j["start_with_alacrity"] = Settings.AssumeAlacrity;
		j["low_health_alert"]   = Settings.LowHealthAlert;
		j["low_health_pct"]     = Settings.LowHealthPct;
		j["screen_flash"]       = Settings.ScreenFlash;
		j["sounds"]             = Settings.Sounds;
		j["sound_volume"]       = Settings.SoundVolume;
		j["show_report"]        = Settings.ShowReport;
		j["practice_mode"]      = Settings.PracticeMode;
		j["learn_ids"]          = Settings.LearnIds;
		j["show_all_builds"]    = Settings.ShowAllBuilds;
		j["skip_recharging"]    = Settings.SkipRecharging;
		j["instants_inline"]    = Settings.InstantsInline;
		j["best_streaks"]       = json::object();
		for (const auto& best : Settings.BestStreaks) { j["best_streaks"][best.first] = best.second; }
		j["keys_source"]        = KeySource;
		j["log_buffs"]          = Settings.LogBuffs;
		j["scale"]              = Settings.Scale;
		j["background_alpha"]   = Settings.BackgroundAlpha;
		j["upcoming"]           = Settings.Upcoming;
		j["lookahead"]          = Settings.Lookahead;
		j["reset_delay"]        = Settings.ResetDelay;
		j["rotation_file"]      = Settings.RotationFile;
		j["built_in_hashes"] = json::object();
		for (const auto& h : Settings.BuiltInHashes)
		{
			char hash[24];
			snprintf(hash, sizeof(hash), "%llx", (unsigned long long)h.second);
			j["built_in_hashes"][h.first] = hash;
		}
		j["slot_override"] = json::object();
		for (const auto& file : Settings.SlotOverride)
		{
			for (const auto& skill : file.second) { j["slot_override"][file.first][skill.first] = skill.second; }
		}
		j["auto_slots"] = Settings.AutoSlots;
		j["dynamic_mode"] = Settings.ModeChoice == 1 || (Settings.ModeChoice == 2 && Settings.DynOpen); // older versions read this
		j["prefight_opener"] = Settings.PrefightOpener;
		j["max_health"]   = Settings.MaxHealth;
		j["burst_pct"]    = Settings.BurstPct;
		j["learned_ids_rev"] = 2;
		j["read_arc_logs"] = Settings.ReadArcLogs;
		j["quick_access"] = Settings.QuickAccess;
		j["last_version"] = Settings.LastVersion;
		j["dyn_rev"]           = 2;
		j["dyn_open"]          = Settings.DynOpen;
		j["dyn_instance"]      = Settings.DynInstance;
		j["mode_choice"]       = Settings.ModeChoice;
		j["timing_bar"]        = Settings.TimingBar;
		j["report_only_worse"] = Settings.ReportOnlyWorse;
		j["check_guides"]      = Settings.CheckGuides;
		j["learned_cast"]      = Settings.LearnedCast;
		j["guide_seen"]        = Settings.GuideSeen;
		j["guide_asked_at"]    = Settings.GuideAskedAt;
		j["instant_strip"]    = Settings.InstantStrip;
		j["big_keys"]         = Settings.BigKeys;
		j["auto_build"]       = Settings.AutoBuild;
		j["show_in_open"]     = Settings.ShowInOpen;
		j["show_in_instance"] = Settings.ShowInInstance;
		j["layout_per_prof"]  = Settings.LayoutPerProf;
		j["scale_by_prof"]    = Settings.ScaleByProf;
		j["history"]          = Settings.History;
		j["bar_species"]  = Settings.BarSpecies;
		j["learned_cd_rev"] = 4; // 4: stored without the alacrity factor, which is applied live
		j["learned_cd"] = json::object();
		for (const auto& file : Settings.LearnedCd)
		{
			for (const auto& skill : file.second) { j["learned_cd"][file.first][skill.first] = skill.second; }
		}
		j["learned_ids"] = json::object();
		for (const auto& file : Settings.LearnedIds)
		{
			for (const auto& skill : file.second) { j["learned_ids"][file.first][skill.first] = skill.second; }
		}
		j["spec_choice"] = json::object();
		for (const auto& c : Settings.SpecChoice) { j["spec_choice"][c.first] = c.second; }
		for (int i = 0; i < kSlotCount; i++)
		{
			j["keys"][kSlots[i]] = Settings.Keys[i];
			if (ImportedLabels[i][0])
			{
				j["keys_imported"][kSlots[i]] = { { "label", ImportedLabels[i] }, { "vk", ImportedKeys[i].Vk }, { "shift", ImportedKeys[i].Shift },
												  { "ctrl", ImportedKeys[i].Ctrl }, { "alt", ImportedKeys[i].Alt } };
			}
		}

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
/// Reading the player's skill keys from the game
///----------------------------------------------------------------------------------------------------
// The game writes key codes by physical key position. These are the hardware scan codes of the keys whose
// printed character depends on the keyboard layout (index = game key code).
static UINT LayoutKeyScanCode(int aGameCode)
{
	static const UINT letters[26] = { 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
									  0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C };
	static const UINT digits[10]  = { 0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A };
	if (aGameCode >= 65 && aGameCode <= 90) { return letters[aGameCode - 65]; }
	if (aGameCode >= 48 && aGameCode <= 57) { return digits[aGameCode - 48]; }
	switch (aGameCode)
	{
		case 3:   return 0x28; // quote
		case 4:   return 0x2B; // hash
		case 6:   return 0x33; // comma
		case 7:   return 0x0C; // minus
		case 8:   return 0x0D; // equals
		case 10:  return 0x1A; // [
		case 12:  return 0x34; // period
		case 13:  return 0x1B; // ]
		case 14:  return 0x27; // semicolon
		case 15:  return 0x35; // slash
		case 17:  return 0x29; // tilde / backtick
		case 111: return 0x56; // backslash
		default:  return 0;
	}
}

static bool GameKeyToBind(const rc::GameKey& aKey, KeyBind_t& aBind, std::string& aLabel)
{
	aBind = KeyBind_t{};
	aBind.Shift = (aKey.Mod & 1) != 0;
	aBind.Ctrl  = (aKey.Mod & 2) != 0;
	aBind.Alt   = (aKey.Mod & 4) != 0;

	std::string name;
	if (aKey.Device == rc::GameKey::Mouse)
	{
		switch (aKey.Button)
		{
			case 0:  aBind.Vk = VK_LBUTTON;  name = "LMB";    break;
			case 1:  aBind.Vk = VK_MBUTTON;  name = "MMB";    break;
			case 2:  aBind.Vk = VK_RBUTTON;  name = "RMB";    break;
			case 3:  aBind.Vk = VK_XBUTTON1; name = "Mouse4"; break;
			case 4:  aBind.Vk = VK_XBUTTON2; name = "Mouse5"; break;
			default: name = "Mouse" + std::to_string(aKey.Button + 1); break; // shown, but cannot be watched
		}
	}
	else if (aKey.Device == rc::GameKey::Keyboard)
	{
		static const struct { int Code; UINT Vk; const char* Name; } named[] = {
			{ 5, VK_CAPITAL, "Caps" }, { 9, VK_ESCAPE, "Esc" }, { 11, VK_NUMLOCK, "NumLock" }, { 16, VK_SNAPSHOT, "Print" },
			{ 18, VK_BACK, "Backspace" }, { 19, VK_DELETE, "Delete" }, { 20, VK_RETURN, "Enter" }, { 21, VK_SPACE, "Space" },
			{ 22, VK_TAB, "Tab" }, { 23, VK_END, "End" }, { 24, VK_HOME, "Home" }, { 25, VK_INSERT, "Insert" },
			{ 26, VK_NEXT, "PgDn" }, { 27, VK_PRIOR, "PgUp" }, { 28, VK_DOWN, "Down" }, { 29, VK_LEFT, "Left" },
			{ 30, VK_RIGHT, "Right" }, { 31, VK_UP, "Up" }, { 91, VK_ADD, "Num+" }, { 92, VK_DECIMAL, "Num." },
			{ 93, VK_DIVIDE, "Num/" }, { 94, VK_MULTIPLY, "Num*" }, { 105, VK_RETURN, "NumEnter" }, { 106, VK_SUBTRACT, "Num-" },
		};
		int code = aKey.Button;
		for (const auto& n : named)
		{
			if (n.Code == code) { aBind.Vk = n.Vk; name = n.Name; break; }
		}
		if (name.empty() && code >= 32 && code <= 43)  { aBind.Vk = VK_F1 + (code - 32); name = "F" + std::to_string(code - 31); }
		if (name.empty() && code >= 95 && code <= 104) { aBind.Vk = VK_NUMPAD0 + (code - 95); name = "Num" + std::to_string(code - 95); }
		if (name.empty())
		{
			UINT scan = LayoutKeyScanCode(code);
			if (!scan) { return false; } // modifier keys and anything unknown
			UINT vk = MapVirtualKeyW(scan, MAPVK_VSC_TO_VK);
			if (!vk)
			{
				// no layout information: fall back to the US position
				if (code >= 48 && code <= 90) { vk = (UINT)code; } else { return false; }
			}
			aBind.Vk = vk;

			if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) { name = std::string(1, (char)vk); }
			else
			{
				wchar_t ch = (wchar_t)(MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0xFFFF);
				char    utf8[8]{};
				if (ch > 32 && WideCharToMultiByte(CP_UTF8, 0, &ch, 1, utf8, sizeof(utf8) - 1, nullptr, nullptr) > 0) { name = utf8; }
				else { name = "Key" + std::to_string(code); }
			}
		}
	}
	else { return false; }

	aLabel = std::string(aBind.Shift ? "Shift+" : "") + (aBind.Ctrl ? "Ctrl+" : "") + (aBind.Alt ? "Alt+" : "") + name;
	return true;
}

// Reads the skill keys from the newest keybind file the game exported, or from the copy Nexus keeps.
// Returns false (and changes nothing) if no file with skill binds is found.
static bool ImportGameKeys()
{
	std::vector<fs::path> candidates;
	std::error_code ec;

	wchar_t documents[MAX_PATH]{};
	if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, documents)))
	{
		std::vector<std::pair<fs::file_time_type, fs::path>> exports;
		for (const auto& entry : fs::directory_iterator(fs::path(documents) / "Guild Wars 2" / "InputBinds", ec))
		{
			if (entry.path().extension() == ".xml") { exports.emplace_back(entry.last_write_time(ec), entry.path()); }
		}
		std::sort(exports.begin(), exports.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
		for (const auto& e : exports) { candidates.push_back(e.second); }
	}
	if (APIDefs)
	{
		const char* nexusDir = APIDefs->Paths_GetAddonDirectory("Nexus");
		if (nexusDir) { candidates.push_back(fs::path(nexusDir) / "GameBinds.xml"); }
	}

	for (const fs::path& path : candidates)
	{
		std::ifstream in(path, std::ios::binary);
		if (!in) { continue; }
		std::stringstream buffer;
		buffer << in.rdbuf();
		std::map<int, rc::GameKey> binds = rc::ParseGameBinds(buffer.str());

		int found = 0;
		for (int i = 0; i < kSlotCount; i++)
		{
			auto it = binds.find(kSlotGameBind[i]);
			if (it == binds.end()) { continue; }
			KeyBind_t   bind;
			std::string label;
			if (!GameKeyToBind(it->second, bind, label)) { continue; }

			snprintf(Settings.Keys[i], sizeof(Settings.Keys[i]), "%s", label.c_str());
			snprintf(ImportedLabels[i], sizeof(ImportedLabels[i]), "%s", label.c_str());
			ImportedKeys[i] = bind;
			found++;
		}
		if (!found) { continue; }

		KeySource = path.string();
		ReparseKeys();
		Log(LOGL_INFO, "Read " + std::to_string(found) + " skill key(s) from " + KeySource);
		return true;
	}
	return false;
}

///----------------------------------------------------------------------------------------------------
/// Rotations
///----------------------------------------------------------------------------------------------------
static uint64_t Fnv1a(const char* aData, size_t aSize)
{
	uint64_t h = 0xcbf29ce484222325ull;
	for (size_t i = 0; i < aSize; i++) { h = (h ^ (uint8_t)aData[i]) * 0x100000001b3ull; }
	return h;
}

// Writes the built-in rotations to the addon folder. Without aOverwrite a file is only replaced when it is
// missing or still an untouched copy of an older built-in version, so the player's own edits are kept.
static void WriteDefaultRotation(bool aOverwrite)
{
	static const uint64_t kLuminaryShippedBefore[] = { 0x19e0cf784f152f0dull /* v0.1.0 */, 0x3a068eeda72b904eull /* v0.2.0 */ };

	std::error_code ec;
	fs::path dir = AddonDir() / "rotations";
	fs::create_directories(dir, ec);

	for (const auto& builtIn : kBuiltIn)
	{
		fs::path file = dir / builtIn.File;
		uint64_t hash = Fnv1a((const char*)builtIn.Data, builtIn.Size);

		if (!aOverwrite && fs::exists(file, ec))
		{
			std::ifstream in(file, std::ios::binary);
			std::stringstream buffer;
			buffer << in.rdbuf();
			std::string onDisk = buffer.str();
			uint64_t    current = Fnv1a(onDisk.data(), onDisk.size());

			if (current == hash) { continue; }
			auto known = Settings.BuiltInHashes.find(builtIn.File);
			bool untouched = known != Settings.BuiltInHashes.end() && known->second == current;
			if (strcmp(builtIn.File, "power_luminary.json") == 0)
			{
				for (uint64_t old : kLuminaryShippedBefore) { untouched |= current == old; }
			}
			if (!untouched) { continue; } // edited by the player
		}

		std::ofstream out(file, std::ios::binary | std::ios::trunc);
		out.write((const char*)builtIn.Data, builtIn.Size);
		Settings.BuiltInHashes[builtIn.File] = hash;
		MarkDirty();
	}
}

static bool IsUtilitySlot(const std::string& aSlot)
{
	return aSlot == "util1" || aSlot == "util2" || aSlot == "util3";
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
	// Utility skills can sit in any of the three utility slots on the player's own bar; apply what they set.
	for (rc::Rotation& rot : Rotations)
	{
		auto file = Settings.SlotOverride.find(rot.File);
		if (file == Settings.SlotOverride.end()) { continue; }
		for (rc::Skill& skill : rot.Skills)
		{
			auto slot = file->second.find(skill.Key);
			if (slot != file->second.end()) { skill.Slot = slot->second; }
		}
	}
	// A skill the player moved can now share a slot with one that kept its default. The one that was not moved
	// takes a free utility slot, so every utility skill still has a key of its own.
	for (rc::Rotation& rot : Rotations)
	{
		auto file = Settings.SlotOverride.find(rot.File);
		if (file == Settings.SlotOverride.end()) { continue; }
		static const char* const utilSlots[3] = { "util1", "util2", "util3" };
		for (rc::Skill& skill : rot.Skills)
		{
			if (!IsUtilitySlot(skill.Slot) || file->second.count(skill.Key)) { continue; }
			bool clash = false;
			for (const rc::Skill& other : rot.Skills) { clash |= &other != &skill && other.Slot == skill.Slot && file->second.count(other.Key); }
			if (!clash) { continue; }
			for (const char* candidate : utilSlots)
			{
				bool taken = false;
				for (const rc::Skill& other : rot.Skills) { taken |= &other != &skill && other.Slot == candidate; }
				if (!taken) { skill.Slot = candidate; break; }
			}
		}
	}
	// ... and the extra event IDs learned for skills while playing.
	for (rc::Rotation& rot : Rotations)
	{
		auto file = Settings.LearnedIds.find(rot.File);
		if (file == Settings.LearnedIds.end()) { continue; }
		for (rc::Skill& skill : rot.Skills)
		{
			auto ids = file->second.find(skill.Key);
			if (ids == file->second.end()) { continue; }
			for (uint32_t id : ids->second)
			{
				if (std::find(skill.Ids.begin(), skill.Ids.end(), id) == skill.Ids.end()) { skill.Ids.push_back(id); }
			}
		}
	}
	SlotEvidence.clear();
	ReselectRotation = true;
}

// Caller must hold Mutex.
static const char* MapKind()
{
	if (!MumbleLink) { return ""; }
	switch (MumbleLink->Context.MapType)
	{
		case Mumble::EMapType::Instance:
			return "instance";
		case Mumble::EMapType::Public:
		case Mumble::EMapType::Public_Mini:
		case Mumble::EMapType::Tutorial:
			return "open";
		case Mumble::EMapType::PvP:
		case Mumble::EMapType::GvG:
		case Mumble::EMapType::Tournament:
		case Mumble::EMapType::UserTournament:
			return "pvp";
		case Mumble::EMapType::WvW_EternalBattlegrounds:
		case Mumble::EMapType::WvW_BlueBorderlands:
		case Mumble::EMapType::WvW_GreenBorderlands:
		case Mumble::EMapType::WvW_RedBorderlands:
		case Mumble::EMapType::WVW_FortunesVale:
		case Mumble::EMapType::WvW_ObsidianSanctum:
		case Mumble::EMapType::WvW_EdgeOfTheMists:
		case Mumble::EMapType::WvW_Lounge:
			return "wvw";
		default:
			return "";
	}
}

// Caller must hold Mutex.
// Dynamic mode or fixed order, by the kind of map the player is on.
static bool WantDynamic()
{
	if (Settings.ModeChoice == 0) { return false; } // the guide's order, everywhere
	if (Settings.ModeChoice == 1) { return true; }
	return strcmp(MapKind(), "instance") == 0 ? Settings.DynInstance : Settings.DynOpen;
}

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
		// Among the rotations for this profession and elite spec, prefer the one written for where the player is:
		// this exact map, then this kind of map, then a rotation with no preference.
		uint32_t    mapId = MumbleLink ? MumbleLink->Context.MapID : 0;
		std::string kind  = MapKind();
		auto chosen = Settings.SpecChoice.find(std::to_string(aProf) + ":" + std::to_string(aSpec));
		int best = -1;
		for (size_t i = 0; i < Rotations.size(); i++)
		{
			const rc::Rotation& rot = Rotations[i];
			if (rot.Profession != aProf || rot.Specialization != aSpec) { continue; }
			int score = 0;
			if (chosen != Settings.SpecChoice.end() && chosen->second == rot.File) { score = 100; } // the player's own pick for this spec
			else if (std::find(rot.Maps.begin(), rot.Maps.end(), mapId) != rot.Maps.end()) { score = 30; }
			else if (!kind.empty() && std::find(rot.MapTypes.begin(), rot.MapTypes.end(), kind) != rot.MapTypes.end()) { score = 20; }
			else if (rot.Maps.empty() && rot.MapTypes.empty()) { score = 10; }
			if (rot.Preferred) { score += 1; }
			if (score > best) { best = score; pick = (int)i; }
		}
	}

	if (pick != ActiveRotation)
	{
		ActiveRotation = pick;
		Engine.SetRotation(pick >= 0 ? &Rotations[pick] : nullptr);
		// start from the recharge times learned in earlier sessions instead of relearning them
		if (pick >= 0)
		{
			auto saved = Settings.LearnedCd.find(Rotations[pick].File);
			for (size_t i = 0; saved != Settings.LearnedCd.end() && i < Rotations[pick].Skills.size(); i++)
			{
				auto value = saved->second.find(Rotations[pick].Skills[i].Key);
				float base = Rotations[pick].Skills[i].Cooldown;
				if (value != saved->second.end() && base > 0.0f && value->second >= base * 0.5f && value->second <= base * 1.05f)
				{
					Engine.SetLearnedCooldown((int)i, value->second);
				}
			}
			auto pace = Settings.LearnedCast.find(Rotations[pick].File);
			for (size_t i = 0; pace != Settings.LearnedCast.end() && i < Rotations[pick].Skills.size(); i++)
			{
				auto value = pace->second.find(Rotations[pick].Skills[i].Key);
				if (value != pace->second.end()) { Engine.SetLearnedCast((int)i, value->second); }
			}
		}
		Recharging.clear();
		PendingKeySkill = -1;
	}
	Engine.Lookahead     = Settings.Lookahead;
	Engine.KeyLead       = Settings.KeyAdvance;
	Engine.KeepAhead     = std::max(4, Settings.Upcoming + 1); // every tile on screen keeps its place in the queue
	Engine.CooldownScale = Settings.AssumeAlacrity ? 0.8f : 1.0f; // until boons are seen; then UpdateBoonsLocked decides
	Engine.SkipRecharging = Settings.SkipRecharging;
	if (Engine.DynamicWanted != WantDynamic() || Engine.PrefightOpener != Settings.PrefightOpener)
	{
		Engine.PrefightOpener = Settings.PrefightOpener;
		Engine.DynamicWanted = WantDynamic();
		Engine.Reset(); // the two modes count steps differently
	}
}

///----------------------------------------------------------------------------------------------------
/// Cast detection
///----------------------------------------------------------------------------------------------------
static void PushLog(const char* aSource, const char* aKind, uint32_t aId, const char* aName, rc::Match aResult)
{
	if (!EventLog.empty())
	{
		LogEntry& last = EventLog.back();
		bool sameRow = aId != 0 || strcmp(aKind, "health") == 0 || last.Name == (aName ? aName : "");
		if (sameRow && last.Id == aId && strcmp(last.Source, aSource) == 0 && strcmp(last.Kind, aKind) == 0 && last.Result == aResult)
		{
			last.Count++;
			last.Time = Now();
			if (aName) { last.Name = aName; }
			return;
		}
	}
	EventLog.push_back(LogEntry{ Now(), aSource, aKind, aId, aName ? aName : "", aResult, 1 });
	if (EventLog.size() > 1500) { EventLog.pop_front(); }
}

// Caller must hold Mutex. Moves a utility skill to the slot the player really has it in; whatever the rotation
// had in that slot takes the old one.
static void RemapSlotLocked(rc::Rotation& aRot, rc::Skill& aSkill, const std::string& aSlot)
{
	std::string old = aSkill.Slot;
	for (rc::Skill& other : aRot.Skills)
	{
		if (&other != &aSkill && other.Slot == aSlot)
		{
			other.Slot = old;
			Settings.SlotOverride[aRot.File][other.Key] = old;
		}
	}
	aSkill.Slot = aSlot;
	Settings.SlotOverride[aRot.File][aSkill.Key] = aSlot;
	SlotEvidence.clear();
	MarkDirty();

	const char* key = KeyLabelForSlot(aSlot);
	PendingAlert = "Rotation Coach: " + aSkill.Name + " is on your " + (aSlot == "util1" ? "1st" : aSlot == "util2" ? "2nd" : "3rd") +
				   " utility slot" + (key[0] ? std::string(" [") + key + "]" : "") + ". Updated.";
}

// Caller must hold Mutex. Adds evidence that aSkill sits in aSlot; enough of it moves the skill there.
static void NoteSlotEvidenceLocked(int aSkill, const std::string& aSlot, int aWeight)
{
	if (!Settings.AutoSlots || ActiveRotation < 0 || (size_t)ActiveRotation >= Rotations.size()) { return; }
	rc::Rotation& rot = Rotations[ActiveRotation];
	if (aSkill < 0 || (size_t)aSkill >= rot.Skills.size()) { return; }
	rc::Skill& skill = rot.Skills[aSkill];
	if (!IsUtilitySlot(skill.Slot) || !IsUtilitySlot(aSlot)) { return; }
	if (skill.Slot == aSlot) { SlotEvidence.erase(skill.Key); return; } // confirmed where it is
	int& score = SlotEvidence[skill.Key][aSlot];
	score += aWeight;
	if (score >= 3) { RemapSlotLocked(rot, skill, aSlot); }
}

static void FeedCombat(const char* aSource, const char* aKind, uint32_t aId, const char* aName, bool aIsBuff, bool aHitOnly = false, uint32_t aAgeMs = 0)
{
	std::lock_guard<std::mutex> lock(Mutex);
	uint64_t now = Now();

	// Hits with weapon skills that this build does not have, but another build for the same elite spec does: the
	// player is on that build's weapons (spear instead of hammer). Three within eight seconds switch to it.
	if (Settings.AutoBuild && Settings.RotationFile.empty() && !aIsBuff && strcmp(aKind, "hit") == 0 && aId && aId != rc::ID_WEAPON_SWAP &&
		ActiveRotation >= 0 && (size_t)ActiveRotation < Rotations.size() && !Engine.IsKnownId(aId))
	{
		const rc::Rotation& mine = Rotations[ActiveRotation];
		int other = -1, others = 0;
		for (size_t r = 0; r < Rotations.size(); r++)
		{
			const rc::Rotation& cand = Rotations[r];
			if ((int)r == ActiveRotation || cand.Profession != mine.Profession || cand.Specialization != mine.Specialization) { continue; }
			bool has = false;
			for (const rc::Skill& skill : cand.Skills)
			{
				bool weapon = skill.Slot.size() == 2 && skill.Slot[0] == 'w' && skill.Slot[1] >= '1' && skill.Slot[1] <= '5';
				has |= weapon && std::find(skill.Ids.begin(), skill.Ids.end(), aId) != skill.Ids.end();
			}
			if (has) { other = (int)r; others++; }
		}
		if (others == 1)
		{
			std::pair<int, uint64_t>& seen = ForeignHits[other];
			if (!seen.first || now - seen.second > 8000) { seen = { 0, now }; }
			if (++seen.first >= 3)
			{
				ForeignHits.clear();
				Settings.SpecChoice[std::to_string(mine.Profession) + ":" + std::to_string(mine.Specialization)] = Rotations[other].File;
				SettingsDirty    = true;
				SettingsDirtyAt  = now;
				ReselectRotation = true;
				PendingAlert     = "Rotation Coach: switched to " + Rotations[other].DisplayName() + " (you are using its weapons).";
			}
		}
	}

	if (ActiveRotation >= 0 && (size_t)ActiveRotation < Rotations.size() && aId && aId != rc::ID_WEAPON_SWAP)
	{
		rc::Rotation& mine = Rotations[ActiveRotation];

		// An event the addon has no ID for, but whose name is exactly one of the rotation's skills, is that skill
		// under another ID (buff applications and later hits often are). Remember it.
		if (!aIsBuff && !Engine.IsKnownId(aId) && aName && aName[0])
		{
			for (size_t i = 0; i < mine.Skills.size(); i++)
			{
				if (_stricmp(mine.Skills[i].Name.c_str(), aName) != 0) { continue; }
				mine.Skills[i].Ids.push_back(aId);
				Engine.AddId((int)i, aId);
				Settings.LearnedIds[mine.File][mine.Skills[i].Key].push_back(aId);
				MarkDirty();
			}
		}

		// Which utility key did the player press just before this skill went off? That is the slot it is in.
		// Not from buff ticks or late events: those arrive long after the press, next to some other key.
		const std::vector<int>* skills = (!aIsBuff && aAgeMs < 300) ? Engine.SkillsForId(aId) : nullptr;
		if (skills)
		{
			int      pressed   = -1;
			uint64_t pressedAt = 0;
			for (int i = 0; i < kSlotCount; i++)
			{
				if (IsUtilitySlot(kSlots[i]) && LastSlotPress[i] > pressedAt) { pressed = i; pressedAt = LastSlotPress[i]; }
			}
			if (pressed >= 0 && now - pressedAt < 600)
			{
				std::vector<int> copy = *skills; // a remap may touch the rotation
				for (int skill : copy)
				{
					if ((size_t)skill < mine.Skills.size() && IsUtilitySlot(mine.Skills[skill].Slot)) { NoteSlotEvidenceLocked(skill, kSlots[pressed], 2); }
				}
			}
		}
	}

	// A cast that starts right after the key for an expected skill, with an ID no rotation skill has,
	// is probably that skill under another ID. Collect it as a suggestion for the player to confirm.
	const rc::Rotation* rot = Engine.GetRotation();
	if (rot && Settings.LearnIds && strcmp(aKind, "cast") == 0 && aId && !Engine.IsKnownId(aId) &&
		PendingKeySkill >= 0 && (size_t)PendingKeySkill < rot->Skills.size() && now - PendingKeyAt < 700)
	{
		const rc::Skill& skill = rot->Skills[PendingKeySkill];
		PendingKeySkill = -1; // one cast per key press
		bool known = false;
		for (IdSuggestion& sug : Suggestions)
		{
			if (sug.File == rot->File && sug.SkillKey == skill.Key && sug.Id == aId) { sug.Count++; known = true; break; }
		}
		if (!known && Suggestions.size() < 32)
		{
			Suggestions.push_back(IdSuggestion{ rot->File, skill.Key, skill.Name, aId, aName ? aName : "", 1, false });
		}
	}

	Engine.EventAgeMs = aAgeMs;
	rc::Match result = Engine.OnCombat(aId, now, aHitOnly);
	Engine.EventAgeMs = 0;
	if (aIsBuff && result == rc::Match::None && !Settings.LogBuffs) { return; }
	PushLog(aSource, aKind, aId, aName, result);
}

// Caller must hold Mutex.
static void LogStateLocked(const char* aSource, const char* aKind, const std::string& aText)
{
	PushLog(aSource, aKind, 0, aText.c_str(), rc::Match::None);
}

// The enemy the player was fighting died: start over on the best step for a fresh target.
static void OnTargetKilled(const char* aSource)
{
	std::lock_guard<std::mutex> lock(Mutex);
	uint64_t now = Now();
	if (now - LastKillMs < 4000) { return; } // the same kill can arrive on the fast feed and again ~2.6s later on the slow one
	LastKillMs = now;
	LogStateLocked(aSource, "state", "Target killed");
	Engine.OnKill(now); // skills that come back on a kill (Radiant Justice) are ready again
	if (Settings.RestartOnKill && Engine.Started()) { Engine.SmartRestart(now); }
}

// Caller must hold Mutex.
static void SetDownLocked(bool aDown, const char* aSource)
{
	if (aDown == SelfDown) { return; }
	SelfDown = aDown;
	if (aDown) { SelfDownAt = Now(); }
	LogStateLocked(aSource, "state", aDown ? "Downed" : "Back up");
	if (!aDown) { Engine.SmartRestart(Now()); }
}

// Caller must hold Mutex.
static void NoteDamageTakenLocked(float aAmount)
{
	if (aAmount <= 0.0f) { return; }
	uint64_t now = Now();
	DamageTaken.emplace_back(now, aAmount);
	while (!DamageTaken.empty() && now - DamageTaken.front().first > 6000) { DamageTaken.pop_front(); }
}

// The "area" feed repeats what the "local" feed already reported, about 2.6 seconds later. Counted twice, a cast
// can advance the rotation a second time and teach a recharge of 2.6s. While the local feed is alive, hits from
// the area feed are therefore ignored; it is still used for kills and state changes, which only it carries.
static uint64_t ArcLocalAt = 0;
static uint64_t IncomingLocalAt = 0; // last hit on the player seen on the fast feed

// Record types ArcDPS added after the vendored header was written (evtc README, enum cbtstatechange).
static const uint8_t kArcBuffInitial = 18, kArcBuffApply = 69, kArcBuffChange = 70, kArcBuffRemoveAll = 72;
// ... and combat results by their current numbers: damage to a defiance bar, and "skill used".
static const uint8_t kArcResultDefiance = 10, kArcResultSkillUse = 11;

// Caller must hold Mutex. An enemy kind seen with a break bar is remembered, so the next fight against one
// starts with a reminder to keep crowd control ready.
static void NoteBarSpeciesLocked(uint32_t aSpecies)
{
	if (!aSpecies || std::find(Settings.BarSpecies.begin(), Settings.BarSpecies.end(), aSpecies) != Settings.BarSpecies.end()) { return; }
	if (Settings.BarSpecies.size() >= 400) { Settings.BarSpecies.erase(Settings.BarSpecies.begin()); }
	Settings.BarSpecies.push_back(aSpecies);
	SettingsDirty   = true;
	SettingsDirtyAt = Now();
}

static void OnArcEvent(void* aArgs, const char* aSource)
{
	EvCombatData* data = (EvCombatData*)aArgs;
	const int feed = strcmp(aSource, "arc-area") == 0 ? 1 : 0;
	if (data && !data->ev) { ArcTargetMsgs[feed]++; } // ArcDPS's "target changed" message has no event attached
	if (!data || !data->ev) { return; }
	ArcDPS::CombatEvent* ev = data->ev;
	bool self = data->src && data->src->IsSelf;

	const bool buffState = ev->IsStatechange == kArcBuffInitial || (ev->IsStatechange >= kArcBuffApply && ev->IsStatechange <= kArcBuffRemoveAll);
	ArcStateCounts[feed][(uint8_t)ev->IsStatechange]++;
	if (!ev->IsStatechange)
	{
		if (ev->IsActivation) { ArcActivationCounts[feed]++; }
		else if (ev->Buff)    { ArcBuffCounts[feed]++; }
		else                  { ArcResultCounts[feed][std::min<uint32_t>((uint32_t)ev->Result, 31)]++; }
	}

	// Every event is stamped with the moment it happened (timeGetTime). The difference to now is how late it
	// arrived: a few milliseconds on the fast feed, seconds on the slow one. Other record types use the field
	// for other data, so only combat and buff records are measured.
	uint32_t age = 0;
	if (!ev->IsStatechange || buffState)
	{
		// The time field does not run on this process's clock (a play log showed a constant offset of minutes),
		// but it does tick in milliseconds. The smallest "clock now minus time field" ever seen on the fast feed
		// is that offset; anything above it is how late this event arrived.
		int64_t raw = (int64_t)timeGetTime() - (int64_t)ev->Time;
		ArcRawDelta[feed] = raw;
		int64_t offset = ArcClockOffset.load();
		if (feed == 0 && (offset == INT64_MAX || raw < offset || raw - offset > 10000)) { ArcClockOffset = raw; offset = raw; }
		if (offset != INT64_MAX && raw >= offset && raw - offset < 10000)
		{
			age = (uint32_t)(raw - offset);
			ArcAgeMs[feed] = age;
			if (age > ArcAgeMaxMs[feed]) { ArcAgeMaxMs[feed] = age; }
			if (feed == 1) { AreaDelayMs = age; }
		}
	}

	// Alacrity (30328) and quickness (1187) on the player, whoever applied them. Since mid-2026 ArcDPS reports
	// buffs as their own record types; older builds flagged an ordinary combat record instead. Both are read.
	const bool boonId = ev->SkillID == 30328 || ev->SkillID == 1187;
	if (boonId && buffState)
	{
		std::lock_guard<std::mutex> lock(Mutex);
		uint64_t  now   = Now();
		uint64_t  at    = now - std::min<uint64_t>(age, now);
		uint64_t& until = ev->SkillID == 30328 ? AlacrityUntil : QuicknessUntil;
		bool onMe = data->dst && data->dst->IsSelf;
		if ((ev->IsStatechange == kArcBuffApply || ev->IsStatechange == kArcBuffInitial) && onMe)
		{
			// both boons stack in duration: each application adds its time to what is left
			BoonSeenAt = now;
			uint64_t duration = (uint64_t)std::clamp(ev->Value, 0, 30000);
			until = std::min(std::max(until, at) + duration, at + 30000);
		}
		else if (ev->IsStatechange == kArcBuffChange && onMe)
		{
			BoonSeenAt = now;
			until = at + std::min<uint64_t>(ev->OverstackValue, 30000); // the record carries the new duration
		}
		else if (ev->IsStatechange == kArcBuffRemoveAll && self) // here the source is the agent losing the buff
		{
			BoonSeenAt = now;
			until = now;
		}
	}
	else if (boonId && ev->Buff && !ev->BuffDamage && !ev->IsStatechange && !ev->IsActivation && data->dst && data->dst->IsSelf)
	{
		std::lock_guard<std::mutex> lock(Mutex);
		uint64_t  now   = Now();
		uint64_t& until = ev->SkillID == 30328 ? AlacrityUntil : QuicknessUntil;
		BoonSeenAt = now;
		if (ev->IsBuffRemove) { until = now; }
		else
		{
			uint64_t duration = (uint64_t)std::clamp(ev->Value, 0, 30000);
			uint64_t ends     = now + (duration > age ? duration - age : 0);
			if (ends > until) { until = ends; }
		}
	}

	// The buff the game gives while in the kit (Radiant Shroud in the Forge): shown in the log both ways, and when it
	// goes up while the addon still believes the player is on a weapon, the addon follows.
	if (buffState && !boonId)
	{
		bool on  = (ev->IsStatechange == kArcBuffApply || ev->IsStatechange == kArcBuffInitial) && data->dst && data->dst->IsSelf;
		bool off = ev->IsStatechange == kArcBuffRemoveAll && self;
		if (on || off)
		{
			std::lock_guard<std::mutex> lock(Mutex);
			const rc::Rotation* rot = Engine.GetRotation();
			if (rot && rot->DynKitBuff && ev->SkillID == rot->DynKitBuff)
			{
				uint64_t now = Now();
				char text[128];
				snprintf(text, sizeof(text), "%s %s (happened %.1fs ago)", data->skillname && data->skillname[0] ? data->skillname : "Kit buff", on ? "on" : "off", age / 1000.0f);
				LogStateLocked(aSource, "state", text);
				if (Engine.OnKitBuff(on, now - std::min<uint64_t>(age, now), now) == rc::Match::Advanced)
				{
					LogStateLocked(aSource, "state", on ? "In the kit: taken from its buff, the key was not counted" : "Out of the kit: taken from its buff, the key was not counted");
				}
				return;
			}
		}
	}

	// Buffs are not taken as evidence of a cast. The ones that carry a skill's name turned out to be that skill's
	// passive effect as often as its activation (Radiant Justice, Radiant Resolve), which no timing can tell apart.
	if (buffState) { return; }

	if (ev->IsStatechange)
	{
		if (!self) { return; }
		switch (ev->IsStatechange)
		{
			case ArcDPS::CBTS_WEAPSWAP:
				FeedCombat(aSource, "swap", rc::ID_WEAPON_SWAP, "Weapon Swap", false);
				break;
			case ArcDPS::CBTS_HEALTHPCTUPDATE:
			{
				std::lock_guard<std::mutex> lock(Mutex);
				SelfHealth = std::clamp((float)ev->DestinationAgent / 100.0f, 0.0f, 100.0f); // sent as percent * 100
				char text[32];
				snprintf(text, sizeof(text), "Health %.0f%%", SelfHealth);
				LogStateLocked(aSource, "health", text);
				break;
			}
			case ArcDPS::CBTS_CHANGEDOWN:
			case ArcDPS::CBTS_CHANGEDEAD:
			{
				std::lock_guard<std::mutex> lock(Mutex);
				SetDownLocked(true, aSource);
				break;
			}
			case ArcDPS::CBTS_CHANGEUP:
			{
				std::lock_guard<std::mutex> lock(Mutex);
				SetDownLocked(false, aSource);
				break;
			}
			default:
				break;
		}
		return;
	}

	if (!self)
	{
		// a hit on the player from someone else, on the fast feed: direct damage that landed
		bool hitMe = data->dst && data->dst->IsSelf && !ev->IsActivation && !ev->IsBuffRemove && !ev->Buff;
		if (hitMe)
		{
			bool local = strcmp(aSource, "arc-local") == 0;
			std::lock_guard<std::mutex> lock(Mutex);
			if (local) { IncomingLocalAt = Now(); }
			// count each hit once: from the fast feed if it carries hits on the player, otherwise from the slow one
			bool count = local || !IncomingLocalAt || Now() - IncomingLocalAt > 20000;
			if (count && ev->Result <= ArcDPS::CBTR_GLANCE && ev->Value != 0) { NoteDamageTakenLocked((float)abs(ev->Value)); }
			if (count)
			{
				char text[96];
				snprintf(text, sizeof(text), "%s (%d, result %d)", data->skillname ? data->skillname : "hit", (int)ev->Value, (int)ev->Result);
				PushLog(aSource, "taken", ev->SkillID, text, rc::Match::None);
			}
		}
		return;
	}
	ArcEventsSeen++;

	bool area = feed == 1;
	if (!area) { ArcLocalAt = Now(); }
	bool delayedCopy = area && ArcLocalAt && Now() - ArcLocalAt < 15000;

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
	if (ev->Result == ArcDPS::CBTR_KILLINGBLOW)
	{
		OnTargetKilled(aSource); // reported in place of a damage strike when the player's hit kills
		return;
	}
	// Who is being hit: an NPC carries its species in the profession field (elite spec 0xFFFFFFFF marks an NPC).
	if (data->dst && !data->dst->IsSelf && data->dst->ID)
	{
		bool     npc     = data->dst->Specialization == 0xFFFFFFFFu && (data->dst->Profession >> 16) != 0xFFFFu;
		uint32_t species = npc ? (data->dst->Profession & 0xFFFFu) : 0;
		std::lock_guard<std::mutex> lock(Mutex);
		uint64_t now = Now();
		ArcTargetId      = data->dst->ID;
		ArcTargetSpecies = species;
		if (ev->Result == kArcResultDefiance)
		{
			BreakbarAt = now; // one of the player's hits took points off a defiance bar
			NoteBarSpeciesLocked(species);
			BarAnnounced[data->dst->ID] = now;
		}
		else if (species && std::find(Settings.BarSpecies.begin(), Settings.BarSpecies.end(), species) != Settings.BarSpecies.end())
		{
			// known from an earlier fight to have a bar: say so once, when the fight with it starts
			uint64_t& said = BarAnnounced[data->dst->ID];
			if (!said || now - said > 120000)
			{
				said       = now;
				NoticeText = "This enemy has a break bar: keep crowd control ready";
				NoticeAt   = now;
			}
			if (BarAnnounced.size() > 200) { BarAnnounced.clear(); }
		}
	}
	if (ev->Result == kArcResultDefiance) { return; } // not a strike
	if (delayedCopy) { return; }
	if (ev->Result == kArcResultSkillUse)
	{
		// ArcDPS's "skill used" signal: a cast, whether or not anything was hit
		FeedCombat(aSource, "use", ev->SkillID, data->skillname, false, false, age);
		return;
	}
	// When the RealTime API is reporting cast starts, a hit only confirms the cast it belongs to.
	bool castsReported = RtCastAt && Now() - RtCastAt < 15000;
	FeedCombat(aSource, "hit", ev->SkillID, data->skillname, false, castsReported, age);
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
	if (agent->ID == RtSelfId) { RtSelfId = 0; RtAgentSeen.clear(); RtAgentEvents = 0; }
}

static void OnRtSkill(void* aArgs)
{
	RTAPI::CombatSkill* skill = (RTAPI::CombatSkill*)aArgs;
	if (!skill) { return; }
	std::lock_guard<std::mutex> lock(Mutex);
	if (RtSkillNames.size() > 4000) { RtSkillNames.clear(); }
	RtSkillNames[skill->ID] = std::string(skill->Name, strnlen(skill->Name, sizeof(skill->Name)));
}

// Caller must hold Mutex.
static void RtNoteAgentsLocked(uint32_t aSource, uint32_t aDestination)
{
	if (RtSelfId || (!aSource && !aDestination)) { return; }
	if (aSource) { RtAgentSeen[aSource]++; }
	if (aDestination && aDestination != aSource) { RtAgentSeen[aDestination]++; }
	RtAgentEvents++;
	if (RtAgentEvents < 25) { return; }
	uint32_t best = 0, bestCount = 0;
	for (const auto& seen : RtAgentSeen) { if (seen.second > bestCount) { best = seen.first; bestCount = seen.second; } }
	if (bestCount * 10 >= RtAgentEvents * 9) // on one side of at least 90% of the events
	{
		RtSelfId = best;
		RtAgentSeen.clear();
	}
	else if (RtAgentEvents > 400) { RtAgentSeen.clear(); RtAgentEvents = 0; } // start over, e.g. after a map change
}

static void OnRtSkillBegin(void* aArgs)
{
	RTAPI::CombatEvent* ev = (RTAPI::CombatEvent*)aArgs;
	if (!ev) { return; }
	{
		std::lock_guard<std::mutex> lock(Mutex);
		RtCastsRaw++;
		RtNoteAgentsLocked(ev->SourceID, ev->DestinationID);
	}
	if (!ev->SkillID) { return; }

	std::string name;
	{
		std::lock_guard<std::mutex> lock(Mutex);
		if (!RtSelfId)
		{
			// This addon may have loaded after the RealTime API announced the player's own agent. A cast of one of
			// the rotation's skills right after a key press is the player's.
			uint64_t pressed = 0;
			for (int i = 0; i < kSlotCount; i++) { pressed = std::max(pressed, LastSlotPress[i]); }
			if (ev->SourceID && Engine.IsKnownId(ev->SkillID) && pressed && Now() - pressed < 500) { RtSelfId = ev->SourceID; }
		}
		if (!RtSelfId || ev->SourceID != RtSelfId) { return; }
		RtEventsSeen++;
		RtCasts++;
		RtCastAt = Now();
		auto it = RtSkillNames.find(ev->SkillID);
		if (it != RtSkillNames.end()) { name = it->second; }
	}
	FeedCombat("rtapi", "cast", ev->SkillID, name.c_str(), false);
}

// A cast the game refused or cut short. The press is not a cast: take it back and say why.
static void OnRtCastFailed(void* aArgs, const char* aWhy)
{
	RTAPI::CombatEvent* ev = (RTAPI::CombatEvent*)aArgs;
	if (!ev) { return; }
	std::lock_guard<std::mutex> lock(Mutex);
	if (!RtSelfId || ev->SourceID != RtSelfId) { return; }
	RtFailed++;
	uint64_t now = Now();
	bool undone = ev->SkillID && Engine.CancelCast(ev->SkillID, now);
	std::string name;
	auto it = RtSkillNames.find(ev->SkillID);
	if (it != RtSkillNames.end()) { name = it->second; }
	PushLog("rtapi", "failed", ev->SkillID, (std::string(aWhy) + (name.empty() ? "" : ": " + name) + (undone ? " (cast taken back)" : "")).c_str(), rc::Match::None);
	NoticeText = aWhy;
	NoticeAt   = now;
}
static void OnRtOutOfRange(void* aArgs) { OnRtCastFailed(aArgs, "OUT OF RANGE"); }
static void OnRtObstructed(void* aArgs) { OnRtCastFailed(aArgs, "OBSTRUCTED"); }

static void OnRtHealth(void* aArgs)
{
	RTAPI::CombatHealthEvent* ev = (RTAPI::CombatHealthEvent*)aArgs;
	if (!ev) { return; }
	std::lock_guard<std::mutex> lock(Mutex);
	RtHealthEvents++;
	RtNoteAgentsLocked(ev->Base.SourceID, ev->Base.DestinationID);

	// a change to the player's own health: damage taken or healing received
	if (RtSelfId && ev->Base.DestinationID == RtSelfId && ev->Health != 0.0f)
	{
		if (ev->Health < 0.0f && !ArcLocalAt) { NoteDamageTakenLocked(-ev->Health); } // ArcDPS already counts hits when it is running
		if (Settings.MaxHealth > 0)
		{
			if (EstHealth < 0.0f) { EstHealth = (float)Settings.MaxHealth; }
			EstHealth   = std::clamp(EstHealth + ev->Health, 0.0f, (float)Settings.MaxHealth);
			EstHealthAt = Now();
		}
	}
	if (ev->Health >= 0.0f) { return; }
	// damage dealt by the player to someone else: that is the current target
	if (RtSelfId && ev->Base.SourceID == RtSelfId && ev->Base.DestinationID && ev->Base.DestinationID != RtSelfId) { RtTarget = ev->Base.DestinationID; }
}

// Counts a RealTime API combat event that the addon has no other use for yet, and logs the first few of each
// kind so a diagnostics paste shows what the game actually sends.
static void RtCountEvent(const char* aKind, void* aArgs)
{
	RTAPI::CombatEvent* ev = (RTAPI::CombatEvent*)aArgs;
	if (!ev) { return; }
	std::lock_guard<std::mutex> lock(Mutex);
	RtNoteAgentsLocked(ev->SourceID, ev->DestinationID);
	uint64_t count = ++RtEventCounts[aKind];
	if (count <= 3)
	{
		std::string name;
		auto it = RtSkillNames.find(ev->SkillID);
		if (it != RtSkillNames.end()) { name = it->second; }
		char text[160];
		snprintf(text, sizeof(text), "%s%s%s (%s)", aKind, name.empty() ? "" : ": ", name.c_str(),
				 !RtSelfId ? "?" : ev->SourceID == RtSelfId ? "by me" : ev->DestinationID == RtSelfId ? "on me" : "other");
		PushLog("rtapi", "event", ev->SkillID, text, rc::Match::None);
	}
}
#define RT_COUNTER(NAME) static void OnRtCount_##NAME(void* aArgs) { RtCountEvent(#NAME, aArgs); }
RT_COUNTER(BLOCK) RT_COUNTER(COMBO) RT_COUNTER(DOWN) RT_COUNTER(EVADE) RT_COUNTER(INTERRUPT) RT_COUNTER(INVULNERABILITY_ABSORB)
RT_COUNTER(MISSED_BY_SOURCE) RT_COUNTER(MISSED_TARGET) RT_COUNTER(RESIST) RT_COUNTER(SKILL_ABSORBED) RT_COUNTER(SKILL_END)
static const struct { const char* Event; void (*Handler)(void*); } kRtCounters[] = {
	{ EV_RTAPI_COMBAT_BLOCK, OnRtCount_BLOCK }, { EV_RTAPI_COMBAT_COMBO, OnRtCount_COMBO }, { EV_RTAPI_COMBAT_DOWN, OnRtCount_DOWN },
	{ EV_RTAPI_COMBAT_EVADE, OnRtCount_EVADE }, { EV_RTAPI_COMBAT_INTERRUPT, OnRtCount_INTERRUPT },
	{ EV_RTAPI_COMBAT_INVULNERABILITY_ABSORB, OnRtCount_INVULNERABILITY_ABSORB }, { EV_RTAPI_COMBAT_MISSED_BY_SOURCE, OnRtCount_MISSED_BY_SOURCE },
	{ EV_RTAPI_COMBAT_MISSED_TARGET, OnRtCount_MISSED_TARGET }, { EV_RTAPI_COMBAT_RESIST, OnRtCount_RESIST },
	{ EV_RTAPI_COMBAT_SKILL_ABSORBED, OnRtCount_SKILL_ABSORBED }, { EV_RTAPI_COMBAT_SKILL_END, OnRtCount_SKILL_END },
};

// One of the player's hits took points off a defiance bar: there is a bar up, and crowd control is wanted now.
static void OnRtBreakbar(void* aArgs)
{
	RTAPI::CombatBreakbarEvent* ev = (RTAPI::CombatBreakbarEvent*)aArgs;
	if (!ev) { return; }
	RtCountEvent("BREAKBAR", aArgs);
	std::lock_guard<std::mutex> lock(Mutex);
	if (RtSelfId && ev->Base.SourceID == RtSelfId && ev->Base.DestinationID != RtSelfId && ev->Points != 0.0f) { BreakbarAt = Now(); }
}

static void OnRtEnergy(void* aArgs)
{
	RTAPI::CombatEnergyEvent* ev = (RTAPI::CombatEnergyEvent*)aArgs;
	if (!ev) { return; }
	RtCountEvent("ENERGY", aArgs);
	std::lock_guard<std::mutex> lock(Mutex);
	if (RtSelfId && (ev->Base.SourceID == RtSelfId || ev->Base.DestinationID == RtSelfId)) { RtEnergy = ev->Energy; }
}

static void OnRtDeath(void* aArgs)
{
	RTAPI::CombatEvent* ev = (RTAPI::CombatEvent*)aArgs;
	if (!ev) { return; }
	{
		std::lock_guard<std::mutex> lock(Mutex);
		if (!RtTarget || (ev->SourceID != RtTarget && ev->DestinationID != RtTarget)) { return; }
		RtTarget = 0;
	}
	OnTargetKilled("rtapi");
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
		// Windows turns the second of two quick presses into a "double click" message when the window asks for
		// them. It is still a press: without these, a fast second Mouse4/5 press would be lost.
		case WM_MBUTTONDOWN:
		case WM_MBUTTONDBLCLK:
			vk = VK_MBUTTON;
			break;
		case WM_XBUTTONDOWN:
		case WM_XBUTTONDBLCLK:
			vk = GET_XBUTTON_WPARAM(wParam) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2;
			break;
		default:
			return 1;
	}

	if (!Settings.Enabled || !MumbleLink) { return 1; }
	if (!Settings.KeyAdvance && !Settings.LearnIds) { return 1; }
	if (MumbleLink->Context.IsTextboxFocused || MumbleLink->Context.IsMapOpen) { return 1; }
	if (TypingInOverlay.load()) { return 1; } // typing into a Nexus or addon text field, not playing

	for (int i = 0; i < kSlotCount; i++)
	{
		if (ParsedKeys[i].Vk != vk || !ModifiersMatch(ParsedKeys[i])) { continue; }

		// Out of combat only one key matters: F4 in dynamic mode, because the benchmark openers enter the Forge
		// before the pull. Everything else is ignored there (weapon swap has no recharge out of combat, and
		// skills pressed while running around are not rotation steps).
		if (!InCombat && Now() - LastCombatMs > 1500)
		{
			if (strcmp(kSlots[i], "swap") == 0)
			{
				// no recharge and no rotation step out of combat, but it changes which weapon the next fight starts on
				std::lock_guard<std::mutex> lock(Mutex);
				Engine.OnSwapOutOfCombat(Now());
				continue;
			}
			if (strcmp(kSlots[i], "f4") != 0 || !Settings.KeyAdvance)
			{
				// A stance, signet or virtue used before the pull is recharging when the fight starts, and the hit
				// it reports is only believed with its key press. So the press is noted, without moving the rotation.
				bool weapon = kSlots[i][0] == 'w';
				if (!weapon && Settings.KeyAdvance)
				{
					std::lock_guard<std::mutex> lock(Mutex);
					Engine.NoteOwnKey(kSlots[i], Now());
				}
				continue;
			}
			std::lock_guard<std::mutex> lock(Mutex);
			if (!Engine.IsDynamic()) { continue; }
			rc::Match pre = Engine.OnKey(kSlots[i], Now());
			if (pre != rc::Match::None) { PushLog("key", "press", 0, "Profession 4 (F4), before the pull", pre); }
			continue;
		}

		std::lock_guard<std::mutex> lock(Mutex);
		uint64_t now = Now();
		// remember which skill this key was meant for, before the press moves the rotation on
		LastSlotPress[i] = now;

		// The rotation wants a utility skill now, and the player presses a different utility key that nothing in the
		// rotation is waiting for: weaker evidence that the wanted skill is in that slot (it adds up over repeats).
		if (IsUtilitySlot(kSlots[i]) && Engine.ExpectedSkillForSlot(kSlots[i]) < 0)
		{
			int candidate = -1, candidates = 0;
			for (int u = 0; u < kSlotCount; u++)
			{
				if (u == i || !IsUtilitySlot(kSlots[u])) { continue; }
				int wanted = Engine.ExpectedSkillForSlot(kSlots[u]);
				if (wanted >= 0 && now - LastSlotPress[u] > 3000) { candidate = wanted; candidates++; }
			}
			if (candidates == 1) { NoteSlotEvidenceLocked(candidate, kSlots[i], 1); }
		}

		int expected = Engine.ExpectedSkillForSlot(kSlots[i]);
		if (expected >= 0) { PendingKeySkill = expected; PendingKeyAt = now; }

		if (!Settings.KeyAdvance) { continue; }
		// before the press is handled: which key was being asked for
		std::string askedSlot;
		if (const rc::Rotation* rot = Engine.GetRotation())
		{
			if (const rc::Step* head = Engine.StepAt(Engine.Position())) { askedSlot = rot->Skills[head->Skill].Slot; }
		}
		rc::Match result = Engine.OnKey(kSlots[i], now);
		if (result != rc::Match::None) { PushLog("key", "press", 0, kSlotLabels[i], result); }
		// a weapon skill key (not the auto attack) other than the one asked for, while a weapon skill was asked for
		bool weaponKey = kSlots[i][0] == 'w' && kSlots[i][1] >= '2' && kSlots[i][1] <= '5';
		bool askedWeapon = askedSlot.size() == 2 && askedSlot[0] == 'w' && askedSlot[1] >= '2' && askedSlot[1] <= '5';
		if (result == rc::Match::None && weaponKey && askedWeapon && askedSlot != kSlots[i]) { WrongKeyAt = now; }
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

// The font to draw text of a given pixel size with. Nexus keeps the game's typeface loaded at two sizes; drawing
// with the one at or just above the wanted size keeps letters sharp, where stretching one small font blurs them.
static ImFont* TextFont(float aSize)
{
	ImFont* normal = NexusLink ? (ImFont*)NexusLink->Font : nullptr;
	ImFont* big    = NexusLink ? (ImFont*)NexusLink->FontBig : nullptr;
	if (normal && normal->FontSize + 0.5f >= aSize) { return normal; }
	if (big)    { return big; }
	if (normal) { return normal; }
	return ImGui::GetFont();
}

// The overlay's size: one value, or one per profession when the layout is kept per profession.
static float& ScaleRef()
{
	if (!Settings.LayoutPerProf) { return Settings.Scale; }
	auto found = Settings.ScaleByProf.find(std::to_string(LastProf));
	if (found == Settings.ScaleByProf.end()) { found = Settings.ScaleByProf.emplace(std::to_string(LastProf), Settings.Scale).first; }
	return found->second;
}

static void OutlinedText(ImDrawList* aDl, float aSize, ImVec2 aPos, ImU32 aCol, const char* aText, float aAlpha)
{
	ImFont* font   = TextFont(aSize);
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
	float Cooldown  = 0.0f; // estimated seconds left; > 0 draws a countdown
	float CooldownTotal = 0.0f; // the whole recharge, for the clock sweep; 0 = unknown, darken the whole tile
	ImU32 BorderCol = 0;    // 0 = the weapon set's colour
	const std::string* SwapFrom = nullptr; // weapon swap tile: the sets it goes from and to
	const std::string* SwapTo   = nullptr;
};

static void DrawSkill(ImDrawList* aDl, const rc::Skill& aSkill, ImVec2 aPos, float aSize, const IconStyle& aStyle)
{
	ImVec2 max(aPos.x + aSize, aPos.y + aSize);
	float  rounding = aSize * 0.10f;
	float  alpha    = aStyle.Done ? aStyle.Alpha * 0.45f : aStyle.Alpha;
	ImU32  tint     = IM_COL32(255, 255, 255, (int)(255 * alpha));

	Texture_t* tex = aStyle.SwapTo ? nullptr : GetIcon(aSkill.Icon);
	if (aStyle.SwapTo)
	{
		// Weapon swap has no game icon: a tile that fades from the weapon in hand to the one swapped to,
		// with two opposing arrows, so it stands out from skill icons at a glance.
		ImU32 from = SetColor(aStyle.SwapFrom ? *aStyle.SwapFrom : std::string("swap"), alpha * 0.55f);
		ImU32 to   = SetColor(*aStyle.SwapTo, alpha * 0.85f);
		aDl->AddRectFilled(aPos, max, IM_COL32(14, 15, 20, (int)(235 * alpha)), rounding);
		float inset = aSize * 0.06f;
		aDl->AddRectFilledMultiColor(ImVec2(aPos.x + inset, aPos.y + inset), ImVec2(max.x - inset, max.y - inset), from, to, to, from);

		ImU32 white = IM_COL32(255, 255, 255, (int)(245 * alpha));
		ImU32 dark  = IM_COL32(0, 0, 0, (int)(200 * alpha));
		float t     = std::max(2.0f, aSize * 0.075f);
		auto arrow = [&](float aY, bool aRight, ImU32 aCol, float aThick, float aGrow)
		{
			float x0   = aPos.x + aSize * (aRight ? 0.20f : 0.80f);
			float x1   = aPos.x + aSize * (aRight ? 0.66f : 0.34f);
			float tip  = aPos.x + aSize * (aRight ? 0.82f : 0.18f) + (aRight ? aGrow : -aGrow);
			float y    = aPos.y + aSize * aY;
			float head = aSize * 0.13f + aGrow;
			aDl->AddLine(ImVec2(x0, y), ImVec2(x1, y), aCol, aThick);
			aDl->AddTriangleFilled(ImVec2(tip, y), ImVec2(x1, y - head), ImVec2(x1, y + head), aCol);
		};
		arrow(0.50f, true, dark, t + 3.0f, 2.0f);
		arrow(0.76f, false, dark, t + 3.0f, 2.0f);
		arrow(0.50f, true, white, t, 0.0f);
		arrow(0.76f, false, white, t, 0.0f);
	}
	else if (tex)
	{
		// trim the dark frame that is baked into GW2 skill icons
		ImU32 iconTint = Settings.BigKeys && aStyle.ShowKey ? IM_COL32(255, 255, 255, (int)(110 * alpha)) : tint; // faint behind a large key
		aDl->AddImageRounded((ImTextureID)tex->Resource, aPos, max, ImVec2(0.07f, 0.07f), ImVec2(0.93f, 0.93f), iconTint, rounding);
	}
	else
	{
		aDl->AddRectFilled(aPos, max, IM_COL32(20, 22, 28, (int)(220 * alpha)), rounding);
		std::string label = aSkill.Set == "swap" ? "SWAP" : aSkill.Name.substr(0, 4);
		float  fontSize = aSize * 0.30f;
		ImVec2 size     = TextFont(fontSize)->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label.c_str());
		aDl->AddText(TextFont(fontSize), fontSize, ImVec2(aPos.x + (aSize - size.x) * 0.5f, aPos.y + (aSize - size.y) * 0.5f),
					 SetColor(aSkill.Set, alpha), label.c_str());
	}

	aDl->AddRect(aPos, max, aStyle.BorderCol ? aStyle.BorderCol : SetColor(aStyle.SwapTo ? *aStyle.SwapTo : aSkill.Set, alpha), rounding, ImDrawCornerFlags_All, aStyle.Border);

	if (aStyle.ShowKey && Settings.ShowKeys)
	{
		const char* key = KeyLabelForSlot(aSkill.Slot);
		if (key && key[0])
		{
			float  fontSize = std::max(11.0f, aSize * (Settings.BigKeys ? 0.62f : 0.34f));
			ImVec2 size     = TextFont(fontSize)->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, key);
			float  room     = aSize * 0.86f; // long labels such as "Mouse5" shrink to stay inside the icon
			if (size.x > room) { fontSize = std::max(8.0f, fontSize * room / size.x); size = TextFont(fontSize)->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, key); }
			ImVec2 at = Settings.BigKeys ? ImVec2(aPos.x + (aSize - size.x) * 0.5f, aPos.y + (aSize - size.y) * 0.5f) // the key is the tile
										 : ImVec2(aPos.x + aSize * 0.08f, aPos.y + aSize * 0.03f);
			OutlinedText(aDl, fontSize, at, tint, key, alpha);
		}
	}

	if (aStyle.Optional)
	{
		float fontSize = std::max(10.0f, aSize * 0.30f);
		OutlinedText(aDl, fontSize, ImVec2(max.x - fontSize * 0.75f, max.y - fontSize * 1.1f),
					 IM_COL32(255, 220, 120, (int)(255 * alpha)), "?", alpha);
	}

	if (aStyle.Cooldown > 0.15f && !aStyle.Done)
	{
		char text[8];
		snprintf(text, sizeof(text), "%.0f", ceilf(aStyle.Cooldown));
		float  fontSize = std::max(11.0f, aSize * 0.42f);
		ImVec2 size     = TextFont(fontSize)->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text);
		ImU32 dark = IM_COL32(0, 0, 0, (int)(150 * aStyle.Alpha));
		float part = aStyle.CooldownTotal > 0.0f ? std::clamp(aStyle.Cooldown / aStyle.CooldownTotal, 0.0f, 1.0f) : 1.0f;
		if (part >= 0.995f) { aDl->AddRectFilled(aPos, max, dark, rounding); }
		else
		{
			// The game's own look: the dark part is what is left of the recharge and shrinks clockwise from the top.
			// Drawn as fans of at most a quarter turn each (a filled path has to be convex), clipped to the tile.
			const float pi = 3.14159265f;
			ImVec2 centre(aPos.x + aSize * 0.5f, aPos.y + aSize * 0.5f);
			float  from = -pi * 0.5f + (1.0f - part) * 2.0f * pi, to = pi * 1.5f;
			aDl->PushClipRect(aPos, max, true);
			for (float a = from; a < to - 0.001f; )
			{
				float b = std::min(to, a + pi * 0.5f);
				aDl->PathLineTo(centre);
				aDl->PathArcTo(centre, aSize, a, b, 8);
				aDl->PathFillConvex(dark);
				a = b;
			}
			aDl->PopClipRect();
		}
		if (Settings.BigKeys && aStyle.ShowKey) { fontSize *= 0.55f; size = TextFont(fontSize)->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text); } // the key keeps the middle
		OutlinedText(aDl, fontSize, Settings.BigKeys && aStyle.ShowKey ? ImVec2(max.x - size.x - aSize * 0.06f, max.y - size.y - aSize * 0.02f)
																		 : ImVec2(aPos.x + (aSize - size.x) * 0.5f, aPos.y + (aSize - size.y) * 0.5f),
					 IM_COL32(255, 255, 255, (int)(235 * aStyle.Alpha)), text, aStyle.Alpha);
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

	const float scale = ScaleRef() * (NexusLink && NexusLink->Scaling > 0.1f ? NexusLink->Scaling : 1.0f);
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

	// one saved position, or one per profession
	char windowName[64];
	if (Settings.LayoutPerProf) { snprintf(windowName, sizeof(windowName), "Rotation Coach##overlay_p%u", (unsigned)LastProf); }
	else                        { snprintf(windowName, sizeof(windowName), "Rotation Coach##overlay"); }
	if (ImGui::Begin(windowName, nullptr, flags))
	{
		ImDrawList* dl     = ImGui::GetWindowDrawList();
		ImVec2      origin = ImGui::GetCursorScreenPos();
		size_t      pos    = Engine.Position();

		// columns: [previous] [CURRENT] [next] [next] ...
		struct Column { size_t Pos; const rc::Step* Step; float Icon; float Width; int Kind; int Ahead; };
		std::vector<Column> columns;
		auto addColumn = [&](size_t aPos, int aKind)
		{
			const rc::Step* step = Engine.StepAt(aPos);
			if (!step) { return; }
			float icon      = aKind == 0 ? big : small;
			float instSize  = aKind == 0 ? inst : inst * 0.72f;
			float withWidth = step->With.empty() ? 0.0f : step->With.size() * instSize + (step->With.size() - 1) * gap * 0.5f;
			if (Settings.InstantsInline || Settings.InstantStrip) { withWidth = 0.0f; } // drawn in the row itself, or on the strip
			columns.push_back(Column{ aPos, step, icon, std::max(icon, withWidth), aKind, 0 });
		};
		// Instants belong to the skill they are pressed during. Casting that skill moves the rotation on, but its
		// instants are still owed: for a few seconds they stay lit next to the finished skill until pressed.
		std::vector<int> owed; // indexes into the previous step's With
		if (Engine.PreviousPosition() >= 0 && Engine.LastAdvanceMs() && now - Engine.LastAdvanceMs() < 4000)
		{
			const rc::Step* prev = Engine.StepAt((size_t)Engine.PreviousPosition());
			for (size_t w = 0; prev && w < prev->With.size(); w++)
			{
				if (!Engine.IsWithDone((size_t)Engine.PreviousPosition(), w) && Engine.Remaining(prev->With[w], now) <= 1.0f) { owed.push_back((int)w); }
			}
		}
		auto isOwed = [&](const Column& aCol, size_t aWith) { return aCol.Kind < 0 && std::find(owed.begin(), owed.end(), (int)aWith) != owed.end(); };

		// the dimmed tile on the left is the step the player really just did; there is none right after a restart
		bool owedInRow = !owed.empty() && !Settings.InstantStrip; // with the strip, owed instants light up there instead
		if ((Settings.ShowPrevious || owedInRow) && Engine.PreviousPosition() >= 0) { addColumn((size_t)Engine.PreviousPosition(), -1); }
		addColumn(pos, 0);
		// only steps that will really come up: one whose skill is still recharging at its turn is not shown
		{
			int ahead = 0;
			for (size_t next : Engine.Preview(Settings.Upcoming, now))
			{
				size_t before = columns.size();
				addColumn(next, 1);
				if (columns.size() > before) { columns.back().Ahead = ahead++; }
			}
		}

		float x = origin.x;
		// The row reads like the guide's notation: NOW > next > next > next. On every step the queue slides one
		// place to the left, so the tile that was next visibly becomes the one to press.
		const float chevron = 15.0f * scale;
		float       slide   = 0.0f;
		if (Engine.LastAdvanceMs() && now >= Engine.LastAdvanceMs() && now - Engine.LastAdvanceMs() < 150)
		{
			float left = 1.0f - (float)(now - Engine.LastAdvanceMs()) / 150.0f;
			slide = left * left * (small + gap + chevron);
		}
		bool  slid     = false;
		float instRowY = origin.y + big + gap * 0.7f;
		bool  anyWith  = false;
		float labelRow = 0.0f; // height used by "swap to" labels under the icons

		// The weapon set used by the nearest step before / after a position.
		auto isWeapon = [&](const std::string& aSet) { return std::find(rot->Weapons.begin(), rot->Weapons.end(), aSet) != rot->Weapons.end(); };
		auto weaponNear = [&](size_t aFrom, bool aForward) -> std::string
		{
			for (size_t i = 1; i <= 12; i++)
			{
				if (!aForward && aFrom < i) { break; }
				const rc::Step* step = Engine.StepAt(aForward ? aFrom + i : aFrom - i);
				if (!step) { break; }
				if (isWeapon(rot->Skills[step->Skill].Set)) { return rot->Skills[step->Skill].Set; }
			}
			return std::string();
		};

		for (const Column& col : columns)
		{
			const rc::Skill& skill = rot->Skills[col.Step->Skill];
			IconStyle style;
			style.Optional = col.Step->Optional;
			// each step further away is a little fainter
			float ahead    = col.Kind == 1 ? std::max(0.45f, 0.95f - 0.13f * (float)col.Ahead) : 1.0f;
			style.Alpha    = col.Kind < 0 ? 0.30f : ahead;
			style.Border   = col.Kind == 0 ? 3.0f * scale : 1.5f * scale;
			// Only the skill to press now shows a recharge countdown. A later tile is planned for when it is back,
			// and a number on it reads as "this is wrong".
			if (col.Kind == 0)
			{
				style.Cooldown      = Engine.Remaining(col.Step->Skill, now);
				style.CooldownTotal = Engine.EffectiveCooldown(col.Step->Skill);
				// greyed while the skill just pressed is still to land (see the "Wait" line below the row)
				if (!skill.To.empty() && Engine.PendingLead(now) >= 0) { style.Alpha = 0.40f; }
			}
			// a tile that has just joined the preview fades in instead of popping up
			if (col.Kind == 1)
			{
				auto seen = TileSeen.emplace(col.Step->Skill, now).first;
				ahead *= std::clamp((float)(now - seen->second) / 160.0f, 0.15f, 1.0f);
				style.Alpha = ahead;
			}

			if (col.Kind >= 0 && !slid) { x += slide; slid = true; }
			if (col.Kind == 1)
			{
				float cx = x + chevron * 0.5f - gap * 0.5f, cy = origin.y + big * 0.5f;
				float w  = 3.5f * scale, h = 6.5f * scale;
				ImVec2 points[3] = { ImVec2(cx - w, cy - h), ImVec2(cx + w, cy), ImVec2(cx - w, cy + h) };
				dl->AddPolyline(points, 3, IM_COL32(0, 0, 0, (int)(170 * ahead)), false, 4.5f * scale);
				dl->AddPolyline(points, 3, IM_COL32(255, 255, 255, (int)(210 * ahead)), false, 2.0f * scale);
				x += chevron;
			}
			if (col.Kind < 0 && owedInRow) { style.Alpha = 0.60f; style.Done = true; } // cast, with instants still to press

			if (col.Kind == 0)
			{
				// short pulse whenever the rotation moves forward
				uint64_t since = now - Engine.LastAdvanceMs();
				if (Engine.LastAdvanceMs() && since < 300)
				{
					// right: a green flash on the border as the queue moves
					style.Border   += (1.0f - since / 300.0f) * 4.0f * scale;
					style.BorderCol = IM_COL32(110, 255, 130, 255);
				}
				uint64_t wrong = WrongKeyAt.load();
				if (wrong && now >= wrong && now - wrong < 350)
				{
					// wrong: a weapon key that is not this one
					style.Border    = (3.0f + (1.0f - (now - wrong) / 350.0f) * 4.0f) * scale;
					style.BorderCol = IM_COL32(255, 70, 60, 255);
				}
			}

			ImVec2 iconPos(x + (col.Width - col.Icon) * 0.5f, origin.y + (big - col.Icon) * 0.5f);

			// weapon swap: say which weapon it goes to
			std::string swapFrom, swapTo;
			if (skill.Set == "swap")
			{
				swapTo   = weaponNear(col.Pos, true);
				swapFrom = weaponNear(col.Pos, false);
				if (swapFrom.empty()) { swapFrom = Engine.CurrentWeapon(); }
				if (!swapTo.empty())
				{
					style.SwapTo   = &swapTo;
					style.SwapFrom = swapFrom.empty() ? nullptr : &swapFrom;
					if (col.Kind == 0) { style.Border += 1.5f * scale * (0.5f + 0.5f * sinf((float)(now % 100000) / 130.0f)); } // gentle pulse when it is time to swap
				}
			}
			DrawSkill(dl, skill, iconPos, col.Icon, style);

			if (style.SwapTo)
			{
				std::string label    = rot->SetName(swapTo);
				float       fontSize = std::max(11.0f, col.Icon * (col.Kind == 0 ? 0.24f : 0.28f));
				ImFont*     font     = TextFont(fontSize);
				ImVec2      size     = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label.c_str());
				float       room     = col.Width + gap * 0.8f;
				if (size.x > room) { fontSize *= room / size.x; size = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label.c_str()); }
				OutlinedText(dl, fontSize, ImVec2(x + (col.Width - size.x) * 0.5f, instRowY), SetColor(swapTo, style.Alpha), label.c_str(), style.Alpha);
				labelRow = std::max(labelRow, size.y);
			}

			// How far the skill just used is into its cast: when the bar is full, the next key press counts. The queue
			// takes one press ahead of the game at most, so this is the rhythm to press in.
			if (Settings.TimingBar && col.Kind == 0 && Engine.PreviousPosition() >= 0 && Engine.LastAdvanceMs() && now >= Engine.LastAdvanceMs())
			{
				const rc::Step* prev = Engine.StepAt((size_t)Engine.PreviousPosition());
				float total   = prev ? Engine.CastTime(prev->Skill) * 1000.0f : 0.0f;
				float elapsed = (float)(now - Engine.LastAdvanceMs());
				if (prev && rot->Skills[prev->Skill].To.empty() && total > 250.0f && elapsed < total)
				{
					float h = std::max(3.0f, 4.0f * scale), y0 = iconPos.y + col.Icon + 2.0f * scale;
					dl->AddRectFilled(ImVec2(iconPos.x, y0), ImVec2(iconPos.x + col.Icon, y0 + h), IM_COL32(0, 0, 0, 170), h * 0.5f);
					dl->AddRectFilled(ImVec2(iconPos.x, y0), ImVec2(iconPos.x + col.Icon * (elapsed / total), y0 + h), IM_COL32(255, 255, 255, 220), h * 0.5f);
					labelRow = std::max(labelRow, h + 2.0f * scale);
				}
			}

			if (!col.Step->With.empty() && Settings.InstantsInline && !Settings.InstantStrip)
			{
				// "2 + Effulgent Stance + F1 + F2": the instants follow their skill in the same row, joined by a plus
				float   tile     = (col.Kind == 0 || (col.Kind < 0 && !owed.empty())) ? small : small * 0.86f;
				float   plusSize = std::max(12.0f, tile * 0.42f);
				ImFont* font     = TextFont(plusSize);
				ImVec2  plusDim  = font->CalcTextSizeA(plusSize, FLT_MAX, 0.0f, "+");
				float   wx       = x + col.Width;
				for (size_t w = 0; w < col.Step->With.size(); w++)
				{
					// an instant that is still recharging is not something to press: leave it out of the row
					bool done = Engine.IsWithDone(col.Pos, w);
					if (!done && Engine.Remaining(col.Step->With[w], now) > 1.0f) { continue; }
					if (col.Kind < 0 && !done && !isOwed(col, w)) { continue; }
					float midY = origin.y + big * 0.5f;
					OutlinedText(dl, plusSize, ImVec2(wx + gap * 0.35f, midY - plusDim.y * 0.5f), IM_COL32(255, 255, 255, (int)(220 * style.Alpha)), "+", style.Alpha);
					wx += plusDim.x + gap * 0.7f;

					IconStyle wstyle;
					wstyle.Alpha  = style.Alpha;
					wstyle.Border = 1.5f * scale;
					wstyle.Done   = Engine.IsWithDone(col.Pos, w);
					if (col.Kind == 0) { wstyle.Cooldown = Engine.Remaining(col.Step->With[w], now); }
					if (isOwed(col, w))
					{
						wstyle.Alpha  = 1.0f;
						wstyle.Border = (2.5f + 2.0f * (0.5f + 0.5f * sinf((float)(now % 100000) / 110.0f))) * scale;
					}
					DrawSkill(dl, rot->Skills[col.Step->With[w]], ImVec2(wx, midY - tile * 0.5f), tile, wstyle);
					wx += tile;
				}
				x = wx - col.Width; // the shared "next column" step below adds the width back
			}
			else if (!col.Step->With.empty() && !Settings.InstantStrip)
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
					if (col.Kind >= 0) { wstyle.Cooldown = Engine.Remaining(col.Step->With[w], now); }
					if (!wstyle.Done && wstyle.Cooldown > 1.0f) { wstyle.Alpha *= 0.35f; } // recharging: clearly not for now
					if (isOwed(col, w)) { wstyle.Alpha = 1.0f; wstyle.Border = 3.0f * scale; }
					DrawSkill(dl, rot->Skills[col.Step->With[w]], ImVec2(wx, instRowY), instSize, wstyle);
					wx += instSize + gap * 0.5f;
				}
			}
			x += col.Width + gap;
		}

		float width  = std::max(x - slide - gap - origin.x, big); // the slide does not resize the window
		float below  = std::max(anyWith ? inst : 0.0f, labelRow);
		float height = big + (below > 0.0f ? gap * 0.7f + below : 0.0f);

		// forget fade-in times of tiles that have left the preview
		for (auto it = TileSeen.begin(); it != TileSeen.end(); )
		{
			bool shown = false;
			for (const Column& col : columns) { shown |= col.Kind == 1 && col.Step->Skill == it->first; }
			it = shown ? std::next(it) : TileSeen.erase(it);
		}

		// The strip: every instant of the build has a fixed spot here and lights up when it is to be pressed, with
		// the skill being asked for or still owed from the one just cast. The row above never has to make room.
		if (Settings.InstantStrip)
		{
			static const rc::Rotation* stripFor = nullptr;
			static std::vector<int>    strip;
			if (stripFor != rot)
			{
				stripFor = rot;
				strip.clear();
				auto add = [&](int aSkill) { if (aSkill >= 0 && std::find(strip.begin(), strip.end(), aSkill) == strip.end()) { strip.push_back(aSkill); } };
				for (const rc::Step& step : rot->Opener) { for (int w : step.With) { add(w); } }
				for (const rc::Step& step : rot->Loop)   { for (int w : step.With) { add(w); } }
				for (const auto& state : rot->Dyn)
				{
					for (const rc::DynEntry& entry : state.second.Priority)
					{
						for (int w : entry.With)      { add(w); }
						for (int w : entry.WithFirst) { add(w); }
					}
				}
				for (int w : rot->DynWeave) { add(w); }
				auto order = [&](int aSkill) { for (int i = 0; i < kSlotCount; i++) { if (rot->Skills[aSkill].Slot == kSlots[i]) { return i; } } return kSlotCount; };
				std::stable_sort(strip.begin(), strip.end(), [&](int a, int b) { return order(a) < order(b); });
			}
			if (!strip.empty())
			{
				std::vector<int> wanted;
				const rc::Step* head = Engine.StepAt(pos);
				for (size_t w = 0; head && w < head->With.size(); w++)
				{
					if (!Engine.IsWithDone(pos, w) && Engine.Remaining(head->With[w], now) <= 1.0f) { wanted.push_back(head->With[w]); }
				}
				const rc::Step* prev = Engine.PreviousPosition() >= 0 ? Engine.StepAt((size_t)Engine.PreviousPosition()) : nullptr;
				for (int w : owed) { if (prev && (size_t)w < prev->With.size()) { wanted.push_back(prev->With[w]); } }
				// An instant that was asked for stays lit until it is pressed, however long that takes. There is no
				// timer on it: it goes dark only when pressed (it then recharges) or when the fight is over. Someone
				// new to the build needs time to find the key.
				if (!Engine.Started()) { CarriedInstants.clear(); }
				for (int skill : wanted) { CarriedInstants.emplace(skill, now); }
				for (auto it = CarriedInstants.begin(); it != CarriedInstants.end(); )
				{
					bool keep = Engine.Remaining(it->first, now) <= 1.0f;
					if (keep && std::find(wanted.begin(), wanted.end(), it->first) == wanted.end()) { wanted.push_back(it->first); }
					it = keep ? std::next(it) : CarriedInstants.erase(it);
				}

				float tile = inst * 1.15f, sx = origin.x, sy = origin.y + height + gap * 0.7f;
				for (int skill : strip)
				{
					bool lit = std::find(wanted.begin(), wanted.end(), skill) != wanted.end();
					IconStyle sstyle;
					sstyle.Alpha         = lit ? 1.0f : 0.30f;
					sstyle.Border        = lit ? (2.0f + 2.0f * (0.5f + 0.5f * sinf((float)(now % 100000) / 110.0f))) * scale : 1.0f * scale;
					sstyle.Cooldown      = Engine.Remaining(skill, now);
					sstyle.CooldownTotal = Engine.EffectiveCooldown(skill);
					if (lit) { sstyle.BorderCol = IM_COL32(255, 214, 110, 255); }
					DrawSkill(dl, rot->Skills[skill], ImVec2(sx, sy), tile, sstyle);
					sx += tile + gap * 0.6f;
				}
				width  = std::max(width, sx - gap * 0.6f - origin.x);
				height += gap * 0.7f + tile;
			}
		}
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
			if (owedInRow)
			{
				const rc::Step* prev = Engine.StepAt((size_t)Engine.PreviousPosition());
				std::string     list;
				for (int w : owed)
				{
					const char* wkey = KeyLabelForSlot(rot->Skills[prev->With[w]].Slot);
					list += std::string(list.empty() ? "" : "  ") + (wkey[0] ? wkey : rot->Skills[prev->With[w]].Name.c_str());
				}
				ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(SetColor("instant", 1.0f)), "Also press: %s", list.c_str());
			}

			std::string title    = skill.Name;
			std::string titleSet = skill.Set;
			if (skill.Set == "swap")
			{
				std::string to = weaponNear(pos, true);
				if (!to.empty()) { title = "Swap to " + rot->SetName(to); titleSet = to; }
			}
			// F4 or weapon swap is next, but the skill just pressed has not gone off yet: pressing now would cut it off
			int landing = !skill.To.empty() ? Engine.PendingLead(now) : -1;
			if (landing >= 0 && (size_t)landing < rot->Skills.size())
			{
				ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "Wait - let %s go off first", rot->Skills[landing].Name.c_str());
			}
			ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(SetColor(titleSet, 1.0f)));
			if (key[0]) { ImGui::Text("[%s] %s", key, title.c_str()); }
			else        { ImGui::TextUnformatted(title.c_str()); }
			ImGui::PopStyleColor();

			// The instants are not spelled out here: their tiles, with key labels, are right above.
			if (!current->Note.empty()) { ImGui::TextDisabled("%s", current->Note.c_str()); }
		}

		// --- at the start but (as far as the addon knows) still holding the other weapon
		if (current && !Engine.Started() && !InCombat && !Engine.CurrentWeapon().empty())
		{
			std::string first = isWeapon(rot->Skills[current->Skill].Set) ? rot->Skills[current->Skill].Set : weaponNear(pos, true);
			if (!first.empty() && first != Engine.CurrentWeapon())
			{
				ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "Still holding %s? Swap to %s to start.",
								   rot->SetName(Engine.CurrentWeapon()).c_str(), rot->SetName(first).c_str());
			}
		}

		// --- practice mode: streak and what was just skipped
		if (Settings.PracticeMode)
		{
			const rc::FightStats& stats = Engine.Stats();
			int best = stats.BestStreak;
			auto saved = Settings.BestStreaks.find(rot->File);
			if (saved != Settings.BestStreaks.end() && saved->second > best) { best = saved->second; }
			ImGui::TextDisabled("Streak %d  -  best %d", stats.Streak, best);

			const rc::Mistake& mistake = Engine.LastMistake();
			if (mistake.Time && now - mistake.Time < 2000 && mistake.Skill >= 0 && (size_t)mistake.Skill < rot->Skills.size())
			{
				ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f), "Skipped: %s", rot->Skills[mistake.Skill].Name.c_str());
			}
		}

		// --- a tracked skill just came off cooldown
		if (ReadySkill >= 0 && (size_t)ReadySkill < rot->Skills.size() && now - ReadyAt < 2500)
		{
			ImGui::TextColored(ImVec4(0.55f, 1.0f, 0.6f, 1.0f), "%s is ready", rot->Skills[ReadySkill].Name.c_str());
		}

		// --- alerts: things that matter more than the next rotation step
		float pulse = 0.55f + 0.45f * sinf((float)(now % 100000) / 110.0f);
		if (SelfDown)
		{
			ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.3f, 1.0f), "DOWNED - the rotation restarts when you are up");
		}
		else if (rot->Breakbar.Enabled && BreakbarAt && now - BreakbarAt < 4000)
		{
			// a defiance bar is being hit right now: show the crowd-control skills that are ready
			ImGui::TextColored(ImVec4(0.35f, 0.85f, 1.0f, pulse), "%s", rot->Breakbar.Text.c_str());
			int shown = 0;
			for (int skill : rot->Breakbar.Skills)
			{
				if (shown >= 4 || Engine.Remaining(skill, now) > 1.0f) { continue; }
				ImGui::SameLine();
				ImVec2 at = ImGui::GetCursorScreenPos();
				IconStyle bstyle;
				bstyle.Border = 2.0f * scale;
				DrawSkill(dl, rot->Skills[skill], at, inst, bstyle);
				ImGui::Dummy(ImVec2(inst, inst));
				shown++;
			}
		}
		else if (!PrefightText.empty() && now - PrefightAt < 5000)
		{
			ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "%s", PrefightText.c_str());
		}
		else if (NoticeAt && now - NoticeAt < 1500)
		{
			ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f), "%s", NoticeText.c_str());
		}
		else if (LowHealthNow)
		{
			ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.25f, pulse), "%s", HealthAlertText.c_str());
			// suggest the listed skills that are not estimated to be recharging
			for (int skill : rot->LowHealth.Skills)
			{
				if (Engine.Remaining(skill, now) > 1.0f) { continue; }
				ImGui::SameLine();
				ImVec2 at = ImGui::GetCursorScreenPos();
				IconStyle astyle;
				astyle.Border = 2.0f * scale;
				DrawSkill(dl, rot->Skills[skill], at, inst, astyle);
				ImGui::Dummy(ImVec2(inst, inst));
			}
			// pulsing red frame around the whole overlay
			ImVec2 wmin = ImGui::GetWindowPos();
			ImVec2 wmax(wmin.x + ImGui::GetWindowSize().x, wmin.y + ImGui::GetWindowSize().y);
			ImGui::GetForegroundDrawList()->AddRect(wmin, wmax, IM_COL32(255, 60, 50, (int)(255 * pulse)), 4.0f * scale, ImDrawCornerFlags_All, 4.0f * scale);
		}

		// dynamic mode switched off is easy to do by accident and changes everything: say so on the overlay
		if (!Engine.IsDynamic() && rot->HasDynamic() && !Settings.Locked) { ImGui::TextDisabled("following the guide's order"); }
		if (!Settings.Locked)
		{
			ImGui::TextDisabled("Drag to move - lock it in the options%s", Engine.IsDynamic() ? "  (dynamic mode)" : "");
		}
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

// Caller must hold Mutex. Copies the recharge times the engine has learned into the settings so they survive a restart.
static void SaveLearnedCooldownsLocked()
{
	const rc::Rotation* rot = Engine.GetRotation();
	if (!rot) { return; }
	for (size_t i = 0; i < rot->Skills.size(); i++)
	{
		float learned = Engine.LearnedCooldown((int)i);
		if (learned <= 0.0f) { continue; }
		float& saved = Settings.LearnedCd[rot->File][rot->Skills[i].Key];
		if (fabsf(saved - learned) > 0.05f) { saved = learned; MarkDirty(); }
	}
	// ... and the player's pace per skill, so the preview is right from the first fight of the next session
	for (size_t i = 0; i < rot->Skills.size(); i++)
	{
		float pace = Engine.LearnedCastOf((int)i);
		if (pace <= 0.0f) { continue; }
		float& saved = Settings.LearnedCast[rot->File][rot->Skills[i].Key];
		if (fabsf(saved - pace) > 0.05f) { saved = pace; MarkDirty(); }
	}
}

// Caller must hold Mutex. Once the game has been seen reporting boons on the player, alacrity and quickness are
// known instead of assumed: recharges and predicted cast times follow them.
static void UpdateBoonsLocked(uint64_t aNow)
{
	if (!BoonSeenAt)
	{
		// Boons are not being reported. Until they are: the player's own setting, or being in a full group inside an
		// instance (fractals, raids, strikes), where alacrity is close to permanent.
		bool grouped = RtData && RtData->GameBuild && RtData->GroupMemberCount >= 5 && RtData->MapType == RTAPI::EMapType::Instance;
		Engine.CooldownScale = (Settings.AssumeAlacrity || grouped) ? 0.8f : 1.0f;
		return;
	}
	Engine.CooldownScale = aNow < AlacrityUntil ? 0.8f : 1.0f;
	Engine.CastScale     = aNow < QuicknessUntil ? 0.67f : 1.0f;
}

static void PlayCue(snd::ECue aCue)
{
	if (Settings.Sounds) { snd::Play(aCue); }
}

// Caller must hold Mutex. Works out which cues are due this frame.
static void UpdateCuesLocked(uint64_t aNow)
{
	const rc::Rotation* rot = Engine.GetRotation();

	// --- health: an estimate where one is possible, otherwise how hard the player is being hit
	while (!DamageTaken.empty() && aNow - DamageTaken.front().first > 6000) { DamageTaken.pop_front(); }
	BurstTaken = 0.0f;
	for (const auto& hit : DamageTaken) { if (aNow - hit.first <= 4000) { BurstTaken += hit.second; } }

	if (!InCombat && aNow - LastCombatMs > 6000 && EstHealth >= 0.0f) { EstHealth = (float)Settings.MaxHealth; } // back to full out of combat
	if (Settings.MaxHealth > 0 && EstHealth >= 0.0f && EstHealthAt && aNow - EstHealthAt < 60000)
	{
		SelfHealth = EstHealth / (float)Settings.MaxHealth * 100.0f;
	}

	bool low = false;
	HealthAlertText.clear();
	if (rot && Settings.LowHealthAlert && InCombat && !SelfDown)
	{
		char text[64];
		float threshold = Settings.LowHealthPct > 0 ? (float)Settings.LowHealthPct : (rot->LowHealth.Enabled ? rot->LowHealth.Below : 40.0f);
		float full      = Settings.MaxHealth > 0 ? (float)Settings.MaxHealth : 15000.0f; // a typical health pool when none is given
		if (SelfHealth >= 0.0f && SelfHealth < threshold)
		{
			low = true;
			snprintf(text, sizeof(text), "LOW HEALTH %.0f%%", SelfHealth);
			HealthAlertText = text;
		}
		else if (BurstTaken >= full * (float)Settings.BurstPct / 100.0f)
		{
			low = true;
			snprintf(text, sizeof(text), "HEAVY DAMAGE  -%.1fk in 4s", BurstTaken / 1000.0f);
			HealthAlertText = text;
		}
	}
	if (low && (!LowHealthNow || aNow - LowHealthCueAt > 5000)) // on dropping low, then every 5s while it lasts
	{
		LowHealthCueAt = aNow;
		PlayCue(snd::LowHealth);
	}
	LowHealthNow = low;

	if (!rot) { return; }

	if (Recharging.size() != rot->Skills.size()) { Recharging.assign(rot->Skills.size(), false); }
	for (size_t i = 0; i < rot->Skills.size(); i++)
	{
		if (!rot->Skills[i].Announce) { continue; }
		bool recharging = Engine.Remaining((int)i, aNow) > 0.0f;
		if (Recharging[i] && !recharging && InCombat)
		{
			ReadySkill = (int)i;
			ReadyAt    = aNow;
			PlayCue(snd::Ready);
		}
		Recharging[i] = recharging;
	}

	const rc::Mistake& mistake = Engine.LastMistake();
	if (mistake.Time && mistake.Time != MistakeSeenAt)
	{
		MistakeSeenAt = mistake.Time;
		if (Settings.PracticeMode) { PlayCue(snd::Mistake); }
	}
}

// Caller must hold Mutex. Turns the finished fight's numbers into the lines of the report window.
static void BuildReportLocked(const rc::FightStats& aStats)
{
	const rc::Rotation* rot = Engine.GetRotation();
	if (!rot || aStats.Steps < 8) { return; } // too short to say anything useful

	auto name = [&](int aSkill) { return (aSkill >= 0 && (size_t)aSkill < rot->Skills.size()) ? rot->Skills[aSkill].Name : std::string("?"); };
	auto top = [&](const std::map<int, int>& aCounts)
	{
		std::vector<std::pair<int, int>> sorted(aCounts.begin(), aCounts.end());
		std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
		std::string out;
		for (size_t i = 0; i < sorted.size() && i < 3; i++)
		{
			out += (i ? ", " : "") + name(sorted[i].first) + " x" + std::to_string(sorted[i].second);
		}
		return out;
	};

	char line[256];
	ReportLines.clear();
	ReportLines.push_back(rot->DisplayName());

	uint64_t seconds = (aStats.End - aStats.Start) / 1000;
	snprintf(line, sizeof(line), "%llu:%02llu fighting, %d steps", (unsigned long long)(seconds / 60), (unsigned long long)(seconds % 60), aStats.Steps);
	ReportLines.push_back(line);

	snprintf(line, sizeof(line), "In order: %d of %d (%d%%)", aStats.InOrder, aStats.Steps, aStats.InOrder * 100 / aStats.Steps);
	ReportLines.push_back(line);

	{
		// how the last fights went, newest last
		std::vector<int>& history = Settings.History[rot->File];
		{
			size_t count = std::min<size_t>(history.size(), 10);
			int sum = 0;
			for (size_t i = history.size() - count; i < history.size(); i++) { sum += history[i]; }
			// with fewer than four fights on record there is no "usual" yet
			ReportWorse = count < 4 || aStats.InOrder * 100 / aStats.Steps < sum / (int)count - 3 || !aStats.Cancelled.empty();
		}
		history.push_back(aStats.InOrder * 100 / aStats.Steps);
		if (history.size() > 30) { history.erase(history.begin()); }
		if (history.size() >= 3)
		{
			size_t count = std::min<size_t>(history.size(), 10);
			int sum = 0, top = 0;
			for (size_t i = history.size() - count; i < history.size(); i++) { sum += history[i]; top = std::max(top, history[i]); }
			snprintf(line, sizeof(line), "Last %zu fights: %d%% in order on average, best %d%%", count, sum / (int)count, top);
			ReportLines.push_back(line);
		}
		MarkDirty();
	}

	int& best = Settings.BestStreaks[rot->File];
	bool record = aStats.BestStreak > best;
	if (record) { best = aStats.BestStreak; MarkDirty(); }
	snprintf(line, sizeof(line), "Best streak: %d%s", aStats.BestStreak, record ? "  (new record)" : "");
	ReportLines.push_back(line);

	if (aStats.SkippedRequired) { ReportLines.push_back("Skipped most: " + top(aStats.SkippedBySkill)); }
	if (!aStats.Cancelled.empty())
	{
		ReportLines.push_back("Cut off before it fired: " + top(aStats.Cancelled));
		ReportLines.push_back("  You pressed F4 or weapon swap right after its key. Wait for it to go off first.");
	}

	int instants = aStats.InstantsDone + aStats.InstantsMissed;
	if (instants)
	{
		snprintf(line, sizeof(line), "Instants: %d of %d pressed", aStats.InstantsDone, instants);
		ReportLines.push_back(line);
		if (aStats.InstantsMissed) { ReportLines.push_back("Forgot most: " + top(aStats.MissedInstants)); }
	}

	if (aStats.LongestGapMs > 1500)
	{
		snprintf(line, sizeof(line), "Longest wait: %.1fs before %s", aStats.LongestGapMs / 1000.0f, name(aStats.LongestGapSkill).c_str());
		ReportLines.push_back(line);
	}

	std::vector<int> never = Engine.NeverDetected();
	if (!never.empty())
	{
		std::string list;
		for (size_t i = 0; i < never.size() && i < 4; i++) { list += (i ? ", " : "") + name(never[i]); }
		ReportLines.push_back("Never detected: " + list);
		ReportLines.push_back("  Check they are on your bar and their key is right, or look for their ID in the event log.");
	}

	if (Settings.ShowReport && (!Settings.ReportOnlyWorse || ReportWorse)) { ReportOpen = true; ReportAutoOpened = true; }
}

static bool ShowSequence = false;

// The whole rotation laid out row by row like the guide, to check it at a glance.
static void RenderSequenceWindow()
{
	if (!ShowSequence) { return; }
	ImGui::SetNextWindowSize(ImVec2(820, 560), ImGuiCond_FirstUseEver);
	if (ImGui::Begin("Rotation Coach - Full rotation", &ShowSequence, ImGuiWindowFlags_NoCollapse))
	{
		std::lock_guard<std::mutex> lock(Mutex);
		const rc::Rotation* rot = Engine.GetRotation();
		if (!rot) { ImGui::TextDisabled("No rotation is active on this character."); ImGui::End(); return; }

		const float scale = NexusLink && NexusLink->Scaling > 0.1f ? NexusLink->Scaling : 1.0f;
		const float icon  = 42.0f * scale, small = 32.0f * scale, gap = 5.0f * scale;
		ImDrawList* dl = ImGui::GetWindowDrawList();

		// --- a row of tiles that wraps at the window edge. Everything sits on one line: an instant follows its
		//     skill after a "+", the same way the overlay shows it.
		float rowX = 0.0f, rowAvail = 0.0f;
		auto beginRow = [&]() { rowX = 0.0f; rowAvail = ImGui::GetContentRegionAvail().x; };
		auto place = [&](float aWidth, bool aKeepWithPrevious)
		{
			if (rowX > 0.0f && (aKeepWithPrevious || rowX + aWidth <= rowAvail)) { ImGui::SameLine(0.0f, gap); }
			else { rowX = 0.0f; }
			rowX += aWidth + gap;
		};
		auto isWeapon = [&](const std::string& aSet) { return std::find(rot->Weapons.begin(), rot->Weapons.end(), aSet) != rot->Weapons.end(); };
		auto tile = [&](const rc::Skill& aSkill, float aSize, IconStyle aStyle, const std::string& aTip, bool aKeepWithPrevious)
		{
			place(aSize, aKeepWithPrevious);
			ImVec2 at = ImGui::GetCursorScreenPos();
			DrawSkill(dl, aSkill, ImVec2(at.x, at.y + (icon - aSize) * 0.5f), aSize, aStyle);
			ImGui::Dummy(ImVec2(aSize, icon));
			if (ImGui::IsItemHovered()) { ImGui::SetTooltip("%s", aTip.c_str()); }
		};
		auto label = [&](const char* aText, ImU32 aCol, bool aKeepWithPrevious)
		{
			ImVec2 size = ImGui::CalcTextSize(aText);
			place(size.x, aKeepWithPrevious);
			ImVec2 at = ImGui::GetCursorScreenPos();
			dl->AddText(ImVec2(at.x, at.y + (icon - size.y) * 0.5f), aCol, aText);
			ImGui::Dummy(ImVec2(size.x, icon));
		};
		const ImU32 dim = IM_COL32(170, 175, 185, 255);

		// A skill tile plus its instants, each instant after a "+".
		auto step = [&](int aSkill, const std::vector<int>& aWith, bool aCurrent, bool aOptional, const std::string& aNote,
						const std::string& aSwapFrom, const std::string& aSwapTo)
		{
			const rc::Skill& skill = rot->Skills[aSkill];
			IconStyle style;
			style.Optional = aOptional;
			style.Border   = aCurrent ? 3.5f * scale : 1.5f * scale;
			if (!aSwapTo.empty()) { style.SwapTo = &aSwapTo; style.SwapFrom = aSwapFrom.empty() ? nullptr : &aSwapFrom; }
			std::string tip = aSwapTo.empty() ? skill.Name : "Swap to " + rot->SetName(aSwapTo);
			if (aOptional)      { tip += "\n(only when it is ready)"; }
			if (!aNote.empty()) { tip += "\n" + aNote; }
			tile(skill, icon, style, tip, false);
			for (int with : aWith)
			{
				label("+", dim, true);
				IconStyle wstyle;
				wstyle.Border = 1.5f * scale;
				tile(rot->Skills[with], small, wstyle, rot->Skills[with].Name + "\n(instant: press it during " + skill.Name + ")", true);
			}
		};

		ImGui::TextUnformatted(rot->DisplayName().c_str());
		ImGui::TextDisabled("Hover a tile for its name. A thick border marks what the overlay is asking for right now.");
		ImGui::Separator();

		// ------------------------------------------------------------------ dynamic mode: the priorities
		if (Engine.IsDynamic())
		{
			const rc::Step* head = Engine.StepAt(Engine.Position());
			ImGui::TextWrapped("Dynamic mode is on. In each stance the overlay asks for the first skill in the row that is ready.");
			ImGui::Spacing();

			std::vector<std::string> order;
			if (rot->Dyn.count(rot->DynStart)) { order.push_back(rot->DynStart); }
			for (const std::string& weapon : rot->Weapons) { if (rot->Dyn.count(weapon) && std::find(order.begin(), order.end(), weapon) == order.end()) { order.push_back(weapon); } }
			for (const auto& state : rot->Dyn) { if (std::find(order.begin(), order.end(), state.first) == order.end()) { order.push_back(state.first); } }

			for (const std::string& name : order)
			{
				const rc::DynState& stance = rot->Dyn.at(name);
				bool here = Engine.DynamicState() == name;

				// "forge_long" -> "Forge long"; weapon sets use their display name
				std::string title = rot->SetNames.count(name) || isWeapon(name) ? rot->SetName(name) : name;
				for (char& c : title) { if (c == '_') { c = ' '; } }
				if (!title.empty() && title[0] >= 'a' && title[0] <= 'z') { title[0] = (char)(title[0] - 'a' + 'A'); }

				ImGui::TextColored(here ? ImVec4(1.0f, 0.86f, 0.3f, 1.0f) : ImVec4(0.85f, 0.87f, 0.9f, 1.0f), "%s%s", title.c_str(), here ? "   (you are here)" : "");
				ImGui::SameLine();
				ImGui::TextDisabled(stance.Ordered ? "- in this order, skipping what is recharging" : "- first one that is ready");

				beginRow();
				for (const rc::DynEntry& entry : stance.Priority)
				{
					std::vector<int> with = entry.With;
					if (!entry.WithFirst.empty()) { with.push_back(entry.WithFirst[0]); }
					std::string note = entry.Note;
					if (entry.WithFirst.size() > 1) { note += (note.empty() ? "" : "\n") + std::string("Instant: ") + rot->Skills[entry.WithFirst[0]].Name + ", or " + rot->Skills[entry.WithFirst[1]].Name + " when that is recharging"; }
					if (entry.NeedsRecent >= 0 && !entry.Chain) { note += (note.empty() ? "" : "\n") + std::string("Only after ") + rot->Skills[entry.NeedsRecent].Name; }
					if (entry.Chain)                            { note += (note.empty() ? "" : "\n") + std::string("Second press: always first while it is pending"); }
					if (entry.MinStanceSec > 0.0f)              { char t[64]; snprintf(t, sizeof(t), "Not before %.0fs on this weapon", entry.MinStanceSec); note += (note.empty() ? "" : "\n") + std::string(t); }
					for (int needed : entry.NeedsReady)         { note += (note.empty() ? "" : "\n") + std::string("Only while ") + rot->Skills[needed].Name + " is ready"; }

					std::string swapTo, swapFrom;
					if (rot->Skills[entry.Skill].To == "other" && isWeapon(name))
					{
						swapFrom = name;
						for (const std::string& weapon : rot->Weapons) { if (weapon != name) { swapTo = weapon; break; } }
					}
					bool current = here && head && head->Skill == entry.Skill;
					step(entry.Skill, with, current, false, note, swapFrom, swapTo);
				}
				if (stance.Filler >= 0)
				{
					label("  while waiting:", dim, false);
					IconStyle fstyle;
					fstyle.Border = 1.5f * scale;
					fstyle.Alpha  = 0.85f;
					tile(rot->Skills[stance.Filler], small, fstyle, rot->Skills[stance.Filler].Name + "\n(shown while everything else recharges)", true);
				}
				ImGui::Spacing();
			}

			if (!rot->DynWeave.empty())
			{
				ImGui::TextColored(ImVec4(0.85f, 0.87f, 0.9f, 1.0f), "Instants");
				ImGui::SameLine();
				ImGui::TextDisabled("- shown next to the current skill whenever they are ready");
				beginRow();
				for (int weave : rot->DynWeave)
				{
					IconStyle wstyle;
					wstyle.Border = 1.5f * scale;
					tile(rot->Skills[weave], small, wstyle, rot->Skills[weave].Name, false);
				}
				ImGui::Spacing();
			}
			ImGui::Separator();
		}

		// ------------------------------------------------------------------ the guide's fixed order
		bool showFixed = !Engine.IsDynamic();
		if (Engine.IsDynamic()) { showFixed = ImGui::CollapsingHeader("The guide's fixed order (for reference)"); }
		if (showFixed)
		{
			size_t pos      = Engine.Position();
			bool   inOpener = pos < rot->Opener.size();
			size_t current  = inOpener ? pos : (rot->Loop.empty() ? 0 : (pos - rot->Opener.size()) % rot->Loop.size());

			auto section = [&](const char* aTitle, const std::vector<rc::Step>& aSteps, bool aIsCurrentSection)
			{
				if (aSteps.empty()) { return; }
				ImGui::TextDisabled("%s", aTitle);
				beginRow();
				for (size_t i = 0; i < aSteps.size(); i++)
				{
					const rc::Step& st = aSteps[i];
					std::string swapTo, swapFrom;
					if (rot->Skills[st.Skill].Set == "swap")
					{
						for (size_t k = 1; k < aSteps.size() && swapTo.empty(); k++)
						{
							const std::string& set = rot->Skills[aSteps[(i + k) % aSteps.size()].Skill].Set;
							if (isWeapon(set)) { swapTo = set; }
						}
						for (size_t k = 1; k <= i && swapFrom.empty(); k++)
						{
							const std::string& set = rot->Skills[aSteps[i - k].Skill].Set;
							if (isWeapon(set)) { swapFrom = set; }
						}
					}
					step(st.Skill, st.With, !Engine.IsDynamic() && aIsCurrentSection && i == current, st.Optional, st.Note, swapFrom, swapTo);
					if (st.LineEnd) { rowX = 0.0f; } // next step starts a new row, like the guide's lines
				}
				ImGui::Spacing();
			};
			section("First time through", rot->Opener, inOpener);
			section("Then repeating  ( ? = only when it is ready )", rot->Loop, !inOpener);
		}
	}
	ImGui::End();
}

static void RenderReportWindow()
{
	if (!ReportOpen) { return; }
	ImGuiIO& io = ImGui::GetIO();
	ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.30f), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.0f));
	if (ImGui::Begin("Rotation Coach - Last fight", &ReportOpen, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoFocusOnAppearing))
	{
		std::lock_guard<std::mutex> lock(Mutex);
		if (ReportLines.empty()) { ImGui::TextDisabled("No fight recorded yet. It needs at least 8 rotation steps."); }
		for (size_t i = 0; i < ReportLines.size(); i++)
		{
			if (i == 0) { ImGui::TextDisabled("%s", ReportLines[i].c_str()); ImGui::Separator(); }
			else        { ImGui::TextUnformatted(ReportLines[i].c_str()); }
		}
		// the trend: "in order" percent of the last fights with this build
		const rc::Rotation* rot = Engine.GetRotation();
		auto history = rot ? Settings.History.find(rot->File) : Settings.History.end();
		if (history != Settings.History.end() && history->second.size() >= 3)
		{
			std::vector<float> values(history->second.begin(), history->second.end());
			ImGui::Spacing();
			ImGui::PlotLines("##trend", values.data(), (int)values.size(), 0, "in order, last fights", 0.0f, 100.0f, ImVec2(260.0f, 56.0f));
		}
	}
	ImGui::End();
	if (!ReportOpen) { ReportAutoOpened = false; }
}

// Red glow along the screen edges, visible without looking at the overlay.
static void DrawScreenFlash(uint64_t aNow)
{
	ImGuiIO&    io    = ImGui::GetIO();
	ImDrawList* dl    = ImGui::GetBackgroundDrawList();
	float       pulse = 0.45f + 0.35f * sinf((float)(aNow % 100000) / 140.0f);
	ImU32       edge  = IM_COL32(255, 30, 20, (int)(200 * pulse));
	ImU32       clear = IM_COL32(255, 30, 20, 0);
	float       w     = io.DisplaySize.x, h = io.DisplaySize.y;
	float       depth = h * 0.10f;
	dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(w, depth), edge, edge, clear, clear);
	dl->AddRectFilledMultiColor(ImVec2(0, h - depth), ImVec2(w, h), clear, clear, edge, edge);
	dl->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(depth, h), edge, clear, clear, edge);
	dl->AddRectFilledMultiColor(ImVec2(w - depth, 0), ImVec2(w, h), clear, edge, edge, clear);
}

// Adds a skill ID to a rotation file on disk and reloads. Caller must hold Mutex.
static bool AddIdToRotationFileLocked(const IdSuggestion& aSuggestion)
{
	fs::path path = AddonDir() / "rotations" / aSuggestion.File;
	try
	{
		std::ifstream in(path, std::ios::binary);
		if (!in) { return false; }
		nlohmann::ordered_json root = nlohmann::ordered_json::parse(in, nullptr, true, true); // keeps the file's key order
		in.close();

		auto& ids = root["skills"][aSuggestion.SkillKey]["ids"];
		bool present = false;
		for (const auto& id : ids) { present |= id.is_number() && id.get<uint32_t>() == aSuggestion.Id; }
		if (!present) { ids.push_back(aSuggestion.Id); }

		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		out << root.dump(2) << "\n";
	}
	catch (const std::exception& e)
	{
		Log(LOGL_WARNING, std::string("Could not add the skill ID to ") + aSuggestion.File + ": " + e.what());
		return false;
	}
	LoadRotationsLocked();
	return true;
}

// Caller must hold Mutex. Lists learned-ID suggestions with Add / Ignore buttons. Returns true if anything is listed.
static bool RenderSuggestionsLocked()
{
	bool any = false;
	for (size_t i = 0; i < Suggestions.size(); i++)
	{
		IdSuggestion& sug = Suggestions[i];
		if (sug.Ignored || sug.Count < 2) { continue; } // seen twice before it is offered
		any = true;
		ImGui::PushID((int)i);
		ImGui::Text("'%s' (ID %u) followed your %s key %d times.", sug.EventName.empty() ? "unnamed skill" : sug.EventName.c_str(), sug.Id, sug.SkillName.c_str(), sug.Count);
		if (ImGui::Button("Yes, count it as this skill"))
		{
			IdSuggestion copy = sug;
			Suggestions.erase(Suggestions.begin() + i);
			AddIdToRotationFileLocked(copy);
			ImGui::PopID();
			return true; // the list changed; draw the rest next frame
		}
		ImGui::SameLine();
		if (ImGui::Button("No, ignore")) { sug.Ignored = true; }
		ImGui::PopID();
	}
	return any;
}

///----------------------------------------------------------------------------------------------------
/// After a fight: what the ArcDPS log file says the player really cast
///----------------------------------------------------------------------------------------------------
// The live feed has had no cast starts and no weapon swaps since September 2026; the log file ArcDPS writes when
// a fight ends still has both. It is read on a worker thread, a few seconds after the fight, and used to learn
// skill IDs the rotation lacked, to correct recharges that were estimated too long, and to say how much of the
// fight the overlay followed. Only that one file is read; nothing is sent anywhere.
struct LogJob
{
	bool        Active = false;
	uint64_t    FightStart = 0, FightEnd = 0, Due = 0;
	int         Tries = 0, Steps = 0;
	std::string RotFile;
};
static LogJob                   LogPending;      // guarded by Mutex
static std::vector<std::string> LogReviewLines;  // guarded by Mutex; shown in the diagnostics
static std::thread              LogThread;
static std::atomic<bool>        LogBusy{ false };

// The newest .zevtc / .evtc under the ArcDPS log folder written since the fight ended.
static bool FindFightLog(uint64_t aSinceFightEndMs, fs::path& aOut)
{
	wchar_t documents[MAX_PATH]{};
	if (!SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, documents))) { return false; }
	fs::path root = fs::path(documents) / "Guild Wars 2" / "addons" / "arcdps" / "arcdps.cbtlogs";
	std::error_code ec;
	if (!fs::is_directory(root, ec)) { return false; }

	auto   clockNow = fs::file_time_type::clock::now();
	auto   maxAge   = std::chrono::milliseconds(aSinceFightEndMs + 3000);
	bool   found    = false;
	fs::file_time_type best{};
	int    seen = 0;
	for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
	{
		if (++seen > 200000) { break; }
		const fs::path& path = it->path();
		std::string ext = path.extension().string();
		if (ext != ".zevtc" && ext != ".evtc") { continue; }
		std::error_code tec;
		fs::file_time_type written = it->last_write_time(tec);
		if (tec || clockNow - written > maxAge) { continue; }
		if (!found || written > best) { best = written; aOut = path; found = true; }
	}
	return found;
}

static void ReviewLogWorker(LogJob aJob)
{
	std::vector<std::string> lines;
	fs::path file;
	bool     found = false;
	try { found = FindFightLog(Now() - aJob.FightEnd, file); } catch (...) { found = false; }

	rc::LogSummary log;
	std::string    err;
	bool           parsed = false;
	if (found)
	{
		try
		{
			std::error_code ec;
			uintmax_t size = fs::file_size(file, ec);
			if (ec || size > 96u * 1024u * 1024u) { err = "file too large"; }
			else
			{
				std::ifstream in(file, std::ios::binary);
				std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
				parsed = rc::ReadCombatLog(bytes, log, err);
			}
		}
		catch (const std::exception& e) { err = e.what(); parsed = false; }
	}

	std::lock_guard<std::mutex> lock(Mutex);
	LogBusy = false;
	if (!found)
	{
		// ArcDPS writes the file a little after the fight; look again twice before giving up
		if (aJob.Tries < 2) { LogPending = aJob; LogPending.Tries++; LogPending.Due = Now() + 9000; LogPending.Active = true; }
		else { LogReviewLines = { "combat log: no file written for the last fight (ArcDPS only logs bosses and golems unless set to log everything)" }; }
		return;
	}
	std::string shown = file.filename().string();
	if (!parsed) { LogReviewLines = { "combat log " + shown + ": could not be read (" + err + ")" }; return; }

	if (ActiveRotation < 0 || (size_t)ActiveRotation >= Rotations.size() || Rotations[ActiveRotation].File != aJob.RotFile) { return; }
	rc::Rotation& rot = Rotations[ActiveRotation];

	// The log's clock is the one this addon's own times are the low 32 bits of. Keep the casts of this fight.
	uint32_t from = (uint32_t)aJob.FightStart - 3000u;
	uint32_t span = (uint32_t)(aJob.FightEnd - aJob.FightStart) + 6000u;
	std::vector<rc::LogCast> casts;
	for (const rc::LogCast& cast : log.Casts) { if ((uint32_t)cast.Time - from <= span) { casts.push_back(cast); } }
	size_t swaps = 0;
	for (uint64_t swap : log.Swaps) { if ((uint32_t)swap - from <= span) { swaps++; } }
	bool whole = casts.empty() && !log.Casts.empty();
	if (whole) { casts = log.Casts; swaps = log.Swaps.size(); } // clocks did not line up: use the whole file

	struct PerSkill { int Casts = 0; uint64_t Last = 0; float Shortest = 0.0f; std::vector<int32_t> Durations; };
	std::map<int, PerSkill>    per;
	std::map<std::string, int> strangers;
	int ours = 0, learnedIds = 0;
	for (const rc::LogCast& cast : casts)
	{
		const std::vector<int>* skills = Engine.SkillsForId(cast.Skill);
		if (!skills)
		{
			// a skill of this rotation under an ID the rotation did not have: the log names it
			auto named = log.SkillNames.find(cast.Skill);
			if (named == log.SkillNames.end() || named->second.empty()) { continue; }
			bool matched = false;
			for (size_t i = 0; i < rot.Skills.size(); i++)
			{
				if (_stricmp(rot.Skills[i].Name.c_str(), named->second.c_str()) != 0) { continue; }
				rot.Skills[i].Ids.push_back(cast.Skill);
				Engine.AddId((int)i, cast.Skill);
				Settings.LearnedIds[rot.File][rot.Skills[i].Key].push_back(cast.Skill);
				matched = true;
				learnedIds++;
			}
			if (matched) { MarkDirty(); skills = Engine.SkillsForId(cast.Skill); }
			else { strangers[named->second]++; }
			if (!skills) { continue; }
		}
		ours++;
		for (int skill : *skills)
		{
			PerSkill& entry = per[skill];
			if (entry.Last && cast.Time > entry.Last)
			{
				float gap = (float)(cast.Time - entry.Last) / 1000.0f;
				if (entry.Shortest <= 0.0f || gap < entry.Shortest) { entry.Shortest = gap; }
			}
			entry.Last = cast.Time;
			entry.Casts++;
			if (cast.Duration > 0) { entry.Durations.push_back(cast.Duration); }
		}
	}

	char line[256];
	snprintf(line, sizeof(line), "combat log %s (arcdps %s)%s: %zu casts by you, %d of this rotation's skills, %zu weapon swaps; the overlay followed %d steps",
			 shown.c_str(), log.Build.c_str(), whole ? ", whole file" : "", casts.size(), ours, swaps, aJob.Steps);
	lines.push_back(line);

	int corrected = 0;
	for (auto& entry : per)
	{
		if ((size_t)entry.first >= rot.Skills.size()) { continue; }
		const rc::Skill& skill = rot.Skills[entry.first];
		float using_ = Engine.EffectiveCooldown(entry.first);
		float cast   = 0.0f;
		if (!entry.second.Durations.empty())
		{
			std::sort(entry.second.Durations.begin(), entry.second.Durations.end());
			cast = (float)entry.second.Durations[entry.second.Durations.size() / 2] / 1000.0f;
		}
		// Reused sooner than the addon thought possible: the estimate was too long. Only for skills with a plain
		// recharge of their own, and only within what alacrity could explain.
		bool plain = skill.Cooldown > 0.0f && skill.CdFrom < 0 && !skill.CdFixed && skill.Charges <= 1 && !skill.ResetOnKill;
		float shortest = entry.second.Shortest;
		bool  fixedNow = false;
		if (plain && shortest > 0.0f && shortest + 0.2f < using_ && shortest >= skill.Cooldown * 0.75f && Engine.CooldownScale > 0.1f)
		{
			Engine.SetLearnedCooldown(entry.first, std::min(skill.Cooldown, shortest / Engine.CooldownScale));
			corrected++;
			fixedNow = true;
		}
		snprintf(line, sizeof(line), "  %-10s %-24s %2d casts, shortest reuse %s, addon used %.1fs%s, cast %.2fs (file %.2fs)", skill.Key.c_str(), skill.Name.c_str(),
				 entry.second.Casts, shortest > 0.0f ? (std::to_string(shortest).substr(0, 4) + "s").c_str() : "-", using_, fixedNow ? " -> corrected" : "", cast, skill.Cast);
		lines.push_back(line);
	}
	if (learnedIds) { lines.push_back("  learned " + std::to_string(learnedIds) + " skill ID(s) from the log"); }
	if (!strangers.empty())
	{
		std::vector<std::pair<std::string, int>> sorted(strangers.begin(), strangers.end());
		std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
		std::string list;
		for (size_t i = 0; i < sorted.size() && i < 6; i++) { list += (i ? ", " : "") + sorted[i].first + " x" + std::to_string(sorted[i].second); }
		lines.push_back("  cast but not part of this rotation: " + list);
	}
	if (corrected) { SaveLearnedCooldownsLocked(); }
	LogReviewLines = lines;

	if (!ReportLines.empty())
	{
		snprintf(line, sizeof(line), "Combat log: %d rotation casts, %zu swaps (overlay followed %d)", ours, swaps, aJob.Steps);
		ReportLines.push_back(line);
		if (learnedIds || corrected)
		{
			snprintf(line, sizeof(line), "  Learned from it: %d skill ID(s), %d recharge(s)", learnedIds, corrected);
			ReportLines.push_back(line);
		}
	}
}

///----------------------------------------------------------------------------------------------------
/// Has the build guide changed since the rotation was made from it?
///----------------------------------------------------------------------------------------------------
// Each shipped rotation records the "last modified" stamp its guide page carried when the rotation was made.
// Once a day, for the build in use, the page is fetched and the stamp read again. If it differs, the General
// tab says so: the rotation may be out of date. The request is an ordinary page load: it carries no account,
// character or addon data, and it can be switched off (General tab).
static std::string FetchGuideStamp(const std::string& aUrl)
{
	std::string stamp;
	HINTERNET net = InternetOpenA("Mozilla/5.0 (compatible; guide-date-check)", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
	if (!net) { return stamp; }
	DWORD timeout = 8000;
	InternetSetOptionA(net, INTERNET_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));
	InternetSetOptionA(net, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));
	HINTERNET page = InternetOpenUrlA(net, aUrl.c_str(), nullptr, 0, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_COOKIES | INTERNET_FLAG_NO_UI | INTERNET_FLAG_NO_AUTH, 0);
	if (page)
	{
		std::string body;
		char  chunk[8192];
		DWORD got = 0;
		while (InternetReadFile(page, chunk, sizeof(chunk), &got) && got)
		{
			body.append(chunk, got);
			if (body.size() > 3u * 1024u * 1024u) { break; }
		}
		InternetCloseHandle(page);
		const char* marker = "article:modified_time\" content=\"";
		size_t at = body.find(marker);
		if (at != std::string::npos)
		{
			at += strlen(marker);
			size_t end = body.find('"', at);
			if (end != std::string::npos && end - at < 64) { stamp = body.substr(at, end - at); }
			while (!stamp.empty() && stamp.front() == ' ') { stamp.erase(stamp.begin()); }
			while (!stamp.empty() && stamp.back() == ' ')  { stamp.pop_back(); }
		}
	}
	InternetCloseHandle(net);
	return stamp;
}

static void GuideWorker(std::string aUrl)
{
	std::string stamp;
	try { stamp = FetchGuideStamp(aUrl); } catch (...) { stamp.clear(); }
	std::lock_guard<std::mutex> lock(Mutex);
	GuideBusy = false;
	Settings.GuideAskedAt[aUrl] = (int64_t)time(nullptr);
	if (!stamp.empty()) { Settings.GuideSeen[aUrl] = stamp; }
	SettingsDirty   = true;
	SettingsDirtyAt = Now();
}

// Called every frame from the render thread.
static void PumpGuideCheck()
{
	std::string url;
	{
		std::lock_guard<std::mutex> lock(Mutex);
		const rc::Rotation* rot = Engine.GetRotation();
		GuideNote.clear();
		if (!rot || rot->Source.empty() || rot->GuideModified.empty()) { return; }
		auto seen = Settings.GuideSeen.find(rot->Source);
		if (Settings.CheckGuides && seen != Settings.GuideSeen.end() && seen->second != rot->GuideModified)
		{
			GuideNote = "The build guide has changed since this rotation was made (guide: " + seen->second + ", rotation made from: " + rot->GuideModified + ")";
		}
		if (!Settings.CheckGuides || GuideBusy || InCombat) { return; }
		auto asked = Settings.GuideAskedAt.find(rot->Source);
		if (asked != Settings.GuideAskedAt.end() && (int64_t)time(nullptr) - asked->second < 86400) { return; }
		url = rot->Source;
		GuideBusy = true;
		Settings.GuideAskedAt[url] = (int64_t)time(nullptr); // also when it fails: once a day, not once a frame
	}
	if (GuideThread.joinable()) { GuideThread.join(); }
	try { GuideThread = std::thread(GuideWorker, url); }
	catch (...) { GuideBusy = false; }
}

// Called every frame from the render thread.
static void PumpLogReview(uint64_t aNow)
{
	LogJob job;
	{
		std::lock_guard<std::mutex> lock(Mutex);
		if (!LogPending.Active || aNow < LogPending.Due || LogBusy) { return; }
		job = LogPending;
		LogPending.Active = false;
		LogBusy = true;
	}
	if (LogThread.joinable()) { LogThread.join(); } // the previous run has finished (LogBusy was false)
	try { LogThread = std::thread(ReviewLogWorker, job); }
	catch (...) { LogBusy = false; }
}

///----------------------------------------------------------------------------------------------------
/// Nexus bar icon and its right-click menu
///----------------------------------------------------------------------------------------------------
#define QA_ID      "QA_ROTACOACH"
#define QA_MENU_ID "QACTX_ROTACOACH"
// Nexus keeps the first picture it is given under a name for as long as the game runs, also across an addon
// update. The version in the name makes sure a redrawn icon is actually shown.
#define QA_ICON    "ICON_ROTACOACH_" RC_STR(ADDON_VER_MAJOR) "_" RC_STR(ADDON_VER_MINOR) "_" RC_STR(ADDON_VER_BUILD)
#define QA_ICON_HV QA_ICON "_HOVER"
static std::vector<uint8_t> QaIconData[2];
static bool                 QaAdded = false;

// The icon is drawn here rather than shipped as a file: one filled tile followed by a double arrow, "press this,
// then the next", which is what the overlay itself shows. It uses the muted grey of the game's own menu icons
// (lighter at the top, darker below) and is brighter under the mouse. Each pixel is sampled 4x4 for smooth
// edges. The result is an uncompressed 32-bit TGA, which Nexus decodes.
static std::vector<uint8_t> MakeQaIcon(bool aHover)
{
	const int size = 64, sub = 4;
	auto tile = [](float aX, float aY)
	{
		const float x0 = 9.0f, y0 = 20.0f, x1 = 31.0f, y1 = 42.0f, r = 3.5f; // rounded square
		if (aX < x0 || aX > x1 || aY < y0 || aY > y1) { return false; }
		float cx = std::clamp(aX, x0 + r, x1 - r), cy = std::clamp(aY, y0 + r, y1 - r);
		return (aX - cx) * (aX - cx) + (aY - cy) * (aY - cy) <= r * r;
	};
	auto stroke = [](float aX, float aY, float aX0, float aY0, float aX1, float aY1)
	{
		float vx = aX1 - aX0, vy = aY1 - aY0;
		float u  = std::clamp(((aX - aX0) * vx + (aY - aY0) * vy) / (vx * vx + vy * vy), 0.0f, 1.0f);
		float dx = aX - (aX0 + u * vx), dy = aY - (aY0 + u * vy);
		return dx * dx + dy * dy <= 2.6f * 2.6f;
	};
	auto chevron = [&](float aX, float aY, float aLeft)
	{
		return stroke(aX, aY, aLeft, 21.0f, aLeft + 9.0f, 31.0f) || stroke(aX, aY, aLeft + 9.0f, 31.0f, aLeft, 41.0f);
	};

	std::vector<uint8_t> tga(18 + size * size * 4, 0);
	tga[2] = 2; tga[12] = (uint8_t)size; tga[14] = (uint8_t)size; tga[16] = 32; tga[17] = 0x28; // top-left origin, 8 alpha bits
	const float top[3] = { aHover ? 236.0f : 196.0f, aHover ? 232.0f : 192.0f, aHover ? 214.0f : 176.0f };
	const float low[3] = { aHover ? 206.0f : 140.0f, aHover ? 202.0f : 137.0f, aHover ? 186.0f : 124.0f };
	for (int y = 0; y < size; y++)
	{
		float shade = std::clamp((y - 12.0f) / 40.0f, 0.0f, 1.0f);
		const uint8_t r = (uint8_t)(top[0] + (low[0] - top[0]) * shade), g = (uint8_t)(top[1] + (low[1] - top[1]) * shade),
					  b = (uint8_t)(top[2] + (low[2] - top[2]) * shade);
		for (int x = 0; x < size; x++)
		{
			int covered = 0;
			for (int sy = 0; sy < sub; sy++)
			{
				for (int sx = 0; sx < sub; sx++)
				{
					float fx = x + (sx + 0.5f) / sub, fy = y + (sy + 0.5f) / sub;
					covered += (tile(fx, fy) || chevron(fx, fy, 37.0f) || chevron(fx, fy, 47.0f)) ? 1 : 0;
				}
			}
			uint8_t* out = &tga[18 + (y * size + x) * 4];
			out[0] = b; out[1] = g; out[2] = r; out[3] = (uint8_t)(255 * covered / (sub * sub));
		}
	}
	return tga;
}

static void RenderQuickMenu()
{
	if (ImGui::Checkbox("Show the overlay", &Settings.Enabled)) { MarkDirty(); }
	if (ImGui::Checkbox("Lock its position", &Settings.Locked)) { MarkDirty(); }
	ImGui::TextDisabled(WantDynamic() ? "Mode here: dynamic" : "Mode here: the guide's order");
	ImGui::Separator();
	if (ImGui::Selectable("Restart the rotation"))
	{
		std::lock_guard<std::mutex> lock(Mutex);
		Engine.SmartRestart(Now(), true);
	}
	if (ImGui::Selectable("Full rotation")) { ShowSequence = true; }
	if (ImGui::Selectable("Last fight report"))
	{
		std::lock_guard<std::mutex> lock(Mutex);
		ReportOpen = true;
		ReportAutoOpened = false;
	}
	if (ImGui::Selectable("Event log")) { ShowLogWindow = true; }
}

static void ApplyQuickAccess()
{
	if (!APIDefs) { return; }
	if (Settings.QuickAccess && !QaAdded)
	{
		if (QaIconData[0].empty())
		{
			QaIconData[0] = MakeQaIcon(false);
			QaIconData[1] = MakeQaIcon(true);
			APIDefs->Textures_GetOrCreateFromMemory(QA_ICON, QaIconData[0].data(), QaIconData[0].size());
			APIDefs->Textures_GetOrCreateFromMemory(QA_ICON_HV, QaIconData[1].data(), QaIconData[1].size());
		}
		APIDefs->QuickAccess_Add(QA_ID, QA_ICON, QA_ICON_HV, KB_TOGGLE, "Rotation Coach (right-click for more)");
		APIDefs->QuickAccess_AddContextMenu(QA_MENU_ID, QA_ID, RenderQuickMenu);
		QaAdded = true;
	}
	else if (!Settings.QuickAccess && QaAdded)
	{
		APIDefs->QuickAccess_RemoveContextMenu(QA_MENU_ID);
		APIDefs->QuickAccess_Remove(QA_ID);
		QaAdded = false;
	}
}

///----------------------------------------------------------------------------------------------------
/// The game's key bind files change (a new export, a profile switcher): pick the change up while playing
///----------------------------------------------------------------------------------------------------
static uint64_t BindFilesStamp()
{
	uint64_t stamp = 0;
	std::error_code ec;
	auto add = [&](const fs::path& aPath)
	{
		std::error_code tec;
		auto written = fs::last_write_time(aPath, tec);
		if (!tec) { stamp ^= (uint64_t)written.time_since_epoch().count() + 0x9e3779b97f4a7c15ull + (stamp << 6) + (stamp >> 2); }
	};
	wchar_t documents[MAX_PATH]{};
	if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, documents)))
	{
		int seen = 0;
		for (const auto& entry : fs::directory_iterator(fs::path(documents) / "Guild Wars 2" / "InputBinds", ec))
		{
			if (++seen > 300) { break; }
			if (entry.path().extension() == ".xml") { add(entry.path()); }
		}
	}
	if (APIDefs)
	{
		const char* nexusDir = APIDefs->Paths_GetAddonDirectory("Nexus");
		if (nexusDir) { add(fs::path(nexusDir) / "GameBinds.xml"); }
	}
	return stamp;
}
static uint64_t BindStamp = 0, BindCheckedAt = 0;
static const rc::Rotation* IconsLoadedFor = nullptr;

static void AddonRender()
{
	uint64_t now = Now();
	if (SettingsDirty && now - SettingsDirtyAt > 1500) { SaveSettings(); }

	// typing in a text field of Nexus or an addon must not be read as skill presses
	TypingInOverlay = ImGui::GetIO().WantTextInput;

	// out of combat, every ten seconds: have the bind files changed?
	if (Settings.AutoKeys && !InCombat && now - BindCheckedAt > 10000)
	{
		BindCheckedAt = now;
		uint64_t stamp = 0;
		try { stamp = BindFilesStamp(); } catch (...) { stamp = BindStamp; }
		if (BindStamp && stamp != BindStamp && ImportGameKeys())
		{
			MarkDirty();
			std::lock_guard<std::mutex> lock(Mutex);
			PendingAlert = "Rotation Coach: skill keys re-read from the game's bind file.";
		}
		BindStamp = stamp;
	}

	// once after an update: what changed
	if (Settings.LastVersion != kVersionText)
	{
		Settings.LastVersion = kVersionText;
		MarkDirty();
		std::lock_guard<std::mutex> lock(Mutex);
		PendingAlert = std::string("Rotation Coach ") + kVersionText + ": " + kWhatsNew;
	}
	PumpLogReview(now);
	PumpGuideCheck();

	uint32_t prof = MumbleId ? (uint32_t)MumbleId->Profession : 0;
	uint32_t spec = MumbleId ? MumbleId->Specialization : 0;
	InCombat = MumbleLink && MumbleLink->Context.IsInCombat;
	if (InCombat && !WasInCombat && now - LastCombatMs > 3000)
	{
		// A fight starts: say what the rotation counts on that is not there yet.
		std::lock_guard<std::mutex> lock(Mutex);
		PrefightText.clear();
		if (const rc::Rotation* rot = Engine.GetRotation())
		{
			std::string list;
			int shown = 0;
			for (size_t i = 0; i < rot->Skills.size() && shown < 3; i++)
			{
				float left = Engine.Remaining((int)i, now);
				if (rot->Skills[i].Cooldown < 25.0f || left < 4.0f) { continue; }
				char part[96];
				snprintf(part, sizeof(part), "%s%s %.0fs", list.empty() ? "" : ", ", rot->Skills[i].Name.c_str(), left);
				list += part;
				shown++;
			}
			if (!list.empty()) { PrefightText = "Still recharging: " + list; PrefightAt = now; }
		}
	}
	WasInCombat = InCombat;
	if (InCombat) { LastCombatMs = now; }

	{
		std::lock_guard<std::mutex> lock(Mutex);
		uint32_t mapId = MumbleLink ? MumbleLink->Context.MapID : 0;
		if (ReselectRotation || prof != LastProf || spec != LastSpec || mapId != LastMapId)
		{
			LastProf = prof;
			LastSpec = spec;
			LastMapId = mapId;
			ReselectRotation = false;
			SelectRotationLocked(prof, spec);
		}
		// The RealTime API addon knows the downed state directly; it may load after this addon does.
		if (!RtData && APIDefs && now - RtDataTriedAt > 5000)
		{
			RtDataTriedAt = now;
			RtData = (RTAPI::RealTimeData*)APIDefs->DataLink_Get(DL_RTAPI);
		}
		if (RtData && RtData->GameBuild && RtData->GameState == RTAPI::EGameState::Gameplay)
		{
			uint32_t state = (uint32_t)RtData->CharacterState;
			SetDownLocked((state & (uint32_t)RTAPI::ECharacterState::IsDowned) != 0, "rtapi");
		}

		// optional steps drop out while their skill recharges, and come back when it is ready
		Engine.SettleSkips(now);

		UpdateBoonsLocked(now);
		UpdateCuesLocked(now);

		// fight over: write the report, then line up the best first step for the next one
		// While downed, and during a cutscene in the middle of an encounter, the fight is not over: the game drops
		// the in-combat flag in both, and the rotation must not start again from the top because of it.
		bool cutscene = RtData && RtData->GameBuild && RtData->GameState == RTAPI::EGameState::Cinematic;
		bool downNow  = SelfDown && now - SelfDownAt < 45000; // not for someone lying dead for minutes
		if ((downNow || cutscene) && Engine.Started()) { LastCombatMs = now; }
		if (!InCombat && now - LastCombatMs > (uint64_t)(Settings.ResetDelay * 1000.0f))
		{
			if (Engine.Stats().Steps > 0)
			{
				rc::FightStats stats = Engine.TakeStats();
				BuildReportLocked(stats);
				SaveLearnedCooldownsLocked();
				const rc::Rotation* fought = Engine.GetRotation();
				if (Settings.ReadArcLogs && fought && stats.Steps >= 8 && stats.End > stats.Start)
				{
					LogPending = LogJob{ true, stats.Start, stats.End, now + 4000, 0, stats.Steps, fought->File };
				}
			}
			// Fight over: back to the first step. Progress made since the fight ended (entering the Forge before the
			// next pull) is kept, unless that was so long ago that the Forge has run out by itself.
			bool sinceCombat = Engine.LastAdvanceMs() > LastCombatMs;
			if (Engine.Started() && (!sinceCombat || now - Engine.LastAdvanceMs() > 25000)) { Engine.SmartRestart(now, true); }
		}
		if (InCombat && ReportAutoOpened) { ReportOpen = false; ReportAutoOpened = false; }
	}

	RenderReportWindow();
	RenderSequenceWindow();
	if (Settings.ScreenFlash && LowHealthNow && NexusLink && NexusLink->IsGameplay) { DrawScreenFlash(now); }

	{
		std::string alert;
		{
			std::lock_guard<std::mutex> lock(Mutex);
			alert.swap(PendingAlert);
		}
		if (!alert.empty() && APIDefs) { APIDefs->GUI_SendAlert(alert.c_str()); Log(LOGL_INFO, alert); }
	}

	RenderLogWindow();

	if (!Settings.Enabled || !NexusLink || !NexusLink->IsGameplay) { return; }
	if (MumbleLink && MumbleLink->Context.IsMapOpen) { return; }
	if (Settings.HideOutOfCombat && Settings.Locked && !InCombat && now - LastCombatMs > 3000) { return; }
	{
		// only where the player wants it; while unlocked it always shows, so it can be placed
		std::string kind = MapKind();
		if (Settings.Locked && ((kind == "open" && !Settings.ShowInOpen) || (kind == "instance" && !Settings.ShowInInstance))) { return; }
	}

	const rc::Rotation* rot = Engine.GetRotation();
	if (!rot) { return; }
	if (Settings.OnlyMatchingSpec && Settings.RotationFile.empty() && (rot->Profession != prof || rot->Specialization != spec)) { return; }

	// ask for every icon of the build as soon as it is picked, so none pops in mid-fight
	if (IconsLoadedFor != rot)
	{
		IconsLoadedFor = rot;
		std::lock_guard<std::mutex> lock(Mutex);
		for (const rc::Skill& skill : rot->Skills) { GetIcon(skill.Icon); }
	}

	RenderOverlay();
}

static void HelpMarker(const char* aText)
{
	ImGui::SameLine();
	ImGui::TextDisabled("(?)");
	if (ImGui::IsItemHovered()) { ImGui::SetTooltip("%s", aText); }
}

// Opens a web page in the player's browser. Rotation files are editable text, so only plain web links are allowed.
static void OpenWebPage(const std::string& aUrl)
{
	if (aUrl.rfind("https://", 0) != 0 && aUrl.rfind("http://", 0) != 0) { return; }
	for (char c : aUrl)
	{
		if ((unsigned char)c <= 32 || c == '"' || c == '\'' || c == '<' || c == '>' || c == '|' || c == '^' || c == '`') { return; }
	}
	ShellExecuteA(nullptr, "open", aUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// Green or red lights for everything the overlay depends on, so nothing is silently off.
static void DrawStatus()
{
	bool arc, rt, keys, dynamic, hasDynamic, boons, build;
	std::string guide;
	{
		std::lock_guard<std::mutex> lock(Mutex);
		const rc::Rotation* rot = Engine.GetRotation();
		arc        = ArcEventsSeen > 0;
		rt         = RtData && RtData->GameBuild;
		keys       = !KeySource.empty();
		hasDynamic = rot && rot->HasDynamic();
		dynamic    = Engine.IsDynamic();
		guide      = GuideNote;
		boons      = BoonSeenAt != 0;
		build      = rot != nullptr;
	}
	auto light = [](bool aOk, bool aWarnOnly, const char* aGood, const char* aBad)
	{
		ImVec4 col = aOk ? ImVec4(0.45f, 1.0f, 0.5f, 1.0f) : aWarnOnly ? ImVec4(1.0f, 0.8f, 0.35f, 1.0f) : ImVec4(1.0f, 0.4f, 0.35f, 1.0f);
		ImGui::TextColored(col, aOk ? "OK " : aWarnOnly ? " ? " : "OFF");
		ImGui::SameLine();
		ImGui::TextUnformatted(aOk ? aGood : aBad);
	};
	ImGui::TextDisabled("Status");
	light(build, false, "A build is loaded for this character", "No build for this character's profession and elite spec");
	light(arc, true, "ArcDPS is sending combat events", "No ArcDPS events yet this session (fight something; needs ArcDPS and 'ArcDPS Integration')");
	light(rt, true, "RealTime API is running", "RealTime API not found (optional: downed state, cutscene pause)");
	light(keys, false, "Skill keys were read from the game", "Skill keys not read from the game: set them on the Skill keys tab");
	if (hasDynamic) { ImGui::TextDisabled("    Mode here: %s (set below)", dynamic ? "dynamic" : "the guide's order"); }
	if (!guide.empty()) { light(false, true, "", guide.c_str()); }
	light(boons, true, "Boons are being reported", "No boon report yet (normal when playing alone)");
	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
}

static void OptionsGeneral(bool& aChanged)
{
	DrawStatus();
	aChanged |= ImGui::Checkbox("Show the overlay", &Settings.Enabled);
	aChanged |= ImGui::Checkbox("Lock position", &Settings.Locked);
	HelpMarker("Unlocked: drag the overlay to move it.\nLocked: it stays put and clicks pass through to the game.");
	aChanged |= ImGui::Checkbox("Hide when out of combat", &Settings.HideOutOfCombat);
	HelpMarker("Only applies while the position is locked, so you can still place the overlay.");
	aChanged |= ImGui::Checkbox("Show in open world and cities", &Settings.ShowInOpen);
	ImGui::SameLine();
	aChanged |= ImGui::Checkbox("Show in instances", &Settings.ShowInInstance);
	HelpMarker("Instances are fractals, raids, strikes, dungeons and story. Applies while the position is locked.");
	aChanged |= ImGui::Checkbox("Check once a day whether the build guide has changed", &Settings.CheckGuides);
	HelpMarker("Loads the build guide's page (the one 'Open build guide' opens) and reads its 'last modified' date.\nIf it is newer than the version this rotation was made from, the status above says so.\nThe request carries nothing about you, your account or your character.");
	aChanged |= ImGui::Checkbox("Switch build by the weapons I use", &Settings.AutoBuild);
	HelpMarker("When an elite spec has more than one build (hammer or spear), three hits with the other build's weapon skills switch to it.\nOnly while the rotation is picked automatically.");

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();

	std::string source;
	{
		std::lock_guard<std::mutex> lock(Mutex);
		const rc::Rotation* active = Engine.GetRotation();
		// Picking a rotation for the character's own elite spec is remembered for that spec, so other characters
		// keep choosing automatically. Picking one for a different spec forces it everywhere until set back.
		uint32_t    prof    = MumbleId ? (uint32_t)MumbleId->Profession : 0;
		uint32_t    spec    = MumbleId ? MumbleId->Specialization : 0;
		std::string specKey = std::to_string(prof) + ":" + std::to_string(spec);
		bool        forced  = !Settings.RotationFile.empty();
		bool        chosen  = Settings.SpecChoice.count(specKey) != 0;

		std::string preview = active ? active->DisplayName() : std::string("None for this character");
		if (!forced && !chosen) { preview = "Automatic - " + preview; }
		if (ImGui::BeginCombo("Rotation", preview.c_str()))
		{
			if (ImGui::Selectable("Automatic", !forced && !chosen))
			{
				Settings.RotationFile.clear(); Settings.SpecChoice.erase(specKey); ReselectRotation = true; aChanged = true;
			}
			// this character's elite spec first, then its other specs; other professions only if asked for
			for (int pass = 0; pass < 3; pass++)
			{
				if (pass == 2 && !Settings.ShowAllBuilds) { break; }
				bool header = false;
				for (const rc::Rotation& rot : Rotations)
				{
					bool mine = rot.Profession == prof && rot.Specialization == spec;
					int  group = mine ? 0 : rot.Profession == prof ? 1 : 2;
					if (group != pass) { continue; }
					if (!header)
					{
						ImGui::TextDisabled(pass == 0 ? "For this elite spec" : pass == 1 ? "Other elite specs of this profession" : "Other professions");
						header = true;
					}
					std::string label = rot.DisplayName() + "##" + rot.File;
					if (ImGui::Selectable(label.c_str(), active && active->File == rot.File))
					{
						if (mine) { Settings.SpecChoice[specKey] = rot.File; Settings.RotationFile.clear(); }
						else      { Settings.RotationFile = rot.File; }
						ReselectRotation = true; aChanged = true;
					}
				}
			}
			ImGui::EndCombo();
		}
		if (active) { source = active->Source; }

		if (ImGui::Button("Restart rotation")) { Engine.Reset(); }
		HelpMarker("Back to the first step of the opener.");
	}

	ImGui::SameLine();
	if (ImGui::Button("Show full rotation")) { ShowSequence = true; }
	if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Every step laid out row by row like the guide, to check it against the build page."); }

	{
		std::lock_guard<std::mutex> lock(Mutex);
		const rc::Rotation* active = Engine.GetRotation();
		if (active && active->HasDynamic())
		{
			if (WantDynamic() && !active->DynStartWeapon.empty())
			{
				if (ImGui::Checkbox("Start by entering the Forge before the pull", &Settings.PrefightOpener)) { aChanged = true; ReselectRotation = true; }
				HelpMarker("Off: a fight starts on your weapon skills.\nOn: the first tile is Enter Forge, to press before the pull with F1 and F2, as the benchmark guides open.\nEither way, if you enter the Forge first or start on a weapon, the overlay follows what you do.");
			}
ImGui::TextUnformatted("How the overlay decides what comes next");
			if (ImGui::RadioButton("Follow the guide's order", &Settings.ModeChoice, 0)) { aChanged = true; ReselectRotation = true; }
			HelpMarker("The rotation exactly as the build guide writes it, step by step. A step whose skill is still recharging is passed over.\nBest for learning the build.");
			if (ImGui::RadioButton("Dynamic: the best skill that is ready", &Settings.ModeChoice, 1)) { aChanged = true; ReselectRotation = true; }
			HelpMarker("At every moment the highest-priority skill that is ready, for the weapon or Forge you are in.\nIt adapts when you skip something. The order can differ from the guide's.");
			if (ImGui::RadioButton("By place", &Settings.ModeChoice, 2)) { aChanged = true; ReselectRotation = true; }
			if (Settings.ModeChoice == 2)
			{
				ImGui::Indent();
				if (ImGui::Checkbox("Dynamic in open world", &Settings.DynOpen)) { aChanged = true; ReselectRotation = true; }
				ImGui::SameLine();
				if (ImGui::Checkbox("Dynamic in instances", &Settings.DynInstance)) { aChanged = true; ReselectRotation = true; }
				ImGui::Unindent();
			}
		}
		else if (active) { ImGui::TextDisabled("This rotation has no priorities for dynamic mode; it follows its fixed order."); }
	}

	if (!source.empty())
	{
		ImGui::SameLine();
		if (ImGui::Button("Open build guide")) { OpenWebPage(source); }
		if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Opens the build this rotation is based on in your browser:\n%s", source.c_str()); }
	}
}

static void OptionsKeys(bool& aChanged)
{
	bool keysChanged = false;

	if (ImGui::Checkbox("Use my Guild Wars 2 key binds", &Settings.AutoKeys))
	{
		aChanged = true;
		if (Settings.AutoKeys) { ImportGameKeys(); }
	}
	HelpMarker("Reads your skill keys from the game's key bind file each time the addon loads.\nTyping a key yourself below switches this off.");
	ImGui::SameLine();
	if (ImGui::Button("Read keys now"))
	{
		if (ImportGameKeys()) { Settings.AutoKeys = true; }
		aChanged = true;
	}

	if (KeySource.empty())
	{
		ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "No key bind file found yet.");
		ImGui::TextWrapped("In game: Options (F11) > Control Options > Export, at the bottom of the window. Save it, then press 'Read keys now'.");
	}
	else
	{
		ImGui::TextDisabled("%s: %s", Settings.AutoKeys ? "Read from" : "Last read from", KeySource.c_str());
		ImGui::TextDisabled("Changed a key in game? Export again (Options > Control Options > Export), then 'Read keys now'.");
	}

	// --- which utility slot each utility skill of this build sits in on the player's bar
	{
		std::lock_guard<std::mutex> lock(Mutex);
		if (ActiveRotation >= 0 && (size_t)ActiveRotation < Rotations.size())
		{
			rc::Rotation& rot = Rotations[ActiveRotation];
			static const char* const utilSlots[3] = { "util1", "util2", "util3" };
			bool any = false;
			for (rc::Skill& skill : rot.Skills)
			{
				int current = -1;
				for (int u = 0; u < 3; u++) { if (skill.Slot == utilSlots[u]) { current = u; } }
				if (current < 0) { continue; }
				if (!any)
				{
					ImGui::Spacing();
					ImGui::Separator();
					ImGui::TextUnformatted("Where this build's utility skills are on your bar");
					if (ImGui::Checkbox("Work it out from the keys I press", &Settings.AutoSlots)) { aChanged = true; }
					HelpMarker("The game does not tell addons what is on your skill bar. The addon watches which utility key you press when\na utility skill goes off (or is due), and moves the skill to that slot after it has seen it a couple of times.\nYou can also set it by hand here.");
					any = true;
				}
				std::string labels[3];
				for (int u = 0; u < 3; u++)
				{
					const char* key = KeyLabelForSlot(utilSlots[u]);
					labels[u] = std::string(u == 0 ? "1st" : u == 1 ? "2nd" : "3rd") + " utility slot" + (key[0] ? std::string("  [") + key + "]" : "");
				}
				ImGui::PushID(skill.Key.c_str());
				ImGui::PushItemWidth(190.0f);
				if (ImGui::BeginCombo(skill.Name.c_str(), labels[current].c_str()))
				{
					for (int u = 0; u < 3; u++)
					{
						if (!ImGui::Selectable(labels[u].c_str(), u == current) || u == current) { continue; }
						// whatever was in the chosen slot takes this skill's old one, so no two share a slot
						for (rc::Skill& other : rot.Skills)
						{
							if (&other != &skill && other.Slot == utilSlots[u])
							{
								other.Slot = utilSlots[current];
								Settings.SlotOverride[rot.File][other.Key] = other.Slot;
							}
						}
						skill.Slot = utilSlots[u];
						Settings.SlotOverride[rot.File][skill.Key] = skill.Slot;
						aChanged = true;
					}
					ImGui::EndCombo();
				}
				ImGui::PopItemWidth();
				ImGui::PopID();
			}
			if (any) { ImGui::Separator(); }
		}
	}

	ImGui::Spacing();
	ImGui::Columns(3, "##keycols", false);
	for (int i = 0; i < kSlotCount; i++)
	{
		ImGui::PushID(i);
		ImGui::PushItemWidth(80.0f);
		if (ImGui::InputText(kSlotLabels[i], Settings.Keys[i], sizeof(Settings.Keys[i])))
		{
			keysChanged = true;
			Settings.AutoKeys = false; // keep what the player typed
		}
		ImGui::PopItemWidth();
		if (Settings.Keys[i][0] && !ParsedKeys[i].Vk)
		{
			ImGui::SameLine();
			ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "!");
			if (ImGui::IsItemHovered()) { ImGui::SetTooltip("Shown as a label, but not a key the addon can watch.\nExamples it understands: 1   E   F4   Shift+2   Mouse4   Space"); }
		}
		ImGui::PopID();
		ImGui::NextColumn();
	}
	ImGui::Columns(1);
	ImGui::Spacing();
	if (ImGui::Button("Reset to 1-5, 6-0, F1-F4"))
	{
		ResetKeysToDefault();
		Settings.AutoKeys = false;
		keysChanged = true;
	}
	if (keysChanged) { ReparseKeys(); aChanged = true; }
}

static void OptionsSmart(bool& aChanged)
{
	aChanged |= ImGui::Checkbox("When my target dies, restart on the best step right away", &Settings.RestartOnKill);
	HelpMarker("Starts on the weapon you are holding and leaves out skills that are still recharging,\ninstead of waiting to leave combat and starting from the top.");

	aChanged |= ImGui::Checkbox("Check my casts against the ArcDPS log after each fight", &Settings.ReadArcLogs);
	HelpMarker("ArcDPS no longer sends cast starts or weapon swaps while you fight, but the log file it writes afterwards has them.\n"
			   "The addon reads that file to learn skill IDs it lacked and to correct recharges it estimated too long,\n"
			   "and adds a line to the fight report. ArcDPS must be set to save logs; by default it does so for bosses and golems.\n"
			   "The file is only read on this computer.");

	if (ImGui::Checkbox("Skip skills that are still recharging", &Settings.SkipRecharging)) { aChanged = true; ReselectRotation = true; }
	HelpMarker("If the next skill was used recently and is estimated to need more than 1.5s, the overlay moves on to the next one\ninstead of telling you to press it. Recharge is estimated from your own casts; the game does not report it.");
	{
		std::lock_guard<std::mutex> lock(Mutex);
		if (BoonSeenAt)
		{
			uint64_t t = Now();
			ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.55f, 1.0f), "Boons are being read: alacrity %s, quickness %s", t < AlacrityUntil ? "on" : "off", t < QuicknessUntil ? "on" : "off");
		}
	}
	if (ImGui::Checkbox("I usually have alacrity (used until boons are read)", &Settings.AssumeAlacrity)) { aChanged = true; ReselectRotation = true; }
	HelpMarker("The game does not tell addons real cooldowns, so they are estimated from when you cast.\nOff: estimates start at the listed recharge and get shorter as you are seen casting sooner.\nOn: they start 20% shorter, as with alacrity. If you turn this on without alacrity, skills show as ready too early.");

	aChanged |= ImGui::Checkbox("Follow my key presses too", &Settings.KeyAdvance);
	HelpMarker("Weapon swap, Enter/Exit Forge, stances and virtues may leave no combat event.\nFor those the addon watches your skill keys. It never presses anything.");

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
	aChanged |= ImGui::Checkbox("Show a report after each fight", &Settings.ShowReport);
	if (Settings.ShowReport)
	{
		ImGui::SameLine();
		aChanged |= ImGui::Checkbox("only after a worse one", &Settings.ReportOnlyWorse);
		HelpMarker("Opens by itself only when the fight was below your recent average, or a skill was cut off.\nThe last report is always in the bar icon's right-click menu.");
	}
	HelpMarker("How many steps you hit in order, what you skipped, which instants you forgot and where you stalled.\nIt closes by itself when the next fight starts.");
	ImGui::SameLine();
	if (ImGui::Button("Show last report")) { ReportOpen = true; ReportAutoOpened = false; }
	aChanged |= ImGui::Checkbox("Practice mode", &Settings.PracticeMode);
	HelpMarker("Shows your current streak of steps in order and your best, and calls out each step you skip.");

	ImGui::Spacing();
	aChanged |= ImGui::Checkbox("Sounds", &Settings.Sounds);
	HelpMarker("Low health: two high beeps. Elite ready again: rising chime. Skipped step (practice mode): low blip.");
	if (Settings.Sounds)
	{
		ImGui::SameLine();
		ImGui::PushItemWidth(160.0f);
		aChanged |= ImGui::SliderFloat("Volume", &Settings.SoundVolume, 0.0f, 1.0f, "%.2f");
		ImGui::PopItemWidth();
		if (ImGui::IsItemDeactivatedAfterEdit())
		{
			snd::Init(Settings.SoundVolume);
			snd::Play(snd::Ready); // so the new volume can be heard
		}
	}

	ImGui::Spacing();
	aChanged |= ImGui::Checkbox("Warn me when I am in danger", &Settings.LowHealthAlert);
	HelpMarker("The game does not report your health to addons. The addon sees every hit you take (ArcDPS), and warns when you\nlose a lot in a few seconds. With the RealTime API addon installed and your full health entered below, it also\nkeeps a running estimate of your health and warns when that is low.");
	if (Settings.LowHealthAlert)
	{
		aChanged |= ImGui::Checkbox("Also flash the screen edges", &Settings.ScreenFlash);
		ImGui::PushItemWidth(220.0f);
		aChanged |= ImGui::InputInt("My full health", &Settings.MaxHealth, 0, 0);
		HelpMarker("The number in your health globe at full health, for example 14035. Leave 0 if you do not want to enter it;\nthe warnings then assume 15,000.");
		Settings.MaxHealth = std::clamp(Settings.MaxHealth, 0, 100000);
		aChanged |= ImGui::SliderInt("Heavy damage", &Settings.BurstPct, 10, 90, "%d%% of health in 4s");
		aChanged |= ImGui::SliderInt("Low health", &Settings.LowHealthPct, 0, 90, Settings.LowHealthPct > 0 ? "below %d%%" : "rotation default");
		ImGui::PopItemWidth();

		std::lock_guard<std::mutex> lock(Mutex);
		if (EstHealthAt && Settings.MaxHealth > 0) { ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.55f, 1.0f), "Health estimate: %.0f%% (from the RealTime API addon)", SelfHealth); }
		else if (RtEventsSeen || RtSelfId)         { ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "RealTime API is running. Enter your full health above to get a health estimate."); }
		else                                       { ImGui::TextDisabled("Watching the hits you take. For a health estimate, install the RealTime API addon from the Nexus library."); }
		ImGui::TextDisabled("Damage taken in the last 4 seconds: %.0f", BurstTaken);
	}
}

static void OptionsLook(bool& aChanged)
{
	ImGui::PushItemWidth(220.0f);
	aChanged |= ImGui::SliderFloat("Size", &ScaleRef(), 0.5f, 3.0f, "%.2f");
	aChanged |= ImGui::SliderInt("Steps shown ahead", &Settings.Upcoming, 0, 10);
	if (ImGui::IsItemHovered()) { ImGui::SetTooltip("The tiles after the one to press now. In dynamic mode they keep their order:\nwhat is shown as next is what comes next, unless that skill can no longer be used."); }
	aChanged |= ImGui::SliderFloat("Background darkness", &Settings.BackgroundAlpha, 0.0f, 1.0f, "%.2f");
	ImGui::PopItemWidth();
	ImGui::Spacing();
	aChanged |= ImGui::Checkbox("Instants on a strip of their own", &Settings.InstantStrip);
	HelpMarker("Every instant of the build has a fixed spot under the row and lights up when you should press it.\nThe row itself then never jumps to make room. Off: instants sit next to their skill as before.");
	aChanged |= ImGui::Checkbox("Cast bar under the tile to press", &Settings.TimingBar);
	HelpMarker("Fills while the skill you just used is casting. It is not a deadline: nothing goes away when it is full.\nIt only shows when your next key press will be counted.");
	aChanged |= ImGui::Checkbox("Large key on each tile", &Settings.BigKeys);
	HelpMarker("The key in the middle of the tile, the icon faint behind it.");
	aChanged |= ImGui::Checkbox("Position and size per profession", &Settings.LayoutPerProf);
	HelpMarker("Each profession remembers where its overlay sits and how big it is. Turning this on starts each one at the default spot.");
	if (!Settings.InstantStrip) { aChanged |= ImGui::Checkbox("Instants in the same row as their skill", &Settings.InstantsInline); }
	HelpMarker("On: reads like the guide, \"2 + Effulgent Stance + F1 + F2\".\nOff: instants sit in a second row of small icons under the skill they belong to.");
	aChanged |= ImGui::Checkbox("Key labels on the icons", &Settings.ShowKeys);
	aChanged |= ImGui::Checkbox("Skill name and tip under the icons", &Settings.ShowText);
	aChanged |= ImGui::Checkbox("Show the step I just did (dimmed)", &Settings.ShowPrevious);
	if (ImGui::Checkbox("Icon in the Nexus bar", &Settings.QuickAccess)) { aChanged = true; ApplyQuickAccess(); }
	HelpMarker("Click it to show or hide the overlay. Right-click it for lock, dynamic mode, restart, the full rotation and the last report.");
}

// Caller must hold Mutex. Everything needed to see how tracking is doing, as plain text. No character or account names.
static std::string BuildDiagnosticsLocked()
{
	std::ostringstream out;
	char line[512];
	uint64_t now = Now();

	out << "Rotation Coach diagnostics  v" << ADDON_VER_MAJOR << "." << ADDON_VER_MINOR << "." << ADDON_VER_BUILD << "\n";
	const rc::Rotation* rot = Engine.GetRotation();
	out << "rotation: " << (rot ? rot->DisplayName() + " (" + rot->File + ")" : std::string("none")) << "\n";
	out << "profession " << LastProf << ", elite spec " << LastSpec << ", map " << LastMapId << " (" << MapKind() << ")\n";
	out << "events: arcdps " << ArcEventsSeen << ", realtime api " << RtEventsSeen << "\n";
	snprintf(line, sizeof(line), "health reported: %s\n", SelfHealth >= 0.0f ? "yes" : "no");
	out << line;
	out << "weapon believed in hand: " << (Engine.CurrentWeapon().empty() ? "unknown" : Engine.CurrentWeapon()) << "\n";
	out << "mode: " << (Engine.IsDynamic() ? "dynamic, stance " + Engine.DynamicState() : std::string("fixed order")) << "\n";
	if (Engine.IsDynamic() && rot)
	{
		out << "plan:";
		for (size_t i = 0; i < 8; i++)
		{
			const rc::Step* step = Engine.StepAt(Engine.Position() + i);
			if (!step) { break; }
			out << " " << rot->Skills[step->Skill].Key;
		}
		out << "\n";
	}
	snprintf(line, sizeof(line), "realtime api: own agent %s, cast starts %llu (of %llu seen from anyone), health events %llu, failed casts %llu\n",
			 RtSelfId ? "known" : "not known yet", (unsigned long long)RtCasts, (unsigned long long)RtCastsRaw, (unsigned long long)RtHealthEvents,
			 (unsigned long long)RtFailed);
	out << line;
	out << "realtime api events:";
	if (RtEventCounts.empty()) { out << " none besides health"; }
	for (const auto& counted : RtEventCounts) { out << " " << counted.first << "=" << counted.second; }
	out << "\n";
	if (RtData && RtData->GameBuild)
	{
		snprintf(line, sizeof(line), "realtime api data: group type %u, members %u, map type %u, character state 0x%x, last energy %.0f\n",
				 (unsigned)RtData->GroupType, (unsigned)RtData->GroupMemberCount, (unsigned)RtData->MapType, (unsigned)RtData->CharacterState, RtEnergy);
		out << line;
	}
	snprintf(line, sizeof(line), "boons: %s, alacrity %s, quickness %s, recharge factor %.2f\n", BoonSeenAt ? "reported" : "not seen yet",
			 now < AlacrityUntil ? "yes" : "no", now < QuicknessUntil ? "yes" : "no", Engine.CooldownScale);
	out << line;
	snprintf(line, sizeof(line), "damage taken last 4s: %.0f, health estimate: %s, full health setting: %d\n", BurstTaken,
			 (EstHealthAt && Settings.MaxHealth > 0) ? "yes" : "no", Settings.MaxHealth);
	out << line;
	// what ArcDPS sends, by feed and kind (see the evtc README for the numbers)
	for (int feed = 0; feed < 2; feed++)
	{
		out << "arcdps " << (feed ? "area " : "local") << " feed: results";
		bool any = false;
		for (int r = 0; r < 32; r++) { uint32_t n = ArcResultCounts[feed][r]; if (n) { out << " r" << r << "=" << n; any = true; } }
		if (!any) { out << " none"; }
		out << "; records";
		any = false;
		for (int k = 1; k < 256; k++) { uint32_t n = ArcStateCounts[feed][k]; if (n) { out << " s" << k << "=" << n; any = true; } }
		if (!any) { out << " none"; }
		out << "; old-format buffs " << ArcBuffCounts[feed] << ", activations " << ArcActivationCounts[feed] << ", target messages " << ArcTargetMsgs[feed]
			<< "; event age last " << ArcAgeMs[feed] << "ms, max " << ArcAgeMaxMs[feed] << "ms\n";
	}
	out << "slow feed delay: " << AreaDelayMs.load() << "ms; raw clock minus time field: local " << ArcRawDelta[0].load()
		<< ", area " << ArcRawDelta[1].load() << "\n";
	out << "break bars: " << Settings.BarSpecies.size() << " enemy kind(s) remembered, current target species " << ArcTargetSpecies << "\n";
	out << "key file: " << (KeySource.empty() ? "none read" : fs::path(KeySource).filename().string()) << "\n";
	for (const std::string& review : LogReviewLines) { out << review << "\n"; }
	if (LogReviewLines.empty()) { out << "combat log: " << (Settings.ReadArcLogs ? "nothing read yet" : "reading is off") << "\n"; }
	out << "settings: key_advance=" << Settings.KeyAdvance << " skip_recharging=" << Settings.SkipRecharging << " start_with_alacrity=" << Settings.AssumeAlacrity
		<< " auto_slots=" << Settings.AutoSlots << " auto_keys=" << Settings.AutoKeys << "\n";

	out << "\nkeys:";
	for (int i = 0; i < kSlotCount; i++) { out << " " << kSlots[i] << "=" << (Settings.Keys[i][0] ? Settings.Keys[i] : "-") << (ParsedKeys[i].Vk ? "" : "(!)"); }
	out << "\n";

	if (rot)
	{
		out << "\nskills (slot, ids, recharge):\n";
		for (size_t i = 0; i < rot->Skills.size(); i++)
		{
			const rc::Skill& skill = rot->Skills[i];
			std::string ids;
			for (uint32_t id : skill.Ids) { ids += (ids.empty() ? "" : ",") + (id == rc::ID_WEAPON_SWAP ? std::string("swap") : std::to_string(id)); }
			float using_ = Engine.EffectiveCooldown((int)i);
			snprintf(line, sizeof(line), "  %-10s %-24s %-6s ids[%s]  base %.0f using %.1f %s%s\n", skill.Key.c_str(), skill.Name.c_str(), skill.Slot.c_str(), ids.c_str(),
					 skill.Cooldown, using_, Engine.LearnedCooldown((int)i) > 0.0f ? "learned" : "assumed", Engine.IsEventConfirmed((int)i) ? " confirmed" : "");
			out << line;
		}
	}

	if (!ReportLines.empty())
	{
		out << "\nlast fight report:\n";
		for (const std::string& report : ReportLines) { out << "  " << report << "\n"; }
	}

	out << "\nevent log, oldest first (seconds ago | source | kind | id | skill | result | repeats):\n";
	for (const LogEntry& entry : EventLog)
	{
		std::string id = entry.Id == rc::ID_WEAPON_SWAP ? "swap" : entry.Id ? std::to_string(entry.Id) : "-";
		snprintf(line, sizeof(line), "%8.1f | %-9s | %-6s | %-7s | %-28s | %-10s | %d\n", (now - entry.Time) / 1000.0f, entry.Source, entry.Kind, id.c_str(),
				 entry.Name.c_str(), MatchLabel(entry.Result), entry.Count);
		out << line;
	}
	return out.str();
}

static std::string DiagnosticsNote; // result of the last export, shown under the button

static void OptionsAdvanced(bool& aChanged)
{
	ImGui::PushItemWidth(220.0f);
	if (ImGui::SliderInt("Catch-up window (steps)", &Settings.Lookahead, 0, 8)) { aChanged = true; ReselectRotation = true; }
	HelpMarker("If you skip steps, a cast that matches one of the next N steps moves the rotation forward to it.");
	aChanged |= ImGui::SliderFloat("Restart after leaving combat (s)", &Settings.ResetDelay, 0.5f, 30.0f, "%.1f");
	ImGui::PopItemWidth();
	if (Settings.RotationFile.empty())
	{
		aChanged |= ImGui::Checkbox("Hide on characters without a matching rotation", &Settings.OnlyMatchingSpec);
	}
	aChanged |= ImGui::Checkbox("List other professions' builds in the rotation picker", &Settings.ShowAllBuilds);
	HelpMarker("Off: the picker only shows builds for the profession you are playing.");

	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();

	if (ImGui::CollapsingHeader("What the addon has learned about this build"))
	{
		std::lock_guard<std::mutex> lock(Mutex);
		const rc::Rotation* rot = Engine.GetRotation();
		if (!rot) { ImGui::TextDisabled("No build loaded."); }
		else
		{
			ImGui::TextDisabled("Applied by itself and kept between sessions. Recharge: from your casts and the ArcDPS log. Pace: your time from a skill to the next.");
			ImGui::Columns(5, "##learned", false);
			ImGui::TextDisabled("Skill"); ImGui::NextColumn();
			ImGui::TextDisabled("Recharge (file)"); ImGui::NextColumn();
			ImGui::TextDisabled("learned"); ImGui::NextColumn();
			ImGui::TextDisabled("Cast (file)"); ImGui::NextColumn();
			ImGui::TextDisabled("your pace"); ImGui::NextColumn();
			int rows = 0;
			for (size_t i = 0; i < rot->Skills.size(); i++)
			{
				float cd = Engine.LearnedCooldown((int)i), pace = Engine.LearnedCastOf((int)i);
				if (cd <= 0.0f && pace <= 0.0f) { continue; }
				rows++;
				ImGui::TextUnformatted(rot->Skills[i].Name.c_str()); ImGui::NextColumn();
				ImGui::Text("%.1fs", rot->Skills[i].Cooldown); ImGui::NextColumn();
				if (cd > 0.0f) { ImGui::Text("%.1fs", cd); } else { ImGui::TextDisabled("-"); }
				ImGui::NextColumn();
				ImGui::Text("%.2fs", rot->Skills[i].Cast); ImGui::NextColumn();
				if (pace > 0.0f) { ImGui::Text("%.2fs", pace); } else { ImGui::TextDisabled("-"); }
				ImGui::NextColumn();
			}
			ImGui::Columns(1);
			if (!rows) { ImGui::TextDisabled("Nothing yet. It fills in as you fight."); }
			if (ImGui::Button("Forget all of it for this build"))
			{
				for (size_t i = 0; i < rot->Skills.size(); i++) { Engine.SetLearnedCooldown((int)i, 0.0f); Engine.SetLearnedCast((int)i, 0.0f); }
				Settings.LearnedCd.erase(rot->File);
				Settings.LearnedCast.erase(rot->File);
				aChanged = true;
			}
		}
	}
	ImGui::Spacing();

	if (ImGui::Button("Open event log")) { ShowLogWindow = true; }
	HelpMarker("Shows every cast the addon sees and the skill ID the game reported. Use it when a skill is not recognised.");

	std::lock_guard<std::mutex> lock(Mutex);

	ImGui::SameLine();
	if (ImGui::Button("Copy diagnostics"))
	{
		std::string text = BuildDiagnosticsLocked();
		ImGui::SetClipboardText(text.c_str());
		fs::path file = AddonDir() / "diagnostics.txt";
		std::ofstream out(file, std::ios::binary | std::ios::trunc);
		out << text;
		DiagnosticsNote = "Copied to the clipboard (paste it anywhere) and saved to " + file.string();
	}
	HelpMarker("Puts the event log, cooldown estimates, keys and settings on the clipboard as text, and saves the same\nto diagnostics.txt in the addon folder. It contains no character or account names.");
	if (!DiagnosticsNote.empty()) { ImGui::TextWrapped("%s", DiagnosticsNote.c_str()); }

	aChanged |= ImGui::Checkbox("Suggest skill IDs it does not know yet", &Settings.LearnIds);
	HelpMarker("When you press the key for the expected skill and a cast with an unknown ID starts right after,\nit is offered here. Check the name before you accept: it is a guess from timing.");
	if (Settings.LearnIds && RenderSuggestionsLocked()) { ImGui::Spacing(); }

	if (const rc::Rotation* rot = Engine.GetRotation())
	{
		if (ImGui::TreeNode("Cooldown estimates"))
		{
			ImGui::TextDisabled("Learned from the time between your own casts, and kept between sessions.");
			ImGui::TextDisabled("'confirmed' = the game reports this skill after its key, so a press that does nothing is not counted.");
			for (size_t i = 0; i < rot->Skills.size(); i++)
			{
				const rc::Skill& skill = rot->Skills[i];
				if (skill.Charges > 1)
				{
					ImGui::Text("%-22s %d charges, %.0fs each", skill.Name.c_str(), skill.Charges, skill.ChargeCd);
					continue;
				}
				if (skill.Cooldown <= 0.0f) { continue; }
				float using_ = Engine.EffectiveCooldown((int)i);
				bool  learned = fabsf(using_ - skill.Cooldown * Engine.CooldownScale) > 0.01f;
				ImGui::Text("%-22s base %4.0fs   using %5.1fs  %s%s", skill.Name.c_str(), skill.Cooldown, using_, learned ? "(learned)" : "(assumed)",
							Engine.IsEventConfirmed((int)i) ? "  confirmed" : "");
			}
			ImGui::TreePop();
		}
	}

	ImGui::Spacing();
	if (ImGui::Button("Reload rotation files")) { LoadRotationsLocked(); }
	HelpMarker("Re-reads the rotation files after you edit them.");
	ImGui::SameLine();
	if (ImGui::Button("Restore built-in rotations")) { WriteDefaultRotation(true); LoadRotationsLocked(); }
	HelpMarker("Overwrites the rotation files that ship with the addon with their built-in versions. Files you added are not touched.");
	for (const std::string& err : LoadErrors) { ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", err.c_str()); }
	ImGui::TextDisabled("Rotation files: %s", (AddonDir() / "rotations").string().c_str());
}

static void AddonOptions()
{
	bool changed = false;

	// The one thing that has to work for the overlay to follow along, so it sits above the tabs.
	{
		std::lock_guard<std::mutex> lock(Mutex);
		if (ArcEventsSeen || RtEventsSeen)
		{
			ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.55f, 1.0f), "Seeing your casts (ArcDPS: %llu, RealTime API: %llu)",
							   (unsigned long long)ArcEventsSeen, (unsigned long long)RtEventsSeen);
		}
		else
		{
			ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "No casts seen yet. Hit something. If this stays, install ArcDPS and the 'ArcDPS Integration' addon.");
		}
	}

	if (ImGui::BeginTabBar("##rotacoach_tabs"))
	{
		if (ImGui::BeginTabItem("General"))    { ImGui::Spacing(); OptionsGeneral(changed);  ImGui::EndTabItem(); }
		if (ImGui::BeginTabItem("Skill keys")) { ImGui::Spacing(); OptionsKeys(changed);     ImGui::EndTabItem(); }
		if (ImGui::BeginTabItem("Smart help")) { ImGui::Spacing(); OptionsSmart(changed);    ImGui::EndTabItem(); }
		if (ImGui::BeginTabItem("Look"))       { ImGui::Spacing(); OptionsLook(changed);     ImGui::EndTabItem(); }
		if (ImGui::BeginTabItem("Advanced"))   { ImGui::Spacing(); OptionsAdvanced(changed); ImGui::EndTabItem(); }
		ImGui::EndTabBar();
	}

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
	if (Settings.AutoKeys) { ImportGameKeys(); }
	snd::Init(Settings.SoundVolume);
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
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_HEALTH, OnRtHealth);
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_DEATH, OnRtDeath);
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_SKILL_OUT_OF_RANGE, OnRtOutOfRange);
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_SKILL_OBSTRUCTED, OnRtObstructed);
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_BREAKBAR, OnRtBreakbar);
	APIDefs->Events_Subscribe(EV_RTAPI_COMBAT_ENERGY, OnRtEnergy);
	for (const auto& counter : kRtCounters) { APIDefs->Events_Subscribe(counter.Event, counter.Handler); }

	APIDefs->WndProc_Register(OnWndProc);

	APIDefs->InputBinds_RegisterWithString(KB_TOGGLE, OnInputBind, "(null)");
	APIDefs->InputBinds_RegisterWithString(KB_RESET, OnInputBind, "(null)");
	APIDefs->InputBinds_RegisterWithString(KB_SKIP, OnInputBind, "(null)");
	APIDefs->InputBinds_RegisterWithString(KB_BACK, OnInputBind, "(null)");
	APIDefs->InputBinds_RegisterWithString(KB_LOCK, OnInputBind, "(null)");

	APIDefs->GUI_Register(RT_Render, AddonRender);
	APIDefs->GUI_Register(RT_OptionsRender, AddonOptions);
	ApplyQuickAccess();

	Log(LOGL_INFO, "Loaded with " + std::to_string(Rotations.size()) + " rotation(s).");
}

static void AddonUnload()
{
	APIDefs->GUI_Deregister(AddonRender);
	APIDefs->GUI_Deregister(AddonOptions);
	if (QaAdded)
	{
		APIDefs->QuickAccess_RemoveContextMenu(QA_MENU_ID);
		APIDefs->QuickAccess_Remove(QA_ID);
		QaAdded = false;
	}
	{
		std::lock_guard<std::mutex> lock(Mutex);
		LogPending.Active = false;
	}
	if (LogThread.joinable()) { LogThread.join(); } // a log being read finishes first; it is bounded in size
	if (GuideThread.joinable()) { GuideThread.join(); } // at most the page load's timeouts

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
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_HEALTH, OnRtHealth);
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_DEATH, OnRtDeath);
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_SKILL_OUT_OF_RANGE, OnRtOutOfRange);
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_SKILL_OBSTRUCTED, OnRtObstructed);
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_BREAKBAR, OnRtBreakbar);
	APIDefs->Events_Unsubscribe(EV_RTAPI_COMBAT_ENERGY, OnRtEnergy);
	for (const auto& counter : kRtCounters) { APIDefs->Events_Unsubscribe(counter.Event, counter.Handler); }

	{
		std::lock_guard<std::mutex> lock(Mutex);
		SaveLearnedCooldownsLocked();
	}
	SaveSettings();
	snd::Stop();

	std::lock_guard<std::mutex> lock(Mutex);
	Suggestions.clear();
	ReportLines.clear();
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
	AddonDef.Author      = "fabston";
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
