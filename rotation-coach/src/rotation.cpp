#include "rotation.h"

#include <algorithm>

#include "nlohmann/json.hpp"

using json = nlohmann::json;

namespace rc
{
	static bool ParseSteps(const json& aArr, const std::unordered_map<std::string, int>& aIndex,
						   std::vector<Step>& aOut, std::string& aError)
	{
		if (aArr.is_null()) { return true; }
		if (!aArr.is_array()) { aError = "'opener' and 'loop' must be arrays"; return false; }

		for (const json& j : aArr)
		{
			Step step;
			std::string key = j.is_string() ? j.get<std::string>() : j.value("skill", std::string());
			auto it = aIndex.find(key);
			if (it == aIndex.end()) { aError = "step uses unknown skill '" + key + "'"; return false; }
			step.Skill = it->second;

			if (j.is_object())
			{
				step.Note     = j.value("note", std::string());
				step.Optional = j.value("optional", false);
				step.LineEnd  = j.value("line_end", false);
				if (j.contains("with"))
				{
					for (const json& w : j["with"])
					{
						auto wit = aIndex.find(w.get<std::string>());
						if (wit == aIndex.end()) { aError = "step uses unknown skill '" + w.get<std::string>() + "'"; return false; }
						if (step.With.size() < 32) { step.With.push_back(wit->second); }
					}
				}
			}
			aOut.push_back(std::move(step));
		}
		return true;
	}

	bool Rotation::Parse(const std::string& aJson, std::string& aError)
	{
		*this = Rotation{};
		try
		{
			json root = json::parse(aJson, nullptr, true, true);

			Name           = root.value("name", std::string("Unnamed rotation"));
			Source         = root.value("source", std::string());
			Preferred      = root.value("default", false);
			if (root.contains("tags") && root["tags"].is_array())
			{
				for (const json& t : root["tags"]) { Tags.push_back(t.get<std::string>()); }
			}
			Profession     = root.value("profession", 0u);
			Specialization = root.value("specialization", 0u);

			std::unordered_map<std::string, int> index;
			if (!root.contains("skills") || !root["skills"].is_object())
			{
				aError = "missing 'skills' object";
				return false;
			}
			for (auto it = root["skills"].begin(); it != root["skills"].end(); ++it)
			{
				const json& j = it.value();
				Skill s;
				s.Key      = it.key();
				s.Name     = j.value("name", s.Key);
				s.Slot     = j.value("slot", std::string());
				s.Set      = j.value("set", std::string());
				s.Icon     = j.value("icon", std::string());
				s.DedupeMs = j.value("dedupe_ms", 800u);
				s.Cooldown = j.value("cd", 0.0f);
				s.Announce = j.value("announce", false);

				std::string detect = j.value("detect", std::string("combat"));
				s.DetectMode = detect == "key" ? Detect::Key : detect == "both" ? Detect::Both : Detect::Combat;

				if (j.contains("ids"))
				{
					for (const json& id : j["ids"])
					{
						if (id.is_number_unsigned() || id.is_number_integer()) { s.Ids.push_back(id.get<uint32_t>()); }
						else if (id.is_string() && id.get<std::string>() == "weapon_swap") { s.Ids.push_back(ID_WEAPON_SWAP); }
						else { aError = "skill '" + s.Key + "' has an invalid id"; return false; }
					}
				}
				index[s.Key] = (int)Skills.size();
				Skills.push_back(std::move(s));
			}

			// "resets" names other skills, so it is resolved once every skill is known
			for (auto it = root["skills"].begin(); it != root["skills"].end(); ++it)
			{
				if (!it.value().contains("resets")) { continue; }
				for (const json& r : it.value()["resets"])
				{
					auto target = index.find(r.get<std::string>());
					if (target == index.end()) { aError = "skill '" + it.key() + "' resets unknown skill '" + r.get<std::string>() + "'"; return false; }
					Skills[index[it.key()]].Resets.push_back(target->second);
				}
			}

			if (!ParseSteps(root.value("opener", json()), index, Opener, aError)) { return false; }
			if (!ParseSteps(root.value("loop", json()), index, Loop, aError)) { return false; }
			if (Opener.empty() && Loop.empty()) { aError = "rotation has no steps"; return false; }

			if (root.contains("maps"))
			{
				for (const json& m : root["maps"]) { Maps.push_back(m.get<uint32_t>()); }
			}
			if (root.contains("map_types"))
			{
				for (const json& m : root["map_types"]) { MapTypes.push_back(m.get<std::string>()); }
			}
			if (root.contains("set_names") && root["set_names"].is_object())
			{
				for (auto it = root["set_names"].begin(); it != root["set_names"].end(); ++it) { SetNames[it.key()] = it.value().get<std::string>(); }
			}
			if (root.contains("weapons"))
			{
				for (const json& w : root["weapons"]) { Weapons.push_back(w.get<std::string>()); }
			}
			if (root.contains("alerts") && root["alerts"].contains("low_health"))
			{
				const json& a = root["alerts"]["low_health"];
				LowHealth.Enabled = true;
				LowHealth.Below   = a.value("below", 40.0f);
				LowHealth.Text    = a.value("text", std::string("Low health"));
				if (a.contains("skills"))
				{
					for (const json& k : a["skills"])
					{
						auto it = index.find(k.get<std::string>());
						if (it == index.end()) { aError = "alert uses unknown skill '" + k.get<std::string>() + "'"; return false; }
						LowHealth.Skills.push_back(it->second);
					}
				}
			}
		}
		catch (const std::exception& e)
		{
			aError = e.what();
			return false;
		}
		return true;
	}

	std::string Rotation::DisplayName() const
	{
		std::string out;
		for (const std::string& tag : Tags) { out += "[" + tag + "] "; }
		return out + Name;
	}

	std::string Rotation::SetName(const std::string& aSet) const
	{
		auto it = SetNames.find(aSet);
		if (it != SetNames.end()) { return it->second; }
		std::string name = aSet;
		if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') { name[0] = (char)(name[0] - 'a' + 'A'); }
		return name;
	}

	void Engine::SetRotation(const Rotation* aRotation)
	{
		Rot = aRotation;
		IdToSkills.clear();
		if (Rot)
		{
			for (size_t i = 0; i < Rot->Skills.size(); i++)
			{
				for (uint32_t id : Rot->Skills[i].Ids) { IdToSkills[id].push_back((int)i); }
			}
		}
		size_t count = Rot ? Rot->Skills.size() : 0;
		LastSeen.assign(count, 0);
		LastCast.assign(count, 0);
		LearnedCd.assign(count, 0.0f);
		Unseen.assign(count, 0);
		OwnKey.assign(count, false);
		KeySeen.assign(count, false);
		LastKey.assign(count, 0);
		EventConfirmed.assign(count, false);
		PendingPress.assign(count, 0);
		KeyMisses.assign(count, 0);
		for (size_t i = 0; i < count; i++)
		{
			const Skill& skill = Rot->Skills[i];
			if (skill.Slot.empty() || skill.DetectMode == Detect::Combat) { continue; }
			bool shared = false;
			for (size_t k = 0; k < count; k++)
			{
				shared |= k != i && Rot->Skills[k].Slot == skill.Slot && Rot->Skills[k].DetectMode != Detect::Combat;
			}
			OwnKey[i] = !shared;
		}
		St  = FightStats{};
		Mis = Mistake{};
		CurWeapon.clear();
		Reset();
	}

	void Engine::Reset()
	{
		Pos = 0;
		PrevPos = -1;
		LastAdvance = 0;
		LastStatAdvance = 0;
		Progressed = false;
		WithDone.clear();
		LastAccept.assign(Rot ? Rot->Skills.size() : 0, 0);
	}

	bool Engine::IsWeaponSet(const std::string& aSet) const
	{
		return Rot && std::find(Rot->Weapons.begin(), Rot->Weapons.end(), aSet) != Rot->Weapons.end();
	}

	bool Engine::IsSwap(int aSkill) const
	{
		const std::vector<uint32_t>& ids = Rot->Skills[aSkill].Ids;
		return std::find(ids.begin(), ids.end(), ID_WEAPON_SWAP) != ids.end();
	}

	float Engine::Remaining(int aSkill, uint64_t aNowMs) const
	{
		if (!Rot || aSkill < 0 || (size_t)aSkill >= LastCast.size()) { return 0.0f; }
		float cooldown = EffectiveCooldown(aSkill);
		if (cooldown <= 0.0f || !LastCast[aSkill]) { return 0.0f; }
		float left = cooldown - (float)(aNowMs - LastCast[aSkill]) / 1000.0f;
		return left > 0.0f ? left : 0.0f;
	}

	float Engine::EffectiveCooldown(int aSkill) const
	{
		if (!Rot || aSkill < 0 || (size_t)aSkill >= LearnedCd.size()) { return 0.0f; }
		float base = Rot->Skills[aSkill].Cooldown;
		if (base <= 0.0f) { return 0.0f; }
		return LearnedCd[aSkill] > 0.0f ? LearnedCd[aSkill] : base * CooldownScale;
	}

	// Remembers when a skill was cast, for the cooldown estimate. Repeat events of one cast (extra hits,
	// symbol ticks) arrive within the skill's dedupe window of each other and do not count as new casts.
	void Engine::NoteCast(const std::vector<int>& aSkills, uint64_t aNowMs, bool aConfirmed)
	{
		for (int skill : aSkills)
		{
			if (!LastSeen[skill] || aNowMs - LastSeen[skill] > Rot->Skills[skill].DedupeMs)
			{
				// Two casts in a row that are about one recharge apart show what the recharge really is right now
				// (alacrity, traits). Shorter gaps are resets, longer ones mean the skill sat unused.
				float base = Rot->Skills[skill].Cooldown;
				if (base > 0.0f && LastCast[skill])
				{
					float gap     = (float)(aNowMs - LastCast[skill]) / 1000.0f;
					float current = LearnedCd[skill] > 0.0f ? LearnedCd[skill] : base;
					// a cast the game confirmed may correct the estimate further down than a key press may
					if (gap >= base * (aConfirmed ? 0.5f : 0.6f) && gap <= base * 1.05f && gap <= current * 1.15f)
					{
						LearnedCd[skill] = (LearnedCd[skill] <= 0.0f || gap < current) ? gap : current * 0.7f + gap * 0.3f;
					}
				}
				LastCast[skill] = aNowMs;
				Unseen[skill]   = 0;
				for (int reset : Rot->Skills[skill].Resets) { LastCast[reset] = 0; } // that skill is ready again
			}
			LastSeen[skill] = aNowMs;
		}
	}

	void Engine::NoteWeapon(const Step& aDone)
	{
		if (IsSwap(aDone.Skill))
		{
			// the weapon now in hand is whatever the rotation uses next
			for (size_t p = Pos; p < Pos + 8; p++)
			{
				const Step* step = StepAt(p);
				if (!step) { break; }
				if (IsWeaponSet(Rot->Skills[step->Skill].Set)) { CurWeapon = Rot->Skills[step->Skill].Set; return; }
			}
		}
		else if (IsWeaponSet(Rot->Skills[aDone.Skill].Set)) { CurWeapon = Rot->Skills[aDone.Skill].Set; }
	}

	// A press of an event-confirmed skill that the game never reported did not fire.
	void Engine::ExpirePresses(uint64_t aNowMs)
	{
		for (size_t s = 0; s < PendingPress.size(); s++)
		{
			if (!PendingPress[s] || aNowMs - PendingPress[s] < 2500) { continue; }
			uint64_t pressed = PendingPress[s];
			PendingPress[s] = 0;
			if (++KeyMisses[s] >= 3)
			{
				// three in a row: the reports have stopped coming (different game mode?), trust the key again
				EventConfirmed[s] = false;
				KeyMisses[s] = 0;
				continue;
			}
			// It was pressed because it looked ready and was not: the recharge is longer than estimated.
			float base = Rot->Skills[s].Cooldown;
			if (base > 0.0f && LastCast[s] && pressed > LastCast[s])
			{
				float elapsed = (float)(pressed - LastCast[s]) / 1000.0f;
				if (elapsed < base) { LearnedCd[s] = std::min(base, std::max(EffectiveCooldown((int)s) * 1.1f, elapsed + 1.0f)); }
			}
		}
	}

	bool Engine::SettleSkips(uint64_t aNowMs)
	{
		ExpirePresses(aNowMs);
		bool moved = false;
		for (int i = 0; i < 8; i++)
		{
			const Step* step = StepAt(Pos);
			if (!step) { break; }
			float left = Remaining(step->Skill, aNowMs);
			// optional steps drop out as soon as they are recharging; required ones only when the wait would be
			// long enough to matter, and only if the player wants that
			bool skip = step->Optional ? left >= 0.75f : (SkipRecharging && left >= 1.5f);
			if (!skip) { break; }
			Pos++;
			moved = true;
		}
		return moved;
	}

	void Engine::SmartRestart(uint64_t aNowMs, bool aFromTop)
	{
		if (!Rot) { return; }
		size_t pick = 0;

		// The opener assumes everything is ready and that its first weapon is in hand.
		bool openerOk = aFromTop || (!Rot->Opener.empty() &&
						(CurWeapon.empty() || !IsWeaponSet(Rot->Skills[Rot->Opener[0].Skill].Set) || Rot->Skills[Rot->Opener[0].Skill].Set == CurWeapon));
		for (size_t i = 0; !aFromTop && openerOk && i < Rot->Opener.size(); i++)
		{
			if (Remaining(Rot->Opener[i].Skill, aNowMs) > 2.0f) { openerOk = false; }
		}

		if (!openerOk && !Rot->Loop.empty())
		{
			// Otherwise start the loop at the block for the weapon in hand: its first step, or a step right after a swap.
			size_t entry = 0;
			for (size_t i = 0; i < Rot->Loop.size(); i++)
			{
				bool blockStart = i == 0 || IsSwap(Rot->Loop[i - 1].Skill);
				if (blockStart && Rot->Skills[Rot->Loop[i].Skill].Set == CurWeapon) { entry = i; break; }
			}
			pick = Rot->Opener.size() + entry;
		}

		Pos = pick;
		PrevPos = -1;
		LastAdvance = aNowMs;
		LastStatAdvance = 0;
		Progressed = false;
		WithDone.clear();
		SettleSkips(aNowMs);
	}

	const Step* Engine::StepAt(size_t aPosition) const
	{
		if (!Rot) { return nullptr; }
		if (aPosition < Rot->Opener.size()) { return &Rot->Opener[aPosition]; }
		if (Rot->Loop.empty()) { return nullptr; }
		return &Rot->Loop[(aPosition - Rot->Opener.size()) % Rot->Loop.size()];
	}

	bool Engine::IsWithDone(size_t aPosition, size_t aWithIndex) const
	{
		auto it = WithDone.find(aPosition);
		return it != WithDone.end() && (it->second & (1u << aWithIndex));
	}

	FightStats Engine::TakeStats()
	{
		FightStats out = St;
		St = FightStats{};
		LastStatAdvance = 0;
		return out;
	}

	std::vector<int> Engine::NeverDetected() const
	{
		std::vector<int> out;
		for (size_t i = 0; i < Unseen.size(); i++)
		{
			if (Unseen[i] >= 3 && !LastSeen[i]) { out.push_back((int)i); }
		}
		return out;
	}

	int Engine::ExpectedSkillForSlot(const std::string& aSlot) const
	{
		if (!Rot || aSlot.empty()) { return -1; }
		// the current step (looking past optional ones), then instants around it
		for (size_t p = Pos; p <= Pos + 3; p++)
		{
			const Step* step = StepAt(p);
			if (!step) { break; }
			if (Rot->Skills[step->Skill].Slot == aSlot) { return step->Skill; }
			if (!step->Optional) { break; }
		}
		size_t around[3] = { Pos, Pos > 0 ? Pos - 1 : Pos, Pos + 1 };
		for (size_t p : around)
		{
			const Step* step = StepAt(p);
			if (!step) { continue; }
			for (int skill : step->With)
			{
				if (Rot->Skills[skill].Slot == aSlot) { return skill; }
			}
		}
		return -1;
	}

	// Bookkeeping for the fight report: the player went from aOldPos to having done the step at aMatchedPos.
	void Engine::RecordAdvance(size_t aOldPos, size_t aMatchedPos, uint64_t aNowMs)
	{
		if (!St.Start) { St.Start = aNowMs; }
		St.End = aNowMs;

		bool clean = true;
		for (size_t p = aOldPos; p < aMatchedPos; p++)
		{
			const Step* step = StepAt(p);
			if (!step || step->Optional) { continue; }
			clean = false;
			St.SkippedRequired++;
			St.SkippedBySkill[step->Skill]++;
			Unseen[step->Skill]++;
			Mis = Mistake{ aNowMs, step->Skill };
		}

		St.Steps++;
		if (clean) { St.InOrder++; St.Streak++; if (St.Streak > St.BestStreak) { St.BestStreak = St.Streak; } }
		else       { St.Streak = 0; }

		const Step* matched = StepAt(aMatchedPos);
		if (matched && LastStatAdvance && aNowMs - LastStatAdvance > St.LongestGapMs)
		{
			St.LongestGapMs    = aNowMs - LastStatAdvance;
			St.LongestGapSkill = matched->Skill;
		}
		LastStatAdvance = aNowMs;
	}

	void Engine::AdvanceTo(size_t aNewPos, uint64_t aNowMs, bool aCount)
	{
		// Steps that now drop out of view: were their instants pressed?
		if (aCount)
		{
			for (size_t p = Pos > 0 ? Pos - 1 : 0; p + 1 < aNewPos; p++)
			{
				const Step* step = StepAt(p);
				if (!step) { break; }
				for (size_t w = 0; w < step->With.size(); w++)
				{
					int skill = step->With[w];
					if (IsWithDone(p, w)) { St.InstantsDone++; }
					else if (Remaining(skill, aNowMs) <= 1.0f) // recharging ones could not have been pressed
					{
						St.InstantsMissed++;
						St.MissedInstants[skill]++;
						Unseen[skill]++;
					}
				}
			}
		}
		Pos = aNewPos;
		PrevPos = (long long)aNewPos - 1;
		LastAdvance = aNowMs;
		Progressed = true;
		// only the previous, current and next step's instants are ever shown
		for (auto it = WithDone.begin(); it != WithDone.end();)
		{
			if (it->first + 1 < Pos) { it = WithDone.erase(it); } else { ++it; }
		}
	}

	static bool Contains(const std::vector<int>& aVec, int aValue)
	{
		return std::find(aVec.begin(), aVec.end(), aValue) != aVec.end();
	}

	Match Engine::TickInstant(const std::vector<int>& aSkills, bool aKeyOnly, uint64_t aNowMs)
	{
		// current step first, then the one the player really did last, then the upcoming one (pressed early).
		// "Did last" is not always Pos - 1: steps that were skipped because they are recharging sit in between.
		size_t candidates[3] = { Pos, PrevPos >= 0 ? (size_t)PrevPos : (size_t)-1, Pos + 1 };
		for (size_t p : candidates)
		{
			if (p == (size_t)-1) { continue; }
			const Step* step = StepAt(p);
			if (!step) { continue; }
			for (size_t w = 0; w < step->With.size(); w++)
			{
				int skill = step->With[w];
				if (!Contains(aSkills, skill) || IsWithDone(p, w)) { continue; }
				if (aKeyOnly && Rot->Skills[skill].DetectMode == Detect::Combat) { continue; }
				if (!aKeyOnly && Rot->Skills[skill].DetectMode == Detect::Key) { continue; }
				if (LastAccept[skill] && aNowMs - LastAccept[skill] < Rot->Skills[skill].DedupeMs) { return Match::Duplicate; }
				WithDone[p] |= (1u << w);
				LastAccept[skill] = aNowMs;
				if (aKeyOnly && !EventConfirmed[skill]) { NoteCast({ skill }, aNowMs); }
				return Match::Instant;
			}
		}
		return Match::None;
	}

	Match Engine::OnCombat(uint32_t aSkillId, uint64_t aNowMs)
	{
		if (!Rot) { return Match::None; }
		auto it = IdToSkills.find(aSkillId);
		if (it == IdToSkills.end()) { return Match::None; }
		// For a skill with a key of its own, an event only means "cast" if that key was just pressed. Without the
		// press it is a passive effect or a lingering tick that happens to carry the skill's name.
		std::vector<int> skills;
		for (int skill : it->second)
		{
			bool needsKey = aSkillId != ID_WEAPON_SWAP && OwnKey[skill] && KeySeen[skill];
			if (needsKey && aNowMs - LastKey[skill] > 2500) { continue; }
			if (needsKey)
			{
				EventConfirmed[skill] = true;
				KeyMisses[skill]      = 0;
				PendingPress[skill]   = 0;
			}
			skills.push_back(skill);
		}
		if (skills.empty()) { return Match::None; }

		// An unexpected weapon swap still changes which weapon is in hand.
		if (aSkillId == ID_WEAPON_SWAP && Rot->Weapons.size() == 2 && !CurWeapon.empty())
		{
			bool justCounted = false;
			for (int skill : skills) { justCounted |= LastAccept[skill] && aNowMs - LastAccept[skill] < Rot->Skills[skill].DedupeMs; }
			if (!justCounted) { CurWeapon = CurWeapon == Rot->Weapons[0] ? Rot->Weapons[1] : Rot->Weapons[0]; }
		}
		NoteCast(skills, aNowMs, true);

		for (int offset = 0; offset <= Lookahead; offset++)
		{
			const Step* step = StepAt(Pos + offset);
			if (!step) { break; }
			if (!Contains(skills, step->Skill)) { continue; }
			const Skill& skill = Rot->Skills[step->Skill];
			if (skill.DetectMode == Detect::Key) { continue; }
			if (LastAccept[step->Skill] && aNowMs - LastAccept[step->Skill] < skill.DedupeMs) { return Match::Duplicate; }

			LastAccept[step->Skill] = aNowMs;
			Step done = *step;
			RecordAdvance(Pos, Pos + offset, aNowMs);
			AdvanceTo(Pos + offset + 1, aNowMs);
			NoteWeapon(done);
			SettleSkips(aNowMs);
			return Match::Advanced;
		}

		return TickInstant(skills, false, aNowMs);
	}

	Match Engine::OnKey(const std::string& aSlot, uint64_t aNowMs)
	{
		if (!Rot || aSlot.empty()) { return Match::None; }

		// A skill with a key of its own (virtues, utilities, the elite) starts recharging when that key is pressed,
		// whether or not the rotation is asking for it right now. Pressing it while it recharges does nothing in
		// game, so that must not restart the estimate.
		{
			int only = -1, count = 0;
			for (size_t i = 0; i < Rot->Skills.size(); i++)
			{
				if (Rot->Skills[i].Slot == aSlot && Rot->Skills[i].DetectMode != Detect::Combat) { only = (int)i; count++; }
			}
			if (count == 1)
			{
				KeySeen[only] = true;
				LastKey[only] = aNowMs;
				bool looksReady = Remaining(only, aNowMs) <= 0.5f;
				if (EventConfirmed[only]) { if (looksReady && !PendingPress[only]) { PendingPress[only] = aNowMs; } } // the game's report will count it
				else if (looksReady)      { NoteCast({ only }, aNowMs); }
			}
		}

		// Enter/Exit Forge and weapon swap produce no game event at all, so their key is the only sign of them.
		// Like a cast, a key press may therefore match a step a little ahead when the player skips something.
		for (size_t p = Pos; p <= Pos + (size_t)Lookahead; p++)
		{
			const Step* step = StepAt(p);
			if (!step) { break; }
			const Skill& skill = Rot->Skills[step->Skill];
			if (skill.Slot == aSlot && skill.DetectMode != Detect::Combat)
			{
				if (LastAccept[step->Skill] && aNowMs - LastAccept[step->Skill] < skill.DedupeMs) { return Match::Duplicate; }
				LastAccept[step->Skill] = aNowMs;
				if (!EventConfirmed[step->Skill]) { NoteCast({ step->Skill }, aNowMs); }
				Step done = *step;
				RecordAdvance(Pos, p, aNowMs);
				AdvanceTo(p + 1, aNowMs);
				NoteWeapon(done);
				SettleSkips(aNowMs);
				return Match::Advanced;
			}
		}

		std::vector<int> skills;
		for (size_t i = 0; i < Rot->Skills.size(); i++)
		{
			if (Rot->Skills[i].Slot == aSlot) { skills.push_back((int)i); }
		}
		return TickInstant(skills, true, aNowMs);
	}

	void Engine::Skip(uint64_t aNowMs)
	{
		if (StepAt(Pos)) { AdvanceTo(Pos + 1, aNowMs, false); } // manual: not part of the fight report
	}

	void Engine::Back(uint64_t aNowMs)
	{
		if (Pos > 0) { Pos--; PrevPos = Pos > 0 ? (long long)Pos - 1 : -1; LastAdvance = aNowMs; }
	}
}
