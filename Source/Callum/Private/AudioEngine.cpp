// Copyright Cloudfort. All Rights Reserved.

#include "Callum/AudioEngine.h"
#include "Callum/Callum.h"

// The capture and playback classes below follow the AudioMixer interfaces the
// engine's own Voice plugin uses (Runtime/Online/Voice/Private/Voice.cpp and
// Runtime/Online/VoiceChat/VoiceChat). Target engine: UE 5.4/5.5. FAudioCapturer
// ships in AudioMixerPlatformInterface.h; FAudioStream in AudioStreamProxy.h.
#include "AudioMixerPlatformInterface.h"
#include "AudioStreamProxy.h"

// ── playback stream ──────────────────────────────────────────────────────────

/**
 * Stereo float stream mixing every peer's mono int16 ring with that peer's
 * spatial gains. Fed to USoundWave::SetStreamingSoundData, so the engine mixer
 * pulls it once per output block — no threads owned by this class.
 */
class FCallumStream : public FAudioStream
{
public:
	explicit FCallumStream(TSharedPtr<FCallumMixState> InState) : State(InState)
	{
	}

	//~ Begin FAudioStream Interface
	virtual void Init(const FAudioStreamParameters& Parameters) override
	{
		const int32 SampleRate = State.IsValid() ? State->SampleRate : 48000;
		// Stereo output: spatial pan needs two channels even though the wire is mono.
		// Interleaved (4th arg = true): Advance fills one L/R sample pair per frame,
		// which is the layout the engine mixer expects for Float32 stereo.
		AudioFormat.Init(SampleRate, 2, EAudioSampleType::Float32, true);

		FillBufferCallback = Parameters.GetStreamCallback(FAudioStreamParameters::ECallbackType::FillAudioBuffer);
	}

	virtual const FAudioFormat& GetFormat() const override { return AudioFormat; }

	virtual bool IsFinished() override { return false; } // a voice session never ends on silence

	virtual bool Advance(uint32& InOutNumSamplesToRead, int32 StreamIndex) override
	{
		const int32 NumFrames = static_cast<int32>(InOutNumSamplesToRead);
		if (NumFrames <= 0 || !State.IsValid())
		{
			InOutNumSamplesToRead = 0;
			return false;
		}

		Mix.SetNumUninitialized(NumFrames * 2);
		for (int32 I = 0; I < NumFrames * 2; ++I)
		{
			Mix[I] = 0.0f;
		}

		{
			FScopeLock Guard(&State->Lock);
			Scratch.SetNumUninitialized(NumFrames);
			for (auto& Pair : State->Peers)
			{
				TSharedPtr<FPeerRing> Ring = Pair.Value;
				if (!Ring.IsValid())
				{
					continue;
				}
				const int32 Read = Ring->Read(Scratch.GetData(), NumFrames);
				if (Read <= 0)
				{
					continue; // this peer is quiet right now
				}
				const float L = Ring->GainLeft * State->Volume;
				const float R = Ring->GainRight * State->Volume;
				for (int32 I = 0; I < Read; ++I)
				{
					const float S = static_cast<float>(Scratch[I]) / 32768.0f;
					Mix[I * 2 + 0] += S * L;
					Mix[I * 2 + 1] += S * R;
				}
			}
		}

		// Hard clip the sum: overlapping peers can exceed full scale.
		for (int32 I = 0; I < NumFrames * 2; ++I)
		{
			Mix[I] = FMath::Clamp(Mix[I], -1.0f, 1.0f);
		}

		if (FillBufferCallback.IsBound())
		{
			// FAudioCallbackParams is a top-level AudioMixer type (not nested in
			// FAudioStreamParameters); Format is a const-ref member the engine
			// fills via AssignFormat, so direct assignment would not compile.
			FAudioCallbackParams Params;
			Params.AssignFormat(AudioFormat);
			Params.NumFrames = NumFrames;
			Params.DstBuffer = Mix.GetData();
			FillBufferCallback(&Params);
			InOutNumSamplesToRead = NumFrames;
			return true;
		}

		InOutNumSamplesToRead = 0;
		return false;
	}

	/** FAudioStream::Seek returns the new stream time in ms (uint64 since 5.0);
	 *  this is a live voice session: nothing to seek. */
	virtual uint64 Seek(uint64 StreamTimeMS) override { return StreamTimeMS; }
	//~ End FAudioStream Interface

private:
	TSharedPtr<FCallumMixState> State;
	FAudioFormat AudioFormat;
	FAudioStreamParameters::FStreamCallback FillBufferCallback;
	TArray<float> Mix;
	TArray<int16> Scratch;
};

// ── engine ───────────────────────────────────────────────────────────────────

/**
 * The three capture-format getters FAudioCapturer::Create needs. Implemented
 * locally so the plugin does not depend on which engine header happened to ship
 * FAudioCaptureFormat in a given 5.x version.
 */
struct FCallumCaptureFormat : public IAudioCaptureFormat
{
	int32 SampleRate = 48000;
	int32 NumChannels = 1;
	int32 BitDepth = 16;

	virtual int32 GetSampleRate() const override { return SampleRate; }
	virtual int32 GetNumChannels() const override { return NumChannels; }
	virtual int32 GetBitDepth() const override { return BitDepth; }
};

/**
 * Windows/Mac/Linux backend. Capture uses the AudioMixer's FAudioCapturer (the
 * same API the engine Voice plugin binds; on Windows it is WASAPI shared mode,
 * which resamples the device stream to this format). The captured float block
 * passes through the noise gate before conversion to int16, so silence never
 * reaches the encoder.
 */
struct FWindowsAudioEngine : public FAudioEngine, public IAudioCaptureCallback
{
	explicit FWindowsAudioEngine(int32 InSampleRate)
	{
		MixState = MakeShared<FCallumMixState>();
		MixState->SampleRate = InSampleRate;
	}

	virtual ~FWindowsAudioEngine()
	{
		Dispose();
	}

	//~ Begin FAudioEngine
	virtual int32 GetSampleRate() const override { return MixState->SampleRate; }

	virtual bool StartCapture() override
	{
		if (Capturer.IsValid())
		{
			return true;
		}

		// 48 kHz mono, 16-bit PCM — the device stream the capturer resamples to;
		// it is converted to float for the noise gate in OnAudioCaptureData.
		// Local IAudioCaptureFormat implementation instead of the engine's
		// FAudioCaptureFormat concrete class: the interface (three getters) is
		// stable across 5.x, the concrete class moved headers between versions.
		CaptureFormat = MakeShared<FCallumCaptureFormat>();
		CaptureFormat->SampleRate = MixState->SampleRate;
		CaptureFormat->NumChannels = 1;
		CaptureFormat->BitDepth = 16;

		Capturer = FAudioCapturer::Create(*CaptureFormat, DeviceId, *this, 0.0f);
		if (!Capturer.IsValid())
		{
			OnError.Broadcast(TEXT("could not open a capture device"));
			return false;
		}

		// Create() only opens the device — capture actually starts here. This is
		// the engine Voice plugin sequence: Create → StartCapturingAudio.
		if (!Capturer->StartCapturingAudio())
		{
			FAudioCapturer::DeleteCapturer(Capturer);
			OnError.Broadcast(TEXT("capture device opened but refused to start"));
			return false;
		}

		// Honest platform-capability reporting: UE's FAudioCapturer exposes no
		// echo-cancel/noise-suppress/AGC controls on desktop platforms, so the
		// config flags for those are reported as unavailable instead of pretending.
		UE_LOG(LogCallum, Log,
			TEXT("Callum capture: %d Hz mono int16 (gated as float); platform AEC/NS/AGC: not available on this platform (SDK noise gate is used instead)"),
			MixState->SampleRate);
		return true;
	}

	virtual void StopCapture() override
	{
		if (Capturer.IsValid())
		{
			// Engine teardown order (Voice.cpp): stop callbacks first, then let
			// DeleteCapturer release the platform capturer and reset the handle —
			// a plain Reset() can double-free because the platform impl may
			// self-delete on stop.
			Capturer->StopCapturingAudio();
			FAudioCapturer::DeleteCapturer(Capturer);
		}
	}

	virtual bool IsCapturing() const override { return Capturer.IsValid(); }

	virtual bool StartPlayback() override
	{
		bPlayback = true;
		return true;
	}

	virtual void StopPlayback() override
	{
		bPlayback = false;
		ClearPeers();
	}

	virtual TUniquePtr<FAudioStream> CreateMasterStream() override
	{
		return MakeUnique<FCallumStream>(MixState);
	}

	virtual void EnqueuePeerAudio(const FString& PeerId, const int16* Samples, int32 Count) override
	{
		if (!bPlayback || Count <= 0)
		{
			return;
		}
		TSharedPtr<FPeerRing> Ring;
		{
			FScopeLock Guard(&MixState->Lock);
			if (TSharedPtr<FPeerRing>* Found = MixState->Peers.Find(PeerId))
			{
				Ring = *Found;
			}
			else
			{
				Ring = MakeShared<FPeerRing>();
				MixState->Peers.Add(PeerId, Ring);
			}
		}
		Ring->Enqueue(Samples, Count);
	}

	virtual void SetPeerSpatialGains(const FString& PeerId, float Left, float Right) override
	{
		FScopeLock Guard(&MixState->Lock);
		TSharedPtr<FPeerRing>* Ring = MixState->Peers.Find(PeerId);
		if (Ring && Ring->IsValid())
		{
			(*Ring)->GainLeft = Left;
			(*Ring)->GainRight = Right;
		}
	}

	virtual void RemovePeer(const FString& PeerId) override
	{
		FScopeLock Guard(&MixState->Lock);
		MixState->Peers.Remove(PeerId);
	}

	virtual void ClearPeers() override
	{
		FScopeLock Guard(&MixState->Lock);
		MixState->Peers.Empty();
	}

	virtual void SetPlaybackVolume(float Volume) override
	{
		MixState->Volume = FMath::Clamp(Volume, 0.0f, 2.0f);
	}

	virtual float GetMicLevel() const override
	{
		return Gate.GetLastLevel();
	}

	virtual void SetNoiseGateConfig(bool bEnabled, float Threshold, float HangoverMs) override
	{
		Gate.bEnabled = bEnabled;
		Gate.Configure(Threshold, HangoverMs);
	}

	virtual const FCallumNoiseGate& GetNoiseGate() const override { return Gate; }

	virtual void Dispose() override
	{
		StopCapture();
		StopPlayback();
	}
	//~ End FAudioEngine

	//~ Begin IAudioCaptureCallback — runs on the audio capture thread
	virtual void OnAudioCaptureData(const FAudioCaptureData& Data) override
	{
		const int16* Samples = Data.GetAudio();
		const int32 NumChannels = Data.GetNumChannels();
		const int32 NumSamples = Data.GetNumSamples();
		if (!Samples || NumSamples <= 0)
		{
			return;
		}

		// Downmix to mono float in -1..1 for the gate.
		const int32 Frames = NumSamples / FMath::Max(1, NumChannels);
		FloatScratch.SetNumUninitialized(Frames);
		const float ChannelScale = 1.0f / static_cast<float>(FMath::Max(1, NumChannels));
		for (int32 I = 0; I < Frames; ++I)
		{
			float Sum = 0.0f;
			for (int32 C = 0; C < NumChannels; ++C)
			{
				Sum += static_cast<float>(Samples[I * NumChannels + C]) / 32768.0f;
			}
			FloatScratch[I] = Sum * ChannelScale;
		}

		// Noise gate on the float path: silent blocks never reach the encoder,
		// which is exactly what makes Opus DTX cheap downstream.
		if (!Gate.ShouldTransmit(FloatScratch.GetData(), Frames))
		{
			return;
		}

		Int16Scratch.SetNumUninitialized(Frames);
		for (int32 I = 0; I < Frames; ++I)
		{
			Int16Scratch[I] = static_cast<int16>(FMath::Clamp(FloatScratch[I], -1.0f, 1.0f) * 32767.0f);
		}

		OnAudioCaptured.Broadcast(Int16Scratch);
	}
	//~ End IAudioCaptureCallback

	void SetDeviceId(const FString& InDeviceId) { DeviceId = InDeviceId; }

private:
	TSharedPtr<FCallumMixState> MixState;
	TSharedPtr<FAudioCapturer> Capturer;
	TSharedPtr<FCallumCaptureFormat> CaptureFormat;
	FString DeviceId;
	FCallumNoiseGate Gate;
	bool bPlayback = false;

	// Capture-thread scratch, touched only inside OnAudioCaptureData.
	TArray<float> FloatScratch;
	TArray<int16> Int16Scratch;
};

TSharedPtr<FAudioEngine> CreateAudioEngine(int32 SampleRate)
{
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX
	return MakeShared<FWindowsAudioEngine>(SampleRate > 0 ? SampleRate : 48000);
#else
	// No FAudioCapturer-backed path was written for mobile yet; return null so
	// the client reports the platform limit instead of pretending to capture.
	UE_LOG(LogCallum, Warning,
		TEXT("Callum audio: capture/playback is not implemented on this platform; voice chat is disabled here"));
	return nullptr;
#endif
}
