// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Config/FlockConfig.h"
#include "FlockLogger.h"
#include "Http/FlockHttpClient.h"
#include "Misc/FlockEngineCompat.h"
#include "ProtokitePlaytestIdLookup.h"
#include "ProtokitePlaytestSettings.h"
#include "Tests/Support/FlockFakeTransport.h"
#include "UObject/Package.h"

namespace
{
	using EResult = FProtokitePlaytestIdAnswer::EResult;

	const TCHAR* const LookupTestId = TEXT("01KX000000000000000000007E");
	const TCHAR* const LookupVersionId = TEXT("01KX00000000000000000000AB");
	const TCHAR* const LookupOtherVersionId = TEXT("01KX00000000000000000000CD");
	const TCHAR* const LookupPlaytestName = TEXT("pt-01KX000000000000000000007E");
	const TCHAR* const LookupApiUrl = TEXT("https://flock.example.com/");
	const TCHAR* const NameNotFound = TEXT("game_version.game_version_by_name_not_found");
	const TCHAR* const VersionNotFound = TEXT("game_version.game_version_not_found");

	FFlockHttpResponse LookupVersion(const TCHAR* Id, const TCHAR* Name)
	{
		return FFlockFakeTransport::Ok(FString::Printf(TEXT("{\"error\":{\"code\":null},\"response\":{\"message\":null,\"code\":null},\"result\":{\"id\":\"%s\",\"name\":\"%s\",\"release_type\":\"preview\",\"env\":\"development\",\"created_at\":\"2026-10-05T10:00:00Z\",\"updated_at\":\"2026-10-05T10:00:00Z\"}}"), Id, Name));
	}

	/** Flock's answers: by name, in the order they are asked for, then by ID. */
	struct FLookup
	{
		TSharedRef<FFlockFakeTransport> Transport = MakeShared<FFlockFakeTransport>();
		int32 Answers = 0;
		FProtokitePlaytestIdAnswer Answer;

		FLookup(const TArray<FFlockHttpResponse>& ByName, const FFlockHttpResponse& ById)
		{
			Transport->OnSequence(TEXT("/by-name/"), ByName);
			Transport->On(TEXT("/v1/game_version"), ById);
		}

		FLookup& Find(const FString& Typed)
		{
			const TSharedRef<FFlockHttpClient> Client = MakeShared<FFlockHttpClient>(Transport, MakeShared<FFlockUnrealLogger>(false), 30.f);
			FProtokitePlaytestIdLookup::Find(Client, LookupApiUrl, TEXT("sdk-key"), Typed, [this](const FProtokitePlaytestIdAnswer& InAnswer)
			{
				++Answers;
				Answer = InAnswer;
			});
			return *this;
		}
	};

	void ExpectAnswer(FAutomationTestBase& Test, const FString& What, const FLookup& Lookup, EResult Expected, const FString& VersionId = FString())
	{
		Test.TestEqual(What + TEXT(": answered once"), Lookup.Answers, 1);
		Test.TestEqual(What, static_cast<int32>(Lookup.Answer.Result), static_cast<int32>(Expected));
		Test.TestTrue(*(What + TEXT(": the version is ") + VersionId), Lookup.Answer.VersionId.Equals(VersionId, ESearchCase::CaseSensitive));
		Test.TestEqual(What + TEXT(": a reason exactly when it is not found"), Lookup.Answer.Why.IsEmpty(), Expected == EResult::Found);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestIdLookupPastedTest, "Protokite.Playtest.Editor.PlaytestId.FoundHoweverItIsPasted",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestIdLookupPastedTest::RunTest(const FString& Parameters)
{
	const FFlockHttpResponse Unused = FFlockFakeTransport::Coded(404, VersionNotFound);
	for (const TCHAR* Typed : { TEXT("01KX000000000000000000007E"), TEXT("01kx000000000000000000007e"), TEXT("  01KX000000000000000000007E\n"),
		TEXT("pt-01KX000000000000000000007E"), TEXT("PT-01kx000000000000000000007e") })
	{
		FLookup Lookup({ LookupVersion(LookupVersionId, LookupPlaytestName) }, Unused);
		ExpectAnswer(*this, Typed, Lookup.Find(Typed), EResult::Found, LookupVersionId);
		TestEqualSensitive(TEXT("Asked for by the name Protokite gives it"), Lookup.Transport->LastRequest().Url,
			TEXT("https://flock.example.com/v1/game_version/by-name/pt-01KX000000000000000000007E"));
		TestEqualSensitive(TEXT("With the game's key"), Lookup.Transport->LastRequest().Headers.FindRef(TEXT("X-Flock-API-Key")), TEXT("sdk-key"));
	}
	for (const TCHAR* Typed : { TEXT("01KX00000000000000000007E"), TEXT("01KX0000000000 00000000007E"), TEXT("01KX0000000000-000000000 7"),
		TEXT("https://protokite.example.com/tests/01KX000000000000000000007E"), TEXT("pt-") })
	{
		FLookup Lookup({ LookupVersion(LookupVersionId, LookupPlaytestName) }, Unused);
		ExpectAnswer(*this, Typed, Lookup.Find(Typed), EResult::NoPlaytest);
		TestEqual(TEXT("What is not an ID is not asked about"), Lookup.Transport->Requests.Num(), 0);
	}
	return true;
}

/** The version ID a playtest's SDK block shows is taken too, but only for a playtest of the API Key's own game. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestIdLookupVersionIdTest, "Protokite.Playtest.Editor.PlaytestId.ItsVersionIdIsTakenForThisGamesPlaytestsOnly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestIdLookupVersionIdTest::RunTest(const FString& Parameters)
{
	const FFlockHttpResponse NoSuchName = FFlockFakeTransport::Coded(404, NameNotFound);
	const FFlockHttpResponse Playtest = LookupVersion(LookupVersionId, LookupPlaytestName);
	{
		FLookup Lookup({ NoSuchName, Playtest }, Playtest);
		ExpectAnswer(*this, TEXT("This game's playtest"), Lookup.Find(LookupVersionId), EResult::Found, LookupVersionId);
		if (TestEqual(TEXT("By name, by ID, and by the name that ID has"), Lookup.Transport->Requests.Num(), 3))
		{
			TestEqualSensitive(TEXT("The ID is sent as the version"), Lookup.Transport->Requests[1].Headers.FindRef(TEXT("X-Game-Version-ID")), LookupVersionId);
		}
	}
	{
		FLookup Lookup({ NoSuchName, NoSuchName }, Playtest);
		ExpectAnswer(*this, TEXT("Another game's playtest"), Lookup.Find(LookupVersionId), EResult::NoPlaytest);
	}
	{
		FLookup Lookup({ NoSuchName, LookupVersion(LookupOtherVersionId, LookupPlaytestName) }, Playtest);
		ExpectAnswer(*this, TEXT("Another game's playtest, of the same name as one here"), Lookup.Find(LookupVersionId), EResult::NoPlaytest);
	}
	{
		FLookup Lookup({ NoSuchName }, LookupVersion(LookupVersionId, TEXT("1.0.0")));
		ExpectAnswer(*this, TEXT("A release's ID"), Lookup.Find(LookupVersionId), EResult::NoPlaytest);
		TestTrue(TEXT("Named, so the mix-up shows"), Lookup.Answer.Why.Contains(TEXT("'1.0.0'")));
	}
	{
		FLookup Lookup({ NoSuchName }, FFlockFakeTransport::Coded(404, VersionNotFound));
		ExpectAnswer(*this, TEXT("Nobody's ID"), Lookup.Find(LookupVersionId), EResult::NoPlaytest);
	}
	return true;
}

/** Only Flock's own "there is none" says anything about the ID. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestIdLookupProblemTest, "Protokite.Playtest.Editor.PlaytestId.AnAnswerAboutSomethingElseIsNotANo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestIdLookupProblemTest::RunTest(const FString& Parameters)
{
	const FFlockHttpResponse NoSuchName = FFlockFakeTransport::Coded(404, NameNotFound);
	const FFlockHttpResponse Playtest = LookupVersion(LookupVersionId, LookupPlaytestName);
	for (const FFlockHttpResponse& Problem : { FFlockFakeTransport::Offline(), FFlockFakeTransport::Status(404, TEXT("<html>Not Found</html>")),
		FFlockFakeTransport::Status(401, TEXT("{\"detail\":{\"code\":\"auth.invalid_api_key\",\"message\":\"Invalid API key\"}}")),
		FFlockFakeTransport::Status(503, FString()), FFlockFakeTransport::Ok(TEXT("<html>captive portal</html>")),
		FFlockFakeTransport::Ok(TEXT("{\"error\":{\"code\":null},\"result\":{}}")) })
	{
		const FString What = FString::Printf(TEXT("HTTP %d"), Problem.StatusCode);
		// Everything after the first answer would find it, so only stopping there keeps the answer.
		FLookup First({ Problem, Playtest }, Playtest);
		ExpectAnswer(*this, What + TEXT(" at first"), First.Find(LookupVersionId), EResult::CouldNotAsk);
		FLookup ById({ NoSuchName }, Problem);
		ExpectAnswer(*this, What + TEXT(" asked by ID"), ById.Find(LookupVersionId), EResult::CouldNotAsk);
		FLookup InThisGame({ NoSuchName, Problem }, Playtest);
		ExpectAnswer(*this, What + TEXT(" asked whose it is"), InThisGame.Find(LookupVersionId), EResult::CouldNotAsk);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestIdLookupKeepsTest, "Protokite.Playtest.Editor.PlaytestId.WhatIsKeptOfAnAnswer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestIdLookupKeepsTest::RunTest(const FString& Parameters)
{
	UProtokitePlaytestSettings* Playtest = NewObject<UProtokitePlaytestSettings>(GetTransientPackage());
	UFlockConfig* Flock = NewObject<UFlockConfig>(GetTransientPackage());
	Flock->ApiUrl = LookupApiUrl;
	Flock->ApiKey = TEXT("sdk-key");
	Playtest->PlaytestId.Empty();
	TestFalse(TEXT("No Playtest ID needs no resolving"), FProtokitePlaytestIdLookup::NeedsResolving(*Playtest, *Flock));
	Playtest->PlaytestId = LookupTestId;
	TestTrue(TEXT("One just typed does"), FProtokitePlaytestIdLookup::NeedsResolving(*Playtest, *Flock));

	const FString With = FProtokitePlaytestIdLookup::MakeFlockSettingsFingerprint(*Flock);
	TestFalse(TEXT("The key itself is not written down"), With.Contains(TEXT("sdk-key")));
	FProtokitePlaytestIdAnswer Found;
	Found.Result = EResult::Found;
	Found.VersionId = LookupVersionId;
	TestFalse(TEXT("An answer about another ID is dropped"), FProtokitePlaytestIdLookup::Apply(*Playtest, *Flock, TEXT("01KX00000000000000000005A0"), With, Found));
	TestFalse(TEXT("As is one another key was asked with"), FProtokitePlaytestIdLookup::Apply(*Playtest, *Flock, LookupTestId, TEXT("other"), Found));
	TestEqualSensitive(TEXT("So nothing is resolved yet"), Playtest->GetPlaytestVersionId(), FString());

	TestTrue(TEXT("The playtest found is kept"), FProtokitePlaytestIdLookup::Apply(*Playtest, *Flock, LookupTestId, With, Found));
	TestEqualSensitive(TEXT("As the version to join with"), Playtest->GetPlaytestVersionId(), LookupVersionId);
	TestFalse(TEXT("Nothing more to resolve"), FProtokitePlaytestIdLookup::NeedsResolving(*Playtest, *Flock));
	TestFalse(TEXT("The same answer again changes nothing"), FProtokitePlaytestIdLookup::Apply(*Playtest, *Flock, LookupTestId, With, Found));

	FProtokitePlaytestIdAnswer OutOfReach;
	TestFalse(TEXT("Flock out of reach keeps it"), FProtokitePlaytestIdLookup::Apply(*Playtest, *Flock, LookupTestId, With, OutOfReach));
	TestEqualSensitive(TEXT("As it was"), Playtest->GetPlaytestVersionId(), LookupVersionId);

	Flock->ApiUrl = TEXT("https://flock.example.com");
	TestFalse(TEXT("A slash after the address is the same server"), FProtokitePlaytestIdLookup::NeedsResolving(*Playtest, *Flock));
	Flock->ApiKey = TEXT("SDK-KEY");
	TestTrue(TEXT("Another key is another game, so it is looked for again"), FProtokitePlaytestIdLookup::NeedsResolving(*Playtest, *Flock));
	Flock->ApiKey = TEXT("sdk-key");

	FProtokitePlaytestIdAnswer None;
	None.Result = EResult::NoPlaytest;
	TestTrue(TEXT("No such playtest forgets it"), FProtokitePlaytestIdLookup::Apply(*Playtest, *Flock, LookupTestId, With, None));
	TestEqualSensitive(TEXT("So a build does not join a playtest that is gone"), Playtest->GetPlaytestVersionId(), FString());
	return true;
}

#endif // WITH_AUTOMATION_TESTS
