// Copyright Cloudfort. All Rights Reserved.

#include "Callum/CallumOpusCodec.h"
#include "Callum/Callum.h"

// CALLUM_WITH_LIBOPUS is defined by Callum.Build.cs when the ThirdParty/
// libopus layout documented in the README is present. Without it every Open()
// fails with an explicit error, the client negotiates pcm16 inside v2 framing,
// and OnCodecDegraded fires — the flag is never silently dead.
#if CALLUM_WITH_LIBOPUS
#include <opus/opus.h>
#include <opus/opus_defines.h>
#endif

bool FCallumOpus::IsAvailable()
{
#if CALLUM_WITH_LIBOPUS
	return true;
#else
	return false;
#endif
}

FString FCallumOpus::LibraryName()
{
#if CALLUM_WITH_LIBOPUS
	return TEXT("libopus");
#else
	return TEXT("none");
#endif
}

bool FCallumOpus::IsValidFrameMilliseconds(int32 FrameMs)
{
	static const int32 Valid[] = { 2, 3, 5, 10, 20, 40, 60 };
	for (int32 Candidate : Valid)
	{
		if (Candidate == FrameMs)
		{
			return true;
		}
	}
	return false;
}

// ── encoder ──────────────────────────────────────────────────────────────────

struct FCallumOpusEncoder::FImpl
{
#if CALLUM_WITH_LIBOPUS
	OpusEncoder* Encoder = nullptr;
#endif
};

FCallumOpusEncoder::FCallumOpusEncoder() = default;
FCallumOpusEncoder::~FCallumOpusEncoder() = default;

bool FCallumOpusEncoder::Open(int32 SampleRate, int32 FrameMilliseconds, int32 BitrateBitsPerSecond,
	int32 Complexity, bool bInbandFec, int32 ExpectedPacketLossPercent, bool bDtx, FString& OutError)
{
	OutError.Reset();

#if CALLUM_WITH_LIBOPUS
	if (!FCallumOpus::IsValidFrameMilliseconds(FrameMilliseconds))
	{
		OutError = FString::Printf(TEXT("opus frame size must be one of 2/3/5/10/20/40/60 ms, got %d"), FrameMilliseconds);
		return false;
	}

	int Err = OPUS_OK;
	// VOIP application plus the voice signal type is what enables the
	// speech-optimised mode and makes in-band FEC meaningful (measured 2026-12-04).
	Impl.Reset(new FImpl());
	Impl->Encoder = opus_encoder_create(SampleRate, 1, OPUS_APPLICATION_VOIP, &Err);
	if (!Impl->Encoder || Err != OPUS_OK)
	{
		OutError = FString::Printf(TEXT("opus encoder unavailable: %hs"), Err == OPUS_OK ? "create returned null" : opus_strerror(Err));
		Impl.Reset();
		return false;
	}

	opus_encoder_ctl(Impl->Encoder, OPUS_SET_BITRATE((opus_int32)FMath::Max(6000, BitrateBitsPerSecond)));
	opus_encoder_ctl(Impl->Encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
	if (Complexity >= 0)
	{
		opus_encoder_ctl(Impl->Encoder, OPUS_SET_COMPLEXITY(FMath::Clamp(Complexity, 0, 10)));
	}
	opus_encoder_ctl(Impl->Encoder, OPUS_SET_INBAND_FEC(bInbandFec ? 1 : 0));
	// The loss figure sizes how much redundancy FEC carries. libopus takes a
	// percentage (0-100), so clamp rather than pass through unchecked.
	const int32 LossPercent = FMath::Clamp(ExpectedPacketLossPercent, 0, 100);
	opus_encoder_ctl(Impl->Encoder, OPUS_SET_PACKET_LOSS_PERC((opus_int32)LossPercent));
	// DTX only takes effect while the bitrate is allowed to vary.
	opus_encoder_ctl(Impl->Encoder, OPUS_SET_VBR(1));
	opus_encoder_ctl(Impl->Encoder, OPUS_SET_DTX(bDtx ? 1 : 0));

	// Read the settings back so stats report what the encoder actually has.
	opus_int32 Value = 0;
	opus_encoder_ctl(Impl->Encoder, OPUS_GET_INBAND_FEC(&Value));
	bUsesInbandFec = Value != 0;
	opus_encoder_ctl(Impl->Encoder, OPUS_GET_DTX(&Value));
	bUsesDtx = Value != 0;
	opus_encoder_ctl(Impl->Encoder, OPUS_GET_PACKET_LOSS_PERC(&Value));
	LossPercentValue = Value;

	FrameSampleCount = SampleRate * FrameMilliseconds / 1000;
	Pending.SetNumZeroed(FrameSampleCount);
	PendingCount = 0;
	return true;
#else
	(void)SampleRate; (void)FrameMilliseconds; (void)BitrateBitsPerSecond; (void)Complexity;
	(void)bInbandFec; (void)ExpectedPacketLossPercent; (void)bDtx;
	OutError = TEXT("libopus is not linked: drop the SDK into ThirdParty/libopus per the README; running as PCM16 in v2 framing");
	return false;
#endif
}

void FCallumOpusEncoder::Encode(const int16* Samples, int32 Count, TFunctionRef<void(const uint8* Data, int32 Size)> OnPacket)
{
#if CALLUM_WITH_LIBOPUS
	if (!Impl || !Impl->Encoder || FrameSampleCount <= 0)
	{
		return;
	}

	int32 Offset = 0;
	while (Offset < Count)
	{
		const int32 Take = FMath::Min(FrameSampleCount - PendingCount, Count - Offset);
		for (int32 I = 0; I < Take; ++I)
		{
			Pending[PendingCount + I] = Samples[Offset + I];
		}
		PendingCount += Take;
		Offset += Take;

		if (PendingCount < FrameSampleCount)
		{
			return;
		}
		PendingCount = 0;
		EncodeFrame(OnPacket);
	}
#else
	(void)Samples; (void)Count; (void)OnPacket;
#endif
}

#if CALLUM_WITH_LIBOPUS
void FCallumOpusEncoder::EncodeFrame(TFunctionRef<void(const uint8* Data, int32 Size)> OnPacket)
{
	uint8 Packet[FCallumOpus::MaxPacketBytes];
	const int32 Size = opus_encode(Impl->Encoder, Pending, FrameSampleCount, Packet, (opus_int32)sizeof(Packet));
	if (Size > 0)
	{
		FPlatformAtomics::InterlockedAdd(&CounterFramesEncoded, 1);
		FPlatformAtomics::InterlockedAdd(&CounterBytesOut, (int64)Size);
		OnPacket(Packet, Size);
	}
	else
	{
		// A frame that will not encode is dropped, not fatal: the peer hears one
		// concealed gap instead of losing the session.
		FPlatformAtomics::InterlockedAdd(&CounterFailures, 1);
	}
}
#else
void FCallumOpusEncoder::EncodeFrame(TFunctionRef<void(const uint8* Data, int32 Size)> OnPacket)
{
	(void)OnPacket;
}
#endif

// ── decoder ──────────────────────────────────────────────────────────────────

struct FCallumOpusDecoder::FImpl
{
#if CALLUM_WITH_LIBOPUS
	OpusDecoder* Decoder = nullptr;
#endif
};

FCallumOpusDecoder::FCallumOpusDecoder() = default;
FCallumOpusDecoder::~FCallumOpusDecoder() = default;

bool FCallumOpusDecoder::Open(int32 SampleRate, int32 FrameMilliseconds, int32 ExpectedPacketLossPercent, FString& OutError)
{
	OutError.Reset();

#if CALLUM_WITH_LIBOPUS
	int Err = OPUS_OK;
	Impl.Reset(new FImpl());
	Impl->Decoder = opus_decoder_create(SampleRate, 1, &Err);
	if (!Impl->Decoder || Err != OPUS_OK)
	{
		OutError = FString::Printf(TEXT("opus decoder unavailable: %hs"), Err == OPUS_OK ? "create returned null" : opus_strerror(Err));
		Impl.Reset();
		return false;
	}
	// The loss figure tells the decoder how much redundancy to expect, matching
	// what the sender was configured with (percentage 0-100).
	opus_decoder_ctl(Impl->Decoder, OPUS_SET_PACKET_LOSS_PERC((opus_int32)FMath::Clamp(ExpectedPacketLossPercent, 0, 100)));

	FrameSampleCount = SampleRate * FrameMilliseconds / 1000;
	Out1.Reset(FrameSampleCount);
	Out2.Reset(FCallumOpus::MaxFrameSamples);
	return true;
#else
	(void)SampleRate; (void)FrameMilliseconds; (void)ExpectedPacketLossPercent;
	OutError = TEXT("libopus is not linked; cannot decode an opus room");
	return false;
#endif
}

void FCallumOpusDecoder::Decode(uint32 Seq, const uint8* Packet, int32 Len, TArray<int16>& OutPcm)
{
	OutPcm.Reset();

#if CALLUM_WITH_LIBOPUS
	if (!Impl || !Impl->Decoder)
	{
		return;
	}

	const int64 SignedSeq = (int64)Seq;
	if (LastSeq >= 0 && SignedSeq > LastSeq + 1)
	{
		const int64 Lost = SignedSeq - LastSeq - 1;
		FPlatformAtomics::InterlockedAdd(&CounterLostFrames, Lost);
		const int32 Gap = (int32)FMath::Min<int64>(Lost, FCallumOpus::MaxConcealFrames);
		for (int32 I = 0; I < Gap; ++I)
		{
			// libopus pattern: decoding the packet that just arrived with the FEC
			// flag set rebuilds the frame before it from the redundancy the encoder
			// carried — real audio rather than a synthesised bridge. Only the first
			// lost frame can be recovered this way; the rest are concealed.
			bool bRecovered = false;
			if (I == 0)
			{
				Out1.SetNumUninitialized(FrameSampleCount);
				const int32 Count = opus_decode(Impl->Decoder, Packet, Len, Out1.GetData(), FrameSampleCount, 1);
				if (Count > 0)
				{
					FPlatformAtomics::InterlockedAdd(&CounterConcealedFrames, 1);
					Out1.SetNum(Count);
					OutPcm.Append(Out1);
					bRecovered = true;
				}
			}
			if (!bRecovered)
			{
				// Measured against the codec (2026-12-04): with no packet the decoder
				// returns exactly as many samples as this argument asks for, so it has
				// to be one frame. Passing the output capacity instead (5760) injects
				// 120 ms of synthetic audio for every lost 20 ms frame.
				Out1.SetNumUninitialized(FrameSampleCount);
				const int32 Count = opus_decode(Impl->Decoder, nullptr, 0, Out1.GetData(), FrameSampleCount, 0);
				if (Count > 0)
				{
					FPlatformAtomics::InterlockedAdd(&CounterConcealedFrames, 1);
					Out1.SetNum(Count);
					OutPcm.Append(Out1);
				}
				else
				{
					FPlatformAtomics::InterlockedAdd(&CounterFailures, 1);
				}
			}
		}
	}
	LastSeq = SignedSeq;

	Out2.SetNumUninitialized(FCallumOpus::MaxFrameSamples);
	const int32 Count = opus_decode(Impl->Decoder, Packet, Len, Out2.GetData(), FCallumOpus::MaxFrameSamples, 0);
	if (Count > 0)
	{
		FPlatformAtomics::InterlockedAdd(&CounterPacketsDecoded, 1);
		Out2.SetNum(Count);
		OutPcm.Append(Out2);
	}
	else
	{
		FPlatformAtomics::InterlockedAdd(&CounterFailures, 1);
	}
#else
	(void)Seq; (void)Packet; (void)Len;
#endif
}
