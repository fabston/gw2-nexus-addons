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
		bool                  Announce   = false; // cue the player when it comes off cooldown
		std::vector<int>      Resets;             // skills whose recharge this one finishes (e.g. Banish -> Mighty Blow)
		// Used by dynamic mode:
		float                 Cast       = 0.75f; // rough time the cast takes, to predict what comes after it
		std::string           To;                 // stance it leads to: a state name, "weapon" (back to the weapon) or "other" (weapon swap)
		int                   CdFrom     = -1;    // recharge counts from this other skill's cast (Enter Forge <- Exit Forge)
		bool                  CdFixed    = false; // recharge is not shortened by alacrity (weapon swap)
		float                 DynCooldown = 0.0f; // recharge used only by dynamic mode, where every skill needs one
		std::string           Group;              // which kit weapon it belongs to (Radiant Forge: hammer, staff, sword, shield)
		float                 CdShort    = 0.0f;  // shorter recharge when the last kit visit used at most ShortMaxGroups weapons
		int                   ShortMaxGroups = 1;
		bool                  ResetOnKill = false; // ready again when the target dies (Renewed Justice)
		// Ammunition skills (Piercing Stance, Helio Rush): several charges that come back one at a time.
		int                   Charges    = 1;
		float                 ChargeCd   = 0.0f;  // seconds for one charge to come back
		float                 UseGap     = 0.0f;  // shortest time between two uses while charges remain
	};

	struct Step
	{
		int              Skill = -1;
		std::vector<int> With;        // instants pressed during this step
		std::string      Note;
		bool             Optional = false;
		bool             LineEnd  = false; // last step of a line in the guide; only affects the full-rotation view
		size_t           WeaveFrom = (size_t)-1; // dynamic mode: instants from this index on ride along and are not graded
		std::string      To;               // dynamic mode: stance this step leads to, if not the skill's usual one
	};

	// Something the overlay should flash when a condition is met (e.g. low health), with skills to suggest.
	struct Alert
	{
		bool             Enabled = false;
		float            Below   = 0.0f; // threshold in percent, where it applies
		std::string      Text;
		std::vector<int> Skills;
	};

	// Dynamic mode: per stance (weapon set, forge, ...) the skills in order of priority. The addon shows the first
	// one that is ready instead of following a fixed list.
	struct DynEntry
	{
		int              Skill = -1;
		std::vector<int> With;               // instants pressed during it
		int              NeedsRecent = -1;   // only right after this other skill (combos, second half of a flip skill)
		bool             Once        = false; // once per visit to the stance (skills with no known recharge)
		std::vector<int> NeedsReady;          // only worth doing while these skills are ready (Enter Forge <- Dazzling Hammer)
		float            MinStanceSec = 0.0f; // only after this long in the stance (do not swap straight back)
		bool             Chain       = false; // second half of a flip skill: comes before everything else while it is pending
		bool             InStance    = false; // the 'after' skill must have been used during this visit to the stance
		std::string      To;                  // stance this entry leads to, overriding the skill's own (short / long Forge visit)
		std::vector<int> WithFirst;           // press the first of these that is ready with it (a detonator before the Forge)
		float            RecentSec   = 6.0f;
		std::string      Note;
	};

	struct DynState
	{
		std::vector<DynEntry> Priority;
		int                   Filler   = -1;    // what to do while everything recharges (auto attack)
		bool                  PerVisit = false; // each entry once per visit (Radiant Forge)
		bool                  Ordered  = false; // a fixed sequence for the visit, done in order; entries that are recharging are skipped
	};

	struct Rotation
	{
		std::string        Name;
		std::string        Source;
		std::string        GuideModified;    // the guide page's own "last modified" stamp when this rotation was made from it
		std::string        File;
		std::vector<std::string> Tags;    // labels such as Fractals, shown in front of the name
		bool               Preferred = false; // wins when several rotations fit the same elite spec equally

		// Name with its tags in front, e.g. "[Fractals] Power Luminary DPS".
		std::string DisplayName() const;
		uint32_t           Profession     = 0;
		uint32_t           Specialization = 0;
		std::vector<Skill> Skills;
		std::vector<Step>  Opener;
		std::vector<Step>  Loop;
		std::vector<std::string> Weapons; // 'set' names that are weapon sets, e.g. gs / hammer
		std::map<std::string, std::string> SetNames; // display names, e.g. gs -> Greatsword

		// Name to show for a set: from 'set_names', else the set key with a capital letter.
		std::string SetName(const std::string& aSet) const;
		Alert              LowHealth;
		Alert              Breakbar;  // crowd-control skills to suggest while a defiance bar is being hit
		std::map<std::string, DynState> Dyn; // stance name (= skill 'set') -> priorities; empty = no dynamic mode
		std::string        DynStart;         // stance a fight starts in
		std::vector<int>   DynWeave;         // instants to press whenever they are ready, whatever else is happening
		uint32_t           DynKitBuff = 0;   // buff the game puts on the player while in the kit (Radiant Shroud in the Forge)
		std::string        DynStartWeapon;   // weapon in hand at the start, when the starting stance is a kit
		std::map<std::string, std::string> DynSetStance; // skill 'set' -> stance to assume when such a skill is cast out of nowhere
		std::string        DynHoldStance;    // weave is held back from leaving a kit onto this weapon ...
		int                DynHoldUntil = -1; // ... until this skill has been cast
		bool HasDynamic() const { return !Dyn.empty(); }
		std::vector<uint32_t>    Maps;     // prefer this rotation on these map IDs
		std::vector<std::string> MapTypes; // ... or these kinds of map: instance, open, wvw, pvp

		// Parses rotation JSON. Returns false and fills aError on failure.
		bool Parse(const std::string& aJson, std::string& aError);
	};

	// What happened during one fight (entering combat to leaving it), for the report shown afterwards.
	struct FightStats
	{
		uint64_t           Start = 0, End = 0;
		int                Steps = 0;            // rotation steps completed
		int                InOrder = 0;          // ... without skipping a required step to get there
		int                SkippedRequired = 0;
		std::map<int, int> SkippedBySkill;       // skill -> times a required step with it was skipped
		int                InstantsDone = 0, InstantsMissed = 0;
		std::map<int, int> MissedInstants;       // skill -> times it was available but not pressed
		uint64_t           LongestGapMs = 0;     // longest wait between two steps
		int                LongestGapSkill = -1; // ... and the skill that was waited on
		int                Streak = 0, BestStreak = 0;
		std::map<int, int> Cancelled;            // skill -> times its key was pressed and a swap / kit key cut it off before it fired
	};

	struct Mistake
	{
		uint64_t Time  = 0;
		int      Skill = -1; // the required step that was skipped
	};

	// Where the player stands in dynamic mode. The planner copies it to look ahead.
	struct DynCtx
	{
		std::string              State;        // stance the player is in
		std::string              Weapon;       // weapon stance to return to from a kit
		std::vector<bool>        Used;         // per skill: used during this visit to the stance
		std::vector<bool>        Declined;     // per skill: passed over twice this visit, so no longer suggested
		std::vector<std::string> Groups;       // kit weapons used during this visit
		int                      Visit = 99;   // how many the last finished kit visit used
		uint64_t                 Since = 0;    // when the current stance was entered
		size_t                   Order = 0;    // next entry of an ordered stance
		uint64_t                 Hold  = 0;    // when a weave hold started (0 = none)
		uint64_t                 Moved = 0;    // when the player last swapped or entered / left a kit on purpose
		std::string              Stray;        // set of a skill that did not belong to this stance, seen once
		uint64_t                 StrayAt = 0;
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
		// aFromTop: the fight is over, so go back to the very first step whatever weapon is in hand.
		void SmartRestart(uint64_t aNowMs, bool aFromTop = false);
		// The target died: skills that reset on a kill are ready again.
		void OnKill(uint64_t aNowMs);
		Match OnKitBuff(bool aOn, uint64_t aHappenedMs, uint64_t aNowMs); // the kit's buff went up or came off
		// The weapon swap key was pressed out of combat, where swapping has no recharge and no rotation step.
		void OnSwapOutOfCombat(uint64_t aNowMs);
		// Moves past optional steps whose skill is still recharging. Returns true if the position changed.
		bool SettleSkips(uint64_t aNowMs);

		// Estimated seconds until this skill is ready again (0 = ready, or not tracked).
		float Remaining(int aSkill, uint64_t aNowMs) const;
		const std::string& CurrentWeapon() const { return CurWeapon; }
		// Recharge used for the estimate: learned from the player's own casts once seen, else base x CooldownScale.
		float EffectiveCooldown(int aSkill) const;
		// The learned recharge alone (0 = nothing learned yet), so it can be saved and restored between sessions.
		float LearnedCooldown(int aSkill) const { return (aSkill >= 0 && (size_t)aSkill < LearnedCd.size()) ? LearnedCd[aSkill] : 0.0f; }
		void  SetLearnedCooldown(int aSkill, float aSeconds) { if (aSkill >= 0 && (size_t)aSkill < LearnedCd.size()) { LearnedCd[aSkill] = aSeconds; } }
		// True once the game has been seen to report this skill right after its key was pressed; from then on a
		// press alone no longer counts as a cast.
		bool  IsEventConfirmed(int aSkill) const { return aSkill >= 0 && (size_t)aSkill < EventConfirmed.size() && EventConfirmed[aSkill]; }

		const FightStats& Stats() const { return St; }
		FightStats        TakeStats();                 // returns the stats and starts a fresh fight
		const Mistake&    LastMistake() const { return Mis; }
		// Skills the rotation has asked for several times and that were never detected at all.
		std::vector<int>  NeverDetected() const;

		bool IsKnownId(uint32_t aSkillId) const { return IdToSkills.count(aSkillId) != 0; }
		// Skills an event ID stands for, or nullptr.
		const std::vector<int>* SkillsForId(uint32_t aSkillId) const
		{
			auto it = IdToSkills.find(aSkillId);
			return it == IdToSkills.end() ? nullptr : &it->second;
		}
		// Makes another event ID count as this skill (learned while playing).
		void AddId(int aSkill, uint32_t aSkillId) { IdToSkills[aSkillId].push_back(aSkill); }
		// The skill the rotation currently wants on this key slot (-1 if none), for learning new skill IDs.
		int  ExpectedSkillForSlot(const std::string& aSlot) const;

		// A combat event with this skill ID was seen for the player.
		// aHitOnly: the event is a hit landing, and cast starts are reported separately (RealTime API). A hit of a
		// skill whose cast start was seen moments ago then only confirms that cast.
		Match OnCombat(uint32_t aSkillId, uint64_t aNowMs, bool aHitOnly = false);
		// The cast that was just counted did not happen (out of range, obstructed): take it back.
		bool CancelCast(uint32_t aSkillId, uint64_t aNowMs);
		// The player pressed the key bound to this slot (e.g. "w2", "f4", "swap").
		Match OnKey(const std::string& aSlot, uint64_t aNowMs);
		void  NoteOwnKey(const std::string& aSlot, uint64_t aNowMs); // only the recharge bookkeeping of a key press, no rotation step (out of combat)

		void Skip(uint64_t aNowMs);
		void Back(uint64_t aNowMs);

		// Step at aPosition (absolute, opener first then the loop repeating). nullptr past the end.
		const Step* StepAt(size_t aPosition) const;
		std::vector<size_t> Preview(int aCount, uint64_t aNowMs) const;
		float CastTime(int aSkill) const;
		float LearnedCastOf(int aSkill) const { return (aSkill >= 0 && (size_t)aSkill < LearnedCast.size()) ? LearnedCast[aSkill] : 0.0f; }
		void  SetLearnedCast(int aSkill, float aSeconds) { if (aSkill >= 0 && (size_t)aSkill < LearnedCast.size()) { LearnedCast[aSkill] = aSeconds; } }
		int   PendingLead(uint64_t aNowMs) const; // a weapon skill whose key was counted and whose hit has not landed yet, or -1 // seconds until the next skill usually follows this one: the player's own pace once seen, else the listed cast time // positions of the next steps that will really come up
		size_t Position() const { return Pos; }
		// Position of the step the player actually did last, or -1 right after a restart.
		long long PreviousPosition() const { return PrevPos; }
		bool   Finished() const { return StepAt(Pos) == nullptr; }
		bool   Started() const { return Progressed; } // any step done since the last restart
		bool   IsWithDone(size_t aPosition, size_t aWithIndex) const;
		uint64_t LastAdvanceMs() const { return LastAdvance; }

		int   Lookahead     = 4;    // how many steps ahead a cast may match (resync after skipped steps)
		float CooldownScale = 0.8f; // recharge factor right now: 0.8 with alacrity, 1.0 without
		float CastScale     = 1.0f; // cast time factor right now: about 0.67 with quickness
		bool  PrefightOpener = false; // start in the rotation's pre-fight stance (enter the Forge before the pull)
		bool  SkipRecharging = true; // also move past required steps whose skill is estimated to be recharging
		bool  DynamicWanted  = false; // use the rotation's priorities when it has them (the addon turns this on)
		uint32_t EventAgeMs  = 0;     // set around OnCombat: how long ago the event really happened (its own timestamp), so the recharge starts then
		bool  KeyLead        = false; // dynamic mode: pressing the key of the skill being asked for moves the queue on at once; the hit confirms it
		int   KeepAhead      = 0;     // dynamic mode: how many predicted steps (the current one included) stay as shown while they can still be done

		// Dynamic mode is on: the steps come from the priorities and what is ready, not from the fixed list.
		bool IsDynamic() const { return DynamicWanted && Rot && Rot->HasDynamic(); }
		const std::string& DynamicState() const { return D.State; }

	private:
		void  AdvanceTo(size_t aNewPos, uint64_t aNowMs, bool aCount = true);
		void  RecordAdvance(size_t aOldPos, size_t aMatchedPos, uint64_t aNowMs);
		// Returns the skills for which this was a new cast (not a later hit or tick of one already counted).
		std::vector<int> NoteCast(const std::vector<int>& aSkills, uint64_t aNowMs, bool aConfirmed = false);
		float RemainingAt(int aSkill, uint64_t aTimeMs, const std::vector<uint64_t>& aLastCast, int aVisitGroups = -1,
						  const std::vector<std::vector<uint64_t>>* aHistory = nullptr) const;
		float BaseCooldown(int aSkill) const; // the file's recharge, or the dynamic-only one while dynamic mode is on
		void  Replan(uint64_t aNowMs, size_t aKeepFrom = (size_t)-1);
		void  DynTransition(int aSkill, const std::string& aTo, DynCtx& aCtx, uint64_t aTimeMs) const;
		void  DynStartOver(uint64_t aNowMs);
		void  NotePassedOver(int aSkill);
		void  AfterAdvance(const Step& aDone, uint64_t aNowMs);
		void  ExpirePresses(uint64_t aNowMs);
		void  NoteWeapon(const Step& aDone);
		bool  IsWeaponSet(const std::string& aSet) const;
		bool  IsSwap(int aSkill) const;
		Match TickInstant(const std::vector<int>& aSkills, bool aKeyOnly, uint64_t aNowMs);

		const Rotation*                                Rot = nullptr;
		size_t                                         Pos = 0;
		uint64_t                                       LastAdvance = 0;
		bool                                           Progressed = false;
		long long                                      PrevPos = -1;
		std::vector<uint64_t>                          LastAccept;   // per skill: last time it advanced the rotation
		std::vector<uint64_t>                          LastSeen;     // per skill: last event of any kind
		std::vector<uint64_t>                          LastCast;     // per skill: start of the most recent cast
		std::vector<uint64_t>                          PrevCast;     // per skill: the cast before that, to undo one
		std::vector<std::vector<uint64_t>>             CastTimes;    // per ammunition skill: its recent casts, oldest first
		std::string                                    CurWeapon;    // weapon set believed to be in hand, "" = unknown
		std::vector<float>                             LearnedCd;    // per skill: recharge seen between the player's casts
		// Skills with a key of their own (virtues, utilities, elite): telling real casts from presses that did nothing
		// and from passive effects that carry the skill's name.
		std::vector<bool>                              OwnKey;         // has a key no other key-detected skill shares
		std::vector<bool>                              KeySeen;        // its key has been pressed this session
		std::vector<uint64_t>                          LastKey;        // when
		std::vector<bool>                              EventConfirmed; // the game reports it after a press
		std::vector<uint64_t>                          PendingPress;   // a press still waiting for that report
		std::vector<uint64_t>                          LeadAt;         // KeyLead: when a weapon skill's key moved the queue on, until its hit confirms it
		void FailLead(size_t aSkill, uint64_t aNowMs, bool aRestoreStance);
		std::vector<float>                             LearnedCast;    // per skill: how long this player takes from it to the next step
		size_t                                         LeadPos = 0;    // fixed order: where the rotation stood before the latest counted press
		long long                                      LeadPrevPos = -1;
		bool IsFiller(int aSkill) const;                               // an auto attack: never counted ahead, never jumps the queue
		int                                            PaceSkill = -1; // the last step done, and when, to measure that
		uint64_t                                       PaceAt = 0;
		std::vector<uint64_t>                          LeadPrev;       // ... and when it was last cast before that
		DynCtx                                         LeadCtx;        // ... and the stance state before the latest such press
		std::string                                    LeadSlot;       // the latest such press, to ignore a key held down or mashed
		uint64_t                                       LeadSlotAt = 0;
		std::vector<int>                               KeyMisses;      // presses in a row that got no report
		std::vector<int>                               Unseen;       // per skill: times asked for and not done since last cast
		std::vector<int>                               PassedOver;   // per skill: times it was the suggestion and something else was cast
		FightStats                                     St;
		// dynamic mode
		DynCtx                                         D;
		std::vector<Step>                              Plan;         // predicted steps, Plan[0] = now
		Step                                           PrevStep;     // the step done last
		uint64_t                                       PlanAt = 0;
		Mistake                                        Mis;
		uint64_t                                       LastStatAdvance = 0;
		std::unordered_map<uint32_t, std::vector<int>> IdToSkills;
		std::map<size_t, std::vector<int>>             WithDone;     // position -> instants (skills) ticked off there
	};
}
