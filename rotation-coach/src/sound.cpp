#include "sound.h"

#include <windows.h>
#include <mmsystem.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace snd
{
	static const int kRate = 22050;

	struct Note { float Hz; int Ms; }; // Hz 0 = silence

	static std::vector<uint8_t> Cues[CueCount];

	static void Put32(std::vector<uint8_t>& aOut, uint32_t aValue) { for (int i = 0; i < 4; i++) { aOut.push_back((uint8_t)(aValue >> (8 * i))); } }
	static void Put16(std::vector<uint8_t>& aOut, uint16_t aValue) { for (int i = 0; i < 2; i++) { aOut.push_back((uint8_t)(aValue >> (8 * i))); } }

	// Builds a complete 16-bit mono WAV file in memory from a sequence of notes.
	static std::vector<uint8_t> Build(const std::vector<Note>& aNotes, float aVolume)
	{
		std::vector<int16_t> samples;
		for (const Note& note : aNotes)
		{
			int count = kRate * note.Ms / 1000;
			int fade  = kRate * 6 / 1000; // short fade in/out so notes do not click
			for (int i = 0; i < count; i++)
			{
				float envelope = 1.0f;
				if (i < fade)              { envelope = (float)i / fade; }
				else if (i > count - fade) { envelope = (float)(count - i) / fade; }
				float value = note.Hz > 0.0f ? sinf(6.2831853f * note.Hz * i / kRate) : 0.0f;
				samples.push_back((int16_t)(value * envelope * aVolume * 12000.0f));
			}
		}

		uint32_t dataSize = (uint32_t)(samples.size() * sizeof(int16_t));
		std::vector<uint8_t> wav;
		wav.insert(wav.end(), { 'R', 'I', 'F', 'F' }); Put32(wav, 36 + dataSize);
		wav.insert(wav.end(), { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' });
		Put32(wav, 16); Put16(wav, 1); Put16(wav, 1); Put32(wav, kRate); Put32(wav, kRate * 2); Put16(wav, 2); Put16(wav, 16);
		wav.insert(wav.end(), { 'd', 'a', 't', 'a' }); Put32(wav, dataSize);
		size_t at = wav.size();
		wav.resize(at + dataSize);
		if (dataSize) { memcpy(&wav[at], samples.data(), dataSize); }
		return wav;
	}

	void Stop()
	{
		PlaySoundA(nullptr, nullptr, 0);
	}

	void Init(float aVolume)
	{
		Stop(); // the buffers are about to be replaced
		if (aVolume < 0.0f) { aVolume = 0.0f; }
		if (aVolume > 1.0f) { aVolume = 1.0f; }
		Cues[LowHealth] = Build({ { 880.0f, 90 }, { 0.0f, 60 }, { 880.0f, 90 } }, aVolume);
		Cues[Mistake]   = Build({ { 220.0f, 130 } }, aVolume);
		Cues[Ready]     = Build({ { 660.0f, 70 }, { 990.0f, 110 } }, aVolume);
	}

	void Play(ECue aCue)
	{
		if (aCue < 0 || aCue >= CueCount || Cues[aCue].empty()) { return; }
		PlaySoundA((LPCSTR)Cues[aCue].data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
	}
}
