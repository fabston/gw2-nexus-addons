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

			if (!ParseSteps(root.value("opener", json()), index, Opener, aError)) { return false; }
			if (!ParseSteps(root.value("loop", json()), index, Loop, aError)) { return false; }
			if (Opener.empty() && Loop.empty()) { aError = "rotation has no steps"; return false; }
		}
		catch (const std::exception& e)
		{
			aError = e.what();
			return false;
		}
		return true;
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
		Reset();
	}

	void Engine::Reset()
	{
		Pos = 0;
		LastAdvance = 0;
		WithDone.clear();
		LastAccept.assign(Rot ? Rot->Skills.size() : 0, 0);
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

	void Engine::AdvanceTo(size_t aNewPos, uint64_t aNowMs)
	{
		Pos = aNewPos;
		LastAdvance = aNowMs;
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
		// current step first, then the one just finished, then the upcoming one (pressed early)
		size_t candidates[3] = { Pos, Pos > 0 ? Pos - 1 : (size_t)-1, Pos + 1 };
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
		const std::vector<int>& skills = it->second;

		for (int offset = 0; offset <= Lookahead; offset++)
		{
			const Step* step = StepAt(Pos + offset);
			if (!step) { break; }
			if (!Contains(skills, step->Skill)) { continue; }
			const Skill& skill = Rot->Skills[step->Skill];
			if (skill.DetectMode == Detect::Key) { continue; }
			if (LastAccept[step->Skill] && aNowMs - LastAccept[step->Skill] < skill.DedupeMs) { return Match::Duplicate; }

			LastAccept[step->Skill] = aNowMs;
			AdvanceTo(Pos + offset + 1, aNowMs);
			return Match::Advanced;
		}

		return TickInstant(skills, false, aNowMs);
	}

	Match Engine::OnKey(const std::string& aSlot, uint64_t aNowMs)
	{
		if (!Rot || aSlot.empty()) { return Match::None; }

		// A key press is weaker evidence than a combat event (the skill may be on cooldown), so it may
		// only complete the current step, or the first required step after a run of optional ones.
		for (size_t p = Pos; p <= Pos + (size_t)Lookahead; p++)
		{
			const Step* step = StepAt(p);
			if (!step) { break; }
			const Skill& skill = Rot->Skills[step->Skill];
			if (skill.Slot == aSlot && skill.DetectMode != Detect::Combat)
			{
				if (LastAccept[step->Skill] && aNowMs - LastAccept[step->Skill] < skill.DedupeMs) { return Match::Duplicate; }
				LastAccept[step->Skill] = aNowMs;
				AdvanceTo(p + 1, aNowMs);
				return Match::Advanced;
			}
			if (!step->Optional) { break; }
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
		if (StepAt(Pos)) { AdvanceTo(Pos + 1, aNowMs); }
	}

	void Engine::Back(uint64_t aNowMs)
	{
		if (Pos > 0) { Pos--; LastAdvance = aNowMs; }
	}
}
