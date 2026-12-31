// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Callum/VoiceClientState.h"
#include "VoiceConfig.generated.h"

/**
 * Which transport carries the audio data plane. One switch, three settings, spelled
 * the same in every Callum SDK (Java TransportMode, .NET/Unity, Swift/Flutter/web)
 * so a choice made on one platform means the same on another.
 *
 * The WebSocket control channel always runs — authentication, joins, spatial
 * bookkeeping and the udp_token handshake travel over it. This enum only decides
 * what happens to audio frames once the relay hands out a token.
 */
UENUM(BlueprintType)
enum class ECallumTransportMode : uint8
{
	/** Default, and today's behaviour: bind UDP when the relay issues a token, and
	 *  if the handshake never completes silently keep the WebSocket data plane. */
	Auto		UMETA(DisplayName = "Auto (UDP when possible)"),

	/** Never open a UDP socket, even when a token is issued. The v2 frames put on
	 *  the WebSocket stay byte-identical, so these peers interoperate with UDP. */
	WebSocket	UMETA(DisplayName = "WebSocket / TCP only"),

	/** The UDP plane is required: audio frames are not carried over the WebSocket,
	 *  and a failure to establish UDP is reported as an error rather than degraded
	 *  away. */
	Udp			UMETA(DisplayName = "UDP required")
};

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

	/** Use WSS (TLS) instead of WS. The API key travels in the URL, so turn this off only for a local relay. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice")
	bool bUseTls = true;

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

	/**
	 * Which transport carries audio: Auto (bind UDP on a token, else stay on the
	 * WebSocket), WebSocket (never a UDP socket) or Udp (plane required, failure
	 * reported loudly). See the "Transport selection" section of the README.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|V2")
	ECallumTransportMode TransportMode = ECallumTransportMode::Auto;

	/**
	 * Pin the UDP data-plane host, ignoring what the relay advertises. Empty (the
	 * default) uses the advertised host.
	 *
	 * Measured 2026-12-04 on the live deployment: the control plane answers behind
	 * callem.cloudfort.ir (185.143.234.64 / 185.143.233.64, a reverse proxy that
	 * carries no UDP — a handshake datagram there got no answer in 3 s), while UDP
	 * answers on the raw public IP 194.62.43.188:1111 (35 ms). A client that trusts
	 * the advertised name alone therefore never reaches the data plane.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|V2")
	FString UdpHostOverride;

	/** Port pin for the UDP data plane. 0 (the default) uses the advertised port. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voice|V2")
	int32 UdpPortOverride = 0;

	/**
	 * Legacy kill switch, kept meaningful: false forces WebSocket transport under
	 * every mode (see CallumTransport::EffectiveMode), so it can never contradict
	 * TransportMode. Prefer TransportMode for new code.
	 */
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
		, bUseTls(true)
		, SampleRate(48000)
		, bAutoReconnect(true)
		, MaxReconnectAttempts(5)
		, ReconnectDelaySeconds(2.0f)
		, bEchoCancellation(true)
		, bNoiseSuppression(true)
		, bAutoGainControl(true)
		, bUseProtocolV2(true)
		, TransportMode(ECallumTransportMode::Auto)
		, UdpPortOverride(0)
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
