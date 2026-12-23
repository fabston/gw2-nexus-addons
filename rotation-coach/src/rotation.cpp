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
			GuideModified  = root.value("guide_modified", std::string());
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
				s.Cast     = j.value("cast", 0.75f);
				s.To       = j.value("to", std::string());
				s.CdFixed  = j.value("cd_fixed", false);
				s.DynCooldown = j.value("dyn_cd", 0.0f);
				s.Group    = j.value("group", std::string());
				s.CdShort  = j.value("cd_short", 0.0f);
				s.ShortMaxGroups = j.value("cd_short_max_weapons", 1);
				s.ResetOnKill = j.value("reset_on_kill", false);
				s.Charges  = std::max(1, j.value("charges", 1));
				s.ChargeCd = j.value("charge_cd", 0.0f);
				s.UseGap   = j.value("use_gap", 0.0f);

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

			for (auto it = root["skills"].begin(); it != root["skills"].end(); ++it)
			{
				if (!it.value().contains("cd_from")) { continue; }
				auto target = index.find(it.value()["cd_from"].get<std::string>());
				if (target == index.end()) { aError = "skill '" + it.key() + "' has an unknown cd_from"; return false; }
				Skills[index[it.key()]].CdFrom = target->second;
			}

			if (root.contains("dynamic") && root["dynamic"].contains("states"))
			{
				const json& dyn = root["dynamic"];
				DynStart = dyn.value("start", std::string());
				auto find = [&](const std::string& aKey, int& aOut)
				{
					auto f = index.find(aKey);
					if (f == index.end()) { aError = "dynamic mode uses unknown skill '" + aKey + "'"; return false; }
					aOut = f->second;
					return true;
				};
				for (auto st = dyn["states"].begin(); st != dyn["states"].end(); ++st)
				{
					DynState state;
					state.PerVisit = st.value().value("per_visit", false);
					state.Ordered  = st.value().value("ordered", false);
					if (st.value().contains("filler") && !find(st.value()["filler"].get<std::string>(), state.Filler)) { return false; }
					for (const json& e : st.value()["priority"])
					{
						DynEntry entry;
						if (!find(e.is_string() ? e.get<std::string>() : e.value("skill", std::string()), entry.Skill)) { return false; }
						if (e.is_object())
						{
							entry.Note      = e.value("note", std::string());
							entry.RecentSec = e.value("within", 6.0f);
							entry.Once      = e.value("once", false);
							entry.MinStanceSec = e.value("min_stance_s", 0.0f);
							entry.Chain     = e.value("chain", false);
							entry.InStance  = e.value("in_stance", false);
							entry.To        = e.value("to", std::string());
							if (e.contains("with_first"))
							{
								for (const json& w : e["with_first"])
								{
									int first = -1;
									if (!find(w.get<std::string>(), first)) { return false; }
									entry.WithFirst.push_back(first);
								}
							}
							if (e.contains("after") && !find(e["after"].get<std::string>(), entry.NeedsRecent)) { return false; }
							if (e.contains("needs_ready"))
							{
								for (const json& r : e["needs_ready"])
								{
									int ready = -1;
									if (!find(r.get<std::string>(), ready)) { return false; }
									entry.NeedsReady.push_back(ready);
								}
							}
							if (e.contains("with"))
							{
								for (const json& w : e["with"])
								{
									int with = -1;
									if (!find(w.get<std::string>(), with)) { return false; }
									entry.With.push_back(with);
								}
							}
						}
						state.Priority.push_back(std::move(entry));
					}
					Dyn[st.key()] = std::move(state);
				}
				if (!Dyn.count(DynStart)) { aError = "dynamic mode: 'start' must name one of the states"; return false; }
				for (const auto& st : Dyn)
				{
					for (const DynEntry& entry : st.second.Priority)
					{
						if (!entry.To.empty() && entry.To != "weapon" && entry.To != "other" && !Dyn.count(entry.To)) { aError = "dynamic mode: unknown stance '" + entry.To + "'"; return false; }
					}
				}
				DynStartWeapon = dyn.value("start_weapon", std::string());
				DynKitBuff     = dyn.value("kit_buff", 0u);
				if (dyn.contains("set_stance") && dyn["set_stance"].is_object())
				{
					for (auto m = dyn["set_stance"].begin(); m != dyn["set_stance"].end(); ++m)
					{
						if (!Dyn.count(m.value().get<std::string>())) { aError = "dynamic mode: set_stance names an unknown stance"; return false; }
						DynSetStance[m.key()] = m.value().get<std::string>();
					}
				}
				if (dyn.contains("weave_hold") && dyn["weave_hold"].is_object())
				{
					DynHoldStance = dyn["weave_hold"].value("after_kit_onto", std::string());
					if (!find(dyn["weave_hold"].value("until", std::string()), DynHoldUntil)) { return false; }
				}
				if (dyn.contains("weave"))
				{
					for (const json& w : dyn["weave"])
					{
						int weave = -1;
						if (!find(w.get<std::string>(), weave)) { return false; }
						DynWeave.push_back(weave);
					}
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
			if (root.contains("alerts") && root["alerts"].contains("breakbar"))
			{
				const json& a = root["alerts"]["breakbar"];
				Breakbar.Enabled = true;
				Breakbar.Text    = a.value("text", std::string("BREAK BAR"));
				for (const json& k : a.value("skills", json::array()))
				{
					auto it = index.find(k.get<std::string>());
					if (it == index.end()) { aError = "alert uses unknown skill '" + k.get<std::string>() + "'"; return false; }
					Breakbar.Skills.push_back(it->second);
				}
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
		PrevCast.assign(count, 0);
		CastTimes.assign(count, std::vector<uint64_t>());
		LearnedCd.assign(count, 0.0f);
		Unseen.assign(count, 0);
		OwnKey.assign(count, false);
		KeySeen.assign(count, false);
		LastKey.assign(count, 0);
		EventConfirmed.assign(count, false);
		PendingPress.assign(count, 0);
		LeadAt.assign(count, 0);
		LearnedCast.assign(count, 0.0f);
		PaceSkill = -1;
		LeadPrev.assign(count, 0);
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
		D.Used.assign(count, false);
		D.Declined.assign(count, false);
		PassedOver.assign(count, 0);
		Plan.clear();
		PrevStep = Step{};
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
		if (Rot && Rot->HasDynamic())
		{
			DynStartOver(PlanAt);
			Replan(PlanAt);
		}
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
		return RemainingAt(aSkill, aNowMs, LastCast, D.Visit);
	}

	// Estimated seconds until the skill is ready at aTimeMs, given when each skill was (or will have been) cast.
	float Engine::RemainingAt(int aSkill, uint64_t aTimeMs, const std::vector<uint64_t>& aLastCast, int aVisitGroups,
							  const std::vector<std::vector<uint64_t>>* aHistory) const
	{
		const Skill& skill = Rot->Skills[aSkill];
		if (skill.Charges > 1 && skill.ChargeCd > 0.0f)
		{
			// Ammunition: replay the recent casts. Charges come back one at a time, and the timer only runs while
			// at least one is missing.
			const std::vector<uint64_t>& casts = (aHistory ? *aHistory : CastTimes)[aSkill];
			uint64_t regen   = (uint64_t)(skill.ChargeCd * CooldownScale * 1000.0f);
			int      charges = skill.Charges;
			uint64_t since   = 0, lastUse = 0;
			auto refill = [&](uint64_t aUntil)
			{
				while (charges < skill.Charges && aUntil >= since + regen) { charges++; since += regen; }
			};
			for (uint64_t cast : casts)
			{
				if (cast > aTimeMs) { break; }
				refill(cast);
				if (charges == skill.Charges) { since = cast; }
				if (charges > 0) { charges--; } else { since = cast; } // used with none left: the estimate was behind
				lastUse = cast;
			}
			refill(aTimeMs);
			if (charges > 0)
			{
				float sinceUse = lastUse ? (float)(aTimeMs - lastUse) / 1000.0f : 1e9f;
				return skill.UseGap > sinceUse ? skill.UseGap - sinceUse : 0.0f;
			}
			return (float)(since + regen - aTimeMs) / 1000.0f;
		}
		float    base     = BaseCooldown(aSkill);
		if (base <= 0.0f) { return 0.0f; }
		float    cooldown = skill.CdFixed ? base : EffectiveCooldown(aSkill);
		// Enter Radiant Forge: half the recharge after a visit that used at most one radiant weapon
		if (aVisitGroups < 0) { aVisitGroups = D.Visit; }
		if (skill.CdShort > 0.0f && aVisitGroups <= skill.ShortMaxGroups) { cooldown *= skill.CdShort / base; }
		uint64_t from     = aLastCast[skill.CdFrom >= 0 ? skill.CdFrom : aSkill];
		if (!from) { return 0.0f; }
		float elapsed = aTimeMs > from ? (float)(aTimeMs - from) / 1000.0f : 0.0f;
		return cooldown > elapsed ? cooldown - elapsed : 0.0f;
	}

	float Engine::BaseCooldown(int aSkill) const
	{
		const Skill& skill = Rot->Skills[aSkill];
		if (skill.Cooldown > 0.0f) { return skill.Cooldown; }
		return IsDynamic() ? skill.DynCooldown : 0.0f;
	}

	// Learned recharges are stored as if without alacrity, and the current factor is applied on top. That way
	// a value learned in a group stays right when playing alone, and the other way round.
	float Engine::EffectiveCooldown(int aSkill) const
	{
		if (!Rot || aSkill < 0 || (size_t)aSkill >= LearnedCd.size()) { return 0.0f; }
		float base = BaseCooldown(aSkill);
		if (base <= 0.0f) { return 0.0f; }
		return (LearnedCd[aSkill] > 0.0f ? LearnedCd[aSkill] : base) * CooldownScale;
	}

	// Remembers when a skill was cast, for the cooldown estimate. Repeat events of one cast (extra hits,
	// symbol ticks) arrive within the skill's dedupe window of each other and do not count as new casts.
	std::vector<int> Engine::NoteCast(const std::vector<int>& aSkills, uint64_t aNowMs, bool aConfirmed)
	{
		std::vector<int> fresh;
		for (int skill : aSkills)
		{
			if (!LastSeen[skill] || aNowMs - LastSeen[skill] > Rot->Skills[skill].DedupeMs)
			{
				// Two casts in a row that are about one recharge apart show what the recharge really is right now
				// (alacrity, traits). Shorter gaps are resets, longer ones mean the skill sat unused.
				float base = BaseCooldown(skill);
				bool  own  = Rot->Skills[skill].CdFrom < 0 && !Rot->Skills[skill].CdFixed; // its own casts say something about its recharge
				// The event says when it happened; it may have arrived late. Never before the previous cast or the key
				// press that caused it, which the rest of the engine has already acted on.
				uint64_t when = aNowMs;
				if (EventAgeMs > 30 && EventAgeMs <= 5000 && aNowMs > EventAgeMs)
				{
					when = std::max(aNowMs - EventAgeMs, std::max(LastCast[skill], LastKey[skill]));
				}
				if (own && base > 0.0f && LastCast[skill])
				{
					float gap     = (float)(when - LastCast[skill]) / 1000.0f;
					// Two casts this far apart prove the recharge is no longer than the gap. The gap only ever lowers the
					// estimate: someone who waits for the overlay would otherwise teach it their own slowness.
					float current = EffectiveCooldown(skill);
					if (gap >= base * CooldownScale * (aConfirmed ? 0.5f : 0.6f) && gap < current) { LearnedCd[skill] = std::min(base, gap / CooldownScale); }
				}
				PrevCast[skill] = LastCast[skill];
				LastCast[skill] = when;
				Unseen[skill]   = 0;
				PassedOver[skill] = 0;
				if (Rot->Skills[skill].Charges > 1)
				{
					CastTimes[skill].push_back(when);
					if (CastTimes[skill].size() > 8) { CastTimes[skill].erase(CastTimes[skill].begin()); }
				}
				for (int reset : Rot->Skills[skill].Resets) { LastCast[reset] = 0; CastTimes[reset].clear(); } // that skill is ready again
				fresh.push_back(skill);
			}
			LastSeen[skill] = aNowMs;
		}
		return fresh;
	}

	// Back to how a fight starts.
	void Engine::DynStartOver(uint64_t aNowMs)
	{
		D.State  = Rot->DynStart;
		D.Weapon = !Rot->DynStartWeapon.empty() ? Rot->DynStartWeapon : Rot->DynStart;
		// Without the pre-fight opener a fight simply starts on the starting weapon.
		if (!PrefightOpener && !IsWeaponSet(D.State) && Rot->Dyn.count(D.Weapon)) { D.State = D.Weapon; }
		// starting in a kit (the Forge before the pull): come out onto the weapon actually in hand, if that is known
		if (!IsWeaponSet(D.State) && IsWeaponSet(CurWeapon) && Rot->Dyn.count(CurWeapon)) { D.Weapon = CurWeapon; }
		D.Since  = aNowMs;
		D.Order  = 0;
		D.Hold   = 0;
		D.Moved  = 0;
		D.Stray.clear();
		D.Groups.clear();
		std::fill(D.Used.begin(), D.Used.end(), false);
		std::fill(D.Declined.begin(), D.Declined.end(), false);
		std::fill(PassedOver.begin(), PassedOver.end(), 0);
	}

	// The skill was what the overlay asked for, and the player cast something else. Twice in one visit to a stance
	// means they do not want it now: stop offering it until the stance changes, so it cannot block what follows.
	void Engine::NotePassedOver(int aSkill)
	{
		if (aSkill < 0 || (size_t)aSkill >= PassedOver.size() || !Rot->Skills[aSkill].To.empty()) { return; }
		for (const auto& state : Rot->Dyn) { if (state.second.Filler == aSkill) { return; } }
		if (++PassedOver[aSkill] >= 2) { D.Declined[aSkill] = true; }
	}

	// What stance a cast leaves the player in.
	void Engine::DynTransition(int aSkill, const std::string& aTo, DynCtx& aCtx, uint64_t aTimeMs) const
	{
		const Skill&       skill = Rot->Skills[aSkill];
		const std::string& to    = aTo.empty() ? skill.To : aTo;
		std::string        next  = aCtx.State;
		if (!skill.Group.empty() && std::find(aCtx.Groups.begin(), aCtx.Groups.end(), skill.Group) == aCtx.Groups.end()) { aCtx.Groups.push_back(skill.Group); }
		if (to == "weapon") { aCtx.Visit = (int)aCtx.Groups.size(); } // leaving the kit: remember how many of its weapons were used

		// an ordered stance moves on past the entry that was just done
		bool inStance = false;
		auto here = Rot->Dyn.find(aCtx.State);
		if (here != Rot->Dyn.end())
		{
			inStance = here->second.Filler == aSkill;
			for (size_t k = 0; k < here->second.Priority.size(); k++)
			{
				if (here->second.Priority[k].Skill != aSkill) { continue; }
				inStance = true;
				if (here->second.Ordered && k >= aCtx.Order) { aCtx.Order = k + 1; break; }
			}
		}

		if (to == "weapon") { next = aCtx.Weapon; }
		else if (to == "other")
		{
			for (const std::string& weapon : Rot->Weapons)
			{
				if (weapon != aCtx.Weapon && Rot->Dyn.count(weapon)) { next = weapon; break; }
			}
		}
		else if (!to.empty() && Rot->Dyn.count(to)) { next = to; }
		else if (to.empty() && !inStance)
		{
			// a skill of another stance was cast: the player is evidently there
			auto mapped = Rot->DynSetStance.find(skill.Set);
			if (Rot->Dyn.count(skill.Set))               { next = skill.Set; }
			else if (mapped != Rot->DynSetStance.end()) { next = mapped->second; }
		}

		if (next != aCtx.State)
		{
			aCtx.State = next;
			std::fill(aCtx.Used.begin(), aCtx.Used.end(), false);
			std::fill(aCtx.Declined.begin(), aCtx.Declined.end(), false);
			aCtx.Groups.clear();
			aCtx.Since = aTimeMs;
			aCtx.Order = 0;
			if (!to.empty()) { aCtx.Moved = aTimeMs; }
			// leaving a kit onto the weapon named in weave_hold: hold the aura-granting instants for now
			if (to == "weapon" && !Rot->DynHoldStance.empty() && next == Rot->DynHoldStance) { aCtx.Hold = aTimeMs; }
		}
		if (IsWeaponSet(aCtx.State)) { aCtx.Weapon = aCtx.State; }
		aCtx.Used[aSkill] = true;
	}

	// Predicts the next steps: in the current stance take the first priority that is ready, pretend it was cast,
	// move time on by its cast time, and repeat. Plan[0] is what to press now.
	void Engine::Replan(uint64_t aNowMs, size_t aKeepFrom)
	{
		// The queue the player is following: what was already shown as coming next stays in that order for as long
		// as each of those skills can still be done when its turn comes. Without this, every skill that comes back
		// a moment early reshuffles the preview. Auto attacks are never kept: a real skill always replaces them.
		std::vector<int> keep;
		if (KeepAhead > 0 && Rot && aKeepFrom != (size_t)-1)
		{
			for (size_t i = aKeepFrom; i < Plan.size() && i < aKeepFrom + (size_t)KeepAhead; i++)
			{
				bool filler = false;
				for (const auto& state : Rot->Dyn) { filler |= state.second.Filler == Plan[i].Skill; }
				if (!filler) { keep.push_back(Plan[i].Skill); }
			}
		}
		size_t kept = 0;

		PlanAt = aNowMs;
		Plan.clear();
		if (!Rot || !Rot->HasDynamic()) { return; }

		DynCtx                    ctx    = D;
		std::string&              state  = ctx.State;
		std::vector<bool>&        used   = ctx.Used;
		int&                      visit  = ctx.Visit;
		uint64_t&                 since  = ctx.Since;
		size_t&                   order  = ctx.Order;
		std::vector<uint64_t>    last  = LastCast;
		std::vector<std::vector<uint64_t>> history = CastTimes; // for ammunition skills
		uint64_t                 t     = aNowMs;
		int                      fillers = 0;

		for (int guard = 0; Plan.size() < 10 && guard < 80; guard++)
		{
			auto found = Rot->Dyn.find(state);
			if (found == Rot->Dyn.end()) { break; }
			const DynState& stance = found->second;

			// Can this entry be done at time t, apart from its own recharge?
			auto allowed = [&](const DynEntry& aEntry)
			{
				if ((stance.PerVisit || aEntry.Once) && used[aEntry.Skill]) { return false; }
				if (ctx.Declined[aEntry.Skill] && !aEntry.Chain) { return false; }
				if (aEntry.NeedsRecent >= 0)
				{
					uint64_t before = last[aEntry.NeedsRecent];
					if (!before || t < before || (float)(t - before) > aEntry.RecentSec * 1000.0f) { return false; }
					if (aEntry.InStance && before < since) { return false; }
					if (last[aEntry.Skill] >= before) { return false; } // already used since: a follow-up fires once per lead-in
				}
				if (aEntry.MinStanceSec > 0.0f && (t < since || (float)(t - since) < aEntry.MinStanceSec * 1000.0f)) { return false; }
				for (int needed : aEntry.NeedsReady)
				{
					if (RemainingAt(needed, t, last, visit, &history) > 1.0f) { return false; }
				}
				return true;
			};

			const DynEntry* pick     = nullptr;
			float           pickWait = 0.0f;
			const DynEntry* soonest  = nullptr;
			float           wait     = 1e9f;
			bool            bridge   = false; // auto attack until the next kept skill is back

			if (stance.Ordered)
			{
				// the visit's fixed sequence: take the next entry, passing over anything that will not be back soon
				while (order < stance.Priority.size())
				{
					const DynEntry& entry = stance.Priority[order];
					float left = RemainingAt(entry.Skill, t, last, visit, &history);
					if (!allowed(entry) || left > 3.0f) { order++; continue; }
					pick = &entry; pickWait = left;
					break;
				}
			}
			else
			{
				// the second half of a flip skill is lost if anything else is pressed first, so it always goes first
				for (const DynEntry& entry : stance.Priority)
				{
					if (entry.Chain && allowed(entry)) { pick = &entry; break; }
				}
				// next in the kept queue, if it can still be done now; one that cannot is dropped from the queue
				while (!pick && kept < keep.size())
				{
					for (const DynEntry& entry : stance.Priority)
					{
						if (entry.Skill != keep[kept] || !allowed(entry)) { continue; }
						float left = RemainingAt(entry.Skill, t, last, visit, &history);
						if (left <= 1.0f) { pick = &entry; pickWait = left; }
						else if (left <= 3.0f && stance.Filler >= 0) { bridge = true; } // back in a moment: nothing jumps ahead of it
						break;
					}
					if (pick || bridge) { break; }
					kept++;
				}
				for (size_t k = 0; !pick && !bridge && k < stance.Priority.size(); k++)
				{
					const DynEntry& entry = stance.Priority[k];
					if (!allowed(entry)) { continue; }
					float left = RemainingAt(entry.Skill, t, last, visit, &history);
					// A higher priority that is back within half a second is worth the wait over taking a lower one.
					if (left <= 0.5f) { pick = &entry; pickWait = left; break; }
					if (left < wait) { wait = left; soonest = &entry; }
				}
			}

			int              skill = -1;
			std::vector<int> with;
			std::string      note, to;
			if (pick)
			{
				skill = pick->Skill; with = pick->With; note = pick->Note; to = pick->To;
				for (int first : pick->WithFirst)
				{
					if (RemainingAt(first, t, last, visit, &history) <= 0.5f) { with.push_back(first); break; }
				}
				t += (uint64_t)(pickWait * 1000.0f);
				fillers = 0;
			}
			else if (bridge)
			{
				skill = stance.Filler;
				fillers++;
				if (fillers > 12) { break; }
			}
			else if (!soonest && stance.Filler < 0) { break; } // nothing left to do in this stance, and nothing to fill with
			else if (stance.Filler >= 0 && (fillers < 3 || !soonest))
			{
				skill = stance.Filler; // auto attack while everything recharges, or until a condition is met
				fillers++;
				if (fillers > 12) { break; }
			}
			else if (Plan.empty())
			{
				// nothing is ready and there is no filler: show what comes back first, with its countdown
				skill = soonest->Skill; with = soonest->With; note = soonest->Note; to = soonest->To;
				t += (uint64_t)(wait * 1000.0f);
				fillers = 0;
			}
			else
			{
				t += (uint64_t)(wait * 1000.0f); // wait for the next thing to come back
				fillers = 0;
				continue;
			}

			Step step;
			step.Skill     = skill;
			step.With      = with;
			step.Note      = note;
			step.To        = to;
			step.WeaveFrom = step.With.size();
			// Instants that are ready ride along with what is cast right now. They are shown on the current step
			// only: on later ones they would be guesses, and they are not graded as forgotten.
			// see weave_hold; it lapses after 12s in case the skill it waits for never comes (target died, plan changed)
			bool held = ctx.Hold && Rot->DynHoldUntil >= 0 && last[Rot->DynHoldUntil] < ctx.Hold && t >= ctx.Hold && t - ctx.Hold < 12000;
			if (Plan.empty() && !held)
			{
				for (int weave : Rot->DynWeave)
				{
					if (step.With.size() >= 5 || weave == skill) { continue; }
					if (std::find(step.With.begin(), step.With.end(), weave) != step.With.end()) { continue; }
					if (RemainingAt(weave, t, last, visit, &history) <= 0.5f) { step.With.push_back(weave); }
				}
			}
			if (Plan.empty())
			{
				auto done = WithDone.find(Pos);
				for (int instant : step.With)
				{
					if (done == WithDone.end() || RemainingAt(instant, t, last, visit, &history) > 0.5f) { continue; }
					// ready again while the rotation stood still: it is owed again, not ticked
					if (LastCast[instant] && aNowMs > LastCast[instant] && aNowMs - LastCast[instant] > 3000)
					{
						done->second.erase(std::remove(done->second.begin(), done->second.end(), instant), done->second.end());
					}
				}
			}
			for (int instant : step.With)
			{
				last[instant] = t;
				if (Rot->Skills[instant].Charges > 1) { history[instant].push_back(t); }
			}
			Plan.push_back(step);
			if (kept < keep.size() && keep[kept] == skill) { kept++; }

			last[skill] = t;
			if (Rot->Skills[skill].Charges > 1) { history[skill].push_back(t); }
			for (int reset : Rot->Skills[skill].Resets) { last[reset] = 0; }
			DynTransition(skill, to, ctx, t); // the stance changes when the cast starts, as it does for real casts
			t += (uint64_t)(CastTime(skill) * 1000.0f);
		}
	}

	void Engine::OnSwapOutOfCombat(uint64_t aNowMs)
	{
		if (!Rot || Rot->Weapons.size() != 2) { return; }
		std::string held = IsWeaponSet(CurWeapon) ? CurWeapon : (IsDynamic() && IsWeaponSet(D.Weapon) ? D.Weapon : Rot->Weapons[0]);
		CurWeapon = held == Rot->Weapons[0] ? Rot->Weapons[1] : Rot->Weapons[0];
		if (!IsDynamic() || !Rot->Dyn.count(CurWeapon)) { return; }
		if (IsWeaponSet(D.State)) { D.State = CurWeapon; D.Since = aNowMs; D.Order = 0; }
		D.Weapon = CurWeapon;
		Replan(aNowMs);
	}

	// Entering and leaving a kit has no event, only the key, and a key press can be wrong (pressed while the kit
	// was still recharging, or not seen at all). The buff the game gives while in the kit is proof. It arrives on
	// the slow feed, seconds late, so it only corrects: if the buff went up and the addon still believes the
	// player is on a weapon, and no exit was seen since, the player is in the kit.
	Match Engine::OnKitBuff(bool aOn, uint64_t aHappenedMs, uint64_t aNowMs)
	{
		if (!Rot || !IsDynamic()) { return Match::None; }
		if (aNowMs < aHappenedMs || aNowMs - aHappenedMs > 6000) { return Match::None; }
		int enter = -1, leave = -1;
		for (size_t i = 0; i < Rot->Skills.size(); i++)
		{
			const Skill& skill = Rot->Skills[i];
			if (skill.To.empty() || skill.To == "other" || skill.DetectMode == Detect::Combat) { continue; }
			if (skill.To == "weapon") { leave = (int)i; } else { enter = (int)i; }
		}
		if (enter < 0 || leave < 0) { return Match::None; }
		bool inKit = LastAccept[enter] && LastAccept[enter] > LastAccept[leave] && !IsWeaponSet(D.State);

		if (aOn)
		{
			if (!IsWeaponSet(D.State)) { return Match::None; }                                          // already there
			if (LastAccept[leave] && LastAccept[leave] + 300 >= aHappenedMs) { return Match::None; }   // in and out again already
			LastCast[enter]   = 0; // whatever the estimate said, the game let the player in
			LastAccept[enter] = 0;
			return OnKey(Rot->Skills[enter].Slot, aNowMs);
		}
		// The buff came off: the player is out, whether they pressed the key or the kit ran out by itself.
		if (!inKit) { return Match::None; }
		if (LastAccept[enter] + 300 >= aHappenedMs) { return Match::None; }                              // that was the visit before this one
		LastAccept[leave] = 0;
		return OnKey(Rot->Skills[leave].Slot, aNowMs);
	}

	void Engine::OnKill(uint64_t aNowMs)
	{
		if (!Rot) { return; }
		for (size_t i = 0; i < Rot->Skills.size(); i++)
		{
			if (Rot->Skills[i].ResetOnKill) { LastCast[i] = 0; CastTimes[i].clear(); }
		}
		if (IsDynamic()) { Replan(aNowMs); }
	}

	// After a step was done: sequence mode works out the weapon and skips what is recharging; dynamic mode
	// updates the stance and plans again.
	bool Engine::IsFiller(int aSkill) const
	{
		if (!Rot || aSkill < 0 || (size_t)aSkill >= Rot->Skills.size()) { return false; }
		if (IsDynamic())
		{
			for (const auto& state : Rot->Dyn) { if (state.second.Filler == aSkill) { return true; } }
			return false;
		}
		return Rot->Skills[aSkill].Slot == "w1"; // fixed order: the auto attack chain
	}

	int Engine::PendingLead(uint64_t aNowMs) const
	{
		for (size_t s = 0; s < LeadAt.size(); s++)
		{
			if (LeadAt[s] && aNowMs >= LeadAt[s] && aNowMs - LeadAt[s] < 3500) { return (int)s; }
		}
		return -1;
	}

	float Engine::CastTime(int aSkill) const
	{
		if (!Rot || aSkill < 0 || (size_t)aSkill >= Rot->Skills.size()) { return 0.5f; }
		if ((size_t)aSkill < LearnedCast.size() && LearnedCast[aSkill] > 0.0f) { return LearnedCast[aSkill]; }
		return std::max(0.1f, Rot->Skills[aSkill].Cast * CastScale);
	}

	void Engine::AfterAdvance(const Step& aDone, uint64_t aNowMs)
	{
		// How long this player takes from one step to the next, per skill. A guide's cast time is the animation;
		// what the preview needs is when the next press really comes. Gaps that are plainly waiting are left out.
		if (PaceSkill >= 0 && (size_t)PaceSkill < LearnedCast.size() && aNowMs > PaceAt)
		{
			float gap     = (float)(aNowMs - PaceAt) / 1000.0f;
			float nominal = Rot->Skills[PaceSkill].Cast * CastScale;
			bool  usable  = nominal > 0.0f ? (gap >= nominal * 0.4f && gap <= std::max(1.2f, nominal * 2.0f)) : (gap >= 0.25f && gap <= 1.5f);
			if (usable) { LearnedCast[PaceSkill] = LearnedCast[PaceSkill] > 0.0f ? LearnedCast[PaceSkill] * 0.7f + gap * 0.3f : gap; }
		}
		PaceSkill = aDone.Skill;
		PaceAt    = aNowMs;

		if (IsDynamic())
		{
			PrevStep = aDone;
			DynTransition(aDone.Skill, aDone.To, D, aNowMs);
			if (IsWeaponSet(D.Weapon)) { CurWeapon = D.Weapon; }
			// what was shown after the step just done becomes the new queue
			size_t from = (size_t)-1;
			for (size_t i = 0; i < Plan.size() && from == (size_t)-1; i++)
			{
				if (Plan[i].Skill == aDone.Skill) { from = i + 1; }
			}
			Replan(aNowMs, from);
		}
		else
		{
			NoteWeapon(aDone);
			SettleSkips(aNowMs);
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
	// Takes back a key press that was counted ahead of its hit: the skill is not recharging after all, and where the
	// estimate had said "ready" too early, the estimate gets longer.
	void Engine::FailLead(size_t aSkill, uint64_t aNowMs, bool aRestoreStance)
	{
		size_t   s       = aSkill;
		uint64_t pressed = LeadAt[s];
		LeadAt[s] = 0;
		if (!pressed || LastCast[s] != pressed) { return; } // cast again since, by other means
		LastCast[s] = LeadPrev[s];
		LastSeen[s] = LeadPrev[s];
		if (!CastTimes[s].empty() && CastTimes[s].back() == pressed) { CastTimes[s].pop_back(); }
		float base = Rot->Skills[s].Cooldown;
		if (base > 0.0f && LeadPrev[s] && pressed > LeadPrev[s])
		{
			float elapsed = (float)(pressed - LeadPrev[s]) / 1000.0f;
			if (elapsed < base) { LearnedCd[s] = std::min(base, std::max(EffectiveCooldown((int)s) * 1.1f, elapsed + 1.0f) / CooldownScale); }
		}
		if (aRestoreStance && LastAdvance == pressed)
		{
			// nothing else has happened since: back to where things stood before the press
			if (IsDynamic()) { D = LeadCtx; }
			else             { Pos = LeadPos; PrevPos = LeadPrevPos; }
		}
		if (IsDynamic()) { Replan(aNowMs); }
	}

	void Engine::ExpirePresses(uint64_t aNowMs)
	{
		// A key press moved the queue on, and no hit followed: the skill did not go off (still recharging, out of
		// range, interrupted). Put it back.
		for (size_t s = 0; s < LeadAt.size(); s++)
		{
			if (LeadAt[s] && aNowMs >= LeadAt[s] && aNowMs - LeadAt[s] >= 3500) { FailLead(s, aNowMs, true); }
		}
		for (size_t s = 0; s < PendingPress.size(); s++)
		{
			if (!PendingPress[s] || aNowMs - PendingPress[s] < 2500) { continue; }
			uint64_t pressed = PendingPress[s];
			PendingPress[s] = 0;
			if (Rot->Skills[s].DetectMode != Detect::Combat && ++KeyMisses[s] >= 3)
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
				if (elapsed < base) { LearnedCd[s] = std::min(base, std::max(EffectiveCooldown((int)s) * 1.1f, elapsed + 1.0f) / CooldownScale); }
			}
		}
	}

	bool Engine::SettleSkips(uint64_t aNowMs)
	{
		ExpirePresses(aNowMs);
		if (IsDynamic())
		{
			if (aNowMs < PlanAt || aNowMs - PlanAt >= 200) { Replan(aNowMs, 0); } // skills come off cooldown as time passes
			return false;
		}
		bool moved = false;
		for (int i = 0; i < 8; i++)
		{
			const Step* step = StepAt(Pos);
			if (!step) { break; }
			if (!Rot->Skills[step->Skill].To.empty()) { break; } // never skip a swap or entering / leaving a kit: the steps after it depend on it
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
		PaceSkill = -1; // the pause between fights is not anyone's cast time
		if (IsDynamic())
		{
			// A new target keeps the stance the player is in; the end of a fight goes back to the starting one.
			if (aFromTop || !Rot->Dyn.count(D.State)) { DynStartOver(aNowMs); }
			std::fill(D.Used.begin(), D.Used.end(), false);
			std::fill(D.Declined.begin(), D.Declined.end(), false);
			std::fill(PassedOver.begin(), PassedOver.end(), 0);
			PrevPos = -1;
			LastAdvance = aNowMs;
			LastStatAdvance = 0;
			Progressed = false;
			WithDone.clear();
			Replan(aNowMs);
			return;
		}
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

	// The steps to show after the current one. In dynamic mode that is simply the plan. In fixed order, a step whose
	// skill will still be recharging when its turn comes is going to be passed over at that moment (see SettleSkips),
	// so it is left out here too: a tile must not sit in the preview and then vanish just as it is reached.
	std::vector<size_t> Engine::Preview(int aCount, uint64_t aNowMs) const
	{
		std::vector<size_t> out;
		if (!Rot || aCount <= 0) { return out; }
		if (IsDynamic())
		{
			for (int i = 1; i <= aCount; i++) { if (StepAt(Pos + i)) { out.push_back(Pos + i); } }
			return out;
		}
		std::map<int, float> usedAt; // skill -> seconds from now at which the preview has it cast
		float eta = 0.0f;
		if (const Step* current = StepAt(Pos))
		{
			usedAt[current->Skill] = 0.0f;
			eta = std::max(0.3f, CastTime(current->Skill));
		}
		for (size_t p = Pos + 1; (int)out.size() < aCount && p <= Pos + (size_t)aCount + 16; p++)
		{
			const Step* step = StepAt(p);
			if (!step) { break; }
			const Skill& skill = Rot->Skills[step->Skill];
			auto  used = usedAt.find(step->Skill);
			float left = used != usedAt.end() ? EffectiveCooldown(step->Skill) - (eta - used->second) : Remaining(step->Skill, aNowMs) - eta;
			bool  skip = skill.To.empty() && (step->Optional ? left >= 0.75f : (SkipRecharging && left >= 1.5f));
			if (skip) { continue; }
			out.push_back(p);
			usedAt[step->Skill] = eta;
			eta += std::max(0.3f, CastTime(step->Skill));
		}
		return out;
	}

	const Step* Engine::StepAt(size_t aPosition) const
	{
		if (!Rot) { return nullptr; }
		if (IsDynamic())
		{
			if (PrevPos >= 0 && aPosition == (size_t)PrevPos) { return &PrevStep; }
			if (aPosition < Pos) { return nullptr; }
			return aPosition - Pos < Plan.size() ? &Plan[aPosition - Pos] : nullptr;
		}
		if (aPosition < Rot->Opener.size()) { return &Rot->Opener[aPosition]; }
		if (Rot->Loop.empty()) { return nullptr; }
		return &Rot->Loop[(aPosition - Rot->Opener.size()) % Rot->Loop.size()];
	}

	bool Engine::IsWithDone(size_t aPosition, size_t aWithIndex) const
	{
		// Kept by skill, not by place in the list: in dynamic mode the list of instants on a step changes as they
		// recharge, so a place would end up pointing at a different skill.
		const Step* step = StepAt(aPosition);
		auto it = WithDone.find(aPosition);
		if (!step || aWithIndex >= step->With.size() || it == WithDone.end()) { return false; }
		return std::find(it->second.begin(), it->second.end(), step->With[aWithIndex]) != it->second.end();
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
			bool filler = false; // auto attacks shown while waiting: going past them is not skipping anything
			for (const auto& state : Rot->Dyn) { filler |= IsDynamic() && state.second.Filler == step->Skill; }
			if (filler) { continue; }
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
				for (size_t w = 0; w < step->With.size() && w < step->WeaveFrom; w++)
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
				WithDone[p].push_back(skill);
				LastAccept[skill] = aNowMs;
				if (aKeyOnly && !EventConfirmed[skill]) { NoteCast({ skill }, aNowMs); }
				return Match::Instant;
			}
		}
		return Match::None;
	}

	bool Engine::CancelCast(uint32_t aSkillId, uint64_t aNowMs)
	{
		if (!Rot) { return false; }
		auto it = IdToSkills.find(aSkillId);
		if (it == IdToSkills.end()) { return false; }
		bool undone = false;
		for (int skill : it->second)
		{
			if (!LastCast[skill] || aNowMs < LastCast[skill] || aNowMs - LastCast[skill] > 1500) { continue; }
			LastCast[skill] = PrevCast[skill];
			LastSeen[skill] = PrevCast[skill];
			if (!CastTimes[skill].empty()) { CastTimes[skill].pop_back(); }
			undone = true;
		}
		if (undone && IsDynamic()) { Replan(aNowMs); }
		return undone;
	}

	Match Engine::OnCombat(uint32_t aSkillId, uint64_t aNowMs, bool aHitOnly)
	{
		if (!Rot) { return Match::None; }
		auto it = IdToSkills.find(aSkillId);
		if (it == IdToSkills.end()) { return Match::None; }

		// Its key already moved the queue on (see KeyLead). This is that cast landing: it confirms the press.
		{
			bool led = false;
			for (int skill : it->second)
			{
				if (!LeadAt[skill] || aNowMs < LeadAt[skill] || aNowMs - LeadAt[skill] >= 3500) { continue; }
				LeadAt[skill]       = 0;
				LastSeen[skill]     = aNowMs;
				LastAccept[skill]   = aNowMs;
				PendingPress[skill] = 0;
				led = true;
			}
			if (led) { return Match::Duplicate; }
		}

		// With cast starts reported separately, a hit shortly after the start belongs to that cast. Where no start
		// was seen for this skill, the hit is all there is and is treated as before.
		if (aHitOnly)
		{
			bool confirmed = false;
			for (int skill : it->second)
			{
				if (LastCast[skill] && aNowMs >= LastCast[skill] && aNowMs - LastCast[skill] < 4000)
				{
					LastSeen[skill] = aNowMs;
					PendingPress[skill] = 0;
					confirmed = true;
				}
			}
			if (confirmed) { return Match::Duplicate; }
		}
		// For a skill with a key of its own, an event only means "cast" if that key was just pressed. Without the
		// press it is a passive effect or a lingering tick that happens to carry the skill's name.
		std::vector<int> skills;
		bool keyCounted = false;
		// When the event happened, which on the slow feed is seconds before it arrived. A key press is matched
		// against that moment: an event from before the press is not that press's cast.
		const uint64_t happened = (EventAgeMs <= 5000 && aNowMs > EventAgeMs) ? aNowMs - EventAgeMs : aNowMs;
		for (int skill : it->second)
		{
			bool needsKey = aSkillId != ID_WEAPON_SWAP && OwnKey[skill] && KeySeen[skill];
			bool beforeKey = needsKey && LastKey[skill] && happened + 400 < LastKey[skill];
			if (beforeKey) { continue; }
			PendingPress[skill] = 0; // whatever was pressed for it, it happened
			// Its key already counted this cast (the elite: key, then the hit over a second later). The event
			// confirms it and nothing more, wherever the rotation has moved to since.
			if (needsKey && LastAccept[skill] >= LastKey[skill] && LastKey[skill] && happened <= LastKey[skill] + 2500)
			{
				EventConfirmed[skill] = true;
				KeyMisses[skill]      = 0;
				// The key ticked it off, but for a confirmed skill the recharge only starts once the game reports it.
				if (LastCast[skill] < LastKey[skill]) { NoteCast({ skill }, aNowMs, true); }
				LastSeen[skill]       = aNowMs;
				keyCounted = true;
				continue;
			}
			if (needsKey && happened > LastKey[skill] + 2500) { continue; }
			if (needsKey)
			{
				EventConfirmed[skill] = true;
				KeyMisses[skill]      = 0;
				PendingPress[skill]   = 0;
			}
			skills.push_back(skill);
		}
		if (skills.empty())
		{
			if (keyCounted && IsDynamic()) { Replan(aNowMs, 0); } // its recharge just started
			return keyCounted ? Match::Duplicate : Match::None;
		}

		// An unexpected weapon swap still changes which weapon is in hand.
		if (aSkillId == ID_WEAPON_SWAP && Rot->Weapons.size() == 2 && !CurWeapon.empty())
		{
			bool justCounted = false;
			for (int skill : skills) { justCounted |= LastAccept[skill] && aNowMs - LastAccept[skill] < Rot->Skills[skill].DedupeMs; }
			if (!justCounted) { CurWeapon = CurWeapon == Rot->Weapons[0] ? Rot->Weapons[1] : Rot->Weapons[0]; }
		}
		std::vector<int> fresh = NoteCast(skills, aNowMs, true);

		// A different skill has just gone off while a counted key press is still waiting for its hit: the game
		// dropped that press. Take it back now instead of after the full wait, so the next press counts again.
		if (!fresh.empty())
		{
			bool real = false;
			for (int skill : fresh) { real |= !IsFiller(skill) && Rot->Skills[skill].Set != "instant" && Rot->Skills[skill].DetectMode == Detect::Combat; }
			for (size_t s = 0; real && s < LeadAt.size(); s++)
			{
				if (LeadAt[s] && !Contains(fresh, (int)s) && aNowMs >= LeadAt[s] && aNowMs - LeadAt[s] > 700) { FailLead(s, aNowMs, false); }
			}
		}

		for (int offset = 0; offset <= Lookahead; offset++)
		{
			const Step* step = StepAt(Pos + offset);
			if (!step) { break; }
			if (!Contains(skills, step->Skill)) { continue; }
			const Skill& skill = Rot->Skills[step->Skill];
			if (skill.DetectMode == Detect::Key) { continue; }
			if (LastAccept[step->Skill] && aNowMs - LastAccept[step->Skill] < skill.DedupeMs) { return Match::Duplicate; }
			// its key already moved the rotation on for this cast; the hit that follows confirms it, nothing more
			if (OwnKey[step->Skill] && KeySeen[step->Skill] && LastAccept[step->Skill] >= LastKey[step->Skill] && happened <= LastKey[step->Skill] + 2500)
			{
				return Match::Duplicate;
			}
			// An auto attack is what the hand does between skills. It may be the step being asked for, but it never
			// jumps the queue past real skills: that would count them as skipped when nothing was skipped.
			if (IsDynamic() && offset > 0)
			{
				auto stance = Rot->Dyn.find(D.State);
				if (stance != Rot->Dyn.end() && stance->second.Filler == step->Skill) { break; }
			}

			LastAccept[step->Skill] = aNowMs;
			Step done = *step;
			if (IsDynamic() && offset > 0)
			{
				const Step* head = StepAt(Pos);
				if (head && Remaining(head->Skill, aNowMs) <= 0.5f) { NotePassedOver(head->Skill); }
			}
			RecordAdvance(Pos, Pos + offset, aNowMs);
			AdvanceTo(Pos + offset + 1, aNowMs);
			AfterAdvance(done, aNowMs);
			return Match::Advanced;
		}

		// Something outside the plan was cast (an auto attack, a skill out of order): the stance and what is
		// ready may have changed, so plan again around it.
		if (IsDynamic() && !fresh.empty())
		{
			// Right after a swap or entering / leaving a kit, a skill of the stance just left can still land (a thrown
			// spear, a projectile). That is not the player going back.
			bool justMoved = D.Moved && aNowMs >= D.Moved && aNowMs - D.Moved < 2500;
			{
				// something else was cast while the suggestion sat there ready
				const Step* head = StepAt(Pos);
				bool realSkill = false;
				for (int skill : fresh) { realSkill |= Rot->Skills[skill].Set != "instant" && Rot->Skills[skill].DetectMode != Detect::Key; }
				if (head && realSkill && Remaining(head->Skill, aNowMs) <= 0.5f) { NotePassedOver(head->Skill); }
			}
			auto stanceNow = Rot->Dyn.find(D.State);
			for (int skill : fresh)
			{
				bool belongs = stanceNow != Rot->Dyn.end() && stanceNow->second.Filler == skill;
				for (size_t k = 0; !belongs && stanceNow != Rot->Dyn.end() && k < stanceNow->second.Priority.size(); k++)
				{
					belongs = stanceNow->second.Priority[k].Skill == skill;
				}
				if (justMoved && !belongs && Rot->Skills[skill].To.empty()) { continue; }
				// A single skill of another stance is not proof the player is there (a late hit, a proc carrying a
				// skill's name). Mid-fight it takes two such casts in a row; before the first step, one is enough.
				if (!belongs && Rot->Skills[skill].To.empty() && Progressed)
				{
					const std::string& set = Rot->Skills[skill].Set;
					bool second = D.Stray == set && aNowMs >= D.StrayAt && aNowMs - D.StrayAt < 5000;
					D.Stray   = set;
					D.StrayAt = aNowMs;
					if (!second) { continue; }
				}
				if (belongs) { D.Stray.clear(); }
				if (Rot->Skills[skill].DetectMode != Detect::Key &&
					(Rot->Dyn.count(Rot->Skills[skill].Set) || Rot->DynSetStance.count(Rot->Skills[skill].Set) || !Rot->Skills[skill].To.empty()))
				{
					DynTransition(skill, std::string(), D, aNowMs);
				}
			}
			if (IsWeaponSet(D.Weapon)) { CurWeapon = D.Weapon; }
			Replan(aNowMs, 0); // what was cast instead drops out of the queue by itself: it is recharging now
			// a real skill of this stance, just not the one suggested: that is still progress, not a miss
			auto stance = Rot->Dyn.find(D.State);
			for (int skill : fresh)
			{
				for (size_t k = 0; stance != Rot->Dyn.end() && k < stance->second.Priority.size(); k++)
				{
					if (stance->second.Priority[k].Skill == skill && Rot->Skills[skill].DetectMode != Detect::Key) { return Match::Advanced; }
				}
			}
		}

		return TickInstant(skills, false, aNowMs);
	}

	void Engine::NoteOwnKey(const std::string& aSlot, uint64_t aNowMs)
	{
		if (!Rot || aSlot.empty()) { return; }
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
	}

	Match Engine::OnKey(const std::string& aSlot, uint64_t aNowMs)
	{
		if (!Rot || aSlot.empty()) { return Match::None; }

		// The expected weapon skill looked ready and its key was pressed. If no hit follows, it was not ready after
		// all, and the estimate gets longer (see ExpirePresses). This is what keeps optimistic estimates honest.
		{
			int expected = ExpectedSkillForSlot(aSlot);
			if (expected >= 0 && Rot->Skills[expected].DetectMode == Detect::Combat && BaseCooldown(expected) > 0.0f &&
				LastCast[expected] && Remaining(expected, aNowMs) <= 0.3f && !PendingPress[expected])
			{
				PendingPress[expected] = aNowMs;
			}
		}

		NoteOwnKey(aSlot, aNowMs);

		// The key of a weapon swap or of entering / leaving a kit: a counted press that is still waiting for its hit
		// will not get one on the other side. Take those back first (it replans, so before any step is looked at).
		{
			bool moves = false;
			for (const Skill& skill : Rot->Skills) { moves |= skill.Slot == aSlot && !skill.To.empty() && skill.DetectMode != Detect::Combat; }
			for (size_t s = 0; moves && s < LeadAt.size(); s++)
			{
				if (!LeadAt[s]) { continue; }
				// pressed a moment ago and now cut off: worth telling the player, it is a lost cast
				if (aNowMs >= LeadAt[s] && aNowMs - LeadAt[s] < 1500) { St.Cancelled[(int)s]++; }
				FailLead(s, aNowMs, false);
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
				// Weapon swap and entering a kit do nothing in game while they recharge, and there is no event to say
				// so afterwards: a press that comes early must not move the stance. The player presses again.
				// (a recharge that this very press started, a few lines up, does not count)
				if (!skill.To.empty() && LastCast[step->Skill] != aNowMs && Remaining(step->Skill, aNowMs) > 0.15f) { return Match::None; }
				if (LastAccept[step->Skill] && aNowMs - LastAccept[step->Skill] < skill.DedupeMs) { return Match::Duplicate; }
				LastAccept[step->Skill] = aNowMs;
				// in dynamic mode the press must start the recharge at once, or the plan would offer the skill again
				if (!EventConfirmed[step->Skill] || IsDynamic()) { NoteCast({ step->Skill }, aNowMs); }
				Step done = *step;
				RecordAdvance(Pos, p, aNowMs);
				AdvanceTo(p + 1, aNowMs);
				AfterAdvance(done, aNowMs);
				return Match::Advanced;
			}
		}

		// Dynamic mode: weapon swap and entering or leaving a kit have no game event, only this key. They change
		// which skills are even possible, so the press is believed whenever the skill looks ready.
		if (IsDynamic())
		{
			bool inKit = !IsWeaponSet(D.State);
			for (size_t i = 0; i < Rot->Skills.size(); i++)
			{
				const Skill& skill = Rot->Skills[i];
				if (skill.Slot != aSlot || skill.DetectMode == Detect::Combat || skill.To.empty()) { continue; }
				bool leaves = skill.To == "weapon";
				if (leaves != inKit) { continue; }                 // leave only from a kit; swap or enter only from a weapon
				// still recharging: the press did nothing (a recharge that started with this very press does not count)
				if (LastCast[i] != aNowMs && Remaining((int)i, aNowMs) > 0.15f) { continue; }
				if (LastAccept[i] && aNowMs - LastAccept[i] < skill.DedupeMs) { return Match::Duplicate; }
				LastAccept[i] = aNowMs;
				NoteCast({ (int)i }, aNowMs);
				Step done;
				done.Skill = (int)i;
				// where this leads depends on the stance (a short Forge visit from greatsword, a long one from spear)
				auto stance = Rot->Dyn.find(D.State);
				for (size_t k = 0; stance != Rot->Dyn.end() && k < stance->second.Priority.size(); k++)
				{
					if (stance->second.Priority[k].Skill == (int)i && !stance->second.Priority[k].To.empty()) { done.To = stance->second.Priority[k].To; break; }
				}
				AdvanceTo(Pos + 1, aNowMs, false);
				AfterAdvance(done, aNowMs);
				return Match::Advanced;
			}
		}

		// Dynamic mode: the key of the weapon skill being asked for. Its hit can land well over a second later
		// (Luminous Staff), and until then the overlay would keep asking for a skill already pressed. The stance says
		// which skill this key is, so the queue moves on now; the hit confirms it, or ExpirePresses takes it back.
		if (KeyLead)
		{
			const Step* head   = StepAt(Pos);
			bool        mashed = LeadSlot == aSlot && aNowMs >= LeadSlotAt && aNowMs - LeadSlotAt < 350;
			// One press ahead of the game at most. The game queues a single skill, and a key pressed while two are
			// already under way is simply dropped: counting it would move the queue past a skill that never fires.
			// Once the hit of the last counted press lands, the next press counts again.
			for (size_t i = 0; i < LeadAt.size() && !mashed; i++)
			{
				mashed = LeadAt[i] && aNowMs >= LeadAt[i] && aNowMs - LeadAt[i] < 3500;
			}
			if (head && !mashed && !IsFiller(head->Skill) && Rot->Skills[head->Skill].To.empty() &&
				Rot->Skills[head->Skill].Slot == aSlot && Rot->Skills[head->Skill].DetectMode == Detect::Combat &&
				!LeadAt[head->Skill] && Remaining(head->Skill, aNowMs) <= 0.3f)
			{
				int skill = head->Skill;
				LeadPrev[skill]   = LastCast[skill];
				LeadPos           = Pos;
				LeadPrevPos       = PrevPos;
				LeadCtx           = D;
				LeadSlot          = aSlot;
				LeadSlotAt        = aNowMs;
				LastAccept[skill] = aNowMs;
				NoteCast({ skill }, aNowMs);
				LeadAt[skill]     = aNowMs;
				Step done = *head;
				RecordAdvance(Pos, Pos, aNowMs);
				AdvanceTo(Pos + 1, aNowMs);
				AfterAdvance(done, aNowMs);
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
		const Step* step = StepAt(Pos);
		if (!step) { return; }
		Step done = *step;
		if (IsDynamic()) { NoteCast({ done.Skill }, aNowMs); } // treat it as cast, or the plan would offer it again
		AdvanceTo(Pos + 1, aNowMs, false); // manual: not part of the fight report
		if (IsDynamic()) { AfterAdvance(done, aNowMs); }
	}

	void Engine::Back(uint64_t aNowMs)
	{
		if (IsDynamic()) { return; } // there is no fixed list to step back in
		if (Pos > 0) { Pos--; PrevPos = Pos > 0 ? (long long)Pos - 1 : -1; LastAdvance = aNowMs; }
	}
}
