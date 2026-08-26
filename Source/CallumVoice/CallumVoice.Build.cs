// Copyright Cloudfort. All Rights Reserved.

using UnrealBuildTool;

public class CallumVoice : ModuleRules
{
	public CallumVoice(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				"WebSockets",
				"Json",
				"JsonUtilities",
				"AudioMixer"
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Projects"
			}
		);

		// Platform-specific audio dependencies
		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			// Windows uses built-in audio APIs
		}
		else if (Target.Platform == UnrealTargetPlatform.Android)
		{
			// Android audio handled via JNI
		}
		else if (Target.Platform == UnrealTargetPlatform.IOS)
		{
			// iOS audio handled via CoreAudio
		}
	}
}
