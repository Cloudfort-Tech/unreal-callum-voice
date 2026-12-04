// Copyright Cloudfort. All Rights Reserved.

#include "Callum/Callum.h"
#include "Callum/CallumOpusCodec.h"

DEFINE_LOG_CATEGORY(LogCallum);

#define LOCTEXT_NAMESPACE "FCallumModule"

void FCallumModule::StartupModule()
{
	UE_LOG(LogCallum, Log, TEXT("Callum module startup (protocol v2, codec %s)"),
		*FCallumOpus::LibraryName());
}

void FCallumModule::ShutdownModule()
{
	UE_LOG(LogCallum, Log, TEXT("Callum module shutdown"));
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FCallumModule, Callum)
