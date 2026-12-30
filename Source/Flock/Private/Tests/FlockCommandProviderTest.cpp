// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"
#include "Misc/FlockEngineCompat.h"

#if WITH_AUTOMATION_TESTS

#include "Auth/FlockAuthSession.h"
#include "Containers/Ticker.h"
#include "FlockLogger.h"
#include "HAL/FileManager.h"
#include "Http/FlockHttpClient.h"
#include "Http/FlockSnapshotStore.h"
#include "Misc/Base64.h"
#include "Misc/Paths.h"
#include "Providers/FlockCommandProvider.h"
#include "Providers/FlockPlayerProvider.h"
#include "Tests/Support/FlockFakeTransport.h"
#include "Tests/Support/FlockMemoryTokenStore.h"
#include "Tests/Support/FlockRecordingLogger.h"
#include "Tests/Support/FlockTestRetries.h"
#include "Tests/Support/FlockTestSafeIndex.h"

namespace FlockCommandProviderTestHelpers
{
	inline FFlockRetryPolicy NoRetry()
	{
		FFlockRetryPolicy Policy;
		Policy.MaxRetries = 0;
		return Policy;
	}

	/** A policy that *would* retry, so a test can prove a non-idempotent call still goes out exactly once. */
	inline FFlockRetryPolicy WithRetries()
	{
		FFlockRetryPolicy Policy;
		Policy.MaxRetries = 2;
		Policy.InitialDelaySeconds = 0.f;
		return Policy;
	}

	inline FString MakeTestJwt(const FString& PlayerId)
	{
		const int64 Exp = FDateTime::UtcNow().ToUnixTimestamp() + 3600;
		FString Payload = FBase64::Encode(FString::Printf(TEXT("{\"sub\":\"%s\",\"exp\":%lld}"), *PlayerId, Exp));
		Payload.ReplaceInline(TEXT("+"), TEXT("-"));
		Payload.ReplaceInline(TEXT("/"), TEXT("_"));
		Payload.ReplaceInline(TEXT("="), TEXT(""));
		return FString::Printf(TEXT("h.%s.s"), *Payload);
	}

	inline FString TempRoot()
	{
		return FPaths::Combine(FPaths::ProjectIntermediateDir(), TEXT("FlockTests"),
			FString::Printf(TEXT("command_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	}

	// ── Wire shapes. The game_command routes are BARE: the row sits at the root, not under `result`. The
	// player reads that prime the cache are enveloped (templates) / paginated (data), so the fixtures
	// mirror each route's real shape rather than a single enveloped stand-in. ──

	inline FString PlayerDataObj(const FString& Id, const FString& TemplateId, const FString& PlayerId, int32 Coins)
	{
		return FString::Printf(
			TEXT("{\"id\":\"%s\",\"player_template_id\":\"%s\",\"game_id\":\"g\",\"player_id\":\"%s\",")
			TEXT("\"data\":[{\"type\":\"int\",\"field_name\":\"coins\",\"value\":%d}],\"created_at\":\"\",\"updated_at\":\"\"}"),
			*Id, *TemplateId, *PlayerId, Coins);
	}

	inline FString TemplateObj(const FString& Id, const FString& Name, const FString& Tag)
	{
		return FString::Printf(
			TEXT("{\"id\":\"%s\",\"name\":\"%s\",\"game_version_id\":\"ver-1\",\"tag\":\"%s\",")
			TEXT("\"schema\":[],\"data\":[]}"), *Id, *Name, *Tag);
	}

	inline FString Enveloped(const FString& ResultJson)
	{
		return FString::Printf(TEXT("{\"error\":null,\"response\":null,\"result\":%s}"), *ResultJson);
	}

	inline FString OnePage(const FString& RowJson)
	{
		return FString::Printf(TEXT("{\"items\":[%s],\"total\":1,\"page\":1,\"limit\":100}"), *RowJson);
	}

	struct FFixture
	{
		FString Dir;
		TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
		TSharedRef<FFlockHttpClient> Client;
		TSharedRef<FFlockMemoryTokenStore> Store = MakeShared<FFlockMemoryTokenStore>();
		TSharedRef<FFlockAuthSession> Session;
		TSharedPtr<FFlockSnapshotStore> Snapshot;
		TSharedPtr<FFlockPlayerProvider> Players;
		TSharedPtr<FFlockCommandProvider> Commands;
		TSharedRef<FFlockRecordingLogger> CommandLog = MakeShared<FFlockRecordingLogger>();
		bool bReachable = true;

		explicit FFixture(const FFlockRetryPolicy& Policy = NoRetry(), const FString& ExistingDir = FString())
			: Dir(ExistingDir.IsEmpty() ? TempRoot() : ExistingDir)
			, Client(MakeShared<FFlockHttpClient>(Fake, MakeShared<FFlockNullLogger>()))
			, Session(MakeShared<FFlockAuthSession>(Client, Store, MakeShared<FFlockNullLogger>(),
				TEXT("http://x/v1"), TMap<FString, FString>{ { TEXT("X-Flock-API-Key"), TEXT("k") } }))
		{
			Snapshot = MakeShared<FFlockSnapshotStore>(Dir, MakeShared<FFlockNullLogger>(), TEXT("9.9.9"));
			Players = MakeShared<FFlockPlayerProvider>(Client, Policy, MakeShared<FFlockNullLogger>(),
				Session, TEXT("http://x/v1"), Snapshot, TEXT("ver-1"));
			Commands = MakeShared<FFlockCommandProvider>(Client, Policy, CommandLog,
				Session, TEXT("http://x/v1"), Snapshot, TEXT("ver-1"));
			Commands->SetPlayerProvider(Players);
			Commands->SetReachabilityProbe([this]() { return bReachable; });
		}

		void SignIn(const FString& PlayerId = TEXT("player-a"))
		{
			FString Error;
			Session->SetTokens(MakeTestJwt(PlayerId), TEXT("r-1"), Error);
		}

		/**
		 * Routes the player reads and pulls the signed-in player's rows into the cache, which is what the
		 * write-through and the offline overlay both act on. Registered before the bare "player_data" read
		 * route so the game_command URLs (which contain "player_data" too) can't be swallowed by it.
		 */
		void PrimePlayerCache(const FString& PlayerId = TEXT("player-a"), int32 Coins = 100)
		{
			Fake->On(TEXT("v1/player_data"), FFlockFakeTransport::Ok(
				OnePage(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), PlayerId, Coins))));
			bool bDone = false;
			Players->GetMyDataByTemplate(TEXT("tmpl-1"), [&](TFlockResult<FFlockPlayerData> R) { bDone = R.bSuccess; });
			check(bDone);
		}

		/** The coins value currently cached for the signed-in player's tmpl-1 row; -1 when it isn't cached. */
		int32 CachedCoins()
		{
			FFlockPlayerData Row;
			if (!Players->TryGetCachedRow(TEXT("pd-1"), Row))
			{
				return -1;
			}
			int32 Coins = 0;
			return Row.Data.TryGetInt(TEXT("Coins"), Coins) ? Coins : -1;
		}

		/** The body of the last request sent to a URL fragment; empty when none was. */
		FString LastBodyTo(const FString& Fragment) const
		{
			for (int32 Index = Fake->Requests.Num() - 1; Index >= 0; --Index)
			{
				if (Fake->Requests[Index].Url.Contains(Fragment))
				{
					return Fake->Requests[Index].JsonBody;
				}
			}
			return FString();
		}
	};

	inline void Cleanup(const FString& Dir)
	{
		IFileManager::Get().DeleteDirectory(*Dir, false, true);
	}
}

using namespace FlockCommandProviderTestHelpers;

// ── A generic update posts the flat {field: value} body and writes the returned row into the cache ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandUpdateDataTest, "Flock.Command.Provider.UpdatePlayerDataPostsFlatBodyAndWritesThrough",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandUpdateDataTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.Fake->On(TEXT("game_command/update_player_data"), FFlockFakeTransport::Ok(
		PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 250)));
	Fx.PrimePlayerCache();
	TestEqual(TEXT("cache primed"), Fx.CachedCoins(), 100);

	bool bDone = false;
	FFlockPlayerData Row;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"),
		FFlockCommandData().Set(TEXT("coins"), 250).Set(TEXT("prestige"), true).Set(TEXT("title"), TEXT("Champion")),
		[&](TFlockResult<FFlockPlayerData> R) { bDone = R.bSuccess; Row = R.Value; });

	TestTrue(TEXT("update succeeds"), bDone);
	const FString Body = Fx.LastBodyTo(TEXT("game_command/update_player_data"));
	TestTrue(TEXT("targets the row"), Body.Contains(TEXT("\"player_data_id\":\"pd-1\""), ESearchCase::CaseSensitive));
	// Types are preserved: an int is not quoted, a bool is not the string "true".
	TestTrue(TEXT("int stays an int"), Body.Contains(TEXT("\"coins\":250"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("bool stays a bool"), Body.Contains(TEXT("\"prestige\":true"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("string is quoted"), Body.Contains(TEXT("\"title\":\"Champion\""), ESearchCase::CaseSensitive));
	// Bare route: the row parsed from the root, not from an envelope.
	TestEqual(TEXT("returned row id"), Row.Id, FString(TEXT("pd-1")));
	TestEqual(TEXT("cache written through"), Fx.CachedCoins(), 250);

	Cleanup(Fx.Dir);
	return true;
}

// ── A single-field update sends the value untouched by any key transform ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandUpdateFieldTest, "Flock.Command.Provider.UpdatePlayerDataFieldSendsTypedValue",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandUpdateFieldTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.Fake->On(TEXT("game_command/update_player_data_key"), FFlockFakeTransport::Ok(
		PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 7)));

	bool bDone = false;
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("max_health"), 7,
		[&](TFlockResult<FFlockPlayerData> R) { bDone = R.bSuccess; });

	TestTrue(TEXT("field update succeeds"), bDone);
	const FString Body = Fx.LastBodyTo(TEXT("game_command/update_player_data_key"));
	// The author's key goes out verbatim — only they know what the template declares.
	TestTrue(TEXT("key verbatim"), Body.Contains(TEXT("\"key\":\"max_health\""), ESearchCase::CaseSensitive));
	TestTrue(TEXT("value typed"), Body.Contains(TEXT("\"value\":7"), ESearchCase::CaseSensitive));

	Cleanup(Fx.Dir);
	return true;
}

// ── A string literal binds to the string overload, not to bool (the const TCHAR* guard) ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandLiteralOverloadTest, "Flock.Command.Provider.StringLiteralDoesNotBindToBool",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandLiteralOverloadTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.Fake->On(TEXT("game_command/update_player_data_key"), FFlockFakeTransport::Ok(
		PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 0)));

	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("rank"), TEXT("gold"), nullptr);

	const FString Body = Fx.LastBodyTo(TEXT("game_command/update_player_data_key"));
	TestTrue(TEXT("literal stays a string"), Body.Contains(TEXT("\"value\":\"gold\""), ESearchCase::CaseSensitive));
	TestFalse(TEXT("literal did not become true"), Body.Contains(TEXT("\"value\":true")));

	Cleanup(Fx.Dir);
	return true;
}

// ── Add game funds resolves the wallet row from the currency template and posts against it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandAddFundsTest, "Flock.Command.Provider.AddGameFundsResolvesWalletRow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandAddFundsTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.Fake->On(TEXT("game_command/add_game_funds"), FFlockFakeTransport::Ok(
		PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 350)));
	Fx.Fake->On(TEXT("player_template"), FFlockFakeTransport::Ok(
		Enveloped(FString::Printf(TEXT("[%s]"), *TemplateObj(TEXT("tmpl-1"), TEXT("Wallet"), TEXT("currency"))))));
	Fx.PrimePlayerCache();

	bool bDone = false;
	Fx.Commands->AddGameFunds(TEXT("coins"), 250, [&](TFlockResult<FFlockPlayerData> R) { bDone = R.bSuccess; });

	TestTrue(TEXT("add funds succeeds"), bDone);
	const FString Body = Fx.LastBodyTo(TEXT("game_command/add_game_funds"));
	// No player-data id is passed in: it comes from the "currency"-tagged template's row.
	TestTrue(TEXT("wallet row resolved"), Body.Contains(TEXT("\"player_data_id\":\"pd-1\""), ESearchCase::CaseSensitive));
	TestTrue(TEXT("currency sent"), Body.Contains(TEXT("\"currency\":\"coins\""), ESearchCase::CaseSensitive));
	TestTrue(TEXT("amount sent"), Body.Contains(TEXT("\"amount\":250"), ESearchCase::CaseSensitive));
	TestEqual(TEXT("cache written through"), Fx.CachedCoins(), 350);

	Cleanup(Fx.Dir);
	return true;
}

// ── Money safety: offline, a funds grant fails outright and leaves nothing queued ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFundsNeverQueuedTest, "Flock.Command.Provider.AddGameFundsFailsOfflineAndIsNeverQueued",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFundsNeverQueuedTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.PrimePlayerCache();
	Fx.bReachable = false;

	bool bCompleted = false;
	FFlockError Error;
	Fx.Commands->AddGameFunds(TEXT("coins"), 250, TEXT("tmpl-1"),
		[&](TFlockResult<FFlockPlayerData> R) { bCompleted = true; Error = R.Error; TestFalse(TEXT("funds fail offline"), R.bSuccess); });

	TestTrue(TEXT("caller was told"), bCompleted);
	TestEqual(TEXT("reported as a connection failure"), Error.Type, EFlockErrorType::Connection);
	TestEqual(TEXT("nothing queued"), Fx.Commands->GetPendingWriteCount(), 0);
	TestEqual(TEXT("nothing sent"), Fx.Fake->CountTo(TEXT("add_game_funds")), 0);
	// A queueable command in the same state does queue — proving the exclusion is about money, not offline.
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
	TestEqual(TEXT("a data write still queues"), Fx.Commands->GetPendingWriteCount(), 1);

	Cleanup(Fx.Dir);
	return true;
}

// ── Money safety: an ambiguous failure is never re-sent, even with retries configured ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFundsNotRetriedTest, "Flock.Command.Provider.AddGameFundsNotRetriedOnAmbiguousFailure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFundsNotRetriedTest::RunTest(const FString& Parameters)
{
	FFixture Fx(WithRetries());
	Fx.SignIn();
	Fx.PrimePlayerCache();
	// 500 after the request was accepted: the credit may already have landed, so a resend could double it.
	Fx.Fake->On(TEXT("game_command/add_game_funds"), FFlockFakeTransport::Status(500, TEXT("{}")));

	bool bCompleted = false;
	Fx.Commands->AddGameFunds(TEXT("coins"), 250, TEXT("tmpl-1"),
		[&](TFlockResult<FFlockPlayerData> R) { bCompleted = true; TestFalse(TEXT("failure surfaces"), R.bSuccess); });

	TestTrue(TEXT("caller was told"), bCompleted);
	// Pumped, so a scheduled resend would have landed by now — the count is a real absence, not a pending one.
	FlockTestRetries::Pump();
	TestEqual(TEXT("posted exactly once"), Fx.Fake->CountTo(TEXT("add_game_funds")), 1);
	TestEqual(TEXT("still nothing queued"), Fx.Commands->GetPendingWriteCount(), 0);

	// The same policy does retry a queueable command, so the single attempt above is the money rule at work
	// and not simply a retry policy that never fires.
	Fx.Fake->On(TEXT("game_command/update_player_data_key"), FFlockFakeTransport::Status(500, TEXT("{}")));
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("coins"), 1, nullptr);
	FlockTestRetries::Pump();
	TestTrue(TEXT("a data write is retried"), Fx.Fake->CountTo(TEXT("update_player_data_key")) > 1);
	TestEqual(TEXT("and the money call still went once"), Fx.Fake->CountTo(TEXT("add_game_funds")), 1);

	Cleanup(Fx.Dir);
	return true;
}

// ── Offline, a queueable write is persisted and the cached row is overlaid so a read-after-write is honest ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandOfflineQueueTest, "Flock.Command.Provider.OfflineWriteQueuesAndOverlaysCachedRow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandOfflineQueueTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.PrimePlayerCache();
	Fx.bReachable = false;

	bool bDone = false;
	FFlockPlayerData Row;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 250),
		[&](TFlockResult<FFlockPlayerData> R) { bDone = R.bSuccess; Row = R.Value; });

	TestTrue(TEXT("offline write reports success"), bDone);
	TestEqual(TEXT("queued"), Fx.Commands->GetPendingWriteCount(), 1);
	TestEqual(TEXT("nothing was sent"), Fx.Fake->CountTo(TEXT("game_command")), 0);
	int32 Coins = 0;
	TestTrue(TEXT("returned row carries the overlay"), Row.Data.TryGetInt(TEXT("Coins"), Coins));
	TestEqual(TEXT("overlay value"), Coins, 250);
	// The author typed "coins"; the flattened key is "Coins". The overlay resolves the two to one field.
	TestEqual(TEXT("cached row overlaid in place"), Fx.CachedCoins(), 250);

	Cleanup(Fx.Dir);
	return true;
}

// ── The queue holds so many writes: past that the oldest goes, said once, and what is left is sent in order ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandQueueLimitTest, "Flock.Command.Provider.PastTheLimit_TheOldestWritesAreDropped_WithOneWarning",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandQueueLimitTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	TestEqual(TEXT("a thousand in a game"), Fx.Commands->GetMostWritesKeptForTesting(), 1000);
	Fx.Commands->SetMostWritesKeptForTesting(5);
	Fx.SignIn();
	Fx.bReachable = false;
	auto Save = [&Fx](int32 Coins) { Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), Coins), nullptr); };
	auto Warnings = [&Fx]() { return Fx.CommandLog->Warnings.FilterByPredicate([](const FString& Line) { return Line.Contains(TEXT("the most the queue holds")); }).Num(); };
	for (int32 Coins = 0; Coins < 5; ++Coins)
	{
		Save(Coins);
	}
	TestEqual(TEXT("control: a full queue drops nothing"), Warnings(), 0);
	Save(5);
	Save(6);
	TestEqual(TEXT("no more than the limit"), Fx.Commands->GetPendingWriteCount(), 5);
	TestEqual(TEXT("said once"), Warnings(), 1);

	Fx.bReachable = true;
	Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 6)));
	Fx.Commands->FlushPendingWrites(nullptr);
	TestEqual(TEXT("each kept one is sent once"), Fx.Fake->Requests.Num(), 5);
	TestTrue(TEXT("the two oldest are gone"), FlockTestAt(Fx.Fake->Requests, 0).JsonBody.Contains(TEXT("\"coins\":2")));
	TestTrue(TEXT("the newest goes last"), Fx.Fake->LastRequest().JsonBody.Contains(TEXT("\"coins\":6")));
	Cleanup(Fx.Dir);
	return true;
}

// ── A queue saved by a build with no limit is brought down to it with the next write ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandQueueLimitLoadedTest, "Flock.Command.Provider.PastTheLimit_ALongerQueueFromBefore_IsBroughtDownToIt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandQueueLimitLoadedTest::RunTest(const FString& Parameters)
{
	const FString Dir = TempRoot();
	{
		FFixture Fx(NoRetry(), Dir);
		Fx.SignIn();
		Fx.bReachable = false;
		for (int32 Coins = 0; Coins < 8; ++Coins)
		{
			Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), Coins), nullptr);
		}
	}
	FFixture Fx(NoRetry(), Dir);
	Fx.Commands->SetMostWritesKeptForTesting(5);
	Fx.SignIn();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 8), nullptr);
	TestEqual(TEXT("down to the limit"), Fx.Commands->GetPendingWriteCount(), 5);
	Fx.bReachable = true;
	Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 8)));
	Fx.Commands->FlushPendingWrites(nullptr);
	TestTrue(TEXT("the newest five are the ones kept"), Fx.Fake->Requests.Num() == 5 && FlockTestAt(Fx.Fake->Requests, 0).JsonBody.Contains(TEXT("\"coins\":4"))
		&& Fx.Fake->LastRequest().JsonBody.Contains(TEXT("\"coins\":8")));
	Cleanup(Dir);
	return true;
}

// ── A dropped write's value stays while offline, where nothing could be read instead, and goes once the server answers ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandQueueLimitCacheTest, "Flock.Command.Provider.PastTheLimit_ADroppedWritesValue_IsForgottenOnceTheServerAnswers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandQueueLimitCacheTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.Commands->SetMostWritesKeptForTesting(3);
	Fx.SignIn();
	Fx.PrimePlayerCache();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 250), nullptr);
	for (int32 Coins = 0; Coins < 3; ++Coins)
	{
		Fx.Commands->UpdatePlayerData(TEXT("pd-2"), FFlockCommandData().Set(TEXT("coins"), Coins), nullptr);
	}
	TestEqual(TEXT("control: kept while offline"), Fx.CachedCoins(), 250);

	Fx.bReachable = true;
	Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-2"), TEXT("tmpl-2"), TEXT("player-a"), 2)));
	Fx.Fake->bDeferred = true;
	Fx.Commands->FlushPendingWrites(nullptr);
	Fx.Fake->DeliverNext();
	TestEqual(TEXT("control: one delivered, two wait"), Fx.Commands->GetPendingWriteCount(), 2);
	TestEqual(TEXT("still kept, as forgetting it would forget what those two wrote"), Fx.CachedCoins(), 250);
	while (Fx.Fake->DeliverNext())
	{
	}
	TestEqual(TEXT("forgotten, so the next read asks the server"), Fx.CachedCoins(), -1);
	// The game may still hold a struct read from it, whose save needs what the row held.
	FFlockStructuredData Read;
	int32 Coins = 0;
	TestTrue(TEXT("what was read is remembered"), Fx.Players->TryGetLastReadData(TEXT("pd-1"), Read) && Read.TryGetInt(TEXT("coins"), Coins) && Coins == 250);
	Fx.Players->ClearPlayerDataCache();
	TestTrue(TEXT("past a money call's clearing too"), Fx.Players->TryGetLastReadData(TEXT("pd-1"), Read));
	// In the SDK's own order: the rows are cleared while the player is still signed in.
	Fx.Session->ClearTokens();
	TestFalse(TEXT("never for nobody signed in"), Fx.Players->TryGetLastReadData(TEXT("pd-1"), Read));
	Fx.SignIn();
	TestFalse(TEXT("and gone with the sign-out"), Fx.Players->TryGetLastReadData(TEXT("pd-1"), Read));
	Cleanup(Fx.Dir);
	return true;
}

// ── A write the game cleared, or left behind at a sign-out, never reached the server: its value is not read back as the row's ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandClearedWriteCacheTest, "Flock.Command.Provider.PastTheLimit_ADroppedValue_IsForgottenWithTheQueue",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandClearedWriteCacheTest::RunTest(const FString& Parameters)
{
	{
		FFixture Fx;
		Fx.SignIn();
		Fx.PrimePlayerCache();
		Fx.bReachable = false;
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 250), nullptr);
		TestEqual(TEXT("control: the waiting write shows"), Fx.CachedCoins(), 250);
		Fx.Commands->ClearPendingWrites();
		TestEqual(TEXT("a write the game cleared does not"), Fx.CachedCoins(), -1);
		Cleanup(Fx.Dir);
	}
	for (const bool bCleared : { true, false })
	{
		FFixture Fx;
		Fx.Commands->SetMostWritesKeptForTesting(1);
		Fx.SignIn();
		Fx.PrimePlayerCache();
		Fx.bReachable = false;
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 250), nullptr);
		Fx.Commands->UpdatePlayerData(TEXT("pd-2"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
		TestEqual(TEXT("control: shown while another write waits"), Fx.CachedCoins(), 250);
		auto Told = [&Fx]() { return Fx.CommandLog->Warnings.FilterByPredicate([](const FString& Line) { return Line.Contains(TEXT("the most the queue holds")); }).Num(); };
		TestEqual(TEXT("control: told once"), Told(), 1);
		if (bCleared)
		{
			Fx.Commands->ClearPendingWrites();
		}
		else
		{
			Fx.SignIn(TEXT("player-b"));
			Fx.Commands->GetPendingWriteCount();
		}
		TestEqual(bCleared ? TEXT("forgotten with the queue") : TEXT("forgotten when another player signs in"), Fx.CachedCoins(), -1);
		// Told again when the queue fills again.
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 2), nullptr);
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 3), nullptr);
		TestEqual(TEXT("told again"), Told(), 2);
		Cleanup(Fx.Dir);
	}
	return true;
}

// ── What a save is compared with: the newest read of the player's own row, with the writes still waiting laid over it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandLastReadTest, "Flock.Command.Provider.TheLastReadOfARowIsWhatASaveIsComparedWith",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandLastReadTest::RunTest(const FString& Parameters)
{
	auto At = [](const FString& Row, const TCHAR* Time) { return Row.Replace(TEXT("\"updated_at\":\"\""), *FString::Printf(TEXT("\"updated_at\":\"%s\""), Time)); };
	FFixture Fx;
	auto LastRead = [&Fx](const TCHAR* RowId)
	{
		FFlockStructuredData Data;
		int32 Coins = 0;
		return Fx.Players->TryGetLastReadData(RowId, Data) && Data.TryGetInt(TEXT("coins"), Coins) ? Coins : -1;
	};
	Fx.SignIn();
	Fx.Fake->On(TEXT("player_data/pd-1"), FFlockFakeTransport::Ok(Enveloped(At(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 7), TEXT("2026-01-02T00:00:00Z")))));
	Fx.Fake->On(TEXT("player_template/tmpl-2"), FFlockFakeTransport::Ok(Enveloped(FString::Printf(TEXT("[%s,%s]"),
		*PlayerDataObj(TEXT("pd-2"), TEXT("tmpl-2"), TEXT("player-a"), 9), *PlayerDataObj(TEXT("pd-3"), TEXT("tmpl-2"), TEXT("player-b"), 11)))));
	Fx.Fake->On(TEXT("v1/player_data"), FFlockFakeTransport::Ok(OnePage(At(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 100), TEXT("2026-01-01T00:00:00Z")))));
	Fx.Players->GetMyDataByTemplate(TEXT("tmpl-1"), nullptr);
	TestEqual(TEXT("control: the cached read"), LastRead(TEXT("pd-1")), 100);
	Fx.Players->GetDataById(TEXT("pd-1"), nullptr);
	TestEqual(TEXT("a newer read of the row alone"), LastRead(TEXT("pd-1")), 7);
	Fx.Players->GetTemplatePlayerData(TEXT("tmpl-2"), nullptr);
	TestEqual(TEXT("a row read with its template's"), LastRead(TEXT("pd-2")), 9);
	TestEqual(TEXT("never another player's"), LastRead(TEXT("pd-3")), -1);

	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("gems"), 3, nullptr);
	TestEqual(TEXT("a write to another field leaves the newer read"), LastRead(TEXT("pd-1")), 7);
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-2"), TEXT("coins"), 10, nullptr);
	TestEqual(TEXT("a waiting write to a row not in the cache"), LastRead(TEXT("pd-2")), 10);

	// A read that arrives while that write waits brings the row without it.
	Fx.Players->GetTemplatePlayerData(TEXT("tmpl-2"), nullptr);
	TestEqual(TEXT("control: the read lacks it"), LastRead(TEXT("pd-2")), 9);
	Fx.Commands->OverlayQueuedWrites(TEXT("pd-2"));
	TestEqual(TEXT("laid over again for a save"), LastRead(TEXT("pd-2")), 10);

	// Another player on the same provider reads player-a's row: it is not theirs to save.
	Fx.SignIn(TEXT("player-b"));
	Fx.bReachable = true;
	Fx.Players->GetDataById(TEXT("pd-1"), nullptr);
	TestEqual(TEXT("not once another player is signed in"), LastRead(TEXT("pd-1")), -1);
	Cleanup(Fx.Dir);
	return true;
}

// ── The write being sent may be on the server already, so it is never the one dropped ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandQueueLimitSendingTest, "Flock.Command.Provider.PastTheLimit_TheWriteBeingSent_IsKept",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandQueueLimitSendingTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.Commands->SetMostWritesKeptForTesting(3);
	Fx.SignIn();
	Fx.bReachable = false;
	for (int32 Coins = 0; Coins < 3; ++Coins)
	{
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), Coins), nullptr);
	}
	Fx.bReachable = true;
	Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 3)));
	Fx.Fake->bDeferred = true;
	Fx.Commands->FlushPendingWrites(nullptr);
	TestEqual(TEXT("control: the oldest is on its way"), Fx.Fake->Requests.Num(), 1);
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 3), nullptr);
	while (Fx.Fake->DeliverNext())
	{
	}
	TestEqual(TEXT("each kept one is sent once"), Fx.Fake->Requests.Num(), 3);
	TestTrue(TEXT("the next oldest went instead"), FlockTestAt(Fx.Fake->Requests, 1).JsonBody.Contains(TEXT("\"coins\":2")));
	TestTrue(TEXT("and the new one is last"), Fx.Fake->LastRequest().JsonBody.Contains(TEXT("\"coins\":3")));
	Cleanup(Fx.Dir);
	return true;
}

// ── The queue survives the provider: a later run reloads and replays it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandQueuePersistsTest, "Flock.Command.Provider.QueueSurvivesRestartAndReplaysInOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandQueuePersistsTest::RunTest(const FString& Parameters)
{
	const FString Dir = TempRoot();
	{
		FFixture Fx(NoRetry(), Dir);
		Fx.SignIn();
		Fx.bReachable = false;
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
		Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("coins"), 2, nullptr);
		TestEqual(TEXT("both queued"), Fx.Commands->GetPendingWriteCount(), 2);
	}

	FFixture Fx(NoRetry(), Dir);
	Fx.SignIn();
	TestEqual(TEXT("queue reloaded from disk"), Fx.Commands->GetPendingWriteCount(), 2);

	Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(
		PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 2)));

	int32 Delivered = 0;
	Fx.Commands->FlushPendingWrites([&](TFlockResult<int32> R) { Delivered = R.Value; });

	TestEqual(TEXT("both replayed"), Delivered, 2);
	TestEqual(TEXT("queue drained"), Fx.Commands->GetPendingWriteCount(), 0);
	// Oldest first: the whole-bag write was queued before the single-field one.
	TestEqual(TEXT("two requests"), Fx.Fake->Requests.Num(), 2);
	TestTrue(TEXT("replayed in order"), FlockTestAt(Fx.Fake->Requests, 0).Url.Contains(TEXT("update_player_data"))
		&& FlockTestAt(Fx.Fake->Requests, 1).Url.Contains(TEXT("update_player_data_key")));

	Cleanup(Dir);
	return true;
}

// ── A save made while older ones are still queued queues behind them, so their replay cannot undo it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandOnlineSaveQueuesBehindTest, "Flock.Command.Provider.AnOnlineSaveQueuesBehindOlderOnes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandOnlineSaveQueuesBehindTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
	// Back online, and the older write has not been sent yet when the next save is made.
	Fx.bReachable = true;
	Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 2)));

	bool bAnswered = false;
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("coins"), 2, [&bAnswered](TFlockResult<FFlockPlayerData> R) { bAnswered = R.bSuccess; });

	TestTrue(TEXT("The save is answered"), bAnswered);
	TestEqual(TEXT("Both went out"), Fx.Fake->Requests.Num(), 2);
	TestTrue(TEXT("The older write first, so the newer value is the one the server keeps"),
		FlockTestAt(Fx.Fake->Requests, 0).Url.EndsWith(TEXT("update_player_data"))
		&& FlockTestAt(Fx.Fake->Requests, 1).Url.EndsWith(TEXT("update_player_data_key")));
	TestEqual(TEXT("Nothing left queued"), Fx.Commands->GetPendingWriteCount(), 0);

	Cleanup(Fx.Dir);
	return true;
}

// ── Saves made while an earlier one is still being sent, or waits to be sent again, go out after it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandSavesInOrderTest, "Flock.Command.Provider.SavesGoOutOneAtATime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandSavesInOrderTest::RunTest(const FString& Parameters)
{
	const FFlockHttpResponse Unavailable = FFlockFakeTransport::Status(503, TEXT(""));
	const FFlockHttpResponse Taken = FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 1));
	auto Save = [](FFixture& Fx, int32 Coins, TArray<FString>& Answers)
	{
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), Coins), [&Answers, Coins](TFlockResult<FFlockPlayerData> R)
		{
			Answers.Add(FString::Printf(TEXT("%d %s"), Coins, R.bSuccess ? TEXT("saved") : *UEnum::GetValueAsString(R.Error.Type)));
		});
	};
	auto Sent = [](const FFixture& Fx)
	{
		FString Order;
		for (const FFlockHttpRequest& Request : Fx.Fake->Requests)
		{
			for (int32 Coins = 1; Coins <= 9; ++Coins)
			{
				Order += Request.JsonBody.Contains(FString::Printf(TEXT("\"coins\":%d"), Coins)) ? FString::FromInt(Coins) : FString();
			}
		}
		return Order;
	};

	{
		FFixture Fx(WithRetries());
		Fx.SignIn();
		Fx.Fake->On(TEXT("game_command"), Unavailable);
		TArray<FString> Answers;
		Save(Fx, 1, Answers);
		Save(Fx, 2, Answers);
		Save(Fx, 3, Answers);
		TestEqual(TEXT("Only the first goes out while it waits to be sent again"), Sent(Fx), FString(TEXT("1")));
		Fx.Fake->On(TEXT("game_command"), Taken);
		FlockTestRetries::Pump();
		TestEqual(TEXT("In the order the game made them, the retry included"), Sent(Fx), FString(TEXT("1123")));
		TestEqual(TEXT("Each is answered once"), FString::Join(Answers, TEXT(", ")), FString(TEXT("1 saved, 2 saved, 3 saved")));
		Cleanup(Fx.Dir);
	}
	{
		FFixture Fx;
		Fx.SignIn();
		Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Status(422, TEXT("")));
		Fx.Fake->bDeferred = true;
		TArray<FString> Answers;
		Save(Fx, 1, Answers);
		Save(Fx, 2, Answers);
		Fx.Fake->On(TEXT("game_command"), Taken);
		Fx.Fake->DeliverNext();
		TestEqual(TEXT("A save after one that was refused is still sent"), Sent(Fx), FString(TEXT("12")));
		Fx.Fake->DeliverNext();
		TestEqual(TEXT("Both are answered"), Answers.Num(), 2);
		Cleanup(Fx.Dir);
	}
	{
		// The same player signs in again while their queued save waits to be sent again.
		FFixture Fx(WithRetries());
		Fx.SignIn();
		Fx.bReachable = false;
		TArray<FString> Answers;
		Save(Fx, 1, Answers);
		Fx.bReachable = true;
		Fx.Fake->On(TEXT("game_command"), Unavailable);
		Fx.Commands->FlushPendingWrites();
		Fx.Session->ClearTokens();
		Fx.SignIn();
		Fx.Fake->On(TEXT("game_command"), Taken);
		FlockTestRetries::Pump();
		TestEqual(TEXT("The queue is sent without another trigger"), Sent(Fx), FString(TEXT("11")));
		TestEqual(TEXT("And empty"), Fx.Commands->GetPendingWriteCount(), 0);
		Cleanup(Fx.Dir);
	}
	{
		// The queue is cleared while its save waits to be sent again, and the game saves.
		FFixture Fx(WithRetries());
		Fx.SignIn();
		Fx.bReachable = false;
		TArray<FString> Answers;
		Save(Fx, 1, Answers);
		Fx.bReachable = true;
		Fx.Fake->On(TEXT("game_command"), Unavailable);
		Fx.Commands->FlushPendingWrites();
		Fx.Commands->ClearPendingWrites();
		Save(Fx, 2, Answers);
		Fx.Fake->On(TEXT("game_command"), Taken);
		FlockTestRetries::Pump();
		TestEqual(TEXT("The new save goes out last"), Sent(Fx), FString(TEXT("112")));
		TestEqual(TEXT("And the queue is empty"), Fx.Commands->GetPendingWriteCount(), 0);
		Cleanup(Fx.Dir);
	}
	{
		// A save of one field, answered after a save of another was queued: a read sees both.
		FFixture Fx;
		Fx.SignIn();
		Fx.PrimePlayerCache();
		Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 500)));
		Fx.Fake->bDeferred = true;
		Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("coins"), 500, nullptr);
		Fx.bReachable = false;
		Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("level"), 2, nullptr);
		Fx.Fake->DeliverNext();
		FFlockPlayerData Row;
		int32 Level = 0;
		TestTrue(TEXT("The row is cached"), Fx.Players->TryGetCachedRow(TEXT("pd-1"), Row));
		TestTrue(TEXT("The queued save shows"), Row.Data.TryGetInt(TEXT("Level"), Level) && Level == 2);
		TestEqual(TEXT("And so does the older one's answer"), Fx.CachedCoins(), 500);
		Cleanup(Fx.Dir);
	}
	{
		// Two saves are queued, the first is taken and the second is not yet: a read still sees the second.
		FFixture Fx;
		Fx.SignIn();
		Fx.PrimePlayerCache();
		Fx.bReachable = false;
		TArray<FString> Answers;
		Save(Fx, 1, Answers);
		Save(Fx, 2, Answers);
		Fx.bReachable = true;
		Fx.Fake->On(TEXT("game_command"), Taken);
		Fx.Fake->bDeferred = true;
		Fx.Commands->FlushPendingWrites();
		Fx.Fake->DeliverNext();
		TestEqual(TEXT("Precondition: one is left"), Fx.Commands->GetPendingWriteCount(), 1);
		TestEqual(TEXT("The save still queued shows"), Fx.CachedCoins(), 2);
		Cleanup(Fx.Dir);
	}
	{
		// A grant refused for a moment (429), then the player changes before it is sent again.
		FFixture Fx(WithRetries());
		Fx.SignIn(TEXT("player-a"));
		Fx.PrimePlayerCache();
		Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Status(429, TEXT("")));
		int32 Answers = 0;
		Fx.Commands->AddGameFunds(TEXT("coins"), 5, TEXT("tmpl-1"), [&Answers](TFlockResult<FFlockPlayerData> R) { Answers += R.bSuccess ? 100 : 1; });
		TestEqual(TEXT("Precondition: the grant was sent once"), Fx.Fake->CountTo(TEXT("game_command")), 1);
		Fx.Session->ClearTokens();
		Fx.SignIn(TEXT("player-b"));
		FlockTestRetries::Pump();
		TestEqual(TEXT("A grant is not sent again as the next player"), Fx.Fake->CountTo(TEXT("game_command")), 1);
		TestEqual(TEXT("And fails once"), Answers, 1);
		Cleanup(Fx.Dir);
	}
	for (const bool bGrant : { true, false })
	{
		// The player changes while the row to write to is read.
		FFixture Fx;
		Fx.SignIn(TEXT("player-a"));
		Fx.Fake->On(TEXT("game_command"), Taken);
		Fx.Fake->On(TEXT("player_template"), FFlockFakeTransport::Ok(Enveloped(FString::Printf(TEXT("[%s,%s]"),
			*TemplateObj(TEXT("tmpl-1"), TEXT("a"), TEXT("achievement")), *TemplateObj(TEXT("tmpl-2"), TEXT("c"), TEXT("currency"))))));
		Fx.Fake->On(TEXT("v1/player_data"), FFlockFakeTransport::Ok(FString::Printf(TEXT("{\"items\":[%s,%s],\"total\":2,\"page\":1,\"limit\":100}"),
			*PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 1), *PlayerDataObj(TEXT("pd-2"), TEXT("tmpl-2"), TEXT("player-a"), 1))));
		Fx.Fake->bDeferred = true;
		TArray<EFlockErrorType> Failures;
		const auto Done = [&Failures](TFlockResult<FFlockPlayerData> R) { Failures.Add(R.bSuccess ? EFlockErrorType::None : R.Error.Type); };
		if (bGrant)
		{
			Fx.Commands->AddGameFunds(TEXT("coins"), 5, Done);
		}
		else
		{
			Fx.Commands->UnlockAchievement(TEXT("FirstWin"), Done);
		}
		TestTrue(TEXT("Precondition: a read is on its way"), Fx.Fake->Requests.Num() > 0);
		Fx.Session->ClearTokens();
		Fx.SignIn(TEXT("player-b"));
		Fx.Fake->bDeferred = false;
		Fx.Fake->FlushPending();
		TestEqual(TEXT("Nothing is sent as the next player"), Fx.Fake->CountTo(TEXT("game_command")), 0);
		TestTrue(TEXT("And the call says its sign-in ended"), Failures.Num() == 1 && Failures[0] == EFlockErrorType::Cancelled);
		Cleanup(Fx.Dir);
	}
	for (const bool bWaitsToBeSentAgain : { true, false })
	{
		FFixture Fx(WithRetries());
		Fx.SignIn(TEXT("player-a"));
		Fx.Fake->On(TEXT("game_command"), bWaitsToBeSentAgain ? Unavailable : Taken);
		Fx.Fake->bDeferred = !bWaitsToBeSentAgain;
		TArray<FString> Answers;
		Save(Fx, 1, Answers);
		Save(Fx, 2, Answers);
		Fx.Session->ClearTokens();
		Fx.SignIn(TEXT("player-b"));
		Fx.Fake->bDeferred = false;
		Fx.Fake->On(TEXT("game_command"), Taken);
		Save(Fx, 9, Answers);
		TestEqual(TEXT("The next player's save does not wait for the last player's"), Sent(Fx), FString(TEXT("19")));
		Fx.Fake->FlushPending();
		FlockTestRetries::Pump();
		TestEqual(TEXT("Nothing more of the last player's goes out as the next one"), Sent(Fx), FString(TEXT("19")));
		TestEqual(TEXT("And each call is answered"), Answers.Num(), 3);
		Cleanup(Fx.Dir);
	}
	{
		FFixture Fx;
		Fx.SignIn();
		Fx.Fake->On(TEXT("game_command"), Taken);
		Fx.Fake->bDeferred = true;
		TArray<FString> Answers;
		for (int32 Index = 0; Index < 3000; ++Index)
		{
			Save(Fx, 1, Answers);
		}
		Fx.Session->ClearTokens();
		Fx.Fake->FlushPending();
		TestEqual(TEXT("Many saves waiting at a sign-out are all answered"), Answers.Num(), 3000);
		TestEqual(TEXT("And none is sent"), Fx.Fake->Requests.Num(), 1);
		Cleanup(Fx.Dir);
	}
	{
		FFixture Fx(WithRetries());
		Fx.SignIn(TEXT("player-a"));
		Fx.bReachable = false;
		TArray<FString> Answers;
		Save(Fx, 1, Answers);
		Fx.bReachable = true;
		Fx.Fake->On(TEXT("game_command"), Unavailable);
		Fx.Commands->FlushPendingWrites();
		TestEqual(TEXT("Precondition: the queued save was sent once"), Sent(Fx), FString(TEXT("1")));
		Fx.Session->ClearTokens();
		Fx.SignIn(TEXT("player-b"));
		FlockTestRetries::Pump();
		TestEqual(TEXT("A queued save waiting to be sent again is not sent as the next player"), Sent(Fx), FString(TEXT("1")));
		Fx.Session->ClearTokens();
		Fx.SignIn(TEXT("player-a"));
		TestEqual(TEXT("And stays queued for its own"), Fx.Commands->GetPendingWriteCount(), 1);
		Cleanup(Fx.Dir);
	}
	{
		FFixture Fx;
		Fx.SignIn();
		Fx.Fake->On(TEXT("game_command"), Taken);
		Fx.Fake->bDeferred = true;
		TArray<FString> Answers;
		Save(Fx, 1, Answers);
		Save(Fx, 2, Answers);
		Fx.bReachable = false;
		Fx.Fake->DeliverNext();
		TestEqual(TEXT("The connection dropped meanwhile: the waiting save is queued"), Fx.Commands->GetPendingWriteCount(), 1);
		TestEqual(TEXT("And not sent"), Sent(Fx), FString(TEXT("1")));
		Cleanup(Fx.Dir);
	}
	{
		FFixture Fx;
		Fx.SignIn();
		Fx.PrimePlayerCache();
		Fx.Fake->On(TEXT("game_command"), Taken);
		const int32 Reads = Fx.Fake->Requests.Num();
		Fx.Fake->bDeferred = true;
		TArray<FString> Answers;
		Save(Fx, 1, Answers);
		Save(Fx, 2, Answers);
		TestEqual(TEXT("Precondition: online, the second waits its turn"), Fx.Commands->GetPendingWriteCount(), 0);
		Fx.bReachable = false;
		Save(Fx, 3, Answers);
		TestEqual(TEXT("A save made offline is queued at once, after the one that waited"), FString::Join(Answers, TEXT(", ")), FString(TEXT("2 saved, 3 saved")));
		{
			FFixture Relaunched(NoRetry(), Fx.Dir);
			Relaunched.SignIn();
			TestEqual(TEXT("Both are on the device"), Relaunched.Commands->GetPendingWriteCount(), 2);
		}
		Fx.bReachable = true;
		Fx.Commands->FlushPendingWrites();
		Save(Fx, 4, Answers);
		TestEqual(TEXT("The queue waits for the save still being sent"), Fx.Fake->Requests.Num() - Reads, 1);
		TestEqual(TEXT("The newest save is what a read sees"), Fx.CachedCoins(), 4);
		Fx.Fake->DeliverNext();
		TestEqual(TEXT("Its answer does not hide the newer ones"), Fx.CachedCoins(), 4);
		Fx.Fake->bDeferred = false;
		Fx.Fake->FlushPending();
		TestEqual(TEXT("All go out in the order they were made"), Sent(Fx), FString(TEXT("1234")));
		TestEqual(TEXT("Nothing is left queued"), Fx.Commands->GetPendingWriteCount(), 0);
		TestEqual(TEXT("Each is answered once"), Answers.Num(), 4);
		Cleanup(Fx.Dir);
	}
	{
		FFixture Fx;
		Fx.SignIn();
		Fx.Fake->On(TEXT("game_command"), Taken);
		Fx.Fake->bDeferred = true;
		TArray<FString> Answers;
		Save(Fx, 1, Answers);
		Save(Fx, 2, Answers);
		Fx.Commands->Initialize();
		Fx.bReachable = false;
		Fx.Commands->GetPumpForTesting().TickForTesting(0.1f);
		TestEqual(TEXT("A waiting save is on the device as soon as the connection drops"), Fx.Commands->GetPendingWriteCount(), 1);
		TestEqual(TEXT("While the first is still being sent"), Answers.Num(), 1);
		Cleanup(Fx.Dir);
	}
	return true;
}

// ── A player-data write reports the leaderboards that turned its score away, and the cached row never keeps them ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandLeaderboardRefusalsTest, "Flock.Command.Provider.AWriteReportsTheLeaderboardsThatRefusedIt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandLeaderboardRefusalsTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.PrimePlayerCache();
	const FString Row = PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 9000);
	const FString Refused = Row.LeftChop(1) + TEXT(",\"leaderboard_refusals\":[")
		TEXT("{\"leaderboard_id\":\"lb-1\",\"leaderboard_name\":\"Daily\",\"reason\":\"gain_limit\",\"retryable\":true,\"retry_after_seconds\":120},")
		TEXT("{\"leaderboard_id\":\"lb-2\",\"leaderboard_name\":\"AllTime\",\"reason\":\"score_bounds\",\"retryable\":false,\"retry_after_seconds\":null}]}");
	Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(Refused));

	FFlockPlayerData Written;
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("coins"), 9000, [&Written](TFlockResult<FFlockPlayerData> R) { Written = R.Value; });

	if (TestEqual(TEXT("Both refusals are reported"), Written.LeaderboardRefusals.Num(), 2))
	{
		const FFlockLeaderboardRefusal& Daily = FlockTestAt(Written.LeaderboardRefusals, 0);
		TestEqualSensitive(TEXT("By the board's name"), Daily.LeaderboardName, FString(TEXT("Daily")));
		TestEqualSensitive(TEXT("And id"), Daily.LeaderboardId, FString(TEXT("lb-1")));
		TestEqualSensitive(TEXT("With the reason as the server spelled it"), Daily.Reason, FString(FlockLeaderboardRefusalReasons::GainLimit));
		TestTrue(TEXT("Retryable"), Daily.Retryable);
		TestEqual(TEXT("In two minutes"), Daily.RetryAfterSeconds, 120);
		const FFlockLeaderboardRefusal& AllTime = FlockTestAt(Written.LeaderboardRefusals, 1);
		TestEqualSensitive(TEXT("The other's reason"), AllTime.Reason, FString(FlockLeaderboardRefusalReasons::ScoreBounds));
		TestFalse(TEXT("Never retryable"), AllTime.Retryable);
		TestEqual(TEXT("With no wait to give"), AllTime.RetryAfterSeconds, -1);
	}
	FFlockPlayerData Cached;
	TestTrue(TEXT("Precondition: the row is cached"), Fx.Players->TryGetCachedRow(TEXT("pd-1"), Cached));
	TestEqual(TEXT("The cached row keeps the write, not its refusals"), Cached.LeaderboardRefusals.Num(), 0);
	Cleanup(Fx.Dir);
	return true;
}

// ── A flush stops once its player signs out: the command routes take no token, so nothing else would stop it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFlushStopsAtSignOutTest, "Flock.Command.Provider.AFlushStopsWhenItsPlayerSignsOut",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFlushStopsAtSignOutTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("coins"), 2, nullptr);
	Fx.bReachable = true;
	Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 2)));
	Fx.Fake->bDeferred = true;

	Fx.Commands->FlushPendingWrites();
	TestEqual(TEXT("Precondition: the first write is on its way"), Fx.Fake->Requests.Num(), 1);
	Fx.Session->ClearTokens();
	Fx.Fake->FlushPending();
	Fx.Fake->FlushPending();
	TestEqual(TEXT("The second is not sent after the player signed out"), Fx.Fake->Requests.Num(), 1);

	// It waits for that player's next sign-in.
	Fx.Fake->bDeferred = false;
	Fx.SignIn();
	Fx.Commands->FlushPendingWrites();
	TestEqual(TEXT("And goes when they sign in again"), Fx.Fake->Requests.Num(), 2);
	TestTrue(TEXT("It is the second write"), FlockTestAt(Fx.Fake->Requests, 1).Url.EndsWith(TEXT("update_player_data_key")));

	Cleanup(Fx.Dir);
	return true;
}

// ── A transient failure halts the flush with the queue intact; a permanent one drops that entry and evicts ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFlushHaltTest, "Flock.Command.Provider.FlushHaltsOnTransientKeepingOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFlushHaltTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("coins"), 2, nullptr);
	Fx.bReachable = true;

	Fx.Fake->On(TEXT("game_command/update_player_data"), FFlockFakeTransport::Status(503, TEXT("{}")));

	int32 Delivered = -1;
	Fx.Commands->FlushPendingWrites([&](TFlockResult<int32> R) { Delivered = R.Value; });

	TestEqual(TEXT("nothing delivered"), Delivered, 0);
	TestEqual(TEXT("both still queued"), Fx.Commands->GetPendingWriteCount(), 2);
	// The head failed, so the flush stopped there rather than reordering by skipping it.
	TestEqual(TEXT("only the head was attempted"), Fx.Fake->Requests.Num(), 1);

	Cleanup(Fx.Dir);
	return true;
}

// ── An answer of {} (a proxy's) does not say the write was saved: it stays queued, and funds are never sent twice for it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandEmptyAnswerTest, "Flock.Command.Provider.AnEmptyAnswerIsNotASavedWrite",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandEmptyAnswerTest::RunTest(const FString& Parameters)
{
	FFixture Fx(WithRetries());
	Fx.SignIn();
	Fx.PrimePlayerCache();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 250), nullptr);
	Fx.bReachable = true;
	Fx.Fake->On(TEXT("game_command/update_player_data"), FFlockFakeTransport::Ok(TEXT("{}")));
	Fx.Commands->FlushPendingWrites(nullptr);
	FlockTestRetries::Pump();
	TestEqual(TEXT("still queued"), Fx.Commands->GetPendingWriteCount(), 1);
	TestEqual(TEXT("asked again, as it is safe to"), Fx.Fake->CountTo(TEXT("update_player_data")), 3);

	Fx.Fake->On(TEXT("game_command/update_player_data"), FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 250)));
	Fx.Commands->FlushPendingWrites(nullptr);
	TestEqual(TEXT("delivered once the server answers"), Fx.Commands->GetPendingWriteCount(), 0);

	for (const TCHAR* Nothing : { TEXT("{}"), TEXT("") })
	{
		Fx.Fake->Requests.Reset();
		Fx.Fake->On(TEXT("game_command/add_game_funds"), FFlockFakeTransport::Ok(Nothing));
		TFlockResult<FFlockPlayerData> Funds;
		Fx.Commands->AddGameFunds(TEXT("coins"), 250, TEXT("tmpl-1"), [&Funds](TFlockResult<FFlockPlayerData> R) { Funds = R; });
		FlockTestRetries::Pump();
		TestEqual(FString::Printf(TEXT("funds answered '%s': sent once"), Nothing), Fx.Fake->CountTo(TEXT("add_game_funds")), 1);
		TestFalse(FString::Printf(TEXT("funds answered '%s': not a success"), Nothing), Funds.bSuccess);
		TestTrue(FString::Printf(TEXT("funds answered '%s': the outcome is unknown"), Nothing), Funds.Error.bOutcomeUnknown);
	}
	Cleanup(Fx.Dir);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFlushDropTest, "Flock.Command.Provider.FlushDropsRejectedWriteAndEvictsOptimisticRow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFlushDropTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.PrimePlayerCache();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 250), nullptr);
	TestEqual(TEXT("optimistic value cached"), Fx.CachedCoins(), 250);
	Fx.bReachable = true;

	// 422: the server has authoritatively rejected it, so replaying can only fail again.
	Fx.Fake->On(TEXT("game_command/update_player_data"), FFlockFakeTransport::Status(422, TEXT("{}")));

	int32 Delivered = -1;
	Fx.Commands->FlushPendingWrites([&](TFlockResult<int32> R) { Delivered = R.Value; });

	TestEqual(TEXT("nothing delivered"), Delivered, 0);
	TestEqual(TEXT("rejected entry dropped, not stuck at the head"), Fx.Commands->GetPendingWriteCount(), 0);
	// The optimistic value was never accepted, so the row is evicted rather than left lying about state.
	TestEqual(TEXT("optimistic row evicted"), Fx.CachedCoins(), -1);

	Cleanup(Fx.Dir);
	return true;
}

// ── An auth failure is recoverable by signing in again, so the write stays queued rather than being dropped ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFlushAuthTest, "Flock.Command.Provider.FlushKeepsWriteQueuedOnAuthFailure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFlushAuthTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
	Fx.bReachable = true;

	Fx.Fake->On(TEXT("game_command/update_player_data"), FFlockFakeTransport::Status(401, TEXT("{}")));
	Fx.Fake->On(TEXT("player/token/refresh"), FFlockFakeTransport::Status(401, TEXT("{}")));

	int32 Delivered = -1;
	Fx.Commands->FlushPendingWrites([&](TFlockResult<int32> R) { Delivered = R.Value; });

	TestEqual(TEXT("nothing delivered"), Delivered, 0);
	// A rejected token can end the session, which swaps the active queue to the signed-out one. The write is
	// kept under the player it belongs to, so signing back in is what must bring it back — not a live count.
	Fx.SignIn(TEXT("player-a"));
	TestEqual(TEXT("write kept for the next sign-in"), Fx.Commands->GetPendingWriteCount(), 1);

	Cleanup(Fx.Dir);
	return true;
}

// ── A response the SDK cannot parse is not the backend's answer: keep the write, don't wedge the queue ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFlushUnparseableTest, "Flock.Command.Provider.FlushKeepsWriteQueuedOnUnparseableResponse",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFlushUnparseableTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.PrimePlayerCache();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 250), nullptr);
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("coins"), 300, nullptr);
	Fx.bReachable = true;

	// A captive portal: HTTP 200, and an HTML login page where the row should be. This is the shape that
	// makes both obvious readings of the classifier wrong — the error carries status 200, so "is it a
	// permanent 4xx?" says no and the queue stalls forever; and it is a Serialization type, so "unparseable
	// means permanent" throws away a write the server never saw. Neither. It stays queued.
	Fx.Fake->On(TEXT("game_command/update_player_data"),
		FFlockFakeTransport::Ok(TEXT("<html><body>Sign in to the hotel wifi</body></html>")));

	int32 Delivered = -1;
	Fx.Commands->FlushPendingWrites([&](TFlockResult<int32> R) { Delivered = R.Value; });

	TestEqual(TEXT("nothing delivered"), Delivered, 0);
	TestEqual(TEXT("both writes kept"), Fx.Commands->GetPendingWriteCount(), 2);
	TestEqual(TEXT("the flush halted at the head rather than reordering"), Fx.Fake->CountTo(TEXT("game_command/")), 1);
	// The player's change is still showing, because nothing has told us it was refused.
	TestEqual(TEXT("optimistic value survives"), Fx.CachedCoins(), 300);

	// And once the network is honest again it delivers — the stall was a pause, not a loss.
	Fx.Fake->On(TEXT("game_command/update_player_data"),
		FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 300)));
	Fx.Fake->On(TEXT("game_command/update_player_data_key"),
		FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 300)));
	Fx.Commands->FlushPendingWrites([&](TFlockResult<int32> R) { Delivered = R.Value; });
	TestEqual(TEXT("both delivered once the response parses"), Delivered, 2);
	TestEqual(TEXT("queue drained"), Fx.Commands->GetPendingWriteCount(), 0);

	Cleanup(Fx.Dir);
	return true;
}

// ── The attempt cap is what makes "keep it queued" safe: no verdict can hold the queue indefinitely ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFlushAttemptCapTest, "Flock.Command.Provider.FlushDropsWriteAfterAttemptCap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFlushAttemptCapTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.PrimePlayerCache();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 250), nullptr);
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("coins"), 300, nullptr);
	Fx.bReachable = true;

	// Both command routes, most specific first. The fake picks the longest match so order does not decide,
	// but registering the narrower one explicitly keeps the intent visible: `update_player_data` is a strict
	// prefix of `update_player_data_key`, and a test that relies on one shadowing the other is asserting
	// against its own fixture.
	Fx.Fake->On(TEXT("game_command/update_player_data_key"),
		FFlockFakeTransport::Ok(TEXT("<html>captive portal</html>")));
	Fx.Fake->On(TEXT("game_command/update_player_data"),
		FFlockFakeTransport::Ok(TEXT("<html>captive portal</html>")));

	// The head never becomes deliverable. Every flush spends one attempt against it, and the write behind
	// it is blocked the whole time — which is the harm the cap exists to bound.
	for (int32 Flush = 0; Flush < FFlockCommandProvider::MaxReplayAttempts - 1; ++Flush)
	{
		Fx.Commands->FlushPendingWrites(nullptr);
	}
	TestEqual(TEXT("still queued one attempt short of the cap"), Fx.Commands->GetPendingWriteCount(), 2);

	// The attempt that reaches the cap drops the head and lets the queue move again.
	Fx.Commands->FlushPendingWrites(nullptr);
	TestEqual(TEXT("undeliverable head dropped at the cap"), Fx.Commands->GetPendingWriteCount(), 1);

	Cleanup(Fx.Dir);
	return true;
}

// ── The attempt count is queue state, so it has to survive the relaunch the queue itself survives ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandAttemptsPersistTest, "Flock.Command.Provider.AttemptCountSurvivesRestart",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandAttemptsPersistTest::RunTest(const FString& Parameters)
{
	FString Dir;
	{
		FFixture Fx;
		Dir = Fx.Dir;
		Fx.SignIn();
		Fx.bReachable = false;
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 250), nullptr);
		Fx.bReachable = true;
		Fx.Fake->On(TEXT("game_command/update_player_data"), FFlockFakeTransport::Ok(TEXT("<html/>")));
		for (int32 Flush = 0; Flush < FFlockCommandProvider::MaxReplayAttempts - 1; ++Flush)
		{
			Fx.Commands->FlushPendingWrites(nullptr);
		}
		TestEqual(TEXT("still queued before the restart"), Fx.Commands->GetPendingWriteCount(), 1);
	}

	// A fresh provider over the same store. If attempts reset here the cap bounds nothing at all: an app
	// relaunched more often than the cap would carry the wedge forever, which is the case that matters —
	// a persisted queue is exactly the one that can outlive the process.
	FFixture Restarted(NoRetry(), Dir);
	Restarted.SignIn();
	Restarted.Fake->On(TEXT("game_command/update_player_data"), FFlockFakeTransport::Ok(TEXT("<html/>")));
	TestEqual(TEXT("queue restored"), Restarted.Commands->GetPendingWriteCount(), 1);

	Restarted.Commands->FlushPendingWrites(nullptr);
	TestEqual(TEXT("one more attempt reaches the cap carried across the restart"),
		Restarted.Commands->GetPendingWriteCount(), 0);

	Cleanup(Dir);
	return true;
}

// ── An outage must not spend the drop budget: a server that never answered has not rejected anything ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandOfflineNoBudgetTest, "Flock.Command.Provider.ConnectionFailuresDoNotSpendAttempts",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandOfflineNoBudgetTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.PrimePlayerCache();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 250), nullptr);
	Fx.bReachable = true;

	// The network is down but the probe says go — exactly what happens in production, because the offline
	// latch self-expires every 30 seconds and a flush fires on the rising edge. A player who leaves the game
	// open on a plane generates one of these every half-minute.
	Fx.Fake->On(TEXT("game_command/update_player_data_key"), FFlockFakeTransport::Offline());
	Fx.Fake->On(TEXT("game_command/update_player_data"), FFlockFakeTransport::Offline());

	// Far past the cap. If a connection failure counted, the write would be long gone.
	for (int32 Flush = 0; Flush < FFlockCommandProvider::MaxReplayAttempts * 2; ++Flush)
	{
		Fx.Commands->FlushPendingWrites(nullptr);
	}
	TestEqual(TEXT("an outage never discards the write, however long it lasts"),
		Fx.Commands->GetPendingWriteCount(), 1);
	TestEqual(TEXT("and the optimistic value is still showing"), Fx.CachedCoins(), 250);

	// Nor does a refused API key, which the server checks before it reads the write.
	const FFlockHttpResponse WrongKey = FFlockFakeTransport::Status(401, TEXT("{\"detail\":{\"code\":\"game.invalid_api_key\",\"message\":\"Invalid API Key\"}}"));
	Fx.Fake->On(TEXT("game_command/update_player_data_key"), WrongKey);
	Fx.Fake->On(TEXT("game_command/update_player_data"), WrongKey);
	for (int32 Flush = 0; Flush < FFlockCommandProvider::MaxReplayAttempts * 2; ++Flush)
	{
		Fx.Commands->FlushPendingWrites(nullptr);
	}
	TestEqual(TEXT("a wrong API key never discards the write"), Fx.Commands->GetPendingWriteCount(), 1);

	// Nor does another game's version, checked in the same place.
	const FFlockHttpResponse WrongVersion = FFlockFakeTransport::Coded(404, TEXT("game_version.game_version_not_found"));
	Fx.Fake->On(TEXT("game_command/update_player_data_key"), WrongVersion);
	Fx.Fake->On(TEXT("game_command/update_player_data"), WrongVersion);
	for (int32 Flush = 0; Flush < FFlockCommandProvider::MaxReplayAttempts * 2; ++Flush)
	{
		Fx.Commands->FlushPendingWrites(nullptr);
	}
	TestEqual(TEXT("another game's version never discards the write"), Fx.Commands->GetPendingWriteCount(), 1);

	// And it still delivers the moment the network is honest again.
	Fx.Fake->On(TEXT("game_command/update_player_data"),
		FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 250)));
	int32 Delivered = -1;
	Fx.Commands->FlushPendingWrites([&](TFlockResult<int32> R) { Delivered = R.Value; });
	TestEqual(TEXT("delivered on reconnect"), Delivered, 1);
	TestEqual(TEXT("queue drained"), Fx.Commands->GetPendingWriteCount(), 0);

	Cleanup(Fx.Dir);
	return true;
}

// ── A replay must never continue under a different player's bearer ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandPlayerSwitchMidFlightTest, "Flock.Command.Provider.FlushAbandonedOnPlayerSwitchMidFlight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandPlayerSwitchMidFlightTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn(TEXT("player-a"));
	Fx.PrimePlayerCache(TEXT("player-a"));
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("coins"), 2, nullptr);
	Fx.bReachable = true;

	// Hold the first completion so the player can change while a replay is in flight. Nothing on the
	// sign-out/sign-in path reloads the queue — Logout() does not touch this provider, and the sign-in flush
	// trigger returns early while a flush is running — so the head still matches and only the *player* has
	// changed. Continuing here would post player A's second write with player B's bearer.
	Fx.Fake->On(TEXT("game_command/update_player_data_key"),
		FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 2)));
	Fx.Fake->On(TEXT("game_command/update_player_data"),
		FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 1)));
	Fx.Fake->bDeferred = true;
	Fx.Commands->FlushPendingWrites(nullptr);
	const int32 SentBeforeSwitch = Fx.Fake->CountTo(TEXT("game_command/"));
	TestEqual(TEXT("one write is in flight"), SentBeforeSwitch, 1);

	Fx.SignIn(TEXT("player-b"));
	Fx.Fake->bDeferred = false;
	Fx.Fake->FlushPending();

	TestEqual(TEXT("the flush stopped rather than replaying under the new player"),
		Fx.Fake->CountTo(TEXT("game_command/")), SentBeforeSwitch);

	// Player A's writes are intact under their own queue, waiting for them to sign back in.
	Fx.SignIn(TEXT("player-a"));
	TestEqual(TEXT("both of player A's writes survive"), Fx.Commands->GetPendingWriteCount(), 2);

	Cleanup(Fx.Dir);
	return true;
}

// ── A 403 only ends a write when this backend said so; a bare one is an intermediary ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFlushForbiddenTest, "Flock.Command.Provider.FlushDropsOnlyBackendCodedForbidden",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFlushForbiddenTest::RunTest(const FString& Parameters)
{
	// A bare 403 — no coded body. A proxy, WAF or corporate gateway answers like this, and none of them
	// consulted the backend. Dropping the write here loses a change on an intermediary's say-so.
	{
		FFixture Fx;
		Fx.SignIn();
		Fx.bReachable = false;
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
		Fx.bReachable = true;
		Fx.Fake->On(TEXT("game_command/update_player_data"),
			FFlockFakeTransport::Status(403, TEXT("<html>Blocked by network policy</html>")));
		Fx.Fake->On(TEXT("player/token/refresh"), FFlockFakeTransport::Status(401, TEXT("{}")));

		Fx.Commands->FlushPendingWrites(nullptr);
		// A rejected refresh can end the session, which swaps the active queue to the signed-out one — so
		// the count is read back under the player the write belongs to, as the auth test does.
		Fx.SignIn(TEXT("player-a"));
		TestEqual(TEXT("a bare 403 keeps the write"), Fx.Commands->GetPendingWriteCount(), 1);
		Cleanup(Fx.Dir);
	}

	// A coded 403 is this backend refusing the write. That is an answer, so the write goes.
	{
		FFixture Fx;
		Fx.SignIn();
		Fx.bReachable = false;
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
		Fx.bReachable = true;
		Fx.Fake->On(TEXT("game_command/update_player_data"),
			FFlockFakeTransport::Coded(403, TEXT("game_command.forbidden")));
		Fx.Fake->On(TEXT("player/token/refresh"), FFlockFakeTransport::Status(401, TEXT("{}")));

		Fx.Commands->FlushPendingWrites(nullptr);
		Fx.SignIn(TEXT("player-a"));
		TestEqual(TEXT("a coded 403 drops the write"), Fx.Commands->GetPendingWriteCount(), 0);
		Cleanup(Fx.Dir);
	}
	return true;
}

// ── A queue belongs to one player: signing in as someone else must not replay their writes ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandQueueScopeTest, "Flock.Command.Provider.QueueIsPlayerScoped",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandQueueScopeTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn(TEXT("player-a"));
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
	TestEqual(TEXT("queued for player-a"), Fx.Commands->GetPendingWriteCount(), 1);

	Fx.SignIn(TEXT("player-b"));
	TestEqual(TEXT("player-b starts empty"), Fx.Commands->GetPendingWriteCount(), 0);

	Fx.SignIn(TEXT("player-a"));
	TestEqual(TEXT("player-a's write is still theirs"), Fx.Commands->GetPendingWriteCount(), 1);

	Cleanup(Fx.Dir);
	return true;
}

// ── Two flushes can't run at once and post the same command twice ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFlushSingleFlightTest, "Flock.Command.Provider.FlushIsSingleFlight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFlushSingleFlightTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
	Fx.bReachable = true;

	Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(
		PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 1)));

	// Re-entering from inside the first flush's own completion is the sharpest version of the race.
	int32 Reentrant = -1;
	Fx.Commands->FlushPendingWrites([&](TFlockResult<int32> R)
	{
		Fx.Commands->FlushPendingWrites([&](TFlockResult<int32> Inner) { Reentrant = Inner.Value; });
	});

	TestEqual(TEXT("re-entrant flush delivered nothing"), Reentrant, 0);
	TestEqual(TEXT("posted exactly once"), Fx.Fake->CountTo(TEXT("game_command")), 1);

	Cleanup(Fx.Dir);
	return true;
}

// ── The pump's own triggers replay the queue: returning to the foreground, and connectivity coming back ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandAutoFlushTest, "Flock.Command.Provider.PumpTriggersAutoFlush",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandAutoFlushTest::RunTest(const FString& Parameters)
{
	{
		// Foreground: queue offline, come back online, then raise background->foreground.
		FFixture Fx;
		Fx.SignIn();
		Fx.bReachable = false;
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
		Fx.Commands->Initialize();
		Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(
			PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 1)));

		Fx.bReachable = true;
		Fx.Commands->GetPumpForTesting().SetBackgroundedForTesting(true);
		TestEqual(TEXT("backgrounding alone sends nothing"), Fx.Fake->CountTo(TEXT("game_command")), 0);
		Fx.Commands->GetPumpForTesting().SetBackgroundedForTesting(false);
		TestEqual(TEXT("returning to the foreground replayed it"), Fx.Commands->GetPendingWriteCount(), 0);
		Cleanup(Fx.Dir);
	}

	{
		// Reconnect: Initialize while offline so the pump's baseline is "unreachable", then flip and tick.
		FFixture Fx;
		Fx.SignIn();
		Fx.bReachable = false;
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
		Fx.Commands->Initialize();
		Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(
			PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 1)));

		Fx.Commands->GetPumpForTesting().TickForTesting(0.1f);
		TestEqual(TEXT("still offline, still queued"), Fx.Commands->GetPendingWriteCount(), 1);

		Fx.bReachable = true;
		Fx.Commands->GetPumpForTesting().TickForTesting(0.1f);
		TestEqual(TEXT("the offline->online edge replayed it"), Fx.Commands->GetPendingWriteCount(), 0);

		// The edge fires once, not on every subsequent tick.
		Fx.Commands->GetPumpForTesting().TickForTesting(0.1f);
		TestEqual(TEXT("no repeat send"), Fx.Fake->CountTo(TEXT("game_command")), 1);
		Cleanup(Fx.Dir);
	}

	return true;
}

// ── Unlocking an achievement resolves the "achievement"-tagged row, so no id is passed in ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandUnlockTest, "Flock.Command.Provider.UnlockAchievementResolvesTaggedRow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandUnlockTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();
	Fx.Fake->On(TEXT("game_command/unlock_achievement"), FFlockFakeTransport::Ok(
		PlayerDataObj(TEXT("pd-2"), TEXT("tmpl-2"), TEXT("player-a"), 0)));
	Fx.Fake->On(TEXT("player_template"), FFlockFakeTransport::Ok(
		Enveloped(FString::Printf(TEXT("[%s]"), *TemplateObj(TEXT("tmpl-2"), TEXT("Trophies"), TEXT("achievement"))))));
	Fx.Fake->On(TEXT("v1/player_data"), FFlockFakeTransport::Ok(
		OnePage(PlayerDataObj(TEXT("pd-2"), TEXT("tmpl-2"), TEXT("player-a"), 0))));

	bool bDone = false;
	Fx.Commands->UnlockAchievement(TEXT("first_blood"), [&](TFlockResult<FFlockPlayerData> R) { bDone = R.bSuccess; });

	TestTrue(TEXT("unlock succeeds"), bDone);
	const FString Body = Fx.LastBodyTo(TEXT("game_command/unlock_achievement"));
	TestTrue(TEXT("row resolved from the tag"), Body.Contains(TEXT("\"player_data_id\":\"pd-2\""), ESearchCase::CaseSensitive));
	TestTrue(TEXT("achievement name sent"), Body.Contains(TEXT("\"achievement_name\":\"first_blood\""), ESearchCase::CaseSensitive));

	Cleanup(Fx.Dir);
	return true;
}

// ── Guards: an empty required argument fails as Validation without touching the network ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandGuardTest, "Flock.Command.Provider.EmptyArgumentsFailAsValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandGuardTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn();

	EFlockErrorType NoRow = EFlockErrorType::None;
	Fx.Commands->UpdatePlayerData(FString(), FFlockCommandData().Set(TEXT("coins"), 1),
		[&](TFlockResult<FFlockPlayerData> R) { NoRow = R.Error.Type; });
	TestEqual(TEXT("missing row id"), NoRow, EFlockErrorType::Validation);

	EFlockErrorType NoKey = EFlockErrorType::None;
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), FString(), 1,
		[&](TFlockResult<FFlockPlayerData> R) { NoKey = R.Error.Type; });
	TestEqual(TEXT("missing key"), NoKey, EFlockErrorType::Validation);

	EFlockErrorType NoCurrency = EFlockErrorType::None;
	Fx.Commands->AddGameFunds(FString(), 1, TEXT("tmpl-1"),
		[&](TFlockResult<FFlockPlayerData> R) { NoCurrency = R.Error.Type; });
	TestEqual(TEXT("missing currency"), NoCurrency, EFlockErrorType::Validation);

	EFlockErrorType NoName = EFlockErrorType::None;
	Fx.Commands->UnlockAchievement(FString(), [&](TFlockResult<FFlockPlayerData> R) { NoName = R.Error.Type; });
	TestEqual(TEXT("missing achievement name"), NoName, EFlockErrorType::Validation);

	TestEqual(TEXT("nothing was sent"), Fx.Fake->Requests.Num(), 0);

	Cleanup(Fx.Dir);
	return true;
}

// ── Clearing the queue discards without sending ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandClearQueueTest, "Flock.Command.Provider.ClearPendingWritesDiscardsWithoutSending",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandClearQueueTest::RunTest(const FString& Parameters)
{
	const FString Dir = TempRoot();
	{
		FFixture Fx(NoRetry(), Dir);
		Fx.SignIn();
		Fx.bReachable = false;
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
		Fx.Commands->ClearPendingWrites();
		TestEqual(TEXT("cleared in memory"), Fx.Commands->GetPendingWriteCount(), 0);
		TestEqual(TEXT("nothing sent"), Fx.Fake->Requests.Num(), 0);
	}

	FFixture Fx(NoRetry(), Dir);
	Fx.SignIn();
	TestEqual(TEXT("cleared on disk too"), Fx.Commands->GetPendingWriteCount(), 0);

	Cleanup(Dir);
	return true;
}

// ── A player id differing only in letter case is another player: the queue's writes do not go out as theirs ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFlushStopsForAnotherSpellingTest, "Flock.Command.Provider.AFlushStopsWhenAPlayerSpelledOtherwiseSignsIn",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFlushStopsForAnotherSpellingTest::RunTest(const FString& Parameters)
{
	FFixture Fx;
	Fx.SignIn(TEXT("player-a"));
	Fx.bReachable = false;
	Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
	Fx.Commands->UpdatePlayerDataField(TEXT("pd-1"), TEXT("coins"), 2, nullptr);
	Fx.bReachable = true;
	Fx.Fake->On(TEXT("game_command"), FFlockFakeTransport::Ok(PlayerDataObj(TEXT("pd-1"), TEXT("tmpl-1"), TEXT("player-a"), 2)));
	Fx.Fake->bDeferred = true;

	Fx.Commands->FlushPendingWrites();
	TestEqual(TEXT("Precondition: the first write is on its way"), Fx.Fake->Requests.Num(), 1);
	// Ids are compared letter for letter, so this is another player, whose sign-in must not send player-a's second write.
	Fx.Session->ClearTokens();
	// Where file names ignore case both would read one folder; ids the server makes never differ only in case.
	IFileManager::Get().DeleteDirectory(*Fx.Dir, false, true);
	Fx.SignIn(TEXT("PLAYER-A"));
	Fx.Fake->FlushPending();
	Fx.Fake->FlushPending();
	TestEqual(TEXT("The second write is not sent for a player spelled otherwise"), Fx.Fake->Requests.Num(), 1);

	Cleanup(Fx.Dir);
	return true;
}

// ── A 404 no Flock server wrote (a proxy, a wrong address) keeps the write; Flock's own 404 drops it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCommandFlushNotFoundTest, "Flock.Command.Provider.FlushDropsOnlyBackendCodedNotFound",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockCommandFlushNotFoundTest::RunTest(const FString& Parameters)
{
	const auto QueuedAfter = [](const FFlockHttpResponse& Answer)
	{
		FFixture Fx;
		Fx.SignIn();
		Fx.bReachable = false;
		Fx.Commands->UpdatePlayerData(TEXT("pd-1"), FFlockCommandData().Set(TEXT("coins"), 1), nullptr);
		Fx.bReachable = true;
		Fx.Fake->On(TEXT("game_command/update_player_data"), Answer);
		Fx.Commands->FlushPendingWrites(nullptr);
		const int32 Queued = Fx.Commands->GetPendingWriteCount();
		Cleanup(Fx.Dir);
		return Queued;
	};
	TestEqual(TEXT("a page's 404 keeps the write"), QueuedAfter(FFlockFakeTransport::Status(404, TEXT("<html>Not Found</html>"))), 1);
	TestEqual(TEXT("so does a refused game"), QueuedAfter(FFlockFakeTransport::Coded(404, TEXT("game.game_not_found"))), 1);
	TestEqual(TEXT("Flock's own drops it"), QueuedAfter(FFlockFakeTransport::Coded(404, TEXT("game_command.player_data_not_found"))), 0);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
