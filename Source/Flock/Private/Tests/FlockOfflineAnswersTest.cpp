// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Auth/FlockAuthSession.h"
#include "FlockLogger.h"
#include "HAL/FileManager.h"
#include "Http/FlockHttpClient.h"
#include "Http/FlockSnapshotStore.h"
#include "Misc/Paths.h"
#include "Providers/FlockAssetProvider.h"
#include "Providers/FlockConfigProvider.h"
#include "Providers/FlockGameProvider.h"
#include "Providers/FlockLeaderboardProvider.h"
#include "Providers/FlockPlayerProvider.h"
#include "Providers/FlockShopProvider.h"
#include "Tests/Support/FlockFakeAssetDownloader.h"
#include "Tests/Support/FlockFakeTransport.h"
#include "Tests/Support/FlockMemoryTokenStore.h"
#include "Tests/Support/FlockTestSpelling.h"

namespace FlockOfflineAnswersTestHelpers
{
	/** One launch of a game on a device: its own providers and memory over the device's kept copies. */
	struct FLaunch
	{
		TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
		TSharedRef<IFlockLogger> Logger = MakeShared<FFlockNullLogger>();
		TSharedRef<FFlockHttpClient> Client = MakeShared<FFlockHttpClient>(Fake, Logger);
		TSharedRef<FFlockAuthSession> Session = MakeShared<FFlockAuthSession>(Client, MakeShared<FFlockMemoryTokenStore>(), Logger,
			TEXT("http://x/v1"), TMap<FString, FString>{ { TEXT("X-Flock-API-Key"), TEXT("k") } });
		TSharedRef<FFlockAssetCache> AssetCache;
		FFlockRetryPolicy Policy = []() { FFlockRetryPolicy NoRetries; NoRetries.MaxRetries = 0; return NoRetries; }();
		bool bReachable = true;

		TSharedRef<FFlockPlayerProvider> Players;
		TSharedRef<FFlockConfigProvider> Configs;
		TSharedRef<FFlockGameProvider> Game;
		TSharedRef<FFlockShopProvider> Shop;
		TSharedRef<FFlockLeaderboardProvider> Leaderboards;
		TSharedRef<FFlockAssetProvider> Assets;

		FLaunch(const FString& Device, const TSharedRef<FFlockSnapshotStore>& Kept)
			: AssetCache(MakeShared<FFlockAssetCache>(FPaths::Combine(Device, TEXT("files")), 0, Logger))
			, Players(MakeShared<FFlockPlayerProvider>(Client, Policy, Logger, Session, TEXT("http://x/v1"), Kept, TEXT("ver-1")))
			, Configs(MakeShared<FFlockConfigProvider>(Client, Policy, Logger, Session, TEXT("http://x/v1"), Kept, TEXT("ver-1")))
			, Game(MakeShared<FFlockGameProvider>(Client, Policy, Logger, Session, TEXT("http://x/v1"), Kept, TEXT("ver-1")))
			, Shop(MakeShared<FFlockShopProvider>(Client, Policy, Logger, Session, TEXT("http://x/v1"), Kept, TEXT("ver-1")))
			, Leaderboards(MakeShared<FFlockLeaderboardProvider>(Client, Policy, Logger, Session, TEXT("http://x/v1"), Kept, TEXT("ver-1")))
			, Assets(MakeShared<FFlockAssetProvider>(Client, Policy, Logger, Session, TEXT("http://x/v1"), Kept, TEXT("ver-1"),
				MakeShared<FFlockFakeAssetDownloader>(), AssetCache))
		{
			const auto Probe = [this]() { return bReachable; };
			Players->SetReachabilityProbe(Probe);
			Configs->SetReachabilityProbe(Probe);
			Game->SetReachabilityProbe(Probe);
			Shop->SetReachabilityProbe(Probe);
			Leaderboards->SetReachabilityProbe(Probe);
			Assets->SetReachabilityProbe(Probe);
		}

		/** What the server answers every read with from now on: a body whose name is Name. */
		void ServerSays(const FString& Body, const FString& Name)
		{
			Fake->On(TEXT("/v1/"), FFlockFakeTransport::Ok(Body.Replace(TEXT("NAME"), *Name, ESearchCase::CaseSensitive)));
		}
	};

	/** The name the read answered with, or why it answered none. */
	using FHeard = TSharedRef<FString>;

	template <typename T>
	TFunction<void(TFlockResult<T>)> HearName(const FHeard& Heard)
	{
		return [Heard](TFlockResult<T> Result) { *Heard = Result.bSuccess ? Result.Value.Name : TEXT("failed: ") + Result.Error.Message; };
	}

	template <typename T>
	TFunction<void(TFlockResult<TArray<T>>)> HearFirstName(const FHeard& Heard)
	{
		return [Heard](TFlockResult<TArray<T>> Result)
		{
			*Heard = !Result.bSuccess ? TEXT("failed: ") + Result.Error.Message : Result.Value.IsEmpty() ? FString(TEXT("nothing")) : Result.Value[0].Name;
		};
	}

	struct FRead
	{
		const TCHAR* What;
		const TCHAR* Body;
		TFunction<void(FLaunch&, const FHeard&)> Ask;
		TFunction<void(FLaunch&)> Clear;
	};

	/** Every read an answer is kept in memory from. */
	TArray<FRead> EveryKeptRead()
	{
		const TCHAR* const One = TEXT("{\"error\":null,\"response\":null,\"result\":{\"id\":\"one\",\"name\":\"NAME\"}}");
		const TCHAR* const Board = TEXT("{\"error\":null,\"response\":null,\"result\":{\"id\":\"one\",\"name\":\"NAME\",\"value_type\":\"integer\",")
			TEXT("\"direction\":\"higher\",\"aggregation\":\"best\",\"window_type\":\"never\",\"scope\":\"global\"}}");
		const TCHAR* const List = TEXT("{\"error\":null,\"response\":null,\"result\":[{\"id\":\"one\",\"name\":\"NAME\"}]}");
		const TCHAR* const Bare = TEXT("{\"id\":\"one\",\"name\":\"NAME\"}");
		const TCHAR* const Page = TEXT("{\"items\":[{\"id\":\"one\",\"name\":\"NAME\"}],\"total\":1,\"page\":1,\"limit\":100}");
		const auto Players = [](FLaunch& Launch) { Launch.Players->ClearCache(); };
		const auto Configs = [](FLaunch& Launch) { Launch.Configs->ClearCache(); };
		const auto Game = [](FLaunch& Launch) { Launch.Game->ClearCache(); };
		const auto Shop = [](FLaunch& Launch) { Launch.Shop->ClearCache(); };
		const auto Leaderboards = [](FLaunch& Launch) { Launch.Leaderboards->ClearCache(); };
		const auto Assets = [](FLaunch& Launch) { Launch.Assets->ClearCache(); };
		return {
			{ TEXT("Player templates"), List, [](FLaunch& L, const FHeard& H) { L.Players->GetTemplates(HearFirstName<FFlockPlayerTemplateSchema>(H)); }, Players },
			{ TEXT("Patches"), List, [](FLaunch& L, const FHeard& H) { L.Configs->GetAllPatches(HearFirstName<FFlockGamePatchSchema>(H)); }, Configs },
			{ TEXT("A patch"), One, [](FLaunch& L, const FHeard& H) { L.Configs->GetPatchById(TEXT("one"), HearName<FFlockGamePatchSchema>(H)); }, Configs },
			{ TEXT("A config's patches"), List, [](FLaunch& L, const FHeard& H) { L.Configs->GetPatchesByConfig(TEXT("cfg"), HearFirstName<FFlockGamePatchSchema>(H)); }, Configs },
			{ TEXT("A config by id"), One, [](FLaunch& L, const FHeard& H) { L.Configs->GetConfigById(TEXT("one"), HearName<FFlockGameConfigSchema>(H)); }, Configs },
			{ TEXT("A config by name"), One, [](FLaunch& L, const FHeard& H) { L.Configs->GetConfigByName(TEXT("Asked"), HearName<FFlockGameConfigSchema>(H)); }, Configs },
			{ TEXT("Configs by tag"), List, [](FLaunch& L, const FHeard& H) { L.Configs->GetConfigsByTag(EFlockConfigTag::Any, HearFirstName<FFlockGameConfigSchema>(H)); }, Configs },
			{ TEXT("Configs by version tag"), List, [](FLaunch& L, const FHeard& H) { L.Configs->GetConfigsByVersionTag(EFlockConfigTag::Any, HearFirstName<FFlockGameConfigSchema>(H)); }, Configs },
			{ TEXT("The game"), One, [](FLaunch& L, const FHeard& H) { L.Game->GetGame(HearName<FFlockGameSchema>(H)); }, Game },
			{ TEXT("The game version"), One, [](FLaunch& L, const FHeard& H) { L.Game->GetGameVersion(HearName<FFlockGameVersionSchema>(H)); }, Game },
			{ TEXT("A game version by name"), One, [](FLaunch& L, const FHeard& H) { L.Game->GetGameVersionByName(TEXT("Asked"), HearName<FFlockGameVersionSchema>(H)); }, Game },
			{ TEXT("Shops"), Page, [](FLaunch& L, const FHeard& H)
				{
					L.Shop->GetAll(1, 100, [H](TFlockResult<FFlockShopPage> Result)
					{
						*H = Result.bSuccess && Result.Value.Items.Num() > 0 ? Result.Value.Items[0].Name : TEXT("failed: ") + Result.Error.Message;
					});
				}, Shop },
			{ TEXT("A shop"), Bare, [](FLaunch& L, const FHeard& H) { L.Shop->GetById(TEXT("one"), HearName<FFlockShop>(H)); }, Shop },
			{ TEXT("A shop by name"), Bare, [](FLaunch& L, const FHeard& H) { L.Shop->GetByName(TEXT("Asked"), HearName<FFlockShop>(H)); }, Shop },
			{ TEXT("A shop item"), Bare, [](FLaunch& L, const FHeard& H) { L.Shop->GetItem(TEXT("one"), HearName<FFlockShopItem>(H)); }, Shop },
			{ TEXT("A shop's items"), List, [](FLaunch& L, const FHeard& H) { L.Shop->GetItemsByShop(TEXT("shop"), FString(), HearFirstName<FFlockShopItem>(H)); }, Shop },
			{ TEXT("A leaderboard"), Board, [](FLaunch& L, const FHeard& H) { L.Leaderboards->GetByName(TEXT("Asked"), HearName<FFlockLeaderboard>(H)); }, Leaderboards },
			{ TEXT("Assets"), List, [](FLaunch& L, const FHeard& H) { L.Assets->GetAll(HearFirstName<FFlockAsset>(H)); }, Assets },
		};
	}

	struct FDevice
	{
		FString Folder = FPaths::Combine(FPaths::ProjectIntermediateDir(), TEXT("FlockTests"),
			FString::Printf(TEXT("offline_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
		TSharedRef<FFlockSnapshotStore> Kept = MakeShared<FFlockSnapshotStore>(FPaths::Combine(Folder, TEXT("kept")), MakeShared<FFlockNullLogger>(), TEXT("9.9.9"));

		~FDevice() { IFileManager::Get().DeleteDirectory(*Folder, false, true); }
	};

	FString Ask(const FRead& Read, FLaunch& Launch)
	{
		const FHeard Heard = MakeShared<FString>(TEXT("no answer"));
		Read.Ask(Launch, Heard);
		return *Heard;
	}
}

/**
 * A launch that starts offline answers from the device's copy, and asks the server again once it can be reached. It kept the
 * copy for the rest of the launch. The counter-case: what the server itself answered is kept, and is not asked for again.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockOfflineAnswerNotKeptOnlineTest, "Flock.Offline.AnAnswerReadOffline_IsReadAfreshOnceTheServerIsBack",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockOfflineAnswerNotKeptOnlineTest::RunTest(const FString& Parameters)
{
	using namespace FlockOfflineAnswersTestHelpers;
	for (const FRead& Read : EveryKeptRead())
	{
		FDevice Device;
		FLaunch Before(Device.Folder, Device.Kept);
		Before.ServerSays(Read.Body, TEXT("Old"));
		TestEqualSensitive(FString::Printf(TEXT("%s: the launch before read it"), Read.What), Ask(Read, Before), FString(TEXT("Old")));

		FLaunch Launch(Device.Folder, Device.Kept);
		Launch.ServerSays(Read.Body, TEXT("New"));
		Launch.bReachable = false;
		TestEqualSensitive(FString::Printf(TEXT("%s: offline, the device's copy answers"), Read.What), Ask(Read, Launch), FString(TEXT("Old")));
		TestEqualSensitive(FString::Printf(TEXT("%s: and again"), Read.What), Ask(Read, Launch), FString(TEXT("Old")));
		TestEqual(FString::Printf(TEXT("%s: with nothing sent"), Read.What), Launch.Fake->Requests.Num(), 0);

		Launch.bReachable = true;
		TestEqualSensitive(FString::Printf(TEXT("%s: back online, the server answers"), Read.What), Ask(Read, Launch), FString(TEXT("New")));
		TestEqualSensitive(FString::Printf(TEXT("%s: and its answer is kept"), Read.What), Ask(Read, Launch), FString(TEXT("New")));
		TestEqual(FString::Printf(TEXT("%s: with one request"), Read.What), Launch.Fake->Requests.Num(), 1);
	}
	return true;
}

/** A server that could not answer for a moment, with the network up: the device's copy answers that once and is not kept. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnswerForAFailedReadNotKeptTest, "Flock.Offline.AnAnswerGivenForAFailedRead_IsNotKept",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnswerForAFailedReadNotKeptTest::RunTest(const FString& Parameters)
{
	using namespace FlockOfflineAnswersTestHelpers;
	for (const FRead& Read : EveryKeptRead())
	{
		FDevice Device;
		FLaunch Before(Device.Folder, Device.Kept);
		Before.ServerSays(Read.Body, TEXT("Old"));
		Ask(Read, Before);

		FLaunch Launch(Device.Folder, Device.Kept);
		Launch.Fake->On(TEXT("/v1/"), FFlockFakeTransport::Status(503, TEXT("busy")));
		TestEqualSensitive(FString::Printf(TEXT("%s: the device's copy answers for it"), Read.What), Ask(Read, Launch), FString(TEXT("Old")));
		Launch.ServerSays(Read.Body, TEXT("New"));
		TestEqualSensitive(FString::Printf(TEXT("%s: the next read asks the server"), Read.What), Ask(Read, Launch), FString(TEXT("New")));
	}
	return true;
}

/**
 * A cache cleared while a read is on its way: the read's caller hears its answer, and neither memory nor the device's copy keeps
 * it. The counter-case, no clear, keeps it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnswerAcrossAClearTest, "Flock.Offline.AnAnswerOnItsWayWhenTheCacheIsCleared_IsNotKept",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnswerAcrossAClearTest::RunTest(const FString& Parameters)
{
	using namespace FlockOfflineAnswersTestHelpers;
	for (const FRead& Read : EveryKeptRead())
	{
		for (const bool bCleared : { true, false })
		{
			const FString Case = FString::Printf(TEXT("%s%s"), Read.What, bCleared ? TEXT("") : TEXT(", not cleared"));
			FDevice Device;
			FLaunch Launch(Device.Folder, Device.Kept);
			Launch.ServerSays(Read.Body, TEXT("Old"));
			Launch.Fake->bDeferred = true;
			const FHeard Heard = MakeShared<FString>(TEXT("no answer"));
			Read.Ask(Launch, Heard);
			if (bCleared)
			{
				Read.Clear(Launch);
			}
			Launch.Fake->FlushPending();
			Launch.Fake->bDeferred = false;
			TestEqualSensitive(Case + TEXT(": its caller hears the answer"), *Heard, FString(TEXT("Old")));

			FLaunch Offline(Device.Folder, Device.Kept);
			Offline.bReachable = false;
			Offline.Fake->On(TEXT("/v1/"), FFlockFakeTransport::Offline());
			TestEqual(Case + TEXT(": the device keeps a copy"), Ask(Read, Offline).Equals(TEXT("Old")), !bCleared);

			Launch.ServerSays(Read.Body, TEXT("New"));
			TestEqualSensitive(Case + TEXT(": the next read"), Ask(Read, Launch), FString(bCleared ? TEXT("New") : TEXT("Old")));
		}
	}
	return true;
}

/** The connection goes while a read is on its way and the cache is cleared: the device's copy answers its caller, and memory does not keep it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockOfflineAnswerAcrossAClearTest, "Flock.Offline.ACopyReadBeforeAClear_IsNotKeptAfterIt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockOfflineAnswerAcrossAClearTest::RunTest(const FString& Parameters)
{
	using namespace FlockOfflineAnswersTestHelpers;
	for (const FRead& Read : EveryKeptRead())
	{
		for (const bool bCleared : { true, false })
		{
			const FString Case = FString::Printf(TEXT("%s%s"), Read.What, bCleared ? TEXT("") : TEXT(", not cleared"));
			FDevice Device;
			FLaunch Before(Device.Folder, Device.Kept);
			Before.ServerSays(Read.Body, TEXT("Old"));
			Ask(Read, Before);

			FLaunch Launch(Device.Folder, Device.Kept);
			Launch.Fake->On(TEXT("/v1/"), FFlockFakeTransport::Offline());
			Launch.Fake->bDeferred = true;
			const FHeard Heard = MakeShared<FString>(TEXT("no answer"));
			Read.Ask(Launch, Heard);
			if (bCleared)
			{
				Read.Clear(Launch);
			}
			Launch.bReachable = false;
			Launch.Fake->FlushPending();
			Launch.Fake->bDeferred = false;
			TestEqualSensitive(Case + TEXT(": its caller hears the device's copy"), *Heard, FString(TEXT("Old")));
			if (bCleared)
			{
				// ClearCache leaves a version found by name on the device, for the next start; memory alone is asked here.
				Device.Kept->DeleteScope(FFlockSnapshotStore::BootstrapScope);
			}
			TestEqual(Case + TEXT(": the next read still has it"), Ask(Read, Launch).Equals(TEXT("Old")), !bCleared);
		}
	}
	return true;
}

/** Offline, a list read earlier still answers for one of its entries, though that entry was never asked for on this device. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockOfflineListAnswersForAnEntryTest, "Flock.Offline.AListReadOffline_StillAnswersForOneOfItsEntries",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockOfflineListAnswersForAnEntryTest::RunTest(const FString& Parameters)
{
	using namespace FlockOfflineAnswersTestHelpers;
	const TArray<FRead> Reads = EveryKeptRead();
	const auto Find = [&Reads](const TCHAR* What) { return *Reads.FindByPredicate([What](const FRead& Read) { return FString(Read.What) == What; }); };
	const TArray<TPair<FRead, FRead>> ListsAndEntries = {
		{ Find(TEXT("Configs by tag")), Find(TEXT("A config by id")) },
		{ Find(TEXT("Patches")), Find(TEXT("A patch")) },
		{ Find(TEXT("Shops")), Find(TEXT("A shop")) },
		{ Find(TEXT("A shop's items")), Find(TEXT("A shop item")) },
	};
	for (const TPair<FRead, FRead>& Pair : ListsAndEntries)
	{
		FDevice Device;
		FLaunch Before(Device.Folder, Device.Kept);
		Before.ServerSays(Pair.Key.Body, TEXT("Old"));
		Ask(Pair.Key, Before);

		FLaunch Launch(Device.Folder, Device.Kept);
		Launch.bReachable = false;
		Launch.Fake->On(TEXT("/v1/"), FFlockFakeTransport::Offline());
		Ask(Pair.Key, Launch);
		TestEqualSensitive(Pair.Value.What, Ask(Pair.Value, Launch), FString(TEXT("Old")));
	}
	return true;
}

/**
 * Still offline when the SDK stops assuming so: memory goes on answering for an entry the device has no copy of its own of. Once
 * the server answers, the next read asks it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockStillOfflineAfterTheLatchTest, "Flock.Offline.StillOfflineAfterAWhile_MemoryGoesOnAnswering",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockStillOfflineAfterTheLatchTest::RunTest(const FString& Parameters)
{
	using namespace FlockOfflineAnswersTestHelpers;
	const TArray<FRead> Reads = EveryKeptRead();
	const auto Find = [&Reads](const TCHAR* What) { return *Reads.FindByPredicate([What](const FRead& Read) { return FString(Read.What) == What; }); };
	const FRead List = Find(TEXT("Configs by tag"));
	const FRead Entry = Find(TEXT("A config by id"));
	FDevice Device;
	FLaunch Before(Device.Folder, Device.Kept);
	Before.ServerSays(List.Body, TEXT("Old"));
	Ask(List, Before);

	FLaunch Launch(Device.Folder, Device.Kept);
	Launch.Configs->SetReachabilityProbe([&Launch]() { return !Launch.Client->IsLikelyOffline(); });
	Launch.Fake->On(TEXT("/v1/"), FFlockFakeTransport::Offline());
	TestEqualSensitive(TEXT("the device's copy answers"), Ask(List, Launch), FString(TEXT("Old")));

	Launch.Client->SetOfflineLatchSecondsForTesting(0.f);
	TestEqualSensitive(TEXT("a while later, still offline"), Ask(Entry, Launch), FString(TEXT("Old")));
	TestEqualSensitive(TEXT("and again"), Ask(Entry, Launch), FString(TEXT("Old")));

	Launch.ServerSays(Entry.Body, TEXT("New"));
	Launch.Fake->bDeferred = true;
	TestEqualSensitive(TEXT("the server is back but has not answered yet"), Ask(Entry, Launch), FString(TEXT("Old")));
	const int32 Sent = Launch.Fake->Requests.Num();
	Ask(Entry, Launch);
	TestEqual(TEXT("one request at a time finds out"), Launch.Fake->Requests.Num(), Sent);
	Launch.Fake->FlushPending();
	Launch.Fake->bDeferred = false;
	TestEqualSensitive(TEXT("it has answered, so it is asked"), Ask(Entry, Launch), FString(TEXT("New")));
	return true;
}

/** The reads that keep an answer in memory and no copy on the device follow the same rule across a clear. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnswerAcrossAClearMemoryOnlyTest, "Flock.Offline.AnAnswerKeptInMemoryAlone_IsNotKeptAcrossAClear",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnswerAcrossAClearMemoryOnlyTest::RunTest(const FString& Parameters)
{
	using namespace FlockOfflineAnswersTestHelpers;
	const TCHAR* const One = TEXT("{\"error\":null,\"response\":null,\"result\":{\"id\":\"one\",\"name\":\"NAME\"}}");
	const TArray<FRead> Reads = {
		{ TEXT("A player template by id"), One, [](FLaunch& L, const FHeard& H) { L.Players->GetTemplateById(TEXT("one"), HearName<FFlockPlayerTemplateSchema>(H)); },
			[](FLaunch& L) { L.Players->ClearCache(); } },
		{ TEXT("A player template by name"), One, [](FLaunch& L, const FHeard& H) { L.Players->GetTemplateByName(TEXT("Old"), HearName<FFlockPlayerTemplateSchema>(H)); },
			[](FLaunch& L) { L.Players->ClearCache(); } },
		{ TEXT("A player's features"), One, [](FLaunch& L, const FHeard& H) { L.Configs->GetPlayerFeatures(TEXT("player-a"), HearName<FFlockGameConfigSchema>(H)); },
			[](FLaunch& L) { L.Configs->ClearCache(); } },
	};
	for (const FRead& Read : Reads)
	{
		for (const bool bCleared : { true, false })
		{
			FDevice Device;
			FLaunch Launch(Device.Folder, Device.Kept);
			Launch.ServerSays(Read.Body, TEXT("Old"));
			Launch.Fake->bDeferred = true;
			const FHeard Heard = MakeShared<FString>(TEXT("no answer"));
			Read.Ask(Launch, Heard);
			if (bCleared)
			{
				Read.Clear(Launch);
			}
			Launch.Fake->FlushPending();
			Launch.Fake->bDeferred = false;
			TestEqualSensitive(FString::Printf(TEXT("%s: its caller hears the answer"), Read.What), *Heard, FString(TEXT("Old")));
			Launch.ServerSays(Read.Body, TEXT("New"));
			TestEqualSensitive(FString::Printf(TEXT("%s, %s: the next read"), Read.What, bCleared ? TEXT("cleared") : TEXT("not cleared")),
				Ask(Read, Launch), FString(bCleared ? TEXT("New") : TEXT("Old")));
		}
	}
	return true;
}

/** An asset asked for by id or name is found in the device's copy of the list, even when that copy is not kept in memory. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAssetFromAnUnkeptListTest, "Flock.Offline.AnAssetIsFoundInTheDevicesList_WhenTheServerCannotAnswer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockAssetFromAnUnkeptListTest::RunTest(const FString& Parameters)
{
	using namespace FlockOfflineAnswersTestHelpers;
	const TArray<FRead> Reads = EveryKeptRead();
	const FRead& Assets = *Reads.FindByPredicate([](const FRead& Read) { return FString(Read.What) == TEXT("Assets"); });
	const TArray<TPair<const TCHAR*, TFunction<void(FLaunch&, const FHeard&)>>> Asks = {
		{ TEXT("by id"), [](FLaunch& L, const FHeard& H) { L.Assets->GetById(TEXT("one"), HearName<FFlockAsset>(H)); } },
		{ TEXT("by name"), [](FLaunch& L, const FHeard& H) { L.Assets->GetByName(TEXT("Old"), HearName<FFlockAsset>(H)); } },
		{ TEXT("by either, an id"), [](FLaunch& L, const FHeard& H) { L.Assets->GetByIdOrName(TEXT("one"), HearName<FFlockAsset>(H)); } },
		{ TEXT("by either, a name"), [](FLaunch& L, const FHeard& H) { L.Assets->GetByIdOrName(TEXT("Old"), HearName<FFlockAsset>(H)); } },
	};
	for (const auto& AskFor : Asks)
	{
		FDevice Device;
		FLaunch Before(Device.Folder, Device.Kept);
		Before.ServerSays(Assets.Body, TEXT("Old"));
		Ask(Assets, Before);

		FLaunch Launch(Device.Folder, Device.Kept);
		Launch.Fake->On(TEXT("/v1/"), FFlockFakeTransport::Status(503, TEXT("busy")));
		const FHeard Heard = MakeShared<FString>(TEXT("no answer"));
		AskFor.Value(Launch, Heard);
		TestEqualSensitive(AskFor.Key, *Heard, FString(TEXT("Old")));
	}
	return true;
}

#endif // WITH_AUTOMATION_TESTS
