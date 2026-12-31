// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoiceClientState.generated.h"

/**
 * Connection state of the VoiceClient
 */
UENUM(BlueprintType)
enum class EVoiceClientState : uint8
{
	/** Not connected, not attempting to connect */
	Disconnected	UMETA(DisplayName = "Disconnected"),

	/** Establishing WebSocket connection */
	Connecting		UMETA(DisplayName = "Connecting"),

	/** Connected to server, not yet in a room */
	Connected		UMETA(DisplayName = "Connected"),

	/** Joined a room and ready for audio */
	InRoom			UMETA(DisplayName = "InRoom"),

	/** Attempting to reconnect after an unexpected disconnect */
	Reconnecting	UMETA(DisplayName = "Reconnecting")
};
