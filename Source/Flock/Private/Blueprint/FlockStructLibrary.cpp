// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Blueprint/FlockStructLibrary.h"

#include "Codegen/FlockStructBinder.h"
#include "FlockLocalPlayer.h"
#include "FlockSubsystem.h"
#include "Providers/FlockCommandProvider.h"
#include "Providers/FlockPlayerProvider.h"
#include "UObject/UnrealType.h"

// The non-thunk bodies are never entered: a CustomThunk function is dispatched through its exec* below.
// They exist so the declarations link.

bool UFlockStructLibrary::DataToStruct(const FFlockStructuredData& Data, int32& OutStruct)
{
	checkNoEntry();
	return false;
}

FFlockCommandData UFlockStructLibrary::StructToCommandData(const int32& Struct)
{
	checkNoEntry();
	return FFlockCommandData();
}

FFlockCommandData UFlockStructLibrary::StructToSaveData(const UObject* WorldContextObject, const FString& PlayerDataId, const int32& Struct, UFlockLocalPlayer* LocalPlayer)
{
	checkNoEntry();
	return FFlockCommandData();
}

FFlockCommandData UFlockStructLibrary::MakeSaveData(const UObject* WorldContextObject, const FString& PlayerDataId, const UScriptStruct* StructType, const void* Struct,
	const UFlockLocalPlayer* LocalPlayer)
{
	const UFlockSubsystem* Sdk = LocalPlayer ? nullptr : UFlockSubsystem::Get(WorldContextObject);
	const FFlockPlayerProvider* Players = LocalPlayer ? LocalPlayer->GetPlayerProvider() : (Sdk ? Sdk->GetPlayerProvider() : nullptr);
	// A row read while the player's own writes to it still wait does not hold them yet, and the struct may.
	if (FFlockCommandProvider* Commands = LocalPlayer ? LocalPlayer->GetCommandProvider() : (Sdk ? Sdk->GetCommandProvider() : nullptr))
	{
		Commands->OverlayQueuedWrites(PlayerDataId);
	}
	FFlockStructuredData Stored;
	return Players && Players->TryGetLastReadData(PlayerDataId, Stored) ? FFlockStructBinder::ToSaveData(StructType, Struct, Stored)
		: FFlockStructBinder::ToCommandData(StructType, Struct);
}

DEFINE_FUNCTION(UFlockStructLibrary::execDataToStruct)
{
	P_GET_STRUCT_REF(FFlockStructuredData, Data);

	// Step the wildcard pin manually to recover both the connected struct's type and the address of the
	// instance behind it; a declared parameter type could only ever be the placeholder int32.
	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.StepCompiledIn<FStructProperty>(nullptr);
	void* StructMemory = Stack.MostRecentPropertyAddress;
	const FStructProperty* StructProperty = CastField<FStructProperty>(Stack.MostRecentProperty);

	P_FINISH;

	bool bBound = false;
	P_NATIVE_BEGIN;
	if (StructProperty != nullptr && StructProperty->Struct != nullptr && StructMemory != nullptr)
	{
		// In a loop the graph hands over the same struct each time: a field this row lacks must not keep the last row's value.
		StructProperty->Struct->DestroyStruct(StructMemory);
		StructProperty->Struct->InitializeStruct(StructMemory);
		bBound = FFlockStructBinder::FillStruct(StructProperty->Struct, StructMemory, Data) > 0;
	}
	P_NATIVE_END;

	*static_cast<bool*>(RESULT_PARAM) = bBound;
}

DEFINE_FUNCTION(UFlockStructLibrary::execStructToCommandData)
{
	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.StepCompiledIn<FStructProperty>(nullptr);
	const void* StructMemory = Stack.MostRecentPropertyAddress;
	const FStructProperty* StructProperty = CastField<FStructProperty>(Stack.MostRecentProperty);

	P_FINISH;

	FFlockCommandData Result;
	P_NATIVE_BEGIN;
	if (StructProperty != nullptr && StructProperty->Struct != nullptr && StructMemory != nullptr)
	{
		Result = FFlockStructBinder::ToCommandData(StructProperty->Struct, StructMemory);
	}
	P_NATIVE_END;

	*static_cast<FFlockCommandData*>(RESULT_PARAM) = Result;
}

DEFINE_FUNCTION(UFlockStructLibrary::execStructToSaveData)
{
	P_GET_OBJECT(UObject, WorldContextObject);
	P_GET_PROPERTY(FStrProperty, PlayerDataId);

	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.StepCompiledIn<FStructProperty>(nullptr);
	const void* StructMemory = Stack.MostRecentPropertyAddress;
	const FStructProperty* StructProperty = CastField<FStructProperty>(Stack.MostRecentProperty);

	P_GET_OBJECT(UFlockLocalPlayer, LocalPlayer);
	P_FINISH;

	FFlockCommandData Result;
	P_NATIVE_BEGIN;
	if (StructProperty != nullptr && StructProperty->Struct != nullptr && StructMemory != nullptr)
	{
		Result = MakeSaveData(WorldContextObject, PlayerDataId, StructProperty->Struct, StructMemory, LocalPlayer);
	}
	P_NATIVE_END;

	*static_cast<FFlockCommandData*>(RESULT_PARAM) = Result;
}
