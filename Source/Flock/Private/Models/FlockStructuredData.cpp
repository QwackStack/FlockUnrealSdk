// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Models/FlockStructuredData.h"

#include "Http/FlockJsonUtils.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
	FString SerializeObject(const TSharedRef<FJsonObject>& Object)
	{
		FString Out;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
		FJsonSerializer::Serialize(Object, Writer);
		return Out;
	}

	FString SerializeWireNode(const TSharedPtr<FJsonValue>& Data)
	{
		const TSharedRef<FJsonObject> Wire = MakeShared<FJsonObject>();
		Wire->SetField(TEXT("data"), Data);
		return SerializeObject(Wire);
	}

	/**
	 * Existing with Fields laid over it, in a fresh object: copies of a handle share its parse, so changing that would leak into
	 * them. The caller may type the dashboard's snake_case name or the flattened Pascal one, and both land on the same field.
	 */
	TSharedRef<FJsonObject> Overlaid(const TSharedPtr<FJsonObject>& Existing, const TSharedRef<FJsonObject>& Fields)
	{
		TSharedRef<FJsonObject> Merged = MakeShared<FJsonObject>();
		if (Existing.IsValid())
		{
			Merged->Values = Existing->Values;
		}
		for (const auto& Pair : Fields->Values)
		{
			FString TargetKey(*Pair.Key);
			if (!Merged->HasField(TargetKey))
			{
				const FString PascalKey = FFlockJsonUtils::SnakeToPascal(TargetKey);
				for (const FString& Key : FFlockJsonUtils::GetFieldNames(Merged))
				{
					if (FFlockJsonUtils::SnakeToPascal(Key).Equals(PascalKey, ESearchCase::IgnoreCase))
					{
						TargetKey = Key;
						break;
					}
				}
			}
			Merged->SetField(TargetKey, Pair.Value);
		}
		return Merged;
	}

	// Forward declaration — the flatten is mutually recursive across the three container node types.
	TSharedPtr<FJsonValue> FlattenField(const TSharedPtr<FJsonObject>& Field, bool bKeepNames);

	/**
	 * Collapses a list[DataField] into a flat object. Keys are the children's field_name, snake->Pascal
	 * cased: these are field names (an object body or the top level), so a reflected/codegen USTRUCT binds.
	 * bKeepNames leaves them as the server has them, for a value that goes back to it.
	 */
	TSharedRef<FJsonObject> FlattenFieldList(const TArray<TSharedPtr<FJsonValue>>& Fields, bool bKeepNames)
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		for (const TSharedPtr<FJsonValue>& Element : Fields)
		{
			const TSharedPtr<FJsonObject> Field = FFlockJsonUtils::AsObjectOrNull(Element);
			if (!Field.IsValid())
			{
				continue;
			}
			FString FieldName;
			if (!Field->TryGetStringField(TEXT("field_name"), FieldName) || FieldName.IsEmpty())
			{
				continue;
			}
			Object->SetField(bKeepNames ? FieldName : FFlockJsonUtils::SnakeToPascal(FieldName), FlattenField(Field, bKeepNames));
		}
		return Object;
	}

	/** Collapses one DataField {type, field_name, type_name, value} to its plain JSON value. */
	TSharedPtr<FJsonValue> FlattenField(const TSharedPtr<FJsonObject>& Field, bool bKeepNames)
	{
		const TSharedPtr<FJsonValue> Value = Field->TryGetField(TEXT("value"));
		if (!Value.IsValid() || Value->Type == EJson::Null)
		{
			return MakeShared<FJsonValueNull>();
		}

		FString Type;
		Field->TryGetStringField(TEXT("type"), Type);
		Type = Type.TrimStartAndEnd().ToLower();
		Type.RemoveFromEnd(TEXT("?")); // An optional field's type ends in one; its value reads the same.

		if (Type == TEXT("object") && Value->Type == EJson::Array)
		{
			return MakeShared<FJsonValueObject>(FlattenFieldList(Value->AsArray(), bKeepNames));
		}
		if ((Type == TEXT("list") || Type == TEXT("array")) && Value->Type == EJson::Array)
		{
			// List items are positional DataFields — no field names, so flatten each to its value.
			TArray<TSharedPtr<FJsonValue>> Items;
			for (const TSharedPtr<FJsonValue>& Element : Value->AsArray())
			{
				const TSharedPtr<FJsonObject> ItemField = FFlockJsonUtils::AsObjectOrNull(Element);
				if (ItemField.IsValid())
				{
					Items.Add(FlattenField(ItemField, bKeepNames));
				}
			}
			return MakeShared<FJsonValueArray>(Items);
		}
		if (Type == TEXT("dict") && Value->Type == EJson::Object)
		{
			// Dict keys are author-supplied data, NOT field names — kept verbatim, never case-transformed.
			TSharedRef<FJsonObject> DictObject = MakeShared<FJsonObject>();
			for (const auto& Pair : Value->AsObject()->Values)
			{
				const TSharedPtr<FJsonObject> EntryField = Pair.Value.IsValid() ? Pair.Value->AsObject() : nullptr;
				if (EntryField.IsValid())
				{
					DictObject->SetField(FString(*Pair.Key), FlattenField(EntryField, bKeepNames));
				}
			}
			return MakeShared<FJsonValueObject>(DictObject);
		}

		// Scalar, or a declared container whose value didn't match its type: take the value as-is.
		return Value;
	}
}

FFlockStructuredData FFlockStructuredData::FromWireData(const TSharedPtr<FJsonValue>& DataValue, bool bKeepWireNode)
{
	FFlockStructuredData Result;
	if (!DataValue.IsValid() || DataValue->Type == EJson::Null)
	{
		return Result; // no data — a valid-but-empty handle
	}

	if (DataValue->Type == EJson::Array)
	{
		// New form: list[DataField] — collapse it type-aware.
		Result.FlatJson = SerializeObject(FlattenFieldList(DataValue->AsArray(), /*bKeepNames*/ false));
	}
	else if (DataValue->Type == EJson::Object)
	{
		// Legacy form: dict[str, Any] is already flat — adopt verbatim.
		const TSharedPtr<FJsonObject> LegacyObject = DataValue->AsObject();
		if (LegacyObject.IsValid())
		{
			Result.FlatJson = SerializeObject(LegacyObject.ToSharedRef());
		}
	}
	// A scalar `data` is not a shape we can flatten — leave the handle empty.
	if (bKeepWireNode && !Result.FlatJson.IsEmpty())
	{
		Result.WireJson = SerializeWireNode(DataValue);
	}

	return Result;
}

TSharedPtr<FJsonObject> FFlockStructuredData::WithTheServersNames() const
{
	TSharedPtr<FJsonObject> Wire;
	const TArray<TSharedPtr<FJsonValue>>* Fields = nullptr;
	const TSharedPtr<FJsonObject>* Object = nullptr;
	if (FFlockJsonUtils::TryParseObject(WireJson, Wire) && Wire.IsValid())
	{
		if (Wire->TryGetArrayField(TEXT("data"), Fields))
		{
			return FlattenFieldList(*Fields, /*bKeepNames*/ true);
		}
		if (Wire->TryGetObjectField(TEXT("data"), Object))
		{
			return *Object;
		}
	}
	return ResolveObject();
}

bool FFlockStructuredData::IsValid() const
{
	return ResolveObject().IsValid();
}

void FFlockStructuredData::OverlayFields(const TSharedRef<FJsonObject>& Fields)
{
	// The server's own node, when kept, gets the same fields, so it never says less than the flattened data and its names stay.
	const TSharedPtr<FJsonObject> Named = WireJson.IsEmpty() ? nullptr : WithTheServersNames();
	FlatJson = SerializeObject(Overlaid(ResolveObject(), Fields));
	if (Named.IsValid())
	{
		WireJson = SerializeWireNode(MakeShared<FJsonValueObject>(Overlaid(Named, Fields)));
	}
	bParsed = false;
	CachedObject.Reset();
}

bool FFlockStructuredData::GetDataAsStruct(const UScriptStruct* StructType, void* OutStruct) const
{
	const TSharedPtr<FJsonObject> Object = ResolveObject();
	if (!Object.IsValid() || StructType == nullptr || OutStruct == nullptr)
	{
		return false;
	}
	return FJsonObjectConverter::JsonObjectToUStruct(Object.ToSharedRef(), StructType, OutStruct, 0, 0);
}

TSharedPtr<FJsonObject> FFlockStructuredData::ResolveObject() const
{
	if (!bParsed)
	{
		bParsed = true;
		if (!FlatJson.IsEmpty())
		{
			TSharedPtr<FJsonObject> Parsed;
			const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(FlatJson);
			if (FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid())
			{
				CachedObject = Parsed;
			}
		}
	}
	return CachedObject;
}

TSharedPtr<FJsonValue> FFlockStructuredData::ResolvePath(const FString& Path) const
{
	const TSharedPtr<FJsonObject> Root = ResolveObject();
	if (!Root.IsValid() || Path.IsEmpty())
	{
		return nullptr;
	}

	TArray<FString> Segments;
	Path.ParseIntoArray(Segments, TEXT("."), /*CullEmpty*/ true);

	TSharedPtr<FJsonObject> Current = Root;
	TSharedPtr<FJsonValue> Value;
	for (int32 Index = 0; Index < Segments.Num(); ++Index)
	{
		if (!Current.IsValid())
		{
			return nullptr;
		}
		const FString& Segment = Segments[Index];
		// Exact first (matches a Pascal name or a legacy verbatim key), then Pascal (matches a flattened key
		// when the caller typed the dashboard's snake_case name).
		Value = Current->TryGetField(Segment);
		if (!Value.IsValid())
		{
			Value = Current->TryGetField(FFlockJsonUtils::SnakeToPascal(Segment));
		}
		if (!Value.IsValid())
		{
			return nullptr;
		}
		if (Index + 1 < Segments.Num())
		{
			Current = (Value->Type == EJson::Object) ? Value->AsObject() : nullptr;
		}
	}
	return Value;
}

bool FFlockStructuredData::TryGetString(const FString& Path, FString& OutValue) const
{
	const TSharedPtr<FJsonValue> Value = ResolvePath(Path);
	return Value.IsValid() && Value->TryGetString(OutValue);
}

bool FFlockStructuredData::TryGetInt(const FString& Path, int32& OutValue) const
{
	const TSharedPtr<FJsonValue> Value = ResolvePath(Path);
	double Number = 0.0;
	if (!Value.IsValid() || !Value->TryGetNumber(Number))
	{
		return false;
	}
	OutValue = static_cast<int32>(Number);
	return true;
}

bool FFlockStructuredData::TryGetFloat(const FString& Path, float& OutValue) const
{
	const TSharedPtr<FJsonValue> Value = ResolvePath(Path);
	double Number = 0.0;
	if (!Value.IsValid() || !Value->TryGetNumber(Number))
	{
		return false;
	}
	OutValue = static_cast<float>(Number);
	return true;
}

bool FFlockStructuredData::TryGetBool(const FString& Path, bool& OutValue) const
{
	const TSharedPtr<FJsonValue> Value = ResolvePath(Path);
	return Value.IsValid() && Value->TryGetBool(OutValue);
}

bool FFlockStructuredData::TryGetStringArray(const FString& Path, TArray<FString>& OutValue) const
{
	const TSharedPtr<FJsonValue> Value = ResolvePath(Path);
	const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
	if (!Value.IsValid() || !Value->TryGetArray(Array))
	{
		return false;
	}
	OutValue.Reset();
	for (const TSharedPtr<FJsonValue>& Element : *Array)
	{
		FString Item;
		if (Element.IsValid() && Element->TryGetString(Item))
		{
			OutValue.Add(Item);
		}
	}
	return true;
}

bool FFlockStructuredData::HasField(const FString& Path) const
{
	const TSharedPtr<FJsonValue> Value = ResolvePath(Path);
	return Value.IsValid() && Value->Type != EJson::Null;
}

TArray<FString> FFlockStructuredData::GetFieldNames() const
{
	return FFlockJsonUtils::GetFieldNames(ResolveObject());
}
