// Native tests for the rotation engine. Run with: make test
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "rotation.h"
#include "gamebinds.h"

static int Failures = 0;

#define CHECK(cond) \
	do { if (!(cond)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); Failures++; } } while (0)

static const rc::Skill& Current(const rc::Engine& aEngine)
{
	return aEngine.GetRotation()->Skills[aEngine.StepAt(aEngine.Position())->Skill];
}

int main(int argc, char** argv)
{
	if (argc < 2) { printf("usage: engine_test <rotation.json>\n"); return 2; }
	std::ifstream in(argv[1]);
	std::stringstream buffer;
	buffer << in.rdbuf();

	rc::Rotation rot;
	std::string  err;
	if (!rot.Parse(buffer.str(), err)) { printf("FAIL parse: %s\n", err.c_str()); return 1; }

	// "engine_test <file> --parse": only check that a rotation file loads and every step can be walked
	if (argc > 2 && std::string(argv[2]) == "--parse")
	{
		rc::Engine walk;
		walk.SetRotation(&rot);
		for (size_t i = 0; i < rot.Opener.size() + rot.Loop.size() * 2; i++)
		{
			if (!walk.StepAt(walk.Position())) { printf("FAIL %s: no step at %zu\n", argv[1], i); return 1; }
			walk.Skip(1000 + i);
		}
		printf("ok   %s  (%zu skills, %zu + %zu steps)\n", argv[1], rot.Skills.size(), rot.Opener.size(), rot.Loop.size());

		if (rot.HasDynamic())
		{
			// dynamic mode: play 60 steps by always doing what it suggests; it must never run dry or get stuck on one skill
			rc::Engine dyn;
			dyn.DynamicWanted = true; dyn.PrefightOpener = true;
			dyn.KeepAhead = 4; // as the addon runs it
			dyn.SetRotation(&rot);
			uint64_t now = 1000000;
			dyn.SmartRestart(now, true);
			std::string line;
			int same = 0, worst = 0, previous = -1;
			for (int i = 0; i < 60; i++)
			{
				const rc::Step* step = dyn.StepAt(dyn.Position());
				if (!step) { printf("FAIL %s: dynamic plan ran dry after %d steps\n", argv[1], i); return 1; }
				if (i < 26) { line += (i ? " " : "") + rot.Skills[step->Skill].Key; }
				bool filler = false; // auto attacks while everything recharges may repeat; anything else must not
				for (const auto& state : rot.Dyn) { filler |= state.second.Filler == step->Skill; }
				same = (step->Skill == previous && !filler) ? same + 1 : 0;
				if (same > worst) { worst = same; }
				previous = step->Skill;
				float cast = rot.Skills[step->Skill].Cast;
				now += (uint64_t)(dyn.Remaining(step->Skill, now) * 1000.0f); // wait if it is shown with a countdown
				now += (uint64_t)((cast > 0.1f ? cast : 0.1f) * 1000.0f);
				dyn.Skip(now);
			}
			printf("     dynamic: %s ...\n", line.c_str());
			if (worst >= 6) { printf("FAIL %s: dynamic mode suggested the same skill %d times in a row\n", argv[1], worst + 1); return 1; }
		}
		return 0;
	}

	CHECK(rot.Profession == 1);
	CHECK(rot.Specialization == 81);
	CHECK(rot.Opener.size() == 31);
	CHECK(rot.Loop.size() == 31);

	rc::Engine e;
	e.SetRotation(&rot);
	uint64_t t = 100000;

	// --- in-order casts advance one step each
	CHECK(Current(e).Key == "gs4");
	CHECK(e.OnCombat(9146, t) == rc::Match::Advanced);          // Symbol of Resolution
	CHECK(e.OnCombat(9146, t += 500) == rc::Match::None);       // symbol tick: not expected ahead, ignored
	CHECK(Current(e).Key == "gs3");
	CHECK(e.OnCombat(9080, t += 500) == rc::Match::Advanced);   // Leap of Faith
	CHECK(Current(e).Key == "gs2");

	// --- unrelated skill does nothing
	CHECK(e.OnCombat(123456, t += 100) == rc::Match::None);
	CHECK(Current(e).Key == "gs2");

	// --- instant pressed early (belongs to the gs2 step that is current)
	CHECK(e.OnCombat(76813, t += 100) == rc::Match::Instant);   // Effulgent Stance
	CHECK(e.IsWithDone(e.Position(), 0));
	CHECK(Current(e).Key == "gs2");

	CHECK(e.OnCombat(9081, t += 300) == rc::Match::Advanced);   // Whirling Wrath
	CHECK(e.OnCombat(9081, t += 300) == rc::Match::None);       // more hits of the same spin
	CHECK(Current(e).Key == "daring");

	// --- instant after its step finished still ticks (F1 belongs to the previous step)
	size_t gs2Pos = e.Position() - 1;
	CHECK(e.OnKey("f1", t += 100) == rc::Match::Instant);
	CHECK(e.IsWithDone(gs2Pos, 1));
	CHECK(e.OnKey("f1", t += 100) != rc::Match::Instant);       // not twice

	// --- opener: Daring Advance and Binding Blade
	CHECK(Current(e).Key == "daring");
	CHECK(e.OnCombat(77198, t += 300) == rc::Match::Advanced);  // Daring Advance (second ID)
	CHECK(e.OnCombat(9147, t += 600) == rc::Match::Advanced);   // Binding Blade
	CHECK(Current(e).Key == "enter");
	CHECK(e.OnKey("f4", t += 500) == rc::Match::Advanced);
	CHECK(Current(e).Key == "forge3");

	// --- combat event for the same Enter Forge right after the key press is a duplicate, not a second advance
	CHECK(e.OnCombat(77073, t += 200) != rc::Match::Advanced);
	CHECK(Current(e).Key == "forge3");

	// --- lookahead: skip optional Forge 3 by casting Gleaming Blade
	CHECK(e.OnCombat(76924, t += 500) == rc::Match::Advanced);
	CHECK(Current(e).Key == "forge4b");
	CHECK(e.OnCombat(77366, t += 500) == rc::Match::Advanced);  // Lucent Thrust
	CHECK(e.OnCombat(77339, t += 500) == rc::Match::Advanced);  // Dazzling Hammer
	CHECK(e.OnCombat(76910, t += 500) == rc::Match::Advanced);  // Shining Spin
	CHECK(Current(e).Key == "exit");

	// --- a key that is combat-only must not advance on key press
	CHECK(e.OnKey("w2", t += 100) == rc::Match::None);
	CHECK(Current(e).Key == "exit");

	// --- Exit Forge never reported; Whirling Wrath one step ahead resyncs
	CHECK(e.OnCombat(9081, t += 3000) == rc::Match::Advanced);
	CHECK(Current(e).Key == "gs4");
	CHECK(e.OnCombat(9146, t += 7000) == rc::Match::Advanced);
	CHECK(Current(e).Key == "swap");
	CHECK(e.OnCombat(rc::ID_WEAPON_SWAP, t += 500) == rc::Match::Advanced);

	// --- Hammer: Mighty Blow, Banish, Mighty Blow again (same skill twice in the window)
	CHECK(Current(e).Key == "ham2");
	CHECK(e.OnCombat(9194, t += 500) == rc::Match::Advanced);
	CHECK(e.OnCombat(9194, t += 100) == rc::Match::Duplicate);  // cast-start + hit of one cast
	CHECK(Current(e).Key == "ham4");
	CHECK(e.OnCombat(9124, t += 800) == rc::Match::Advanced);
	CHECK(e.OnCombat(53482, t += 900) == rc::Match::Advanced);  // Glacial Blow counts as Mighty Blow
	CHECK(Current(e).Key == "ham3");

	// --- manual controls
	e.Back(t);
	CHECK(Current(e).Key == "ham2");
	e.Skip(t);
	e.Skip(t);
	CHECK(Current(e).Key == "ham1a");

	// --- the loop wraps around and keeps going
	size_t start = e.Position();
	for (int i = 0; i < 100; i++) { e.Skip(t); }
	CHECK(e.Position() == start + 100);
	CHECK(e.StepAt(e.Position()) != nullptr);
	CHECK(!e.Finished());

	// --- reset returns to the first step
	e.Reset();
	CHECK(e.Position() == 0);
	CHECK(Current(e).Key == "gs4");

	// --- a far-away skill does not match (outside the catch-up window)
	CHECK(e.OnCombat(9124, t += 500) == rc::Match::None);       // Banish while on greatsword
	CHECK(e.Position() == 0);

	// --- in the loop the long-cooldown steps are optional: F4 skips straight past them to Enter Forge
	t += 120000; // long enough that every tracked cooldown has finished
	for (int i = 0; i < 31; i++) { e.Skip(t); }
	CHECK(e.Position() == 31);
	CHECK(Current(e).Key == "gs4");
	CHECK(e.OnCombat(9146, t += 9000) == rc::Match::Advanced);
	CHECK(e.OnCombat(9080, t += 600) == rc::Match::Advanced);
	CHECK(e.OnCombat(9081, t += 3000) == rc::Match::Advanced);
	CHECK(Current(e).Key == "daring");
	CHECK(e.StepAt(e.Position())->Optional);
	CHECK(e.OnKey("f4", t += 900) == rc::Match::Advanced);
	CHECK(Current(e).Key == "forge3");

	// --- cooldown estimates: an optional step is skipped while its skill recharges
	{
		rc::Engine s;
		s.SetRotation(&rot);
		uint64_t n = 500000;
		for (int i = 0; i < 31; i++) { s.Skip(n); }                 // into the loop
		CHECK(s.OnCombat(9146, n += 1000) == rc::Match::Advanced);  // gs4
		CHECK(s.OnCombat(9080, n += 1000) == rc::Match::Advanced);  // gs3
		CHECK(s.OnCombat(9081, n += 1000) == rc::Match::Advanced);  // gs2
		CHECK(Current(s).Key == "daring");                          // ready -> offered
		CHECK(s.OnCombat(76687, n += 1000) == rc::Match::Advanced); // Daring Advance, 60s base
		int daring = s.StepAt(s.Position() - 1)->Skill;
		CHECK(s.Remaining(daring, n + 10000) > 37.0f && s.Remaining(daring, n + 10000) < 39.0f); // 48s with alacrity
		CHECK(s.Remaining(daring, n + 49000) == 0.0f);
		CHECK(Current(s).Key == "gs5");
		CHECK(s.OnCombat(9147, n += 1000) == rc::Match::Advanced);  // Binding Blade, 25s base -> 20s
		CHECK(s.CurrentWeapon() == "gs");

		// next time around, 9s later: Daring Advance and Binding Blade (20s, 16 assumed) are both still recharging
		for (int i = 0; i < 26; i++) { s.Skip(n); }
		CHECK(s.Position() == 62);
		CHECK(s.OnCombat(9146, n += 9000) == rc::Match::Advanced);
		CHECK(s.OnCombat(9080, n += 1000) == rc::Match::Advanced);
		CHECK(s.OnCombat(9081, n += 1000) == rc::Match::Advanced);
		CHECK(Current(s).Key == "enter");                           // both optional steps skipped

		// --- weapon tracking and smart restart
		for (int i = 0; i < 9; i++) { s.Skip(n); }                  // ... up to the swap step
		CHECK(Current(s).Key == "swap");
		CHECK(s.OnKey("swap", n += 1000) == rc::Match::Advanced);
		CHECK(s.CurrentWeapon() == "hammer");
		CHECK(s.OnCombat(9194, n += 1000) == rc::Match::Advanced);  // Mighty Blow
		CHECK(s.Started());

		s.SmartRestart(n += 5000);                                  // target died while on hammer
		CHECK(Current(s).Key == "ham2");                            // restarts on the hammer block, not Greatsword 4
		CHECK(s.Position() == 31 + 15);
		CHECK(!s.Started());

		CHECK(s.OnCombat(rc::ID_WEAPON_SWAP, n += 5000) == rc::Match::None); // swapped outside the rotation
		CHECK(s.CurrentWeapon() == "gs");
		s.SmartRestart(n += 500);
		CHECK(s.Position() == 31);                                  // Greatsword block of the loop: elite still recharging
		CHECK(Current(s).Key == "gs4");

		s.SmartRestart(n += 120000);                                // everything ready again -> the full opener
		CHECK(s.Position() == 0);
	}

	// --- fight report, mistakes, learned cooldowns, never-detected skills
	{
		rc::Engine f;
		f.SetRotation(&rot);
		uint64_t n = 900000;
		CHECK(f.OnCombat(9146, n) == rc::Match::Advanced);          // gs4
		CHECK(f.OnCombat(9080, n += 1000) == rc::Match::Advanced);  // gs3
		CHECK(f.Stats().Steps == 2 && f.Stats().InOrder == 2 && f.Stats().Streak == 2);
		CHECK(f.LastMistake().Skill == -1);

		// Whirling Wrath is skipped: the player goes straight to Daring Advance
		CHECK(f.OnCombat(76687, n += 4000) == rc::Match::Advanced);
		CHECK(f.Stats().SkippedRequired == 1 && f.Stats().Streak == 0 && f.Stats().BestStreak == 2);
		CHECK(f.LastMistake().Skill >= 0 && rot.Skills[f.LastMistake().Skill].Key == "gs2");
		CHECK(f.Stats().LongestGapMs == 4000 && rot.Skills[f.Stats().LongestGapSkill].Key == "daring");

		// the gs2 step had three instants and gs5 had one; none were pressed and none were recharging
		CHECK(f.Stats().InstantsMissed == 3);
		CHECK(f.OnCombat(9147, n += 1000) == rc::Match::Advanced);  // gs5
		CHECK(f.OnCombat(77073, n += 1000) == rc::Match::Advanced); // enter
		CHECK(f.Stats().InstantsMissed == 4 && f.Stats().InstantsDone == 0);

		rc::FightStats report = f.TakeStats();
		CHECK(report.Steps == 5 && report.InOrder == 4);
		CHECK(f.Stats().Steps == 0);

		// asked for three times and never seen at all -> flagged
		CHECK(f.NeverDetected().empty());
		for (int round = 0; round < 3; round++)
		{
			f.Reset();
			f.OnCombat(9146, n += 20000);
			f.OnCombat(9080, n += 1000);
			f.OnCombat(76687, n += 70000);                           // skips gs2 again
			f.OnCombat(9147, n += 1000);
			f.OnCombat(77073, n += 1000);
		}
		bool flagged = false;
		for (int skill : f.NeverDetected()) { flagged |= rot.Skills[skill].Key == "gs2"; }
		CHECK(flagged);

		// learned cooldown: Daring Advance is 60s base (48s assumed). Two casts 44s apart prove it is at most 44s.
		// A longer gap proves nothing (the player may simply have waited), so it never raises the estimate.
		rc::Engine c;
		c.SetRotation(&rot);
		int daring = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "daring") { daring = (int)i; } }
		CHECK(c.EffectiveCooldown(daring) == 48.0f);
		c.OnCombat(76687, 1000000);
		c.OnCombat(76687, 1044000);
		CHECK(c.EffectiveCooldown(daring) == 44.0f);
		c.OnCombat(76687, 1044000 + 200000);                        // sat unused for ages: teaches nothing
		CHECK(c.EffectiveCooldown(daring) == 44.0f);
		c.OnCombat(76687, 1244000 + 47000);                         // 47s apart: slower than the estimate, no change
		CHECK(c.EffectiveCooldown(daring) == 44.0f);
		c.OnCombat(76687, 1291000 + 10000);                         // 10s later: a reset, not a recharge
		CHECK(c.EffectiveCooldown(daring) == 44.0f);

		// which skill a key press is expected to be, for learning IDs
		rc::Engine k;
		k.SetRotation(&rot);
		CHECK(rot.Skills[k.ExpectedSkillForSlot("w4")].Key == "gs4");
		CHECK(k.ExpectedSkillForSlot("w5") == -1);
		CHECK(k.IsKnownId(9146) && !k.IsKnownId(424242));
	}

	// --- the "step you just did" only exists after a real step
	{
		rc::Engine v;
		v.SetRotation(&rot);
		CHECK(v.PreviousPosition() == -1);
		v.OnCombat(9146, 3000000);
		CHECK(v.PreviousPosition() == 0);
		for (int i = 0; i < 30; i++) { v.Skip(3000000); }      // now at the start of the loop
		v.SmartRestart(3000000 + 500000);
		CHECK(v.PreviousPosition() == -1);                     // restart: no leftover "Swap" in front of Greatsword 4
		CHECK(rot.Opener[5].LineEnd && rot.Opener[14].LineEnd && !rot.Opener[0].LineEnd);
	}

	// --- recharging skills are skipped, resets make them ready, and a fight's end goes back to the top
	{
		rc::Engine q;
		q.SetRotation(&rot);
		uint64_t n = 7000000;
		for (int i = 0; i < 15; i++) { q.Skip(n); }                 // start of the hammer line
		CHECK(Current(q).Key == "ham2");
		CHECK(q.OnCombat(9194, n += 1000) == rc::Match::Advanced);  // Mighty Blow, 4s base
		CHECK(Current(q).Key == "ham4");
		CHECK(q.OnCombat(9124, n += 800) == rc::Match::Advanced);   // Banish resets Mighty Blow
		CHECK(Current(q).Key == "ham2");                            // ... so it is offered again, not skipped
		CHECK(q.OnCombat(9194, n += 900) == rc::Match::Advanced);
		CHECK(Current(q).Key == "ham3");
		CHECK(q.CurrentWeapon() == "hammer");

		// fight ends while holding the hammer: back to the very first step
		q.SmartRestart(n += 6000, true);
		CHECK(q.Position() == 0);
		CHECK(Current(q).Key == "gs4");
		CHECK(q.CurrentWeapon() == "hammer");                       // the overlay uses this to say "swap first"

		// Symbol of Resolution was just used (12s base, 9.6s assumed): a restart moves past it to Leap of Faith
		rc::Engine w;
		w.SetRotation(&rot);
		CHECK(w.OnCombat(9146, n += 1000) == rc::Match::Advanced);
		w.SmartRestart(n += 2000);
		CHECK(Current(w).Key == "gs3");
		w.SmartRestart(n += 9000);                                  // ready again
		CHECK(Current(w).Key == "gs4");

		w.SkipRecharging = false;                                   // the player can turn this off
		CHECK(w.OnCombat(9146, n += 1000) == rc::Match::Advanced);
		w.SmartRestart(n += 2000);
		CHECK(Current(w).Key == "gs4");
	}

	// --- F skills and utilities recharge from their key press even when the rotation is not asking for them
	{
		rc::Engine g;
		g.SetRotation(&rot);
		int f1 = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "f1") { f1 = (int)i; } }
		uint64_t n = 9000000;
		CHECK(g.Remaining(f1, n) == 0.0f);
		g.OnKey("f1", n);                                           // pressed at Greatsword 4, nowhere near its step
		CHECK(g.Remaining(f1, n + 1000) > 14.0f);                   // 20s base, 16s assumed
		g.OnKey("f1", n + 5000);                                    // mashing it while it recharges changes nothing
		CHECK(g.Remaining(f1, n + 6000) > 9.0f && g.Remaining(f1, n + 6000) < 11.0f);
		CHECK(g.Remaining(f1, n + 17000) == 0.0f);
	}

	// --- once the game is seen to report a skill after its key, only key + report counts as a cast
	{
		rc::Engine h;
		h.SetRotation(&rot);
		int f1 = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "f1") { f1 = (int)i; } }
		uint64_t n = 11000000;

		h.OnKey("f1", n);                                           // first press: nothing known yet, the key counts
		CHECK(h.Remaining(f1, n + 100) > 15.0f);
		CHECK(!h.IsEventConfirmed(f1));
		h.OnCombat(78837, n + 200);                                 // ... and the game reports Radiant Justice
		CHECK(h.IsEventConfirmed(f1));

		n += 30000;                                                 // ready again
		h.OnCombat(78837, n);                                       // a passive effect with the same name, no key press
		CHECK(h.Remaining(f1, n + 100) == 0.0f);                    // ... is not a cast

		h.OnKey("f1", n += 1000);                                   // pressed while stunned: no report follows
		CHECK(h.Remaining(f1, n + 100) == 0.0f);                    // ... so it is still ready
		h.SettleSkips(n += 3000);                                   // the press expires unanswered

		h.OnKey("f1", n += 1000);                                   // pressed for real
		h.OnCombat(78837, n + 150);
		CHECK(h.Remaining(f1, n + 1000) > 14.0f);

		// the reports stop coming (three presses in a row unanswered): fall back to trusting the key
		for (int i = 0; i < 3; i++) { h.OnKey("f1", n += 30000); h.SettleSkips(n += 3000); }
		CHECK(!h.IsEventConfirmed(f1));
		h.OnKey("f1", n += 30000);
		CHECK(h.Remaining(f1, n + 100) > 10.0f);

		// learned recharge can be saved and restored
		h.SetLearnedCooldown(f1, 17.5f);                            // stored without alacrity; the live factor (0.8 here) goes on top
		CHECK(h.LearnedCooldown(f1) == 17.5f && h.EffectiveCooldown(f1) == 14.0f);
	}

	// --- found in a real play log -------------------------------------------------------------------
	{
		// Forge entered without casting Greatsword 5 first: the F4 key is the only sign of Enter Forge,
		// so it must still be recognised one step ahead.
		rc::Engine a;
		a.SetRotation(&rot);
		uint64_t n = 13000000;
		a.OnCombat(9146, n); a.OnCombat(9080, n += 1000); a.OnCombat(9081, n += 1000);
		a.OnKey("elite", n += 2000);
		CHECK(Current(a).Key == "gs5");
		CHECK(a.OnKey("f4", n += 3000) == rc::Match::Advanced);
		CHECK(Current(a).Key == "forge3");
		CHECK(a.Stats().SkippedRequired == 1);

		// Daring Advance is recharging, so its step is skipped after Whirling Wrath. Effulgent Stance, F1 and F2
		// still belong to Whirling Wrath and must tick when pressed.
		rc::Engine b;
		b.SetRotation(&rot);
		n = 14000000;
		b.OnCombat(76687, n);                                       // Daring Advance used a moment ago
		b.Reset();
		b.OnCombat(9146, n += 20000); b.OnCombat(9080, n += 1000);
		CHECK(b.OnCombat(9081, n += 1000) == rc::Match::Advanced);  // Whirling Wrath
		CHECK(Current(b).Key == "gs5");                             // daring skipped
		CHECK(b.OnKey("util3", n += 300) == rc::Match::Instant);    // Effulgent Stance (file default slot)
		CHECK(b.OnKey("f1", n += 300) == rc::Match::Instant);
		CHECK(b.OnKey("f2", n += 300) == rc::Match::Instant);
	}

	// --- dynamic mode on the greatsword / hammer build ----------------------------------------------
	{
		auto planned = [&](const rc::Engine& aEngine, size_t aCount)
		{
			std::string out;
			for (size_t i = 0; i < aCount; i++)
			{
				const rc::Step* step = aEngine.StepAt(aEngine.Position() + i);
				if (!step) { break; }
				out += (i ? " " : "") + rot.Skills[step->Skill].Key;
			}
			return out;
		};
		auto show = [&](const char* aTag, const rc::Engine& aEngine) { printf("%-30s [%s] %s\n", aTag, aEngine.DynamicState().c_str(), planned(aEngine, 12).c_str()); };

		rc::Engine d;
		d.DynamicWanted = true; d.PrefightOpener = true;
		d.SetRotation(&rot);
		CHECK(d.IsDynamic());
		uint64_t n = 20000000;
		d.SmartRestart(n, true);

		// At rest: enter the Forge before the pull. A player who just starts on greatsword is followed instead.
		CHECK(d.DynamicState() == "prefight");
		CHECK(Current(d).Key == "enter");
		show("hammer build, at rest", d);
		CHECK(d.OnCombat(9146, n += 500) == rc::Match::Advanced);    // Symbol of Resolution: started on greatsword
		CHECK(d.DynamicState() == "gs");
		CHECK(planned(d, 5) == "gs2 gs3 gs5 daring enter");
		CHECK(d.OnCombat(9080, n += 1000) == rc::Match::Advanced);   // Leap of Faith first: accepted, one step ahead
		CHECK(d.OnCombat(9081, n += 1000) == rc::Match::Advanced);   // Whirling Wrath
		CHECK(Current(d).Key == "gs5");
		CHECK(d.StepAt(d.PreviousPosition()) && rot.Skills[d.StepAt(d.PreviousPosition())->Skill].Key == "gs2");

		// The Enter Forge tile carries the detonator: Piercing Stance.
		{
			bool found = false;
			for (size_t i = 0; i < 6 && !found; i++)
			{
				const rc::Step* st = d.StepAt(d.Position() + i);
				if (!st || rot.Skills[st->Skill].Key != "enter") { continue; }
				for (int w : st->With) { found |= rot.Skills[w].Key == "piercing"; }
			}
			CHECK(found);
		}

		// The player skips the elite and Greatsword 5 and goes straight into the Forge: Staff, Blade and its second
		// half, hammer and its second half, out. No Glaring Burst filler.
		CHECK(d.OnKey("f4", n += 1500) == rc::Match::Advanced);
		CHECK(d.DynamicState() == "forge");
		show("forge visit", d);
		CHECK(planned(d, 6) == "forge3 forge4a forge4b forge2a forge2b exit");
		CHECK(d.OnCombat(76708, n += 800) == rc::Match::Advanced);   // Luminous Staff
		CHECK(d.OnCombat(76924, n += 800) == rc::Match::Advanced);   // Gleaming Blade
		CHECK(Current(d).Key == "forge4b");
		CHECK(d.OnCombat(77366, n += 600) == rc::Match::Advanced);   // Lucent Thrust
		CHECK(d.OnCombat(77339, n += 800) == rc::Match::Advanced);   // Dazzling Hammer
		CHECK(Current(d).Key == "forge2b");
		CHECK(d.OnCombat(76910, n += 500) == rc::Match::Advanced);   // Shining Spin
		CHECK(Current(d).Key == "exit");
		CHECK(d.OnKey("f4", n += 600) == rc::Match::Advanced);
		CHECK(d.DynamicState() == "gs");
		show("back from the forge", d);

		// Back on greatsword: what is ready, including the two long cooldowns never used, then the swap.
		CHECK(planned(d, 6) == "gs4 gs2 gs3 gs5 daring swap");

		// The player never presses Greatsword 5 or the elite. After being passed over twice they stop being
		// suggested, so they cannot keep the swap from coming up.
		d.OnCombat(9146, n += 600); d.OnCombat(9081, n += 600); d.OnCombat(9080, n += 900);
		CHECK(Current(d).Key == "gs5");
		d.OnCombat(9137, n += 700);                                  // auto attacks instead
		d.OnCombat(9137, n += 700);
		CHECK(Current(d).Key != "gs5");
		d.OnCombat(9137, n += 700);
		d.OnCombat(9137, n += 700);
		show("gs5 and elite passed over", d);
		CHECK(Current(d).Key == "swap");

		// Weapon swap moves to the Hammer priorities; Banish resets Mighty Blow.
		CHECK(d.OnKey("swap", n += 300) == rc::Match::Advanced);
		CHECK(d.DynamicState() == "hammer");
		CHECK(Current(d).Key == "ham2");
		CHECK(d.OnCombat(9194, n += 600) == rc::Match::Advanced);
		CHECK(Current(d).Key == "ham4");
		CHECK(d.OnCombat(9124, n += 800) == rc::Match::Advanced);
		CHECK(Current(d).Key == "ham2");
		CHECK(d.OnCombat(9194, n += 700) == rc::Match::Advanced);
		CHECK(Current(d).Key == "ham3");
		CHECK(d.OnCombat(9260, n += 800) == rc::Match::Advanced);
		show("hammer after its skills", d);

		// Into the Forge again from the hammer a few seconds later: the Staff and Blade are still recharging, so
		// it is hammer, hammer, out.
		for (int i = 0; i < 8 && Current(d).Key != "enter"; i++) { d.OnCombat(9159, n += 700); }
		CHECK(Current(d).Key == "enter");
		CHECK(d.OnKey("f4", n += 300) == rc::Match::Advanced);
		show("forge again", d);
		CHECK(Current(d).Key == "forge2a" || Current(d).Key == "forge3");

		// End of the fight: back to the start.
		d.SmartRestart(n += 60000, true);
		CHECK(d.DynamicState() == "prefight");
		CHECK(d.PreviousPosition() == -1);

		// With the fixed list selected instead, the same rotation still follows the opener.
		rc::Engine fixed;
		fixed.SetRotation(&rot);
		CHECK(!fixed.IsDynamic());
		CHECK(Current(fixed).Key == "gs4");
	}

	// --- Enter Radiant Forge: 5s after a one-weapon visit, 10s after more (x0.8 assumed alacrity)
	{
		int enter = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "enter") { enter = (int)i; } }
		rc::Engine v;
		v.DynamicWanted = true; v.PrefightOpener = true;
		v.SetRotation(&rot);
		uint64_t n = 30000000;
		v.SmartRestart(n, true);
		v.OnKey("f4", n += 1000);                                    // in
		v.OnCombat(77339, n += 600);                                 // Dazzling Hammer only
		v.OnCombat(76910, n += 500);
		v.OnKey("f4", n += 1500);                                    // out
		CHECK(v.DynamicState() == "gs");
		CHECK(v.Remaining(enter, n + 1000) > 2.9f && v.Remaining(enter, n + 1000) < 3.1f);   // 5 x 0.8 = 4s

		v.OnKey("f4", n += 6000);                                    // in again
		v.OnCombat(76708, n += 600);                                 // staff
		v.OnCombat(76924, n += 800);                                 // sword
		v.OnCombat(77339, n += 2000);                                // hammer
		v.OnKey("f4", n += 1500);
		CHECK(v.Remaining(enter, n + 1000) > 6.9f && v.Remaining(enter, n + 1000) < 7.1f);   // 10 x 0.8 = 8s
	}

	// --- found in a 0.5.2 play log ---------------------------------------------------------------------
	{
		rc::Engine z;
		z.DynamicWanted = true; z.PrefightOpener = true;
		z.SetRotation(&rot);
		uint64_t n = 40000000;
		z.SmartRestart(n, true);
		int f1 = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "f1") { f1 = (int)i; } }

		// Leap of Faith more than six seconds after the symbol is still a normal step, not ignored.
		CHECK(z.OnCombat(9146, n += 500) == rc::Match::Advanced);
		CHECK(z.OnCombat(9081, n += 4000) == rc::Match::Advanced);
		CHECK(z.OnCombat(9080, n += 3000) == rc::Match::Advanced);

		// Swapping to the Hammer when the overlay did not ask, then hitting with it: the stance follows.
		z.OnKey("swap", n += 500);
		CHECK(z.DynamicState() == "hammer");
		CHECK(z.OnCombat(9194, n += 600) == rc::Match::Advanced);   // Mighty Blow

		// Radiant Justice comes back when the target dies (Renewed Justice).
		z.OnKey("f1", n += 500);
		CHECK(z.Remaining(f1, n + 1000) > 10.0f);
		z.OnKill(n += 1500);
		CHECK(z.Remaining(f1, n) == 0.0f);

		// Instants ride along on the current step only.
		const rc::Step* now = z.StepAt(z.Position());
		const rc::Step* next = z.StepAt(z.Position() + 1);
		CHECK(now && !now->With.empty());
		CHECK(next && next->With.size() == next->WeaveFrom);
	}

	// --- spear / greatsword build: the MetaBattle rules ---------------------------------------------
	if (argc > 2 && std::string(argv[2]).find(".json") != std::string::npos)
	{
		std::ifstream spearFile(argv[2]);
		std::stringstream spearText;
		spearText << spearFile.rdbuf();
		rc::Rotation spear;
		CHECK(spear.Parse(spearText.str(), err));
		auto key = [&](const rc::Engine& aEngine, size_t aAhead) { const rc::Step* st = aEngine.StepAt(aEngine.Position() + aAhead); return st ? spear.Skills[st->Skill].Key : std::string("-"); };
		auto hasWith = [&](const rc::Step* aStep, const char* aKey)
		{
			for (int w : aStep->With) { if (spear.Skills[w].Key == aKey) { return true; } }
			return false;
		};

		// Opener as the guides have it: already in the Forge.
		rc::Engine o;
		o.DynamicWanted = true; o.PrefightOpener = true;
		o.SetRotation(&spear);
		uint64_t n = 50000000;
		o.SmartRestart(n, true);
		CHECK(o.DynamicState() == "prefight");
		CHECK(key(o, 0) == "enter");
		CHECK(o.OnKey("f4", n += 1000) == rc::Match::Advanced);      // entered before the pull
		CHECK(o.DynamicState() == "forge_open");
		CHECK(key(o, 0) == "daring" && key(o, 1) == "forge3" && key(o, 2) == "forge2a" && key(o, 4) == "exit" && key(o, 5) == "spear5");
		CHECK(hasWith(o.StepAt(o.Position() + 1), "piercing"));      // Piercing Stance with the Staff

		// A player who did not pre-enter and simply starts on spear is followed.
		rc::Engine p2;
		p2.DynamicWanted = true; p2.PrefightOpener = true;
		p2.SetRotation(&spear);
		p2.SmartRestart(n, true);
		CHECK(p2.OnCombat(72978, n += 500) == rc::Match::Advanced);  // Gleaming Disc
		CHECK(p2.DynamicState() == "spear");
		CHECK(key(p2, 0) == "spear2");

		// Long visit from spear, back out: F1 / F2 / Effulgent Stance are held until the Leap of Faith on greatsword.
		p2.OnCombat(72940, n += 1000);                               // Helio Rush
		p2.OnKey("f4", n += 1500);
		CHECK(p2.DynamicState() == "forge_long");
		p2.OnCombat(77339, n += 600); p2.OnCombat(76910, n += 500);
		p2.OnCombat(76708, n += 3500);                               // Luminous Staff (bursts skipped)
		p2.OnCombat(76924, n += 800); p2.OnCombat(77366, n += 600);
		p2.OnCombat(77339, n += 3000); p2.OnCombat(76910, n += 500);
		p2.OnKey("f4", n += 600);                                    // out, onto spear
		CHECK(p2.DynamicState() == "spear");
		CHECK(key(p2, 0) == "spear5");
		CHECK(p2.StepAt(p2.Position())->With.empty());               // held
		p2.OnCombat(73132, n += 600);                                // Symbol of Luminance
		p2.OnKey("swap", n += 3000);
		CHECK(p2.DynamicState() == "gs");
		CHECK(p2.StepAt(p2.Position())->With.empty());               // still held on greatsword
		p2.OnCombat(9146, n += 500); p2.OnCombat(9081, n += 800);
		p2.OnCombat(9080, n += 1200);                                // Leap of Faith: the hold ends
		CHECK(!p2.StepAt(p2.Position())->With.empty());

		// A weave hold lapses by itself if the Leap never comes (target died, player stayed on spear).
		{
			rc::Engine h;
			h.DynamicWanted = true; h.PrefightOpener = true;
			h.SetRotation(&spear);
			uint64_t m = 60000000;
			h.SmartRestart(m, true);
			h.OnCombat(72978, m += 500);
			h.OnKey("f4", m += 2000);
			h.OnCombat(77339, m += 600); h.OnCombat(76910, m += 500);
			h.OnKey("f4", m += 600);
			h.SettleSkips(m += 300);
			CHECK(h.StepAt(h.Position())->With.empty());
			h.SettleSkips(m += 13000);
			CHECK(!h.StepAt(h.Position())->With.empty());
		}

		// F4 pressed on greatsword when the overlay did not ask: still the short visit, not the long one.
		{
			rc::Engine g;
			g.DynamicWanted = true; g.PrefightOpener = true;
			g.SetRotation(&spear);
			uint64_t m = 70000000;
			g.SmartRestart(m, true);
			g.OnCombat(9146, m += 500);                              // a greatsword skill: the player is on greatsword
			CHECK(g.DynamicState() == "gs");
			g.OnKey("f4", m += 400);
			CHECK(g.DynamicState() == "forge_short");
		}

		// From a play log: Solar Storm is thrown, weapon swap is pressed, and the storm lands half a second later.
		// The player is on greatsword, not back on spear.
		{
			rc::Engine w;
			w.DynamicWanted = true; w.PrefightOpener = true;
			w.SetRotation(&spear);
			uint64_t m = 90000000;
			w.SmartRestart(m, true);
			w.OnCombat(72978, m += 500);                             // spear
			CHECK(w.DynamicState() == "spear");
			w.OnKey("swap", m += 3000);
			CHECK(w.DynamicState() == "gs");
			w.OnCombat(73094, m += 500);                             // Solar Storm lands
			CHECK(w.DynamicState() == "gs");
			CHECK(spear.Skills[w.StepAt(w.Position())->Skill].Key == "gs4");

			// ... and the next fight starts from the weapon in hand: out of the pre-pull Forge onto greatsword.
			w.SmartRestart(m += 30000, true);
			CHECK(w.DynamicState() == "prefight");
			w.OnKey("f4", m += 1000);
			w.OnCombat(77339, m += 800); w.OnCombat(76910, m += 500);
			w.OnKey("f4", m += 800);
			CHECK(w.DynamicState() == "gs");

			// swapping back to spear before a pull is followed too
			w.SmartRestart(m += 30000, true);
			w.OnSwapOutOfCombat(m += 1000);
			CHECK(w.CurrentWeapon() == "spear");
			w.OnKey("f4", m += 1000);
			w.OnCombat(77339, m += 800); w.OnCombat(76910, m += 500);
			w.OnKey("f4", m += 800);
			CHECK(w.DynamicState() == "spear");
		}

		// The Enter Forge tile on greatsword carries the detonator: Piercing Stance, or F3 when it has no charge.
		bool found = false;
		for (size_t i = 0; i < 8 && !found; i++)
		{
			const rc::Step* st = p2.StepAt(p2.Position() + i);
			if (st && spear.Skills[st->Skill].Key == "enter") { found = hasWith(st, "piercing") || hasWith(st, "f3"); }
		}
		CHECK(found);
	}

	// --- ammunition: Piercing Stance has two charges of 25s each (20s at this engine's default 0.8 scale),
	//     one second between uses
	{
		rc::Engine am;
		am.DynamicWanted = true; am.PrefightOpener = true;
		am.SetRotation(&rot);
		int piercing = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "piercing") { piercing = (int)i; } }
		uint64_t n = 80000000;
		am.SmartRestart(n, true);
		CHECK(am.Remaining(piercing, n) == 0.0f);
		am.OnCombat(77078, n);                                        // first charge
		CHECK(am.Remaining(piercing, n + 500) > 0.4f && am.Remaining(piercing, n + 500) < 0.6f);   // only the 1s gap
		CHECK(am.Remaining(piercing, n + 1500) == 0.0f);              // second charge is there
		am.OnCombat(77078, n + 2000);                                 // second charge
		CHECK(am.Remaining(piercing, n + 3000) > 16.5f && am.Remaining(piercing, n + 3000) < 17.5f); // first is back 20s after the first use
		CHECK(am.Remaining(piercing, n + 26000) == 0.0f);
		am.OnCombat(77078, n + 26000);                                // used again at once
		float left = am.Remaining(piercing, n + 27500);               // the second charge only started recharging at 20s
		CHECK(left > 12.0f && left < 13.0f);
	}

	// --- cast starts reported separately (RealTime API): a later hit confirms, a refused cast is taken back
	{
		rc::Engine r;
		r.SetRotation(&rot);
		int gs4 = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "gs4") { gs4 = (int)i; } }
		uint64_t n = 95000000;
		CHECK(r.OnCombat(9146, n) == rc::Match::Advanced);            // cast start
		CHECK(r.OnCombat(9146, n + 1300, true) == rc::Match::Duplicate); // its hit, 1.3s later: no second step
		CHECK(Current(r).Key == "gs3");
		CHECK(r.OnCombat(9080, n + 2000, true) == rc::Match::Advanced);  // a hit with no start seen: still counts

		// out of range: the press is not a cast
		rc::Engine c;
		c.SetRotation(&rot);
		c.OnCombat(9146, n);
		CHECK(c.Remaining(gs4, n + 500) > 5.0f);
		CHECK(c.CancelCast(9146, n + 400));
		CHECK(c.Remaining(gs4, n + 500) == 0.0f);

		// alacrity seen or gone changes every estimate at once, learned or not
		c.OnCombat(9146, n + 1000);
		float withAlacrity = c.Remaining(gs4, n + 2000);
		c.CooldownScale = 1.0f;
		CHECK(c.Remaining(gs4, n + 2000) > withAlacrity + 1.5f);
	}

	// --- without the pre-fight opener a fight starts on the weapon
	{
		rc::Engine s0;
		s0.DynamicWanted = true;
		s0.SetRotation(&rot);
		s0.SmartRestart(96000000, true);
		CHECK(s0.DynamicState() == "gs");
		CHECK(Current(s0).Key == "gs4");
	}

	// --- from a 0.5.7 play log: the elite is counted by its key, then its hit lands 1.5s later while the
	//     rotation has already moved on. That hit is a confirmation, not a second step.
	{
		rc::Engine e2;
		e2.DynamicWanted = true;
		e2.SetRotation(&rot);
		uint64_t n = 97000000;
		e2.SmartRestart(n, true);
		e2.OnCombat(9146, n += 500); e2.OnCombat(9081, n += 1000); e2.OnCombat(9080, n += 1000); e2.OnCombat(9147, n += 1000);
		CHECK(Current(e2).Key == "daring");
		CHECK(e2.OnKey("elite", n += 400) == rc::Match::Advanced);
		int steps = e2.Stats().Steps;
		CHECK(e2.OnCombat(76687, n += 1500) == rc::Match::Duplicate);
		CHECK(e2.Stats().Steps == steps);
	}

	// --- from a 0.5.12 play log
	{
		// In the Forge, one Whirling Wrath event arrives. The overlay must not jump to greatsword skills for it.
		rc::Engine f;
		f.DynamicWanted = true;
		f.SetRotation(&rot);
		uint64_t n = 98000000;
		f.SmartRestart(n, true);
		f.OnCombat(9146, n += 500);
		f.OnKey("f4", n += 3000);
		CHECK(f.DynamicState() == "forge");
		f.OnCombat(76708, n += 1600);                                // Luminous Staff
		f.OnCombat(9081, n += 1400);                                 // a stray Whirling Wrath
		CHECK(f.DynamicState() == "forge");
		CHECK(Current(f).Key == "forge4a");
		f.OnCombat(76924, n += 800);                                 // Gleaming Blade: still in the Forge
		CHECK(f.DynamicState() == "forge");
		// ... but two greatsword skills in a row do mean the player is out (the Forge ran out, say)
		f.OnCombat(9146, n += 9000); f.OnCombat(9080, n += 900);
		CHECK(f.DynamicState() == "gs");

		// Effulgent Stance is confirmed by the game. Pressing E ticks it off; the hit that follows must start its
		// recharge, or it would be asked for again four seconds later.
		rc::Engine g;
		g.DynamicWanted = true;
		g.SetRotation(&rot);
		int effulgent = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "effulgent") { effulgent = (int)i; } }
		uint64_t m = 99000000;
		g.SmartRestart(m, true);
		g.OnKey("util3", m += 500); g.OnCombat(76813, m += 300);     // first use: now known to be confirmed
		CHECK(g.IsEventConfirmed(effulgent));
		m += 30000;
		g.SettleSkips(m);                                            // the overlay refreshes every frame
		CHECK(g.Remaining(effulgent, m) == 0.0f);
		CHECK(g.OnKey("util3", m += 500) == rc::Match::Instant);     // pressed again
		g.OnCombat(76813, m += 300);                                 // the game reports it
		CHECK(g.Remaining(effulgent, m + 3000) > 10.0f);             // recharging, not "ready"
		const rc::Step* now = g.StepAt(g.Position());
		bool asked = false;
		for (int w : now->With) { asked |= w == effulgent; }
		CHECK(!asked);
	}

	// --- the kept queue: what is shown as next is what comes next
	{
		// Play 80 steps slower than the plan assumes (as a person does), always doing what is suggested. The real
		// skills shown after the current one must then come up in exactly that order. Auto attacks in between are
		// timing guesses and may come and go.
		auto isFiller = [&](int aSkill)
		{
			bool filler = false;
			for (const auto& state : rot.Dyn) { filler |= state.second.Filler == aSkill; }
			return filler;
		};
		auto reshuffles = [&](int aKeep, float aPace)
		{
			rc::Engine q;
			q.DynamicWanted = true;
			q.KeepAhead     = aKeep;
			q.SetRotation(&rot);
			uint64_t n = 120000000;
			q.SmartRestart(n, true);
			int changed = 0;
			for (int i = 0; i < 80; i++)
			{
				const rc::Step* head = q.StepAt(q.Position());
				if (!head) { return 999; }
				std::vector<int> shown;
				for (size_t k = 1; k <= 3; k++)
				{
					const rc::Step* st = q.StepAt(q.Position() + k);
					if (st && !isFiller(st->Skill)) { shown.push_back(st->Skill); }
				}
				float cast = rot.Skills[head->Skill].Cast;
				n += (uint64_t)(q.Remaining(head->Skill, n) * 1000.0f);
				n += (uint64_t)((cast > 0.3f ? cast : 0.3f) * aPace * 1000.0f);
				q.Skip(n);
				q.SettleSkips(n + 250);
				std::vector<int> real;
				for (size_t k = 0; k < 8; k++)
				{
					const rc::Step* st = q.StepAt(q.Position() + k);
					if (st && !isFiller(st->Skill)) { real.push_back(st->Skill); }
				}
				bool same = real.size() >= shown.size();
				for (size_t k = 0; same && k < shown.size(); k++) { same = real[k] == shown[k]; }
				if (!same)
				{
					changed++;
					if (getenv("RC_QUEUE_DEBUG"))
					{
						printf("       keep %d pace %.1f step %d shown:", aKeep, aPace, i);
						for (int v : shown) { printf(" %s", rot.Skills[v].Key.c_str()); }
						printf("  now:");
						for (int v : real) { printf(" %s", rot.Skills[v].Key.c_str()); }
						printf("\n");
					}
				}
			}
			return changed;
		};
		int loose = reshuffles(0, 1.6f), kept = reshuffles(4, 1.6f);
		printf("     preview reordered over 80 slow steps: %d times without the kept queue, %d with\n", loose, kept);
		CHECK(kept == 0);
		CHECK(reshuffles(4, 1.0f) == 0);
		CHECK(reshuffles(4, 2.5f) == 0);
	}

	// --- the key of the skill being asked for moves the queue on at once
	{
		rc::Engine k;
		k.DynamicWanted = true; k.KeyLead = true; k.KeepAhead = 4;
		k.SetRotation(&rot);
		uint64_t n = 130000000;
		k.SmartRestart(n, true);
		k.OnCombat(9146, n += 500);                                  // Symbol of Resolution
		k.OnKey("f4", n += 3000);
		CHECK(k.DynamicState() == "forge");
		CHECK(Current(k).Key == "forge3");
		CHECK(k.OnKey("w3", n += 400) == rc::Match::Advanced);       // 3 pressed: on to 4 now, not when the staff lands
		CHECK(Current(k).Key == "forge4a");
		k.OnKey("w3", n += 100);                                     // pressing it again changes nothing
		CHECK(Current(k).Key == "forge4a");
		CHECK(k.OnCombat(76708, n += 1400) == rc::Match::Duplicate); // the staff lands: confirms, does not move on again
		CHECK(Current(k).Key == "forge4a");
		k.OnCombat(76708, n += 1000);                                // and its later ticks change nothing
		CHECK(Current(k).Key == "forge4a");
		CHECK(k.OnKey("w4", n += 100) == rc::Match::Advanced);
		CHECK(Current(k).Key == "forge4b");
		k.OnKey("w4", n += 200);                                     // the same key again right away: held or mashed, not the flip
		CHECK(Current(k).Key == "forge4b");
		k.OnCombat(76924, n += 300);
		CHECK(Current(k).Key == "forge4b");
		CHECK(k.OnKey("w4", n += 300) == rc::Match::Advanced);       // the second press of 4
		CHECK(Current(k).Key == "forge2a");
		k.OnCombat(77366, n += 400);
		CHECK(Current(k).Key == "forge2a");

		// a press that nothing follows (out of range, interrupted) is taken back
		CHECK(k.OnKey("w2", n += 300) == rc::Match::Advanced);
		CHECK(Current(k).Key == "forge2b");
		k.SettleSkips(n += 2000);
		CHECK(Current(k).Key == "forge2b");
		k.SettleSkips(n += 2000);
		CHECK(Current(k).Key == "forge2a");
		CHECK(k.DynamicState() == "forge");

		// auto attacks are not led by their key, and a key for a skill not being asked for does nothing
		CHECK(k.OnKey("w5", n += 100) != rc::Match::Advanced);
		CHECK(Current(k).Key == "forge2a");
	}

	// --- an event that arrives late starts the recharge when it happened, not when it arrived
	{
		rc::Engine a;
		a.SetRotation(&rot);
		int ww = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "gs2") { ww = (int)i; } }
		uint64_t n = 140000000;
		a.EventAgeMs = 2000;
		a.OnCombat(9081, n);                                         // Whirling Wrath, reported two seconds late
		a.EventAgeMs = 0;
		float onTime = a.EffectiveCooldown(ww);
		CHECK(fabsf(a.Remaining(ww, n) - (onTime - 2.0f)) < 0.05f);
		rc::Engine b;
		b.SetRotation(&rot);
		b.OnCombat(9081, n);                                         // the same, reported at once
		CHECK(fabsf(b.Remaining(ww, n) - onTime) < 0.05f);
		// an absurd age is ignored, and the cast never moves before the previous one
		rc::Engine c;
		c.SetRotation(&rot);
		c.EventAgeMs = 60000;
		c.OnCombat(9081, n);
		CHECK(fabsf(c.Remaining(ww, n) - onTime) < 0.05f);
	}

	// --- from a 0.5.17 play log
	{
		// An auto attack lands while a real skill is being asked for. It must not jump the queue to an auto
		// attack tile further along and count the skills in between as skipped.
		rc::Engine q;
		q.DynamicWanted = true; q.KeepAhead = 4;
		q.SetRotation(&rot);
		uint64_t n = 150000000;
		q.SmartRestart(n, true);
		CHECK(Current(q).Key == "gs4");
		q.OnCombat(9137, n += 400);                                  // Strike
		CHECK(Current(q).Key == "gs4");
		CHECK(q.Stats().SkippedRequired == 0);

		// The slow feed reports the buff of an instant 2.6s after it went up. Matched against the moment it
		// happened, that confirms the key press; taken at its arrival time it would be too late to count.
		int f1 = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "f1") { f1 = (int)i; } }
		rc::Engine b;
		b.DynamicWanted = true;
		b.SetRotation(&rot);
		uint64_t m = 151000000;
		b.SmartRestart(m, true);
		b.OnCombat(9146, m += 400);
		b.OnKey("f1", m += 600);
		CHECK(!b.IsEventConfirmed(f1));
		b.EventAgeMs = 2600;
		b.OnCombat(78837, m + 2700);                                 // arrives 2.7s after the press, happened 0.1s after it
		b.EventAgeMs = 0;
		CHECK(b.IsEventConfirmed(f1));

		rc::Engine c;
		c.DynamicWanted = true;
		c.SetRotation(&rot);
		m = 152000000;
		c.SmartRestart(m, true);
		c.OnCombat(9146, m += 400);
		c.OnKey("f1", m += 600);
		c.OnCombat(78837, m + 2700);                                 // no age known: outside the window, as before
		CHECK(!c.IsEventConfirmed(f1));
		c.EventAgeMs = 2600;
		c.OnCombat(78837, m + 1000);                                 // happened 1.6s before the press: not this press
		c.EventAgeMs = 0;
		CHECK(!c.IsEventConfirmed(f1));
	}

	// --- the kit's buff corrects a missed entry
	{
		CHECK(rot.DynKitBuff == 77142);
		rc::Engine k;
		k.DynamicWanted = true;
		k.SetRotation(&rot);
		uint64_t n = 160000000;
		k.SmartRestart(n, true);
		k.OnCombat(9146, n += 400);
		k.OnCombat(9081, n += 1200);
		CHECK(k.DynamicState() == "gs");
		// Radiant Shroud went up 2.6s ago and no F4 was counted: the player is in the Forge
		CHECK(k.OnKitBuff(true, n + 400, n + 3000) == rc::Match::Advanced);
		CHECK(k.DynamicState() == "forge");
		// normal case: F4 was counted, the buff report changes nothing
		k.OnKey("f4", n += 9000);
		CHECK(k.DynamicState() == "gs");
		n += 12000;
		k.OnKey("f4", n);
		CHECK(k.DynamicState() == "forge");
		CHECK(k.OnKitBuff(true, n + 100, n + 2700) == rc::Match::None);
		CHECK(k.DynamicState() == "forge");
		// a short visit: in and out before the buff report arrives; it must not put the player back in
		k.OnKey("f4", n += 1500);
		CHECK(k.DynamicState() == "gs");
		CHECK(k.OnKitBuff(true, n - 1400, n + 1200) == rc::Match::None);
		CHECK(k.DynamicState() == "gs");
	}

	// --- from a 0.5.18 play log: pressing faster than the game casts
	{
		rc::Engine k;
		k.DynamicWanted = true; k.KeyLead = true; k.KeepAhead = 4;
		k.CooldownScale = 1.0f;                                      // alone, no alacrity: as in the log
		k.SetRotation(&rot);
		uint64_t n = 170000000;
		k.SmartRestart(n, true);
		k.OnCombat(9146, n += 500);
		k.OnKey("f4", n += 3000);
		CHECK(Current(k).Key == "forge3");
		k.OnKey("w3", n += 800);                                     // 3: counted
		CHECK(Current(k).Key == "forge4a");
		k.OnKey("w4", n += 700);                                     // 4 while the staff is still going up: not counted yet
		CHECK(Current(k).Key == "forge4a");
		k.OnCombat(76708, n += 200);                                 // the staff lands
		k.OnKey("w4", n += 200);                                     // 4 again: counted now
		CHECK(Current(k).Key == "forge4b");
		k.OnKey("w2", n += 600);                                     // 2 hammered during the blade: the game drops it
		k.OnKey("w2", n += 400);
		CHECK(Current(k).Key == "forge4b");                          // ... and so does the overlay
		k.OnCombat(76924, n += 100);
		k.OnCombat(77366, n += 700);                                 // Lucent Thrust lands
		CHECK(Current(k).Key == "forge2a");                          // Dazzling Hammer is still owed: no "exit" yet

		// Leaving, then F4 again 9.4s later: the Forge needs 10s. The press does nothing in game, and nothing here.
		k.OnKey("w2", n += 300); k.OnCombat(77339, n += 500);
		k.OnKey("w2", n += 300); k.OnCombat(76910, n += 400);
		k.OnKey("f4", n += 300);
		CHECK(k.DynamicState() == "gs");
		uint64_t left = n;
		k.OnKey("f4", left + 9400);
		CHECK(k.DynamicState() == "gs");
		k.OnKey("f4", left + 10100);
		CHECK(k.DynamicState() == "forge");
	}

	// --- from a 0.5.20 play log
	{
		// Radiant Shroud comes off 2.7s after the fact. If the overlay still believes the player is in the Forge
		// (it ran out by itself, or the F4 press was missed), it follows; a visit entered since is left alone.
		rc::Engine k;
		k.DynamicWanted = true; k.CooldownScale = 1.0f;
		k.SetRotation(&rot);
		uint64_t n = 180000000;
		k.SmartRestart(n, true);
		k.OnCombat(9146, n += 400);
		k.OnKey("f4", n += 3000);
		CHECK(k.DynamicState() == "forge");
		uint64_t entered = n;
		CHECK(k.OnKitBuff(false, entered - 4000, n + 500) == rc::Match::None);   // the "off" of an earlier visit
		CHECK(k.DynamicState() == "forge");
		CHECK(k.OnKitBuff(false, entered + 6000, entered + 8700) == rc::Match::Advanced);
		CHECK(k.DynamicState() == "gs");
		CHECK(k.OnKitBuff(false, entered + 6000, entered + 8800) == rc::Match::None); // already out

		// A counted key press that the game dropped is taken back as soon as another skill lands, so the next
		// press counts at once instead of 3.5s later.
		rc::Engine q;
		q.DynamicWanted = true; q.KeyLead = true; q.CooldownScale = 1.0f;
		q.SetRotation(&rot);
		n = 181000000;
		q.SmartRestart(n, true);
		CHECK(q.OnKey("w4", n += 400) == rc::Match::Advanced);       // Symbol of Resolution, counted on the press
		CHECK(Current(q).Key == "gs2");
		q.OnCombat(9080, n += 1200);                                 // but Leap of Faith is what went off
		CHECK(Current(q).Key == "gs4");                              // the symbol is asked for again
		CHECK(q.OnKey("w4", n += 300) == rc::Match::Advanced);       // and its key counts again right away
		// leaving for the Forge settles a press still waiting
		q.OnCombat(9146, n += 400);
		CHECK(q.OnKey("w2", n += 600) == rc::Match::Advanced);
		q.OnKey("f4", n += 400);
		CHECK(q.DynamicState() == "forge");
		int ww = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "gs2") { ww = (int)i; } }
		CHECK(q.Remaining(ww, n) == 0.0f);                           // Whirling Wrath never fired: not recharging
	}

	// --- fixed order: the preview does not show a step that will be dropped when it is reached
	{
		rc::Engine f;
		f.CooldownScale = 1.0f;
		f.SetRotation(&rot);
		int daring = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "daring") { daring = (int)i; } }
		uint64_t n = 190000000;
		auto shows = [&](uint64_t aNow)
		{
			bool found = false;
			for (size_t p : f.Preview(6, aNow)) { found |= f.StepAt(p)->Skill == daring; }
			return found;
		};
		// walk to two steps before the elite, with everything ready: it is in the preview
		size_t at = 0;
		for (size_t p = 0; p < rot.Opener.size(); p++) { if (rot.Opener[p].Skill == daring) { at = p; break; } }
		CHECK(at >= 2);
		while (f.Position() + 2 < at) { f.Skip(n += 700); }
		CHECK(shows(n));
		// the elite was used 20s ago (60s recharge): it would be dropped on arrival, so it is not shown
		f.OnKey("elite", n - 20000);
		f.Reset();
		while (f.Position() + 2 < at) { f.Skip(n += 700); }
		CHECK(f.Remaining(daring, n) > 30.0f);
		CHECK(!shows(n));
		// and every position the preview gives is a step that exists, in rising order
		size_t last = f.Position();
		for (size_t p : f.Preview(6, n)) { CHECK(f.StepAt(p) != nullptr && p > last); last = p; }
	}

	// --- the player's own pace replaces the listed cast time once it has been seen
	{
		rc::Engine e2;
		e2.DynamicWanted = true; e2.CooldownScale = 1.0f; e2.CastScale = 1.0f;
		e2.SetRotation(&rot);
		int gs4 = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "gs4") { gs4 = (int)i; } }
		float listed = e2.CastTime(gs4);
		CHECK(listed > 0.0f);
		uint64_t n = 200000000;
		e2.SmartRestart(n, true);
		e2.OnCombat(9146, n += 400);                                 // Symbol of Resolution
		e2.OnCombat(9081, n += 900);                                 // Whirling Wrath 0.9s later: that is this player's pace
		CHECK(fabsf(e2.CastTime(gs4) - 0.9f) < 0.01f);
		// a long wait is not a cast time
		rc::Engine e3;
		e3.DynamicWanted = true; e3.CooldownScale = 1.0f; e3.CastScale = 1.0f;
		e3.SetRotation(&rot);
		e3.SmartRestart(n, true);
		e3.OnCombat(9146, n += 400);
		e3.OnCombat(9081, n += 6000);
		CHECK(e3.CastTime(gs4) == listed);
	}

	// --- from a 0.6.0 play log
	{
		// Whirling Wrath's key, then F4 0.9s later with no hit in between: the cast was cut off. It is counted for
		// the report and Whirling Wrath is not left recharging.
		rc::Engine c;
		c.DynamicWanted = true; c.KeyLead = true; c.CooldownScale = 1.0f;
		c.SetRotation(&rot);
		int ww = -1, piercing = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "gs2") { ww = (int)i; } if (rot.Skills[i].Key == "piercing") { piercing = (int)i; } }
		uint64_t n = 210000000;
		c.SmartRestart(n, true);
		c.OnCombat(9146, n += 400);
		CHECK(c.OnKey("w2", n += 500) == rc::Match::Advanced);
		c.OnKey("f4", n += 900);
		CHECK(c.Stats().Cancelled.count(ww) && c.Stats().Cancelled.at(ww) == 1);
		CHECK(c.Remaining(ww, n) == 0.0f);

		// Piercing Stance pressed before the pull: the press is noted without moving the rotation, so the hit it
		// reports is believed and the stance is known to be used.
		rc::Engine o;
		o.DynamicWanted = true; o.CooldownScale = 1.0f;
		o.SetRotation(&rot);
		o.SmartRestart(n, true);
		o.OnKey("util2", n - 60000); o.OnCombat(77078, n - 59800);   // an earlier use: from now on it wants its key
		size_t before = o.Position();
		o.OnCombat(77078, n += 5000);                                // a hit with no key press: not believed
		uint64_t ignoredAt = n;
		o.NoteOwnKey("util2", n += 3000);
		CHECK(o.Position() == before);
		o.OnCombat(77078, n += 400);                                 // with the press noted: believed
		(void)ignoredAt; (void)piercing;
		CHECK(o.Position() == before);
	}

	// --- a counted press that has not landed is reported, so the overlay can hold F4 / swap back
	{
		rc::Engine w;
		w.DynamicWanted = true; w.KeyLead = true; w.CooldownScale = 1.0f;
		w.SetRotation(&rot);
		int gs2 = -1;
		for (size_t i = 0; i < rot.Skills.size(); i++) { if (rot.Skills[i].Key == "gs2") { gs2 = (int)i; } }
		uint64_t n = 220000000;
		w.SmartRestart(n, true);
		w.OnCombat(9146, n += 400);
		CHECK(w.PendingLead(n) == -1);
		w.OnKey("w2", n += 500);
		CHECK(w.PendingLead(n + 300) == gs2);
		w.OnCombat(9081, n += 800);                                  // it lands
		CHECK(w.PendingLead(n) == -1);
		CHECK(rot.GuideModified == "2026-11-12T08:55:36+00:00");
		// pace is something the addon can put back from an earlier session
		w.SetLearnedCast(gs2, 1.1f);
		CHECK(fabsf(w.CastTime(gs2) - 1.1f) < 0.001f);
	}

	// --- the guide's fixed order: key presses move it too
	{
		rc::Engine f;
		f.KeyLead = true; f.CooldownScale = 1.0f;                    // DynamicWanted stays off
		f.SetRotation(&rot);
		CHECK(!f.IsDynamic());
		uint64_t n = 230000000;
		// the guide starts Greatsword 4 > 3 > 2
		CHECK(Current(f).Key == "gs4");
		CHECK(f.OnKey("w4", n += 500) == rc::Match::Advanced);       // 4 pressed: on to 3 at once
		CHECK(Current(f).Key == "gs3");
		CHECK(f.PendingLead(n) >= 0);
		f.OnKey("w3", n += 300);                                     // 3 before the symbol has landed: one press ahead at most
		CHECK(Current(f).Key == "gs3");
		CHECK(f.OnCombat(9146, n += 400) == rc::Match::Duplicate);   // the symbol lands: confirms, does not move on again
		CHECK(Current(f).Key == "gs3");
		CHECK(f.OnKey("w3", n += 200) == rc::Match::Advanced);
		CHECK(Current(f).Key == "gs2");
		// a press nothing follows is taken back, and the rotation stands where it stood
		f.OnCombat(9080, n += 500);
		CHECK(f.OnKey("w2", n += 300) == rc::Match::Advanced);
		CHECK(Current(f).Key != "gs2");
		f.SettleSkips(n += 4000);
		CHECK(Current(f).Key == "gs2");
		// auto attacks are never counted on the key
		rc::Engine g;
		g.KeyLead = true;
		g.SetRotation(&rot);
		size_t at = g.Position();
		g.OnKey("w1", n);
		CHECK(g.Position() == at);
	}

	// --- display names for sets
	CHECK(rot.SetName("gs") == "Greatsword");
	CHECK(rot.SetName("forge") == "Radiant Forge");
	CHECK(rot.SetName("axe") == "Axe"); // not listed: capitalised key

	// --- alert definition
	CHECK(rot.LowHealth.Enabled && rot.LowHealth.Below == 40.0f && rot.LowHealth.Skills.size() == 2);

	// --- game keybind XML: primary bind, secondary fallback, modifiers, mouse, unbound
	{
		const char* xml =
			"<InputBindings>\n"
			" <action name=\"Weapon Skill 2\" id=\"19\" device=\"Keyboard\" button=\"50\" mod=\"0\" device2=\"None\" />\n"
			" <action name=\"Utility Skill 1\" id=\"24\" device=\"Keyboard\" button=\"69\" mod=\"0\" device2=\"Mouse\" button2=\"3\" mod2=\"0\" />\n"
			" <action name=\"Elite Skill\" id=\"27\" device=\"None\" device2=\"Keyboard\" button2=\"82\" mod2=\"1\" />\n"
			" <action name=\"Swap Weapons\" id=\"17\" device=\"Mouse\" button=\"4\" mod=\"2\" />\n"
			" <action name=\"Heal\" id=\"23\" device=\"None\" device2=\"None\" />\n"
			"</InputBindings>\n";
		std::map<int, rc::GameKey> binds = rc::ParseGameBinds(xml);
		CHECK(binds.size() == 4);
		CHECK(binds[19].Device == rc::GameKey::Keyboard && binds[19].Button == 50);
		CHECK(binds[24].Device == rc::GameKey::Keyboard && binds[24].Button == 69);   // E, not the secondary mouse bind
		CHECK(binds[27].Device == rc::GameKey::Keyboard && binds[27].Button == 82 && binds[27].Mod == 1);
		CHECK(binds[17].Device == rc::GameKey::Mouse && binds[17].Button == 4 && binds[17].Mod == 2);
		CHECK(binds.count(23) == 0);
	}

	// --- bad files are rejected with a message
	rc::Rotation bad;
	CHECK(!bad.Parse("{ \"skills\": {}, \"loop\": [ { \"skill\": \"nope\" } ] }", err));
	CHECK(!bad.Parse("not json", err));

	// --- a rotation without a loop finishes
	rc::Rotation once;
	CHECK(once.Parse("{ \"skills\": { \"a\": { \"ids\": [1] } }, \"opener\": [\"a\"] }", err));
	rc::Engine e2;
	e2.SetRotation(&once);
	CHECK(e2.OnCombat(1, 5000) == rc::Match::Advanced);
	CHECK(e2.Finished());
	CHECK(e2.OnCombat(1, 9000) == rc::Match::None);

	printf(Failures ? "%d check(s) FAILED\n" : "all engine checks passed\n", Failures);
	return Failures ? 1 : 0;
}
