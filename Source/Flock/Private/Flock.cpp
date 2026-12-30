// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Flock.h"
#include "Http/FlockAnswersForTheGame.h"
#include "Multiplayer/Relay/FlockRelayConnection.h"

#define LOCTEXT_NAMESPACE "FFlockModule"

DEFINE_LOG_CATEGORY(LogFlock);

void FFlockModule::StartupModule()
{
	AnswersForTheGame = MakeShared<FFlockAnswersForTheGame>();
}

void FFlockModule::ShutdownModule()
{
	// No relay thread may outlive the module's code: each gives its address back, if its owner had not, and is waited for.
	FFlockRelayConnection::StopEveryRelayThread();
}

TSharedRef<FFlockAnswersForTheGame> FlockAnswersForTheGame()
{
	return FModuleManager::GetModuleChecked<FFlockModule>(TEXT("Flock")).AnswersForTheGame.ToSharedRef();
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FFlockModule, Flock)
