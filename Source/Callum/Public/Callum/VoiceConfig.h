// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Callum/VoiceClientState.h"
#include "Callum/VoiceConfig.generated.h"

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

	/**
	 * Request platform echo cancellation. UE's FAudioCapturer exposes no AEC on
	 * desktop platforms, so stats honestly report echoCancellationApplied=false
	 * there rather than claiming the flag worked.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	bool bEchoCancellation = true;

	/** Request platform noise suppression (same reporting caveat as bEchoCancellation). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	bool bNoiseSuppression = true;

	/** Request platform automatic gain control (same reporting caveat as bEchoCancellation). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	bool bAutoGainControl = true;

	// ── protocol v2 ─────────────────────────────────────────────────

	/** Speak wire protocol v2 (Opus/PCM framing, UDP data plane, spatial audio). Turn off for v1-only servers. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|V2")
	bool bUseProtocolV2 = true;

	/** Use the UDP data plane once the relay hands out a udp_token; falls back to WebSocket binary frames. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|V2")
	bool bEnableUdp = true;

	/** Seconds to wait for the UDP handshake ack before settling on the WebSocket transport. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|V2")
	float UdpHandshakeTimeoutSeconds = 5.0f;

	/** Interval of the ping probe that measures GetLatencyMicros (the keepalive doubles as it). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|V2")
	float PingIntervalSeconds = 1.0f;

	/** Request Opus (needs ThirdParty/libopus; falls back to pcm16 in v2 framing with a degraded event). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|Opus")
	bool bUseOpus = true;

	/** Opus frame size: one of 2/3/5/10/20/40/60 ms. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|Opus")
	int32 OpusFrameMilliseconds = 20;

	/** Target bitrate; the encoder floors it at 6000 bps like the other SDKs. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|Opus")
	int32 OpusBitrate = 24000;

	/** Encoder complexity 0-10; -1 leaves the libopus default. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|Opus")
	int32 OpusComplexity = 10;

	/** Carry in-band forward error correction for the previous frame. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|Opus")
	bool bEnableOpusFec = true;

	/** Expected packet loss percent (0-100) that sizes the FEC redundancy. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|Opus")
	int32 ExpectedPacketLossPercent = 15;

	/** Discontinuous transmission: silence compresses to ~1-byte frames (measured 2026-12-04). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|Opus")
	bool bEnableOpusDtx = true;

	// ── audio processing ────────────────────────────────────────────

	/** SDK noise gate (adaptive floor + hangover) on the captured float path. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|DSP")
	bool bEnableNoiseGate = true;

	/** RMS (0..1) a frame must exceed to transmit. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|DSP")
	float NoiseGateThreshold = 0.012f;

	/** Keep transmitting this long after the last loud frame, in milliseconds. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|DSP")
	float NoiseGateHangoverMs = 220.0f;

	/** Compute per-peer stereo gains from positions and share positions on the wire. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|Spatial")
	bool bEnableSpatialAudio = true;

	/** No attenuation inside this distance (game units). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|Spatial")
	float SpatialMinDistance = 1.0f;

	/** Silent beyond this distance (game units). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|Spatial")
	float SpatialMaxDistance = 60.0f;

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
		, bUseProtocolV2(true)
		, bEnableUdp(true)
		, UdpHandshakeTimeoutSeconds(5.0f)
		, PingIntervalSeconds(1.0f)
		, bUseOpus(true)
		, OpusFrameMilliseconds(20)
		, OpusBitrate(24000)
		, OpusComplexity(10)
		, bEnableOpusFec(true)
		, ExpectedPacketLossPercent(15)
		, bEnableOpusDtx(true)
		, bEnableNoiseGate(true)
		, NoiseGateThreshold(0.012f)
		, NoiseGateHangoverMs(220.0f)
		, bEnableSpatialAudio(true)
		, SpatialMinDistance(1.0f)
		, SpatialMaxDistance(60.0f)
	{
	}
};
