// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * Callum wire protocol v2 — the byte layout the Go relay speaks.
 *
 *	[1B magic=0xCF][1B version=0x02][1B type][1B roomLen][room][1B peerLen][peer][payload]
 *
 * The same framing is used on the UDP data plane and, once negotiated, as the
 * payload of WebSocket binary frames, so a UDP peer and a WebSocket peer
 * exchange byte-identical audio. Identical to ir.cloudfort.callum.voice.wire
 * .CallumProtocol (Java), Callum.Voice.Wire.CallumProtocol (.NET/Unity) and
 * web/callum-v2.js.
 */
struct CALLUM_API FCallumPacket
{
	uint8 Type = 0;
	FString RoomId;
	FString PeerId;
	TArray<uint8> Payload;
};

class CALLUM_API FCallumProtocol
{
public:
	static constexpr uint8 Magic = 0xCF;
	static constexpr uint8 Version = 0x02;

	static constexpr uint8 TypeHandshake = 0x01;
	static constexpr uint8 TypeAudio = 0x02;
	static constexpr uint8 TypeSpatial = 0x03;
	static constexpr uint8 TypePing = 0x04;
	static constexpr uint8 TypePong = 0x05;
	static constexpr uint8 TypeBye = 0x06;
	static constexpr uint8 TypeAck = 0x07;
	static constexpr uint8 TypeError = 0x08;

	static const TCHAR* CodecOpus;
	static const TCHAR* CodecPcm16;

	/** Audio payloads carry a sequence number so receivers can detect loss and run PLC. */
	static constexpr int32 SeqHeaderBytes = 4;

	static constexpr int32 MaxIdBytes = 255;
	/** 2 framing + 1 type + (1 + 255) room + (1 + 255) peer. */
	static constexpr int32 MaxHeaderBytes = 2 + 1 + 1 + MaxIdBytes + 1 + MaxIdBytes;

	/**
	 * Largest payload a v2 frame may carry. Sized for the codec a room falls back
	 * to, not the preferred one: a 60 ms frame at 48 kHz PCM is 5760 bytes plus the
	 * 4-byte sequence header, where an Opus packet never exceeds 1275. A cap sized
	 * for Opus alone silently drops every frame of a room that pinned PCM.
	 */
	static constexpr int32 MaxPayloadBytes = 8192;

	/** The whole frame, which is also the size a UDP receive buffer must hold. */
	static constexpr int32 MaxPacketBytes = MaxHeaderBytes + MaxPayloadBytes;

	/**
	 * Serialise a packet. Room and peer ids are UTF-8, clamped to the one byte
	 * length header, so an over-long identifier never fragments a datagram.
	 */
	static TArray<uint8> Encode(uint8 Type, const FString& RoomId, const FString& PeerId, const uint8* Payload = nullptr, int32 PayloadLen = 0);
	static TArray<uint8> Encode(uint8 Type, const FString& RoomId, const FString& PeerId, const TArray<uint8>& Payload);

	/** Audio frame: big-endian sequence number plus the Opus (or PCM) payload. */
	static TArray<uint8> EncodeAudio(const FString& RoomId, const FString& PeerId, uint32 Seq, const uint8* Frame, int32 FrameLen);
	static TArray<uint8> EncodeAudio(const FString& RoomId, const FString& PeerId, uint32 Seq, const TArray<uint8>& Frame);
	static TArray<uint8> EncodeSpatial(const FString& RoomId, const FString& PeerId, const FString& Json);
	static TArray<uint8> EncodeHandshake(const FString& RoomId, const FString& PeerId, const FString& Json);
	static TArray<uint8> EncodePing(const FString& RoomId, const FString& PeerId, int64 ClientTsNs, int64 ServerTsNs);
	static TArray<uint8> EncodeBye(const FString& RoomId, const FString& PeerId);

	static bool IsV2(const uint8* Data, int32 Len);

	/**
	 * Parse a v2 packet. Returns false when the buffer is not a well-formed v2
	 * frame, which is how legacy v1 audio stays readable on the same socket.
	 */
	static bool TryDecode(const uint8* Data, int32 Len, FCallumPacket& OutPacket);
	static bool TryDecode(const TArray<uint8>& Data, FCallumPacket& OutPacket);

	/** Reads the sequence header out of an audio payload; false when too short. */
	static bool ReadAudioSeq(const TArray<uint8>& Payload, uint32& OutSeq);

	/** Strips the 4-byte sequence header from an audio payload. */
	static void GetAudioFrame(const TArray<uint8>& Payload, TArray<uint8>& OutFrame);

	/** Big-endian nanosecond stamp from a ping/pong payload, or 0 when absent. */
	static int64 ReadTsNs(const TArray<uint8>& Payload, int32 Index);

	// ── id / text encoding ────────────────────────────────────────────

	/**
	 * Ids travel as UTF-8 bytes, the way the Go relay encodes them, so a room
	 * named in any script (Persian room ids are a real case) matches between
	 * clients. The length header is one byte, so an over-long id is clamped to
	 * 255 bytes on a code-point boundary rather than cast down (a 300 byte id
	 * announced as 44 would split the frame) or cut mid-character.
	 */
	static TArray<uint8> ClampId(const FString& Value);
	static FString DecodeId(const uint8* Data, int32 Length);

	/** Spatial JSON numbers: trim trailing zeros like the Java/web encoders. */
	static FString TrimFloat(double Value, int32 Decimals);

	// ── byte helpers ─────────────────────────────────────────────────

	static void WriteBE32(uint8* Out, uint32 Value);
	static void WriteBE64(uint8* Out, int64 Value);
	static uint32 ReadBE32(const uint8* In);
	static int64 ReadBE64(const uint8* In);

	// ── test helpers ─────────────────────────────────────────────────

	static FString ToHex(const uint8* Data, int32 Len);
	static FString ToHex(const TArray<uint8>& Data);
	static TArray<uint8> FromHex(const FString& Hex);

	/** Wall-clock nanoseconds since the Unix epoch, the client_ts_ns stamp. */
	static int64 UnixTimeNanos();
};
