// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Misc/FlockEngineCompat.h"
#include "ProtokitePlaytestStatus.h"
#include "Tests/ProtokitePlaytestSubsystemTestSupport.h"
#include "Tests/ProtokitePlaytestTestSupport.h"

using namespace ProtokitePlaytestSubsystemTesting;
using namespace ProtokitePlaytestFixtures;

namespace
{
	const TCHAR* const PlaytestIdVersionHeader = TEXT("X-Game-Version-ID");
	const TCHAR* const ChosenTestId = TEXT("01KX000000000000000000007E");
	const TCHAR* const OtherTestId = TEXT("01KX00000000000000000005A0");
	const TCHAR* const ChosenVersionId = TEXT("01KX00000000000000000000AB");
	const TCHAR* const OtherVersionId = TEXT("01KX00000000000000000000CD");
	const TCHAR* const GamesOwnVersionId = TEXT("01KX00000000000000000000EF");

	/** The game's own version, which no playtest is linked to. */
	FFlockInitConfig GamesOwnFlockConfig()
	{
		return MakeFlockConfig(GamesOwnVersionId, TEXT("1.0.0"));
	}

	/** The version the latest request to an address ending with Suffix carried; "none" without the header, "no request" without one. */
	FString VersionSentTo(const FPlaytestFixture& Fixture, const TCHAR* Suffix)
	{
		const FFlockHttpRequest* Request = Fixture.Transport->FindLastRequestEndingWith(Suffix);
		const FString* Version = Request != nullptr ? Request->Headers.Find(PlaytestIdVersionHeader) : nullptr;
		return Request == nullptr ? FString(TEXT("no request")) : Version != nullptr ? *Version : FString(TEXT("none"));
	}

	FProtokitePlaytestFormAnswers FilledInAnswers()
	{
		FProtokitePlaytestFormAnswers Answers;
		Answers.SetRating(TEXT("rating"), 4);
		Answers.SetText(TEXT("category"), TEXT("Bug"));
		return Answers;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestIdOnlyPlaytestRequestsTest,
	"Protokite.Playtest.PlaytestId.OnlyThePlaytestsRequestsCarryItsVersion",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestIdOnlyPlaytestRequestsTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	Settings.ChoosePlaytest(ChosenTestId, ChosenTestId, ChosenVersionId);
	FScopedFlockAnalyticsSettings Analytics(/*bAnalyticsEnabled*/ true);
	FPlaytestFixture Fixture;
	Fixture.SignInToFlockOnStart();
	Fixture.AnswerConfig(FProtokitePlaytestFakeTransport::Status(200, ConfigBody(ChosenVersionId)));
	Fixture.StartFlock(GamesOwnFlockConfig());

	ExpectPlaytestStatus(*this, TEXT("The chosen playtest is loaded"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
	TestEqualSensitive(TEXT("Protokite is asked for the chosen playtest"), VersionSentTo(Fixture, PlaytestConfigRoute), ChosenVersionId);
	TestEqualSensitive(TEXT("The session goes to it"), VersionSentTo(Fixture, PlaytestSessionStartRoute), ChosenVersionId);
	TestTrue(TEXT("The form is taken"), Fixture.Playtest->SendFilledInForm(FilledInAnswers()));
	TestEqualSensitive(TEXT("And goes to it"), VersionSentTo(Fixture, TEXT("/feedback-form")), ChosenVersionId);
	Fixture.Playtest->EndPlaytestSession();
	TestEqualSensitive(TEXT("So does the session's end"), VersionSentTo(Fixture, TEXT("/end")), ChosenVersionId);

	TestEqualSensitive(TEXT("The Flock SDK's own requests keep the game's version"), VersionSentTo(Fixture, TEXT("/analytics/sessions")), GamesOwnVersionId);
	TestEqualSensitive(TEXT("As do the headers it hands out"), Fixture.Flock->GetRequestHeaders().FindRef(PlaytestIdVersionHeader), GamesOwnVersionId);
	return true;
}

/** A Playtest ID changed while the game runs is for the next launch: this one's session stays with the playtest it loaded. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestIdChangedLaterTest,
	"Protokite.Playtest.PlaytestId.ChangedAfterThePlaytestLoadedLeavesTheSessionOnIt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestIdChangedLaterTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	Settings.ChoosePlaytest(ChosenTestId, ChosenTestId, ChosenVersionId);
	FPlaytestFixture Fixture;
	Fixture.AnswerConfig(FProtokitePlaytestFakeTransport::Status(200, ConfigBody(ChosenVersionId)));
	Fixture.StartFlock(GamesOwnFlockConfig());

	Settings.ChoosePlaytest(OtherTestId, OtherTestId, OtherVersionId);
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	TestEqualSensitive(TEXT("The session goes to the playtest that was loaded"), VersionSentTo(Fixture, PlaytestSessionStartRoute), ChosenVersionId);
	return true;
}

/** A Playtest ID that is not resolved asks for no playtest at all: neither the game's own version nor the newest playtest stands in for it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestIdNotResolvedTest,
	"Protokite.Playtest.PlaytestId.NotResolvedAsksForNoPlaytest",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestIdNotResolvedTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		const TCHAR* Typed;
		const TCHAR* ResolvedFrom;
		const TCHAR* VersionId;
		const TCHAR* Why;
	};
	const FCase Cases[] = {
		{ OtherTestId, ChosenTestId, ChosenVersionId, TEXT("resolved for another Playtest ID") },
		{ ChosenTestId, ChosenTestId, TEXT(""), TEXT("resolved to none") },
		{ TEXT("01kx000000000000000000007e"), ChosenTestId, ChosenVersionId, TEXT("resolved for the same ID in other letters") },
		{ ChosenTestId, TEXT(""), TEXT(""), TEXT("never resolved") },
		{ ChosenTestId, ChosenTestId, TEXT("01KX00000000000000000000AB "), TEXT("a version ID holding a space is not one") },
		{ ChosenTestId, ChosenTestId, TEXT("01KX00000000000000000000ABX"), TEXT("nor is one longer than an ID") },
	};
	for (const FCase& Case : Cases)
	{
		FScopedPlaytestSettings Settings(true, UsableUrl);
		Settings.ChoosePlaytest(Case.Typed, Case.ResolvedFrom, Case.VersionId);
		FPlaytestFixture Fixture;
		FPlaytestLogCapture Capture;
		Fixture.StartFlock(GamesOwnFlockConfig());
		ExpectPlaytestStatus(*this, Case.Why, Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::PlaytestIdNotResolved);
		TestEqual(FString::Printf(TEXT("Nothing is asked: %s"), Case.Why), Fixture.ConfigRequests(), 0);
		const TArray<FPlaytestLogCapture::FLine> Said = Capture.LinesContaining(TEXT("has not been resolved to a playtest"));
		if (TestEqual(FString::Printf(TEXT("It is said once: %s"), Case.Why), Said.Num(), 1))
		{
			TestEqual(TEXT("As a warning"), static_cast<int32>(Said[0].Verbosity), static_cast<int32>(ELogVerbosity::Warning));
			TestTrue(TEXT("Naming the ID"), Said[0].Message.Contains(FString::Printf(TEXT("'%s'"), Case.Typed), ESearchCase::CaseSensitive));
		}
	}

	// Counter-case: spaces around the ID, as a copy from a page brings, change nothing once it was resolved.
	FScopedPlaytestSettings Settings(true, UsableUrl);
	Settings.ChoosePlaytest(FString::Printf(TEXT(" %s "), ChosenTestId), ChosenTestId, ChosenVersionId);
	FPlaytestFixture Fixture;
	Fixture.AnswerConfig(FProtokitePlaytestFakeTransport::Status(200, ConfigBody(ChosenVersionId)));
	Fixture.StartFlock(GamesOwnFlockConfig());
	ExpectPlaytestStatus(*this, TEXT("Resolved"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
	return true;
}

/** With no Playtest ID and the game's own Game Version, no version is sent, and the playtest that answers keeps the whole launch. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestIdEmptyTest,
	"Protokite.Playtest.PlaytestId.EmptyJoinsTheNewestPlaytestForTheWholeLaunch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestIdEmptyTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	// Spaces only, and what an earlier Playtest ID was resolved to, choose nothing.
	Settings.ChoosePlaytest(TEXT("   "), ChosenTestId, ChosenVersionId);
	{
		FPlaytestFixture Fixture;
		FPlaytestLogCapture Capture;
		Fixture.AnswerConfig(FProtokitePlaytestFakeTransport::Status(200, ConfigBody(OtherVersionId)));
		Fixture.StartFlock(GamesOwnFlockConfig());
		ExpectPlaytestStatus(*this, TEXT("The newest playtest is loaded"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
		TestEqualSensitive(TEXT("No version is sent, which asks for the newest playtest"), VersionSentTo(Fixture, PlaytestConfigRoute), TEXT("none"));
		TestEqual(TEXT("The log says it is the newest"), Capture.LinesContaining(TEXT("the game's newest playtest")).Num(), 1);
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		TestEqualSensitive(TEXT("The session goes to the playtest that answered, whatever is newest by then"),
			VersionSentTo(Fixture, PlaytestSessionStartRoute), OtherVersionId);
		Fixture.Flock->ShutdownSdk();
		Fixture.StartFlock(GamesOwnFlockConfig());
		TestEqualSensitive(TEXT("Initialized again in the same launch, it asks for the playtest it joined"),
			VersionSentTo(Fixture, PlaytestConfigRoute), OtherVersionId);
		TestTrue(TEXT("The form is taken"), Fixture.Playtest->SendFilledInForm(FilledInAnswers()));
		TestEqualSensitive(TEXT("And goes to the playtest its session belongs to"), VersionSentTo(Fixture, TEXT("/feedback-form")), OtherVersionId);
		FFlockInitConfig AnotherGame = GamesOwnFlockConfig();
		AnotherGame.ApiKey = TEXT("another-games-key");
		Fixture.Flock->ShutdownSdk();
		Fixture.StartFlock(AnotherGame);
		TestEqualSensitive(TEXT("But not with another game's key, whose playtests are others"), VersionSentTo(Fixture, PlaytestConfigRoute), TEXT("none"));
	}
	{
		// Counter-case: a Game Version that is a playtest's own name still names its playtest.
		FPlaytestFixture Fixture;
		Fixture.StartFlock();
		TestEqualSensitive(TEXT("A pt- Game Version sends its own ID"), VersionSentTo(Fixture, PlaytestConfigRoute), GameVersionId);
	}
	{
		// Counter-case: once a version is sent, another playtest's answer is still refused.
		Settings.ChoosePlaytest(ChosenTestId, ChosenTestId, ChosenVersionId);
		FPlaytestFixture Fixture;
		Fixture.AnswerConfig(FProtokitePlaytestFakeTransport::Status(200, ConfigBody(OtherVersionId)));
		Fixture.StartFlock(GamesOwnFlockConfig());
		ExpectPlaytestStatus(*this, TEXT("Not the playtest that was asked for"), Fixture.Playtest->GetStatus(),
			EProtokitePlaytestStatus::PlaytestConfigForAnotherVersion);
	}
	return true;
}

#endif
