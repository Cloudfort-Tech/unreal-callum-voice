// Copyright Cloudfort. All Rights Reserved.

#include "Callum/CallumUdpTransport.h"
#include "Callum/Callum.h"

#include "SocketSubsystem.h"
#include "Sockets.h"
#include "IPAddress.h"
#include "AddressInfoTypes.h"
#include "Common/UdpSocketBuilder.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "Misc/DateTime.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Dom/JsonObject.h"

// ── transport policy ─────────────────────────────────────────────────────────

namespace CallumTransport
{
	ECallumTransportMode EffectiveMode(ECallumTransportMode Mode, bool bEnableUdpLegacy)
	{
		// bEnableUdp is the older switch and stays the stronger one: switched off it
		// forbids UDP whatever the mode asks for, so no combination can mean
		// "required but disabled".
		return bEnableUdpLegacy ? Mode : ECallumTransportMode::WebSocket;
	}

	bool AllowsUdp(ECallumTransportMode Mode, bool bEnableUdpLegacy)
	{
		return EffectiveMode(Mode, bEnableUdpLegacy) != ECallumTransportMode::WebSocket;
	}

	bool RequiresUdp(ECallumTransportMode Mode, bool bEnableUdpLegacy)
	{
		return EffectiveMode(Mode, bEnableUdpLegacy) == ECallumTransportMode::Udp;
	}

	bool CarriesAudioOverWebSocket(ECallumTransportMode Mode, bool bEnableUdpLegacy)
	{
		return EffectiveMode(Mode, bEnableUdpLegacy) != ECallumTransportMode::Udp;
	}

	FString ResolveHost(const FString& AdvertisedHost, const FString& HostOverride)
	{
		const FString Trimmed = HostOverride.TrimStartAndEnd();
		return Trimmed.IsEmpty() ? AdvertisedHost : Trimmed;
	}

	int32 ResolvePort(int32 AdvertisedPort, int32 PortOverride)
	{
		return PortOverride > 0 ? PortOverride : AdvertisedPort;
	}
}

// ── receive thread ───────────────────────────────────────────────────────────

class FCallumUdpReceiveThread : public FRunnable
{
public:
	explicit FCallumUdpReceiveThread(FCallumUdpChannel* InChannel) : Channel(InChannel) {}

	virtual uint32 Run() override
	{
		ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		if (!Sockets)
		{
			return 0;
		}

		uint8 Buffer[FCallumUdpChannel::MaxDatagramBytes];
		TSharedPtr<FInternetAddr> Source = Sockets->CreateInternetAddr();
		double LastKeepalive = 0.0;
		double LastHandshake = FPlatformTime::Seconds(); // Start() sent the first one
		double LastReceived = LastHandshake;

		while (Channel->bRunning.load() && !Channel->bFailed.load())
		{
			if (Channel->Socket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(100)))
			{
				int32 BytesRead = 0;
				if (Channel->Socket->RecvFrom(Buffer, sizeof(Buffer), BytesRead, *Source))
				{
					if (BytesRead > 0)
					{
						LastReceived = FPlatformTime::Seconds();
						Channel->HandleDatagram(Buffer, BytesRead);
					}
				}
				else if (Channel->bRunning.load())
				{
					// Windows reports an ICMP answer to an earlier send as a reset here;
					// the socket is fine. Anything else ends the channel.
					const ESocketErrors Err = Sockets->GetLastErrorCode();
					if (Err != SE_NO_ERROR && Err != SE_EWOULDBLOCK && Err != SE_EINTR && Err != SE_ECONNRESET)
					{
						Channel->Fail(TEXT("udp receive failed"));
					}
				}
			}

			const double Now = FPlatformTime::Seconds();
			if (!Channel->bBound.load())
			{
				if (Now > Channel->HandshakeDeadline)
				{
					Channel->Fail(TEXT("udp handshake timed out; the relay never acknowledged the token"));
				}
				else if (Now - LastHandshake > FCallumUdpChannel::HandshakeResendSeconds)
				{
					// A single datagram can be lost, so it is repeated until it is answered.
					LastHandshake = Now;
					Channel->SendHandshake();
				}
				continue;
			}

			// Every ping is answered; this long without any datagram means the path is gone.
			if (Now - LastReceived > FCallumUdpChannel::SilenceLimitSeconds)
			{
				Channel->Fail(TEXT("udp went silent"));
				continue;
			}

			// The relay expires idle UDP sessions at 30 s; a 10 s keepalive doubles
			// as the latency probe, matching the Java channel's cadence (UdpDataChannel.java).
			if (Now - LastKeepalive > 10.0)
			{
				LastKeepalive = Now;
				Channel->SendPing();
			}
		}
		return 0;
	}

private:
	FCallumUdpChannel* Channel;
};

// ── channel ──────────────────────────────────────────────────────────────────

FCallumUdpChannel::FCallumUdpChannel() = default;

FCallumUdpChannel::~FCallumUdpChannel()
{
	Stop();
}

static TSharedPtr<FInternetAddr> ResolveEndpoint(const FString& Host, int32 Port, FString& OutError)
{
	ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	if (!Sockets)
	{
		OutError = TEXT("no socket subsystem");
		return nullptr;
	}

	TSharedPtr<FInternetAddr> Addr = Sockets->CreateInternetAddr();
	bool bValid = false;
	Addr->SetIp(*Host, bValid);
	if (!bValid)
	{
		// Not a literal IPv4: resolve the A record, the same way the Go relay's clients do.
		const FAddressInfoResult Found = Sockets->GetAddressInfo(*Host, nullptr,
			EAddressInfoFlags::Default, FNetworkProtocolTypes::IPv4);
		if (Found.ReturnCode != SE_NO_ERROR || Found.Results.Num() == 0)
		{
			OutError = FString::Printf(TEXT("dns: no A record for %s"), *Host);
			return nullptr;
		}
		Addr = Found.Results[0].Address;
	}
	Addr->SetPort(Port);
	return Addr;
}

bool FCallumUdpChannel::Start(const FString& Host, int32 Port, const FCallumUdpHandshake& Handshake,
	float HandshakeTimeoutSeconds, FCallumUdpListener* InListener)
{
	Stop();
	bFailed = false;
	Listener = InListener;
	RoomId = Handshake.RoomId;
	PeerId = Handshake.PeerId;

	// An unresolved endpoint is a configuration fault, not something to swallow: the
	// caller either set UdpHostOverride/UdpPortOverride or the relay advertised a
	// token, and one of those two has to name a real socket address.
	if (Host.TrimStartAndEnd().IsEmpty() || Port <= 0 || Port > 65535)
	{
		const FString Unresolved = FString::Printf(TEXT("udp endpoint unresolved: host='%s' port=%d"
			" (relay advertisement plus UdpHostOverride/UdpPortOverride)"), *Host, Port);
		UE_LOG(LogCallum, Warning, TEXT("Callum UDP: %s"), *Unresolved);
		if (Listener)
		{
			Listener->OnUdpFailed(Unresolved, false);
		}
		return false;
	}

	FString Error;
	RemoteAddr = ResolveEndpoint(Host, Port, Error);
	if (!RemoteAddr.IsValid())
	{
		UE_LOG(LogCallum, Warning, TEXT("Callum UDP: %s"), *Error);
		if (Listener)
		{
			Listener->OnUdpFailed(Error, false);
		}
		return false;
	}

	ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	// The buffer is sized for bursts; a dropped datagram is a concealed frame,
	// and the relay's own socket is 256 KB.
	Socket = FUdpSocketBuilder(TEXT("CallumUdp"))
		.WithReceiveBufferSize(256 * 1024)
		.Build();
	if (!Socket)
	{
		Error = TEXT("could not bind a UDP socket");
		UE_LOG(LogCallum, Warning, TEXT("Callum UDP: %s"), *Error);
		if (Listener)
		{
			Listener->OnUdpFailed(Error, false);
		}
		return false;
	}

	// The handshake authenticates the udp_token the relay issued on the
	// WebSocket control channel; the relay drops any later packet whose ids do
	// not match this authenticated session (udp_v2.go relayUDPData).
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("token"), Handshake.Token);
	Root->SetStringField(TEXT("room"), Handshake.RoomId);
	Root->SetStringField(TEXT("peer"), Handshake.PeerId);
	Root->SetNumberField(TEXT("proto"), 2);
	Root->SetStringField(TEXT("codec"), Handshake.Codec);
	Root->SetNumberField(TEXT("frame_ms"), Handshake.FrameMs);
	Root->SetBoolField(TEXT("spatial"), Handshake.bSpatial);
	Root->SetNumberField(TEXT("bitrate_bps"), Handshake.BitrateBps);
	Root->SetNumberField(TEXT("client_ts_ns"), (double)FCallumProtocol::UnixTimeNanos());

	FString Json;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Json);
	FJsonSerializer::Serialize(Root, Writer);

	HandshakePacket = FCallumProtocol::EncodeHandshake(RoomId, PeerId, Json);
	if (!SendHandshake())
	{
		const int32 Err = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM) ?
			ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastSocketError() : 0;
		Error = FString::Printf(TEXT("handshake send failed (socket error %d)"), Err);
		UE_LOG(LogCallum, Warning, TEXT("Callum UDP: %s"), *Error);
		Sockets->DestroySocket(Socket);
		Socket = nullptr;
		if (Listener)
		{
			Listener->OnUdpFailed(Error, false);
		}
		return false;
	}
	HandshakeDeadline = FPlatformTime::Seconds() + FMath::Max(1.0, (double)HandshakeTimeoutSeconds);
	bRunning = true;
	ReceiveThread = FRunnableThread::Create(new FCallumUdpReceiveThread(this), TEXT("CallumUdpRx"), 128 * 1024, TPri_Normal);
	if (!ReceiveThread)
	{
		bRunning = false;
		Error = TEXT("could not start the UDP receive thread");
		Sockets->DestroySocket(Socket);
		Socket = nullptr;
		if (Listener)
		{
			Listener->OnUdpFailed(Error, false);
		}
		return false;
	}

	UE_LOG(LogCallum, Log, TEXT("Callum UDP: handshake sent to %s:%d for room %s"), *Host, Port, *RoomId);
	return true;
}

void FCallumUdpChannel::Stop()
{
	if (bRunning.load())
	{
		SendBye(); // best effort, like the Java channel's close()
		bRunning = false;
	}

	if (ReceiveThread)
	{
		// Close wakes the blocked RecvFrom; Wait() joins a thread that already
		// returned on its own.
		if (Socket)
		{
			Socket->Close();
		}
		ReceiveThread->Wait();
		delete ReceiveThread;
		ReceiveThread = nullptr;
	}

	if (Socket)
	{
		if (ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM))
		{
			Sockets->DestroySocket(Socket);
		}
		Socket = nullptr;
	}
	bBound = false;
	Listener = nullptr;
}

bool FCallumUdpChannel::SendHandshake()
{
	int32 Sent = 0;
	if (Socket && RemoteAddr.IsValid()
		&& Socket->SendTo(HandshakePacket.GetData(), HandshakePacket.Num(), Sent, *RemoteAddr))
	{
		FPlatformAtomics::InterlockedAdd(&BytesSent, (int64)Sent);
		return true;
	}
	return false;
}

void FCallumUdpChannel::Fail(const FString& Reason)
{
	const bool bWasCarrying = bBound.exchange(false);
	// One failure is one report, and a channel closed on purpose has not failed.
	if (bFailed.exchange(true) || !bRunning.load())
	{
		return;
	}
	if (FCallumUdpListener* L = Listener)
	{
		L->OnUdpFailed(Reason, bWasCarrying);
	}
}

bool FCallumUdpChannel::SendPing()
{
	// 8-byte big-endian client_ts_ns; the relay answers with a pong echoing
	// client_ts_ns + server_ts_ns. The 16-byte form is accepted on send too.
	const int64 Ts = FCallumProtocol::UnixTimeNanos();
	uint8 Payload[8];
	FCallumProtocol::WriteBE64(Payload, Ts);
	const TArray<uint8> Packet = FCallumProtocol::Encode(FCallumProtocol::TypePing, RoomId, PeerId, Payload, UE_ARRAY_COUNT(Payload));
	if (Socket && RemoteAddr.IsValid())
	{
		int32 Sent = 0;
		if (Socket->SendTo(Packet.GetData(), Packet.Num(), Sent, *RemoteAddr))
		{
			FPlatformAtomics::InterlockedAdd(&BytesSent, (int64)Sent);
			return true;
		}
	}
	return false;
}

bool FCallumUdpChannel::SendAudio(uint32 Seq, const uint8* Frame, int32 FrameLen)
{
	const TArray<uint8> Packet = FCallumProtocol::EncodeAudio(RoomId, PeerId, Seq, Frame, FrameLen);
	if (Packet.Num() == 0)
	{
		// The frame cap refused it: reporting that as sent would hide the drop.
		return false;
	}
	if (Socket && bBound.load() && RemoteAddr.IsValid())
	{
		int32 Sent = 0;
		if (Socket->SendTo(Packet.GetData(), Packet.Num(), Sent, *RemoteAddr))
		{
			FPlatformAtomics::InterlockedAdd(&BytesSent, (int64)Sent);
			return true;
		}
	}
	return false;
}

bool FCallumUdpChannel::SendSpatial(const FString& Json)
{
	const TArray<uint8> Packet = FCallumProtocol::EncodeSpatial(RoomId, PeerId, Json);
	if (Packet.Num() == 0)
	{
		return false; // refused by the frame cap, not sent
	}
	if (Socket && bBound.load() && RemoteAddr.IsValid())
	{
		int32 Sent = 0;
		if (Socket->SendTo(Packet.GetData(), Packet.Num(), Sent, *RemoteAddr))
		{
			FPlatformAtomics::InterlockedAdd(&BytesSent, (int64)Sent);
			return true;
		}
	}
	return false;
}

bool FCallumUdpChannel::SendBye()
{
	const TArray<uint8> Packet = FCallumProtocol::EncodeBye(RoomId, PeerId);
	if (Socket && RemoteAddr.IsValid())
	{
		int32 Sent = 0;
		return Socket->SendTo(Packet.GetData(), Packet.Num(), Sent, *RemoteAddr);
	}
	return false;
}

void FCallumUdpChannel::HandleDatagram(const uint8* Data, int32 Len)
{
	FCallumPacket Packet;
	if (!FCallumProtocol::TryDecode(Data, Len, Packet))
	{
		return; // Not v2 on UDP — nothing legitimate produces that here.
	}
	// The ack/error for our own handshake and our pongs carry our peer id; only
	// media frames are skipped when they come back addressed to us.
	if ((Packet.Type == FCallumProtocol::TypeAudio || Packet.Type == FCallumProtocol::TypeSpatial)
		&& Packet.PeerId == PeerId)
	{
		return;
	}

	FCallumUdpListener* L = Listener;
	switch (Packet.Type)
	{
	case FCallumProtocol::TypeAck:
	{
		// The ack payload is the JSON the relay wrote; ids were consumed already.
		TArray<ANSICHAR> Ansi;
		Ansi.Append((const ANSICHAR*)Packet.Payload.GetData(), Packet.Payload.Num());
		Ansi.Add('\0');
		const FString Json = FString(UTF8_TO_TCHAR(Ansi.GetData()));

		TSharedPtr<FJsonObject> Root;
		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
		FString Codec;
		bool bSpatial = false;
		if (FJsonSerializer::Deserialize(Reader, Root) && Root.IsValid())
		{
			Root->TryGetStringField(TEXT("codec"), Codec);
			Root->TryGetBoolField(TEXT("spatial"), bSpatial);
		}
		bBound = true;
		UE_LOG(LogCallum, Log, TEXT("Callum UDP: session acknowledged, room codec %s"), *Codec);
		if (L)
		{
			L->OnUdpAcknowledged(Codec.IsEmpty() ? FString(FCallumProtocol::CodecOpus) : Codec, bSpatial);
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
		if (L)
		{
			L->OnUdpAudio(Packet.PeerId, Seq, Frame);
		}
		break;
	}

	case FCallumProtocol::TypeSpatial:
	{
		TArray<ANSICHAR> Ansi;
		Ansi.Append((const ANSICHAR*)Packet.Payload.GetData(), Packet.Payload.Num());
		Ansi.Add('\0');
		if (L)
		{
			L->OnUdpSpatial(Packet.PeerId, FString(UTF8_TO_TCHAR(Ansi.GetData())));
		}
		break;
	}

	case FCallumProtocol::TypePong:
	{
		const int64 ClientTs = FCallumProtocol::ReadTsNs(Packet.Payload, 0);
		if (ClientTs > 0)
		{
			const int64 Rtt = FCallumProtocol::UnixTimeNanos() - ClientTs;
			FPlatformAtomics::AtomicStore(&RttNanos, Rtt);
			if (L)
			{
				L->OnUdpRoundTrip(Rtt);
			}
		}
		break;
	}

	case FCallumProtocol::TypeError:
	{
		TArray<ANSICHAR> Ansi;
		Ansi.Append((const ANSICHAR*)Packet.Payload.GetData(), Packet.Payload.Num());
		Ansi.Add('\0');
		const FString Reason = FString(UTF8_TO_TCHAR(Ansi.GetData()));
		UE_LOG(LogCallum, Warning, TEXT("Callum UDP: relay error: %s"), *Reason);
		// After the handshake this means the relay no longer knows the session:
		// nothing sent here is heard any more.
		Fail(Reason.IsEmpty() ? FString(TEXT("server rejected the udp session")) : Reason);
		break;
	}

	default:
		break;
	}
}
