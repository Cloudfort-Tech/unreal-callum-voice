// Copyright Cloudfort. All Rights Reserved.

#include "CallumVoice.h"
#include "VoiceClient.h"
#include "AudioEngine.h"

#define LOCTEXT_NAMESPACE "FCallumVoiceModule"

class FCallumVoiceModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		UE_LOG(LogTemp, Log, TEXT("CallumVoice module startup"));
	}

	virtual void ShutdownModule() override
	{
		UE_LOG(LogTemp, Log, TEXT("CallumVoice module shutdown"));
	}
};

#undef LOCTEXT_NAMESPACE
	
IMPLEMENT_MODULE(FCallumVoiceModule, CallumVoice)
