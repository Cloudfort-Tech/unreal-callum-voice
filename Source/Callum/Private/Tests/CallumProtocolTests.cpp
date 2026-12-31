// Copyright Cloudfort. All Rights Reserved.

#include "Callum/CallumProtocol.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

/**
 * Wire-contract tests against the shared hex vectors every Callum SDK asserts
 * (Java CallumProtocolTest, .NET WireProtocolTests, web protocol_web_test, Go
 * protocol_web_test). A change here that diverges from those vectors breaks
 * interop by definition.
 */

namespace CallumProtocolTestVectors
{
	// room "room-42", peer "peer-A", seq 0x12345678, PCM 1000..8000 step 1000 int16 LE
	static const TCHAR* AudioHex = TEXT("cf020207726f6f6d2d343206706565722d4112345678e803d007b80ba00f88137017581b401f");

	// room "room-42", peer "peer-A", spatial json {"x":1.5,"y":0,"z":-2.25,"gain":1}
	static const TCHAR* SpatialHex = TEXT("cf020307726f6f6d2d343206706565722d417b2278223a312e352c2279223a302c227a223a2d322e32352c226761696e223a317d");

	// room "r", peer "p", client_ts_ns 0x17979cfe362a0000, server_ts_ns 0x17979cfe362be240
	static const TCHAR* PingHex = TEXT("cf02040172017017979cfe362a000017979cfe362be240");
}

using namespace CallumProtocolTestVectors;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumAudioVectorTest, "Callum.Protocol.Audio Vector Matches Shared Hex",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumAudioVectorTest::RunTest(const FString& Parameters)
{
	const int16 Samples[8] = { 1000, 2000, 3000, 4000, 5000, 6000, 7000, 8000 };
	const TArray<uint8> Encoded = FCallumProtocol::EncodeAudio(
		TEXT("room-42"), TEXT("peer-A"), 0x12345678u,
		reinterpret_cast<const uint8*>(Samples), sizeof(Samples));

	TestEqual(TEXT("audio frame hex matches the shared vector"),
		FCallumProtocol::ToHex(Encoded), FString(AudioHex));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumSpatialVectorTest, "Callum.Protocol.Spatial Vector Matches Shared Hex",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumSpatialVectorTest::RunTest(const FString& Parameters)
{
	const FString Json = TEXT("{\"x\":1.5,\"y\":0,\"z\":-2.25,\"gain\":1}");
	const TArray<uint8> Encoded = FCallumProtocol::EncodeSpatial(TEXT("room-42"), TEXT("peer-A"), Json);

	TestEqual(TEXT("spatial packet hex matches the shared vector"),
		FCallumProtocol::ToHex(Encoded), FString(SpatialHex));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumPingVectorTest, "Callum.Protocol.Ping Vector Matches Shared Hex",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumPingVectorTest::RunTest(const FString& Parameters)
{
	const int64 ClientTs = 0x17979cfe362a0000LL;
	const int64 ServerTs = 0x17979cfe362be240LL;
	const TArray<uint8> Encoded = FCallumProtocol::EncodePing(TEXT("r"), TEXT("p"), ClientTs, ServerTs);

	TestEqual(TEXT("ping packet hex matches the shared vector"),
		FCallumProtocol::ToHex(Encoded), FString(PingHex));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumDecodeTest, "Callum.Protocol.Decode Audio Vector Round-Trips",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumDecodeTest::RunTest(const FString& Parameters)
{
	const TArray<uint8> Raw = FCallumProtocol::FromHex(AudioHex);
	FCallumPacket Packet;
	TestTrue(TEXT("TryDecode accepts the vector"), FCallumProtocol::TryDecode(Raw, Packet));
	TestEqual(TEXT("type is audio"), (int32)Packet.Type, (int32)FCallumProtocol::TypeAudio);
	TestEqual(TEXT("room id"), Packet.RoomId, FString(TEXT("room-42")));
	TestEqual(TEXT("peer id"), Packet.PeerId, FString(TEXT("peer-A")));

	uint32 Seq = 0;
	TestTrue(TEXT("seq header readable"), FCallumProtocol::ReadAudioSeq(Packet.Payload, Seq));
	TestEqual(TEXT("seq is big-endian 0x12345678"), (int64)Seq, (int64)0x12345678u);

	TArray<uint8> Frame;
	FCallumProtocol::GetAudioFrame(Packet.Payload, Frame);
	TestEqual(TEXT("frame is the PCM after the seq header"), Frame.Num(), 16);
	if (Frame.Num() == 16)
	{
		const int16* Pcm = reinterpret_cast<const int16*>(Frame.GetData());
		TestEqual(TEXT("sample 0"), (int32)Pcm[0], 1000);
		TestEqual(TEXT("sample 7"), (int32)Pcm[7], 8000);
	}

	// Spatial payload carries the exact JSON text.
	FCallumPacket SpatialPacket;
	TestTrue(TEXT("TryDecode accepts the spatial vector"),
		FCallumProtocol::TryDecode(FCallumProtocol::FromHex(SpatialHex), SpatialPacket));
	TArray<ANSICHAR> SpatialBuf;
	SpatialBuf.Append((const ANSICHAR*)SpatialPacket.Payload.GetData(), SpatialPacket.Payload.Num());
	SpatialBuf.Add('\0');
	TestEqual(TEXT("spatial payload is the trimmed JSON"),
		FString(UTF8_TO_TCHAR(SpatialBuf.GetData())),
		FString(TEXT("{\"x\":1.5,\"y\":0,\"z\":-2.25,\"gain\":1}")));

	// Ping carries both stamps, big-endian, at offsets 0 and 8.
	FCallumPacket PingPacket;
	TestTrue(TEXT("TryDecode accepts the ping vector"),
		FCallumProtocol::TryDecode(FCallumProtocol::FromHex(PingHex), PingPacket));
	TestEqual(TEXT("client_ts_ns"), FCallumProtocol::ReadTsNs(PingPacket.Payload, 0), (int64)0x17979cfe362a0000LL);
	TestEqual(TEXT("server_ts_ns"), FCallumProtocol::ReadTsNs(PingPacket.Payload, 8), (int64)0x17979cfe362be240LL);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumDetectionTest, "Callum.Protocol.V2 Detection Rejects Legacy Frames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumDetectionTest::RunTest(const FString& Parameters)
{
	const TArray<uint8> V2 = FCallumProtocol::FromHex(AudioHex);
	TestTrue(TEXT("magic+version detected"), FCallumProtocol::IsV2(V2.GetData(), V2.Num()));

	// v1 legacy frame: [roomLen][room][peerLen][peer][PCM] — first byte is the
	// room length, never the magic in practice.
	const uint8 Legacy[] = { 0x03, 'a', 'b', 'c', 0x02, 'p', 'q', 0x10, 0x20 };
	TestFalse(TEXT("legacy PCM is not v2"), FCallumProtocol::IsV2(Legacy, UE_ARRAY_COUNT(Legacy)));

	FCallumPacket Packet;
	TestFalse(TEXT("TryDecode refuses the legacy frame"),
		FCallumProtocol::TryDecode(Legacy, UE_ARRAY_COUNT(Legacy), Packet));

	// Truncated v2 header must be refused, not mis-parsed.
	const uint8 Short[] = { 0xCF, 0x02, 0x02 };
	TestFalse(TEXT("short buffer refused"), FCallumProtocol::TryDecode(Short, UE_ARRAY_COUNT(Short), Packet));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumClampTest, "Callum.Protocol.Id Clamp Respects UTF-8 Code Points",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumClampTest::RunTest(const FString& Parameters)
{
	// ASCII overflow: 300 'a' clamps to exactly 255.
	FString Long(300, TEXT('a'));
	TestEqual(TEXT("ascii clamps to 255"), FCallumProtocol::ClampId(Long).Num(), 255);

	// 200 × 'é' is 400 UTF-8 bytes; byte 255 is the continuation byte of the
	// 128th character, so the clamp must land on 254 — a declared length equal
	// to the real byte length, never a split character.
	FString Accents;
	for (int32 I = 0; I < 200; ++I)
	{
		Accents += TEXT("é");
	}
	const TArray<uint8> Clamped = FCallumProtocol::ClampId(Accents);
	TestEqual(TEXT("2-byte chars clamp on boundary"), Clamped.Num(), 254);
	TestEqual(TEXT("last clamped byte is not a continuation byte"),
		(int32)(Clamped[Clamped.Num() - 1] & 0xC0), 0xC0);

	// Persian ids are the real case: multi-byte UTF-8 must survive encode and
	// decode untouched (room "گفتگو" — five U+06xx letters, two bytes each).
	const FString Persian = TEXT("گفتگو");
	const TArray<uint8> PersianBytes = FCallumProtocol::ClampId(Persian);
	TestEqual(TEXT("persian id is 10 UTF-8 bytes"), PersianBytes.Num(), 10);
	TestEqual(TEXT("persian id round-trips"), FCallumProtocol::DecodeId(PersianBytes.GetData(), PersianBytes.Num()), Persian);

	// And inside a full packet the ids must match what the relay would echo.
	const TArray<uint8> Packet = FCallumProtocol::EncodeAudio(Persian, Persian, 1, nullptr, 0);
	FCallumPacket Decoded;
	TestTrue(TEXT("persian packet decodes"), FCallumProtocol::TryDecode(Packet, Decoded));
	TestEqual(TEXT("decoded room equals original"), Decoded.RoomId, Persian);
	TestEqual(TEXT("decoded peer equals original"), Decoded.PeerId, Persian);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumTrimTest, "Callum.Protocol.Spatial Number Formatting Matches Web and Java",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumTrimTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("1.0 renders as integer"), FCallumProtocol::TrimFloat(1.0, 3), FString(TEXT("1")));
	TestEqual(TEXT("1.5 keeps one decimal"), FCallumProtocol::TrimFloat(1.5, 4), FString(TEXT("1.5")));
	TestEqual(TEXT("-2.25"), FCallumProtocol::TrimFloat(-2.25, 4), FString(TEXT("-2.25")));
	TestEqual(TEXT("zero without sign or point"), FCallumProtocol::TrimFloat(0.0, 4), FString(TEXT("0")));
	TestEqual(TEXT("rounds to 3 decimals"), FCallumProtocol::TrimFloat(1.23456, 3), FString(TEXT("1.235")));
	return true;
}

/**
 * The frame cap is sized for the codec a room falls back to, not the one it prefers:
 * an Opus packet never exceeds 1275 bytes, while 60 ms of 48 kHz PCM is 5760. A cap
 * sized for Opus silently drops (or, if it clamps, corrupts) every frame of a room
 * that pinned pcm16 — the defect that made a fallback room inaudible in every SDK.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumPcmFrameCapTest, "Callum.Protocol.PCM Frames Survive The Cap And Over-Cap Is Refused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumPcmFrameCapTest::RunTest(const FString& Parameters)
{
	for (int32 FrameMs : { 20, 40, 60 })
	{
		const int32 SampleBytes = 48 * FrameMs * 2; // 48 kHz mono int16
		TArray<uint8> Pcm;
		Pcm.SetNumZeroed(SampleBytes);

		const TArray<uint8> Packet = FCallumProtocol::EncodeAudio(
			TEXT("room-42"), TEXT("peer-A"), 7, Pcm.GetData(), Pcm.Num());
		TestTrue(TEXT("pcm frame encodes"), Packet.Num() > 0);

		FCallumPacket Decoded;
		TestTrue(TEXT("pcm frame decodes"), FCallumProtocol::TryDecode(Packet, Decoded));
		TestEqual(TEXT("every sample survives plus the sequence header"),
			Decoded.Payload.Num(), SampleBytes + FCallumProtocol::SeqHeaderBytes);
	}

	// Past the cap the answer is an empty frame, never a shortened one: half a PCM
	// frame is not a quieter frame, it is noise at the peer and a desynchronised
	// decoder stream for the rest of the call.
	const int32 OverCap = FCallumProtocol::MaxPayloadBytes + 1;
	TArray<uint8> TooBig;
	TooBig.SetNumZeroed(OverCap);
	TestEqual(TEXT("an over-cap payload is refused, not truncated"),
		FCallumProtocol::EncodeAudio(TEXT("room-42"), TEXT("peer-A"), 8, TooBig.GetData(), TooBig.Num()).Num(), 0);
	TestEqual(TEXT("a spatial payload past the cap is refused too"),
		FCallumProtocol::Encode(FCallumProtocol::TypeSpatial, TEXT("room-42"), TEXT("peer-A"), TooBig).Num(), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
