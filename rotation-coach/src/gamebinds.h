// Reads Guild Wars 2 keybind XML (the game's "Export" file, and the copy Nexus keeps).
// Pure C++ so it can be tested natively; turning a game key code into a Windows key happens in entry.cpp.
#pragma once

#include <map>
#include <string>

namespace rc
{
	struct GameKey
	{
		enum EDevice { None, Keyboard, Mouse };
		EDevice Device = None;
		int     Button = 0; // keyboard: the game's own key code; mouse: 0 LMB, 1 MMB, 2 RMB, 3 M4, 4 M5
		int     Mod    = 0; // bit 1 = Shift, 2 = Ctrl, 4 = Alt
	};

	// Game bind IDs for the skill bar (same numbers as EGameBinds in Nexus.h).
	enum
	{
		GBID_WeaponSwap  = 17,
		GBID_Weapon1     = 18, // .. Weapon5 = 22
		GBID_Heal        = 23,
		GBID_Utility1    = 24, // .. Utility3 = 26
		GBID_Elite       = 27,
		GBID_Profession1 = 28  // .. Profession4 = 31
	};

	// Returns action id -> key. Uses the primary bind, or the secondary one if the primary is empty.
	std::map<int, GameKey> ParseGameBinds(const std::string& aXml);
}
