///----------------------------------------------------------------------------------------------------
/// Reads an ArcDPS combat log file (.evtc, or .zevtc which is the same inside a zip) and pulls out what the
/// player cast. The live feed no longer carries cast starts or weapon swaps; the log file written after a
/// fight still does. Plain C++: no Windows, no game. Only ever reads the bytes it is given.
///----------------------------------------------------------------------------------------------------
#ifndef ROTATION_COACH_EVTC_H
#define ROTATION_COACH_EVTC_H

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace rc
{
	struct LogCast
	{
		uint32_t Skill    = 0;
		uint64_t Time     = 0; // ms, the clock ArcDPS stamps events with (timeGetTime)
		int32_t  Duration = 0; // ms the game says the animation takes; 0 if not given
	};

	struct LogSummary
	{
		std::string Build;                          // ArcDPS build that wrote the log, "20261201"
		uint16_t    Boss = 0;                       // species the log was written for
		uint64_t    First = 0, Last = 0;            // time of the first and last event
		std::vector<LogCast>            Casts;      // the player's own cast starts, in order
		std::vector<uint64_t>           Swaps;      // the player's own weapon swaps
		std::map<uint32_t, std::string> SkillNames; // every skill the log names
		size_t      Events = 0;
	};

	/// Decompresses raw deflate data. False if the data is damaged or would exceed aMaxOut bytes.
	bool Inflate(const uint8_t* aData, size_t aSize, std::vector<uint8_t>& aOut, size_t aMaxOut);

	/// Parses the contents of a .evtc or .zevtc file. On failure aError says why and aOut is not to be used.
	bool ReadCombatLog(const std::vector<uint8_t>& aFile, LogSummary& aOut, std::string& aError);
}

#endif
