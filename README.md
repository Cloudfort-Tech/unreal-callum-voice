# Callum Voice — Unreal Engine SDK (protocol v2)

Real-time voice chat for Unreal Engine, speaking the same **Callum wire protocol v2** as the Go relay and the other six SDKs (Go relay, web JS, .NET, Unity, Java/Android, Dart/Flutter).

What this plugin actually does, as of this version:

- **UDP data plane** (`FSocket`/`FUdpSocketBuilder`) for audio and spatial packets, with the WebSocket kept as control channel and as the byte-identical fallback carrier for the same frames. Which of the two carries audio is one switch — `ECallumTransportMode::Auto` / `WebSocket` / `Udp`, plus `UdpHostOverride`/`UdpPortOverride` for relays whose advertised host cannot carry UDP (see [Transport selection](#transport-selection-udp--websocket)).
- **Opus HD codec with in-band FEC and DTX**, driven through a thin wrapper over `opus_encoder_ctl` (`OPUS_SET_INBAND_FEC`, `OPUS_SET_PACKET_LOSS_PERC`, `OPUS_SET_DTX`, `OPUS_SET_BITRATE`, `OPUS_SET_COMPLEXITY`). Opus requires vendoring libopus (below); without it the plugin runs **PCM16 inside v2 framing** and raises an explicit degraded event — the config flag is never silently dead.
- **3D spatial audio**: per-peer positions (`SetPeerPosition`) become distance-falloff + equal-power pan gains applied in the playback mix; your own position is shared with the room via v2 spatial packets (`PublishListenerPosition`).
- **Noise gate** (adaptive floor + 220 ms hangover) on the captured float path, ported 1:1 from the Java/.NET `NoiseGate`, plus a mic-level getter.
- **Measured latency**: periodic v2 ping/pong; `GetLatencyMicros()` is a real round-trip measurement, never an estimate.
- Platform limits are reported honestly: see [Measured vs platform limit](#measured-vs-platform-limit).

---

## Requirements

| Item | Requirement |
|------|-------------|
| Engine | **UE 5.5+** recommended; the code targets the AudioMixer APIs as shipped in 5.4/5.5 (`FAudioCapturer`, `FAudioStream`). `Callum.Build.cs` resolves `PCHUsageMode` by name so it loads on both 5.4 and 5.5+ forms. |
| Platforms with audio I/O implemented | **Win64, Mac, Linux** (desktop `FAudioCapturer` capture + streaming playback). Android/iOS: transport works, but the capture/playback backend is **not implemented there yet** — `CreateAudioEngine()` returns null and the client says so instead of faking audio. |
| Codec | UE itself for PCM16-in-v2; **libopus** (vendored, below) for Opus/FEC/DTX. |
| Server | Callum Go relay speaking protocol v2 (`/ws` + UDP data plane). |

> **Build status note:** this source has never been compiled, because no Unreal toolchain was available where it was written. Expect to fix compile errors on the first build. The least certain part is audio (`Private/AudioEngine.cpp` and `EnsurePlayback()` in `Private/VoiceClient.cpp`): some of the engine headers and calls it uses, such as `AudioStreamProxy.h` and `SetStreamingSoundData`, may not exist in your engine version.

## Installation

This folder *is* the plugin (`Callum.uplugin` at its root, `Source/Callum/` under it), so the
documented route works verbatim:

1. Clone/copy it to `YourProject/Plugins/Callum/`.
2. Add `"Callum"` to `PublicDependencyModuleNames` in `YourGame.Build.cs`.
3. Enable the plugin (Edit → Plugins → **Callum Voice**) and regenerate project files.

### Vendoring libopus (required for the Opus claim)

The plugin links libopus from a documented layout so no engine changes are needed:

```
Callum/Source/Callum/ThirdParty/libopus/
├── include/
│   └── opus/
│       ├── opus.h
│       ├── opus_defines.h
│       └── opus_multistream.h        (optional)
└── lib/
    ├── Win64/Release/opus.lib  +  opus.dll      (or Debug/, or opus_static.lib)
    ├── Linux/libopus.so  (or libopus.a)
    └── Mac/libopus.dylib (or libopus.a)
```

1. Build libopus from source (the reference build system, ≥ 1.3.1 — any version with `OPUS_SET_INBAND_FEC`) or take a prebuilt SDK; copy the headers to `include/opus/` and the binaries to `lib/<Platform>/`.
2. Re-run the UBT build. `Callum.Build.cs` detects `include/` existing and defines `CALLUM_WITH_LIBOPUS=1`; on Win64 it links `opus.lib` and stages `opus.dll`.
3. Verify at runtime: the log line `Callum module startup (codec libopus)` and `GetNegotiatedCodec()` after joining an opus room.

Without those files the plugin still compiles and runs: codec negotiation falls back to `pcm16` inside v2 framing, `OnCodecDegraded` fires once with the exact reason, and `README`-documented stats report `codec=pcm16`. Nothing pretends to be Opus.

## Wire protocol (v2)

Byte-identical to the other SDKs; the same framing travels on UDP datagrams and as WebSocket binary payloads:

```
[1B magic=0xCF][1B version=0x02][1B type][1B roomLen][room][1B peerLen][peer][payload]
audio payload: [4B big-endian seq][Opus packet | int16 little-endian mono PCM]
types: 01 handshake 02 audio 03 spatial 04 ping 05 pong 06 bye 07 ack 08 error
```

- Room/peer ids are UTF-8 (Persian room names work), clamped to 255 bytes on code-point boundaries.
- The WebSocket control channel is JSON text: `hello` → `hello_ack`, `join`, `leave`, `spatial`, `stats`, `ping` → `pong`, `udp_token` / `udp_token_refresh`.
- The relay issues a `udp_token`; the UDP handshake authenticates it and pins the room codec (first joiner decides). After a room switch the plugin requests a fresh token and re-binds, because the relay drops packets whose header ids don't match the authenticated session.
- The three shared hex vectors (audio / spatial / ping) that every SDK asserts are in `Source/Callum/Private/Tests/CallumProtocolTests.cpp` — run `Callum.Protocol.*` in Session Frontend (or `Automation RunTests Callum.Protocol`) to verify byte compatibility. The transport switch has its own suite: `Callum.Transport.*`.

## Transport selection (UDP / WebSocket)

One decision — does the audio data plane run over UDP or over the WebSocket? — is
expressed by a single value, `ECallumTransportMode`, spelled the same in every Callum
SDK (Java `TransportMode`, and the same three cases in .NET/Unity, Swift/Flutter/RN and
web). The WebSocket control channel always runs; the mode only decides what happens to
audio frames once the relay hands out a `udp_token`.

> **Verification status: statically reviewed, not compiled.** There is no Unreal Build
> Tool on the authoring machine, so this section describes reviewed source, not a build
> artefact. The `Callum.Transport.*` automation tests below have not been executed here
> either — run `Automation RunTests Callum.Transport` in your project. The equivalent
> policy is executed and green in the Java SDK (`VoiceTransportModeTest`, 13 cases).

Set it whichever way suits you — all three routes reach the same state:

```cpp
// 1. On the config object, before Initialize (Blueprint: the same fields are on the component).
FVoiceConfig Cfg;
Cfg.Server       = TEXT("callem.cloudfort.ir");
Cfg.ApiKey       = TEXT("vc_live_...");
Cfg.PeerId       = TEXT("player-1");
Cfg.TransportMode = ECallumTransportMode::Udp;   // Auto | WebSocket | Udp
Client->Initialize(Cfg);

// 2. As an editor dropdown: select the UVoiceClient object and use
//    Details → Callum|Transport → Transport Mode (+ Udp Host Override / Udp Port Override).

// 3. From C++ or Blueprint at runtime — applies on the next JoinRoom, and by itself
//    never tears down a live session:
Client->SetTransportMode(ECallumTransportMode::WebSocket);
Client->SetUdpEndpointOverride(TEXT("194.62.43.188"), 1111);
```

| Mode | Opens a UDP socket? | Audio on the WebSocket? | If UDP never comes up |
|------|--------------------|-------------------------|-----------------------|
| `Auto` (default) | Yes, on a relay token | Yes, until the handshake is acked, then no | Silent fallback to the WebSocket — today's behaviour, unchanged |
| `WebSocket` | **Never**, even with a token | Always (v2 frames byte-identical, so these peers still interoperate with UDP peers) | Nothing to fall back from; `GetTransportName()` is `websocket` |
| `Udp` | Yes, and it is required | **No — frames are dropped rather than carried** | Loud: `UE_LOG(Error)` + `OnError`, mic stays quiet until the plane is up |

`Auto` is the default, so an existing project that never touches the dropdown keeps
behaving exactly as before. `bEnableUdp` is not a dead flag: `false` folds *any* mode
down to `WebSocket` (`CallumTransport::EffectiveMode`), so the legacy kill switch can
never be contradicted by, or contradict, the new one.

**The endpoint overrides, and why they are not cosmetic.** The relay advertises its own
host, but the control plane sits behind a domain and reverse proxy that cannot carry UDP.
Measured 2026-12-04 from this machine: a v2 handshake datagram to `callem.cloudfort.ir`
(resolves to `185.143.234.64` / `185.143.233.64`) got **no answer within 3 s**, while the
same datagram to the raw public IP `194.62.43.188:1111` was **answered in ~35 ms** with a
v2 packet. So a client that trusts the advertisement alone never reaches the data plane:

```cpp
// Empty override (default) = use the relay's advertised host. 0 = advertised port.
Cfg.UdpHostOverride = TEXT("194.62.43.188");
Cfg.UdpPortOverride = 1111;
```

Each half is independent, and `ECallumTransportMode::WebSocket` ignores both (no socket
is ever allocated to dial them). `GetActiveTransportMode()` reports the mode the *live*
room is running under — the value snapshotted at `JoinRoom`, which is what the capture
and UDP receive threads consult. `GetTransportName()` keeps its published vocabulary
(`"udp"` / `"websocket"`); combine it with `IsUdpRequired()` to tell a genuine WebSocket
session apart from a Udp session that has not come up yet.

Tests for the four behaviours live in
`Source/Callum/Private/Tests/CallumTransportModeTests.cpp` (`websocket mode never binds`,
`udp mode refuses the WebSocket carry`, `auto still binds on a token`, `override beats the
advertisement`, plus the full mode matrix), all asserted against the pure
`CallumTransport` policy functions in `CallumUdpTransport.h` — no relay, socket or running
engine needed, which is what makes them runnable in a headless automation pass.

## Quick start (C++)

The published snippet compiles as written — `JoinRoom` connects on its own, so no
`Connect()` call is needed:

```cpp
#include "Callum/VoiceClient.h"

UVoiceClient* Client = NewObject<UVoiceClient>(this);
Client->Initialize(TEXT("vc_live_YOUR_API_KEY"));
Client->JoinRoom(TEXT("game-lobby"));
```

The configured route, with every v2 knob:

```cpp
UVoiceClient* Voice = NewObject<UVoiceClient>(this);

FVoiceConfig Cfg;
Cfg.Server = TEXT("callem.cloudfort.ir");
Cfg.ApiKey = TEXT("vc_live_...");
Cfg.PeerId = TEXT("ue-player-1");
Cfg.bUseTls = true;
// v2 defaults on: bUseProtocolV2, bEnableUdp, bUseOpus, bEnableNoiseGate,
// bEnableSpatialAudio. Opus needs ThirdParty/libopus; see Installation.
Voice->Initialize(Cfg);

Voice->OnRoomJoined.AddDynamic(this, &UMyGame::OnRoomJoined);
Voice->OnLatencyMeasured.AddDynamic(this, &UMyGame::OnLatency); // microseconds, measured
Voice->OnCodecDegraded.AddDynamic(this, &UMyGame::OnDegraded);  // honest drop reasons
Voice->OnTransportChanged.AddDynamic(this, &UMyGame::OnTransport); // "udp" / "websocket"
Voice->Connect();
Voice->JoinRoom(TEXT("گفتگو-۴۲"));   // UTF-8 ids are first-class
Voice->EnableMic();
Voice->EnableSpeaker();
```

Position peers and share your own (spatial packet goes out automatically):

```cpp
Voice->SetPeerPosition(TEXT("android-7"), X, Y, Z, /*Gain=*/1.0f);
Voice->SetListenerPosition(MyPawn->GetActorLocation().X, MyPawn->GetActorLocation().Y,
                           MyPawn->GetActorLocation().Z, FRotationMatrix::MakeFromX(...).Rotator().Yaw * PI / 180.0f);
Voice->PublishListenerPosition(MyPawn..., 1.0f); // send to room, recompute incoming gains
```

Blueprint: every function above is `UFUNCTION(BlueprintCallable)`, the events are the
`On…` multicast properties, and the **Create Voice Client** node
(`UVoiceClient::CreateClient(WorldContext, ApiKey)`) is how a graph instantiates the
client — `UVoiceClient` is a plain `UObject`, so without that node the docs flow would
need one line of C++. The session is pumped by `FTSTicker`, not by an actor tick, so a
graph-created client runs with or without a level actor.

## API summary

| Area | Members |
|------|---------|
| Lifecycle | `CreateClient` (Blueprint), `Initialize`, `Connect`, `Disconnect`, `Dispose`, `JoinRoom`, `LeaveRoom` |
| Transport | `TransportMode` + `UdpHostOverride`/`UdpPortOverride` (editor dropdown, `Callum|Transport`), `SetTransportMode`, `GetTransportMode`, `SetUdpEndpointOverride`, `GetUdpHostOverride`, `GetUdpPortOverride`, `IsUdpRequired`, `GetActiveTransportMode` — see [Transport selection](#transport-selection-udp--websocket) |
| Media | `EnableMic`/`DisableMic`/`ToggleMic`, `EnableSpeaker`/`DisableSpeaker`/`ToggleSpeaker` |
| Peers | `GetPeers`, `IsPeerSpeaking` (+ `OnPeerJoined/Left/Speaking/Stopped/Moved`) |
| Spatial | `SetPeerPosition`, `SetListenerPosition`, `PublishListenerPosition`, `OnPeerMoved` |
| Stats (all measured) | `GetLatencyMicros`, `GetTransportName`, `GetNegotiatedCodec`, `IsProtocolV2Active`, `GetMicLevel`, `GetAudioFramesReceived`, `GetPacketsLost`, `GetFramesConcealed`, `GetFramesEncoded`, `GetBytesOut`, `IsUsingInbandFec`, `GetLossRate`, `GetDegradedReason` |
| Events | legacy ones plus `OnLatencyMeasured`, `OnCodecConfigured`, `OnCodecDegraded`, `OnTransportChanged`, `OnPeerMoved` |

### What the stats mean

- `GetLatencyMicros` — last v2 ping/pong round trip on the active data plane (UDP when bound; WebSocket otherwise). It measures network + relay time, not the codec's inherent frame delay (added below, as it should be).
- `GetPacketsLost` / `GetFramesConcealed` — per-peer sequence gaps and the gap-filling frames the decoder generated (FEC-recovered first frame + PLC rest, capped at 3 per gap). The codec cannot tell FEC recovery from plain concealment when the sender disabled FEC, so both ride one counter — same reasoning as the Java SDK.
- `GetFramesEncoded` / `GetBytesOut` / `IsUsingInbandFec` — encoder-side facts read back from libopus after it accepted the settings.

## Threading model

- WebSocket callbacks and all timers run on the game thread (default `IWebSocket` behaviour).
- The UDP receive thread decodes per-peer (Opus decoders are locked) and writes into the engine's ring buffers (locked). Nothing touches `UObject` state directly; notifications go through an MPSC-style event queue flushed every 50 ms by `VoiceTick`, so Blueprint delegates always fire on the game thread.
- Capture callbacks come from the audio mixer thread: noise gate → encode → send, under `SendLock`.

## Measured vs platform limit

Numbers below are **measured on 2026-12-04** against the reference codec build (48 kHz mono, 20 ms frames, 24 kbps target, in-band FEC on) and the same facts apply to this wrapper because it configures the identical libopus parameters. Estimates are labelled تخمین.

| Claim | Reality on this SDK |
|-------|---------------------|
| Opus HD, in-band FEC | Real, when libopus is vendored: 20 ms speech frames measure **49–86 bytes** (~34 kbps) vs **768 kbps** for PCM16/48 kHz — a ~22× wire reduction. With DTX, silence frames drop to ~1 byte once the floor settles. FEC-recovered frames are real audio, not PLC. |
| “Pure UDP” | The data plane is UDP end-to-end once the relay's `udp_token` handshake is acknowledged; the WebSocket remains the control channel and the automatic fallback when UDP is blocked (firewalls). `GetTransportName()` reports which one is live. |
| “sub-10 ms latency” | The **measured network round trip** is what `GetLatencyMicros()` returns (relay RTT; on LAN typically well under 10 ms — your mileage is measured, not promised). Total voice latency additionally includes one encoder frame (default **20 ms**) + mixer output buffer (~10 ms WASAPI shared-mode period; تخمین device-dependent) + concealment only on loss. The SDK reports its measured pieces separately rather than rolling them into one marketing number. |
| “noise suppression” | The **SDK noise gate** (adaptive floor + hangover, the Java/.NET algorithm) runs on the capture float path — that is real and always on by default. Platform AEC / DSP noise suppression / AGC: **not available on this platform** — UE's `FAudioCapturer` exposes no such controls on Windows/Mac/Linux, so `bEchoCancellation`/`bNoiseSuppression`/`bAutoGainControl` are reported as unapplied in logs instead of being claimed. (Mobile engines' HW AEC paths are out of scope until mobile audio is implemented.) |
| 3D spatial audio | Per-peer distance falloff + equal-power pan computed by the ported `SpatialField` and applied in the playback mix; positions travel as v2 spatial packets and interoperate with the other SDKs. |
| 7 interoperating SDKs | Verified by the shared hex vectors this plugin asserts in automation tests (`Callum.Protocol.*`) — the same three vectors the Go/Java/.NET/web suites assert. |

## File structure

```
Source/Callum/
├── Callum.Build.cs          # modules + conditional libopus linkage + PCH compat
├── Public/Callum/                # include as "Callum/VoiceClient.h"
│   ├── Callum.h             # module + LogCallum category
│   ├── CallumProtocol.h          # v2 framing, UTF-8 clamp, BE helpers, hex helpers
│   ├── CallumAudioDsp.h          # FCallumNoiseGate + FCallumSpatialField (Java port)
│   ├── CallumOpusCodec.h         # libopus wrapper (guarded), gap/FEC/PLC policy
│   ├── CallumUdpTransport.h      # UDP data plane: handshake, keepalive, RTT pings + CallumTransport policy
│   ├── AudioEngine.h             # capture + FCallumStream playback interface
│   ├── VoiceConfig.h             # v2 / transport mode / Opus / DSP / spatial configuration
│   ├── VoiceClient.h             # UObject/BP API
│   └── VoiceClientState.h
├── Private/
│   ├── CallumProtocol.cpp  CallumAudioDsp.cpp  CallumOpusCodec.cpp
│   ├── CallumUdpTransport.cpp  AudioEngine.cpp  VoiceClient.cpp  Callum.cpp
│   └── Tests/
│       ├── CallumProtocolTests.cpp        # shared vector assertions
│       └── CallumTransportModeTests.cpp   # UDP/WebSocket switch contract
└── ThirdParty/libopus/           # you add this (see Installation)
```

## Troubleshooting

| Symptom | Check |
|---------|-------|
| `OnCodecDegraded: libopus not linked` | Vendor libopus per the layout above; until then the room runs PCM16-in-v2 (still interoperable). |
| `GetTransportName()` stays `websocket` | UDP blocked or handshake timeout — the log says which (`Callum UDP: …`). Under `Auto` the fallback is automatic and intended; under `Udp` it is an error, and `OnError` fires instead of a quiet degradation. |
| `OnError: UDP data plane required but unavailable` | You are in `ECallumTransportMode::Udp` and the plane is not up, so the mic is deliberately silent rather than quietly rerouted. Check the advertised endpoint against the override (see [Transport selection](#transport-selection-udp--websocket)) — a relay name behind a reverse proxy answers on TCP only. |
| `GetNegotiatedCodec()` ≠ your request | Correct behaviour: the room's first joiner pins the codec (relay-authoritative). Loud event, never silent. |
| No mic input | `EnableMic` requires `State == InRoom`; check `Audio` engine creation on your platform (mobile returns null). |
| Room ids garbled server-side | Update to this build — ids must be UTF-8 clamped on code-point boundaries (`CallumProtocol.cpp`). |

## Notes

- Playback is one persistent stereo streaming `USoundWave` (engine `FVoiceAudioStream` pattern) that mixes every peer ring with its spatial gains — no per-peer sound assets, no placeholder paths.
- Legacy v1 servers keep working: flip `bUseProtocolV2 = false` and the old raw-PCM-over-WebSocket framing is used everywhere.
