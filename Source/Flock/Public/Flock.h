// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"

DECLARE_LOG_CATEGORY_EXTERN(LogFlock, Log, All);

class FFlockAnswersForTheGame;

class FFlockModule : public IModuleInterface
{
public:
	/** IModuleInterface implementation */
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

private:
	friend TSharedRef<FFlockAnswersForTheGame> FlockAnswersForTheGame();

	/** Answers heard on the engine's HTTP thread, waiting for the game thread. */
	TSharedPtr<FFlockAnswersForTheGame> AnswersForTheGame;
};
