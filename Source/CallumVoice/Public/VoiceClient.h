// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/NoExportTypes.h"
#include "IWebSocket.h"
#include "VoiceConfig.h"
#include "VoiceClientState.h"
#include "AudioEngine.h"
#include "VoiceClient.generated.h"

/**
 * Delegate for connection established
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnConnected);

/**
 * Delegate for connection lost
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnDisconnected);

/**
 * Delegate for reconnection attempt
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnReconnecting, int32, Attempt);

/**
 * Delegate for authentication failed
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnAuthFailed, const FString&, Reason);

/**
 * Delegate for joined a room
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnRoomJoined, const FString&, RoomId);

/**
 * Delegate for left a room
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnRoomLeft, const FString&, RoomId);

/**
 * Delegate for peer joined
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnPeerJoined, const FString&, PeerId);

/**
 * Delegate for peer left
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnPeerLeft, const FString&, PeerId);

/**
 * Delegate for peer started speaking
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnPeerSpeaking, const FString&, PeerId);

/**
 * Delegate for peer stopped speaking
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnPeerStopped, const FString&, PeerId);

/**
 * Delegate for microphone enabled
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnMicEnabled);

/**
 * Delegate for microphone disabled
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnMicDisabled);

/**
 * Delegate for speaker enabled
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnSpeakerEnabled);

/**
 * Delegate for speaker disabled
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnSpeakerDisabled);

/**
 * Delegate for error occurred
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnError, const FString&, ErrorMessage);

/**
 * Delegate for state changed
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnStateChanged, EVoiceClientState, NewState);

/**
 * Peer state for speaking detection
 */
struct FPeerState
{
	FString PeerId;
	bool bIsSpeaking = false;
	double RmsLevel = 0.0;
	TArray<int16> RingBuffer;
	int32 WritePos = 0;
	int32 Length = 0;
	FCriticalSection Lock;

	FPeerState() {}
	FPeerState(const FString& InPeerId) : PeerId(InPeerId)
	{
		RingBuffer.SetNum(96000); // ~2s at 48kHz
	}

	void Enqueue(const TArray<int16>& Samples);
	double ComputeRms();
	void Clear();
};

/**
 * Cross-platform voice-chat client for Unreal Engine.
 * Connects to the Go voice service over WebSocket, captures microphone audio
 * via AudioEngine, and plays back remote peer audio.
 */
UCLASS(BlueprintType)
struct CALLUMVOICE_API UVoiceClient : public UObject
{
	GENERATED_BODY()

public:
	UVoiceClient();

	/**
	 * Initialize the voice client with configuration
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	void Initialize(const FVoiceConfig& InConfig);

	/**
	 * Connect to the voice server
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	void Connect();

	/**
	 * Disconnect from the voice server
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	void Disconnect();

	/**
	 * Join a room
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	void JoinRoom(const FString& RoomId);

	/**
	 * Leave the current room
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	void LeaveRoom();

	/**
	 * Enable microphone
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	void EnableMic();

	/**
	 * Disable microphone
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	void DisableMic();

	/**
	 * Toggle microphone state, returns new state
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	bool ToggleMic();

	/**
	 * Enable speaker
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	void EnableSpeaker();

	/**
	 * Disable speaker
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	void DisableSpeaker();

	/**
	 * Toggle speaker state, returns new state
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	bool ToggleSpeaker();

	/**
	 * Check if a peer is speaking
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	bool IsPeerSpeaking(const FString& PeerId) const;

	/**
	 * Get list of peers in the room
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	TArray<FString> GetPeers() const;

	/**
	 * Dispose and cleanup resources
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	void Dispose();

	// Properties
	UFUNCTION(BlueprintPure, Category = "Voice")
	EVoiceClientState GetState() const { return State; }

	UFUNCTION(BlueprintPure, Category = "Voice")
	bool IsConnected() const { return State >= EVoiceClientState::Connected; }

	UFUNCTION(BlueprintPure, Category = "Voice")
	bool IsInRoom() const { return State == EVoiceClientState::InRoom; }

	UFUNCTION(BlueprintPure, Category = "Voice")
	bool IsMicEnabled() const { return bMicEnabled; }

	UFUNCTION(BlueprintPure, Category = "Voice")
	bool IsSpeakerEnabled() const { return bSpeakerEnabled; }

	UFUNCTION(BlueprintPure, Category = "Voice")
	FString GetCurrentRoom() const { return CurrentRoom; }

	// Events
	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnConnected OnConnected;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnDisconnected OnDisconnected;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnReconnecting OnReconnecting;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnAuthFailed OnAuthFailed;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnRoomJoined OnRoomJoined;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnRoomLeft OnRoomLeft;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnPeerJoined OnPeerJoined;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnPeerLeft OnPeerLeft;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnPeerSpeaking OnPeerSpeaking;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnPeerStopped OnPeerStopped;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnMicEnabled OnMicEnabled;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnMicDisabled OnMicDisabled;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnSpeakerEnabled OnSpeakerEnabled;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnSpeakerDisabled OnSpeakerDisabled;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnError OnError;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnStateChanged OnStateChanged;

protected:
	virtual void BeginDestroy() override;

private:
	void SetupWebSocket();
	void HandleWebSocketConnected();
	void HandleWebSocketMessage(const FString& Message);
	void HandleWebSocketBinaryMessage(const void* Data, int32 Size);
	void HandleWebSocketClosed(int32 StatusCode, const FString& Reason, bool bWasClean);
	void HandleWebSocketError(const FString& Error);

	void HandlePeerAudio(const FString& PeerId, const TArray<int16>& Samples);
	void CheckSpeaking();
	void OnAudioCaptured(const TArray<int16>& Samples);

	void Cleanup();
	void StopMic();
	void SetState(EVoiceClientState NewState);
	void RaiseError(const FString& ErrorMessage);

	FVoiceConfig Config;
	TSharedPtr<FAudioEngine> Audio;
	TSharedPtr<IWebSocket> WebSocket;

	EVoiceClientState State = EVoiceClientState::Disconnected;
	FString CurrentRoom;
	bool bMicEnabled = false;
	bool bSpeakerEnabled = false;
	int32 ReconnectAttempts = 0;
	FString PrevRoom;
	bool bPrevMicEnabled = false;

	TMap<FString, TSharedPtr<FPeerState>> Peers;
	FTimerHandle SpeakingTimerHandle;
	FTimerHandle ReconnectTimerHandle;
};
