// Copyright Cloudfort. All Rights Reserved.

#include "CallumVoice.h"
#include "Modules/ModuleManager.h"

#define LOCTEXT_NAMESPACE "FCallumVoiceModule"

class FCallumVoiceModule : public IModuleInterface
{
public:
	/** IModuleInterface implementation */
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
