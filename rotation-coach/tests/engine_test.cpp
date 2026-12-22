// Native tests for the rotation engine. Run with: make test
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "rotation.h"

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

	CHECK(rot.Profession == 1);
	CHECK(rot.Specialization == 81);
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

	// --- skipping optional steps: Daring Advance + Binding Blade not cast, F4 pressed -> Enter Forge done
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
