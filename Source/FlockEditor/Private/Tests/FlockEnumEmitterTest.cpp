// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Misc/FlockEngineCompat.h"

#include "Codegen/FlockEnumEmitter.h"
#include "Engine/UserDefinedEnum.h"
#include "UObject/Package.h"

namespace FlockEnumEmitterTestHelpers
{
	inline FFlockShopItem Item(const FString& Id, const FString& Name, const FString& Currency)
	{
		FFlockShopItem Result;
		Result.Id = Id;
		Result.Name = Name;
		Result.Currency = Currency;
		return Result;
	}

	inline FFlockPlayerTemplateSchema Template(const FString& Id, const FString& Name, const FString& Tag,
		const FString& SchemaJson)
	{
		FFlockPlayerTemplateSchema Result;
		Result.Id = Id;
		Result.Name = Name;
		Result.Tag = Tag;
		Result.SchemaJson = SchemaJson;
		return Result;
	}

	/** Two shops sharing a currency and one shared item, so de-duplication is genuinely exercised. */
	inline FFlockSchemaSnapshot Snapshot()
	{
		FFlockSchemaSnapshot Result;
		Result.GameVersionId = TEXT("ver-1");

		FFlockShop Starter;
		Starter.Id = TEXT("shop-1");
		Starter.Name = TEXT("Starter");
		Starter.ShopItems.Add(Item(TEXT("item-2"), TEXT("shield charm"), TEXT("Shard")));
		Starter.ShopItems.Add(Item(TEXT("item-1"), TEXT("Gem Pack"), TEXT("Gold")));

		FFlockShop Premium;
		Premium.Id = TEXT("shop-2");
		Premium.Name = TEXT("Premium");
		Premium.ShopItems.Add(Item(TEXT("item-1"), TEXT("Gem Pack"), TEXT("Gold"))); // same item, listed twice
		Premium.ShopItems.Add(Item(TEXT("item-3"), TEXT("100 Gems"), TEXT("Gold")));

		Result.Shops = { Starter, Premium };
		Result.PlayerTemplates.Add(Template(TEXT("tmpl-1"), TEXT("Trophies"), TEXT("achievement"),
			TEXT("[{\"type\":\"bool\",\"field_name\":\"first_win\"},{\"type\":\"bool\",\"field_name\":\"flawless_run\"}]")));
		return Result;
	}

	inline FString DisplayNameAt(const UUserDefinedEnum* Enum, int32 Index)
	{
		return Enum ? Enum->GetDisplayNameTextByIndex(Index).ToString() : FString();
	}

	/** Enumerator count excluding the implicit _MAX the engine appends. */
	inline int32 MemberCount(const UUserDefinedEnum* Enum)
	{
		return Enum ? Enum->NumEnums() - 1 : 0;
	}
}

using namespace FlockEnumEmitterTestHelpers;

// ── Shop items become members keyed by name but carrying their id ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockEnumShopItemTest, "Flock.Editor.EnumEmitter.CollectsShopItemsById",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockEnumShopItemTest::RunTest(const FString& Parameters)
{
	const TArray<TPair<FString, FString>> Items = FFlockEnumEmitter::CollectShopItems(Snapshot());

	// Three distinct ids, not four listings — the same item in two shops is one member.
	TestEqual(TEXT("three distinct items"), Items.Num(), 3);

	// The display name is human-facing; the wire value is the opaque id a purchase needs.
	const TPair<FString, FString>* GemPack = Items.FindByPredicate(
		[](const TPair<FString, FString>& Member) { return Member.Value == TEXT("item-1"); });
	if (TestNotNull(TEXT("gem pack present"), GemPack))
	{
		TestEqualSensitive(TEXT("display name is Pascal-cased from the item name"), GemPack->Key, FString(TEXT("GemPack")));
	}

	// A name starting with a digit cannot be an identifier.
	const TPair<FString, FString>* Gems = Items.FindByPredicate(
		[](const TPair<FString, FString>& Member) { return Member.Value == TEXT("item-3"); });
	if (TestNotNull(TEXT("digit-led item present"), Gems))
	{
		TestEqualSensitive(TEXT("leading digit is prefixed"), Gems->Key, FString(TEXT("_100Gems")));
	}

	return true;
}

// ── Currencies and achievements carry their own name as the wire value ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockEnumCurrencyAchievementTest, "Flock.Editor.EnumEmitter.CollectsCurrenciesAndAchievements",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockEnumCurrencyAchievementTest::RunTest(const FString& Parameters)
{
	const TArray<TPair<FString, FString>> Currencies = FFlockEnumEmitter::CollectCurrencies(Snapshot());
	TestEqual(TEXT("two distinct currencies"), Currencies.Num(), 2);
	// Sorted, so a backend reordering its shops does not reorder the enum (which would renumber it).
	TestEqualSensitive(TEXT("sorted"), Currencies[0].Key, FString(TEXT("Gold")));
	TestEqualSensitive(TEXT("wire value is the currency name"), Currencies[0].Value, FString(TEXT("Gold")));

	const TArray<TPair<FString, FString>> Achievements = FFlockEnumEmitter::CollectAchievements(Snapshot());
	TestEqual(TEXT("two achievements"), Achievements.Num(), 2);
	// Display is friendly, wire is the declared field name the command actually sends.
	TestEqualSensitive(TEXT("display name"), Achievements[0].Key, FString(TEXT("FirstWin")));
	TestEqualSensitive(TEXT("wire value is the declared name"), Achievements[0].Value, FString(TEXT("first_win")));

	// No tagged template means no achievements — not an error.
	FFlockSchemaSnapshot Untagged = Snapshot();
	Untagged.PlayerTemplates[0].Tag = TEXT("progress");
	TestEqual(TEXT("no tagged template, no achievements"),
		FFlockEnumEmitter::CollectAchievements(Untagged).Num(), 0);

	return true;
}

// ── The currencies Add Funds grants are game currencies; a real-money item's is never a wallet fund ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockEnumGameCurrenciesOnlyTest, "Flock.Editor.EnumEmitter.CurrenciesHoldGameCurrenciesOnly_NeverARealMoneyItemsCurrency",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockEnumGameCurrenciesOnlyTest::RunTest(const FString& Parameters)
{
	FFlockSchemaSnapshot Snapshot;
	Snapshot.GameVersionId = TEXT("ver-1");
	FFlockShop Shop;
	Shop.Id = TEXT("shop-1");
	Shop.Name = TEXT("Main");
	FFlockShopItem Potion = Item(TEXT("item-potion"), TEXT("Potion"), TEXT("Gold"));
	Potion.Type = TEXT("consumable");
	Potion.Price = 10;
	FFlockShopItem GemPack = Item(TEXT("item-gems"), TEXT("Gem Pack"), TEXT("SAR"));
	GemPack.Type = TEXT("currency_pack");
	GemPack.Price = 399;
	GemPack.IsRealMoney = true;
	Shop.ShopItems = { Potion, GemPack };
	Snapshot.Shops.Add(Shop);

	const TArray<TPair<FString, FString>> Currencies = FFlockEnumEmitter::CollectCurrencies(Snapshot);
	if (TestEqual(TEXT("one game currency"), Currencies.Num(), 1))
	{
		TestEqualSensitive(TEXT("the game currency"), Currencies[0].Value, FString(TEXT("Gold")));
	}
	TestFalse(TEXT("a real-money currency is not one Add Funds grants"), Currencies.ContainsByPredicate(
		[](const TPair<FString, FString>& Member) { return Member.Value.Equals(TEXT("SAR"), ESearchCase::CaseSensitive); }));

	// A real-money item is still bought through the same Purchase, so it keeps its item member.
	TestEqual(TEXT("both items are items"), FFlockEnumEmitter::CollectShopItems(Snapshot).Num(), 2);
	return true;
}

// ── The built enums carry the display names a dropdown shows ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockEnumBuildTest, "Flock.Editor.EnumEmitter.BuildsTypedEnums",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockEnumBuildTest::RunTest(const FString& Parameters)
{
	const FFlockEnumEmitter::FEmitResult Result = FFlockEnumEmitter::BuildAll(Snapshot(), GetTransientPackage());

	TestEqual(TEXT("all three enums built"), Result.EnumCount(), 3);
	TestEqual(TEXT("no warnings"), Result.Warnings.Num(), 0);

	// The seeded enumerator is reused rather than left over, so the member count matches the source set.
	TestEqual(TEXT("shop item members"), MemberCount(Result.ShopItems.Enum), 3);
	TestEqual(TEXT("currency members"), MemberCount(Result.Currencies.Enum), 2);
	TestEqual(TEXT("achievement members"), MemberCount(Result.Achievements.Enum), 2);

	// Display names are what a graph author picks from.
	TestEqualSensitive(TEXT("first currency display name"), DisplayNameAt(Result.Currencies.Enum, 0), FString(TEXT("Gold")));
	TestEqualSensitive(TEXT("first achievement display name"), DisplayNameAt(Result.Achievements.Enum, 0), FString(TEXT("FirstWin")));

	// The mapping travels with the enum, because the wire value cannot be recovered from it afterwards.
	TestEqual(TEXT("mapping matches member count"),
		Result.Achievements.WireValueByDisplayName.Num(), MemberCount(Result.Achievements.Enum));
	TestEqualSensitive(TEXT("mapping order matches enum order"),
		Result.Achievements.WireValueByDisplayName[0].Value, FString(TEXT("first_win")));

	return true;
}

// ── An empty set emits no asset at all ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockEnumEmptyTest, "Flock.Editor.EnumEmitter.EmitsNothingForAnEmptySet",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockEnumEmptyTest::RunTest(const FString& Parameters)
{
	TArray<FString> Warnings;
	const FFlockEnumEmitter::FEnumResult Empty = FFlockEnumEmitter::BuildEnum(
		GetTransientPackage(), TEXT("FlockEmptyEnum"), {}, Warnings);

	// An enum with no members is not a useful dropdown, and leaving one behind would look like a bug to
	// whoever browses the generated folder. Not a warning either — a game with no shops is normal.
	TestFalse(TEXT("no enum built"), Empty.IsValid());
	TestEqual(TEXT("and no warning"), Warnings.Num(), 0);

	// A game with nothing at all emits nothing at all.
	FFlockSchemaSnapshot Bare;
	Bare.GameVersionId = TEXT("ver-1");
	const FFlockEnumEmitter::FEmitResult Result = FFlockEnumEmitter::BuildAll(Bare, GetTransientPackage());
	TestEqual(TEXT("no enums"), Result.EnumCount(), 0);
	TestEqual(TEXT("no warnings"), Result.Warnings.Num(), 0);

	return true;
}

// ── A graph remembers a picked member by its engine-given name, so a sync never hands that name to another member ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockEnumPickedMemberTest, "Flock.Editor.EnumEmitter.APickedMemberStaysItselfAcrossSyncs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockEnumPickedMemberTest::RunTest(const FString& Parameters)
{
	UPackage* Outer = NewObject<UPackage>(nullptr, *FString::Printf(TEXT("/Temp/FlockPicked_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)), RF_Transient);
	const auto NameOf = [](const FFlockEnumEmitter::FEnumResult& Built, const FString& DisplayName)
	{
		for (int32 Index = 0; Index < MemberCount(Built.Enum); ++Index)
		{
			if (DisplayNameAt(Built.Enum, Index).Equals(DisplayName, ESearchCase::CaseSensitive))
			{
				// The wire values are in the enum's order: the lookup function pairs them by index.
				return Built.Enum->GetNameStringByIndex(Index) + TEXT(" ") + Built.WireValueByDisplayName[Index].Value;
			}
		}
		return FString();
	};
	TArray<FString> Warnings;
	const auto Sync = [Outer, &Warnings](const TArray<TPair<FString, FString>>& Members)
	{
		return FFlockEnumEmitter::BuildEnum(Outer, TEXT("FlockPicked"), Members, Warnings);
	};

	const FFlockEnumEmitter::FEnumResult First = Sync({ { TEXT("Gold"), TEXT("gold") }, { TEXT("Shard"), TEXT("shard") } });
	const FString Gold = NameOf(First, TEXT("Gold"));
	const FString Shard = NameOf(First, TEXT("Shard"));
	TestFalse(TEXT("both are there"), Gold.IsEmpty() || Shard.IsEmpty());

	// One sorted before both.
	const FFlockEnumEmitter::FEnumResult Added = Sync({ { TEXT("Apple"), TEXT("apple") }, { TEXT("Gold"), TEXT("gold") }, { TEXT("Shard"), TEXT("shard") } });
	TestEqual(TEXT("three members"), MemberCount(Added.Enum), 3);
	TestEqualSensitive(TEXT("Gold stays Gold"), NameOf(Added, TEXT("Gold")), Gold);
	TestEqualSensitive(TEXT("Shard stays Shard"), NameOf(Added, TEXT("Shard")), Shard);
	const FString Apple = NameOf(Added, TEXT("Apple"));
	TestTrue(TEXT("the new one carries its own value"), Apple.EndsWith(TEXT(" apple")));

	// One removed: the others stay, and its name goes to nobody.
	const FFlockEnumEmitter::FEnumResult Removed = Sync({ { TEXT("Apple"), TEXT("apple") }, { TEXT("Pearl"), TEXT("pearl") }, { TEXT("Shard"), TEXT("shard") } });
	TestEqual(TEXT("still three"), MemberCount(Removed.Enum), 3);
	TestTrue(TEXT("Gold is gone"), NameOf(Removed, TEXT("Gold")).IsEmpty());
	TestEqualSensitive(TEXT("Shard is still itself"), NameOf(Removed, TEXT("Shard")), Shard);
	TestEqualSensitive(TEXT("Apple is still itself"), NameOf(Removed, TEXT("Apple")), Apple);
	FString PearlName, GoldName, Rest;
	NameOf(Removed, TEXT("Pearl")).Split(TEXT(" "), &PearlName, &Rest);
	Gold.Split(TEXT(" "), &GoldName, &Rest);
	TestFalse(TEXT("the new one does not take Gold's name"), PearlName.IsEmpty() || PearlName.Equals(GoldName));

	// A namesake whose id sorts first takes the plain name, and one is renamed: each still stands for its own item.
	const auto ById = [](const FFlockEnumEmitter::FEnumResult& Built, const FString& Id)
	{
		const int32 Index = Built.WireValueByDisplayName.IndexOfByPredicate([&Id](const TPair<FString, FString>& Member) { return Member.Value == Id; });
		return Index == INDEX_NONE ? FString() : Built.Enum->GetNameStringByIndex(Index);
	};
	const auto SyncItems = [Outer, &Warnings](const TArray<TPair<FString, FString>>& Members)
	{
		return FFlockEnumEmitter::BuildEnum(Outer, TEXT("FlockPickedItems"), Members, Warnings);
	};
	const FFlockEnumEmitter::FEnumResult Alone = SyncItems({ { TEXT("GemPack"), TEXT("item-2") }, { TEXT("Sword"), TEXT("item-3") } });
	const FString GemPack = ById(Alone, TEXT("item-2"));
	const FString Sword = ById(Alone, TEXT("item-3"));
	const FFlockEnumEmitter::FEnumResult Namesake = SyncItems({ { TEXT("GemPack"), TEXT("item-1") }, { TEXT("GemPack_2"), TEXT("item-2") }, { TEXT("Blade"), TEXT("item-3") } });
	TestEqualSensitive(TEXT("the picked pack is still item-2"), ById(Namesake, TEXT("item-2")), GemPack);
	TestEqualSensitive(TEXT("shown under its new name"), DisplayNameAt(Namesake.Enum, 0), FString(TEXT("GemPack_2")));
	TestEqualSensitive(TEXT("the renamed one is still item-3"), ById(Namesake, TEXT("item-3")), Sword);
	TestEqualSensitive(TEXT("under its new name"), DisplayNameAt(Namesake.Enum, 1), FString(TEXT("Blade")));
	TestEqualSensitive(TEXT("the new one comes last"), DisplayNameAt(Namesake.Enum, 2), FString(TEXT("GemPack")));
	// Two trading names.
	const FFlockEnumEmitter::FEnumResult Traded = SyncItems({ { TEXT("GemPack_2"), TEXT("item-1") }, { TEXT("GemPack"), TEXT("item-2") }, { TEXT("Blade"), TEXT("item-3") } });
	TestEqualSensitive(TEXT("item-2 is still itself"), ById(Traded, TEXT("item-2")), GemPack);
	TestEqualSensitive(TEXT("with the plain name back"), DisplayNameAt(Traded.Enum, 0), FString(TEXT("GemPack")));
	TestEqual(TEXT("no warnings"), Warnings.Num(), 0);
	return true;
}

// ── Colliding display names are disambiguated rather than dropped ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockEnumCollisionTest, "Flock.Editor.EnumEmitter.DisambiguatesCollidingNames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockEnumCollisionTest::RunTest(const FString& Parameters)
{
	FFlockSchemaSnapshot Snap;
	FFlockShop Shop;
	Shop.Id = TEXT("shop-1");
	Shop.Name = TEXT("Collide");
	// Distinct items whose names collapse to the same identifier.
	Shop.ShopItems.Add(Item(TEXT("item-1"), TEXT("Gem Pack"), TEXT("Gold")));
	Shop.ShopItems.Add(Item(TEXT("item-2"), TEXT("gem-pack"), TEXT("Gold")));
	Snap.Shops = { Shop };

	const TArray<TPair<FString, FString>> Items = FFlockEnumEmitter::CollectShopItems(Snap);

	// Both survive: dropping one would make an item unpurchasable from Blueprint with no explanation.
	TestEqual(TEXT("both items kept"), Items.Num(), 2);
	TestNotEqual(TEXT("names disambiguated"), Items[0].Key, Items[1].Key);
	TestEqual(TEXT("ids intact"), Items[0].Value, FString(TEXT("item-1")));
	TestEqual(TEXT("second id intact"), Items[1].Value, FString(TEXT("item-2")));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
