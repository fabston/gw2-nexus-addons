// Native tests for the ArcDPS log reader. Fixtures in tests/data are synthetic logs built to the documented layout.
#include "evtc.h"

#include <cstdio>
#include <fstream>
#include <iterator>

static int Failures = 0;
#define CHECK(cond) \
	do { if (!(cond)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); Failures++; } } while (0)

static std::vector<uint8_t> Load(const std::string& aPath)
{
	std::ifstream in(aPath, std::ios::binary);
	return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv)
{
	std::string dir = argc > 1 ? argv[1] : "tests/data";
	for (const char* name : { "sample.evtc", "sample_small.zevtc", "sample_stored.zevtc", "sample.zevtc" })
	{
		rc::LogSummary log;
		std::string    err;
		bool ok = rc::ReadCombatLog(Load(dir + "/" + name), log, err);
		if (!ok) { printf("FAIL %s: %s\n", name, err.c_str()); Failures++; continue; }
		CHECK(log.Build == "20261201");
		CHECK(log.Boss == 16199);
		CHECK(log.SkillNames.size() == 4 && log.SkillNames[76708] == "Luminous Staff");
		// four casts by the player; the golem's cast is not one of them
		CHECK(log.Casts.size() == 4);
		if (log.Casts.size() == 4)
		{
			CHECK(log.Casts[0].Skill == 9146 && log.Casts[0].Time == 5000100 && log.Casts[0].Duration == 750);
			CHECK(log.Casts[1].Skill == 9081 && log.Casts[1].Time == 5002500);
			CHECK(log.Casts[2].Skill == 99999);
			CHECK(log.Casts[3].Skill == 9146 && log.Casts[3].Time == 5009000);
		}
		CHECK(log.Swaps.size() == 1 && log.Swaps[0] == 5004000);
		CHECK(log.Last == 5009000 || log.Last > 5009000);
	}
	{
		rc::LogSummary log;
		std::string    err;
		CHECK(!rc::ReadCombatLog(Load(dir + "/broken.zevtc"), log, err));
		std::vector<uint8_t> junk(300, 0x5a);
		CHECK(!rc::ReadCombatLog(junk, log, err));
		CHECK(!rc::ReadCombatLog(std::vector<uint8_t>{}, log, err));
		std::vector<uint8_t> cut = Load(dir + "/sample.evtc");
		cut.resize(60);
		CHECK(!rc::ReadCombatLog(cut, log, err));
	}
	printf(Failures ? "%d log reader check(s) FAILED\n" : "all log reader checks passed\n", Failures);
	return Failures ? 1 : 0;
}
