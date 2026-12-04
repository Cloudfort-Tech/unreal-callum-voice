// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * Microphone-side noise gate with an adaptive noise-floor estimate — the C++
 * port of ir.cloudfort.callum.voice.audio.NoiseGate (Java) and
 * Callum.Voice.Audio.NoiseGate (.NET). Silence is dropped before it reaches the
 * encoder, which is also what makes Opus DTX cheap: the peer's decoder conceals
 * the gap instead of receiving it.
 */
struct CALLUM_API FCallumNoiseGate
{
	/** RMS (0..1) a frame must exceed to be transmitted. */
	float Threshold = 0.012f;

	/** Keep transmitting this long after the last loud frame so word ends are not clipped. */
	float HangoverSeconds = 0.220f;

	/** Frames below the floor are scaled down instead of hard-muted (0 = mute). */
	float Attenuation = 0.0f;

	bool bEnabled = true;

	void Configure(float InThreshold, float InHangoverMs)
	{
		Threshold = InThreshold;
		HangoverSeconds = FMath::Max(0.0f, InHangoverMs / 1000.0f);
	}

	float GetLastLevel() const { return LastLevel; }
	float GetNoiseFloor() const { return NoiseFloor; }

	/**
	 * Decide whether a capture buffer should be sent. The noise floor tracks
	 * quiet frames quickly and loud frames slowly, so a room that becomes noisy
	 * does not open the gate by itself.
	 */
	bool ShouldTransmit(const float* Samples, int32 Count)
	{
		const float Rms = RmsOf(Samples, Count);
		LastLevel = Rms;
		if (!bEnabled)
		{
			return true;
		}

		const float Gate = FMath::Max(Threshold, NoiseFloor * 2.0f);
		const double Now = FPlatformTime::Seconds();

		if (Rms >= Gate)
		{
			OpenUntil = Now + HangoverSeconds;
			return true;
		}
		if (Now < OpenUntil)
		{
			return true;
		}

		// Learn the room's floor only while closed, otherwise speech would raise
		// the threshold and cut off the speaker.
		NoiseFloor = NoiseFloor == 0.0f ? Rms * 0.5f : NoiseFloor * 0.98f + Rms * 0.02f;
		return false;
	}

	/** Same decision for an int16 frame, for callers that already converted. */
	bool ShouldTransmit16(const int16* Samples, int32 Count);

	/** Soft-attenuate a frame that passes the gate (used when a mute would be audible). */
	void ApplyAttenuation(float* Samples, int32 Count) const
	{
		if (Attenuation <= 0.0f || Attenuation >= 1.0f)
		{
			return;
		}
		for (int32 I = 0; I < Count; ++I)
		{
			Samples[I] *= Attenuation;
		}
	}

	static float RmsOf(const float* Samples, int32 Count)
	{
		if (!Samples || Count <= 0)
		{
			return 0.0f;
		}
		double Sum = 0.0;
		for (int32 I = 0; I < Count; ++I)
		{
			const double S = Samples[I];
			Sum += S * S;
		}
		return (float)FMath::Sqrt(Sum / Count);
	}

private:
	float NoiseFloor = 0.0f;
	double OpenUntil = 0.0;
	float LastLevel = 0.0f;
};

/** Stereo gains plus the distance they were computed from. */
struct CALLUM_API FCallumSpatialGains
{
	float Left = 1.0f;
	float Right = 1.0f;
	float Distance = 0.0f;
};

/**
 * Turns a 3D position into per-peer playback gains — port of
 * ir.cloudfort.callum.voice.audio.SpatialField. This is how spatial audio is
 * rendered without forcing the engine mixer to own per-peer 3D voices: the SDK
 * computes distance attenuation and equal-power azimuth panning, and the
 * playback stream applies them to each peer's ring buffer.
 */
struct CALLUM_API FCallumSpatialField
{
	float MinDistance = 1.0f;
	float MaxDistance = 60.0f;

	float X = 0.0f;
	float Y = 0.0f;
	float Z = 0.0f;

	/** Listener heading in radians; 0 looks down +Z, matching the Java/web field. */
	float YawRadians = 0.0f;

	void SetPosition(float InX, float InY, float InZ)
	{
		X = InX; Y = InY; Z = InZ;
	}

	FCallumSpatialGains GainsFor(float Px, float Py, float Pz, float SourceGain = 1.0f) const
	{
		const float Dx = Px - X;
		const float Dy = Py - Y;
		const float Dz = Pz - Z;
		const float Dist = FMath::Max(MinDistance, FMath::Sqrt(Dx * Dx + Dy * Dy + Dz * Dz));

		const float Span = FMath::Max(0.001f, MaxDistance - MinDistance);
		const float Falloff = FMath::Clamp(1.0f - (Dist - MinDistance) / Span, 0.0f, 1.0f);

		// Equal-power pan from the azimuth relative to where the listener looks.
		const float Forward = Dx * FMath::Sin(YawRadians) + Dz * FMath::Cos(YawRadians);
		const float Right = Dx * FMath::Cos(YawRadians) - Dz * FMath::Sin(YawRadians);
		const float Azimuth = FMath::Atan2(Right, FMath::Abs(Forward) < 1e-4f ? 1e-4f : Forward);
		const float T = FMath::Clamp(0.5f + Azimuth / PI * 0.5f, 0.0f, 1.0f);

		const float Master = Falloff * FMath::Clamp(SourceGain, 0.0f, 2.0f);
		FCallumSpatialGains Gains;
		Gains.Left = Master * FMath::Cos(T * PI * 0.5f);
		Gains.Right = Master * FMath::Sin(T * PI * 0.5f);
		Gains.Distance = Dist;
		return Gains;
	}
};
