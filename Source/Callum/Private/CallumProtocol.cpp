// Copyright Cloudfort. All Rights Reserved.

#include "Callum/CallumProtocol.h"
#include "Callum/Callum.h"

const TCHAR* FCallumProtocol::CodecOpus = TEXT("opus");
const TCHAR* FCallumProtocol::CodecPcm16 = TEXT("pcm16");

TArray<uint8> FCallumProtocol::Encode(uint8 Type, const FString& RoomId, const FString& PeerId, const uint8* Payload, int32 PayloadLen)
{
	if (PayloadLen < 0)
	{
		PayloadLen = 0;
	}
	if (PayloadLen > MaxPayloadBytes)
	{
		// Refused, never truncated: a chopped frame is not a quieter frame, it is noise
		// at the peer. The cap is sized for the 60 ms PCM fallback (5764 B), so reaching
		// this means a caller ignored it. Same rule as the relay and the other SDKs.
		UE_LOG(LogCallum, Warning, TEXT("Callum v2 encode: %d-byte payload exceeds the %d-byte cap; frame refused"),
			PayloadLen, MaxPayloadBytes);
		return TArray<uint8>();
	}

	const TArray<uint8> Room = ClampId(RoomId);
	const TArray<uint8> Peer = ClampId(PeerId);

	TArray<uint8> Out;
	Out.Reserve(6 + Room.Num() + Peer.Num() + PayloadLen);
	Out.Add(Magic);
	Out.Add(Version);
	Out.Add(Type);
	Out.Add((uint8)Room.Num());
	Out.Append(Room);
	Out.Add((uint8)Peer.Num());
	Out.Append(Peer);
	if (Payload && PayloadLen > 0)
	{
		Out.Append(Payload, PayloadLen);
	}
	return Out;
}

TArray<uint8> FCallumProtocol::Encode(uint8 Type, const FString& RoomId, const FString& PeerId, const TArray<uint8>& Payload)
{
	return Encode(Type, RoomId, PeerId, Payload.GetData(), Payload.Num());
}

TArray<uint8> FCallumProtocol::EncodeAudio(const FString& RoomId, const FString& PeerId, uint32 Seq, const uint8* Frame, int32 FrameLen)
{
	if (FrameLen < 0)
	{
		FrameLen = 0;
	}
	TArray<uint8> Payload;
	Payload.Reserve(SeqHeaderBytes + FrameLen);
	uint8 SeqBytes[SeqHeaderBytes];
	WriteBE32(SeqBytes, Seq);
	Payload.Append(SeqBytes, SeqHeaderBytes);
	if (Frame && FrameLen > 0)
	{
		Payload.Append(Frame, FrameLen);
	}
	return Encode(TypeAudio, RoomId, PeerId, Payload);
}

TArray<uint8> FCallumProtocol::EncodeAudio(const FString& RoomId, const FString& PeerId, uint32 Seq, const TArray<uint8>& Frame)
{
	return EncodeAudio(RoomId, PeerId, Seq, Frame.GetData(), Frame.Num());
}

TArray<uint8> FCallumProtocol::EncodeSpatial(const FString& RoomId, const FString& PeerId, const FString& Json)
{
	// The JSON id is sent as-is (not pretty-printed) so a spatial packet from this
	// client hex-matches the packet any other SDK produces for the same field.
	FTCHARToUTF8 Utf8(*Json);
	return Encode(TypeSpatial, RoomId, PeerId, reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
}

TArray<uint8> FCallumProtocol::EncodeHandshake(const FString& RoomId, const FString& PeerId, const FString& Json)
{
	FTCHARToUTF8 Utf8(*Json);
	return Encode(TypeHandshake, RoomId, PeerId, reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
}

TArray<uint8> FCallumProtocol::EncodePing(const FString& RoomId, const FString& PeerId, int64 ClientTsNs, int64 ServerTsNs)
{
	uint8 Payload[16];
	WriteBE64(Payload, ClientTsNs);
	WriteBE64(Payload + 8, ServerTsNs);
	return Encode(TypePing, RoomId, PeerId, Payload, UE_ARRAY_COUNT(Payload));
}

TArray<uint8> FCallumProtocol::EncodeBye(const FString& RoomId, const FString& PeerId)
{
	return Encode(TypeBye, RoomId, PeerId);
}

bool FCallumProtocol::IsV2(const uint8* Data, int32 Len)
{
	return Len >= 5 && Data[0] == Magic && Data[1] == Version;
}

bool FCallumProtocol::TryDecode(const uint8* Data, int32 Len, FCallumPacket& OutPacket)
{
	// [magic][version][type][roomLen][...] — five bytes is the smallest header
	// that can even declare ids, so anything shorter is not a v2 frame.
	if (!Data || Len < 5)
	{
		return false;
	}
	if (Data[0] != Magic || Data[1] != Version)
	{
		return false;
	}

	const int32 RoomLen = Data[3];
	const int32 PeerOffset = 4 + RoomLen;
	if (Len <= PeerOffset)
	{
		return false;
	}
	const int32 PeerLen = Data[PeerOffset];
	const int32 PayloadOffset = PeerOffset + 1 + PeerLen;
	if (Len < PayloadOffset)
	{
		return false;
	}

	OutPacket.Type = Data[2];
	OutPacket.RoomId = DecodeId(Data + 4, RoomLen);
	OutPacket.PeerId = DecodeId(Data + PeerOffset + 1, PeerLen);
	OutPacket.Payload.SetNumUninitialized(Len - PayloadOffset);
	if (OutPacket.Payload.Num() > 0)
	{
		FMemory::Memcpy(OutPacket.Payload.GetData(), Data + PayloadOffset, OutPacket.Payload.Num());
	}
	return true;
}

bool FCallumProtocol::TryDecode(const TArray<uint8>& Data, FCallumPacket& OutPacket)
{
	return TryDecode(Data.GetData(), Data.Num(), OutPacket);
}

bool FCallumProtocol::ReadAudioSeq(const TArray<uint8>& Payload, uint32& OutSeq)
{
	if (Payload.Num() < SeqHeaderBytes)
	{
		return false;
	}
	OutSeq = ReadBE32(Payload.GetData());
	return true;
}

void FCallumProtocol::GetAudioFrame(const TArray<uint8>& Payload, TArray<uint8>& OutFrame)
{
	if (Payload.Num() < SeqHeaderBytes)
	{
		OutFrame.Reset();
		return;
	}
	OutFrame.SetUninitialized(Payload.Num() - SeqHeaderBytes);
	FMemory::Memcpy(OutFrame.GetData(), Payload.GetData() + SeqHeaderBytes, OutFrame.Num());
}

int64 FCallumProtocol::ReadTsNs(const TArray<uint8>& Payload, int32 Index)
{
	if (Payload.Num() < Index + 8)
	{
		return 0;
	}
	return ReadBE64(Payload.GetData() + Index);
}

TArray<uint8> FCallumProtocol::ClampId(const FString& Value)
{
	// FString::CStr()/operator* is valid (null-terminated) even for empty strings,
	// so no IsEmpty() dance is needed — and a ternary mixing TEXT("") (const TCHAR*)
	// with *Value (const TCHAR&) would not even compile.
	FTCHARToUTF8 Utf8(*Value);
	const uint8* Bytes = reinterpret_cast<const uint8*>(Utf8.Get());
	int32 Length = Utf8.Length();

	if (Length > MaxIdBytes)
	{
		// Back the cut off any UTF-8 continuation bytes (10xxxxxx) so the clamp
		// lands on a code-point boundary — a half character would decode as U+FFFD
		// on the relay and break room lookups for multi-byte ids.
		int32 End = MaxIdBytes;
		while (End > 0 && (Bytes[End] & 0xC0) == 0x80)
		{
			--End;
		}
		Length = End;
	}

	TArray<uint8> Out;
	Out.Append(Bytes, Length);
	return Out;
}

FString FCallumProtocol::DecodeId(const uint8* Data, int32 Length)
{
	if (!Data || Length <= 0)
	{
		return FString();
	}
	// UTF8_TO_TCHAR wants a NUL-terminated buffer; ids are at most 255 bytes.
	// (Never FString(Count, Ptr) — that repeats one character.)
	ANSICHAR Buffer[MaxIdBytes + 1];
	FMemory::Memcpy(Buffer, Data, Length);
	Buffer[Length] = '\0';
	return FString(UTF8_TO_TCHAR(Buffer));
}

FString FCallumProtocol::TrimFloat(double Value, int32 Decimals)
{
	// Mirrors the Java trim(float, decimals): round to the given precision, emit
	// integers without a decimal point, and drop trailing zeros otherwise, so
	// {"x":1.5,...} is byte-identical across SDKs.
	const double Scale = FMath::Pow(10.0, Decimals);
	double Rounded = FMath::RoundToDouble(Value * Scale) / Scale;
	if (Rounded == 0.0)
	{
		Rounded = 0.0; // normalise -0 so JSON never carries "-0"
	}
	const double Truncated = FMath::TruncToReal(Rounded);
	if (Rounded == Truncated)
	{
		return FString::Printf(TEXT("%lld"), (long long)Truncated);
	}
	return FString::SanitizeFloat((float)Rounded, Decimals);
}

void FCallumProtocol::WriteBE32(uint8* Out, uint32 Value)
{
	Out[0] = (uint8)(Value >> 24);
	Out[1] = (uint8)(Value >> 16);
	Out[2] = (uint8)(Value >> 8);
	Out[3] = (uint8)Value;
}

void FCallumProtocol::WriteBE64(uint8* Out, int64 Value)
{
	const uint64 U = (uint64)Value;
	Out[0] = (uint8)(U >> 56);
	Out[1] = (uint8)(U >> 48);
	Out[2] = (uint8)(U >> 40);
	Out[3] = (uint8)(U >> 32);
	Out[4] = (uint8)(U >> 24);
	Out[5] = (uint8)(U >> 16);
	Out[6] = (uint8)(U >> 8);
	Out[7] = (uint8)U;
}

uint32 FCallumProtocol::ReadBE32(const uint8* In)
{
	return ((uint32)In[0] << 24) | ((uint32)In[1] << 16) | ((uint32)In[2] << 8) | (uint32)In[3];
}

int64 FCallumProtocol::ReadBE64(const uint8* In)
{
	uint64 U = 0;
	for (int32 I = 0; I < 8; ++I)
	{
		U = (U << 8) | (uint64)In[I];
	}
	return (int64)U;
}

FString FCallumProtocol::ToHex(const uint8* Data, int32 Len)
{
	FString Out;
	Out.Reserve(Len * 2);
	static const TCHAR* Digits = TEXT("0123456789abcdef");
	for (int32 I = 0; I < Len; ++I)
	{
		Out.AppendChar(Digits[(Data[I] >> 4) & 0xF]);
		Out.AppendChar(Digits[Data[I] & 0xF]);
	}
	return Out;
}

FString FCallumProtocol::ToHex(const TArray<uint8>& Data)
{
	return ToHex(Data.GetData(), Data.Num());
}

TArray<uint8> FCallumProtocol::FromHex(const FString& Hex)
{
	auto Digit = [](TCHAR C) -> int32
	{
		if (C >= TEXT('0') && C <= TEXT('9')) return C - TEXT('0');
		if (C >= TEXT('a') && C <= TEXT('f')) return C - TEXT('a') + 10;
		if (C >= TEXT('A') && C <= TEXT('F')) return C - TEXT('A') + 10;
		return -1;
	};

	TArray<uint8> Out;
	Out.Reserve(Hex.Len() / 2);
	for (int32 I = 0; I + 1 < Hex.Len(); I += 2)
	{
		const int32 Hi = Digit(Hex[I]);
		const int32 Lo = Digit(Hex[I + 1]);
		if (Hi < 0 || Lo < 0)
		{
			return {};
		}
		Out.Add((uint8)((Hi << 4) | Lo));
	}
	return Out;
}

int64 FCallumProtocol::UnixTimeNanos()
{
	// Same convention as the other SDKs (Java System.currentTimeMillis()*1e6):
	// wall-clock Unix nanoseconds. Tick math keeps this in 64-bit integer space;
	// a double would drop ~100 ns of resolution per stamp.
	const int64 UnixEpochTicks = 116444736000000000LL; // ticks between 0001-01-01 and 1970-01-01
	const int64 Ticks = FDateTime::UtcNow().GetTicks();
	return (Ticks - UnixEpochTicks) * 100LL;
}
