// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Codegen/FlockStructEmitter.h"

#include "Codegen/FlockCodegenPaths.h"
#include "Codegen/FlockGeneratedAssets.h"
#include "Codegen/FlockSchemaTypes.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "EdGraphSchema_K2.h"
#include "FileHelpers.h"
#include "Kismet2/StructureEditorUtils.h"
#include "Models/FlockJsonData.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/FlockEngineCompat.h"
#include FLOCK_USER_DEFINED_STRUCT_HEADER
#include "UObject/Package.h"
#include "UserDefinedStructure/UserDefinedStructEditorData.h"
#include "Http/FlockJsonUtils.h"

const TCHAR* const FFlockStructEmitter::TemplateSuffix = TEXT("Template");
const TCHAR* const FFlockStructEmitter::ConfigSuffix = TEXT("Config");

namespace
{
	/** Guards against a schema that nests into itself; real ones are shallow. */
	constexpr int32 MaxNestingDepth = FFlockSchemaTypes::MaxNestingDepth;

	FEdGraphPinType SimplePin(const FName& Category, const FName& SubCategory = NAME_None)
	{
		FEdGraphPinType Pin;
		Pin.PinCategory = Category;
		Pin.PinSubCategory = SubCategory;
		return Pin;
	}

	/** The opaque handle any shape we cannot express falls back to, so a field is never silently dropped. */
	FEdGraphPinType JsonHandlePin()
	{
		FEdGraphPinType Pin;
		Pin.PinCategory = UEdGraphSchema_K2::PC_Struct;
		Pin.PinSubCategoryObject = FFlockJsonData::StaticStruct();
		return Pin;
	}

	/**
	 * Scalar kind → pin type.
	 *
	 * The wire-type *table* lives in FFlockSchemaTypes so the C++ target cannot drift from this one about
	 * which types exist; only the mapping to Blueprint's own type system stays here.
	 */
	bool TryMapScalar(const FString& WireType, FEdGraphPinType& OutPin)
	{
		switch (FFlockSchemaTypes::Classify(WireType))
		{
		case EFlockSchemaKind::String:
			OutPin = SimplePin(UEdGraphSchema_K2::PC_String);
			return true;
		case EFlockSchemaKind::Int:
			OutPin = SimplePin(UEdGraphSchema_K2::PC_Int);
			return true;
		case EFlockSchemaKind::Int64:
			OutPin = SimplePin(UEdGraphSchema_K2::PC_Int64);
			return true;
		case EFlockSchemaKind::Float:
			OutPin = SimplePin(UEdGraphSchema_K2::PC_Real, UEdGraphSchema_K2::PC_Float);
			return true;
		case EFlockSchemaKind::Double:
			OutPin = SimplePin(UEdGraphSchema_K2::PC_Real, UEdGraphSchema_K2::PC_Double);
			return true;
		case EFlockSchemaKind::Bool:
			OutPin = SimplePin(UEdGraphSchema_K2::PC_Boolean);
			return true;
		default:
			return false;
		}
	}

	// Forward declaration: resolving a field's type can require building a nested struct, which resolves
	// more fields.
	FEdGraphPinType ResolveFieldPin(const TSharedRef<FJsonObject>& Field, UObject* Outer, const FString& NamePrefix,
		int32 Depth, TArray<FString>& OutWarnings);

	UUserDefinedStruct* BuildStructFromEntries(UObject* Outer, const FString& StructName,
		const TArray<TSharedPtr<FJsonValue>>& Entries, int32 Depth, TArray<FString>& OutWarnings);

	FEdGraphPinType ResolveFieldPin(const TSharedRef<FJsonObject>& Field, UObject* Outer, const FString& NamePrefix,
		int32 Depth, TArray<FString>& OutWarnings)
	{
		FString WireType;
		Field->TryGetStringField(TEXT("type"), WireType);
		FString Type = WireType.TrimStartAndEnd().ToLower();
		Type.RemoveFromEnd(TEXT("?")); // An optional field's type ends in one; the member is typed the same.

		FEdGraphPinType Scalar;
		if (TryMapScalar(Type, Scalar))
		{
			return Scalar;
		}

		if (Depth >= MaxNestingDepth)
		{
			OutWarnings.Add(FString::Printf(
				TEXT("'%s': nested more than %d deep; emitted as an opaque JSON handle."), *NamePrefix, MaxNestingDepth));
			return JsonHandlePin();
		}

		if (Type == TEXT("object"))
		{
			const TArray<TSharedPtr<FJsonValue>> Children = FFlockSchemaTypes::ChildEntries(Field);
			if (Children.IsEmpty())
			{
				OutWarnings.Add(FString::Printf(
					TEXT("'%s': object with no declared body; emitted as an opaque JSON handle."), *NamePrefix));
				return JsonHandlePin();
			}
			UUserDefinedStruct* Nested = BuildStructFromEntries(Outer, NamePrefix, Children, Depth + 1, OutWarnings);
			if (!Nested)
			{
				return JsonHandlePin();
			}
			FEdGraphPinType Pin;
			Pin.PinCategory = UEdGraphSchema_K2::PC_Struct;
			Pin.PinSubCategoryObject = Nested;
			return Pin;
		}

		if (Type == TEXT("list") || Type == TEXT("array") || Type == TEXT("dict"))
		{
			const TArray<TSharedPtr<FJsonValue>> Children = FFlockSchemaTypes::ChildEntries(Field);
			const TSharedPtr<FJsonObject> Element = Children.IsEmpty() ? nullptr : FFlockJsonUtils::AsObjectOrNull(Children[0]);
			if (!Element.IsValid())
			{
				OutWarnings.Add(FString::Printf(
					TEXT("'%s': container with no declared element type; emitted as an opaque JSON handle."), *NamePrefix));
				return JsonHandlePin();
			}

			FEdGraphPinType ElementPin = ResolveFieldPin(Element.ToSharedRef(), Outer,
				NamePrefix + TEXT("Item"), Depth + 1, OutWarnings);

			// Unreal cannot express a container of containers as a property, so an already-containered
			// element degrades rather than producing a struct that fails to compile.
			if (ElementPin.ContainerType != EPinContainerType::None)
			{
				OutWarnings.Add(FString::Printf(
					TEXT("'%s': nested container (a list of lists or similar) is not expressible in Blueprint; ")
					TEXT("emitted as an opaque JSON handle."), *NamePrefix));
				return JsonHandlePin();
			}

			if (Type == TEXT("dict"))
			{
				// For a map pin the category describes the KEY; the value rides in PinValueType. Dict keys
				// are author data and always arrive as strings.
				FEdGraphPinType MapPin = SimplePin(UEdGraphSchema_K2::PC_String);
				MapPin.ContainerType = EPinContainerType::Map;
				MapPin.PinValueType = FEdGraphTerminalType::FromPinType(ElementPin);
				return MapPin;
			}

			ElementPin.ContainerType = EPinContainerType::Array;
			return ElementPin;
		}

		OutWarnings.Add(FString::Printf(
			TEXT("'%s': unrecognized type '%s'; emitted as an opaque JSON handle."), *NamePrefix, *WireType));
		return JsonHandlePin();
	}

	UUserDefinedStruct* BuildStructFromEntries(UObject* Outer, const FString& StructName,
		const TArray<TSharedPtr<FJsonValue>>& Entries, int32 Depth, TArray<FString>& OutWarnings)
	{
		UUserDefinedStruct* Struct = FStructureEditorUtils::CreateUserDefinedStruct(
			Outer, FName(*StructName), RF_Public | RF_Standalone);
		if (!Struct)
		{
			OutWarnings.Add(FString::Printf(TEXT("Could not create struct '%s'."), *StructName));
			return nullptr;
		}

		// CreateUserDefinedStruct seeds one placeholder member. Its guid is captured now and it is removed
		// after the real members are added — removing it first would leave a struct with no members, which
		// the editor utilities refuse to produce.
		const TArray<FStructVariableDescription>& Seeded = FStructureEditorUtils::GetVarDesc(Struct);
		const FGuid PlaceholderGuid = Seeded.Num() > 0 ? Seeded[0].VarGuid : FGuid();

		int32 Added = 0;
		for (const TSharedPtr<FJsonValue>& Entry : Entries)
		{
			const TSharedPtr<FJsonObject> Field = FFlockJsonUtils::AsObjectOrNull(Entry);
			if (!Field.IsValid())
			{
				continue;
			}

			FString DeclaredName;
			if (!Field->TryGetStringField(TEXT("field_name"), DeclaredName) || DeclaredName.IsEmpty())
			{
				continue;
			}
			if (!FFlockStructEmitter::IsUsableMemberName(DeclaredName))
			{
				// Skipped rather than sanitized: a renamed member would write a name the server rejects.
				OutWarnings.Add(FString::Printf(
					TEXT("'%s.%s': field name is not a legal Blueprint member name, so it was skipped. ")
					TEXT("Rename it on the dashboard to use it from Blueprint."), *StructName, *DeclaredName));
				continue;
			}

			const FEdGraphPinType Pin = ResolveFieldPin(Field.ToSharedRef(), Outer,
				StructName + DeclaredName, Depth, OutWarnings);

			if (!FStructureEditorUtils::AddVariable(Struct, Pin))
			{
				OutWarnings.Add(FString::Printf(TEXT("'%s.%s': could not add the member."), *StructName, *DeclaredName));
				continue;
			}
			const TArray<FStructVariableDescription>& Vars = FStructureEditorUtils::GetVarDesc(Struct);
			if (!FStructureEditorUtils::RenameVariable(Struct, Vars.Last().VarGuid, DeclaredName))
			{
				OutWarnings.Add(FString::Printf(
					TEXT("'%s.%s': could not name the member; it will not bind to the wire field."),
					*StructName, *DeclaredName));
				continue;
			}
			++Added;
		}

		if (Added > 0 && PlaceholderGuid.IsValid())
		{
			FStructureEditorUtils::RemoveVariable(Struct, PlaceholderGuid);
		}
		else if (Added == 0)
		{
			// A schema with nothing emittable leaves the placeholder behind rather than an invalid struct;
			// the warning is what tells the designer why the asset looks wrong.
			OutWarnings.Add(FString::Printf(
				TEXT("'%s': no usable fields; the struct is empty."), *StructName));
		}
		return Struct;
	}
}

FString FFlockStructEmitter::MakeStructName(const FString& EntityName, const FString& Suffix)
{
	FString Pascal;
	bool bUpperNext = true;
	for (const TCHAR Character : EntityName)
	{
		if (FChar::IsAlnum(Character))
		{
			Pascal.AppendChar(bUpperNext ? FChar::ToUpper(Character) : Character);
			bUpperNext = false;
		}
		else
		{
			// Any separator (space, underscore, dash) starts a new word rather than surviving into the name.
			bUpperNext = true;
		}
	}
	if (Pascal.IsEmpty() || FChar::IsDigit(Pascal[0]))
	{
		// A leading digit is not a legal identifier, and an unnamed entity still needs a stable asset name.
		Pascal = Pascal.IsEmpty() ? TEXT("Unnamed") : TEXT("_") + Pascal;
	}
	return Pascal + Suffix;
}

bool FFlockStructEmitter::IsUsableMemberName(const FString& DeclaredName)
{
	if (DeclaredName.IsEmpty() || FChar::IsDigit(DeclaredName[0]))
	{
		return false;
	}
	for (const TCHAR Character : DeclaredName)
	{
		if (!FChar::IsAlnum(Character) && Character != TEXT('_'))
		{
			return false;
		}
	}
	return true;
}

UUserDefinedStruct* FFlockStructEmitter::BuildStruct(UObject* Outer, const FString& StructName,
	const FString& SchemaJson, TArray<FString>& OutWarnings)
{
	return BuildStructFromEntries(Outer, StructName, FFlockSchemaTypes::ParseSchemaArray(SchemaJson), /*Depth*/ 0, OutWarnings);
}

FFlockStructEmitter::FEmitResult FFlockStructEmitter::BuildAll(const FFlockSchemaSnapshot& Snapshot, UObject* Outer)
{
	FEmitResult Result;

	// Names are de-duplicated across the whole run: two templates named the same, or a template and a
	// config that collide after Pascal-casing, would otherwise overwrite one another's asset.
	TSet<FString> UsedNames;
	auto UniqueName = [&UsedNames](const FString& Base)
	{
		FString Candidate = Base;
		int32 Suffix = 2;
		while (UsedNames.Contains(Candidate))
		{
			Candidate = FString::Printf(TEXT("%s_%d"), *Base, Suffix++);
		}
		UsedNames.Add(Candidate);
		return Candidate;
	};

	for (const FFlockPlayerTemplateSchema& Template : Snapshot.PlayerTemplates)
	{
		const FString StructName = UniqueName(MakeStructName(Template.Name, TemplateSuffix));
		if (UUserDefinedStruct* Struct = BuildStruct(Outer, StructName, Template.SchemaJson, Result.Warnings))
		{
			Result.StructNameById.Add(Template.Id, StructName);
			Result.StructById.Add(Template.Id, Struct);
			++Result.StructCount;
		}
	}
	for (const FFlockGameConfigSchema& Config : Snapshot.GameConfigs)
	{
		const FString StructName = UniqueName(MakeStructName(Config.Name, ConfigSuffix));
		if (UUserDefinedStruct* Struct = BuildStruct(Outer, StructName, Config.SchemaJson, Result.Warnings))
		{
			Result.StructNameById.Add(Config.Id, StructName);
			Result.StructById.Add(Config.Id, Struct);
			++Result.StructCount;
		}
	}
	return Result;
}

FFlockStructEmitter::FEmitResult FFlockStructEmitter::Emit(const FFlockSchemaSnapshot& Snapshot,
	const FString& ContentPath, FString& OutError, bool bReplaceUnmarked)
{
	FEmitResult Result;

	FString Root;
	if (!FFlockCodegenPaths::TryResolveContentRoot(ContentPath, Root, OutError))
	{
		return Result;
	}

	// One package per struct, named after it, so an asset can be found where its name says it is and a
	// nested struct sits beside its parent.
	TArray<UPackage*> Packages;
	auto BuildInto = [&](const FString& StructName, const FString& SchemaJson, const FString& SourceId)
	{
		FString Problem;
		UPackage* Package =
			FFlockGeneratedAssets::OpenPackageFor(Root, StructName, UUserDefinedStruct::StaticClass(), Problem, bReplaceUnmarked);
		if (!Package)
		{
			Result.Warnings.Add(Problem);
			return;
		}
		if (UUserDefinedStruct* Struct = BuildStruct(Package, StructName, SchemaJson, Result.Warnings))
		{
			FAssetRegistryModule::AssetCreated(Struct);
			FFlockGeneratedAssets::MarkEveryAssetIn(Package);
			Struct->MarkPackageDirty();
			Packages.Add(Package);
			Result.StructNameById.Add(SourceId, StructName);
			Result.StructById.Add(SourceId, Struct);
			++Result.StructCount;
		}
	};

	TSet<FString> UsedNames;
	auto UniqueName = [&UsedNames](const FString& Base)
	{
		FString Candidate = Base;
		int32 Suffix = 2;
		while (UsedNames.Contains(Candidate))
		{
			Candidate = FString::Printf(TEXT("%s_%d"), *Base, Suffix++);
		}
		UsedNames.Add(Candidate);
		return Candidate;
	};

	for (const FFlockPlayerTemplateSchema& Template : Snapshot.PlayerTemplates)
	{
		BuildInto(UniqueName(MakeStructName(Template.Name, TemplateSuffix)), Template.SchemaJson, Template.Id);
	}
	for (const FFlockGameConfigSchema& Config : Snapshot.GameConfigs)
	{
		BuildInto(UniqueName(MakeStructName(Config.Name, ConfigSuffix)), Config.SchemaJson, Config.Id);
	}

	if (!Packages.IsEmpty() && !UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty*/ false))
	{
		OutError = TEXT("Could not save one or more generated struct assets.");
		return Result;
	}

	OutError.Reset();
	return Result;
}
