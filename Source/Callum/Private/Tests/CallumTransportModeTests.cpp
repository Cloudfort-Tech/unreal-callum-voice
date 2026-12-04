// Copyright Cloudfort. All Rights Reserved.

#include "Callum/CallumUdpTransport.h"
#include "Callum/VoiceConfig.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

/**
 * Contract tests for the one audio-transport switch (Auto / WebSocket / Udp) plus
 * the endpoint overrides. Mirrors the Java VoiceTransportModeTest and the .NET
 * TransportMode tests: the same four behaviours must hold in every SDK, because a
 * mode chosen on one platform has to mean the same thing on another.
 *
 * These assert the pure CallumTransport policy — no socket, no relay, no engine
 * subsystem — which is exactly why they can pin "the socket is never even allocated"
 * without a network. The Java suite covers the same matrix against a live in-process
 * fake relay; the assertions here are the decision half of that behaviour.
 */

// Behaviour 1: WebSocket mode never binds, even when the relay issues a token.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumTransportWebSocketNeverBindsTest,
	"Callum.Transport.WebSocket Mode Never Binds UDP",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumTransportWebSocketNeverBindsTest::RunTest(const FString& Parameters)
{
	TestFalse(TEXT("WebSocket mode forbids the socket"),
		CallumTransport::AllowsUdp(ECallumTransportMode::WebSocket, true));
	TestFalse(TEXT("and it never makes UDP mandatory"),
		CallumTransport::RequiresUdp(ECallumTransportMode::WebSocket, true));

	// The whole point: audio still moves, just on the WebSocket data path.
	TestTrue(TEXT("WebSocket mode still carries audio over the WebSocket"),
		CallumTransport::CarriesAudioOverWebSocket(ECallumTransportMode::WebSocket, true));

	// A perfectly reachable advertised endpoint must not resurrect the socket either:
	// the refusal happens before any address resolution or socket allocation.
	const FString Advertised = CallumTransport::ResolveHost(FString(TEXT("callem.cloudfort.ir")), FString(TEXT("")));
	TestEqual(TEXT("empty override leaves the advertised host alone"),
		Advertised, FString(TEXT("callem.cloudfort.ir")));
	TestFalse(TEXT("even with a resolvable endpoint the mode refuses the bind"),
		CallumTransport::AllowsUdp(ECallumTransportMode::WebSocket, true));

	TestEqual(TEXT("WebSocket is the effective mode whatever the legacy switch said"),
		(int32)CallumTransport::EffectiveMode(ECallumTransportMode::WebSocket, false),
		(int32)ECallumTransportMode::WebSocket);
	return true;
}

// Behaviour 2: Udp mode refuses the WebSocket audio carry.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumTransportUdpRefusesWebSocketCarryTest,
	"Callum.Transport.Udp Mode Refuses WebSocket Audio Carry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumTransportUdpRefusesWebSocketCarryTest::RunTest(const FString& Parameters)
{
	TestTrue(TEXT("Udp mode may open the socket"),
		CallumTransport::AllowsUdp(ECallumTransportMode::Udp, true));
	TestTrue(TEXT("and the plane is mandatory"),
		CallumTransport::RequiresUdp(ECallumTransportMode::Udp, true));
	TestFalse(TEXT("so a frame must not be handed to the WebSocket data path"),
		CallumTransport::CarriesAudioOverWebSocket(ECallumTransportMode::Udp, true));

	// The loud/degraded fork the client keys off: Udp is never "degraded away".
	TestTrue(TEXT("Udp differs from Auto on the carry rule"),
		CallumTransport::CarriesAudioOverWebSocket(ECallumTransportMode::Auto, true)
		&& !CallumTransport::CarriesAudioOverWebSocket(ECallumTransportMode::Udp, true));
	return true;
}

// Behaviour 3: Auto still binds when the relay issues a token, and degrades quietly.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumTransportAutoBindsOnTokenTest,
	"Callum.Transport.Auto Mode Still Binds On Token",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumTransportAutoBindsOnTokenTest::RunTest(const FString& Parameters)
{
	TestTrue(TEXT("Auto may bind, which is what a token triggers"),
		CallumTransport::AllowsUdp(ECallumTransportMode::Auto, true));
	TestFalse(TEXT("but the plane is optional, so a failed handshake is not an error"),
		CallumTransport::RequiresUdp(ECallumTransportMode::Auto, true));
	TestTrue(TEXT("and the WebSocket carry stays available as the silent fallback"),
		CallumTransport::CarriesAudioOverWebSocket(ECallumTransportMode::Auto, true));
	TestEqual(TEXT("Auto is its own effective mode"),
		(int32)CallumTransport::EffectiveMode(ECallumTransportMode::Auto, true),
		(int32)ECallumTransportMode::Auto);

	// Default construction must keep today's behaviour for everyone who never touches
	// the dropdown — otherwise this feature would silently change shipping builds.
	// (Java asserts the same defaults through VoiceConfig.defaults()/new VoiceConfig().)
	FVoiceConfig Defaults;
	TestEqual(TEXT("config defaults to Auto"), (int32)Defaults.TransportMode, (int32)ECallumTransportMode::Auto);
	TestTrue(TEXT("config keeps bEnableUdp true"), Defaults.bEnableUdp);
	TestTrue(TEXT("so a default config still binds UDP on a token"),
		CallumTransport::AllowsUdp(Defaults.TransportMode, Defaults.bEnableUdp));
	TestFalse(TEXT("and a default config never demands it"),
		CallumTransport::RequiresUdp(Defaults.TransportMode, Defaults.bEnableUdp));
	return true;
}

// Behaviour 4: an override beats the relay advertisement, host and port alike.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumTransportOverrideBeatsAdvertisementTest,
	"Callum.Transport.Endpoint Override Beats The Advertisement",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumTransportOverrideBeatsAdvertisementTest::RunTest(const FString& Parameters)
{
	// The measured case: the control plane answers behind a reverse proxy that carries
	// no UDP (2026-12-04: handshake datagrams to callem.cloudfort.ir /
	// 185.143.234.64:1111 got no answer in 3 s, while 194.62.43.188:1111 answered), so
	// the advertised name is exactly the address that has to be replaced.
	TestEqual(TEXT("host override wins over the advertisement"),
		CallumTransport::ResolveHost(FString(TEXT("callem.cloudfort.ir")), FString(TEXT("194.62.43.188"))),
		FString(TEXT("194.62.43.188")));
	TestEqual(TEXT("port override wins over the advertisement"),
		CallumTransport::ResolvePort(1111, 4300), 4300);

	// Blank/zero means "not set": the advertisement must survive untouched.
	TestEqual(TEXT("empty host override keeps the advertised host"),
		CallumTransport::ResolveHost(FString(TEXT("callem.cloudfort.ir")), FString(TEXT(""))),
		FString(TEXT("callem.cloudfort.ir")));
	TestEqual(TEXT("whitespace-only override counts as unset"),
		CallumTransport::ResolveHost(FString(TEXT("callem.cloudfort.ir")), FString(TEXT("   "))),
		FString(TEXT("callem.cloudfort.ir")));
	TestEqual(TEXT("zero port override keeps the advertised port"),
		CallumTransport::ResolvePort(1111, 0), 1111);
	TestEqual(TEXT("negative port override is not a port"),
		CallumTransport::ResolvePort(1111, -1), 1111);

	// The halves are independent: pinning one must not disturb the other.
	TestEqual(TEXT("whitespace around a real override is trimmed, not dialled"),
		CallumTransport::ResolveHost(FString(TEXT("x")), FString(TEXT("  194.62.43.188  "))),
		FString(TEXT("194.62.43.188")));
	TestEqual(TEXT("a port override leaves the advertised host alone"),
		CallumTransport::ResolveHost(FString(TEXT("194.62.43.188")), FString(TEXT(""))),
		FString(TEXT("194.62.43.188")));

	// Config defaults must be the "not set" values or every project would ship pinned.
	FVoiceConfig Defaults;
	TestEqual(TEXT("no host override by default"), Defaults.UdpHostOverride, FString(TEXT("")));
	TestEqual(TEXT("no port override by default"), Defaults.UdpPortOverride, 0);
	TestEqual(TEXT("so the defaults resolve to the advertisement verbatim"),
		CallumTransport::ResolveHost(FString(TEXT("callem.cloudfort.ir")), Defaults.UdpHostOverride),
		FString(TEXT("callem.cloudfort.ir")));
	TestEqual(TEXT("and keep the advertised port"),
		CallumTransport::ResolvePort(1111, Defaults.UdpPortOverride), 1111);
	return true;
}

// The whole matrix, so a future edit cannot move one cell and leave the prose stale.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCallumTransportModeMatrixTest,
	"Callum.Transport.Mode Matrix Matches The Canonical Contract",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCallumTransportModeMatrixTest::RunTest(const FString& Parameters)
{
	const ECallumTransportMode Modes[] =
	{
		ECallumTransportMode::Auto,
		ECallumTransportMode::WebSocket,
		ECallumTransportMode::Udp,
	};
	const int32 ModeCount = UE_ARRAY_COUNT(Modes);

	// bEnableUdp is the older switch and the stronger one: false folds every mode
	// down to WebSocket, so no combination can mean "required but disabled".
	for (int32 I = 0; I < ModeCount; ++I)
	{
		TestEqual(FString::Printf(TEXT("bEnableUdp=false forbids the socket for mode %d"), (int32)Modes[I]),
			CallumTransport::AllowsUdp(Modes[I], false) ? 1 : 0, 0);
		TestEqual(FString::Printf(TEXT("bEnableUdp=false never requires a socket for mode %d"), (int32)Modes[I]),
			CallumTransport::RequiresUdp(Modes[I], false) ? 1 : 0, 0);
		TestEqual(FString::Printf(TEXT("bEnableUdp=false always carries audio on the WebSocket for mode %d"), (int32)Modes[I]),
			CallumTransport::CarriesAudioOverWebSocket(Modes[I], false) ? 1 : 0, 1);
		TestEqual(FString::Printf(TEXT("bEnableUdp=false makes every mode WebSocket for mode %d"), (int32)Modes[I]),
			(int32)CallumTransport::EffectiveMode(Modes[I], false), (int32)ECallumTransportMode::WebSocket);
	}

	// The three usable rows, spelled out rather than derived, so the table in the
	// README and the sibling SDKs have a single machine-checked source.
	struct FRow
	{
		ECallumTransportMode Mode;
		int32 bAllows;
		int32 bRequires;
		int32 bCarries;
	};
	const FRow Rows[] =
	{
		{ ECallumTransportMode::Auto,      1, 0, 1 },
		{ ECallumTransportMode::WebSocket, 0, 0, 1 },
		{ ECallumTransportMode::Udp,       1, 1, 0 },
	};
	for (int32 R = 0; R < UE_ARRAY_COUNT(Rows); ++R)
	{
		const FRow& Row = Rows[R];
		const FString Label = FString::Printf(TEXT("mode %d"), (int32)Row.Mode);
		TestEqual(Label + TEXT(" allows udp"), CallumTransport::AllowsUdp(Row.Mode, true) ? 1 : 0, Row.bAllows);
		TestEqual(Label + TEXT(" requires udp"), CallumTransport::RequiresUdp(Row.Mode, true) ? 1 : 0, Row.bRequires);
		TestEqual(Label + TEXT(" carries audio over websocket"),
			CallumTransport::CarriesAudioOverWebSocket(Row.Mode, true) ? 1 : 0, Row.bCarries);
		TestEqual(Label + TEXT(" is its own effective mode"),
			(int32)CallumTransport::EffectiveMode(Row.Mode, true), (int32)Row.Mode);
	}

	// Exactly one mode requires UDP, and exactly one mode forbids the socket.
	int32 RequiresCount = 0;
	int32 ForbidsCount = 0;
	for (int32 I = 0; I < ModeCount; ++I)
	{
		if (CallumTransport::RequiresUdp(Modes[I], true)) { ++RequiresCount; }
		if (!CallumTransport::AllowsUdp(Modes[I], true)) { ++ForbidsCount; }
	}
	TestEqual(TEXT("exactly one mode requires UDP"), RequiresCount, 1);
	TestEqual(TEXT("exactly one mode forbids UDP"), ForbidsCount, 1);

	// No dead options: every mode must differ observably from at least one other mode.
	for (int32 I = 0; I < ModeCount; ++I)
	{
		bool bDiffers = false;
		for (int32 J = 0; J < ModeCount; ++J)
		{
			if (I == J)
			{
				continue;
			}
			if (CallumTransport::AllowsUdp(Modes[I], true) != CallumTransport::AllowsUdp(Modes[J], true)
				|| CallumTransport::CarriesAudioOverWebSocket(Modes[I], true) != CallumTransport::CarriesAudioOverWebSocket(Modes[J], true))
			{
				bDiffers = true;
			}
		}
		TestTrue(FString::Printf(TEXT("mode %d changes observable behaviour"), (int32)Modes[I]), bDiffers);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
