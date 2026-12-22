// Short audio cues, synthesised in memory (no sound files to ship) and played without blocking the game.
#pragma once

namespace snd
{
	enum ECue
	{
		LowHealth, // two high beeps
		Mistake,   // one low blip
		Ready,     // rising two-note chime
		CueCount
	};

	// Builds the cue sounds at the given volume (0..1). Call again to change the volume.
	void Init(float aVolume);
	void Play(ECue aCue);
	// Stops playback. Must be called before the addon unloads, since the sounds live in its memory.
	void Stop();
}
