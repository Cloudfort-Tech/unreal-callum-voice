// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "HAL/Runnable.h"
#include <atomic>
#include "HAL/PlatformAtomics.h"
#include "Callum/CallumProtocol.h"

struct FIPv4Endpoint;
class FInternetAddr;
class FSocket;
class FRunnableThread;
class FCallumUdpChannel;

/**
 * Callbacks from the UDP data plane. Every method runs on the receive thread;
 * implementations must be thread-safe or marshal to the game thread.
 */
class FCallumUdpListener
{
public:
	virtual ~FCallumUdpListener() {}
	virtual void OnUdpAudio(const FString& PeerId, uint32 Seq, const TArray<uint8>& Frame) = 0;
	virtual void OnUdpSpatial(const FString& PeerId, const FString& Json) = 0;
	/** Round-trip time of the most recent ping, in nanoseconds. */
	virtual void OnUdpRoundTrip(int64 RttNanos) = 0;
	/** The server accepted our handshake and pinned this session's codec. */
	virtual void OnUdpAcknowledged(const FString& Codec, bool bRoomSpatial) = 0;
	/** Handshake failure or fatal relay error; the channel is done after this. */
	virtual void OnUdpFailed(const FString& Reason) = 0;
};

/** Parameters for the v2 UDP handshake; the relay authenticates the token and pins the room codec here. */
struct FCallumUdpHandshake
{
	FString Token;
	FString RoomId;
	FString PeerId;
	FString Codec;          // "opus" | "pcm16"
	int32 FrameMs = 20;
	bool bSpatial = true;
	int32 BitrateBps = 24000;
};

/**
 * The v2 UDP data plane: one socket per session, authenticated by the
 * udp_token the relay hands out on the WebSocket control channel. Framing is
 * byte-identical to the WebSocket binary path (FCallumProtocol), so a UDP peer
 * and a WebSocket peer interoperate. Port of UdpDataChannel.java.
 *
 * The receive thread decodes nothing itself beyond the packet header — it
 * forwards payloads to the listener. Pings are sent by the owner (keepalive
 * doubles as the latency probe); a pong carries the echoed client_ts_ns so the
 * round trip is measured, never estimated.
 */
class CALLUM_API FCallumUdpChannel
{
public:
	FCallumUdpChannel();
	~FCallumUdpChannel();

	/**
	 * Bind a socket, resolve the host (literal IPv4 or DNS A record), send the
	 * handshake and start the receive thread. Returns false on any local
	 * failure; a handshake timeout surfaces later via OnUdpFailed.
	 */
	bool Start(const FString& Host, int32 Port, const FCallumUdpHandshake& Handshake, float HandshakeTimeoutSeconds, FCallumUdpListener* InListener);

	void Stop();

	bool IsBound() const { return bBound.load(); }

	/** 8-byte big-endian client_ts_ns ping; the relay echoes a 16-byte pong. */
	bool SendPing();
	bool SendAudio(uint32 Seq, const uint8* Frame, int32 FrameLen);
	bool SendSpatial(const FString& Json);
	bool SendBye();

	int64 GetLastRttNanos() const { return FPlatformAtomics::AtomicRead(&RttNanos); }
	int64 GetBytesSent() const { return FPlatformAtomics::AtomicRead(&BytesSent); }

private:
	friend class FCallumUdpReceiveThread;

	void HandleDatagram(const uint8* Data, int32 Len);

	FSocket* Socket = nullptr;
	TSharedPtr<FInternetAddr> RemoteAddr;
	FString RoomId;
	FString PeerId;
	FCallumUdpListener* Listener = nullptr;
	FRunnableThread* ReceiveThread = nullptr;
	std::atomic<bool> bRunning{ false };
	std::atomic<bool> bBound{ false };
	
	float HandshakeDeadline = 0.0f;

	alignas(64) volatile int64 RttNanos = 0;
	alignas(64) volatile int64 BytesSent = 0;

	/** A whole v2 frame: the PCM fallback rides the same datagram as Opus and is larger. */
	static constexpr int32 MaxDatagramBytes = FCallumProtocol::MaxPacketBytes;
};
