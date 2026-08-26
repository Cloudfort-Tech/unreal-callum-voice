# Callum.Voice Unreal Engine SDK — Real-Time Voice Chat Plugin

A **C++ plugin** for Unreal Engine real-time voice communication over a Go server (`phonil-opus`).  
All **microphone capture**, **audio playback**, **WebSocket connection**, **multi-peer audio mixing**, **speaking detection**, and **room management** logic is implemented in this plugin.

---

## Table of Contents

- [Architecture](#architecture)
- [File Structure](#file-structure)
- [Communication Protocol](#communication-protocol)
- [Installation](#installation)
- [Quick Start](#quick-start)
- [Complete Example](#complete-example)
- [Blueprint Integration](#blueprint-integration)
- [API Reference](#api-reference)
- [VoiceConfig](#voiceconfig)
- [Events](#events)
- [AudioEngine](#audioengine)
- [Platform Support](#platform-support)
- [Important Notes](#important-notes)

---

## Architecture

```
┌──────────────────────────────────────────────────────────┐
│           CallumVoice Unreal Plugin                      │
│                                                          │
│  ┌─────────────┐     ┌──────────────┐     ┌──────────┐ │
│  │ UVoiceClient │────▶│ FAudioEngine │────▶│ Platform │ │
│  │              │◀────│  (interface) │◀────│  Audio   │ │
│  │ • WebSocket  │     │              │     │  APIs    │ │
│  │ • Room Mgmt │     │ • Capture    │     │          │ │
│  │ • Peer Track│     │ • Playback   │     │ • WASAPI │ │
│  │ • Speaking  │     │ • Volume     │     │ • CoreA. │ │
│  │ • Reconnect │     │ • Power Mgmt │     │ • AudioR.│ │
│  └─────────────┘     └──────────────┘     └──────────┘ │
│         │                                      ▲         │
│         │ WebSocket (PCM 16-bit mono)          │         │
│         ▼                                      │         │
│  ┌─────────────┐                              │         │
│  │  Go Server   │────── PCM Audio ────────────┘         │
│  │ (phonil-opus)│                                        │
│  └─────────────┘                                        │
└──────────────────────────────────────────────────────────┘
```

### Layers

| Layer | Responsibility |
|-------|---------------|
| **UVoiceClient** | Network logic (WebSocket), room management, peer tracking, speaking detection, auto-reconnect |
| **FAudioEngine** | Abstract interface for audio capture and playback — each platform has its own implementation |
| **FWindowsAudioEngine** | Windows implementation using WASAPI (placeholder in this version) |

---

## File Structure

```
CallumVoice/
├── CallumVoice.uplugin                    # Plugin descriptor
├── Source/
│   └── CallumVoice/
│       ├── CallumVoice.Build.cs           # Module build configuration
│       ├── Public/
│       │   ├── CallumVoice.h              # Module header
│       │   ├── VoiceClient.h              # Main client class (UObject)
│       │   ├── VoiceConfig.h              # Configuration struct (BlueprintType)
│       │   ├── VoiceClientState.h         # State enum (BlueprintType)
│       │   └── AudioEngine.h              # Audio engine interface
│       └── Private/
│           ├── CallumVoice.cpp            # Module implementation
│           ├── VoiceClient.cpp            # Client implementation
│           └── AudioEngine.cpp            # Audio engine implementation
└── README.md                              # This file
```

---

## Communication Protocol

### WebSocket Connection

```
ws(s)://{server}/ws?room=__lobby__&peer={peerId}&api_key={apiKey}
```

### Text Message (JSON) — Join Room

```json
{
  "type": "join",
  "room": "room-id",
  "peer": "user-123",
  "sampleRate": 48000
}
```

### Binary Message (Audio) — Packet Format

```
[1B RoomLen][RoomID][1B PeerLen][PeerID][PCM Audio Data]
```

- **PCM Format**: 16-bit signed integer, mono, 48 kHz
- Each packet contains the room ID, sender ID, and raw audio data

---

## Installation

### Step 1: Copy Plugin

Copy the `CallumVoice` folder to your Unreal project's `Plugins` directory:

```
YourProject/
├── Plugins/
│   └── CallumVoice/
│       ├── CallumVoice.uplugin
│       └── Source/
└── YourProject.uproject
```

### Step 2: Enable Plugin

Open your project in Unreal Engine and go to **Edit > Plugins > Networking > Callum Voice** and enable it.

Alternatively, add to your `.uproject` file:

```json
{
    "Plugins": [
        {
            "Name": "CallumVoice",
            "Enabled": true
        }
    ]
}
```

### Step 3: Rebuild

Rebuild your project in your IDE (Visual Studio, Rider, etc.).

---

## Quick Start

### C++ Example

```cpp
#include "VoiceClient.h"
#include "VoiceConfig.h"

void AVoiceChatActor::BeginPlay()
{
    Super::BeginPlay();

    // Create voice client
    UVoiceClient* Client = NewObject<UVoiceClient>(this);

    // Configure
    FVoiceConfig Config;
    Config.Server = TEXT("callem.cloudfort.ir");
    Config.ApiKey = TEXT("vc_live_YOUR_API_KEY");
    Config.PeerId = TEXT("unreal-user-") + FGuid::NewGuid().ToString();
    Config.bAutoReconnect = true;

    // Initialize
    Client->Initialize(Config);

    // Bind events
    Client->OnConnected.AddDynamic(this, &AVoiceChatActor::OnVoiceConnected);
    Client->OnRoomJoined.AddDynamic(this, &AVoiceChatActor::OnVoiceRoomJoined);
    Client->OnPeerSpeaking.AddDynamic(this, &AVoiceChatActor::OnVoicePeerSpeaking);
    Client->OnError.AddDynamic(this, &AVoiceChatActor::OnVoiceError);

    // Connect
    Client->Connect();
}

void AVoiceChatActor::OnVoiceConnected()
{
    UE_LOG(LogTemp, Log, TEXT("Connected to voice server"));
    VoiceClient->JoinRoom(TEXT("general"));
}

void AVoiceChatActor::OnVoiceRoomJoined(const FString& RoomId)
{
    UE_LOG(LogTemp, Log, TEXT("Joined room: %s"), *RoomId);
    VoiceClient->EnableMic();
}

void AVoiceChatActor::OnVoicePeerSpeaking(const FString& PeerId)
{
    UE_LOG(LogTemp, Log, TEXT("Peer speaking: %s"), *PeerId);
}

void AVoiceChatActor::OnVoiceError(const FString& ErrorMessage)
{
    UE_LOG(LogTemp, Error, TEXT("Voice error: %s"), *ErrorMessage);
}
```

---

## Complete Example

### Header File (VoiceChatActor.h)

```cpp
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "VoiceClient.h"
#include "VoiceChatActor.generated.h"

UCLASS()
class MYGAME_API AVoiceChatActor : public AActor
{
    GENERATED_BODY()

public:
    AVoiceChatActor();

    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

    UFUNCTION(BlueprintCallable, Category = "Voice")
    void ToggleMic();

    UFUNCTION(BlueprintCallable, Category = "Voice")
    void ToggleSpeaker();

    UFUNCTION(BlueprintCallable, Category = "Voice")
    void JoinRoom(const FString& RoomId);

    UFUNCTION(BlueprintCallable, Category = "Voice")
    void LeaveRoom();

    // Event handlers
    UFUNCTION()
    void OnVoiceConnected();

    UFUNCTION()
    void OnVoiceDisconnected();

    UFUNCTION()
    void OnVoiceRoomJoined(const FString& RoomId);

    UFUNCTION()
    void OnVoiceRoomLeft(const FString& RoomId);

    UFUNCTION()
    void OnVoicePeerJoined(const FString& PeerId);

    UFUNCTION()
    void OnVoicePeerLeft(const FString& PeerId);

    UFUNCTION()
    void OnVoicePeerSpeaking(const FString& PeerId);

    UFUNCTION()
    void OnVoicePeerStopped(const FString& PeerId);

    UFUNCTION()
    void OnVoiceMicEnabled();

    UFUNCTION()
    void OnVoiceMicDisabled();

    UFUNCTION()
    void OnVoiceError(const FString& ErrorMessage);

protected:
    UPROPERTY()
    UVoiceClient* VoiceClient;
};
```

### Implementation File (VoiceChatActor.cpp)

```cpp
#include "VoiceChatActor.h"

AVoiceChatActor::AVoiceChatActor()
{
    PrimaryActorTick.bCanEverTick = false;
}

void AVoiceChatActor::BeginPlay()
{
    Super::BeginPlay();

    // Create voice client
    VoiceClient = NewObject<UVoiceClient>(this);

    // Configure
    FVoiceConfig Config;
    Config.Server = TEXT("callem.cloudfort.ir");
    Config.ApiKey = TEXT("vc_live_YOUR_API_KEY");
    Config.PeerId = TEXT("unreal-user-") + FGuid::NewGuid().ToString();
    Config.bAutoReconnect = true;
    Config.MaxReconnectAttempts = 5;
    Config.ReconnectDelaySeconds = 2.0f;

    // Initialize
    VoiceClient->Initialize(Config);

    // Bind events
    VoiceClient->OnConnected.AddDynamic(this, &AVoiceChatActor::OnVoiceConnected);
    VoiceClient->OnDisconnected.AddDynamic(this, &AVoiceChatActor::OnVoiceDisconnected);
    VoiceClient->OnRoomJoined.AddDynamic(this, &AVoiceChatActor::OnVoiceRoomJoined);
    VoiceClient->OnRoomLeft.AddDynamic(this, &AVoiceChatActor::OnVoiceRoomLeft);
    VoiceClient->OnPeerJoined.AddDynamic(this, &AVoiceChatActor::OnVoicePeerJoined);
    VoiceClient->OnPeerLeft.AddDynamic(this, &AVoiceChatActor::OnVoicePeerLeft);
    VoiceClient->OnPeerSpeaking.AddDynamic(this, &AVoiceChatActor::OnVoicePeerSpeaking);
    VoiceClient->OnPeerStopped.AddDynamic(this, &AVoiceChatActor::OnVoicePeerStopped);
    VoiceClient->OnMicEnabled.AddDynamic(this, &AVoiceChatActor::OnVoiceMicEnabled);
    VoiceClient->OnMicDisabled.AddDynamic(this, &AVoiceChatActor::OnVoiceMicDisabled);
    VoiceClient->OnError.AddDynamic(this, &AVoiceChatActor::OnVoiceError);

    // Connect
    VoiceClient->Connect();
}

void AVoiceChatActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (VoiceClient)
    {
        VoiceClient->Dispose();
    }
    Super::EndPlay(EndPlayReason);
}

void AVoiceChatActor::ToggleMic()
{
    if (VoiceClient)
    {
        VoiceClient->ToggleMic();
    }
}

void AVoiceChatActor::ToggleSpeaker()
{
    if (VoiceClient)
    {
        VoiceClient->ToggleSpeaker();
    }
}

void AVoiceChatActor::JoinRoom(const FString& RoomId)
{
    if (VoiceClient)
    {
        VoiceClient->JoinRoom(RoomId);
    }
}

void AVoiceChatActor::LeaveRoom()
{
    if (VoiceClient)
    {
        VoiceClient->LeaveRoom();
    }
}

void AVoiceChatActor::OnVoiceConnected()
{
    UE_LOG(LogTemp, Log, TEXT("[Voice] Connected to server"));
    VoiceClient->JoinRoom(TEXT("general"));
}

void AVoiceChatActor::OnVoiceDisconnected()
{
    UE_LOG(LogTemp, Log, TEXT("[Voice] Disconnected"));
}

void AVoiceChatActor::OnVoiceRoomJoined(const FString& RoomId)
{
    UE_LOG(LogTemp, Log, TEXT("[Voice] Joined room: %s"), *RoomId);
    VoiceClient->EnableMic();
}

void AVoiceChatActor::OnVoiceRoomLeft(const FString& RoomId)
{
    UE_LOG(LogTemp, Log, TEXT("[Voice] Left room: %s"), *RoomId);
}

void AVoiceChatActor::OnVoicePeerJoined(const FString& PeerId)
{
    UE_LOG(LogTemp, Log, TEXT("[Voice] Peer joined: %s"), *PeerId);
}

void AVoiceChatActor::OnVoicePeerLeft(const FString& PeerId)
{
    UE_LOG(LogTemp, Log, TEXT("[Voice] Peer left: %s"), *PeerId);
}

void AVoiceChatActor::OnVoicePeerSpeaking(const FString& PeerId)
{
    UE_LOG(LogTemp, Log, TEXT("[Voice] Peer speaking: %s"), *PeerId);
}

void AVoiceChatActor::OnVoicePeerStopped(const FString& PeerId)
{
    UE_LOG(LogTemp, Log, TEXT("[Voice] Peer stopped: %s"), *PeerId);
}

void AVoiceChatActor::OnVoiceMicEnabled()
{
    UE_LOG(LogTemp, Log, TEXT("[Voice] Microphone enabled"));
}

void AVoiceChatActor::OnVoiceMicDisabled()
{
    UE_LOG(LogTemp, Log, TEXT("[Voice] Microphone disabled"));
}

void AVoiceChatActor::OnVoiceError(const FString& ErrorMessage)
{
    UE_LOG(LogTemp, Error, TEXT("[Voice] Error: %s"), *ErrorMessage);
}
```

---

## Blueprint Integration

The plugin is fully Blueprint-compatible. You can use `UVoiceClient` directly in Blueprint:

### Step 1: Create Blueprint Actor

1. Create a new Blueprint class based on `Actor`
2. Add a variable of type `VoiceClient`
3. In **Event Graph**, initialize and connect

### Step 2: Initialize in Event BeginPlay

```
Event BeginPlay
├── Set VoiceClient = Create Default Subobject (VoiceClient)
├── Set Config (Server, ApiKey, PeerId)
├── Call Initialize (Config)
├── Bind Event OnConnected
├── Bind Event OnRoomJoined
├── Bind Event OnPeerSpeaking
└── Call Connect
```

### Step 3: Handle Events

Drag from your `VoiceClient` variable and search for events like:
- `OnConnected`
- `OnRoomJoined`
- `OnPeerSpeaking`
- `OnError`

### Step 4: Call Functions

Use Blueprint nodes to call:
- `JoinRoom`
- `LeaveRoom`
- `EnableMic` / `DisableMic` / `ToggleMic`
- `EnableSpeaker` / `DisableSpeaker` / `ToggleSpeaker`
- `GetPeers`
- `IsPeerSpeaking`

---

## API Reference

### UVoiceClient

| Method | Return Type | Description |
|--------|-------------|-------------|
| `Initialize(Config)` | `void` | Initialize with configuration |
| `Connect()` | `void` | Connect to server |
| `Disconnect()` | `void` | Disconnect from server |
| `JoinRoom(RoomId)` | `void` | Join a room |
| `LeaveRoom()` | `void` | Leave current room |
| `EnableMic()` | `void` | Enable microphone |
| `DisableMic()` | `void` | Disable microphone |
| `ToggleMic()` | `bool` | Toggle microphone state |
| `EnableSpeaker()` | `void` | Enable speaker |
| `DisableSpeaker()` | `void` | Disable speaker |
| `ToggleSpeaker()` | `bool` | Toggle speaker state |
| `IsPeerSpeaking(PeerId)` | `bool` | Check if peer is speaking |
| `GetPeers()` | `TArray<FString>` | Get list of peers |
| `Dispose()` | `void` | Release resources |

### Properties

| Property | Type | Description |
|----------|------|-------------|
| `GetState()` | `EVoiceClientState` | Current connection state |
| `IsConnected()` | `bool` | Whether connected |
| `IsInRoom()` | `bool` | Whether in a room |
| `IsMicEnabled()` | `bool` | Whether mic is enabled |
| `IsSpeakerEnabled()` | `bool` | Whether speaker is enabled |
| `GetCurrentRoom()` | `FString` | Current room ID |

---

## VoiceConfig

| Property | Type | Default | Description |
|----------|------|---------|-------------|
| `Server` | `FString` | — | Server address |
| `ApiKey` | `FString` | — | API key |
| `PeerId` | `FString` | — | Unique peer identifier |
| `bUseTls` | `bool` | `false` | Use WSS |
| `SampleRate` | `int32` | `48000` | Sample rate (Hz) |
| `bAutoReconnect` | `bool` | `true` | Auto reconnect |
| `MaxReconnectAttempts` | `int32` | `5` | Max reconnect attempts |
| `ReconnectDelaySeconds` | `float` | `2.0` | Delay between attempts |
| `bEchoCancellation` | `bool` | `true` | Echo cancellation |
| `bNoiseSuppression` | `bool` | `true` | Noise suppression |
| `bAutoGainControl` | `bool` | `true` | Auto gain control |

---

## Events

| Event | Parameters | Description |
|-------|------------|-------------|
| `OnConnected` | — | Connection established |
| `OnDisconnected` | — | Connection lost |
| `OnReconnecting` | `Attempt` | Reconnection attempt |
| `OnAuthFailed` | `Reason` | Authentication failed |
| `OnRoomJoined` | `RoomId` | Joined a room |
| `OnRoomLeft` | `RoomId` | Left a room |
| `OnPeerJoined` | `PeerId` | Peer joined |
| `OnPeerLeft` | `PeerId` | Peer left |
| `OnPeerSpeaking` | `PeerId` | Peer started speaking |
| `OnPeerStopped` | `PeerId` | Peer stopped speaking |
| `OnMicEnabled` | — | Microphone enabled |
| `OnMicDisabled` | — | Microphone disabled |
| `OnSpeakerEnabled` | — | Speaker enabled |
| `OnSpeakerDisabled` | — | Speaker disabled |
| `OnError` | `ErrorMessage` | Error occurred |
| `OnStateChanged` | `NewState` | State changed |

---

## AudioEngine

The `FAudioEngine` is an abstract interface. Platform-specific implementations handle:

- **Audio capture** (microphone input)
- **Audio playback** (speaker output)
- **Multi-peer mixing** with ring buffers
- **Jitter buffer** for smooth playback
- **Volume control**
- **Speaker routing** (mobile platforms)

### Current Implementation

The plugin includes a **placeholder** `FWindowsAudioEngine`. For production use, you need to implement actual audio capture/playback using:

- **Windows**: WASAPI (Windows Audio Session API)
- **Android**: AAudio or OpenSL ES
- **iOS**: Core Audio / AVAudioEngine
- **Linux**: PulseAudio or ALSA

### Implementing Custom Audio Engine

```cpp
struct FMyCustomAudioEngine : public FAudioEngine
{
    virtual int32 GetSampleRate() const override { return 48000; }
    virtual void StartCapture() override { /* ... */ }
    virtual void StopCapture() override { /* ... */ }
    virtual void StartPlayback() override { /* ... */ }
    virtual void StopPlayback() override { /* ... */ }
    virtual void EnqueuePeerAudio(const FString& PeerId, const TArray<int16>& Samples) override { /* ... */ }
    // ... implement all methods
};
```

---

## Platform Support

| Platform | WebSocket | Audio Engine | Status |
|----------|-----------|--------------|--------|
| **Windows** | ✅ Ready | ⚠️ Placeholder | Needs WASAPI implementation |
| **Android** | ✅ Ready | ❌ Not implemented | Needs AAudio/OpenSL |
| **iOS** | ✅ Ready | ❌ Not implemented | Needs Core Audio |
| **Linux** | ✅ Ready | ❌ Not implemented | Needs PulseAudio/ALSA |
| **Mac** | ✅ Ready | ❌ Not implemented | Needs Core Audio |

### WebSocket Support

Unreal Engine's built-in `WebSockets` module works on all platforms.

### Audio Implementation Required

For production use, implement platform-specific audio engines following the `FAudioEngine` interface.

---

## Important Notes

### Audio Format

- **PCM 16-bit signed integer**
- **Mono** (single channel)
- **48,000 Hz** sample rate (default)
- **Bitrate**: ~768 kbps

### Threading

- All event delegates are broadcast on the **game thread**
- Audio capture and playback run on **background threads**
- Use `FScopeLock` for thread-safe operations

### Memory Management

- `UVoiceClient` is a `UObject` — use Unreal's garbage collection
- Call `Dispose()` in `EndPlay()` or when done
- `FAudioEngine` uses `TSharedPtr` for automatic cleanup

### Dependencies

The plugin depends on these Unreal modules:
- `WebSockets` — WebSocket client
- `Json` / `JsonUtilities` — JSON parsing
- `AudioMixer` — Audio system (optional)

### Server

The Go server (`phonil-opus`) is available at `callem.cloudfort.ir`.

### API Key Security

- **Never** expose your API key in public repositories
- Use configuration files or secure storage in production
- Regenerate compromised keys from the admin dashboard

---

## Comparison with Other SDKs

| Feature | C# SDK | Java SDK | Unreal SDK |
|---------|--------|----------|------------|
| VoiceClient | ✅ | ✅ | ✅ |
| AudioEngine interface | ✅ | ❌ (concrete) | ✅ |
| WebSocket | ClientWebSocket | OkHttp | Unreal WebSockets |
| Events | C# events | Interface | Delegates |
| Blueprint support | ❌ | ❌ | ✅ |
| Speaking detection | ✅ | ✅ | ✅ |
| Auto-reconnect | ✅ | ✅ | ✅ |
| Multi-peer mixing | ✅ | ✅ | ✅ |

---

## License

MIT

---

## Support

For issues, questions, or contributions, please contact the Cloudfort team.
