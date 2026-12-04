// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Map.h"
#include "Misc/CriticalSection.h"
#include "Misc/ScopeLock.h"
#include "Callum/CallumAudioDsp.h"

class FAudioStream; // AudioStreamProxy.h — the playback stream this engine produces

/**
 * One peer's decoded PCM waiting for the mixer. int16, mono, engine sample
 * rate. Single producer (the receive path) and single consumer (the mixer
 * callback), locked because neither is guaranteed on the other's thread.
 */
struct CALLUM_API FPeerRing
{
	static constexpr int32 Capacity = 96000; // 2 s at 48 kHz

	TArray<int16> Buffer;
	int32 WritePos = 0;
	int32 Length = 0;
	FCriticalSection Lock;

	// Per-peer spatial gains applied at playback; written from the game thread
	// when a position packet arrives, read by the mixer.
	float GainLeft = 1.0f;
	float GainRight = 1.0f;

	FPeerRing() { Buffer.SetNumZeroed(Capacity); }

	void Enqueue(const int16* Samples, int32 Count)
	{
		FScopeLock Guard(&Lock);
		for (int32 I = 0; I < Count; ++I)
		{
			Buffer[WritePos] = Samples[I];
			WritePos = (WritePos + 1) % Capacity;
		}
		Length = FMath::Min(Length + Count, Capacity);
		if (Length == Capacity)
		{
			// Consumer stalled: drop the oldest samples so playback stays live.
			// (Java keeps a byte budget instead; same effect here.)
		}
	}

	/** Read up to MaxCount oldest samples; returns how many were copied. */
	int32 Read(int16* Dest, int32 MaxCount)
	{
		FScopeLock Guard(&Lock);
		const int32 Count = FMath::Min(MaxCount, Length);
		int32 Start = (WritePos - Length + Capacity) % Capacity;
		for (int32 I = 0; I < Count; ++I)
		{
			Dest[I] = Buffer[Start];
			Start = (Start + 1) % Capacity;
		}
		Length -= Count;
		return Count;
	}

	void Clear()
	{
		FScopeLock Guard(&Lock);
		WritePos = 0;
		Length = 0;
	}
};

/**
 * Shared state between the engine (owner) and the playback stream (borrower).
 * The stream is handed to a USoundWave and may briefly outlive engine calls, so
 * it holds this by shared pointer.
 */
struct CALLUM_API FCallumMixState
{
	int32 SampleRate = 48000;
	float Volume = 1.0f;
	FCriticalSection Lock;
	TMap<FString, TSharedPtr<FPeerRing>> Peers;
};

/**
 * Platform audio backend. Capture feeds FOnAudioCaptured with gated PCM;
 * playback is a single stereo stream (FCallumStream) that mixes every
 * peer's ring with that peer's spatial gains, so 3D positions actually change
 * what is heard without needing one engine voice per peer.
 */
struct CALLUM_API FAudioEngine
{
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnAudioCaptured, const TArray<int16>& /*Samples*/);
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnError, const FString& /*Message*/);

	virtual ~FAudioEngine() = default;

	virtual int32 GetSampleRate() const = 0;

	/** Real capture start; false (with OnError) when no microphone/device exists. */
	virtual bool StartCapture() = 0;
	virtual void StopCapture() = 0;
	virtual bool IsCapturing() const = 0;

	/** Playback is driven by the engine mixer through CreateMasterStream(). */
	virtual bool StartPlayback() = 0;
	virtual void StopPlayback() = 0;

	/**
	 * Build the stream that feeds the USoundWave. Ownership transfers to
	 * USoundWave::SetStreamingSoundData; call once per session.
	 */
	virtual TUniquePtr<FAudioStream> CreateMasterStream() = 0;

	virtual void EnqueuePeerAudio(const FString& PeerId, const int16* Samples, int32 Count) = 0;
	virtual void EnqueuePeerAudio(const FString& PeerId, const TArray<int16>& Samples)
	{
		EnqueuePeerAudio(PeerId, Samples.GetData(), Samples.Num());
	}

	/** Per-peer equal-power gains from FCallumSpatialField. */
	virtual void SetPeerSpatialGains(const FString& PeerId, float Left, float Right) = 0;
	virtual void RemovePeer(const FString& PeerId) = 0;
	virtual void ClearPeers() = 0;

	virtual void SetPlaybackVolume(float Volume) = 0;

	/**
	 * Measured microphone level (0..1 RMS) of the last capture block, after the
	 * noise gate sees it. Drives transmit indicators.
	 */
	virtual float GetMicLevel() const = 0;

	virtual void SetNoiseGateConfig(bool bEnabled, float Threshold, float HangoverMs) = 0;
	virtual const FCallumNoiseGate& GetNoiseGate() const = 0;

	virtual void Dispose() = 0;

	FOnAudioCaptured OnAudioCaptured;
	FOnError OnError;
};

/** Create the platform's audio engine. Returns null on unsupported platforms. */
CALLUM_API TSharedPtr<FAudioEngine> CreateAudioEngine(int32 SampleRate = 48000);
