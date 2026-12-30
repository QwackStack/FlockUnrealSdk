// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"
#include "Misc/FlockEngineCompat.h"

#if WITH_AUTOMATION_TESTS

#include "Blueprint/FlockStructLibrary.h"
#include "Codegen/FlockStructBinder.h"
#include "Http/FlockJsonUtils.h"
#include "Models/FlockAnalyticsModels.h"
#include "Models/FlockPlayerModels.h"
#include "Models/FlockStructuredData.h"
#include "Models/FlockShopModels.h"
#include "Misc/ScopeExit.h"

namespace FlockStructBinderTestHelpers
{
	/**
	 * FFlockDeviceInfo stands in for a generated struct: it mixes FString, int32 and float members, which
	 * is the type spread a template schema produces. Using a real SDK struct keeps a test-only USTRUCT out
	 * of the shipping module; the Blueprint-struct flavour is covered by Flock.Editor.CodegenSpike.
	 */
	inline FFlockStructuredData DataFrom(const FString& FlatJson)
	{
		FFlockStructuredData Data;
		Data.FlatJson = FlatJson;
		return Data;
	}
}

using namespace FlockStructBinderTestHelpers;

// ── Members bind by name, keeping their types ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockBinderFillTest, "Flock.Codegen.Binder.FillsByMemberName",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockBinderFillTest::RunTest(const FString& Parameters)
{
	FFlockDeviceInfo Info;
	const int32 Bound = FFlockStructBinder::FillStruct(FFlockDeviceInfo::StaticStruct(), &Info,
		DataFrom(TEXT("{\"Platform\":\"Windows\",\"ScreenWidth\":1920,\"ScreenDpi\":141.5}")));

	TestEqual(TEXT("three members bound"), Bound, 3);
	TestEqual(TEXT("string member"), Info.Platform, FString(TEXT("Windows")));
	TestEqual(TEXT("int member"), Info.ScreenWidth, 1920);
	TestEqual(TEXT("float member"), Info.ScreenDpi, 141.5f);
	// Absent fields are left alone rather than zeroed, so a partial row can't wipe defaults.
	TestEqual(TEXT("absent member untouched"), Info.ScreenHeight, 0);

	return true;
}

// ── The spelling split: a wire name and a member name that disagree still bind, both directions ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockBinderSpellingTest, "Flock.Codegen.Binder.BridgesSnakeAndPascalSpellings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockBinderSpellingTest::RunTest(const FString& Parameters)
{
	// A legacy flat row (or a dict-typed field) keeps author keys verbatim, so the source is snake_case
	// while the member is Pascal. This is precisely the case the stock JSON converter does not handle.
	FFlockDeviceInfo Snake;
	TestEqual(TEXT("snake_case source binds"),
		FFlockStructBinder::FillStruct(FFlockDeviceInfo::StaticStruct(), &Snake,
			DataFrom(TEXT("{\"screen_width\":800,\"system_memory_mb\":4096,\"device_model\":\"Pixel\"}"))),
		3);
	TestEqual(TEXT("int via snake_case"), Snake.ScreenWidth, 800);
	TestEqual(TEXT("second int via snake_case"), Snake.SystemMemoryMb, 4096);
	TestEqual(TEXT("string via snake_case"), Snake.DeviceModel, FString(TEXT("Pixel")));

	// And the ordinary flattened case, where the source is already Pascal.
	FFlockDeviceInfo Pascal;
	TestEqual(TEXT("PascalCase source binds"),
		FFlockStructBinder::FillStruct(FFlockDeviceInfo::StaticStruct(), &Pascal,
			DataFrom(TEXT("{\"ScreenWidth\":1280}"))),
		1);
	TestEqual(TEXT("int via PascalCase"), Pascal.ScreenWidth, 1280);

	return true;
}

// ── Nothing to bind is a clean zero, not a crash or a half-filled struct ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockBinderEmptyTest, "Flock.Codegen.Binder.EmptyAndUnknownDegradeCleanly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockBinderEmptyTest::RunTest(const FString& Parameters)
{
	FFlockDeviceInfo Info;
	Info.Platform = TEXT("untouched");

	TestEqual(TEXT("empty data binds nothing"),
		FFlockStructBinder::FillStruct(FFlockDeviceInfo::StaticStruct(), &Info, FFlockStructuredData()), 0);
	TestEqual(TEXT("unknown fields bind nothing"),
		FFlockStructBinder::FillStruct(FFlockDeviceInfo::StaticStruct(), &Info,
			DataFrom(TEXT("{\"NotAMember\":1,\"AlsoNot\":\"x\"}"))), 0);
	TestEqual(TEXT("existing value survives"), Info.Platform, FString(TEXT("untouched")));

	// A null-valued field is "no value", not a bind — the server sends null for an unset field.
	TestEqual(TEXT("null value binds nothing"),
		FFlockStructBinder::FillStruct(FFlockDeviceInfo::StaticStruct(), &Info,
			DataFrom(TEXT("{\"ScreenWidth\":null}"))), 0);

	// Null struct / null memory are caller errors that must not crash the game.
	TestEqual(TEXT("null struct"), FFlockStructBinder::FillStruct(nullptr, &Info, DataFrom(TEXT("{\"ScreenWidth\":1}"))), 0);
	TestEqual(TEXT("null memory"), FFlockStructBinder::FillStruct(FFlockDeviceInfo::StaticStruct(), nullptr, DataFrom(TEXT("{}"))), 0);

	return true;
}

// ── Write-back keys off the member name, with types preserved ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockBinderToCommandTest, "Flock.Codegen.Binder.ReadsBackIntoCommandData",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockBinderToCommandTest::RunTest(const FString& Parameters)
{
	FFlockDeviceInfo Info;
	Info.Platform = TEXT("Windows");
	Info.ScreenWidth = 1920;
	Info.ScreenDpi = 141.5f;

	const FFlockCommandData Body = FFlockStructBinder::ToCommandData(FFlockDeviceInfo::StaticStruct(), &Info);
	const FString Json = Body.ToJsonString();

	TestTrue(TEXT("string stays a string"), Json.Contains(TEXT("\"Platform\":\"Windows\""), ESearchCase::CaseSensitive));
	TestTrue(TEXT("int stays an int"), Json.Contains(TEXT("\"ScreenWidth\":1920"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("float stays a number"), Json.Contains(TEXT("\"ScreenDpi\":141.5"), ESearchCase::CaseSensitive));
	// Every member is written, so an update is a full statement of the struct rather than a diff.
	TestEqual(TEXT("every member written"), Body.GetFieldNames().Num(), 12);

	// A JSON handle goes as the JSON it holds; text that is not JSON is said, not sent.
	FFlockShopItem Item;
	Item.Data.Json = TEXT("[1,2]");
	TestTrue(TEXT("a handle's JSON"), FFlockStructBinder::ToCommandData(FFlockShopItem::StaticStruct(), &Item).ToJsonString().Contains(TEXT("\"Data\":[1,2]"), ESearchCase::CaseSensitive));
	AddExpectedMessagePlain(TEXT("holds text that is not JSON"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	Item.Data.Json = TEXT("{\"a\":");
	TestTrue(TEXT("a handle set to broken text"), FFlockStructBinder::ToCommandData(FFlockShopItem::StaticStruct(), &Item).ToJsonString().Contains(TEXT("\"Data\":{}"), ESearchCase::CaseSensitive));

	return true;
}

// ── A declared-name map renames on the way out; that is how the generated C++ tier writes ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockBinderDeclaredNameTest, "Flock.Codegen.Binder.WritesDeclaredNames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockBinderDeclaredNameTest::RunTest(const FString& Parameters)
{
	FFlockDeviceInfo Info;
	Info.ScreenWidth = 1920;
	Info.Platform = TEXT("Windows");

	const TMap<FString, FString> Declared =
	{
		{ TEXT("ScreenWidth"), TEXT("screen_width") },
		{ TEXT("Platform"), TEXT("platform") },
	};
	const FString Json = FFlockStructBinder::ToCommandData(FFlockDeviceInfo::StaticStruct(), &Info, Declared).ToJsonString();

	TestTrue(TEXT("mapped member uses the declared name"), Json.Contains(TEXT("\"screen_width\":1920"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("second mapped member"), Json.Contains(TEXT("\"platform\":\"Windows\""), ESearchCase::CaseSensitive));
	// Case-sensitive: FString::Contains ignores case by default, which would match the declared spelling.
	TestFalse(TEXT("member name did not leak"), Json.Contains(TEXT("\"ScreenWidth\""), ESearchCase::CaseSensitive));
	// An unmapped member keeps its own name rather than being dropped.
	TestTrue(TEXT("unmapped member kept"), Json.Contains(TEXT("\"DeviceModel\""), ESearchCase::CaseSensitive));

	return true;
}

// ── Round trip: fill, mutate, read back — the shape the generated accessors expose ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockBinderRoundTripTest, "Flock.Codegen.Binder.FetchMutateUpdateRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockBinderRoundTripTest::RunTest(const FString& Parameters)
{
	FFlockDeviceInfo Info;
	FFlockStructBinder::FillStruct(FFlockDeviceInfo::StaticStruct(), &Info,
		DataFrom(TEXT("{\"Platform\":\"Windows\",\"ScreenWidth\":1920}")));

	Info.ScreenWidth = 2560; // "change field"

	const FString Json = FFlockStructBinder::ToCommandData(FFlockDeviceInfo::StaticStruct(), &Info).ToJsonString();
	TestTrue(TEXT("mutation carried"), Json.Contains(TEXT("\"ScreenWidth\":2560"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("untouched member carried"), Json.Contains(TEXT("\"Platform\":\"Windows\""), ESearchCase::CaseSensitive));

	return true;
}

// ── A field the struct could not read is saved as the row holds it, not as the empty value read in its place ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockBinderKeepsUnreadTest, "Flock.Codegen.Binder.KeepsAValueItCouldNotRead",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockBinderKeepsUnreadTest::RunTest(const FString& Parameters)
{
	// The engine says so of each value it cannot put in a member, when the row is read and when it is saved.
	AddExpectedMessagePlain(TEXT("Json"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);

	// Reads a row holding one field, lets the game change the struct, and answers what the save sends for that field.
	auto Saved = [](const TCHAR* Field, const TCHAR* Stored, TFunction<void(FFlockShopItem&)> Change)
	{
		const FFlockStructuredData Row = DataFrom(FString::Printf(TEXT("{\"%s\":%s}"), Field, Stored));
		FFlockShopItem Item;
		FFlockStructBinder::FillStruct(FFlockShopItem::StaticStruct(), &Item, Row);
		Change(Item);
		const TSharedRef<FJsonObject> All = FFlockStructBinder::ToSaveData(FFlockShopItem::StaticStruct(), &Item, Row).ToJsonObject();
		return FFlockCommandData().Set(TEXT("v"), FFlockCommandValue::FromJsonValue(All->TryGetField(Field))).ToJsonString();
	};
	auto Expect = [this](const FString& Sent, const TCHAR* Value, const FString& What)
	{
		TestTrue(FString::Printf(TEXT("%s: %s"), *What, *Sent), Sent.Equals(FString::Printf(TEXT("{\"v\":%s}"), Value), ESearchCase::CaseSensitive));
	};

	struct FCase
	{
		const TCHAR* Field;
		const TCHAR* Stored;
		const TCHAR* Expected;
	};
	// Left as they were read: Price is a number, IsRealMoney a switch, Name a text, Rewards a list of structs, StoreProductIds a dictionary.
	const FCase Untouched[] = {
		{ TEXT("Price"), TEXT("\"gold\""), TEXT("\"gold\"") },
		{ TEXT("Price"), TEXT("\"12 gold\""), TEXT("\"12 gold\"") },
		{ TEXT("Price"), TEXT("[5,6]"), TEXT("[5,6]") },
		{ TEXT("Price"), TEXT("{\"a\":1}"), TEXT("{\"a\":1}") },
		{ TEXT("IsRealMoney"), TEXT("\"gold\""), TEXT("\"gold\"") },
		{ TEXT("IsRealMoney"), TEXT("5"), TEXT("5") },
		{ TEXT("Name"), TEXT("{\"a\":1}"), TEXT("{\"a\":1}") },
		{ TEXT("Name"), TEXT("[\"a\"]"), TEXT("[\"a\"]") },
		{ TEXT("Rewards"), TEXT("5"), TEXT("5") },
		{ TEXT("Rewards"), TEXT("[\"a\",\"b\"]"), TEXT("[\"a\",\"b\"]") },
		{ TEXT("StoreProductIds"), TEXT("\"gold\""), TEXT("\"gold\"") },
		{ TEXT("StoreProductIds"), TEXT("{\"ios\":[1,2]}"), TEXT("{\"ios\":[1,2]}") },
		// Controls: nothing was lost, so the member's own type goes, which the server takes.
		{ TEXT("Price"), TEXT("250"), TEXT("250") },
		{ TEXT("Price"), TEXT("\"5\""), TEXT("5") },
		{ TEXT("IsRealMoney"), TEXT("\"true\""), TEXT("true") },
		{ TEXT("IsRealMoney"), TEXT("\"yes\""), TEXT("true") },
		{ TEXT("IsRealMoney"), TEXT("1"), TEXT("true") },
		{ TEXT("Name"), TEXT("5"), TEXT("\"5\"") },
		{ TEXT("IsRealMoney"), TEXT("false"), TEXT("false") },
		{ TEXT("Price"), TEXT("\"\""), TEXT("0") },
		{ TEXT("Price"), TEXT("[]"), TEXT("0") },
		{ TEXT("Rewards"), TEXT("\"\""), TEXT("[]") },
		// A field whose shape the template does not say is a JSON handle, which holds any value as it is.
		{ TEXT("Data"), TEXT("{\"best_season\":{\"No\":3}}"), TEXT("{\"best_season\":{\"No\":3}}") },
		{ TEXT("Data"), TEXT("[1,\"a\"]"), TEXT("[1,\"a\"]") },
		{ TEXT("Data"), TEXT("5"), TEXT("5") },
		// Null says "not set yet", which 0 and an empty text do not.
		{ TEXT("Data"), TEXT("null"), TEXT("null") },
		{ TEXT("Price"), TEXT("null"), TEXT("null") },
		{ TEXT("Name"), TEXT("null"), TEXT("null") },
		{ TEXT("IsRealMoney"), TEXT("null"), TEXT("null") },
		{ TEXT("Rewards"), TEXT("null"), TEXT("null") },
	};
	for (const FCase& Case : Untouched)
	{
		Expect(Saved(Case.Field, Case.Stored, [](FFlockShopItem&) {}), Case.Expected, FString::Printf(TEXT("%s holding %s"), Case.Field, Case.Stored));
	}

	// What the game changed is sent as it set it.
	Expect(Saved(TEXT("Price"), TEXT("\"gold\""), [](FFlockShopItem& Item) { Item.Price = 7; }), TEXT("7"), TEXT("a number set"));
	Expect(Saved(TEXT("Name"), TEXT("null"), [](FFlockShopItem& Item) { Item.Name = TEXT("Sword"); }), TEXT("\"Sword\""), TEXT("a text set where there was none"));
	Expect(Saved(TEXT("Price"), TEXT("\"12 gold\""), [](FFlockShopItem& Item) { Item.Price = 0; }), TEXT("0"), TEXT("a number set to 0"));
	Expect(Saved(TEXT("IsRealMoney"), TEXT("\"yes\""), [](FFlockShopItem& Item) { Item.IsRealMoney = false; }), TEXT("false"), TEXT("a switch turned off"));
	Expect(Saved(TEXT("Rewards"), TEXT("[\"a\"]"), [](FFlockShopItem& Item) { Item.Rewards.Reset(); }), TEXT("[]"), TEXT("a list emptied"));

	Expect(Saved(TEXT("Data"), TEXT("{\"a\":1}"), [](FFlockShopItem& Item) { Item.Data.Json = TEXT("{\"a\":2}"); }), TEXT("{\"a\":2}"), TEXT("a handle set"));
	Expect(Saved(TEXT("Name"), TEXT("\"gold\""), [](FFlockShopItem& Item) { Item.Name = TEXT("Gold"); }), TEXT("\"Gold\""), TEXT("a text changed in case only"));

	// A number goes back as the row has it, however its member rounds it. A decimal held as text goes as the member's number.
	for (const TPair<const TCHAR*, const TCHAR*>& Case : { TPair<const TCHAR*, const TCHAR*>(TEXT("{\"ScreenDpi\":\"0.1\"}"), TEXT("\"ScreenDpi\":0.1000")),
		TPair<const TCHAR*, const TCHAR*>(TEXT("{\"ScreenDpi\":1735549200.25}"), TEXT("\"ScreenDpi\":1735549200.25,")),
		TPair<const TCHAR*, const TCHAR*>(TEXT("{\"ScreenWidth\":5000000000}"), TEXT("\"ScreenWidth\":5000000000")),
		TPair<const TCHAR*, const TCHAR*>(TEXT("{\"ScreenWidth\":3.7}"), TEXT("\"ScreenWidth\":3.7")) })
	{
		const FFlockStructuredData Device = DataFrom(Case.Key);
		FFlockDeviceInfo Info;
		FFlockStructBinder::FillStruct(FFlockDeviceInfo::StaticStruct(), &Info, Device);
		const FString Sent = FFlockStructBinder::ToSaveData(FFlockDeviceInfo::StaticStruct(), &Info, Device).ToJsonString();
		TestTrue(FString::Printf(TEXT("%s: %s"), Case.Key, *Sent), Sent.Contains(Case.Value, ESearchCase::CaseSensitive));
	}

	// Two fields that read alike land in one member; each still goes back as it was.
	const FFlockStructuredData Alike = DataFrom(TEXT("{\"IsRealMoney\":true}"));
	FFlockShopItem Off;
	FFlockStructuredData Other = Alike;
	Other.WireJson = TEXT("{\"data\":{\"IsRealMoney\":false}}");
	FFlockStructBinder::FillStruct(FFlockShopItem::StaticStruct(), &Off, Other);
	TestTrue(TEXT("a switch another field was read over"), FFlockStructBinder::ToSaveData(FFlockShopItem::StaticStruct(), &Off, Other).ToJsonString().Contains(TEXT("\"IsRealMoney\":false")));

	// The names inside a handle are the server's, though a read hands the row's other names over in Pascal case.
	TSharedPtr<FJsonObject> Typed;
	FFlockJsonUtils::TryParseObject(TEXT("{\"data\":[{\"type\":\"object\",\"field_name\":\"data\",\"value\":[{\"type\":\"int\",\"field_name\":\"best_season\",\"value\":3}]}]}"), Typed);
	const FFlockStructuredData TypedRow = FFlockStructuredData::FromWireData(Typed->TryGetField(TEXT("data")), /*bKeepWireNode*/ true);
	FFlockShopItem WithHandle;
	FFlockStructBinder::FillStruct(FFlockShopItem::StaticStruct(), &WithHandle, TypedRow);
	TestEqualSensitive(TEXT("names inside a handle"), WithHandle.Data.Json, FString(TEXT("{\"best_season\":3}")));
	int32 Season = 0;
	TestTrue(TEXT("read in either spelling"), WithHandle.Data.TryGetInt(TEXT("best_season"), Season) && WithHandle.Data.TryGetInt(TEXT("BestSeason"), Season) && Season == 3);

	// Inside an object each field is judged on its own, and an object the row does not hold goes back as what it does.
	const FFlockStructuredData Nested = DataFrom(TEXT("{\"Data\":{\"FlatJson\":[\"a\"],\"WireJson\":\"x\"}}"));
	FFlockPlayerData Holder;
	FFlockStructBinder::FillStruct(FFlockPlayerData::StaticStruct(), &Holder, Nested);
	Holder.Data.WireJson = TEXT("y");
	const FString NestedBody = FFlockStructBinder::ToSaveData(FFlockPlayerData::StaticStruct(), &Holder, Nested).ToJsonString();
	TestTrue(NestedBody, NestedBody.Contains(TEXT("\"Data\":{\"FlatJson\":[\"a\"],\"WireJson\":\"y\"}"), ESearchCase::CaseSensitive));
	const FFlockStructuredData NotAnObject = DataFrom(TEXT("{\"Data\":\"gold\"}"));
	const FFlockPlayerData Blank;
	const FString TextBody = FFlockStructBinder::ToSaveData(FFlockPlayerData::StaticStruct(), &Blank, NotAnObject).ToJsonString();
	TestTrue(TextBody, TextBody.Contains(TEXT("\"Data\":\"gold\""), ESearchCase::CaseSensitive));

	// Names inside a value go back as the server has them, not as they are read, also once an offline write is laid over the row.
	TSharedPtr<FJsonObject> Wire;
	FFlockJsonUtils::TryParseObject(TEXT("{\"data\":[{\"type\":\"object\",\"field_name\":\"price\",\"value\":[{\"type\":\"int\",\"field_name\":\"best_season\",\"value\":3}]},{\"type\":\"int\",\"field_name\":\"max_coins\",\"value\":1}]}"), Wire);
	FFlockStructuredData Row = FFlockStructuredData::FromWireData(Wire->TryGetField(TEXT("data")), /*bKeepWireNode*/ true);
	const FFlockShopItem Item;
	const TCHAR* Named = TEXT("\"Price\":{\"best_season\":3}");
	TestTrue(TEXT("names inside a value"), FFlockStructBinder::ToSaveData(FFlockShopItem::StaticStruct(), &Item, Row).ToJsonString().Contains(Named, ESearchCase::CaseSensitive));
	Row.OverlayFields(FFlockCommandData().Set(TEXT("max_coins"), 5).ToJsonObject());
	TestTrue(TEXT("and after an offline write"), FFlockStructBinder::ToSaveData(FFlockShopItem::StaticStruct(), &Item, Row).ToJsonString().Contains(Named, ESearchCase::CaseSensitive));
	TestTrue(Row.WireJson, Row.WireJson.Contains(TEXT("\"max_coins\":5"), ESearchCase::CaseSensitive));
	return true;
}

// ── The wildcard nodes are registered as wildcards; a typo in the meta key would silently un-wildcard them ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockStructLibraryWildcardTest, "Flock.Codegen.Binder.BlueprintNodesAreWildcards",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockStructLibraryWildcardTest::RunTest(const FString& Parameters)
{
	UClass* LibraryClass = UFlockStructLibrary::StaticClass();

	UFunction* ToStruct = LibraryClass->FindFunctionByName(TEXT("DataToStruct"));
	UFunction* ToCommand = LibraryClass->FindFunctionByName(TEXT("StructToCommandData"));
	if (!TestNotNull(TEXT("Data To Struct exists"), ToStruct) || !TestNotNull(TEXT("Struct To Command Data exists"), ToCommand))
	{
		return false;
	}

	// A CustomThunk function whose CustomStructureParam is misspelled still compiles and still runs — it
	// just presents a plain int32 pin, which no generated struct can connect to. Hence asserting the meta.
	TestTrue(TEXT("Data To Struct is a custom thunk"), ToStruct->HasAnyFunctionFlags(FUNC_Native));
	TestTrue(TEXT("Struct To Command Data is a custom thunk"), ToCommand->HasAnyFunctionFlags(FUNC_Native));

#if WITH_EDITORONLY_DATA
	TestEqual(TEXT("Data To Struct wildcard pin"),
		ToStruct->GetMetaData(TEXT("CustomStructureParam")), FString(TEXT("OutStruct")));
	TestEqual(TEXT("Struct To Command Data wildcard pin"),
		ToCommand->GetMetaData(TEXT("CustomStructureParam")), FString(TEXT("Struct")));
#endif

	return true;
}


// ── Nested member names and dict keys go out exactly as authored ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockBinderNestedNamesTest, "Flock.Codegen.Binder.KeepsNestedNamesVerbatim",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockBinderNestedNamesTest::RunTest(const FString& Parameters)
{
	// FFlockPlayerBan carries both shapes the JSON converter renames behind our back: a TMap whose keys
	// are author data, and a nested struct whose members are Pascal-cased. A template declaring an object
	// field looks exactly like this once generated.
	FFlockPlayerBan Ban;
	Ban.Id = TEXT("ban-1");
	FFlockFeatureBan Feature;
	Feature.Reason = TEXT("cheating");
	Feature.BanDuration = TEXT("7d");
	Ban.Data.Add(TEXT("Leaderboard"), Feature);

	const FFlockCommandData Data = FFlockStructBinder::ToCommandData(FFlockPlayerBan::StaticStruct(), &Ban);
	const FString Json = Data.ToJsonString();
	AddInfo(Json);

	// Every check below is CaseSensitive on purpose. FString::Contains ignores case by default, which
	// makes each of these assertions pass whether or not the fix is present — the exact shape of vacuous
	// test that let this ship in the first place.
	auto Has = [&Json](const TCHAR* Needle) { return Json.Contains(Needle, ESearchCase::CaseSensitive); };

	// The bug this pins: the converter lower-cases the first letter of every name it writes, so a nested
	// `Reason` went out as `reason` and the server rejected the write for a missing required property that
	// was, as far as the graph was concerned, set.
	TestTrue(TEXT("a nested member keeps its authored case"), Has(TEXT("\"Reason\"")));
	TestFalse(TEXT("and is not lower-cased"), Has(TEXT("\"reason\"")));
	TestTrue(TEXT("a multi-word nested member survives too"), Has(TEXT("\"BanDuration\"")));

	// Dict keys are author data and must never be transformed — the same rule the flatten follows on read.
	TestTrue(TEXT("a dict key keeps its authored case"), Has(TEXT("\"Leaderboard\"")));
	TestFalse(TEXT("and is not lower-cased"), Has(TEXT("\"leaderboard\"")));

	// The top level was never affected, because the binder names those keys itself. Asserted so a future
	// change to the flag cannot quietly move the problem up a level.
	TestTrue(TEXT("top-level members are unchanged"), Has(TEXT("\"Id\"")));

	return true;
}


// -- A registered wire name maps a Pascal member to its declared name, both directions --
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockBinderWireNameTest, "Flock.Codegen.Binder.HonoursRegisteredWireNames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockBinderWireNameTest::RunTest(const FString& Parameters)
{
	// FFlockFeatureBan stands in for a generated C++ struct: its members are Pascal (`BanDuration`) while
	// a template would declare them snake (`ban_duration`). Registering that mapping is exactly what the
	// generated module does on startup.
	FFlockStructBinder::RegisterWireNames(FFlockFeatureBan::StaticStruct(), {
		{ TEXT("Reason"), TEXT("why_banned") },
		{ TEXT("BanDuration"), TEXT("ban_duration") },
	});

	// Write: the declared name goes out, not the member's own spelling. Without this the server rejects
	// the write for a property the caller can see is set.
	FFlockFeatureBan Ban;
	Ban.Reason = TEXT("cheating");
	Ban.BanDuration = TEXT("7d");
	const FString Json = FFlockStructBinder::ToCommandData(FFlockFeatureBan::StaticStruct(), &Ban).ToJsonString();
	AddInfo(Json);

	auto Has = [&Json](const TCHAR* Needle) { return Json.Contains(Needle, ESearchCase::CaseSensitive); };
	TestTrue(TEXT("the declared name is written"), Has(TEXT("\"why_banned\"")));
	TestFalse(TEXT("and the member name is not"), Has(TEXT("\"Reason\"")));
	TestTrue(TEXT("a snake declared name too"), Has(TEXT("\"ban_duration\"")));

	// Read: the same mapping resolves the other way, so a fetch fills the Pascal member from the
	// declared key. A one-directional map would bind nothing and look exactly like an absent field.
	FFlockFeatureBan RoundTrip;
	FFlockStructuredData Source;
	Source.FlatJson = TEXT("{\"why_banned\":\"botting\",\"ban_duration\":\"30d\"}");
	FFlockStructBinder::FillStruct(FFlockFeatureBan::StaticStruct(), &RoundTrip, Source);
	TestEqual(TEXT("the member fills from the declared key"), RoundTrip.Reason, FString(TEXT("botting")));
	TestEqual(TEXT("including a snake one"), RoundTrip.BanDuration, FString(TEXT("30d")));

	// Unregistering restores the fallback: members are their own wire names, which is the Blueprint tier.
	FFlockStructBinder::UnregisterWireNames(FFlockFeatureBan::StaticStruct());
	const FString Plain = FFlockStructBinder::ToCommandData(FFlockFeatureBan::StaticStruct(), &Ban).ToJsonString();
	TestTrue(TEXT("an unregistered struct writes its member names"),
		Plain.Contains(TEXT("\"Reason\""), ESearchCase::CaseSensitive));

	return true;
}

// -- A list or a map of structs uses the wire-name table too, both directions --
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockBinderContainerWireNameTest, "Flock.Codegen.Binder.ListsAndMapsOfStructsUseWireNames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockBinderContainerWireNameTest::RunTest(const FString& Parameters)
{
	// Each stands in for a generated struct held in a list or a map of another one.
	FFlockStructBinder::RegisterWireNames(FFlockFeatureBan::StaticStruct(), { { TEXT("Reason"), TEXT("why_banned") } });
	FFlockStructBinder::RegisterWireNames(FFlockShopItemReward::StaticStruct(), { { TEXT("Amount"), TEXT("reward_amount") } });
	ON_SCOPE_EXIT
	{
		FFlockStructBinder::UnregisterWireNames(FFlockFeatureBan::StaticStruct());
		FFlockStructBinder::UnregisterWireNames(FFlockShopItemReward::StaticStruct());
	};

	FFlockPlayerBan Ban;
	FFlockFeatureBan Feature;
	Feature.Reason = TEXT("cheating");
	Ban.Data.Add(TEXT("Leaderboard"), Feature);
	const FString BanJson = FFlockStructBinder::ToCommandData(FFlockPlayerBan::StaticStruct(), &Ban).ToJsonString();
	AddInfo(BanJson);
	TestTrue(TEXT("a map's struct values write their declared names"), BanJson.Contains(TEXT("\"why_banned\":\"cheating\""), ESearchCase::CaseSensitive));
	TestFalse(TEXT("not their member names"), BanJson.Contains(TEXT("\"Reason\""), ESearchCase::CaseSensitive));
	TestTrue(TEXT("and its keys as they are"), BanJson.Contains(TEXT("\"Leaderboard\""), ESearchCase::CaseSensitive));

	FFlockShopItem Item;
	FFlockShopItemReward Reward;
	Reward.Amount = 50;
	Item.Rewards.Add(Reward);
	const FString ItemJson = FFlockStructBinder::ToCommandData(FFlockShopItem::StaticStruct(), &Item).ToJsonString();
	AddInfo(ItemJson);
	TestTrue(TEXT("a list's struct elements write their declared names"), ItemJson.Contains(TEXT("\"reward_amount\":50"), ESearchCase::CaseSensitive));
	TestFalse(TEXT("not their member names"), ItemJson.Contains(TEXT("\"Amount\""), ESearchCase::CaseSensitive));

	FFlockStructuredData BanSource;
	BanSource.FlatJson = TEXT("{\"Data\":{\"Chat\":{\"why_banned\":\"spam\"}}}");
	FFlockPlayerBan ReadBan;
	FFlockStructBinder::FillStruct(FFlockPlayerBan::StaticStruct(), &ReadBan, BanSource);
	if (TestEqual(TEXT("a map of structs fills"), ReadBan.Data.Num(), 1))
	{
		for (const TPair<FString, FFlockFeatureBan>& Entry : ReadBan.Data)
		{
			TestEqualSensitive(TEXT("its key as it was"), Entry.Key, FString(TEXT("Chat")));
			TestEqual(TEXT("its values from their declared names"), Entry.Value.Reason, FString(TEXT("spam")));
		}
	}

	FFlockStructuredData ItemSource;
	ItemSource.FlatJson = TEXT("{\"Rewards\":[{\"reward_amount\":7},{\"reward_amount\":9}]}");
	FFlockShopItem ReadItem;
	FFlockStructBinder::FillStruct(FFlockShopItem::StaticStruct(), &ReadItem, ItemSource);
	if (TestEqual(TEXT("a list of structs fills"), ReadItem.Rewards.Num(), 2))
	{
		TestEqual(TEXT("each element from its declared names"), ReadItem.Rewards[0].Amount, 7);
		TestEqual(TEXT("..."), ReadItem.Rewards[1].Amount, 9);
	}
	return true;
}

#endif // WITH_AUTOMATION_TESTS
