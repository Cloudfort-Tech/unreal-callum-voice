// Copyright Cloudfort. All Rights Reserved.

#include "Callum/VoiceClient.h"
#include "Callum/Callum.h"

#include "WebSocketsModule.h"
#include "GenericPlatform/GenericPlatformHttp.h" // FGenericPlatformHttp::UrlEncode (Core)
#include "Json.h"
#include "Serialization/JsonSerializer.h"
#include "Dom/JsonObject.h"
#include "Kismet/GameplayStatics.h"
#include "Sound/SoundWave.h"
#include "Sound/SoundBase.h"
#include "Components/AudioComponent.h"
#include "AudioStreamProxy.h" // FAudioStream / SetStreamingSoundData

// ── cross-thread event queue ─────────────────────────────────────────────────

/**
 * One game-thread notification staged by a socket thread. Blueprint delegates
 * must fire on the game thread, so the UDP receive path (and anything else off
 * thread) queues these and VoiceTick flushes them.
 */
struct FCallumEvent
{
	enum class EType : uint8
	{
		PeerJoined,
		PeerLeft,
		PeerMoved,
		Latency,
		CodecConfigured,
		Degraded,
		Transport,
		/** A bound UDP plane died: ask the relay for a token to rebuild it. */
		UdpLost,
		/** ECallumTransportMode::Udp plane down: an error, not a degradation note. */
		Error,
	};

	EType Type = EType::PeerJoined;
	FString Text;
	int32 Value = 0;
	float X = 0.0f;
	float Y = 0.0f;
	float Z = 0.0f;
};

// ── FPeerState ───────────────────────────────────────────────────────────────

void FPeerState::Enqueue(const TArray<int16>& Samples)
{
	FScopeLock Lock(&this->Lock);

	if (Length + Samples.Num() > RingBuffer.Num())
	{
		int32 Drop = Length + Samples.Num() - RingBuffer.Num();
		Length -= Drop;
	}

	for (int32 i = 0; i < Samples.Num(); i++)
	{
		RingBuffer[(WritePos + i) % RingBuffer.Num()] = Samples[i];
	}
	WritePos = (WritePos + Samples.Num()) % RingBuffer.Num();
	Length += Samples.Num();
}

double FPeerState::ComputeRms()
{
	FScopeLock Lock(&this->Lock);

	int32 Count = FMath::Min(Length, 480);
	if (Count == 0) return 0.0;

	double Sum = 0.0;
	int32 Start = (WritePos - Count + RingBuffer.Num()) % RingBuffer.Num();
	for (int32 i = 0; i < Count; i++)
	{
		double V = RingBuffer[(Start + i) % RingBuffer.Num()] / 32768.0;
		Sum += V * V;
	}
	return FMath::Sqrt(Sum / Count);
}

void FPeerState::Clear()
{
	FScopeLock Lock(&this->Lock);
	WritePos = 0;
	Length = 0;
	bIsSpeaking = false;
	RmsLevel = 0.0;
	bHasPosition = false;
	LastSeq = -1;
}

// ── helpers ──────────────────────────────────────────────────────────────────

static FString SerializeJsonObject(const TSharedRef<FJsonObject>& Object)
{
	FString Out;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
	FJsonSerializer::Serialize(Object, Writer);
	return Out;
}

/** Idempotent FTSTicker registration (period seconds; the tick fn returns false to stop itself). */
static void StartCallumTicker(FTSTicker::FDelegateHandle& Handle, UVoiceClient* Client,
	bool (UVoiceClient::*Method)(float), float PeriodSeconds)
{
	if (!Handle.IsValid())
	{
		Handle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateUObject(Client, Method), PeriodSeconds);
	}
}

static void StopCallumTicker(FTSTicker::FDelegateHandle& Handle)
{
	if (Handle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(Handle);
		Handle.Reset();
	}
}

// ── lifecycle ────────────────────────────────────────────────────────────────

UVoiceClient::UVoiceClient()
{
	UdpSink.Owner = this;

	// The three transport properties are UPROPERTYs on a UObject, so they are set
	// here rather than with in-class initializers: a Blueprint-created object has to
	// start at the documented default (Auto = today's behaviour) even if Initialize
	// is never reached.
	TransportMode = ECallumTransportMode::Auto;
	UdpHostOverride.Empty();
	UdpPortOverride = 0;
}

void UVoiceClient::Initialize(const FVoiceConfig& InConfig)
{
	// A second Initialize() swaps the audio engine: unhook AddRaw delegates from
	// the old one first so a stale capture thread cannot call into a replaced
	// owner (AddRaw is untyped as far as the engine knows).
	if (bInitialized && Audio.IsValid())
	{
		Audio->OnAudioCaptured.RemoveAll(this);
		Audio->OnError.RemoveAll(this);
	}

	Config = InConfig;

	// The config is the input, the UPROPERTYs are the live state: seeding them here
	// means a C++ caller that set FVoiceConfig::TransportMode and a Blueprint author
	// that only touches the dropdown drive the same three fields, and GetTransportMode
	// always reports what the next join will actually do.
	TransportMode = Config.TransportMode;
	UdpHostOverride = Config.UdpHostOverride;
	UdpPortOverride = Config.UdpPortOverride;
	ActiveTransportMode = TransportMode;

	Field.MinDistance = FMath::Max(0.001f, Config.SpatialMinDistance);
	Field.MaxDistance = FMath::Max(Field.MinDistance + 0.001f, Config.SpatialMaxDistance);

	Audio = CreateAudioEngine(Config.SampleRate);
	if (Audio.IsValid())
	{
		// The noise gate lives on the engine's capture float path, before any
		// encoder sees the samples, matching the Java/.NET clients.
		Audio->SetNoiseGateConfig(Config.bEnableNoiseGate, Config.NoiseGateThreshold, Config.NoiseGateHangoverMs);
		Audio->OnAudioCaptured.AddRaw(this, &UVoiceClient::OnAudioCaptured);
		Audio->OnError.AddRaw(this, &UVoiceClient::RaiseError);
	}

	if (Config.bUseOpus && !FCallumOpus::IsAvailable())
	{
		// Never a silently dead flag: say up front that Opus was asked for and
		// what will actually run instead (PCM inside v2 framing).
		RaiseDegraded(FString::Printf(TEXT("libopus not linked: %s requested but running %s in v2 framing (see README, ThirdParty/libopus)"),
			FCallumProtocol::CodecOpus, FCallumProtocol::CodecPcm16));
	}

	bInitialized = true;
}

void UVoiceClient::Initialize(const FString& ApiKey)
{
	// Quick start used by the published docs:
	//   UVoiceClient* Client = NewObject<UVoiceClient>();
	//   Client->Initialize(TEXT("your-api-key"));
	//   Client->JoinRoom(TEXT("game-lobby"));   // connects on its own
	FVoiceConfig Cfg;
	Cfg.ApiKey = ApiKey;
	Cfg.Server = TEXT("callem.cloudfort.ir"); // relay host without scheme/port
	Cfg.bUseTls = true;
	Cfg.bUseProtocolV2 = true;
	Cfg.bEnableUdp = true;
	// Quick start keeps today's behaviour: UDP when the relay issues a token, WebSocket
	// otherwise. Set the TransportMode node (or the dropdown) after this to pin it.
	Cfg.TransportMode = ECallumTransportMode::Auto;
	Cfg.bUseOpus = true; // honestly degrades to pcm16 unless libopus is vendored
	Cfg.PeerId = FString::Printf(TEXT("ue-%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	Initialize(Cfg);
}

UVoiceClient* UVoiceClient::CreateClient(UObject* WorldContextObject, const FString& ApiKey)
{
	// The world context is only an owner: the session is pumped by FTSTicker, so a
	// client created from a Blueprint without a level still connects.
	UObject* Outer = IsValid(WorldContextObject) ? WorldContextObject : GetTransientPackage();
	UVoiceClient* Client = NewObject<UVoiceClient>(Outer);
	Client->Initialize(ApiKey);
	return Client;
}

void UVoiceClient::BeginDestroy()
{
	Dispose();
	Super::BeginDestroy();
}

FString UVoiceClient::RequestedCodec() const
{
	// Ask for opus only when we can actually encode it; the room's first joiner
	// pins the codec for everyone, so over-claiming would poison the room.
	return (Config.bUseOpus && FCallumOpus::IsAvailable())
		? FString(FCallumProtocol::CodecOpus)
		: FString(FCallumProtocol::CodecPcm16);
}

void UVoiceClient::Connect()
{
	// Not `State >= Connected`: EVoiceClientState::Reconnecting sorts *after*
	// Connected in the enum, so the old guard made the auto-reconnect timer a
	// no-op. A live socket is the only thing that should short-circuit here.
	if (State == EVoiceClientState::Connected || State == EVoiceClientState::InRoom)
	{
		return;
	}
	if (WebSocket.IsValid() && (WebSocket->IsConnected() || WebSocket->IsConnecting()))
	{
		return;
	}

	StopCallumTicker(ReconnectTickerHandle);
	if (State == EVoiceClientState::Disconnected)
	{
		ReconnectAttempts = 0;
		bMayReconnect = false;
	}
	SetState(EVoiceClientState::Connecting);

	FString Scheme = Config.bUseTls ? TEXT("wss") : TEXT("ws");
	FString Url = FString::Printf(TEXT("%s://%s/ws?room=__lobby__&peer=%s&api_key=%s"),
		*Scheme, *Config.Server, *FGenericPlatformHttp::UrlEncode(Config.PeerId),
		*FGenericPlatformHttp::UrlEncode(Config.ApiKey));

	if (Config.bUseProtocolV2)
	{
		// Same query params the Java/.NET clients send; the relay pins proto/codec
		// before the first packet moves. Note: the Go relay tests spatial == "1",
		// so this is 1/0 and not true/false (main.go:484).
		Url += FString::Printf(TEXT("&proto=2&codec=%s&frame_ms=%d&spatial=%d"),
			*RequestedCodec(), Config.OpusFrameMilliseconds,
			Config.bEnableSpatialAudio ? 1 : 0);
	}

	// No subprotocol: the relay's gorilla upgrader advertises none, and a client
	// requesting one it does not offer gets a 400. ("wss" here was a bug.)
	FWebSocketsModule& WsModule = FModuleManager::LoadModuleChecked<FWebSocketsModule>(TEXT("WebSockets"));
	WebSocket = WsModule.CreateWebSocket(Url);

	WebSocket->OnConnected().AddUObject(this, &UVoiceClient::HandleWebSocketConnected);
	WebSocket->OnMessage().AddUObject(this, &UVoiceClient::HandleWebSocketMessage);
	WebSocket->OnBinaryMessage().AddUObject(this, &UVoiceClient::HandleWebSocketBinaryMessage);
	WebSocket->OnConnectionError().AddUObject(this, &UVoiceClient::HandleWebSocketError);
	WebSocket->OnClosed().AddUObject(this, &UVoiceClient::HandleWebSocketClosed);

	WebSocket->Connect();

	// Event pump: UDP rx-thread notifications are marshalled to the game thread
	// through PendingEvents on this ticker. FTSTicker (not world timers) so the
	// documented NewObject<UVoiceClient>() flow — no outer, no world — still runs.
	StartCallumTicker(EventTickerHandle, this, &UVoiceClient::VoiceTick, 0.05f);
}

void UVoiceClient::Disconnect()
{
	bMayReconnect = false;
	PrevRoom.Empty();
	bPrevMicEnabled = false;
	Cleanup();
	SetState(EVoiceClientState::Disconnected);
	OnDisconnected.Broadcast();
}

void UVoiceClient::JoinRoom(const FString& RoomId)
{
	// Note: Reconnecting compares > Connected in the enum, so compare explicitly.
	if (State != EVoiceClientState::Connected && State != EVoiceClientState::InRoom)
	{
		// Docs quick-start is Initialize(key) then JoinRoom(room) with no explicit
		// Connect(): queue the room in PrevRoom and start connecting.
		// HandleWebSocketConnected joins PrevRoom once the control channel is up.
		if (!bInitialized)
		{
			UE_LOG(LogCallum, Error, TEXT("JoinRoom before Initialize(): call Initialize first"));
			return;
		}
		if (PrevRoom != RoomId)
		{
			bPrevMicEnabled = false;
		}
		PrevRoom = RoomId;
		if (State == EVoiceClientState::Disconnected)
		{
			Connect();
		}
		return;
	}

	if (!CurrentRoom.IsEmpty())
	{
		// The join itself moves this peer on the relay, so no separate leave is sent.
		ExitRoom();
	}

	{
		// Room first: every v2 frame carries it, and the capture thread reads it
		// under the same lock.
		FScopeLock Guard(&SendLock);
		CurrentRoom = RoomId;

		// Snapshot the transport switch for this room. A mid-call SetTransportMode
		// therefore applies on the next join instead of yanking the plane out from
		// under live audio, and the fresh plane gets a fresh error report.
		ActiveTransportMode = TransportMode;
		bUdpCarryRefusedReported = false;
	}

	if (Audio.IsValid())
	{
		Audio->StartPlayback();
		EnsurePlayback();
	}

	TSharedPtr<FJsonObject> JoinObj = MakeShared<FJsonObject>();
	JoinObj->SetStringField(TEXT("type"), TEXT("join"));
	JoinObj->SetStringField(TEXT("room"), RoomId);
	JoinObj->SetStringField(TEXT("peer"), Config.PeerId);
	JoinObj->SetNumberField(TEXT("sampleRate"), Audio.IsValid() ? Audio->GetSampleRate() : 48000);
	if (Config.bUseProtocolV2)
	{
		// v2 join restates the codec ask and frame size (Java VoiceClient parity);
		// the relay's negotiated room codec comes back via hello/ack below.
		JoinObj->SetNumberField(TEXT("proto"), 2);
		JoinObj->SetStringField(TEXT("codec"), RequestedCodec());
		JoinObj->SetNumberField(TEXT("frame_ms"), Config.OpusFrameMilliseconds);
		JoinObj->SetBoolField(TEXT("spatial"), Config.bEnableSpatialAudio);
	}
	SendText(SerializeJsonObject(JoinObj.ToSharedRef()));

	if (Config.bUseProtocolV2)
	{
		Announce();          // hello in the new room: hello_ack carries its codec + peers
		RequestUdpChannel(); // room-pinned udp_token; the lobby token's ids would be dropped
	}

	SetState(EVoiceClientState::InRoom);

	// Start speaking detection ticker
	StartCallumTicker(SpeakingTickerHandle, this, &UVoiceClient::SpeakingTick, 0.08f);

	OnRoomJoined.Broadcast(RoomId);
}

void UVoiceClient::LeaveRoom()
{
	// Also when a reconnect is pending: the player left, so do not go back.
	PrevRoom.Empty();
	bPrevMicEnabled = false;
	if (CurrentRoom.IsEmpty())
	{
		return;
	}

	if (Config.bUseProtocolV2)
	{
		TSharedPtr<FJsonObject> LeaveObj = MakeShared<FJsonObject>();
		LeaveObj->SetStringField(TEXT("type"), TEXT("leave"));
		SendText(SerializeJsonObject(LeaveObj.ToSharedRef()));
	}
	ExitRoom();
}

void UVoiceClient::ExitRoom()
{
	const FString Room = CurrentRoom;
	ResetRoom();
	SetState(EVoiceClientState::Connected);
	OnRoomLeft.Broadcast(Room);
}

void UVoiceClient::ResetRoom()
{
	StopMic();
	CloseUdp(true);
	StopPlaybackGraph();

	{
		FScopeLock Guard(&SendLock);
		CurrentRoom.Empty();
		RoomCodec.Empty();
		bRoomUsesOpus = true;
		bChannelActive = false;
		bUdpCarryRefusedReported = false;
		ActiveTransportMode = TransportMode;
	}
	bReceiveUnsupportedReported = false;
	bTransmitUnsupportedReported = false;
	LastTransportError.Empty();

	StopCallumTicker(SpeakingTickerHandle);

	{
		FScopeLock Guard(&DecodersLock);
		PeerDecoders.Empty();
	}

	TArray<FString> PeerIdsCopy;
	{
		FScopeLock Guard(&PeersLock);
		Peers.GetKeys(PeerIdsCopy);
		Peers.Empty();
	}
	for (const FString& PeerId : PeerIdsCopy)
	{
		OnPeerLeft.Broadcast(PeerId);
	}

	if (Audio.IsValid())
	{
		Audio->ClearPeers();
		Audio->StopPlayback();
	}
}

void UVoiceClient::EnableMic()
{
	if (bMicEnabled)
	{
		return;
	}

	if (State != EVoiceClientState::InRoom)
	{
		UE_LOG(LogCallum, Error, TEXT("Must be in a room to enable mic"));
		return;
	}

	if (Audio.IsValid())
	{
		// Honest platform reporting: UE's Windows audio path exposes no AEC/NS/AGC,
		// so a requested flag must never look honoured in the logs. The SDK noise
		// gate (CallumAudioDsp) is the only suppression this build actually applies.
		if (Config.bEchoCancellation || Config.bNoiseSuppression || Config.bAutoGainControl)
		{
			UE_LOG(LogCallum, Warning,
				TEXT("Callum: AEC=%s NS=%s AGC=%s requested — not available on this platform; "
					"only the SDK noise gate (gate=%s) is applied"),
				Config.bEchoCancellation ? TEXT("on") : TEXT("off"),
				Config.bNoiseSuppression ? TEXT("on") : TEXT("off"),
				Config.bAutoGainControl ? TEXT("on") : TEXT("off"),
				Config.bEnableNoiseGate ? TEXT("on") : TEXT("off"));
		}

		{
			// Open the encoder before the capture thread starts so the send path
			// never races creation.
			FScopeLock Guard(&SendLock);
			CreateEncoderIfPossible();
		}

		if (!Audio->StartCapture())
		{
			RaiseError(TEXT("could not start microphone capture on this device"));
			return;
		}
		bMicEnabled = true;
		OnMicEnabled.Broadcast();
	}
}

void UVoiceClient::DisableMic()
{
	bPrevMicEnabled = false;
	if (!bMicEnabled)
	{
		return;
	}

	if (Audio.IsValid())
	{
		Audio->StopCapture();
		bMicEnabled = false;
		OnMicDisabled.Broadcast();
	}
}

bool UVoiceClient::ToggleMic()
{
	if (bMicEnabled)
	{
		DisableMic();
		return false;
	}
	else
	{
		EnableMic();
		return true;
	}
}

void UVoiceClient::StopMic()
{
	if (!bMicEnabled)
	{
		return;
	}

	if (Audio.IsValid())
	{
		Audio->StopCapture();
	}
	bMicEnabled = false;
}

void UVoiceClient::EnableSpeaker()
{
	if (bSpeakerEnabled)
	{
		return;
	}

	bSpeakerEnabled = true;
	EnsurePlayback();
	if (IsValid(PlaybackComponent))
	{
		PlaybackComponent->SetPaused(false);
	}
	// Speakerphone routing is a mobile concept; desktop UE playback goes to the
	// OS output device. Nothing is claimed here.
	OnSpeakerEnabled.Broadcast();
}

void UVoiceClient::DisableSpeaker()
{
	if (!bSpeakerEnabled)
	{
		return;
	}

	bSpeakerEnabled = false;
	if (IsValid(PlaybackComponent))
	{
		PlaybackComponent->SetPaused(true);
	}
	OnSpeakerDisabled.Broadcast();
}

bool UVoiceClient::ToggleSpeaker()
{
	if (bSpeakerEnabled)
	{
		DisableSpeaker();
		return false;
	}
	else
	{
		EnableSpeaker();
		return true;
	}
}

bool UVoiceClient::IsPeerSpeaking(const FString& PeerId) const
{
	FScopeLock Guard(&PeersLock);
	if (const TSharedPtr<FPeerState>* Peer = Peers.Find(PeerId))
	{
		return (*Peer)->bIsSpeaking;
	}
	return false;
}

TArray<FString> UVoiceClient::GetPeers() const
{
	TArray<FString> PeerIds;
	FScopeLock Guard(&PeersLock);
	Peers.GetKeys(PeerIds);
	return PeerIds;
}

void UVoiceClient::Dispose()
{
	bMayReconnect = false;
	PrevRoom.Empty();
	bPrevMicEnabled = false;
	Cleanup();

	if (Audio.IsValid())
	{
		// Stop (and join) the capture thread before unhanging the raw delegates:
		// once the thread is back, no in-flight broadcast can touch a dying `this`.
		Audio->Dispose();
		Audio->OnAudioCaptured.RemoveAll(this);
		Audio->OnError.RemoveAll(this);
		Audio.Reset();
	}
	bInitialized = false;
}

// ── transport selection ──────────────────────────────────────────────────────
//
// One switch for the audio data plane, mirrored by every Callum SDK. These write the
// request the next join reads; they never touch a bound socket, so calling any of them
// mid-call cannot drop a frame or restart the control channel.

void UVoiceClient::SetTransportMode(ECallumTransportMode InMode)
{
	TransportMode = InMode;
	// Keep the config in step so an app that reads Config back sees the truth.
	Config.TransportMode = InMode;
	UE_LOG(LogCallum, Log, TEXT("Callum transport mode set to %d (applies on the next join; live session unchanged)"),
		(int32)InMode);
}

void UVoiceClient::SetUdpEndpointOverride(const FString& InHost, int32 InPort)
{
	UdpHostOverride = InHost;
	UdpPortOverride = InPort > 0 ? InPort : 0;
	Config.UdpHostOverride = UdpHostOverride;
	Config.UdpPortOverride = UdpPortOverride;
	UE_LOG(LogCallum, Log, TEXT("Callum UDP endpoint override: host='%s' port=%d (empty/0 keeps the relay advertisement)"),
		*UdpHostOverride, UdpPortOverride);
}

bool UVoiceClient::IsUdpRequired() const
{
	return CallumTransport::RequiresUdp(TransportMode, Config.bEnableUdp);
}

ECallumTransportMode UVoiceClient::GetActiveTransportMode() const
{
	return ActiveTransportMode.load();
}

void UVoiceClient::RaiseUdpFailure(const FString& Reason)
{
	// Queued rather than broadcast: this is reached from the capture thread and the
	// UDP rx thread, and a Blueprint OnError handler may call back into the client.
	TSharedPtr<FCallumEvent> Event = MakeShared<FCallumEvent>();
	Event->Type = FCallumEvent::EType::Error;
	Event->Text = Reason;
	QueueEvent(Event);
}

// ── WebSocket handlers ───────────────────────────────────────────────────────

void UVoiceClient::SetupWebSocket()
{
	// Connect() creates the socket; kept for API continuity.
}

void UVoiceClient::HandleWebSocketConnected()
{
	SetState(EVoiceClientState::Connected);
	ReconnectAttempts = 0;
	bMayReconnect = true;
	OnConnected.Broadcast();

	if (Config.bUseProtocolV2)
	{
		Announce();

		StartCallumTicker(PingTickerHandle, this, &UVoiceClient::PingTick,
			FMath::Max(0.25f, Config.PingIntervalSeconds));
	}

	if (!PrevRoom.IsEmpty())
	{
		FString Room = PrevRoom;
		bool bRestoreMic = bPrevMicEnabled;
		PrevRoom.Empty();
		bPrevMicEnabled = false;

		JoinRoom(Room);
		if (bRestoreMic)
		{
			EnableMic();
		}
	}
}

void UVoiceClient::Announce()
{
	TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("type"), TEXT("hello"));
	Root->SetNumberField(TEXT("proto"), 2);
	Root->SetStringField(TEXT("codec"), RequestedCodec());
	Root->SetNumberField(TEXT("frame_ms"), Config.OpusFrameMilliseconds);
	Root->SetBoolField(TEXT("spatial"), Config.bEnableSpatialAudio);
	Root->SetNumberField(TEXT("bitrate_bps"), Config.OpusBitrate);
	Root->SetNumberField(TEXT("ts_ns"), (double)FCallumProtocol::UnixTimeNanos());
	SendText(SerializeJsonObject(Root.ToSharedRef()));
}

void UVoiceClient::RequestUdpChannel()
{
	// WebSocket mode does not even ask: the token would only be an offer to open a
	// socket this mode is not allowed to create. BindUdpFromToken refuses one that
	// arrives unsolicited, so the relay cannot defeat the switch either way.
	if (!CallumTransport::AllowsUdp(ActiveTransportMode.load(), Config.bEnableUdp)
		|| State < EVoiceClientState::Connected)
	{
		return;
	}
	TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("type"), TEXT("udp_token_refresh"));
	SendText(SerializeJsonObject(Root.ToSharedRef()));
}

void UVoiceClient::SendText(const FString& Json)
{
	if (WebSocket.IsValid() && WebSocket->IsConnected())
	{
		WebSocket->Send(Json);
	}
}

void UVoiceClient::HandleWebSocketMessage(const FString& Message)
{
	TSharedPtr<FJsonObject> JsonObj;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Message), JsonObj) || !JsonObj.IsValid())
	{
		return;
	}

	FString Type;
	JsonObj->TryGetStringField(TEXT("type"), Type);

	if (Type == TEXT("hello_ack") || Type == TEXT("join_ack"))
	{
		// The room's pinned codec is authoritative; obey it and say so when it
		// differs from what we asked for. join_ack carries the same fields after a
		// room switch, so a switch re-pins the encoder without waiting for a hello.
		FString Codec;
		JsonObj->TryGetStringField(TEXT("codec"), Codec);
		if (!Codec.IsEmpty())
		{
			ConfigureRoom(Codec);
		}

		AnnounceRoomMembers(JsonObj);

		// The relay pushes its credential at connect, while this client has no room
		// yet, and TryBindUdp refuses to bind without one (the room travels in the
		// UDP handshake). This answer is the first message that arrives with both,
		// so the fast plane is brought up here rather than in JoinRoom, where the
		// handshake wait would stall the documented node.
		TryBindUdp();
	}
	else if (Type == TEXT("udp_token"))
	{
		FString Host;
		JsonObj->TryGetStringField(TEXT("host"), Host);
		const double Port = JsonObj->HasField(TEXT("port")) ? JsonObj->GetNumberField(TEXT("port")) : 0.0;
		FString Token;
		JsonObj->TryGetStringField(TEXT("token"), Token);
		FString RoomCodec;
		JsonObj->TryGetStringField(TEXT("room_codec"), RoomCodec);
		BindUdpFromToken(Host, (int32)Port, Token, RoomCodec);
	}
	else if (Type == TEXT("pong"))
	{
		// WS pong is measured on the monotonic clock; a bound UDP session has a
		// fresher, data-plane-specific number and wins.
		if (!(Udp.IsValid() && Udp->IsBound()) && PingSentMonoNs > 0)
		{
			const int64 Rtt = MonotonicNanos() - PingSentMonoNs;
			FPlatformAtomics::AtomicStore(&LatencyNanos, Rtt);
			TSharedPtr<FCallumEvent> Event = MakeShared<FCallumEvent>();
			Event->Type = FCallumEvent::EType::Latency;
			Event->Value = (int32)(Rtt / 1000);
			QueueEvent(Event);
		}
	}
	else if (Type == TEXT("error"))
	{
		FString Reason;
		JsonObj->TryGetStringField(TEXT("error"), Reason);

		FString Request;
		JsonObj->TryGetStringField(TEXT("request"), Request);
		if (Request == TEXT("join"))
		{
			// The relay refused a join (room full, room limit of the plan). The client is
			// already "in" that room locally, so undo it instead of leaving it silent.
			FString Room;
			JsonObj->TryGetStringField(TEXT("room"), Room);
			if (!Room.IsEmpty() && Room == CurrentRoom)
			{
				ExitRoom();
			}
			RaiseError(FString::Printf(TEXT("Could not join room '%s': %s"), *Room, *Reason));
			return;
		}
		RaiseError(Reason.IsEmpty() ? TEXT("server error") : Reason);
	}
}

void UVoiceClient::HandleWebSocketBinaryMessage(const void* Data, SIZE_T Size, bool bIsLastFragment)
{
	BinaryFragments.Append(static_cast<const uint8*>(Data), (int32)Size);
	if (!bIsLastFragment)
	{
		return;
	}
	const TArray<uint8> Frame = MoveTemp(BinaryFragments);
	BinaryFragments.Reset();
	HandleBinaryFrame(Frame);
}

void UVoiceClient::HandleBinaryFrame(const TArray<uint8>& Data)
{
	const int32 Size = Data.Num();
	if (Size <= 0)
	{
		return;
	}
	const uint8* Bytes = Data.GetData();

	if (Config.bUseProtocolV2)
	{
		FCallumPacket Packet;
		if (FCallumProtocol::TryDecode(Bytes, Size, Packet))
		{
			HandleV2Packet(Packet, true);
			return;
		}
		// Not v2 framing: the room still holds legacy peers; fall through.
	}

	// ── legacy v1: [roomLen][room][peerLen][peer][PCM] ──
	if (Size < 4)
	{
		return;
	}
	int32 RoomLen = Bytes[0];
	if (Size < 2 + RoomLen)
	{
		return;
	}

	int32 PeerLen = Bytes[1 + RoomLen];
	if (Size < 2 + RoomLen + PeerLen)
	{
		return;
	}

	ANSICHAR PeerBuf[FCallumProtocol::MaxIdBytes + 1];
	FMemory::Memcpy(PeerBuf, &Bytes[2 + RoomLen], PeerLen);
	PeerBuf[PeerLen] = '\0';
	FString PeerId = FString(UTF8_TO_TCHAR(PeerBuf));
	if (PeerId == Config.PeerId) return;

	int32 AudioOffset = 2 + RoomLen + PeerLen;
	int32 AudioLen = Size - AudioOffset;
	if (AudioLen == 0) return;

	int32 SampleCount = AudioLen / 2;
	TArray<int16> Samples;
	Samples.SetNum(SampleCount);
	FMemory::Memcpy(Samples.GetData(), &Bytes[AudioOffset], AudioLen);

	HandlePeerAudio(PeerId, Samples);
}

void UVoiceClient::HandleV2Packet(const FCallumPacket& Packet, bool bViaWebSocket)
{
	switch (Packet.Type)
	{
	case FCallumProtocol::TypeAck:
	{
		// A binary ack over the WebSocket is the room codec answer (join path).
		(void)bViaWebSocket;
		TArray<ANSICHAR> Ansi;
		Ansi.Append((const ANSICHAR*)Packet.Payload.GetData(), Packet.Payload.Num());
		Ansi.Add('\0');
		const FString Json = FString(UTF8_TO_TCHAR(Ansi.GetData()));
		TSharedPtr<FJsonObject> Root;
		if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) && Root.IsValid())
		{
			FString Codec;
			Root->TryGetStringField(TEXT("codec"), Codec);
			if (!Codec.IsEmpty())
			{
				ConfigureRoom(Codec);
			}
		}
		break;
	}

	case FCallumProtocol::TypeAudio:
	{
		uint32 Seq = 0;
		if (!FCallumProtocol::ReadAudioSeq(Packet.Payload, Seq))
		{
			break;
		}
		TArray<uint8> Frame;
		FCallumProtocol::GetAudioFrame(Packet.Payload, Frame);
		HandleAudioPayload(Packet.PeerId, Seq, Frame.GetData(), Frame.Num());
		break;
	}

	case FCallumProtocol::TypeSpatial:
	{
		TArray<ANSICHAR> Ansi;
		Ansi.Append((const ANSICHAR*)Packet.Payload.GetData(), Packet.Payload.Num());
		Ansi.Add('\0');
		HandleSpatialPayload(Packet.PeerId, FString(UTF8_TO_TCHAR(Ansi.GetData())));
		break;
	}

	case FCallumProtocol::TypeError:
	{
		TArray<ANSICHAR> Ansi;
		Ansi.Append((const ANSICHAR*)Packet.Payload.GetData(), Packet.Payload.Num());
		Ansi.Add('\0');
		RaiseDegraded(FString::Printf(TEXT("relay error on data plane: %s"), *FString(UTF8_TO_TCHAR(Ansi.GetData()))));
		break;
	}

	default:
		// ping/pong/bye on this transport are not addressed to us here.
		break;
	}
}

void UVoiceClient::HandleWebSocketClosed(int32 StatusCode, const FString& Reason, bool bWasClean)
{
	if (StatusCode == 1008 || StatusCode == 4001)
	{
		bMayReconnect = false; // trying the same key again cannot help
		OnAuthFailed.Broadcast(Reason);
	}

	HandleDisconnect();
}

void UVoiceClient::HandleWebSocketError(const FString& Error)
{
	RaiseError(Error);
	if (State != EVoiceClientState::Connecting)
	{
		return; // an open socket reports its end through OnClosed
	}

	// The upgrade failed, and no OnClosed follows. libwebsockets reports a refused key in words.
	if (Error.Contains(TEXT("401")) || Error.Contains(TEXT("403")) || Error.Contains(TEXT("unauthorized")))
	{
		bMayReconnect = false;
		OnAuthFailed.Broadcast(Error);
	}
	HandleDisconnect();
}

void UVoiceClient::ReleaseWebSocket()
{
	if (!WebSocket.IsValid())
	{
		return;
	}
	WebSocket->OnConnected().RemoveAll(this);
	WebSocket->OnMessage().RemoveAll(this);
	WebSocket->OnBinaryMessage().RemoveAll(this);
	WebSocket->OnConnectionError().RemoveAll(this);
	WebSocket->OnClosed().RemoveAll(this);
	RetiredWebSocket = WebSocket;
	WebSocket.Reset();
	BinaryFragments.Reset();
}

void UVoiceClient::HandleDisconnect()
{
	if (State == EVoiceClientState::Connected || State == EVoiceClientState::InRoom)
	{
		// A failed attempt lands here again and must keep what was saved the first time.
		PrevRoom = CurrentRoom;
		bPrevMicEnabled = bMicEnabled.load();
	}
	ResetRoom();
	StopCallumTicker(PingTickerHandle);
	ReleaseWebSocket();

	if (bMayReconnect && Config.bAutoReconnect)
	{
		if (ReconnectAttempts < Config.MaxReconnectAttempts)
		{
			++ReconnectAttempts;
			SetState(EVoiceClientState::Reconnecting);
			OnReconnecting.Broadcast(ReconnectAttempts);

			// One-shot countdown ticker (world timers need a world; this does not).
			ReconnectCountdown = FMath::Max(0.5f, Config.ReconnectDelaySeconds);
			StartCallumTicker(ReconnectTickerHandle, this, &UVoiceClient::ReconnectTick, 0.25f);
			return;
		}
	}

	PrevRoom.Empty();
	bPrevMicEnabled = false;
	SetState(EVoiceClientState::Disconnected);
	OnDisconnected.Broadcast();
}

// ── v2 room/codec state ──────────────────────────────────────────────────────

void UVoiceClient::ConfigureRoom(const FString& Codec)
{
	bool bChanged = false;
	{
		FScopeLock Guard(&SendLock);
		if (!bChannelActive.load() || !RoomCodec.Equals(Codec, ESearchCase::IgnoreCase))
		{
			bChanged = true;
		}
		RoomCodec = Codec;
		bRoomUsesOpus = Codec.Equals(TEXT("opus"), ESearchCase::IgnoreCase);
		bChannelActive = true; // the room speaks v2 from the first ack on
	}

	if (!bChanged)
	{
		return;
	}

	UE_LOG(LogCallum, Log, TEXT("Callum v2: room codec configured to %s"), *Codec);
	TSharedPtr<FCallumEvent> Event = MakeShared<FCallumEvent>();
	Event->Type = FCallumEvent::EType::CodecConfigured;
	Event->Text = Codec;
	QueueEvent(Event);

	if (bRoomUsesOpus && !FCallumOpus::IsAvailable() && !bReceiveUnsupportedReported)
	{
		bReceiveUnsupportedReported = true;
		RaiseDegraded(TEXT("room codec is opus but libopus is not linked: remote audio cannot be decoded; drop the SDK into ThirdParty/libopus (README)"));
	}
}

// ── receive path ─────────────────────────────────────────────────────────────

void UVoiceClient::HandleAudioPayload(const FString& PeerId, uint32 Seq, const uint8* Frame, int32 FrameLen)
{
	if (FrameLen <= 0 || PeerId == Config.PeerId)
	{
		return;
	}
	FPlatformAtomics::InterlockedAdd(&AudioFramesReceived, 1);

	bool bOpus;
	{
		FScopeLock Guard(&SendLock);
		bOpus = bRoomUsesOpus;
	}

	TArray<int16> Pcm;
	if (bOpus)
	{
		if (!FCallumOpus::IsAvailable())
		{
			return; // already reported once by ConfigureRoom
		}

		TSharedPtr<FCallumOpusDecoder> Decoder;
		{
			FScopeLock Guard(&DecodersLock);
			if (TSharedPtr<FCallumOpusDecoder>* Found = PeerDecoders.Find(PeerId))
			{
				Decoder = *Found;
			}
			else
			{
				Decoder = MakeShared<FCallumOpusDecoder>();
				FString Err;
				if (!Decoder->Open(Config.SampleRate, Config.OpusFrameMilliseconds, Config.ExpectedPacketLossPercent, Err))
				{
					UE_LOG(LogCallum, Warning, TEXT("Callum opus decoder for %s: %s"), *PeerId, *Err);
					return;
				}
				PeerDecoders.Add(PeerId, Decoder);
			}
		}

		// Sequence-gap handling (FEC recovery + one-frame-at-a-time concealment,
		// capped at 3) lives inside the decoder, same as the Java codec.
		Decoder->Decode(Seq, Frame, FrameLen, Pcm);
	}
	else
	{
		// pcm16: little-endian int16 mono — bytes go straight into the ring on
		// every UE-supported platform (all little-endian).

		// No decoder means no decoder statistics; count seq gaps here so
		// GetPacketsLost/GetLossRate stay honest in PCM fallback rooms.
		{
			FScopeLock Guard(&PeersLock);
			TSharedPtr<FPeerState>* Peer = Peers.Find(PeerId);
			if (Peer && Peer->IsValid())
			{
				// Modular difference so the uint32 seq wrap is not counted as a loss.
				const int32 Gap = (int32)(Seq - (uint32)(*Peer)->LastSeq);
				if ((*Peer)->LastSeq >= 0 && Gap > 1)
				{
					FPlatformAtomics::InterlockedAdd(&PcmPacketsLost, Gap - 1);
				}
				(*Peer)->LastSeq = (int64)Seq;
			}
			else
			{
				TSharedPtr<FPeerState> New = MakeShareable(new FPeerState(PeerId));
				New->LastSeq = (int64)Seq;
				Peers.Add(PeerId, New);
			}
		}

		const int32 Count = FrameLen / 2;
		Pcm.SetNumUninitialized(Count);
		FMemory::Memcpy(Pcm.GetData(), Frame, Count * 2);
	}

	HandlePeerAudio(PeerId, Pcm);
}

void UVoiceClient::HandlePeerAudio(const FString& PeerId, const TArray<int16>& Samples)
{
	bool bNewPeer = false;
	{
		FScopeLock Guard(&PeersLock);
		if (!Peers.Contains(PeerId))
		{
			Peers.Add(PeerId, MakeShareable(new FPeerState(PeerId)));
			bNewPeer = true;
		}

		if (TSharedPtr<FPeerState>* Peer = Peers.Find(PeerId))
		{
			(*Peer)->Enqueue(Samples);
		}
	}

	if (bNewPeer)
	{
		TSharedPtr<FCallumEvent> Event = MakeShared<FCallumEvent>();
		Event->Type = FCallumEvent::EType::PeerJoined;
		Event->Text = PeerId;
		QueueEvent(Event);
	}

	if (Audio.IsValid())
	{
		Audio->EnqueuePeerAudio(PeerId, Samples);
	}
}

void UVoiceClient::AnnounceRoomMembers(const TSharedPtr<FJsonObject>& Json)
{
	// The relay names the room's members in its handshake / room-switch answer. A
	// peer that has not spoken yet is still in the room, and a client that lists
	// only the streams it can hear tells the game the call never connected.
	const TArray<TSharedPtr<FJsonValue>>* Listed = nullptr;
	if (!Json->TryGetArrayField(TEXT("peers"), Listed) || Listed == nullptr)
	{
		return;
	}

	// hello_ack carries no room field, join_ack echoes it. An answer about a room
	// this client already left must not repopulate the list.
	FString EchoedRoom;
	Json->TryGetStringField(TEXT("room"), EchoedRoom);
	FString RoomNow;
	{
		FScopeLock Guard(&SendLock);
		RoomNow = CurrentRoom;
	}
	if (RoomNow.IsEmpty() || (!EchoedRoom.IsEmpty() && EchoedRoom != RoomNow))
	{
		return;
	}

	for (const TSharedPtr<FJsonValue>& Value : *Listed)
	{
		if (!Value.IsValid() || Value->Type != EJson::String)
		{
			continue;
		}

		const FString PeerId = Value->AsString();
		if (PeerId.IsEmpty() || PeerId == Config.PeerId)
		{
			continue;
		}

		bool bNewPeer = false;
		{
			FScopeLock Guard(&PeersLock);
			if (!Peers.Contains(PeerId))
			{
				Peers.Add(PeerId, MakeShareable(new FPeerState(PeerId)));
				bNewPeer = true;
			}
		}

		if (bNewPeer)
		{
			TSharedPtr<FCallumEvent> Event = MakeShared<FCallumEvent>();
			Event->Type = FCallumEvent::EType::PeerJoined;
			Event->Text = PeerId;
			QueueEvent(Event);
		}
	}
}

void UVoiceClient::HandleSpatialPayload(const FString& PeerId, const FString& Json)
{
	if (PeerId == Config.PeerId || Json.IsEmpty())
	{
		return;
	}

	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid())
	{
		return;
	}

	const float X = (float)Root->GetNumberField(TEXT("x"));
	const float Y = (float)Root->GetNumberField(TEXT("y"));
	const float Z = (float)Root->GetNumberField(TEXT("z"));
	const float Gain = Root->HasField(TEXT("gain")) ? (float)Root->GetNumberField(TEXT("gain")) : 1.0f;

	{
		FScopeLock Guard(&PeersLock);
		TSharedPtr<FPeerState> State;
		if (TSharedPtr<FPeerState>* Found = Peers.Find(PeerId))
		{
			State = *Found;
		}
		else
		{
			State = MakeShareable(new FPeerState(PeerId));
			Peers.Add(PeerId, State);
		}
		State->bHasPosition = true;
		State->X = X;
		State->Y = Y;
		State->Z = Z;
		State->Gain = Gain;
	}

	RecomputePeerGains(PeerId);

	TSharedPtr<FCallumEvent> Event = MakeShared<FCallumEvent>();
	Event->Type = FCallumEvent::EType::PeerMoved;
	Event->Text = PeerId;
	Event->X = X;
	Event->Y = Y;
	Event->Z = Z;
	QueueEvent(Event);
}

// ── spatial audio ────────────────────────────────────────────────────────────

void UVoiceClient::SetPeerPosition(const FString& PeerId, float X, float Y, float Z, float Gain)
{
	{
		FScopeLock Guard(&PeersLock);
		TSharedPtr<FPeerState>* Found = Peers.Find(PeerId);
		TSharedPtr<FPeerState> State;
		if (Found)
		{
			State = *Found;
		}
		else
		{
			State = MakeShareable(new FPeerState(PeerId));
			Peers.Add(PeerId, State);
		}
		State->bHasPosition = true;
		State->X = X;
		State->Y = Y;
		State->Z = Z;
		State->Gain = Gain;
	}
	RecomputePeerGains(PeerId);
}

void UVoiceClient::SetListenerPosition(float X, float Y, float Z, float YawRadians)
{
	FScopeLock Guard(&PeersLock); // guards Field too: rx threads read it for gains
	Field.SetPosition(X, Y, Z);
	Field.YawRadians = YawRadians;
}

FString UVoiceClient::BuildSpatialJson(float X, float Y, float Z, float Gain) const
{
	// Java/web number style: positions trimmed to 4 decimals, gain to 3, with
	// trailing zeros dropped and integers un-suffixed, so the packet hex-matches.
	return FString::Printf(TEXT("{\"x\":%s,\"y\":%s,\"z\":%s,\"gain\":%s}"),
		*FCallumProtocol::TrimFloat(X, 4),
		*FCallumProtocol::TrimFloat(Y, 4),
		*FCallumProtocol::TrimFloat(Z, 4),
		*FCallumProtocol::TrimFloat(Gain, 3));
}

void UVoiceClient::PublishListenerPosition(float X, float Y, float Z, float Gain)
{
	SetListenerPosition(X, Y, Z, Field.YawRadians);

	if (!Config.bEnableSpatialAudio || !Config.bUseProtocolV2)
	{
		return;
	}

	const FString Json = BuildSpatialJson(X, Y, Z, Gain);
	{
		FScopeLock Guard(&SendLock);
		if (Udp.IsValid() && Udp->IsBound())
		{
			Udp->SendSpatial(Json);
		}
		else if (WebSocket.IsValid() && WebSocket->IsConnected())
		{
			const TArray<uint8> Packet = FCallumProtocol::EncodeSpatial(CurrentRoom, Config.PeerId, Json);
			if (Packet.Num() > 0)
			{
				WebSocket->Send(Packet.GetData(), Packet.Num(), /*bIsBinary=*/true);
				FPlatformAtomics::InterlockedAdd(&WsBytesOut, (int64)Packet.Num());
			}
		}
	}
}

void UVoiceClient::RecomputePeerGains(const FString& PeerId)
{
	if (!Audio.IsValid())
	{
		return;
	}

	float Left = 1.0f;
	float Right = 1.0f;
	{
		FScopeLock Guard(&PeersLock);
		if (Config.bEnableSpatialAudio)
		{
			if (const TSharedPtr<FPeerState>* Peer = Peers.Find(PeerId))
			{
				const FCallumSpatialGains Gains = Field.GainsFor((*Peer)->X, (*Peer)->Y, (*Peer)->Z, (*Peer)->Gain);
				Left = Gains.Left;
				Right = Gains.Right;
			}
		}
	}
	Audio->SetPeerSpatialGains(PeerId, Left, Right);
}

// ── send path ────────────────────────────────────────────────────────────────

void UVoiceClient::OnAudioCaptured(const TArray<int16>& Samples)
{
	// Runs on the audio capture thread; the engine already ran the noise gate on
	// the float path, so silent blocks never arrive here at all.
	if (!bMicEnabled)
	{
		return;
	}

	if (Config.bUseProtocolV2)
	{
		SendCaptured(Samples);
		return;
	}

	// v1 legacy: raw PCM over the WebSocket, exactly as the first plugin release.
	if (!WebSocket.IsValid() || !WebSocket->IsConnected())
	{
		return;
	}
	TArray<uint8> Bytes;
	Bytes.SetNum(Samples.Num() * 2);
	FMemory::Memcpy(Bytes.GetData(), Samples.GetData(), Bytes.Num());
	WebSocket->Send(Bytes.GetData(), Bytes.Num(), /*bIsBinary=*/true);
	FPlatformAtomics::InterlockedAdd(&WsBytesOut, (int64)Bytes.Num());
}

void UVoiceClient::CreateEncoderIfPossible()
{
	if (!Config.bUseOpus || !FCallumOpus::IsAvailable())
	{
		return;
	}
	if (Encoder.IsValid())
	{
		return;
	}

	Encoder = MakeUnique<FCallumOpusEncoder>();
	FString Err;
	const bool bOk = Encoder->Open(Config.SampleRate, Config.OpusFrameMilliseconds, Config.OpusBitrate,
		Config.OpusComplexity, Config.bEnableOpusFec, Config.ExpectedPacketLossPercent,
		Config.bEnableOpusDtx, Err);
	if (!bOk)
	{
		UE_LOG(LogCallum, Warning, TEXT("Callum opus encoder: %s"), *Err);
		Encoder.Reset();
	}
	else
	{
		// Report what the encoder accepted, not what was asked for.
		UE_LOG(LogCallum, Log, TEXT("Callum opus encoder: %d Hz %d ms, FEC=%s, DTX=%s, loss=%d%%"),
			Config.SampleRate, Config.OpusFrameMilliseconds,
			Encoder->UsesInbandFec() ? TEXT("on") : TEXT("off"),
			Encoder->UsesDtx() ? TEXT("on") : TEXT("off"),
			Encoder->LossPercent());
	}
}

void UVoiceClient::SendCaptured(const TArray<int16>& Samples)
{
	FScopeLock Guard(&SendLock);

	if (CurrentRoom.IsEmpty())
	{
		return; // v2 frames are room-addressed; lobby stays quiet
	}

	// No bChannelActive gate here: v2 frames go out once the room is joined even
	// before the first ack — the relay separates v1 and v2 peers anyway
	// (main.go broadcastRaw), matching how VoiceChannelV2.java emits.

	auto SendOne = [&](uint32 Seq, const uint8* Data, int32 Len)
	{
		if (Len + FCallumProtocol::SeqHeaderBytes > FCallumProtocol::MaxPayloadBytes)
		{
			// Over-cap audio is refused before either plane is tried: Encode would drop
			// the frame anyway, and a refused UDP send reads as "UDP is down" under
			// ECallumTransportMode::Udp. Warned once because this repeats every frame.
			static bool bOverCapWarned = false;
			if (!bOverCapWarned)
			{
				bOverCapWarned = true;
				UE_LOG(LogCallum, Warning, TEXT("Callum: %d-byte audio frame exceeds the %d-byte cap, frames dropped"),
					Len + FCallumProtocol::SeqHeaderBytes, FCallumProtocol::MaxPayloadBytes);
			}
			return;
		}
		if (Udp.IsValid() && Udp->IsBound() && Udp->SendAudio(Seq, Data, Len))
		{
			return; // UDP data plane: the fast path the whole protocol exists for
		}
		// TransportMode::Udp makes the plane a requirement, not a preference: an
		// unbound UDP socket is an outage, and quietly threading audio through TCP
		// is exactly what the mode exists to prevent. Reported once per plane.
		if (!CallumTransport::CarriesAudioOverWebSocket(ActiveTransportMode.load(), Config.bEnableUdp))
		{
			if (!bUdpCarryRefusedReported)
			{
				bUdpCarryRefusedReported = true;
				RaiseUdpFailure(TEXT("UDP required but not bound: microphone frames are dropped instead of"
					" carried over the WebSocket (ECallumTransportMode::Udp; use Auto to allow the fallback)"));
			}
			return;
		}
		if (WebSocket.IsValid() && WebSocket->IsConnected())
		{
			const TArray<uint8> Packet = FCallumProtocol::EncodeAudio(CurrentRoom, Config.PeerId, Seq, Data, Len);
			if (Packet.Num() > 0)
			{
				WebSocket->Send(Packet.GetData(), Packet.Num(), /*bIsBinary=*/true);
				FPlatformAtomics::InterlockedAdd(&WsBytesOut, (int64)Packet.Num());
			}
		}
	};

	if (bRoomUsesOpus)
	{
		if (!Encoder.IsValid())
		{
			CreateEncoderIfPossible();
		}
		if (!Encoder.IsValid())
		{
			if (!bTransmitUnsupportedReported)
			{
				bTransmitUnsupportedReported = true;
				RaiseDegraded(TEXT("room codec is opus but no encoder is available: microphone audio is muted rather than sending what the room cannot decode"));
			}
			return;
		}
		Encoder->Encode(Samples, [&](const uint8* Data, int32 Len)
		{
			SendOne(++SendSeq, Data, Len);
		});
	}
	else
	{
		// pcm16 in v2 framing: int16 little-endian mono plus the BE sequence header.
		SendOne(++SendSeq, reinterpret_cast<const uint8*>(Samples.GetData()), Samples.Num() * 2);
	}
}

// ── UDP data plane ───────────────────────────────────────────────────────────

void UVoiceClient::BindUdpFromToken(const FString& Host, int32 Port, const FString& Token, const FString& RoomCodec)
{
	// The mode gate, part one: WebSocket mode never reaches the socket, even though
	// the relay keeps pushing tokens. The room codec is still honoured — it governs
	// the frames we put on the WebSocket, which is the whole point of the mode.
	if (!CallumTransport::AllowsUdp(ActiveTransportMode.load(), Config.bEnableUdp))
	{
		if (!RoomCodec.IsEmpty())
		{
			ConfigureRoom(RoomCodec);
		}
		return;
	}
	if (Token.IsEmpty())
	{
		return;
	}

	if (!RoomCodec.IsEmpty())
	{
		ConfigureRoom(RoomCodec);
	}

	UdpHost = Host;
	UdpPort = Port;
	UdpToken = Token;
	TryBindUdp();
}

void UVoiceClient::TryBindUdp()
{
	// Called on the game thread from the udp_token handler.
	FString RoomAtBind;
	FString Host;
	int32 Port = 0;
	bool bNoEndpoint = false;
	{
		FScopeLock Guard(&SendLock);
		// The mode gate, part two, next to the socket itself: no channel is created
		// in a mode that forbids UDP.
		if (!CallumTransport::AllowsUdp(ActiveTransportMode.load(), Config.bEnableUdp))
		{
			return;
		}
		if (UdpToken.IsEmpty() || CurrentRoom.IsEmpty())
		{
			return; // bind once the client actually joins a room
		}
		if (Udp.IsValid() && UdpTokenRoom == CurrentRoom && Udp->IsBound())
		{
			return;
		}

		// The override beats the relay advertisement in both directions: the domain
		// the control channel came from may not answer UDP at all (README, transport
		// selection), and a deliberate override is never quietly dropped.
		Host = CallumTransport::ResolveHost(UdpHost, UdpHostOverride);
		Port = CallumTransport::ResolvePort(UdpPort, UdpPortOverride);
		if (Host.IsEmpty() || Port <= 0)
		{
			bNoEndpoint = true;
		}
		else
		{
			RoomAtBind = CurrentRoom;
			bUdpCarryRefusedReported = false; // a fresh plane earns a fresh report
		}
	}

	if (bNoEndpoint)
	{
		const FString Reason = FString::Printf(TEXT("UDP data plane has no usable endpoint: host='%s' port=%d."
			" Set UdpHostOverride/UdpPortOverride (the relay's advertisement plus the override decide this)"
			" or use ECallumTransportMode::WebSocket."), *Host, Port);
		if (CallumTransport::RequiresUdp(ActiveTransportMode.load(), Config.bEnableUdp))
		{
			UE_LOG(LogCallum, Error, TEXT("Callum UDP: %s"), *Reason);
			RaiseUdpFailure(Reason);
		}
		else
		{
			RaiseDegraded(Reason);
		}
		return;
	}

	TUniquePtr<FCallumUdpChannel> Old;
	{
		FScopeLock Guard(&SendLock);
		Old = MoveTemp(Udp);
		UdpTokenRoom.Empty();
	}
	Old.Reset(); // join the old rx thread outside the lock, same reason as CloseUdp

	// The relay authenticates the ids from the handshake and drops any later
	// packet whose room/peer header differs (udp_v2.go relayUDPData), so the
	// data plane re-binds on every room switch with the room-pinned token.
	TUniquePtr<FCallumUdpChannel> NewChannel = MakeUnique<FCallumUdpChannel>();
	FCallumUdpHandshake Handshake;
	Handshake.Token = UdpToken;
	Handshake.RoomId = RoomAtBind;
	Handshake.PeerId = Config.PeerId;
	Handshake.Codec = RequestedCodec();
	Handshake.FrameMs = Config.OpusFrameMilliseconds;
	Handshake.bSpatial = Config.bEnableSpatialAudio;
	Handshake.BitrateBps = Config.OpusBitrate;

	if (!NewChannel->Start(Host, Port, Handshake, Config.UdpHandshakeTimeoutSeconds, &UdpSink))
	{
		return; // NewChannel tears down; OnUdpFailed already reported
	}

	{
		FScopeLock Guard(&SendLock);
		Udp = MoveTemp(NewChannel);
		UdpTokenRoom = RoomAtBind;
	}
}

void UVoiceClient::CloseUdp(bool bSendBye)
{
	// Stop() itself sends the best-effort bye; the parameter documents intent at
	// call sites the way the Java close() distinguishes leave vs teardown.
	(void)bSendBye;

	TUniquePtr<FCallumUdpChannel> Old;
	{
		FScopeLock Guard(&SendLock);
		Old = MoveTemp(Udp);
		UdpTokenRoom.Empty();
	}
	// Join the receive thread outside SendLock: the rx thread may be parked in a
	// callback that needs the same lock, and Stop() waits for it to finish.
	Old.Reset();
}

// ── FCallumUdpListener (receive thread) ──────────────────────────────────────

void UVoiceClient::OnUdpAudio(const FString& PeerId, uint32 Seq, const TArray<uint8>& Frame)
{
	HandleAudioPayload(PeerId, Seq, Frame.GetData(), Frame.Num());
}

void UVoiceClient::OnUdpSpatial(const FString& PeerId, const FString& Json)
{
	HandleSpatialPayload(PeerId, Json);
}

void UVoiceClient::OnUdpRoundTrip(int64 RttNanos)
{
	FPlatformAtomics::AtomicStore(&LatencyNanos, RttNanos);
	TSharedPtr<FCallumEvent> Event = MakeShared<FCallumEvent>();
	Event->Type = FCallumEvent::EType::Latency;
	Event->Value = (int32)(RttNanos / 1000);
	QueueEvent(Event);
}

void UVoiceClient::OnUdpAcknowledged(const FString& Codec, bool bRoomSpatial)
{
	(void)bRoomSpatial;
	TSharedPtr<FCallumEvent> Event = MakeShared<FCallumEvent>();
	Event->Type = FCallumEvent::EType::Transport;
	Event->Text = TEXT("udp");
	QueueEvent(Event);
	ConfigureRoom(Codec);
}

void UVoiceClient::OnUdpFailed(const FString& Reason, bool bWasCarrying)
{
	// Runs on the UDP rx thread; everything below is queued, nothing broadcasts here.
	if (bWasCarrying)
	{
		// It was working and died (network change): ask for one fresh attempt. If that
		// fails too, the relay's next renewed token tries again.
		TSharedPtr<FCallumEvent> Lost = MakeShared<FCallumEvent>();
		Lost->Type = FCallumEvent::EType::UdpLost;
		QueueEvent(Lost);
	}
	if (CallumTransport::RequiresUdp(ActiveTransportMode.load(), Config.bEnableUdp))
	{
		// Required plane: an error, and deliberately no "websocket" transport event —
		// claiming that would advertise a fallback this mode refuses to use.
		UE_LOG(LogCallum, Error, TEXT("Callum UDP required and unavailable: %s"), *Reason);
		RaiseUdpFailure(FString::Printf(TEXT("UDP data plane required but unavailable: %s;"
			" audio is not carried over the WebSocket in ECallumTransportMode::Udp"), *Reason));
		return;
	}

	UE_LOG(LogCallum, Log, TEXT("Callum UDP: %s — continuing on the WebSocket data path"), *Reason);
	TSharedPtr<FCallumEvent> Event = MakeShared<FCallumEvent>();
	Event->Type = FCallumEvent::EType::Degraded;
	Event->Text = FString::Printf(TEXT("UDP data plane unavailable: %s; audio continues over the WebSocket"), *Reason);
	QueueEvent(Event);
	TSharedPtr<FCallumEvent> Transport = MakeShared<FCallumEvent>();
	Transport->Type = FCallumEvent::EType::Transport;
	Transport->Text = TEXT("websocket");
	QueueEvent(Transport);
}

// ── FCallumUdpListener forwarding (rx thread) ────────────────────────────────

void UVoiceClient::FUdpSink::OnUdpAudio(const FString& PeerId, uint32 Seq, const TArray<uint8>& Frame)
{
	if (Owner) Owner->OnUdpAudio(PeerId, Seq, Frame);
}

void UVoiceClient::FUdpSink::OnUdpSpatial(const FString& PeerId, const FString& Json)
{
	if (Owner) Owner->OnUdpSpatial(PeerId, Json);
}

void UVoiceClient::FUdpSink::OnUdpRoundTrip(int64 RttNanos)
{
	if (Owner) Owner->OnUdpRoundTrip(RttNanos);
}

void UVoiceClient::FUdpSink::OnUdpAcknowledged(const FString& Codec, bool bRoomSpatial)
{
	if (Owner) Owner->OnUdpAcknowledged(Codec, bRoomSpatial);
}

void UVoiceClient::FUdpSink::OnUdpFailed(const FString& Reason, bool bWasCarrying)
{
	if (Owner) Owner->OnUdpFailed(Reason, bWasCarrying);
}

// ── tickers ──────────────────────────────────────────────────────────────────

bool UVoiceClient::PingTick(float /*DeltaTime*/)
{
	if (State != EVoiceClientState::Connected && State != EVoiceClientState::InRoom)
	{
		return true;
	}

	if (Udp.IsValid() && Udp->IsBound())
	{
		Udp->SendPing(); // pong comes back on the rx thread with the echoed stamp
	}

	if (WebSocket.IsValid() && WebSocket->IsConnected())
	{
		PingSentMonoNs = MonotonicNanos();
		TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetStringField(TEXT("type"), TEXT("ping"));
		Root->SetNumberField(TEXT("ts_ns"), (double)FCallumProtocol::UnixTimeNanos());
		SendText(SerializeJsonObject(Root.ToSharedRef()));
	}

	return true;
}

bool UVoiceClient::VoiceTick(float /*DeltaTime*/)
{
	FlushPendingEvents();
	return true;
}

bool UVoiceClient::SpeakingTick(float /*DeltaTime*/)
{
	CheckSpeaking();
	return true;
}

bool UVoiceClient::ReconnectTick(float DeltaTime)
{
	ReconnectCountdown -= DeltaTime;
	if (ReconnectCountdown > 0.0f)
	{
		return true;
	}

	// One-shot: returning false also removes us, but stop explicitly before
	// Connect() so a synchronous failure path cannot re-enter a live ticker.
	StopCallumTicker(ReconnectTickerHandle);
	Connect();
	return false;
}

void UVoiceClient::MaybeReportStats()
{
	// The relay records this peer's WS-side latency ONLY from
	// {"type":"stats","rtt_us":N} (main.go:708 peer.rttMicros.Store). Report after
	// each measured round trip — WS pong or UDP ping/pong — throttled to ~2 s so a
	// 1 s probe interval does not spam the control channel (.NET SDK parity).
	if (!bStatsPending || !WebSocket.IsValid() || !WebSocket->IsConnected())
	{
		return;
	}

	const int64 RttUs = FPlatformAtomics::AtomicRead(&LatencyNanos) / 1000;
	if (RttUs <= 0)
	{
		return;
	}

	const int64 Now = MonotonicNanos();
	if (LastStatsSentMonoNs != 0 && Now - LastStatsSentMonoNs < StatsReportIntervalNanos)
	{
		return; // stays pending; the next VoiceTick retries
	}

	TSharedPtr<FJsonObject> Stats = MakeShared<FJsonObject>();
	Stats->SetStringField(TEXT("type"), TEXT("stats"));
	Stats->SetNumberField(TEXT("rtt_us"), (double)RttUs);
	Stats->SetStringField(TEXT("transport"), TransportName);
	SendText(SerializeJsonObject(Stats.ToSharedRef()));

	LastStatsSentMonoNs = Now;
	bStatsPending = false;
}

void UVoiceClient::QueueEvent(TSharedPtr<FCallumEvent> Event)
{
	PendingEvents.Enqueue(MoveTemp(Event));
}

void UVoiceClient::FlushPendingEvents()
{
	TSharedPtr<FCallumEvent> Event;
	while (PendingEvents.Dequeue(Event))
	{
		switch (Event->Type)
		{
		case FCallumEvent::EType::PeerJoined:
			OnPeerJoined.Broadcast(Event->Text);
			break;

		case FCallumEvent::EType::PeerLeft:
			OnPeerLeft.Broadcast(Event->Text);
			break;

		case FCallumEvent::EType::PeerMoved:
			OnPeerMoved.Broadcast(Event->Text, Event->X, Event->Y, Event->Z);
			break;

		case FCallumEvent::EType::Latency:
			if (Event->Value != LastReportedLatencyUs)
			{
				LastReportedLatencyUs = Event->Value;
				OnLatencyMeasured.Broadcast(Event->Value);
			}
			// A measurement is exactly what makes a stats report worth sending.
			bStatsPending = true;
			break;

		case FCallumEvent::EType::CodecConfigured:
			OnCodecConfigured.Broadcast(Event->Text);
			break;

		case FCallumEvent::EType::Degraded:
			if (!DegradedReason.Equals(Event->Text))
			{
				DegradedReason = Event->Text;
				UE_LOG(LogCallum, Warning, TEXT("Callum degraded: %s"), *Event->Text);
				OnCodecDegraded.Broadcast(Event->Text);
			}
			break;

		case FCallumEvent::EType::Transport:
			if (!TransportName.Equals(Event->Text))
			{
				TransportName = Event->Text;
				UE_LOG(LogCallum, Log, TEXT("Callum transport: %s"), *TransportName);
				OnTransportChanged.Broadcast(TransportName);
			}
			break;

		case FCallumEvent::EType::UdpLost:
			if (State == EVoiceClientState::InRoom)
			{
				RequestUdpChannel();
			}
			break;

		case FCallumEvent::EType::Error:
			// The loud half of Udp mode: a plane that will not come up is an error, not
			// a silent degradation. Deduped here on the game thread so a reconnect loop
			// cannot flood a Blueprint OnError handler; a changed reason always gets through.
			if (!LastTransportError.Equals(Event->Text))
			{
				LastTransportError = Event->Text;
				RaiseError(Event->Text);
			}
			break;
		}
	}

	// Game-thread spot where latency measurements surface; piggyback stats reporting.
	MaybeReportStats();
}

void UVoiceClient::CheckSpeaking()
{
	TArray<TSharedPtr<FPeerState>> Snapshot;
	TArray<FString> Ids;
	{
		FScopeLock Guard(&PeersLock);
		Peers.GetKeys(Ids);
		for (const FString& Id : Ids)
		{
			Snapshot.Add(Peers[Id]);
		}
	}

	for (int32 I = 0; I < Snapshot.Num(); ++I)
	{
		TSharedPtr<FPeerState>& Peer = Snapshot[I];
		if (!Peer.IsValid())
		{
			continue;
		}

		double Rms = Peer->ComputeRms();
		bool bWasSpeaking = Peer->bIsSpeaking;
		bool bIsSpeaking = Rms > (double)Config.NoiseGateThreshold;

		if (bIsSpeaking != bWasSpeaking)
		{
			Peer->bIsSpeaking = bIsSpeaking;
			if (bIsSpeaking)
			{
				OnPeerSpeaking.Broadcast(Ids[I]);
			}
			else
			{
				OnPeerStopped.Broadcast(Ids[I]);
			}
		}

		Peer->RmsLevel = Rms;
	}
}

// ── playback graph ───────────────────────────────────────────────────────────

void UVoiceClient::EnsurePlayback()
{
	if (!Audio.IsValid() || IsValid(PlaybackComponent))
	{
		return;
	}

	TUniquePtr<FAudioStream> Stream = Audio->CreateMasterStream();
	if (!Stream.IsValid())
	{
		return;
	}

	// One persistent stereo streaming sound carries every peer; the stream
	// mixes the per-peer rings with their spatial gains on the mixer thread —
	// the same shape as the engine's own Voice plugin FVoiceAudioStream, plus
	// the pan the plugin used to leave out.
	// (FAudioStream names are the documented AudioMixer streaming API; if a
	// future engine release moves them, only this function changes.)
	PlaybackWave = NewObject<USoundWave>(this);
	if (!PlaybackWave)
	{
		return;
	}
	PlaybackWave->SetStreamingSoundData(MoveTemp(Stream));
	PlaybackWave->Duration = INDEFINITELY_LOOPING_DURATION;
	// The engine's sound-group enum has no VoiceChat entry; Voice is the group
	// the Voice plugin itself uses.
	PlaybackWave->SoundGroup = ESoundGroup::SOUNDGROUP_Voice;
	PlaybackWave->bLooping = true;
	PlaybackWave->bStreaming = true;
#if ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 2
	// Force the PCM container so the streamed data is consumed as-is (engine
	// Voice plugin pattern). The enum lives under different names across engine
	// versions — ECompressionFormat is the 5.2–5.5 spelling; if a newer engine
	// renames it again, only this line has to change (UBT build check item).
	PlaybackWave->SetCompressedFormat(USoundWave::ECompressionFormat::PCM);
#endif

	// SpawnSound2D needs a world context; a client created with NewObject and no
	// outer has none, and playback silently cannot start. Say so once, loudly.
	if (!GetWorld())
	{
		static bool bWarnedNoWorld = false;
		if (!bWarnedNoWorld)
		{
			bWarnedNoWorld = true;
			UE_LOG(LogCallum, Warning, TEXT("UVoiceClient has no world context (NewObject with no outer?): "
				"playback cannot start. Create the client with an actor/component owner or via a subsystem."));
		}
		return;
	}

	PlaybackComponent = UGameplayStatics::SpawnSound2D(this, PlaybackWave);
	if (PlaybackComponent)
	{
		PlaybackComponent->SetPaused(!bSpeakerEnabled);
	}
}

void UVoiceClient::StopPlaybackGraph()
{
	if (IsValid(PlaybackComponent))
	{
		PlaybackComponent->Stop();
	}
	PlaybackComponent = nullptr;
	PlaybackWave = nullptr; // GC releases the streaming sound data
}

// ── stats ────────────────────────────────────────────────────────────────────

int32 UVoiceClient::GetLatencyMicros() const
{
	const int64 Nanos = FPlatformAtomics::AtomicRead(&LatencyNanos);
	return Nanos > 0 ? (int32)(Nanos / 1000) : 0;
}

int64 UVoiceClient::GetPacketsLost() const
{
	int64 Total = FPlatformAtomics::AtomicRead(&PcmPacketsLost);
	FScopeLock Guard(&DecodersLock);
	for (auto& Pair : PeerDecoders)
	{
		Total += Pair.Value->LostFrames();
	}
	return Total;
}

int64 UVoiceClient::GetFramesConcealed() const
{
	int64 Total = 0;
	FScopeLock Guard(&DecodersLock);
	for (auto& Pair : PeerDecoders)
	{
		Total += Pair.Value->ConcealedFrames();
	}
	return Total;
}

int64 UVoiceClient::GetFramesEncoded() const
{
	FScopeLock Guard(&SendLock);
	return Encoder.IsValid() ? Encoder->FramesEncoded() : 0;
}

int64 UVoiceClient::GetBytesOut() const
{
	int64 Total = FPlatformAtomics::AtomicRead(&WsBytesOut);
	FScopeLock Guard(&SendLock);
	if (Udp.IsValid())
	{
		Total += Udp->GetBytesSent();
	}
	return Total;
}

bool UVoiceClient::IsUsingInbandFec() const
{
	FScopeLock Guard(&SendLock);
	return Encoder.IsValid() && Encoder->UsesInbandFec();
}

float UVoiceClient::GetMicLevel() const
{
	return Audio.IsValid() ? Audio->GetMicLevel() : 0.0f;
}

FString UVoiceClient::GetNegotiatedCodec() const
{
	FScopeLock Guard(&SendLock);
	return RoomCodec;
}

FString UVoiceClient::GetCurrentRoom() const
{
	FScopeLock Guard(&SendLock);
	return CurrentRoom;
}

float UVoiceClient::GetLossRate() const
{
	const int64 Lost = GetPacketsLost();
	const int64 Decoded = GetAudioFramesReceived();
	const int64 Total = Lost + Decoded;
	return Total > 0 ? (float)((double)Lost / (double)Total) : 0.0f;
}

// ── cleanup ──────────────────────────────────────────────────────────────────

void UVoiceClient::Cleanup()
{
	StopMic();
	CloseUdp(true);
	StopPlaybackGraph();

	// All four pumps are FTSTickers: safe to stop even when the object has no
	// world (the docs' NewObject<UVoiceClient>() quick-start case).
	StopCallumTicker(EventTickerHandle);
	StopCallumTicker(SpeakingTickerHandle);
	StopCallumTicker(PingTickerHandle);
	StopCallumTicker(ReconnectTickerHandle);

	{
		FScopeLock Guard(&SendLock);
		Encoder.Reset();
	}

	{
		FScopeLock Guard(&DecodersLock);
		PeerDecoders.Empty();
	}

	{
		FScopeLock Guard(&SendLock);
		bChannelActive = false;
		RoomCodec.Empty();
		UdpHost.Empty();
		UdpPort = 0;
		UdpToken.Empty();
		bUdpCarryRefusedReported = false;
		ActiveTransportMode = TransportMode;
	}
	TransportName = TEXT("websocket");
	DegradedReason.Empty();
	LastTransportError.Empty();
	bReceiveUnsupportedReported = false;
	bTransmitUnsupportedReported = false;
	LatencyNanos = 0;
	LastReportedLatencyUs = -1;
	PingSentMonoNs = 0;
	LastStatsSentMonoNs = 0;
	bStatsPending = false;
	PendingEvents.Empty();

	if (Audio.IsValid())
	{
		Audio->ClearPeers();
		Audio->StopPlayback();
	}

	TArray<FString> PeerIdsCopy;
	{
		FScopeLock Guard(&PeersLock);
		Peers.GetKeys(PeerIdsCopy);
		Peers.Empty();
	}

	if (WebSocket.IsValid())
	{
		TSharedPtr<IWebSocket> Closing = WebSocket;
		ReleaseWebSocket();
		Closing->Close();
	}

	{
		FScopeLock Guard(&SendLock);
		CurrentRoom.Empty();
	}

	// Peer-left notifications are intentionally not broadcast here: Cleanup runs
	// from Dispose/Disconnect where the app is tearing the whole client down.
	(void)PeerIdsCopy;
}

void UVoiceClient::RaiseDegraded(const FString& Reason)
{
	TSharedPtr<FCallumEvent> Event = MakeShared<FCallumEvent>();
	Event->Type = FCallumEvent::EType::Degraded;
	Event->Text = Reason;
	QueueEvent(Event);
}

void UVoiceClient::SetState(EVoiceClientState NewState)
{
	if (State == NewState)
	{
		return;
	}

	State = NewState;
	OnStateChanged.Broadcast(NewState);
}

void UVoiceClient::RaiseError(const FString& ErrorMessage)
{
	UE_LOG(LogCallum, Error, TEXT("VoiceClient error: %s"), *ErrorMessage);
	OnError.Broadcast(ErrorMessage);
}
