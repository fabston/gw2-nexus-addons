// Rotation data model and the step-tracking engine.
// Pure C++ (no Windows / ImGui), so it can be unit tested on any platform.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace rc
{
	// Pseudo skill ID used for "the player swapped weapons" (ArcDPS reports it as a state change, not a skill).
	constexpr uint32_t ID_WEAPON_SWAP = 0xFFFFFF01u;

	enum class Detect
	{
		Combat, // advance only on combat events
		Key,    // advance only on the player's key press
		Both    // whichever arrives first
	};

	struct Skill
	{
		std::string           Key;   // short id used by steps, e.g. "gs2"
		std::string           Name;
		std::string           Slot;  // w1-w5, heal, util1-util3, elite, f1-f4, swap
		std::string           Set;   // colour group: gs, hammer, forge, instant, swap, ...
		std::string           Icon;  // "<hash>/<id>.png" on render.guildwars2.com
		std::vector<uint32_t> Ids;
		Detect                DetectMode = Detect::Combat;
		uint32_t              DedupeMs   = 800;
		float                 Cooldown   = 0.0f; // base recharge in seconds; 0 = not tracked
	};

	struct Step
	{
		int              Skill = -1;
		std::vector<int> With;        // instants pressed during this step
		std::string      Note;
		bool             Optional = false;
	};

	// Something the overlay should flash when a condition is met (e.g. low health), with skills to suggest.
	struct Alert
	{
		bool             Enabled = false;
		float            Below   = 0.0f; // threshold in percent, where it applies
		std::string      Text;
		std::vector<int> Skills;
	};

	struct Rotation
	{
		std::string        Name;
		std::string        Source;
		std::string        File;
		uint32_t           Profession     = 0;
		uint32_t           Specialization = 0;
		std::vector<Skill> Skills;
		std::vector<Step>  Opener;
		std::vector<Step>  Loop;
		std::vector<std::string> Weapons; // 'set' names that are weapon sets, e.g. gs / hammer
		Alert              LowHealth;

		// Parses rotation JSON. Returns false and fills aError on failure.
		bool Parse(const std::string& aJson, std::string& aError);
	};

	enum class Match
	{
		None,      // not part of what is expected right now
		Advanced,  // the rotation moved forward
		Instant,   // an instant attached to a nearby step was ticked off
		Duplicate  // a repeat event of a cast that was already counted
	};

	class Engine
	{
	public:
		void SetRotation(const Rotation* aRotation);
		const Rotation* GetRotation() const { return Rot; }

		// Back to the very first step. Remembered cooldowns are kept.
		void Reset();
		// Restart for a new target mid-fight: picks the best place to start from the weapon currently
		// held and what is still recharging, instead of always starting at the top.
		void SmartRestart(uint64_t aNowMs);
		// Moves past optional steps whose skill is still recharging. Returns true if the position changed.
		bool SettleSkips(uint64_t aNowMs);

		// Estimated seconds until this skill is ready again (0 = ready, or not tracked).
		float Remaining(int aSkill, uint64_t aNowMs) const;
		const std::string& CurrentWeapon() const { return CurWeapon; }

		// A combat event with this skill ID was seen for the player.
		Match OnCombat(uint32_t aSkillId, uint64_t aNowMs);
		// The player pressed the key bound to this slot (e.g. "w2", "f4", "swap").
		Match OnKey(const std::string& aSlot, uint64_t aNowMs);

		void Skip(uint64_t aNowMs);
		void Back(uint64_t aNowMs);

		// Step at aPosition (absolute, opener first then the loop repeating). nullptr past the end.
		const Step* StepAt(size_t aPosition) const;
		size_t Position() const { return Pos; }
		bool   Finished() const { return StepAt(Pos) == nullptr; }
		bool   Started() const { return Progressed; } // any step done since the last restart
		bool   IsWithDone(size_t aPosition, size_t aWithIndex) const;
		uint64_t LastAdvanceMs() const { return LastAdvance; }

		int   Lookahead     = 4;    // how many steps ahead a cast may match (resync after skipped steps)
		float CooldownScale = 0.8f; // 0.8 = assume alacrity, 1.0 = no alacrity

	private:
		void  AdvanceTo(size_t aNewPos, uint64_t aNowMs);
		void  NoteCast(const std::vector<int>& aSkills, uint64_t aNowMs);
		void  NoteWeapon(const Step& aDone);
		bool  IsWeaponSet(const std::string& aSet) const;
		bool  IsSwap(int aSkill) const;
		Match TickInstant(const std::vector<int>& aSkills, bool aKeyOnly, uint64_t aNowMs);

		const Rotation*                                Rot = nullptr;
		size_t                                         Pos = 0;
		uint64_t                                       LastAdvance = 0;
		bool                                           Progressed = false;
		std::vector<uint64_t>                          LastAccept;   // per skill: last time it advanced the rotation
		std::vector<uint64_t>                          LastSeen;     // per skill: last event of any kind
		std::vector<uint64_t>                          LastCast;     // per skill: start of the most recent cast
		std::string                                    CurWeapon;    // weapon set believed to be in hand, "" = unknown
		std::unordered_map<uint32_t, std::vector<int>> IdToSkills;
		std::map<size_t, uint32_t>                     WithDone;     // position -> bitmask of ticked instants
	};
}
