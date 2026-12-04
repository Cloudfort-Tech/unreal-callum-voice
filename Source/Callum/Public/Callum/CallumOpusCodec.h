// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Templates/UniquePtr.h"
#include "Containers/Array.h"
#include "HAL/PlatformAtomics.h"

/**
 * Static facts about the Opus codec, mirroring ir.cloudfort.callum.voice.codec.
 * OpusCodec (Java) and Callum.Voice.Codec.OpusCodec (.NET).
 */
class CALLUM_API FCallumOpus
{
public:
	/** An Opus packet never exceeds this on the wire (measured 2026-12-04). */
	static constexpr int32 MaxPacketBytes = 1275;

	/** libopus convention: a decode call may return up to 120 ms of audio. */
	static constexpr int32 MaxFrameSamples = 5760;

	/** Concealing many lost frames in a row sounds worse than one gap. */
	static constexpr int32 MaxConcealFrames = 3;

	/** Whether libopus was vendored and linked (see README, ThirdParty/libopus). */
	static bool IsAvailable();

	/** What the negotiated codec will actually be, for stats and for the app. */
	static FString LibraryName();

	/** Opus frame sizes the codec accepts, in milliseconds. */
	static bool IsValidFrameMilliseconds(int32 FrameMs);
};

/**
 * Turns microphone PCM into Opus packets with in-band FEC and DTX reaching a
 * real libopus encoder. Capture callbacks are not guaranteed to land on a frame
 * boundary, so PCM is accumulated and emitted in exact frame-sized slices —
 * same contract as the Java/Concentus encoder.
 *
 * Open() fails when libopus was not dropped into ThirdParty; the caller must
 * then fall back to PCM inside v2 framing and report the degradation, not die.
 */
class CALLUM_API FCallumOpusEncoder
{
public:
	FCallumOpusEncoder();
	~FCallumOpusEncoder();

	bool Open(int32 SampleRate, int32 FrameMilliseconds, int32 BitrateBitsPerSecond, int32 Complexity,
	          bool bInbandFec, int32 ExpectedPacketLossPercent, bool bDtx, FString& OutError);

	int32 FrameSamples() const { return FrameSampleCount; }

	/** Feed capture PCM; OnPacket is called once per emitted Opus packet. */
	void Encode(const int16* Samples, int32 Count, TFunctionRef<void(const uint8* Data, int32 Size)> OnPacket);
	void Encode(const TArray<int16>& Samples, TFunctionRef<void(const uint8* Data, int32 Size)> OnPacket)
	{
		Encode(Samples.GetData(), Samples.Num(), OnPacket);
	}

	int64 FramesEncoded() const { return FPlatformAtomics::AtomicRead(&CounterFramesEncoded); }
	int64 BytesOut() const { return FPlatformAtomics::AtomicRead(&CounterBytesOut); }
	int64 Failures() const { return FPlatformAtomics::AtomicRead(&CounterFailures); }

	/** In-band FEC bytes ride along with every packet, so the wire cost is real. */
	bool UsesInbandFec() const { return bUsesInbandFec; }
	bool UsesDtx() const { return bUsesDtx; }
	int32 LossPercent() const { return LossPercentValue; }

private:
	struct FImpl;
	TUniquePtr<FImpl> Impl;
	TArray<int16> Pending;
	int32 PendingCount = 0;
	int32 FrameSampleCount = 0;
	bool bUsesInbandFec = false;
	bool bUsesDtx = false;
	int32 LossPercentValue = 0;

	// Read from the game thread for stats while the capture thread increments.
	alignas(64) volatile int64 CounterFramesEncoded = 0;
	alignas(64) volatile int64 CounterBytesOut = 0;
	alignas(64) volatile int64 CounterFailures = 0;

	void EncodeFrame(TFunctionRef<void(const uint8* Data, int32 Size)> OnPacket);
};

/**
 * Turns Opus packets back into PCM per peer. Packets arrive with the wire
 * sequence number, so a gap is visible: the first missing frame is recovered
 * from the arriving packet's in-band FEC redundancy and the rest are concealed
 * one frame at a time — the libopus pattern the Java/.NET SDKs use.
 */
class CALLUM_API FCallumOpusDecoder
{
public:
	FCallumOpusDecoder();
	~FCallumOpusDecoder();

	bool Open(int32 SampleRate, int32 FrameMilliseconds, int32 ExpectedPacketLossPercent, FString& OutError);

	int32 FrameSamples() const { return FrameSampleCount; }

	/** @return decoded PCM — one frame per packet plus any gap-recovery frames. */
	void Decode(uint32 Seq, const uint8* Packet, int32 Len, TArray<int16>& OutPcm);

	int64 LostFrames() const { return FPlatformAtomics::AtomicRead(&CounterLostFrames); }

	/**
	 * Frames generated for packets that never arrived. The first frame of a gap
	 * is taken from the arriving packet through the decoder's FEC path, the rest
	 * by plain concealment; libopus does not report which was used, so the two
	 * are counted together rather than claimed separately.
	 */
	int64 ConcealedFrames() const { return FPlatformAtomics::AtomicRead(&CounterConcealedFrames); }
	int64 PacketsDecoded() const { return FPlatformAtomics::AtomicRead(&CounterPacketsDecoded); }
	int64 Failures() const { return FPlatformAtomics::AtomicRead(&CounterFailures); }

private:
	struct FImpl;
	TUniquePtr<FImpl> Impl;
	int64 LastSeq = -1;
	int32 FrameSampleCount = 0;
	TArray<int16> Out1;
	TArray<int16> Out2;

	alignas(64) volatile int64 CounterLostFrames = 0;
	alignas(64) volatile int64 CounterConcealedFrames = 0;
	alignas(64) volatile int64 CounterPacketsDecoded = 0;
	alignas(64) volatile int64 CounterFailures = 0;
};
