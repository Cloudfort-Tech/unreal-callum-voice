// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoiceClientState.h"
#include "VoiceConfig.generated.h"

/**
 * Configuration for connecting to the voice chat service
 */
USTRUCT(BlueprintType)
struct FVoiceConfig
{
	GENERATED_BODY()

	/** Server address (e.g. "callem.cloudfort.ir"). Do NOT include scheme or port. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	FString Server;

	/** API key obtained from account registration (vc_live_...) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	FString ApiKey;

	/** Unique identifier for this peer / user */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	FString PeerId;

	/** Use WSS (TLS) instead of WS. Auto-detected when not set. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	bool bUseTls = false;

	/** Audio sample rate in Hz (default 48000) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	int32 SampleRate = 48000;

	/** Automatically reconnect on unexpected disconnect */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	bool bAutoReconnect = true;

	/** Maximum reconnection attempts before giving up */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	int32 MaxReconnectAttempts = 5;

	/** Delay between reconnection attempts in seconds */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	float ReconnectDelaySeconds = 2.0f;

	/** Enable platform echo cancellation */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	bool bEchoCancellation = true;

	/** Enable platform noise suppression */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	bool bNoiseSuppression = true;

	/** Enable platform automatic gain control */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	bool bAutoGainControl = true;

	FVoiceConfig()
		: Server(TEXT(""))
		, ApiKey(TEXT(""))
		, PeerId(TEXT(""))
		, bUseTls(false)
		, SampleRate(48000)
		, bAutoReconnect(true)
		, MaxReconnectAttempts(5)
		, ReconnectDelaySeconds(2.0f)
		, bEchoCancellation(true)
		, bNoiseSuppression(true)
		, bAutoGainControl(true)
	{
	}
};
