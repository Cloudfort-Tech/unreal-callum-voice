// Copyright Cloudfort. All Rights Reserved.

#include "VoiceClient.h"
#include "WebSocketsModule.h"
#include "Json.h"
#include "Serialization/JsonSerializer.h"
#include "TimerManager.h"
#include "Engine/World.h"
#include "Engine/GameInstance.h"

// FPeerState implementation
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
}

UVoiceClient::UVoiceClient()
{
}

void UVoiceClient::Initialize(const FVoiceConfig& InConfig)
{
	Config = InConfig;
	Audio = CreateAudioEngine(Config.SampleRate);
	
	if (Audio.IsValid())
	{
		Audio->OnAudioCaptured.AddRaw(this, &UVoiceClient::OnAudioCaptured);
		Audio->OnError.AddRaw(this, &UVoiceClient::RaiseError);
	}
}

void UVoiceClient::BeginDestroy()
{
	Dispose();
	Super::BeginDestroy();
}

void UVoiceClient::Connect()
{
	if (State >= EVoiceClientState::Connected)
	{
		return;
	}

	SetState(EVoiceClientState::Connecting);

	FString Scheme = Config.bUseTls ? TEXT("wss") : TEXT("ws");
	FString Url = FString::Printf(TEXT("%s://%s/ws?room=__lobby__&peer=%s&api_key=%s"),
		*Scheme, *Config.Server, *FGenericPlatformHttp::UrlEncode(Config.PeerId),
		*FGenericPlatformHttp::UrlEncode(Config.ApiKey));

	if (!FModuleManager::Get().IsModuleLoaded("WebSockets"))
	{
		FModuleManager::Get().LoadModule("WebSockets");
	}

	WebSocket = FWebSocketsModule::Get().CreateWebSocket(Url, TEXT("wss"));
	
	WebSocket->OnConnected().AddUObject(this, &UVoiceClient::HandleWebSocketConnected);
	WebSocket->OnMessage().AddUObject(this, &UVoiceClient::HandleWebSocketMessage);
	WebSocket->OnBinaryMessage().AddUObject(this, &UVoiceClient::HandleWebSocketBinaryMessage);
	WebSocket->OnConnectionError().AddUObject(this, &UVoiceClient::HandleWebSocketError);
	WebSocket->OnClosed().AddUObject(this, &UVoiceClient::HandleWebSocketClosed);

	WebSocket->Connect();
}

void UVoiceClient::Disconnect()
{
	Config.bAutoReconnect = false;
	Cleanup();
	SetState(EVoiceClientState::Disconnected);
	OnDisconnected.Broadcast();
}

void UVoiceClient::JoinRoom(const FString& RoomId)
{
	if (State < EVoiceClientState::Connected)
	{
		UE_LOG(LogTemp, Error, TEXT("Not connected"));
		return;
	}

	if (!CurrentRoom.IsEmpty())
	{
		LeaveRoom();
	}

	if (Audio.IsValid())
	{
		Audio->StartPlayback();
	}

	TSharedPtr<FJsonObject> JoinObj = MakeShareable(new FJsonObject());
	JoinObj->SetStringField(TEXT("type"), TEXT("join"));
	JoinObj->SetStringField(TEXT("room"), RoomId);
	JoinObj->SetStringField(TEXT("peer"), Config.PeerId);
	JoinObj->SetNumberField(TEXT("sampleRate"), Audio.IsValid() ? Audio->GetSampleRate() : 48000);

	FString JoinStr;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&JoinStr);
	FJsonSerializer::Serialize(JoinObj.ToSharedRef(), Writer);

	if (WebSocket.IsValid())
	{
		WebSocket->Send(JoinStr);
	}

	CurrentRoom = RoomId;
	SetState(EVoiceClientState::InRoom);

	// Start speaking detection timer
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().SetTimer(SpeakingTimerHandle, this, &UVoiceClient::CheckSpeaking, 0.08f, true);
	}

	OnRoomJoined.Broadcast(RoomId);
}

void UVoiceClient::LeaveRoom()
{
	if (CurrentRoom.IsEmpty())
	{
		return;
	}

	StopMic();

	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(SpeakingTimerHandle);
	}

	FString Room = CurrentRoom;

	TArray<FString> PeerIdsCopy;
	Peers.GetKeys(PeerIdsCopy);
	Peers.Empty();
	for (const FString& PeerId : PeerIdsCopy)
	{
		OnPeerLeft.Broadcast(PeerId);
	}

	if (Audio.IsValid())
	{
		Audio->ClearPeers();
		Audio->StopPlayback();
	}

	CurrentRoom.Empty();
	SetState(EVoiceClientState::Connected);
	OnRoomLeft.Broadcast(Room);
}

void UVoiceClient::EnableMic()
{
	if (bMicEnabled)
	{
		return;
	}

	if (State != EVoiceClientState::InRoom)
	{
		UE_LOG(LogTemp, Error, TEXT("Must be in a room to enable mic"));
		return;
	}

	if (Audio.IsValid())
	{
		Audio->StartCapture();
		bMicEnabled = true;
		OnMicEnabled.Broadcast();
	}
}

void UVoiceClient::DisableMic()
{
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

void UVoiceClient::EnableSpeaker()
{
	if (bSpeakerEnabled)
	{
		return;
	}

	bSpeakerEnabled = true;
	if (Audio.IsValid())
	{
		Audio->SetSpeakerphoneOn(true);
	}
	OnSpeakerEnabled.Broadcast();
}

void UVoiceClient::DisableSpeaker()
{
	if (!bSpeakerEnabled)
	{
		return;
	}

	bSpeakerEnabled = false;
	if (Audio.IsValid())
	{
		Audio->SetSpeakerphoneOn(false);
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
	if (const TSharedPtr<FPeerState>* Peer = Peers.Find(PeerId))
	{
		return (*Peer)->bIsSpeaking;
	}
	return false;
}

TArray<FString> UVoiceClient::GetPeers() const
{
	TArray<FString> PeerIds;
	Peers.GetKeys(PeerIds);
	return PeerIds;
}

void UVoiceClient::Dispose()
{
	Config.bAutoReconnect = false;
	Cleanup();
	
	if (Audio.IsValid())
	{
		Audio->OnAudioCaptured.RemoveAll(this);
		Audio->OnError.RemoveAll(this);
		Audio->Dispose();
	}
}

void UVoiceClient::HandleWebSocketConnected()
{
	SetState(EVoiceClientState::Connected);
	ReconnectAttempts = 0;
	OnConnected.Broadcast();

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

void UVoiceClient::HandleWebSocketMessage(const FString& Message)
{
	TSharedPtr<FJsonObject> JsonObj;
	if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Message), JsonObj))
	{
		FString Type = JsonObj->GetStringField(TEXT("type"));
		if (Type == TEXT("udp_token"))
		{
			// Handle UDP token if needed
		}
	}
}

void UVoiceClient::HandleWebSocketBinaryMessage(const void* Data, int32 Size)
{
	if (Size < 4) return;

	const uint8* Bytes = static_cast<const uint8*>(Data);
	int32 RoomLen = Bytes[0];
	if (Size < 2 + RoomLen) return;

	int32 PeerLen = Bytes[1 + RoomLen];
	if (Size < 2 + RoomLen + PeerLen) return;

	FString PeerId = FString(UTF8_TO_TCHAR(reinterpret_cast<const char*>(&Bytes[2 + RoomLen])), PeerLen);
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

void UVoiceClient::HandleWebSocketClosed(int32 StatusCode, const FString& Reason, bool bWasClean)
{
	if (StatusCode == 1008 || StatusCode == 4001)
	{
		OnAuthFailed.Broadcast(Reason);
		Config.bAutoReconnect = false;
	}
	
	HandleDisconnect();
}

void UVoiceClient::HandleWebSocketError(const FString& Error)
{
	RaiseError(Error);
}

void UVoiceClient::HandlePeerAudio(const FString& PeerId, const TArray<int16>& Samples)
{
	if (!Peers.Contains(PeerId))
	{
		Peers.Add(PeerId, MakeShareable(new FPeerState(PeerId)));
		OnPeerJoined.Broadcast(PeerId);
	}

	if (Audio.IsValid())
	{
		Audio->EnqueuePeerAudio(PeerId, Samples);
	}

	if (TSharedPtr<FPeerState>* Peer = Peers.Find(PeerId))
	{
		(*Peer)->Enqueue(Samples);
	}
}

void UVoiceClient::CheckSpeaking()
{
	for (auto& Pair : Peers)
	{
		TSharedPtr<FPeerState>& Peer = Pair.Value;
		
		double Rms = Peer->ComputeRms();
		bool bWasSpeaking = Peer->bIsSpeaking;
		bool bIsSpeaking = Rms > 0.012;

		if (bIsSpeaking != bWasSpeaking)
		{
			Peer->bIsSpeaking = bIsSpeaking;
			if (bIsSpeaking)
			{
				OnPeerSpeaking.Broadcast(Pair.Key);
			}
			else
			{
				OnPeerStopped.Broadcast(Pair.Key);
			}
		}

		Peer->RmsLevel = Rms;
	}
}

void UVoiceClient::OnAudioCaptured(const TArray<int16>& Samples)
{
	if (!bMicEnabled || !WebSocket.IsValid() || !WebSocket->IsConnected())
	{
		return;
	}

	TArray<uint8> Bytes;
	Bytes.SetNum(Samples.Num() * 2);
	FMemory::Memcpy(Bytes.GetData(), Samples.GetData(), Bytes.Num());

	WebSocket->Send(Bytes);
}

void UVoiceClient::Cleanup()
{
	StopMic();

	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(SpeakingTimerHandle);
		World->GetTimerManager().ClearTimer(ReconnectTimerHandle);
	}

	if (Audio.IsValid())
	{
		Audio->ClearPeers();
		Audio->StopPlayback();
	}

	TArray<FString> PeerIdsCopy;
	Peers.GetKeys(PeerIdsCopy);
	Peers.Empty();
	for (const FString& PeerId : PeerIdsCopy)
	{
		OnPeerLeft.Broadcast(PeerId);
	}

	if (WebSocket.IsValid())
	{
		WebSocket->Close();
		WebSocket = nullptr;
	}

	CurrentRoom.Empty();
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
		bMicEnabled = false;
	}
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
	UE_LOG(LogTemp, Error, TEXT("VoiceClient Error: %s"), *ErrorMessage);
	OnError.Broadcast(ErrorMessage);
}
