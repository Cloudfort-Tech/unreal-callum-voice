// Copyright Cloudfort. All Rights Reserved.

#include "AudioEngine.h"

// FWindowsAudioEngine::FPeerRing implementation
void FWindowsAudioEngine::FPeerRing::Enqueue(const TArray<int16>& Samples)
{
	FScopeLock Lock(&this->Lock);
	
	if (Length + Samples.Num() > Buffer.Num())
	{
		int32 Drop = Length + Samples.Num() - Buffer.Num();
		Length -= Drop;
	}
	
	for (int32 i = 0; i < Samples.Num(); i++)
	{
		Buffer[(WritePos + i) % Buffer.Num()] = Samples[i];
	}
	WritePos = (WritePos + Samples.Num()) % Buffer.Num();
	Length += Samples.Num();
}

int32 FWindowsAudioEngine::FPeerRing::Read(TArray<int16>& Dest, int32 MaxSamples)
{
	FScopeLock Lock(&this->Lock);
	
	int32 Count = FMath::Min(Length, MaxSamples);
	int32 Start = (WritePos - Length + Buffer.Num()) % Buffer.Num();
	
	for (int32 i = 0; i < Count; i++)
	{
		Dest[i] = Buffer[(Start + i) % Buffer.Num()];
	}
	
	Length -= Count;
	return Count;
}

int32 FWindowsAudioEngine::FPeerRing::Available() const
{
	return Length;
}

void FWindowsAudioEngine::FPeerRing::Clear()
{
	FScopeLock Lock(&this->Lock);
	WritePos = 0;
	Length = 0;
}

// FWindowsAudioEngine implementation
FWindowsAudioEngine::FWindowsAudioEngine(int32 InSampleRate)
	: SampleRate(InSampleRate)
{
}

FWindowsAudioEngine::~FWindowsAudioEngine()
{
	Dispose();
}

void FWindowsAudioEngine::StartCapture()
{
	if (bCaptureRunning)
	{
		return;
	}

	// TODO: Implement actual audio capture using Windows APIs (WASAPI, etc.)
	// This is a placeholder implementation
	
	bCaptureRunning = true;
	UE_LOG(LogTemp, Log, TEXT("Audio capture started (placeholder)"));
}

void FWindowsAudioEngine::StopCapture()
{
	if (!bCaptureRunning)
	{
		return;
	}

	bCaptureRunning = false;
	
	if (CaptureThread.IsValid())
	{
		CaptureThread->Kill(true);
		CaptureThread = nullptr;
	}

	UE_LOG(LogTemp, Log, TEXT("Audio capture stopped"));
}

void FWindowsAudioEngine::StartPlayback()
{
	if (bPlaybackRunning)
	{
		return;
	}

	// TODO: Implement actual audio playback using Windows APIs (WASAPI, etc.)
	// This is a placeholder implementation
	
	bPlaybackRunning = true;
	UE_LOG(LogTemp, Log, TEXT("Audio playback started (placeholder)"));
}

void FWindowsAudioEngine::StopPlayback()
{
	if (!bPlaybackRunning)
	{
		return;
	}

	bPlaybackRunning = false;
	
	if (PlaybackThread.IsValid())
	{
		PlaybackThread->Kill(true);
		PlaybackThread = nullptr;
	}

	UE_LOG(LogTemp, Log, TEXT("Audio playback stopped"));
}

void FWindowsAudioEngine::EnqueuePeerAudio(const FString& PeerId, const TArray<int16>& Samples)
{
	TSharedPtr<FPeerRing>* Ring = PeerQueues.Find(PeerId);
	if (!Ring)
	{
		TSharedPtr<FPeerRing> NewRing = MakeShareable(new FPeerRing());
		PeerQueues.Add(PeerId, NewRing);
		Ring = PeerQueues.Find(PeerId);
	}
	
	if (Ring && (*Ring).IsValid())
	{
		(*Ring)->Enqueue(Samples);
	}
}

void FWindowsAudioEngine::RemovePeer(const FString& PeerId)
{
	if (TSharedPtr<FPeerRing>* Ring = PeerQueues.Find(PeerId))
	{
		(*Ring)->Clear();
		PeerQueues.Remove(PeerId);
	}
}

void FWindowsAudioEngine::ClearPeers()
{
	for (auto& Pair : PeerQueues)
	{
		if (Pair.Value.IsValid())
		{
			Pair.Value->Clear();
		}
	}
	PeerQueues.Empty();
}

void FWindowsAudioEngine::SetPlaybackVolume(float InVolume)
{
	Volume = FMath::Clamp(InVolume, 0.0f, 2.0f);
	// TODO: Apply volume to actual audio output
}

void FWindowsAudioEngine::SetSpeakerphoneOn(bool bOn)
{
	// Not applicable on Windows
	UE_LOG(LogTemp, Verbose, TEXT("Speakerphone routing not applicable on Windows"));
}

void FWindowsAudioEngine::KeepScreenAwake()
{
	// TODO: Implement screen awake on Windows (ES_DISPLAY_REQUIRED)
	UE_LOG(LogTemp, Log, TEXT("Keep screen awake requested"));
}

void FWindowsAudioEngine::ReleaseScreenAwake()
{
	// TODO: Release screen awake
	UE_LOG(LogTemp, Log, TEXT("Release screen awake"));
}

void FWindowsAudioEngine::Dispose()
{
	StopCapture();
	StopPlayback();
	ReleaseScreenAwake();
	ClearPeers();
}

void FWindowsAudioEngine::CaptureLoop()
{
	// TODO: Implement actual capture loop
	// Read from microphone device and call OnAudioCaptured
}

void FWindowsAudioEngine::PlaybackLoop()
{
	// TODO: Implement actual playback loop
	// Mix peer audio and write to speaker device
}

// Factory function
TSharedPtr<FAudioEngine> CreateAudioEngine(int32 SampleRate)
{
#if PLATFORM_WINDOWS
	return MakeShareable(new FWindowsAudioEngine(SampleRate));
#elif PLATFORM_ANDROID
	// TODO: Implement Android audio engine
	return MakeShareable(new FWindowsAudioEngine(SampleRate)); // Placeholder
#elif PLATFORM_IOS
	// TODO: Implement iOS audio engine
	return MakeShareable(new FWindowsAudioEngine(SampleRate)); // Placeholder
#else
	return MakeShareable(new FWindowsAudioEngine(SampleRate)); // Fallback
#endif
}
