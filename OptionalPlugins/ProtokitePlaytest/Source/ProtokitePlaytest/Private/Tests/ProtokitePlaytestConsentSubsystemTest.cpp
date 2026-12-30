// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Misc/FlockEngineCompat.h"

#include "ProtokitePlaytestConsent.h"
#include "ProtokitePlaytestRecordingsFolder.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Tests/ProtokitePlaytestSubsystemTestSupport.h"
#include "Tests/ProtokitePlaytestTestSupport.h"

using namespace ProtokitePlaytestSubsystemTesting;
using namespace ProtokitePlaytestFixtures;

namespace
{
	/** The Flock session this file's tests name, so a Protokite session can start when one is allowed to. */
	const FString ConsentTestFlockSessionId = TEXT("01M2N94CCCCCCCCCCCCCCCCCCC");

	/** The extra_debug object of the last session start; null when none was sent. */
	TSharedPtr<FJsonObject> LastSessionExtraDebug(const FPlaytestFixture& Fixture)
	{
		const TSharedPtr<FJsonObject> Body = Fixture.LastSessionStartBody();
		const TSharedPtr<FJsonObject>* Debug = nullptr;
		return Body.IsValid() && HasMemberSpelled(Body, TEXT("extra_debug")) && Body->TryGetObjectField(TEXT("extra_debug"), Debug)
			&& Debug != nullptr
			? *Debug
			: nullptr;
	}

	/** A finished recording an earlier launch could not send, with the session it belongs to saved beside it. */
	bool PlantARecordingAnEarlierLaunchLeft(FAutomationTestBase& Test, const FString& RecordingsFolder)
	{
		FString Error;
		const TSharedPtr<FProtokitePlaytestRecordingRun> Run = FProtokitePlaytestRecordingRun::CreateNamedForTesting(
			RecordingsFolder, EProtokitePlaytestRecordingKind::Playtest, TEXT("2026-09-21-000000-aaaaaaaa"), /*ReservedBytes*/ 0, Error);
		if (!Test.TestTrue(TEXT("The earlier launch's recording was made"), Run.IsValid()))
		{
			return false;
		}
		FFileHelper::SaveStringToFile(TEXT("not really a video"), *Run->GetVideoFilePath());
		FProtokitePlaytestRecordingSession Session;
		Session.ProtokiteSessionId = PlaytestSessionId;
		Session.ProtokiteApiUrl = UsableUrl;
		Session.FlockGameVersionId = GameVersionId;
		Run->SaveSession(Session, Error);
		// Let go of, so this launch finds it the way it finds one an ended launch left.
		return true;
	}

	/** Where a link for that recording would be asked for. */
	FString UploadLinkRouteForTheKeptRecording()
	{
		return FString(TEXT("/game/sdk/playtest-session/")) + PlaytestSessionId + TEXT("/recording-upload");
	}

	/** A playtest that asks for everything, so what is collected is decided by the player's answer alone. */
	void AnswerConfigWithEveryFeature(FPlaytestFixture& Fixture)
	{
		Fixture.AnswerConfig(FProtokitePlaytestFakeTransport::Status(200,
			ConfigBody(GameVersionId, /*bHeavyAnalytics*/ true, /*bVideoRecording*/ true)));
	}
}

/**
 * Nothing is collected until the player has answered. Without this the question would be decoration: a playtest that
 * records while it asks has already done the thing it is asking about.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentWaitsForTheAnswerTest,
	"Protokite.Playtest.Consent.NothingIsCollectedUntilThePlayerAnswers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentWaitsForTheAnswerTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedFlockAnalyticsSettings Analytics(/*bAnalyticsEnabled*/ true);
	// A player who has not been asked yet.
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::NotAnswered);
	AnswerConfigWithEveryFeature(Fixture);
	Fixture.StartFlock();

	ExpectPlaytestStatus(*this, TEXT("It waits for the player"), Fixture.Playtest->GetStatus(),
		EProtokitePlaytestStatus::WaitingForPlayerConsent);
	TestEqual(TEXT("The playtest config was still fetched, since there is nothing to ask about without it"),
		Fixture.ConfigRequests(), 1);

	TestFalse(TEXT("Video recording is off"),
		Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording));
	TestFalse(TEXT("Heavy analytics is off"),
		Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::HeavyAnalytics));
	TestFalse(TEXT("Nothing is being measured"), Fixture.Playtest->IsMeasuringPerformance());
	TestFalse(TEXT("Nothing is being recorded"), Fixture.Playtest->IsRecordingVideo());
	TestFalse(TEXT("And the game's own playtest events are refused"),
		Fixture.Playtest->RecordPlaytestEvent(TEXT("waiting_for_an_answer")));

	// The question itself needs a viewport, which a headless test has none of; what it can see is that the playtest
	// asked for it. Without this, deleting the call from RefreshStatus leaves every test green and no player is ever
	// asked anything.
	TestTrue(TEXT("The player is being asked, as soon as there is somewhere to draw the question"),
		Fixture.Playtest->IsWaitingToAskForConsentForTesting());

	// Even with a Flock session on the server, which is everything else a session start waits for.
	Fixture.RegisterFlockSession(ConsentTestFlockSessionId);
	TestEqual(TEXT("No Protokite session is started, so this launch is not on the playtest at all"),
		Fixture.SessionStarts(), 0);
	return true;
}

/**
 * Answering starts the playtest, which is the counter-case for the test above: without it, a build that collected
 * nothing whatever the answer would pass that one perfectly.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentAnsweringStartsItTest,
	"Protokite.Playtest.Consent.AnsweringStartsThePlaytest",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentAnsweringStartsItTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedFlockAnalyticsSettings Analytics(/*bAnalyticsEnabled*/ true);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::NotAnswered);
	AnswerConfigWithEveryFeature(Fixture);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(ConsentTestFlockSessionId);
	TestEqual(TEXT("Precondition: nothing has been sent"), Fixture.SessionStarts(), 0);

	TestTrue(TEXT("The player answers"),
		Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::VideoAndPlayData));

	ExpectPlaytestStatus(*this, TEXT("Playtesting is ready"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
	TestFalse(TEXT("And nothing is waiting to ask them any more"), Fixture.Playtest->IsWaitingToAskForConsentForTesting());
	TestTrue(TEXT("Video recording is on"), Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording));
	TestTrue(TEXT("Heavy analytics is on"), Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::HeavyAnalytics));
	TestEqual(TEXT("And the launch's Protokite session starts, without waiting for another Flock session"),
		Fixture.SessionStarts(), 1);

	// The answer is on this machine for every later launch, not only in this one's memory.
	const FProtokitePlaytestConsentFile Saved(Fixture.ConsentFilePath);
	TestEqual(TEXT("The answer is kept for the next launch"), static_cast<int32>(Saved.Read()),
		static_cast<int32>(EProtokitePlaytestConsentChoice::VideoAndPlayData));
	return true;
}

/** Collecting nothing is the same build behaviour as Enable Playtesting being off, which is what the player is told. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentNothingTest,
	"Protokite.Playtest.Consent.NothingReadsLikePlaytestingTurnedOff",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentNothingTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedFlockAnalyticsSettings Analytics(/*bAnalyticsEnabled*/ true);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::Nothing);
	AnswerConfigWithEveryFeature(Fixture);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(ConsentTestFlockSessionId);

	ExpectPlaytestStatus(*this, TEXT("The player refused"), Fixture.Playtest->GetStatus(),
		EProtokitePlaytestStatus::PlayerRefusedPlaytest);
	TestFalse(TEXT("Video recording is off"), Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording));
	TestFalse(TEXT("Heavy analytics is off"), Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::HeavyAnalytics));
	TestFalse(TEXT("Nothing is being measured"), Fixture.Playtest->IsMeasuringPerformance());
	TestEqual(TEXT("No Protokite session is started"), Fixture.SessionStarts(), 0);
	TestTrue(TEXT("The feedback form still opens: a report is the player's own message, whatever the answer"),
		Fixture.Playtest->CanOpenFeedbackForm());
	return true;
}

/** Each half of the answer silences the other, everywhere at once. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentVideoOnlyTest,
	"Protokite.Playtest.Consent.VideoOnlyLeavesPlayDataOut",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentVideoOnlyTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedFlockAnalyticsSettings Analytics(/*bAnalyticsEnabled*/ true);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::VideoOnly);
	AnswerConfigWithEveryFeature(Fixture);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(ConsentTestFlockSessionId);

	ExpectPlaytestStatus(*this, TEXT("Playtesting is ready"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
	TestTrue(TEXT("The playtest may record the screen"),
		Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording));
	TestFalse(TEXT("And collects no play data, although the playtest asks for it"),
		Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::HeavyAnalytics));
	TestFalse(TEXT("So nothing is measured"), Fixture.Playtest->IsMeasuringPerformance());
	TestFalse(TEXT("And the game's own playtest events are refused"),
		Fixture.Playtest->RecordPlaytestEvent(TEXT("not_this_time")));
	TestEqual(TEXT("The launch still gets its session, which is where the recording goes"), Fixture.SessionStarts(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentPlayDataOnlyTest,
	"Protokite.Playtest.Consent.PlayDataOnlyLeavesTheScreenOut",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentPlayDataOnlyTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedFlockAnalyticsSettings Analytics(/*bAnalyticsEnabled*/ true);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::PlayDataOnly);
	AnswerConfigWithEveryFeature(Fixture);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(ConsentTestFlockSessionId);

	ExpectPlaytestStatus(*this, TEXT("Playtesting is ready"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
	TestFalse(TEXT("The screen is not recorded, although the playtest asks for it"),
		Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording));
	TestFalse(TEXT("And nothing is capturing"), Fixture.Playtest->IsRecordingVideo());
	TestTrue(TEXT("Play data is collected"), Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::HeavyAnalytics));
	TestTrue(TEXT("So performance is being measured"), Fixture.Playtest->IsMeasuringPerformance());
	return true;
}

/**
 * The session says what it was allowed to collect. Protokite otherwise shows a session with no recording as a build
 * that went wrong, when it is a player who asked for none.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentSessionFieldsTest,
	"Protokite.Playtest.Consent.TheSessionSaysWhatItMayCollect",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentSessionFieldsTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::VideoOnly);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(ConsentTestFlockSessionId);
	if (!TestEqual(TEXT("Precondition: the session started"), Fixture.SessionStarts(), 1))
	{
		return false;
	}

	const TSharedPtr<FJsonObject> Debug = LastSessionExtraDebug(Fixture);
	if (TestTrue(TEXT("The start carries extra_debug"), Debug.IsValid()))
	{
		// Letter for letter: Unreal's ordinary string checks ignore case, and these are values read off a dashboard.
		TestEqualSensitive(TEXT("It names the answer"), *StringMember(Debug, TEXT("playtest_consent")), TEXT("video_only"));
		TestEqualSensitive(TEXT("And says the player was asked"), *StringMember(Debug, TEXT("playtest_consent_asked")), TEXT("true"));
		// The facts that were already there are still there: these ride along with them, they do not replace them.
		TestFalse(TEXT("Beside the rest of the debug facts"), StringMember(Debug, TEXT("sdk_version")) == TEXT("<absent>"));
	}
	return true;
}

/**
 * A build that asks nobody collects everything, and its sessions say so. Without that field, a build that never asked
 * and a player who allowed everything look identical on the dashboard.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentNotAskedTest,
	"Protokite.Playtest.Consent.ABuildThatDoesNotAskCollectsEverythingAndSaysSo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentNotAskedTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl, /*bAskThePlayerForPlaytestConsent*/ false);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::NotAnswered);
	AnswerConfigWithEveryFeature(Fixture);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(ConsentTestFlockSessionId);

	ExpectPlaytestStatus(*this, TEXT("It does not wait for an answer"), Fixture.Playtest->GetStatus(),
		EProtokitePlaytestStatus::Ready);
	TestFalse(TEXT("Nobody answered"), ProtokitePlaytestConsent::IsAnswered(Fixture.Playtest->GetPlayersConsentAnswer()));
	TestTrue(TEXT("And the playtest collects what it asks for"),
		Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording));

	const TSharedPtr<FJsonObject> Debug = LastSessionExtraDebug(Fixture);
	if (TestTrue(TEXT("The session started"), Debug.IsValid()))
	{
		TestEqualSensitive(TEXT("It says everything was collected"), *StringMember(Debug, TEXT("playtest_consent")),
			TEXT("video_and_play_data"));
		TestEqualSensitive(TEXT("And that the player was never asked"), *StringMember(Debug, TEXT("playtest_consent_asked")),
			TEXT("false"));
	}
	return true;
}

/**
 * An answer a player gave holds in a build that has since stopped asking. The setting decides whether the question is
 * put, never whether an answer already given counts.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentOutlivesTheSettingTest,
	"Protokite.Playtest.Consent.AnAnswerOutlivesABuildThatStopsAsking",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentOutlivesTheSettingTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl, /*bAskThePlayerForPlaytestConsent*/ false);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::PlayDataOnly);
	AnswerConfigWithEveryFeature(Fixture);
	Fixture.StartFlock();

	TestEqual(TEXT("Their answer is what the build collects under"), static_cast<int32>(Fixture.Playtest->GetPlaytestConsent()),
		static_cast<int32>(EProtokitePlaytestConsentChoice::PlayDataOnly));
	TestFalse(TEXT("So the screen is still not recorded"),
		Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording));
	return true;
}

/** Forgetting the answer puts the question back, which is what a game's "ask me again" offers. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentForgettingTest,
	"Protokite.Playtest.Consent.ForgettingTheAnswerAsksAgain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentForgettingTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::VideoAndPlayData);
	AnswerConfigWithEveryFeature(Fixture);
	Fixture.StartFlock();
	ExpectPlaytestStatus(*this, TEXT("Precondition: it is ready"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);

	TestTrue(TEXT("The answer is forgotten"), Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::NotAnswered));

	ExpectPlaytestStatus(*this, TEXT("The question is waiting again"), Fixture.Playtest->GetStatus(),
		EProtokitePlaytestStatus::WaitingForPlayerConsent);
	TestFalse(TEXT("And nothing is collected meanwhile"),
		Fixture.Playtest->IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::HeavyAnalytics));
	TestFalse(TEXT("The kept answer is gone, so the next launch asks too"),
		IFileManager::Get().FileExists(*Fixture.ConsentFilePath));
	return true;
}

/**
 * Nothing an earlier launch left is sent once the player has asked for nothing to be collected -- and it *is* sent
 * otherwise, which is the counter-case: a build that had quietly stopped pushing them would pass the first half alone.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentEarlierRecordingsTest,
	"Protokite.Playtest.Consent.NothingStopsWhatEarlierLaunchesLeft",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentEarlierRecordingsTest::RunTest(const FString& Parameters)
{
	// Both halves of one test, so the difference between them is the answer and nothing else.
	for (const EProtokitePlaytestConsentChoice Answer : { EProtokitePlaytestConsentChoice::VideoAndPlayData,
		EProtokitePlaytestConsentChoice::Nothing })
	{
		const bool bShouldBeSent = Answer != EProtokitePlaytestConsentChoice::Nothing;
		const FString Which = ProtokitePlaytestConsent::ToWire(Answer);

		FScopedPlaytestSettings Settings(true, UsableUrl);
		FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, Answer);

		const FString Recordings = FPaths::Combine(Fixture.Folder, TEXT("Recordings"));
		if (!PlantARecordingAnEarlierLaunchLeft(*this, Recordings))
		{
			return false;
		}

		Fixture.StartFlock();
		// The push waits on a ticker for Flock and for the launch pass, both of which are done by now.
		RunPendingPlaytestRetries();

		TestEqual(*(Which + TEXT(": links asked for")),
			Fixture.Transport->CountRequestsEndingWith(UploadLinkRouteForTheKeptRecording()), bShouldBeSent ? 1 : 0);

		// Either way the file is left on disk rather than deleted: the recordings disk budget is what clears it.
		const TArray<FProtokitePlaytestRecordingWaitingToUpload> Waiting =
			FProtokitePlaytestRecordingsFolder::FindRecordingsWaitingToUpload(Recordings);
		TestEqual(*(Which + TEXT(": the recording is still on disk")), Waiting.Num(), 1);
	}
	return true;
}

/** What earlier launches recorded with their player's permission still goes out from a build that has playtesting turned off. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentEarlierRecordingsPlaytestingOffTest,
	"Protokite.Playtest.Consent.WhatEarlierLaunchesLeftIsSentWithPlaytestingOff",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentEarlierRecordingsPlaytestingOffTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(/*bPlaytestingEnabled*/ false, UsableUrl);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::VideoAndPlayData);
	if (!PlantARecordingAnEarlierLaunchLeft(*this, FPaths::Combine(Fixture.Folder, TEXT("Recordings"))))
	{
		return false;
	}
	Fixture.StartFlock();
	RunPendingPlaytestRetries();
	ExpectPlaytestStatus(*this, TEXT("Precondition: playtesting is off"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::TurnedOff);
	TestEqual(TEXT("The earlier recording is sent"), Fixture.Transport->CountRequestsEndingWith(UploadLinkRouteForTheKeptRecording()), 1);
	return true;
}

/**
 * **Nothing of an earlier launch's goes out while this launch's question is still on screen.** The answer is seconds
 * away, and a player who then asks for nothing would otherwise have had their last session's video uploaded while they
 * were reading the question. Answering releases it, in the same launch, whichever way they answer.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentEarlierRecordingsWaitTest,
	"Protokite.Playtest.Consent.WhatEarlierLaunchesLeftWaitsForTheAnswer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentEarlierRecordingsWaitTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::NotAnswered);

	const FString Recordings = FPaths::Combine(Fixture.Folder, TEXT("Recordings"));
	if (!PlantARecordingAnEarlierLaunchLeft(*this, Recordings))
	{
		return false;
	}

	Fixture.StartFlock();
	RunPendingPlaytestRetries();
	ExpectPlaytestStatus(*this, TEXT("Precondition: the player is being asked"), Fixture.Playtest->GetStatus(),
		EProtokitePlaytestStatus::WaitingForPlayerConsent);
	TestEqual(TEXT("Nothing is sent while they are reading the question"),
		Fixture.Transport->CountRequestsEndingWith(UploadLinkRouteForTheKeptRecording()), 0);

	// They allow it, and what was waiting goes in this launch rather than a later one.
	TestTrue(TEXT("The player answers"), Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::VideoAndPlayData));
	RunPendingPlaytestRetries();
	TestEqual(TEXT("Then it is sent"), Fixture.Transport->CountRequestsEndingWith(UploadLinkRouteForTheKeptRecording()), 1);
	return true;
}

/**
 * A player who refuses and then changes their mind has what was waiting sent in the same launch. Giving up for the
 * launch would leave it on disk with the recordings disk budget free to evict it before the next one.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentEarlierRecordingsChangeOfMindTest,
	"Protokite.Playtest.Consent.ChangingTheAnswerSendsWhatWasWaiting",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentEarlierRecordingsChangeOfMindTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::Nothing);

	const FString Recordings = FPaths::Combine(Fixture.Folder, TEXT("Recordings"));
	if (!PlantARecordingAnEarlierLaunchLeft(*this, Recordings))
	{
		return false;
	}

	Fixture.StartFlock();
	RunPendingPlaytestRetries();
	TestEqual(TEXT("Precondition: their refusal held it back"),
		Fixture.Transport->CountRequestsEndingWith(UploadLinkRouteForTheKeptRecording()), 0);

	TestTrue(TEXT("They change their mind"), Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::VideoOnly));
	RunPendingPlaytestRetries();
	TestEqual(TEXT("And it is sent in this launch"),
		Fixture.Transport->CountRequestsEndingWith(UploadLinkRouteForTheKeptRecording()), 1);
	return true;
}

/**
 * A refusal the disk would not keep still holds for the launch, in a build that asks and in one that does not. The
 * counter-case is a yes, which a build that does not ask goes on collecting under.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestConsentUnsavedRefusalTest,
	"Protokite.Playtest.Consent.ARefusalThatCannotBeSavedIsStillFollowed",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestConsentUnsavedRefusalTest::RunTest(const FString& Parameters)
{
	using EChoice = EProtokitePlaytestConsentChoice;
	for (const bool bBuildAsks : { true, false })
	{
		for (const EChoice Answer : { EChoice::Nothing, EChoice::PlayDataOnly, EChoice::VideoOnly, EChoice::VideoAndPlayData })
		{
			FScopedPlaytestSettings Settings(true, UsableUrl, bBuildAsks);
			FPlaytestFixture Fixture;
			Fixture.StartFlock();
			ExpectPlaytestStatus(*this, TEXT("Precondition: collecting"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
			// A folder where the file goes: nothing can be saved there.
			IFileManager::Get().Delete(*Fixture.ConsentFilePath);
			IFileManager::Get().MakeDirectory(*Fixture.ConsentFilePath);
			TestFalse(TEXT("Precondition: the answer cannot be saved"), Fixture.Playtest->SetPlaytestConsent(Answer));
			const bool bCollects = !bBuildAsks && Answer == EChoice::VideoAndPlayData;
			TestEqual(FString::Printf(TEXT("Still collecting, answer %d, a build that asks: %d"), static_cast<int32>(Answer), bBuildAsks ? 1 : 0),
				Fixture.Playtest->GetStatus() == EProtokitePlaytestStatus::Ready, bCollects);
		}
	}
	return true;
}

#endif
