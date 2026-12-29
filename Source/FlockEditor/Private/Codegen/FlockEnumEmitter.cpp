// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Codegen/FlockEnumEmitter.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Codegen/FlockCatalogBuilder.h"
#include "Codegen/FlockCodegenPaths.h"
#include "Codegen/FlockContentCatalog.h"
#include "Codegen/FlockGeneratedAssets.h"
#include "Codegen/FlockSchemaTypes.h"
#include "Engine/UserDefinedEnum.h"
#include "FileHelpers.h"
#include "Http/FlockJsonUtils.h"
#include "Kismet2/EnumEditorUtils.h"
#include "UObject/Package.h"

const TCHAR* const FFlockEnumEmitter::ShopItemEnumName = TEXT("FlockShopItemId");
const TCHAR* const FFlockEnumEmitter::CurrencyEnumName = TEXT("FlockCurrencyId");
const TCHAR* const FFlockEnumEmitter::AchievementEnumName = TEXT("FlockAchievementId");

namespace
{
	const TCHAR* const AchievementTag = TEXT("achievement");

	/** On each enumerator: the value a call sends for it. */
	const TCHAR* const WireValueKey = TEXT("FlockWireValue");

	/** The wallet template's tag, and its field that holds the currencies the server grants. */
	const TCHAR* const CurrencyTag = TEXT("currency");
	const TCHAR* const GameCurrenciesField = TEXT("game_currencies");

	/** In FlockCodegenComesBefore order, as the fetcher sorts the snapshot and the hasher and catalog walk it. */
	template <typename T>
	TArray<const T*> SortedById(const TArray<T>& Items)
	{
		TArray<const T*> Sorted;
		Sorted.Reserve(Items.Num());
		for (const T& Item : Items)
		{
			Sorted.Add(&Item);
		}
		Sorted.Sort([](const T& A, const T& B)
		{
			return FlockCodegenComesBefore(A, B);
		});
		return Sorted;
	}

	/** Appends a member, giving a name that collides a numeric suffix rather than dropping it. */
	void AddUnique(TArray<TPair<FString, FString>>& Members, TSet<FString>& UsedNames,
		const FString& DisplayName, const FString& WireValue)
	{
		FString Candidate = DisplayName;
		int32 Suffix = 2;
		while (UsedNames.Contains(Candidate))
		{
			Candidate = FString::Printf(TEXT("%s_%d"), *DisplayName, Suffix++);
		}
		UsedNames.Add(Candidate);
		Members.Emplace(Candidate, WireValue);
	}
}

FString FFlockEnumEmitter::MakeMemberName(const FString& SourceName)
{
	FString Pascal;
	bool bUpperNext = true;
	for (const TCHAR Character : SourceName)
	{
		if (FChar::IsAlnum(Character))
		{
			Pascal.AppendChar(bUpperNext ? FChar::ToUpper(Character) : Character);
			bUpperNext = false;
		}
		else
		{
			bUpperNext = true;
		}
	}
	if (Pascal.IsEmpty())
	{
		return TEXT("Unnamed");
	}
	// A leading digit cannot start an identifier, so `100` becomes `_100`.
	return FChar::IsDigit(Pascal[0]) ? TEXT("_") + Pascal : Pascal;
}

TArray<TPair<FString, FString>> FFlockEnumEmitter::CollectShopItems(const FFlockSchemaSnapshot& Snapshot)
{
	TArray<TPair<FString, FString>> Members;
	TSet<FString> UsedNames;
	TSet<FString> SeenIds;

	for (const FFlockShop* Shop : SortedById(Snapshot.Shops))
	{
		for (const FFlockShopItem* Item : SortedById(Shop->ShopItems))
		{
			// Ids are unique game-wide, so the same item listed in two shops is one member.
			if (Item->Id.IsEmpty() || Item->Name.IsEmpty() || SeenIds.Contains(Item->Id))
			{
				continue;
			}
			SeenIds.Add(Item->Id);
			AddUnique(Members, UsedNames, MakeMemberName(Item->Name), Item->Id);
		}
	}
	return Members;
}

TArray<TPair<FString, FString>> FFlockEnumEmitter::CollectCurrencies(const FFlockSchemaSnapshot& Snapshot)
{
	// Sorted and de-duplicated first, so member order does not follow shop order. Game currencies only: a real-money item's
	// currency is paid through a store or a web checkout and is never a wallet fund AddFunds can grant.
	TArray<FString> Names;
	const auto AddName = [&Names](const FString& Name)
	{
		// Letter for letter: the server keeps "Gem" and "gem" apart.
		if (!Name.IsEmpty() && !Names.ContainsByPredicate([&Name](const FString& Known) { return Known.Equals(Name, ESearchCase::CaseSensitive); }))
		{
			Names.Add(Name);
		}
	};
	for (const FFlockShop& Shop : Snapshot.Shops)
	{
		for (const FFlockShopItem& Item : Shop.ShopItems)
		{
			if (!Item.IsRealMoney)
			{
				AddName(Item.Currency);
			}
		}
	}
	// The wallet's own too: one no item is priced in is still granted.
	for (const FFlockPlayerTemplateSchema* Template : SortedById(Snapshot.PlayerTemplates))
	{
		if (!Template->Tag.Equals(CurrencyTag, ESearchCase::IgnoreCase))
		{
			continue;
		}
		for (const TSharedPtr<FJsonValue>& Entry : FFlockSchemaTypes::ParseSchemaArray(Template->SchemaJson))
		{
			const TSharedPtr<FJsonObject> Field = FFlockJsonUtils::AsObjectOrNull(Entry);
			FString FieldName;
			if (!Field.IsValid() || !Field->TryGetStringField(TEXT("field_name"), FieldName) || FieldName != GameCurrenciesField)
			{
				continue;
			}
			for (const TSharedPtr<FJsonValue>& Child : FFlockSchemaTypes::ChildEntries(Field.ToSharedRef()))
			{
				const TSharedPtr<FJsonObject> Currency = FFlockJsonUtils::AsObjectOrNull(Child);
				FString Name;
				if (Currency.IsValid() && Currency->TryGetStringField(TEXT("field_name"), Name))
				{
					AddName(Name);
				}
			}
		}
		break; // tags are unique per the provider contract
	}
	Names.Sort([](const FString& A, const FString& B)
	{
		const int32 Order = A.Compare(B, ESearchCase::IgnoreCase);
		return Order != 0 ? Order < 0 : A.Compare(B, ESearchCase::CaseSensitive) < 0;
	});

	TArray<TPair<FString, FString>> Members;
	TSet<FString> UsedNames;
	for (const FString& Name : Names)
	{
		// The currency's own name is what AddGameFunds sends, so display and wire differ only in casing.
		AddUnique(Members, UsedNames, MakeMemberName(Name), Name);
	}
	return Members;
}

TArray<TPair<FString, FString>> FFlockEnumEmitter::CollectAchievements(const FFlockSchemaSnapshot& Snapshot)
{
	TArray<TPair<FString, FString>> Members;
	TSet<FString> UsedNames;

	for (const FFlockPlayerTemplateSchema* Template : SortedById(Snapshot.PlayerTemplates))
	{
		if (!Template->Tag.Equals(AchievementTag, ESearchCase::IgnoreCase))
		{
			continue;
		}
		// The tagged template's declared fields are the unlockable achievement names.
		for (const FFlockCatalogField& Field : FFlockCatalogBuilder::ReadFields(Template->SchemaJson))
		{
			AddUnique(Members, UsedNames, MakeMemberName(Field.Name), Field.Name);
		}
		break; // tags are unique per the provider contract
	}
	return Members;
}

FFlockEnumEmitter::FEnumResult FFlockEnumEmitter::BuildEnum(UObject* Outer, const FString& EnumName,
	const TArray<TPair<FString, FString>>& Members, TArray<FString>& OutWarnings)
{
	FEnumResult Result;
	if (Members.IsEmpty())
	{
		// Not a warning: a game with no shops legitimately has no shop-item enum, and emitting an empty
		// one would leave a confusing asset behind.
		return Result;
	}

	// An enum an earlier sync made is changed in place. A graph remembers a picked member by the name the engine gave it, which
	// counts up as members are added: made afresh, a new item sorted before the picked one would take over its name, and the
	// graph would buy or grant another one.
	UUserDefinedEnum* Enum = FindObject<UUserDefinedEnum>(Outer, *EnumName);
	if (!Enum)
	{
		Enum = Cast<UUserDefinedEnum>(FEnumEditorUtils::CreateUserDefinedEnum(Outer, FName(*EnumName), RF_Public | RF_Standalone));
	}
	if (!Enum)
	{
		OutWarnings.Add(FString::Printf(TEXT("Could not create enum '%s'."), *EnumName));
		return Result;
	}

	// Each enumerator remembers the item, currency or achievement it stands for, so one stays itself when its name changes or
	// a namesake is added. One an SDK before 1.59.0 made remembers none and is known by its name.
	const auto IndexOf = [&Members](const FString& Text, bool bByName)
	{
		return Members.IndexOfByPredicate([&Text, bByName](const TPair<FString, FString>& Member)
		{
			return (bByName ? Member.Key : Member.Value).Equals(Text, ESearchCase::CaseSensitive);
		});
	};
	TArray<int32> Ordered;
	// The last entry is the implicit _MAX.
	for (int32 Index = Enum->NumEnums() - 2; Index >= 0; --Index)
	{
		const int32 Kept = Enum->HasMetaData(WireValueKey, Index)
			? IndexOf(Enum->GetMetaData(WireValueKey, Index), /*bByName*/ false)
			: IndexOf(Enum->GetDisplayNameTextByIndex(Index).ToString(), /*bByName*/ true);
		if (Kept == INDEX_NONE || Ordered.Contains(Kept))
		{
			FEnumEditorUtils::RemoveEnumeratorFromUserDefinedEnum(Enum, Index);
		}
		else
		{
			Ordered.Insert(Kept, 0);
		}
	}
	// Two may be trading names, and the engine takes no name another holds: those that change step aside first.
	for (int32 Index = 0; Index < Ordered.Num(); ++Index)
	{
		if (!Enum->GetDisplayNameTextByIndex(Index).ToString().Equals(Members[Ordered[Index]].Key, ESearchCase::CaseSensitive))
		{
			FEnumEditorUtils::SetEnumeratorDisplayName(Enum, Index, FText::FromString(FGuid::NewGuid().ToString()));
		}
	}
	for (int32 Member = 0; Member < Members.Num(); ++Member)
	{
		if (!Ordered.Contains(Member))
		{
			FEnumEditorUtils::AddNewEnumeratorForUserDefinedEnum(Enum);
			Ordered.Add(Member);
		}
	}
	for (int32 Index = 0; Index < Ordered.Num(); ++Index)
	{
		const TPair<FString, FString>& Member = Members[Ordered[Index]];
		// The display name is what a Blueprint dropdown shows and what a graph author reads; the
		// underlying enumerator names stay engine-generated, which is why the wire mapping travels
		// separately rather than being recovered from the enum later.
		if (!Enum->GetDisplayNameTextByIndex(Index).ToString().Equals(Member.Key, ESearchCase::CaseSensitive)
			&& !FEnumEditorUtils::SetEnumeratorDisplayName(Enum, Index, FText::FromString(Member.Key)))
		{
			OutWarnings.Add(FString::Printf(
				TEXT("'%s': could not name member %d ('%s')."), *EnumName, Index, *Member.Key));
		}
		Enum->SetMetaData(WireValueKey, *Member.Value, Index);
		Result.WireValueByDisplayName.Add(Member);
	}

	Result.Enum = Enum;
	return Result;
}

FFlockEnumEmitter::FEmitResult FFlockEnumEmitter::BuildAll(const FFlockSchemaSnapshot& Snapshot, UObject* Outer)
{
	FEmitResult Result;
	Result.ShopItems = BuildEnum(Outer, ShopItemEnumName, CollectShopItems(Snapshot), Result.Warnings);
	Result.Currencies = BuildEnum(Outer, CurrencyEnumName, CollectCurrencies(Snapshot), Result.Warnings);
	Result.Achievements = BuildEnum(Outer, AchievementEnumName, CollectAchievements(Snapshot), Result.Warnings);
	return Result;
}

FFlockEnumEmitter::FEmitResult FFlockEnumEmitter::Emit(const FFlockSchemaSnapshot& Snapshot,
	const FString& ContentPath, FString& OutError, bool bReplaceUnmarked)
{
	FEmitResult Result;

	FString Root;
	if (!FFlockCodegenPaths::TryResolveContentRoot(ContentPath, Root, OutError))
	{
		return Result;
	}

	TArray<UPackage*> Packages;
	auto BuildInto = [&](const FString& EnumName, const TArray<TPair<FString, FString>>& Members) -> FEnumResult
	{
		if (Members.IsEmpty())
		{
			return FEnumResult();
		}
		FString Problem;
		UPackage* Package = FFlockGeneratedAssets::OpenPackageFor(Root, EnumName, UUserDefinedEnum::StaticClass(), Problem, bReplaceUnmarked);
		if (!Package)
		{
			Result.Warnings.Add(Problem);
			return FEnumResult();
		}

		FEnumResult Built = BuildEnum(Package, EnumName, Members, Result.Warnings);
		if (Built.IsValid())
		{
			FAssetRegistryModule::AssetCreated(Built.Enum);
			FFlockGeneratedAssets::MarkEveryAssetIn(Package);
			Built.Enum->MarkPackageDirty();
			Packages.Add(Package);
		}
		return Built;
	};

	Result.ShopItems = BuildInto(ShopItemEnumName, CollectShopItems(Snapshot));
	Result.Currencies = BuildInto(CurrencyEnumName, CollectCurrencies(Snapshot));
	Result.Achievements = BuildInto(AchievementEnumName, CollectAchievements(Snapshot));

	if (!Packages.IsEmpty() && !UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty*/ false))
	{
		OutError = TEXT("Could not save one or more generated enum assets.");
		return Result;
	}

	OutError.Reset();
	return Result;
}
