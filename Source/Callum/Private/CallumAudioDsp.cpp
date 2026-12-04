// Copyright Cloudfort. All Rights Reserved.

#include "Callum/CallumAudioDsp.h"

bool FCallumNoiseGate::ShouldTransmit16(const int16* Samples, int32 Count)
{
	if (!Samples || Count <= 0)
	{
		LastLevel = 0.0f;
		return bEnabled ? false : true;
	}

	// One capture block is at most 120 ms of audio; anything larger arrives as a
	// stream, so a fixed conversion buffer keeps this allocation-free on the
	// capture thread.
	float Floats[8192];
	const int32 N = FMath::Min(Count, (int32)UE_ARRAY_COUNT(Floats));
	for (int32 I = 0; I < N; ++I)
	{
		Floats[I] = (float)Samples[I] / 32768.0f;
	}
	return ShouldTransmit(Floats, N);
}
