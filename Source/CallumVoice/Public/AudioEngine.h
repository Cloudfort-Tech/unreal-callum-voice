// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "AudioMixerDevice.h"

/**
 * Audio engine interface for platform-specific audio capture and playback
 */
struct CALLUMVOICE_API FAudioEngine
{
	virtual ~FAudioEngine() {}

	/** Get the actual sample rate */
	virtual int32 GetSampleRate() const = 0;

	/** Start capturing audio from microphone */
	virtual void StartCapture() = 0;

	/** Stop capturing audio */
	virtual void StopCapture() = 0;

	/** Start playback engine */
	virtual void StartPlayback() = 0;

	/** Stop playback engine */
	virtual void StopPlayback() = 0;

	/** Enqueue audio data from a remote peer */
	virtual void EnqueuePeerAudio(const FString& PeerId, const TArray<int16>& Samples) = 0;

	/** Remove a peer's audio buffers */
	virtual void RemovePeer(const FString& PeerId) = 0;

	/** Clear all peer audio buffers */
	virtual void ClearPeers() = 0;

	/** Set playback volume (0.0 to 2.0) */
	virtual void SetPlaybackVolume(float Volume) = 0;

	/** Route audio to speaker or earpiece */
	virtual void SetSpeakerphoneOn(bool bOn) = 0;

	/** Keep screen awake / acquire wake lock */
	virtual void KeepScreenAwake() = 0;

	/** Release screen awake / wake lock */
	virtual void ReleaseScreenAwake() = 0;

	/** Dispose and release all resources */
	virtual void Dispose() = 0;

	/** Delegate for captured audio */
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnAudioCaptured, const TArray<int16>&);
	FOnAudioCaptured OnAudioCaptured;

	/** Delegate for errors */
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnError, const FString&);
	FOnError OnError;
};

/**
 * Windows audio engine implementation using platform APIs
 */
struct CALLUMVOICE_API FWindowsAudioEngine : public FAudioEngine
{
	FWindowsAudioEngine(int32 InSampleRate = 48000);
	virtual ~FWindowsAudioEngine() override;

	virtual int32 GetSampleRate() const override { return SampleRate; }
	virtual void StartCapture() override;
	virtual void StopCapture() override;
	virtual void StartPlayback() override;
	virtual void StopPlayback() override;
	virtual void EnqueuePeerAudio(const FString& PeerId, const TArray<int16>& Samples) override;
	virtual void RemovePeer(const FString& PeerId) override;
	virtual void ClearPeers() override;
	virtual void SetPlaybackVolume(float Volume) override;
	virtual void SetSpeakerphoneOn(bool bOn) override;
	virtual void KeepScreenAwake() override;
	virtual void ReleaseScreenAwake() override;
	virtual void Dispose() override;

private:
	void CaptureLoop();
	void PlaybackLoop();

	int32 SampleRate;
	bool bCaptureRunning = false;
	bool bPlaybackRunning = false;

	// Platform-specific handles (simplified for example)
	// In real implementation, use WASAPI or similar
	void* CaptureDevice = nullptr;
	void* PlaybackDevice = nullptr;

	TSharedPtr<FRunnableThread> CaptureThread;
	TSharedPtr<FRunnableThread> PlaybackThread;

	struct FPeerRing
	{
		TArray<int16> Buffer;
		int32 WritePos = 0;
		int32 Length = 0;
		FCriticalSection Lock;

		FPeerRing()
		{
			Buffer.SetNum(96000);
		}

		void Enqueue(const TArray<int16>& Samples);
		int32 Read(TArray<int16>& Dest, int32 MaxSamples);
		int32 Available() const;
		void Clear();
	};

	TMap<FString, TSharedPtr<FPeerRing>> PeerQueues;
	float Volume = 1.0f;
};

/**
 * Factory function to create platform-specific audio engine
 */
CALLUMVOICE_API TSharedPtr<FAudioEngine> CreateAudioEngine(int32 SampleRate = 48000);
