// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Models/FlockCommandModels.h"
#include "Models/FlockStructuredData.h"
#include "FlockStructLibrary.generated.h"

class UFlockLocalPlayer;

/**
 * The wildcard bridge between a provider's flattened data and a generated Blueprint struct.
 *
 * Codegen emits a struct asset per player template and game config, so a graph can Break it into typed
 * pins instead of reading values by string path. The SDK cannot name those types at compile time, so
 * these two nodes take the struct as a wildcard: drop one on a graph, connect any struct, and its pin
 * adopts that type — the same mechanism Get Data Table Row uses.
 *
 * These are the plumbing, not the intended call site. The generated Blueprint function library wraps them
 * per entity, so a graph sees `Get Player Progress` / `Update Player Progress` rather than these. They
 * stay public because they also work by hand against a struct you authored yourself.
 *
 * Round trip: **Flock Data To Struct** → *Set members in struct* → **Flock Struct To Save Data** →
 * Flock Update Player Data. Member names go out to the server as spelled, unless the struct registered wire
 * names (a generated C++ struct does), so a struct you author yourself names its members as its template does.
 */
UCLASS()
class FLOCK_API UFlockStructLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Fills any struct from a row's or config's data. Members bind to fields by name, tolerating the
	 * snake_case/PascalCase split between what the dashboard declares and what a read hands back. False
	 * when nothing bound — a wrong struct type, or data that has no field the struct knows.
	 */
	UFUNCTION(BlueprintCallable, CustomThunk, Category = "Flock|Data",
		meta = (CustomStructureParam = "OutStruct", DisplayName = "Flock Data To Struct"))
	static bool DataToStruct(const FFlockStructuredData& Data, int32& OutStruct);
	DECLARE_FUNCTION(execDataToStruct);

	/**
	 * Reads any struct back into a command body for Flock Update Player Data. Each member is written under
	 * its own name, which is why a generated struct is named after the template's declared fields.
	 */
	UFUNCTION(BlueprintPure, CustomThunk, Category = "Flock|Commands",
		meta = (CustomStructureParam = "Struct", DisplayName = "Flock Struct To Command Data"))
	static FFlockCommandData StructToCommandData(const int32& Struct);
	DECLARE_FUNCTION(execStructToCommandData);

	/**
	 * Flock Struct To Command Data for saving back a row the struct was read from, as the generated Save does: where the row holds a
	 * value the struct could not take (text where its member is a number) and the graph left the member as it was read, what the row
	 * holds is sent rather than the 0, false or empty read in its place. PlayerDataId is that row, read since this player signed in;
	 * for any other row this is Flock Struct To Command Data.
	 */
	UFUNCTION(BlueprintPure, CustomThunk, Category = "Flock|Commands",
		meta = (WorldContext = "WorldContextObject", CustomStructureParam = "Struct", AdvancedDisplay = "LocalPlayer", DisplayName = "Flock Struct To Save Data"))
	static FFlockCommandData StructToSaveData(const UObject* WorldContextObject, const FString& PlayerDataId, const int32& Struct, UFlockLocalPlayer* LocalPlayer = nullptr);
	DECLARE_FUNCTION(execStructToSaveData);

	/** StructToSaveData for C++, where the struct's type is known. */
	static FFlockCommandData MakeSaveData(const UObject* WorldContextObject, const FString& PlayerDataId, const UScriptStruct* StructType, const void* Struct,
		const UFlockLocalPlayer* LocalPlayer = nullptr);
};
