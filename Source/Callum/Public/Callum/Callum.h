// Copyright Cloudfort. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"

/** All plugin logging goes through this category so apps can filter it. */
DECLARE_LOG_CATEGORY_EXTERN(LogCallum, Log, All);

class FCallumModule : public IModuleInterface
{
public:
	/** IModuleInterface implementation */
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;
};
