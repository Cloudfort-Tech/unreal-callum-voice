// Copyright Cloudfort. All Rights Reserved.

using System;
using System.IO;
using UnrealBuildTool;

public class Callum : ModuleRules
{
	public Callum(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ResolvePchUsage();

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				"WebSockets",     // v2 control channel (and legacy carrier)
				"Json",
				"JsonUtilities",
				"AudioMixer",     // FAudioCapturer capture + FAudioStream playback
				"Sockets",        // UDP data plane (FSocket / FUdpSocketBuilder)
				"Networking",     // ISocketSubsystem / FInternetAddr plumbing
				"SignalProcessing" // FAudioFormat and mixer buffer types
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Projects"
			}
		);

		// HTTP is intentionally NOT linked: protocol v2 needs no REST calls — the
		// relay hands out udp_token over the WebSocket. Keeping the dependency
		// list honest trims binary size; add "HTTP" here if a token-API feature
		// ever needs it.

		SetupLibopus(Target);
	}

	/// <summary>
	/// PCHUsageMode member names have shuffled between engine versions
	/// (UseSharedPCHs / UseExplicitOrSharedPCHs). Resolve by name at runtime so
	/// this Build.cs loads on both 5.4 and 5.5+ without a version if-ladder; fall
	/// back to the first enum value (NoPCHs) if neither name exists.
	/// </summary>
	private static PCHUsageMode ResolvePchUsage()
	{
		foreach (string name in new[] { "UseExplicitOrSharedPCHs", "UseSharedPCHs" })
		{
			PCHUsageMode parsed;
			if (Enum.TryParse(name, out parsed))
			{
				return parsed;
			}
		}
		return (PCHUsageMode)0;
	}

	/// <summary>
	/// Optional vendored libopus (see README: ThirdParty/libopus layout).
	/// When present, CALLUM_WITH_LIBOPUS=1 and the codec wrapper links the
	/// static/import library; when absent the plugin compiles and runs as
	/// PCM16-in-v2 with an explicit degraded event — never a dead config flag.
	/// </summary>
	private void SetupLibopus(ReadOnlyTargetRules Target)
	{
		string thirdPartyRoot = Path.Combine(ModuleDirectory, "ThirdParty", "libopus");
		string includeDir = Path.Combine(thirdPartyRoot, "include");

		if (!Directory.Exists(includeDir))
		{
			PublicDefinitions.Add("CALLUM_WITH_LIBOPUS=0");
			return;
		}

		PrivateIncludePaths.Add(includeDir);
		PublicDefinitions.Add("CALLUM_WITH_LIBOPUS=1");

		string libDir = null;
		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			string cfg = Target.Configuration == UnrealTargetConfiguration.Debug ? "Debug" : "Release";
			libDir = Path.Combine(thirdPartyRoot, "lib", "Win64", cfg);
			// AddDynamicLibrary wants a module-relative path for the import library.
			string importLibRel = Path.Combine("ThirdParty", "libopus", "lib", "Win64", cfg, "opus.lib");
			string importLib = Path.Combine(ModuleDirectory, importLibRel);
			string runtimeDll = Path.Combine(libDir, "opus.dll");
			if (File.Exists(importLib))
			{
				AddDynamicLibrary("opus", importLibRel, false, false);
				if (File.Exists(runtimeDll))
				{
					// Stage the DLL next to the binary so the package runs.
					PublicRuntimeDependencies.Add(runtimeDll);
				}
			}
			else
			{
				// Static link fallback: libopus built as /MT by the drop-in.
				string staticLib = Path.Combine(libDir, "opus_static.lib");
				if (File.Exists(staticLib))
				{
					PublicAdditionalLibraries.Add(staticLib);
				}
			}
		}
		else if (Target.Platform == UnrealTargetPlatform.Linux)
		{
			libDir = Path.Combine(thirdPartyRoot, "lib", "Linux");
			string so = Path.Combine(libDir, "libopus.so");
			string a = Path.Combine(libDir, "libopus.a");
			if (File.Exists(so))
			{
				PublicAdditionalLibraries.Add(so);
				PublicRuntimeDependencies.Add(so);
			}
			else if (File.Exists(a))
			{
				PublicAdditionalLibraries.Add(a);
			}
		}
		else if (Target.Platform == UnrealTargetPlatform.Mac)
		{
			libDir = Path.Combine(thirdPartyRoot, "lib", "Mac");
			string dylib = Path.Combine(libDir, "libopus.dylib");
			string a = Path.Combine(libDir, "libopus.a");
			if (File.Exists(dylib))
			{
				PublicAdditionalLibraries.Add(dylib);
				PublicRuntimeDependencies.Add(dylib);
			}
			else if (File.Exists(a))
			{
				PublicAdditionalLibraries.Add(a);
			}
		}
		// Android/iOS: mobile has no FAudioCapturer path in this plugin yet, so no
		// opus binaries are wired there; see README status table.
	}
}
