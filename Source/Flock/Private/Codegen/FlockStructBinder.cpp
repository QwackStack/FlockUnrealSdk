// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Codegen/FlockStructBinder.h"

#include "Flock.h"
#include "Http/FlockJsonUtils.h"
#include "JsonGlobals.h"
#include "JsonObjectConverter.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Models/FlockJsonData.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

namespace
{
	TSharedPtr<FJsonObject> ParseObject(const FString& Json)
	{
		if (Json.IsEmpty())
		{
			return nullptr;
		}
		TSharedPtr<FJsonObject> Parsed;
		const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Json);
		return (FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid()) ? Parsed : nullptr;
	}

	/** Registered wire names, keyed by struct. See the header for why this is data and not metadata. */
	TMap<const UScriptStruct*, FFlockStructBinder::FWireNameMap>& WireNameRegistry()
	{
		static TMap<const UScriptStruct*, FFlockStructBinder::FWireNameMap> Registry;
		return Registry;
	}

	/** The struct behind a property, when it is one — a plain struct, or a container's element. */
	const UScriptStruct* StructOf(const FProperty* Property)
	{
		const FStructProperty* AsStruct = CastField<FStructProperty>(Property);
		return AsStruct ? AsStruct->Struct : nullptr;
	}

	/** A field under its own name, or under one that reads the same in Pascal case. */
	TSharedPtr<FJsonValue> FindField(const TSharedRef<FJsonObject>& Object, const FString& Name)
	{
		if (Object->HasField(Name))
		{
			return Object->TryGetField(Name);
		}
		for (const FString& Key : FFlockJsonUtils::GetFieldNames(Object))
		{
			if (FFlockJsonUtils::SnakeToPascal(Key).Equals(FFlockJsonUtils::SnakeToPascal(Name), ESearchCase::IgnoreCase))
			{
				return Object->TryGetField(Key);
			}
		}
		return nullptr;
	}

	/** Named's field Name, Named being what the server calls the same object. */
	TSharedPtr<FJsonValue> NamedField(const TSharedPtr<FJsonValue>& Named, const FString& Name)
	{
		const TSharedPtr<FJsonObject> Object = FFlockJsonUtils::AsObjectOrNull(Named);
		return Object.IsValid() ? FindField(Object.ToSharedRef(), Name) : nullptr;
	}

	int32 FillFromObject(const UStruct* Struct, void* StructMemory, const TSharedRef<FJsonObject>& Source, const TSharedPtr<FJsonValue>& Named);

	/**
	 * Fills one struct from one value; false when the value is not one it takes. A JSON handle, which codegen gives a field whose shape
	 * the template does not say, takes any value as it is and under the server's own names, since it goes back as text.
	 */
	bool FillOne(const UScriptStruct* Struct, void* StructMemory, const TSharedPtr<FJsonValue>& Value, const TSharedPtr<FJsonValue>& Named)
	{
		if (Struct == FFlockJsonData::StaticStruct())
		{
			FFlockJsonData Handle;
			const TSharedPtr<FJsonValue>& Kept = Named.IsValid() ? Named : Value;
			Handle.Json = Kept.IsValid() && Kept->Type != EJson::Null ? FFlockCommandValue::FromJsonValue(Kept).ToJsonString() : FString();
			*static_cast<FFlockJsonData*>(StructMemory) = Handle;
			return true;
		}
		const TSharedPtr<FJsonObject> Object = FFlockJsonUtils::AsObjectOrNull(Value);
		if (!Object.IsValid())
		{
			return false;
		}
		FillFromObject(Struct, StructMemory, Object.ToSharedRef(), Named);
		return true;
	}

	/** One struct as the server takes it. A JSON handle goes back as the text it holds. */
	FString OneToJson(const UScriptStruct* Struct, const void* StructMemory)
	{
		if (Struct == FFlockJsonData::StaticStruct())
		{
			const FString& Json = static_cast<const FFlockJsonData*>(StructMemory)->Json;
			if (!Json.IsEmpty() && !FFlockJsonUtils::IsJson(Json))
			{
				UE_LOG(LogFlock, Warning, TEXT("[Flock SDK] An FFlockJsonData in the saved struct holds text that is not JSON, so {} is sent in its place. ")
					TEXT("Set its Json to valid JSON before saving."));
				return TEXT("{}");
			}
			return Json.IsEmpty() ? FString(TEXT("{}")) : Json;
		}
		return FFlockStructBinder::ToCommandData(Struct, StructMemory).ToJsonString();
	}
}

void FFlockStructBinder::RegisterWireNames(const UScriptStruct* Struct, FWireNameMap Names)
{
	if (Struct)
	{
		WireNameRegistry().Add(Struct, MoveTemp(Names));
	}
}

void FFlockStructBinder::UnregisterWireNames(const UScriptStruct* Struct)
{
	WireNameRegistry().Remove(Struct);
}

const FFlockStructBinder::FWireNameMap* FFlockStructBinder::FindWireNames(const UScriptStruct* Struct)
{
	return Struct ? WireNameRegistry().Find(Struct) : nullptr;
}

void FFlockStructBinder::ResetWireNames()
{
	WireNameRegistry().Empty();
}

int32 FFlockStructBinder::FillStruct(const UStruct* Struct, void* StructMemory, const FFlockStructuredData& Data)
{
	const TSharedPtr<FJsonObject> Source = ParseObject(Data.ToJsonString());
	if (!Source.IsValid())
	{
		return 0;
	}
	return FillFromObject(Struct, StructMemory, Source.ToSharedRef(), MakeShared<FJsonValueObject>(Data.WithTheServersNames()));
}

int32 FFlockStructBinder::FillStructFromObject(const UStruct* Struct, void* StructMemory, const TSharedRef<FJsonObject>& Source)
{
	return FillFromObject(Struct, StructMemory, Source, MakeShared<FJsonValueObject>(Source));
}

namespace
{
int32 FillFromObject(const UStruct* Struct, void* StructMemory, const TSharedRef<FJsonObject>& Source, const TSharedPtr<FJsonValue>& Named)
{
	if (!Struct || !StructMemory)
	{
		return 0;
	}

	// Index the source under each key's own spelling and its Pascal form, then look each member up under
	// every name it could answer to. Matching from one side only silently binds nothing whenever the wire
	// and the member disagree — and Pascal-casing a name that is already Pascal is a no-op, so the failure
	// looks exactly like a working lookup.
	TMap<FString, TSharedPtr<FJsonValue>> ByName;
	ByName.Reserve(Source->Values.Num() * 2);
	for (const auto& Pair : Source->Values)
	{
		ByName.Add(FString(*Pair.Key), Pair.Value);
		const FString Pascal = FFlockJsonUtils::SnakeToPascal(FString(*Pair.Key));
		if (!ByName.Contains(Pascal))
		{
			ByName.Add(Pascal, Pair.Value);
		}
	}

	const FFlockStructBinder::FWireNameMap* WireNames = FFlockStructBinder::FindWireNames(Cast<UScriptStruct>(Struct));

	int32 Filled = 0;
	for (TFieldIterator<FProperty> It(Struct); It; ++It)
	{
		FProperty* Property = *It;
		const FString MemberName = FFlockStructBinder::GetMemberName(Struct, Property);

		// A generated C++ member is `GameCurrencies` where the wire says `game_currencies`, so the
		// registered name is tried first — it is the authoritative one — then the member's own spellings.
		const FString* Wire = WireNames ? WireNames->Find(MemberName) : nullptr;
		const TSharedPtr<FJsonValue>* Value = Wire ? ByName.Find(*Wire) : nullptr;
		if (!Value)
		{
			Value = ByName.Find(MemberName);
		}
		if (!Value)
		{
			Value = ByName.Find(FFlockJsonUtils::SnakeToPascal(MemberName));
		}
		if (!Value || !Value->IsValid() || (*Value)->Type == EJson::Null)
		{
			continue;
		}

		// A nested struct recurses here rather than going to the converter, so its members get the same
		// name resolution this loop just did. The converter matches case-insensitively but cannot bridge a
		// spelling difference, which is exactly what a registered wire name is.
		void* MemberPtr = Property->ContainerPtrToValuePtr<void>(StructMemory);
		if (const UScriptStruct* Nested = StructOf(Property))
		{
			Filled += FillOne(Nested, MemberPtr, *Value, NamedField(Named, Wire ? *Wire : MemberName)) ? 1 : 0;
			continue;
		}

		// A list or a map of structs is filled element by element through the same recursion, so its elements'
		// members resolve their registered names too. A map's keys are author data and are kept as they are.
		if (const FArrayProperty* AsArray = CastField<FArrayProperty>(Property))
		{
			const UScriptStruct* Element = StructOf(AsArray->Inner);
			const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
			if (Element && (*Value)->TryGetArray(Items))
			{
				FScriptArrayHelper Array(AsArray, MemberPtr);
				Array.EmptyValues();
				const TSharedPtr<FJsonValue> NamedList = NamedField(Named, Wire ? *Wire : MemberName);
				const TArray<TSharedPtr<FJsonValue>>* NamedItems = nullptr;
				const bool bNamed = NamedList.IsValid() && NamedList->TryGetArray(NamedItems) && NamedItems->Num() == Items->Num();
				for (const TSharedPtr<FJsonValue>& Item : *Items)
				{
					const int32 Index = Array.AddValue();
					FillOne(Element, Array.GetRawPtr(Index), Item, bNamed ? (*NamedItems)[Index] : nullptr);
				}
				++Filled;
				continue;
			}
		}
		if (const FMapProperty* AsMap = CastField<FMapProperty>(Property))
		{
			const UScriptStruct* Element = StructOf(AsMap->ValueProp);
			const TSharedPtr<FJsonObject>* Entries = nullptr;
			if (Element && CastField<FStrProperty>(AsMap->KeyProp) && (*Value)->TryGetObject(Entries) && Entries->IsValid())
			{
				FScriptMapHelper Map(AsMap, MemberPtr);
				Map.EmptyValues();
				const TSharedPtr<FJsonValue> NamedEntries = NamedField(Named, Wire ? *Wire : MemberName);
				for (const FString& Key : FFlockJsonUtils::GetFieldNames(*Entries))
				{
					const int32 Index = Map.AddDefaultValue_Invalid_NeedsRehash();
					*reinterpret_cast<FString*>(Map.GetKeyPtr(Index)) = Key;
					FillOne(Element, Map.GetValuePtr(Index), (*Entries)->TryGetField(Key), NamedField(NamedEntries, Key));
				}
				Map.Rehash();
				++Filled;
				continue;
			}
		}

		// Everything else — scalars, and containers of anything but structs — is the converter's job.
		if (FJsonObjectConverter::JsonValueToUProperty(*Value, Property, MemberPtr))
		{
			++Filled;
		}
	}
	return Filled;
}
}

FFlockCommandData FFlockStructBinder::ToCommandData(const UStruct* Struct, const void* StructMemory)
{
	return ToCommandData(Struct, StructMemory, TMap<FString, FString>());
}

FFlockCommandData FFlockStructBinder::ToCommandData(const UStruct* Struct, const void* StructMemory,
	const TMap<FString, FString>& DeclaredNameByMember)
{
	FFlockCommandData Data;
	if (!Struct || !StructMemory)
	{
		return Data;
	}

	const FWireNameMap* WireNames = FindWireNames(Cast<UScriptStruct>(Struct));

	for (TFieldIterator<FProperty> It(Struct); It; ++It)
	{
		FProperty* Property = *It;
		const FString MemberName = GetMemberName(Struct, Property);
		const void* MemberPtr = Property->ContainerPtrToValuePtr<void>(StructMemory);

		// Precedence: the caller's explicit map, then the registry, then the member's own name — which is
		// already the declared name for a Blueprint struct.
		const FString* Explicit = DeclaredNameByMember.Find(MemberName);
		const FString* Registered = WireNames ? WireNames->Find(MemberName) : nullptr;
		const FString OutName = Explicit ? *Explicit : (Registered ? *Registered : MemberName);

		// A nested struct is built by recursion so its members are wire-named too. Handing it to the
		// converter instead would emit the C++ spelling one level down and the server would reject the
		// write for a property the caller can see is set — the failure this whole mechanism exists for.
		if (const UScriptStruct* Nested = StructOf(Property))
		{
			Data.SetRawJson(OutName, OneToJson(Nested, MemberPtr));
			continue;
		}

		// A list or a map of structs is written element by element for the same reason, so a list of a generated
		// struct writes its elements' members under their declared names too. A map's keys are kept as they are.
		if (const FArrayProperty* AsArray = CastField<FArrayProperty>(Property))
		{
			if (const UScriptStruct* Element = StructOf(AsArray->Inner))
			{
				FScriptArrayHelper Array(AsArray, MemberPtr);
				TArray<FString> Items;
				for (int32 Index = 0; Index < Array.Num(); ++Index)
				{
					Items.Add(OneToJson(Element, Array.GetRawPtr(Index)));
				}
				Data.SetRawJson(OutName, TEXT("[") + FString::Join(Items, TEXT(",")) + TEXT("]"));
				continue;
			}
		}
		if (const FMapProperty* AsMap = CastField<FMapProperty>(Property))
		{
			const UScriptStruct* Element = StructOf(AsMap->ValueProp);
			if (Element && CastField<FStrProperty>(AsMap->KeyProp))
			{
				FScriptMapHelper Map(AsMap, MemberPtr);
				FFlockCommandData Entries;
				for (int32 Index = 0; Index < Map.GetMaxIndex(); ++Index)
				{
					if (Map.IsValidIndex(Index))
					{
						Entries.SetRawJson(*reinterpret_cast<const FString*>(Map.GetKeyPtr(Index)),
							OneToJson(Element, Map.GetValuePtr(Index)));
					}
				}
				Data.SetRawJson(OutName, Entries.ToJsonString());
				continue;
			}
		}

		// SkipStandardizeCase is not a nicety: without it the converter lower-cases the first letter of
		// every name it writes (`JsonObjectConverter.cpp:22`), which reaches a container element's members
		// and a TMap's keys.
		const TSharedPtr<FJsonValue> Value = FJsonObjectConverter::UPropertyToJsonValue(
			Property, MemberPtr, /*CheckFlags*/ 0, /*SkipFlags*/ 0, /*ExportCb*/ nullptr,
			/*OuterProperty*/ nullptr, EJsonObjectConversionFlags::SkipStandardizeCase);
		if (!Value.IsValid())
		{
			continue;
		}
		Data.Set(OutName, FFlockCommandValue::FromJsonValue(Value));
	}
	return Data;
}

namespace
{
	/** Holds nothing a player could lose. */
	bool IsEmptyValue(const FJsonValue& Value)
	{
		switch (Value.Type)
		{
		case EJson::Number: return Value.AsNumber() == 0.0;
		case EJson::Boolean: return !Value.AsBool();
		case EJson::String: return Value.AsString().IsEmpty();
		case EJson::Array: return Value.AsArray().Num() == 0;
		case EJson::Object: return Value.AsObject()->Values.Num() == 0;
		default: return true;
		}
	}

	/** The same value, letter for letter: the engine's own comparison ignores case. */
	bool IsSameValue(const TSharedPtr<FJsonValue>& One, const TSharedPtr<FJsonValue>& Other)
	{
		return FFlockCommandValue::FromJsonValue(One).ToJsonString().Equals(FFlockCommandValue::FromJsonValue(Other).ToJsonString(), ESearchCase::CaseSensitive);
	}

	/** Whether Read, what a member made of Stored, says less than Stored does. "5" read as 5 loses nothing; "gold" read as 0 does. */
	bool LostInReading(const FJsonValue& Stored, const FJsonValue& Read)
	{
		double Number = 0.0;
		const bool bIsNumber = Stored.TryGetNumber(Number);
		const FString Text = Stored.Type == EJson::String ? Stored.AsString() : FString();
		switch (Read.Type)
		{
		case EJson::Number:
			// A float member rounds what it holds, so a number goes back as the row has it. One held as text is wanted as a number: the
			// member's own goes, unless even a float tells the two apart.
			return !bIsNumber || (Stored.Type == EJson::Number ? Number != Read.AsNumber() : static_cast<float>(Number) != static_cast<float>(Read.AsNumber()));
		case EJson::Boolean:
			return Stored.Type == EJson::Boolean ? Stored.AsBool() != Read.AsBool() : (bIsNumber ? Number != 0.0 && Number != 1.0
				: !Text.ToBool() && !Text.Equals(TEXT("false"), ESearchCase::IgnoreCase) && !Text.Equals(TEXT("no"), ESearchCase::IgnoreCase) && !Text.Equals(TEXT("off"), ESearchCase::IgnoreCase));
		case EJson::String:
			return Stored.Type == EJson::Array || Stored.Type == EJson::Object
				|| (Stored.Type == EJson::String && !Text.Equals(Read.AsString(), ESearchCase::CaseSensitive));
		default:
			return true;
		}
	}

	/** Value, or what the row holds in its place when the game left it as it was read and the reading lost something. */
	TSharedPtr<FJsonValue> KeepWhatWasLost(const TSharedPtr<FJsonValue>& Value, const TSharedPtr<FJsonValue>& Read, const TSharedPtr<FJsonValue>& Stored)
	{
		if (!Value.IsValid() || !Read.IsValid() || !Stored.IsValid())
		{
			return Value;
		}
		// Null says "not set yet" (a locked achievement), which a 0 or an empty text in its place does not.
		if (Stored->Type == EJson::Null)
		{
			return IsSameValue(Value, Read) ? Stored : Value;
		}
		// Of another type and empty: the member's own empty value says the same, and the server takes that one.
		if (Stored->Type != Value->Type && IsEmptyValue(*Stored))
		{
			return Value;
		}
		// Field by field, so one changed field does not cost its neighbours. One the struct has no member for is left out, as the
		// server refuses a field its template does not have.
		if (Value->Type == EJson::Object && Read->Type == EJson::Object && Stored->Type == EJson::Object)
		{
			const TSharedRef<FJsonObject> Kept = MakeShared<FJsonObject>();
			for (const FString& Name : FFlockJsonUtils::GetFieldNames(Value->AsObject()))
			{
				Kept->SetField(Name, KeepWhatWasLost(Value->AsObject()->TryGetField(Name), Read->AsObject()->TryGetField(Name),
					FindField(Stored->AsObject().ToSharedRef(), Name)));
			}
			return MakeShared<FJsonValueObject>(Kept);
		}
		if (!IsSameValue(Value, Read))
		{
			return Value;
		}
		// A list left as it was, item by item for the same reason. A changed one says nothing of which item was which.
		if (Value->Type == EJson::Array && Stored->Type == EJson::Array && Value->AsArray().Num() == Stored->AsArray().Num())
		{
			TArray<TSharedPtr<FJsonValue>> Kept;
			for (int32 Index = 0; Index < Value->AsArray().Num(); ++Index)
			{
				Kept.Add(KeepWhatWasLost(Value->AsArray()[Index], Read->AsArray()[Index], Stored->AsArray()[Index]));
			}
			return MakeShared<FJsonValueArray>(Kept);
		}
		return LostInReading(*Stored, *Read) ? Stored : Value;
	}
}

FFlockCommandData FFlockStructBinder::ToSaveData(const UStruct* Struct, const void* StructMemory, const FFlockStructuredData& Stored)
{
	FFlockCommandData Data = ToCommandData(Struct, StructMemory);
	const TSharedPtr<FJsonObject> Row = Stored.WithTheServersNames();
	if (!Struct || !Row.IsValid())
	{
		return Data;
	}
	// The row read once more into a fresh struct says what each member held before the game touched it.
	// shortcut: a member the game set to exactly what it read as (0 where the row holds text) looks untouched, and a list the game changed goes as it is; remember what was read beside the struct when a game needs either.
	FStructOnScope Fresh(Struct);
	{
		// The engine said of each value it could not take when the game read the row; it need not again at every save.
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogJson, ELogVerbosity::Fatal);
		FillStruct(Struct, Fresh.GetStructMemory(), Stored);
	}
	const TSharedPtr<FJsonValue> Read = MakeShared<FJsonValueObject>(ToCommandData(Struct, Fresh.GetStructMemory()).ToJsonObject());
	const TSharedPtr<FJsonValue> Kept = KeepWhatWasLost(MakeShared<FJsonValueObject>(Data.ToJsonObject()), Read, MakeShared<FJsonValueObject>(Row));
	return FFlockCommandData::FromJsonString(FFlockCommandValue::FromJsonValue(Kept).ToJsonString());
}

FString FFlockStructBinder::GetMemberName(const UStruct* Struct, const FProperty* Property)
{
	if (!Property)
	{
		return FString();
	}
	// UUserDefinedStruct overrides this to strip the GUID suffix its properties carry; a C++ struct
	// returns the plain field name, so one call covers both flavours.
	return Struct ? Struct->GetAuthoredNameForField(Property) : Property->GetName();
}
