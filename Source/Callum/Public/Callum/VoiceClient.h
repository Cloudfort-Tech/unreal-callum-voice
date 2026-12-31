// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/NoExportTypes.h"
#include "IWebSocket.h"
#include "Containers/Queue.h"
#include "Containers/Ticker.h"
#include <atomic>
#include "Callum/VoiceConfig.h"
#include "Callum/VoiceClientState.h"
#include "Callum/AudioEngine.h"
#include "Callum/CallumAudioDsp.h"
#include "Callum/CallumProtocol.h"
#include "Callum/CallumOpusCodec.h"
#include "Callum/CallumUdpTransport.h"
#include "VoiceClient.generated.h"

class FJsonObject; // the relay's control messages are parsed in the .cpp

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
 * Delegate for a peer's spatial position update (from v2 spatial packets)
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_FourParams(FOnPeerMoved, const FString&, PeerId, float, X, float, Y, float, Z);

/**
 * Delegate for a measured round-trip latency sample, in microseconds.
 * Measured over the active transport (UDP ping/pong, else WebSocket ping/pong);
 * never an estimate.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnLatencyMeasured, int32, Microseconds);

/**
 * Delegate for the room codec becoming authoritative (ack/hello_ack)
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnCodecConfigured, const FString&, Codec);

/**
 * Delegate for an honest codec/transport degradation notice, e.g. the room is
 * opus but libopus was not linked, or UDP was refused and audio moved to the
 * WebSocket. The client keeps running; this event says what changed.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnCodecDegraded, const FString&, Reason);

/**
 * Delegate for the audio data plane switching ("udp" / "websocket")
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnTransportChanged, const FString&, Transport);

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
 * Peer state for speaking detection and spatial position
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

	/** Last v2 audio seq seen from this peer (-1 = none); PCM loss accounting. */
	int64 LastSeq = -1;

	// Last spatial position received for this peer (v2 spatial packets).
	bool bHasPosition = false;
	float X = 0.0f;
	float Y = 0.0f;
	float Z = 0.0f;
	float Gain = 1.0f;

	FPeerState() {}
	FPeerState(const FString& InPeerId) : PeerId(InPeerId)
	{
		RingBuffer.SetNum(96000); // ~2s at 48kHz
	}

	void Enqueue(const TArray<int16>& Samples);
	double ComputeRms();
	void Clear();
};

class USoundWave;
class UAudioComponent;
struct FCallumEvent;

/**
 * Cross-platform voice-chat client for Unreal Engine, speaking Callum wire
 * protocol v2: WebSocket control channel (hello/join/pong/udp_token) plus a UDP
 * data plane for audio with Opus (in-band FEC + DTX) when libopus is linked,
 * PCM16-in-v2-framing otherwise. Spatial positions travel as JSON packets and
 * become per-peer gains in the playback mix. Mirrors VoiceChannelV2.java.
 */
UCLASS(BlueprintType)
class CALLUM_API UVoiceClient : public UObject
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
	 * Quick-start initializer: configures the client against the Callum relay
	 * with sensible defaults (TLS, protocol v2, auto-generated peer id). Call
	 * JoinRoom afterwards; it connects automatically. This is the docs one-liner:
	 * `Client->Initialize(TEXT("your-api-key"));`
	 *
	 * UHT does not support overloaded UFUNCTIONs, so the Blueprint-callable face
	 * of this is InitializeWithApiKey below; this overload is for C++ callers.
	 */
	void Initialize(const FString& ApiKey);

	/** Blueprint-callable quick start; see Initialize(const FString&). */
	UFUNCTION(BlueprintCallable, Category = "Voice", meta = (DisplayName = "Initialize (API Key)"))
	void InitializeWithApiKey(const FString& ApiKey) { Initialize(ApiKey); }

	/**
	 * Blueprint route for the first line of the published snippet. UVoiceClient is a
	 * plain UObject — a Blueprint graph otherwise has no way to construct one, so
	 * "Blueprint Ready / No C++ required" needs this node. The returned client is
	 * already initialized against the Callum relay; call "Join Room" on it.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice", meta = (DisplayName = "Create Voice Client", WorldContext = "WorldContextObject"))
	static UVoiceClient* CreateClient(UObject* WorldContextObject, const FString& ApiKey);

	/**
	 * Join a room. If the client is not connected yet (the quick-start flow from
	 * the docs never calls Connect), it connects first and joins when the control
	 * channel is up.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice")
	void JoinRoom(const FString& RoomId);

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

	// ── transport selection (UDP / WebSocket) ─────────────────────────

	/**
	 * Which transport carries audio frames, mirrored from FVoiceConfig on
	 * Initialize(). Editable on the object in the editor and settable from a
	 * Blueprint graph, which is the "one variable / one checkbox" the docs promise:
	 *
	 *  - Auto: bind UDP when the relay issues a token, otherwise (silently, as
	 *    before) keep the WebSocket data plane.
	 *  - WebSocket: never open a UDP socket, even when a token is issued. v2
	 *    framing stays byte-identical, so these peers interoperate with UDP peers.
	 *  - Udp: the plane is required. Audio frames are not carried over the
	 *    WebSocket and a failure to get UDP up raises OnError instead of degrading.
	 *
	 * Changing it does not touch a live session: the new value applies on the next
	 * JoinRoom (the plane for the current room is snapshotted when the room is set).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Callum|Transport")
	ECallumTransportMode TransportMode;

	/**
	 * Pin the UDP data-plane host; empty = use the host the relay advertises.
	 * Needed because the control plane sits behind a proxied domain that carries no
	 * UDP at all (README, "Transport selection"): measured 2026-12-04,
	 * callem.cloudfort.ir answers on 185.143.234.64 / 185.143.233.64 and is silent
	 * on UDP/1111, while 194.62.43.188:1111 answers a v2 handshake in ~35 ms.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Callum|Transport")
	FString UdpHostOverride;

	/** Pin the UDP data-plane port; 0 = use the port the relay advertises. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Callum|Transport")
	int32 UdpPortOverride;

	/**
	 * Set the transport for the next join. Safe to call mid-call: it never closes
	 * the live socket or restarts the control channel, so no frame is dropped.
	 */
	UFUNCTION(BlueprintCallable, Category = "Callum|Transport")
	void SetTransportMode(ECallumTransportMode InMode);

	/** The mode the next JoinRoom will run under. */
	UFUNCTION(BlueprintPure, Category = "Callum|Transport")
	ECallumTransportMode GetTransportMode() const { return TransportMode; }

	/**
	 * Pin the UDP endpoint, independently of what the relay advertises. Empty host
	 * leaves the advertised host alone; a non-positive port leaves the advertised
	 * port alone. Takes effect on the next bind (i.e. the next join).
	 */
	UFUNCTION(BlueprintCallable, Category = "Callum|Transport")
	void SetUdpEndpointOverride(const FString& InHost, int32 InPort);

	UFUNCTION(BlueprintPure, Category = "Callum|Transport")
	FString GetUdpHostOverride() const { return UdpHostOverride; }

	UFUNCTION(BlueprintPure, Category = "Callum|Transport")
	int32 GetUdpPortOverride() const { return UdpPortOverride; }

	/**
	 * True when UDP is mandatory, i.e. when GetTransportName() reading "websocket"
	 * means the microphone is muted rather than degraded. GetTransportName() keeps
	 * its published "udp" / "websocket" vocabulary; this disambiguates the latter.
	 */
	UFUNCTION(BlueprintPure, Category = "Callum|Transport")
	bool IsUdpRequired() const;

	/** The mode the live room is actually running under (Auto until one is joined). */
	UFUNCTION(BlueprintPure, Category = "Callum|Transport")
	ECallumTransportMode GetActiveTransportMode() const;

	// ── spatial audio (v2) ──────────────────────────────────────────

	/**
	 * Where a peer's voice originates. Drives per-peer distance falloff and
	 * equal-power pan in the playback mix, and (with PublishListenerPosition)
	 * what the relay shares about this client.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voice|Spatial")
	void SetPeerPosition(const FString& PeerId, float X, float Y, float Z, float Gain);

	/** This client's listener pose for incoming-spatial math (yaw in radians). */
	UFUNCTION(BlueprintCallable, Category = "Voice|Spatial")
	void SetListenerPosition(float X, float Y, float Z, float YawRadians);

	/** Push this client's own position to the room (spatial JSON packet). */
	UFUNCTION(BlueprintCallable, Category = "Voice|Spatial")
	void PublishListenerPosition(float X, float Y, float Z, float Gain);

	// ── measured stats (v2) ─────────────────────────────────────────

	/** Measured round-trip time in microseconds, 0 until the first pong. */
	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	int32 GetLatencyMicros() const;

	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	FString GetTransportName() const { return TransportName; }

	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	FString GetNegotiatedCodec() const; // copy under SendLock (rx thread can re-configure)

	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	bool IsProtocolV2Active() const { return bChannelActive.load(); }

	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	FString GetDegradedReason() const { return DegradedReason; }

	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	int64 GetAudioFramesReceived() const { return FPlatformAtomics::AtomicRead(&AudioFramesReceived); }

	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	int64 GetPacketsLost() const;

	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	int64 GetFramesConcealed() const;

	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	int64 GetFramesEncoded() const;

	/** Wire bytes this client transmitted (UDP + WebSocket v2 frames). */
	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	int64 GetBytesOut() const;

	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	bool IsUsingInbandFec() const;

	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	float GetMicLevel() const;

	/** Loss over the receive window: packetsLost / (packetsLost + framesReceived). */
	UFUNCTION(BlueprintPure, Category = "Voice|Stats")
	float GetLossRate() const;

	// Properties
	UFUNCTION(BlueprintPure, Category = "Voice")
	EVoiceClientState GetState() const { return State; }

	UFUNCTION(BlueprintPure, Category = "Voice")
	bool IsConnected() const { return State == EVoiceClientState::Connected || State == EVoiceClientState::InRoom; }

	UFUNCTION(BlueprintPure, Category = "Voice")
	bool IsInRoom() const { return State == EVoiceClientState::InRoom; }

	UFUNCTION(BlueprintPure, Category = "Voice")
	bool IsMicEnabled() const { return bMicEnabled; }

	UFUNCTION(BlueprintPure, Category = "Voice")
	bool IsSpeakerEnabled() const { return bSpeakerEnabled; }

	UFUNCTION(BlueprintPure, Category = "Voice")
	FString GetCurrentRoom() const; // copy under SendLock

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

	UPROPERTY(BlueprintAssignable, Category = "Voice|Spatial")
	FOnPeerMoved OnPeerMoved;

	UPROPERTY(BlueprintAssignable, Category = "Voice|Stats")
	FOnLatencyMeasured OnLatencyMeasured;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnCodecConfigured OnCodecConfigured;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnCodecDegraded OnCodecDegraded;

	UPROPERTY(BlueprintAssignable, Category = "Voice")
	FOnTransportChanged OnTransportChanged;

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
	// WebSocket control + legacy data channel
	void SetupWebSocket();
	void HandleWebSocketConnected();
	void HandleWebSocketMessage(const FString& Message);
	/** IWebSocket::OnBinaryMessage hands over one message in one or more fragments. */
	void HandleWebSocketBinaryMessage(const void* Data, SIZE_T Size, bool bIsLastFragment);
	void HandleBinaryFrame(const TArray<uint8>& Data);
	void HandleWebSocketClosed(int32 StatusCode, const FString& Reason, bool bWasClean);
	void HandleWebSocketError(const FString& Error);
	void SendText(const FString& Json);

	// v2 plumbing
	FString RequestedCodec() const;                  // what our handshake asks for
	FString BuildSpatialJson(float X, float Y, float Z, float Gain) const;
	static int64 MonotonicNanos() { return (int64)(FPlatformTime::Seconds() * 1000000000.0); }
	void Announce();                          // hello with codec/frame/spatial
	void ConfigureRoom(const FString& Codec); // room codec is authoritative
	void HandleV2Packet(const FCallumPacket& Packet, bool bViaWebSocket);
	void HandleAudioPayload(const FString& PeerId, uint32 Seq, const uint8* Frame, int32 FrameLen);
	void HandleSpatialPayload(const FString& PeerId, const FString& Json);
	void SendCaptured(const TArray<int16>& Samples);   // gate-already applied PCM
	void CreateEncoderIfPossible();                    // needs SendLock
	void RequestUdpChannel();                          // udp_token_refresh
	void TryBindUdp();                                 // bind with token + current room
	void BindUdpFromToken(const FString& Host, int32 Port, const FString& Token, const FString& RoomCodec);
	void CloseUdp(bool bSendBye);
	void EnsurePlayback();
	void StopPlaybackGraph();
	void QueueEvent(TSharedPtr<FCallumEvent> Event);

	/**
	 * UDP receive-thread callbacks. UHT forbids multiple inheritance on a UCLASS,
	 * so these are reached through the nested FUdpSink shim below instead of a
	 * second base class. All run on the rx thread and must stay thread-safe.
	 */
	void OnUdpAudio(const FString& PeerId, uint32 Seq, const TArray<uint8>& Frame);
	void OnUdpSpatial(const FString& PeerId, const FString& Json);
	void OnUdpRoundTrip(int64 RttNanos);
	void OnUdpAcknowledged(const FString& Codec, bool bRoomSpatial);
	void OnUdpFailed(const FString& Reason, bool bWasCarrying);

	/** Forwards FCallumUdpChannel callbacks to the owning client (rx thread). */
	struct FUdpSink : public FCallumUdpListener
	{
		UVoiceClient* Owner = nullptr;
		virtual ~FUdpSink() {}
		virtual void OnUdpAudio(const FString& PeerId, uint32 Seq, const TArray<uint8>& Frame) override;
		virtual void OnUdpSpatial(const FString& PeerId, const FString& Json) override;
		virtual void OnUdpRoundTrip(int64 RttNanos) override;
		virtual void OnUdpAcknowledged(const FString& Codec, bool bRoomSpatial) override;
		virtual void OnUdpFailed(const FString& Reason, bool bWasCarrying) override;
	};
	FUdpSink UdpSink;

	void HandlePeerAudio(const FString& PeerId, const TArray<int16>& Samples);
	/** Register the room members the relay named in its handshake / room-switch answer. */
	void AnnounceRoomMembers(const TSharedPtr<FJsonObject>& Json);
	void CheckSpeaking();
	void OnAudioCaptured(const TArray<int16>& Samples);

	/**
	 * FTSTicker pumps (return false to stop). Tickers are used instead of world
	 * timers because the documented quick-start creates the object with no outer
	 * (`NewObject<UVoiceClient>()`), where GetWorld() can be null and FTimerManager
	 * would silently never fire.
	 */
	bool VoiceTick(float DeltaTime);      // flush cross-thread events to BP delegates
	bool PingTick(float DeltaTime);       // RTT probe on the active transport
	bool SpeakingTick(float DeltaTime);   // speaking-edge detection
	bool ReconnectTick(float DeltaTime);  // one-shot auto-reconnect countdown

	void FlushPendingEvents();
	void MaybeReportStats();              // throttled {"type":"stats","rtt_us":..}
	void RaiseDegraded(const FString& Reason);

	/**
	 * Loud counterpart of RaiseDegraded, used only when ECallumTransportMode::Udp is
	 * active: the plane is required, so an outage is an error the app must see
	 * (OnError) rather than a degradation note it has to go looking for.
	 */
	void RaiseUdpFailure(const FString& Reason);
	void RecomputePeerGains(const FString& PeerId);

	void Cleanup();
	void HandleDisconnect();
	void ReleaseWebSocket();                  // later events of this socket are ignored
	void ResetRoom();                         // forget the room on this device, no messages, no state change
	void ExitRoom();                          // ResetRoom, then report the room as left
	void StopMic();
	void SetState(EVoiceClientState NewState);
	void RaiseError(const FString& ErrorMessage);

	FVoiceConfig Config;
	TSharedPtr<FAudioEngine> Audio;
	TSharedPtr<IWebSocket> WebSocket;

	EVoiceClientState State = EVoiceClientState::Disconnected;
	FString CurrentRoom;
	std::atomic<bool> bMicEnabled{ false }; // read on the capture thread in OnAudioCaptured
	bool bSpeakerEnabled = false;
	int32 ReconnectAttempts = 0;
	bool bMayReconnect = false; // from the first successful connect until Disconnect()
	TSharedPtr<IWebSocket> RetiredWebSocket; // kept alive while its own event is on the stack
	TArray<uint8> BinaryFragments;
	FString PrevRoom;
	bool bPrevMicEnabled = false;

	TMap<FString, TSharedPtr<FPeerState>> Peers;
	mutable FCriticalSection PeersLock;  // Peers is written by the UDP rx thread too

	// FTSTicker handles (0 = inactive).
	FTSTicker::FDelegateHandle EventTickerHandle;
	FTSTicker::FDelegateHandle SpeakingTickerHandle;
	FTSTicker::FDelegateHandle PingTickerHandle;
	FTSTicker::FDelegateHandle ReconnectTickerHandle;
	float ReconnectCountdown = 0.0f;

	// ── v2 state ────────────────────────────────────────────────────
	FCallumSpatialField Field;
	TUniquePtr<FCallumUdpChannel> Udp;
	TUniquePtr<FCallumOpusEncoder> Encoder; // created under SendLock before capture starts

	/** Per-peer Opus decoders; touched by the rx path, so lock around it. */
	TMap<FString, TSharedPtr<FCallumOpusDecoder>> PeerDecoders;
	mutable FCriticalSection DecodersLock;

	uint32 SendSeq = 0;
	// Guards CurrentRoom, RoomCodec, bRoomUsesOpus, Encoder, SendSeq and the
	// transport choice — the capture thread sends while the game thread joins.
	mutable FCriticalSection SendLock;

	std::atomic<bool> bChannelActive{ false }; // room speaks v2 (ack seen)

	/**
	 * The transport mode the current room is running under, snapshotted in
	 * JoinRoom. The capture thread and the UDP rx thread read it, so it is atomic
	 * rather than lock-guarded: flipping the editor dropdown mid-call must not
	 * yank the plane out from under live audio, and must not need SendLock.
	 */
	std::atomic<ECallumTransportMode> ActiveTransportMode{ ECallumTransportMode::Auto };

	/** Udp mode refused the WebSocket carry: report the drop once per plane, not per frame. */
	bool bUdpCarryRefusedReported = false; // under SendLock
	FString RoomCodec;               // authoritative codec name
	bool bRoomUsesOpus = true;
	bool bReceiveUnsupportedReported = false; // report an undecodable room once, loudly
	bool bTransmitUnsupportedReported = false;
	FString TransportName = TEXT("websocket"); // written on the game thread only
	FString DegradedReason;                    // written on the game thread only (events flush here)
	FString LastTransportError;                // written on the game thread only; dedupes the loud Udp report

	bool bInitialized = false;       // Initialize() called (guards double-init re-binding)

	// udp_token from the relay, used (re)binds the data plane after room changes.
	FString UdpHost;
	int32 UdpPort = 0;
	FString UdpToken;
	FString UdpTokenRoom;            // room the token was minted for

	// Latency: nanoseconds of the last measured round trip (atomic: written by rx thread).
	alignas(64) volatile int64 LatencyNanos = 0;
	alignas(64) volatile int64 AudioFramesReceived = 0;
	int64 PingSentMonoNs = 0;        // WebSocket ping (monotonic clock)
	int32 LastReportedLatencyUs = -1;
	alignas(64) volatile int64 WsBytesOut = 0; // v2 WS binary frames + legacy PCM bytes

	// Stats reporting: {"type":"stats","rtt_us":N} is how the relay records WS-side
	// peer latency (main.go stores peer.rttMicros only from this message), so every
	// measured round trip must (re-)report it — throttled to one send per interval.
	static constexpr int64 StatsReportIntervalNanos = 2ll * 1000000000ll; // ~2 s, matches .NET/Java SDKs
	int64 LastStatsSentMonoNs = 0;   // game thread only (WebSocket is written there)
	bool bStatsPending = false;      // a measurement arrived since the last send

	// PCM rooms have no decoder statistics, so seq gaps are counted here to keep
	// GetPacketsLost/GetLossRate honest in fallback mode.
	alignas(64) volatile int64 PcmPacketsLost = 0;

	// Cross-thread → game-thread event queue flushed by VoiceTick.
	TQueue<TSharedPtr<FCallumEvent>, EQueueMode::Mpsc> PendingEvents;

	// Playback graph: one stereo stream over all peer rings.
	UPROPERTY()
	TObjectPtr<class USoundWave> PlaybackWave;

	UPROPERTY()
	TObjectPtr<class UAudioComponent> PlaybackComponent;
};
