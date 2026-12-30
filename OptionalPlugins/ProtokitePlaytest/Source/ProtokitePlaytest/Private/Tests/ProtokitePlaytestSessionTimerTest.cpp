// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"
#include "Misc/FlockEngineCompat.h"

#if WITH_AUTOMATION_TESTS

#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "ProtokitePlaytestKeyWatcher.h"
#include "ProtokitePlaytestSettings.h"
#include "ProtokitePlaytestSubsystem.h"
#include "UObject/UObjectGlobals.h"
#include "SProtokitePlaytestConsentWidget.h"
#include "Tests/ProtokitePlaytestSubsystemTestSupport.h"
#include "Tests/ProtokitePlaytestTestSupport.h"

#include <limits>

using namespace ProtokitePlaytestSubsystemTesting;
using namespace ProtokitePlaytestFixtures;

namespace
{
	/**
	 * Sets Session Length, Ask For Playtest Consent On Every Launch, Show Session Timer and Start Session Timer
	 * Automatically for one test and puts the previous values back.
	 */
	struct FScopedSessionLength
	{
		UProtokitePlaytestSettings* Settings = GetMutableDefault<UProtokitePlaytestSettings>();
		float SavedMinutes = Settings->SessionLengthMinutes;
		bool bSavedAskOnEveryLaunch = Settings->bAskForPlaytestConsentOnEveryLaunch;
		bool bSavedShowSessionTimer = Settings->bShowSessionTimer;
		bool bSavedStartAutomatically = Settings->bStartSessionTimerAutomatically;

		explicit FScopedSessionLength(float Minutes, bool bAskOnEveryLaunch = false, bool bShowSessionTimer = true, bool bStartAutomatically = true)
		{
			Settings->SessionLengthMinutes = Minutes;
			Settings->bAskForPlaytestConsentOnEveryLaunch = bAskOnEveryLaunch;
			Settings->bShowSessionTimer = bShowSessionTimer;
			Settings->bStartSessionTimerAutomatically = bStartAutomatically;
		}

		~FScopedSessionLength()
		{
			Settings->SessionLengthMinutes = SavedMinutes;
			Settings->bAskForPlaytestConsentOnEveryLaunch = bSavedAskOnEveryLaunch;
			Settings->bShowSessionTimer = bSavedShowSessionTimer;
			Settings->bStartSessionTimerAutomatically = bSavedStartAutomatically;
		}
	};

	/** The clock the session's length is counted on, in a test's hands: it counts real time, so a test moves it on instead of waiting. */
	struct FSessionClock
	{
		TSharedRef<double> Seconds = MakeShared<double>(1000.0);

		explicit FSessionClock(FPlaytestFixture& Fixture)
		{
			const TSharedRef<double> Now = Seconds;
			Fixture.Playtest->SetSessionClockForTesting([Now]() { return *Now; });
		}

		/** Moves the clock on, then lets the timer look at it the way the engine's ticker does. */
		void Pass(double MoreSeconds) const
		{
			*Seconds += MoreSeconds;
			FTSTicker::GetCoreTicker().Tick(1.f);
		}
	};

	/**
	 * A playtest that published no form. Time up then has no form to open and ends the session at once, which is as far as
	 * a test goes: the form, and the session-ended screen after it, need a viewport, and no test has one.
	 */
	void AnswerConfigWithNoForm(FPlaytestFixture& Fixture)
	{
		Fixture.AnswerConfig(FProtokitePlaytestFakeTransport::Status(200, Envelope(FString::Printf(
			TEXT("{\"session_started_event\":\"session_started\",\"test_id\":\"%s\",\"flock_game_version_id\":\"%s\",")
			TEXT("\"features\":{},\"form\":null}"), TestId, GameVersionId))));
	}
}

/** Session Length at 0 is no limit: no time is counted and the session stays open, as it did before the setting existed. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerOffTest,
	"Protokite.Playtest.SessionTimer.ZeroIsNoLimit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerOffTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(0.f);
	FPlaytestFixture Fixture;
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	ExpectSessionState(*this, TEXT("Precondition: the session is open"), Fixture.Playtest->GetPlaytestSessionState(),
		EProtokitePlaytestSessionState::Started);

	TestFalse(TEXT("No time is counted"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	Clock.Pass(24.0 * 3600.0);
	ExpectSessionState(*this, TEXT("A day later the session is still open"), Fixture.Playtest->GetPlaytestSessionState(),
		EProtokitePlaytestSessionState::Started);
	TestEqual(TEXT("No end was sent"), Fixture.SessionEnds(), 0);
	TestFalse(TEXT("And nothing ended it"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());
	return true;
}

/**
 * Time up ends the open session through the game's own end call, once a launch, and the time counted is the clock's: the
 * engine's frames passing do not bring it nearer, which is what a paused or slowed game hands the ticker.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerTimeUpTest,
	"Protokite.Playtest.SessionTimer.TimeUpEndsTheOpenSessionOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerTimeUpTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(10.f);
	// A player whose answer was saved by an earlier launch: the time starts as soon as the playtest is loaded.
	FPlaytestFixture Fixture;
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	TestTrue(TEXT("The session's length is being counted"), Fixture.Playtest->IsSessionTimerRunningForTesting());

	Clock.Pass(599.0);
	for (int32 Frame = 0; Frame < 5; ++Frame)
	{
		FTSTicker::GetCoreTicker().Tick(1.f);
	}
	ExpectSessionState(*this, TEXT("A second short of ten minutes, the session is open however many frames passed"),
		Fixture.Playtest->GetPlaytestSessionState(), EProtokitePlaytestSessionState::Started);
	TestEqual(TEXT("No end was sent"), Fixture.SessionEnds(), 0);

	Clock.Pass(1.0);
	TestTrue(TEXT("At ten minutes the session's length ends it"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());
	ExpectSessionState(*this, TEXT("The session is ended"), Fixture.Playtest->GetPlaytestSessionState(),
		EProtokitePlaytestSessionState::Ended);
	TestEqual(TEXT("Its end was sent"), Fixture.SessionEnds(), 1);
	TestFalse(TEXT("The time is counted once a launch"), Fixture.Playtest->IsSessionTimerRunningForTesting());

	Clock.Pass(3600.0);
	TestEqual(TEXT("An hour on, nothing more was sent"), Fixture.SessionEnds(), 1);
	return true;
}

/**
 * The time starts when the player answers the consent question, whatever they answer: the time they spent reading it is
 * not their session's, and a player who chose nothing still gets the form and the session-ended screen when it is up.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerStartsOnTheAnswerTest,
	"Protokite.Playtest.SessionTimer.StartsWhenThePlayerAnswersWhateverTheAnswer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerStartsOnTheAnswerTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(10.f);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::NotAnswered);
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	ExpectPlaytestStatus(*this, TEXT("Precondition: the player is being asked"), Fixture.Playtest->GetStatus(),
		EProtokitePlaytestStatus::WaitingForPlayerConsent);

	TestFalse(TEXT("No time is counted while the question waits"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	Clock.Pass(3600.0);
	TestFalse(TEXT("So an hour at the question ends nothing"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());

	TestTrue(TEXT("The player answers: nothing"), Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::Nothing));
	TestTrue(TEXT("The time is counted from the answer"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	Clock.Pass(599.0);
	TestFalse(TEXT("A second short of ten minutes it is not up"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());
	Clock.Pass(1.0);
	TestTrue(TEXT("At ten minutes it is"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());
	TestEqual(TEXT("With no session open, as the player asked, there is no end to send"), Fixture.SessionEnds(), 0);
	return true;
}

/**
 * A session that opens after the time is up is ended at once, with whatever was recorded for it. Otherwise it would stay
 * open behind a screen that says the session has ended, for as long as the game is left running.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerLateSessionTest,
	"Protokite.Playtest.SessionTimer.ASessionOpeningAfterTimeUpEndsAtOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerLateSessionTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(10.f);
	FPlaytestFixture Fixture;
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	// No Flock session has reached the server, so the launch's Protokite session is still waiting to start.
	Fixture.StartFlock();
	Clock.Pass(600.0);
	TestTrue(TEXT("Precondition: the time is up"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());
	TestEqual(TEXT("Precondition: no session had started"), Fixture.SessionStarts(), 0);

	Fixture.RegisterFlockSession(FirstFlockSessionId);
	TestEqual(TEXT("The waiting start is sent"), Fixture.SessionStarts(), 1);
	TestEqual(TEXT("And the session is ended as soon as it opens"), Fixture.SessionEnds(), 1);
	ExpectSessionState(*this, TEXT("Ended"), Fixture.Playtest->GetPlaytestSessionState(), EProtokitePlaytestSessionState::Ended);
	return true;
}

/**
 * With Ask For Playtest Consent On Every Launch on, the answer an earlier launch saved is not read: at a booth it was
 * another player's. The launch's own answer then holds.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerAskOnEveryLaunchTest,
	"Protokite.Playtest.SessionTimer.AskingOnEveryLaunchLeavesTheSavedAnswerUnread",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerAskOnEveryLaunchTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(0.f, /*bAskOnEveryLaunch*/ true);
	// The fixture's saved answer is yes to everything, which an ordinary launch reads and is ready under.
	FPlaytestFixture Fixture;
	Fixture.StartFlock();

	ExpectPlaytestStatus(*this, TEXT("The launch waits for its own player's answer"), Fixture.Playtest->GetStatus(),
		EProtokitePlaytestStatus::WaitingForPlayerConsent);
	TestTrue(TEXT("And asks for it"), Fixture.Playtest->IsWaitingToAskForConsentForTesting());

	TestTrue(TEXT("The player answers"), Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::VideoOnly));
	TestFalse(TEXT("The older one is gone, so no later build collects under it"), IFileManager::Get().FileExists(*Fixture.ConsentFilePath));
	ExpectPlaytestStatus(*this, TEXT("Their answer holds for the launch"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
	TestEqual(TEXT("And is the one collected under"), static_cast<int32>(Fixture.Playtest->GetPlaytestConsent()),
		static_cast<int32>(EProtokitePlaytestConsentChoice::VideoOnly));
	return true;
}

/**
 * An answer asked for on every launch is one player's, for one launch: it is not written down, nothing says it was, and a
 * file that cannot be written does not stop the playtest.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerAskOnEveryLaunchSavesNothingTest,
	"Protokite.Playtest.SessionTimer.AskingOnEveryLaunchWritesNoAnswerDown",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerAskOnEveryLaunchSavesNothingTest::RunTest(const FString& Parameters)
{
	for (const bool bAskOnEveryLaunch : { true, false })
	{
		FScopedPlaytestSettings Settings(true, UsableUrl);
		FScopedSessionLength Length(0.f, bAskOnEveryLaunch);
		FPlaytestFixture Fixture;
		IFileManager::Get().Delete(*Fixture.ConsentFilePath);
		Fixture.StartFlock();
		{
			FPlaytestLogCapture Capture;
			TestTrue(TEXT("The player answers"), Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::VideoOnly));
			ExpectPlaytestStatus(*this, TEXT("The answer holds"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
			TestEqual(TEXT("It is written down only when it is for the next launch too"),
				IFileManager::Get().FileExists(*Fixture.ConsentFilePath), !bAskOnEveryLaunch);
			TestEqual(TEXT("And said to be kept only then"), Capture.LinesContaining(TEXT("The answer is kept in")).Num(), bAskOnEveryLaunch ? 0 : 1);
			TestEqual(TEXT("Otherwise it is said to hold until the game is closed"),
				Capture.LinesContaining(TEXT("holds until the game is closed")).Num(), bAskOnEveryLaunch ? 1 : 0);
		}
		// A folder where the file goes: nothing can be saved there.
		IFileManager::Get().Delete(*Fixture.ConsentFilePath);
		IFileManager::Get().MakeDirectory(*Fixture.ConsentFilePath);
		TestEqual(TEXT("A file that cannot be written matters only to an answer that is kept"),
			Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::PlayDataOnly), bAskOnEveryLaunch);
	}
	return true;
}

/** The feedback form's key and the timer's may be a mouse button, which arrives as another kind of event than a key. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestKeyWatcherTest,
	"Protokite.Playtest.KeyWatcher.AKeyOrAMouseButton",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestKeyWatcherTest::RunTest(const FString& Parameters)
{
	if (!TestTrue(TEXT("Precondition: there is a Slate application"), FSlateApplication::IsInitialized()))
	{
		return true;
	}
	FSlateApplication& Slate = FSlateApplication::Get();
	const auto Click = [](const FKey& Button)
	{
		return FPointerEvent(0, FVector2D::ZeroVector, FVector2D::ZeroVector, TSet<FKey>({ Button }), Button, 0.f, FModifierKeysState());
	};
	const auto Press = [](const FKey& Key, bool bRepeat = false) { return FKeyEvent(Key, FModifierKeysState(), 0, bRepeat, 0, 0); };

	int32 Presses = 0;
	bool bTakesIt = true;
	const TSharedRef<FProtokitePlaytestKeyWatcher> Middle = MakeShared<FProtokitePlaytestKeyWatcher>(EKeys::MiddleMouseButton,
		[&Presses, &bTakesIt]() { ++Presses; return bTakesIt; });
	TestTrue(TEXT("The button it watches for is taken"), Middle->HandleMouseButtonDownEvent(Slate, Click(EKeys::MiddleMouseButton)));
	TestEqual(TEXT("And counted"), Presses, 1);
	TestTrue(TEXT("So is the second of two quick presses"), Middle->HandleMouseButtonDoubleClickEvent(Slate, Click(EKeys::MiddleMouseButton)));
	TestEqual(TEXT("Counted too"), Presses, 2);
	TestFalse(TEXT("Another button is the game's"), Middle->HandleMouseButtonDownEvent(Slate, Click(EKeys::RightMouseButton)));
	TestFalse(TEXT("So is a key"), Middle->HandleKeyDownEvent(Slate, Press(EKeys::F9)));
	TestEqual(TEXT("Neither is counted"), Presses, 2);
	bTakesIt = false;
	TestFalse(TEXT("A press nothing was done with goes on to the game"), Middle->HandleMouseButtonDownEvent(Slate, Click(EKeys::MiddleMouseButton)));

	Presses = 0;
	bTakesIt = true;
	const TSharedRef<FProtokitePlaytestKeyWatcher> Key = MakeShared<FProtokitePlaytestKeyWatcher>(EKeys::F9,
		[&Presses, &bTakesIt]() { ++Presses; return bTakesIt; });
	TestTrue(TEXT("A key works as before"), Key->HandleKeyDownEvent(Slate, Press(EKeys::F9)));
	TestFalse(TEXT("Held down, it counts once"), Key->HandleKeyDownEvent(Slate, Press(EKeys::F9, /*bRepeat*/ true)));
	TestEqual(TEXT("One press"), Presses, 1);
	return true;
}

/**
 * The session-ended screen outlives a level change, and the game under it must stay stopped: the new level arrives unpaused
 * with a player controller of its own. Only a running game has the viewport the screen is drawn in.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionEndedLevelChangeTest,
	"Protokite.Playtest.SessionTimer.AnEndedSessionStaysPausedAfterALevelChange",
	EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionEndedLevelChangeTest::RunTest(const FString& Parameters)
{
	UGameInstance* Running = nullptr;
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		if (Context.WorldType == EWorldType::Game && Context.OwningGameInstance != nullptr && Context.GameViewport != nullptr)
		{
			Running = Context.OwningGameInstance;
		}
	}
	UWorld* World = Running != nullptr ? Running->GetWorld() : nullptr;
	APlayerController* Player = Running != nullptr ? Running->GetFirstLocalPlayerController() : nullptr;
	if (!TestTrue(TEXT("Precondition: a game is running, with a player"), World != nullptr && Player != nullptr))
	{
		return true;
	}
	const bool bCursorBefore = Player->bShowMouseCursor;
	ON_SCOPE_EXIT
	{
		UGameplayStatics::SetGamePaused(World, false);
		Player->bShowMouseCursor = bCursorBefore;
	};
	const auto ArriveInANewLevel = [World, Player]()
	{
		UGameplayStatics::SetGamePaused(World, false);
		Player->bShowMouseCursor = false;
		Player->SetInputMode(FInputModeGameOnly());
	};

	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(10.f);
	{
		FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::VideoAndPlayData, Running);
		const FSessionClock Clock(Fixture);
		AnswerConfigWithNoForm(Fixture);
		Fixture.StartFlock();
		Fixture.RegisterFlockSession(FirstFlockSessionId);

		ArriveInANewLevel();
		FCoreUObjectDelegates::PostLoadMapWithWorld.Broadcast(World);
		TestFalse(TEXT("Counter-case: a level change while the session is open is left alone"), World->IsPaused());

		Clock.Pass(600.0);
		TestTrue(TEXT("Precondition: time up pauses the game under the session-ended screen"), World->IsPaused());

		ArriveInANewLevel();
		{
			FScopedTestWorld OtherGame(TEXT("OtherGame"), NewObject<UGameInstance>(GetTransientPackage()));
			FCoreUObjectDelegates::PostLoadMapWithWorld.Broadcast(OtherGame.World);
		}
		TestFalse(TEXT("Counter-case: another game's level change is not this one's"), World->IsPaused());

		FCoreUObjectDelegates::PostLoadMapWithWorld.Broadcast(World);
		TestTrue(TEXT("The new level is paused"), World->IsPaused());
		TestTrue(TEXT("And its player's input goes to the screen, with a cursor"), Player->bShowMouseCursor);
	}
	ArriveInANewLevel();
	FCoreUObjectDelegates::PostLoadMapWithWorld.Broadcast(World);
	TestFalse(TEXT("Nothing is left behind once the playtest is gone"), World->IsPaused());
	return true;
}

/** The counter-case: a build that does not ask at all is not made to by the every-launch setting, and still reads a saved answer. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerAskOnEveryLaunchNotAskingTest,
	"Protokite.Playtest.SessionTimer.AskingOnEveryLaunchChangesNothingInABuildThatDoesNotAsk",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerAskOnEveryLaunchNotAskingTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl, /*bAskThePlayerForPlaytestConsent*/ false);
	FScopedSessionLength Length(0.f, /*bAskOnEveryLaunch*/ true);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::PlayDataOnly);
	Fixture.StartFlock();

	ExpectPlaytestStatus(*this, TEXT("Nobody is asked"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
	TestEqual(TEXT("And the saved answer is still the one collected under"), static_cast<int32>(Fixture.Playtest->GetPlaytestConsent()),
		static_cast<int32>(EProtokitePlaytestConsentChoice::PlayDataOnly));
	return true;
}

/**
 * A build that asks on every launch says so in the "What's collected?" pop-up. Telling a booth's player that their answer
 * is saved for next time would be untrue: the next launch is another player's, and asks again.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerPopUpAnswerTest,
	"Protokite.Playtest.SessionTimer.AskingOnEveryLaunchThePopUpSaysSo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerPopUpAnswerTest::RunTest(const FString& Parameters)
{
	const TArray<FProtokitePlaytestCollectedPart> Kept = SProtokitePlaytestConsentWidget::GetWhatIsCollected();
	const TArray<FProtokitePlaytestCollectedPart> AskedAgain = SProtokitePlaytestConsentWidget::GetWhatIsCollected(/*bAskedOnEveryLaunch*/ true);
	if (!TestEqual(TEXT("The pop-up has the same parts either way"), AskedAgain.Num(), Kept.Num()) || Kept.Num() == 0)
	{
		return false;
	}

	TestEqualSensitive(TEXT("An answer that is kept says so"), Kept.Last().Explanation, TEXT("Saved on this device for next time."));
	TestEqualSensitive(TEXT("An answer asked for on every launch says that"), AskedAgain.Last().Explanation,
		TEXT("Asked again every time the game starts."));
	for (int32 Index = 0; Index < Kept.Num(); ++Index)
	{
		TestEqualSensitive(*FString::Printf(TEXT("Part %d keeps its title"), Index), AskedAgain[Index].Title, Kept[Index].Title);
		if (Index < Kept.Num() - 1)
		{
			TestEqualSensitive(*FString::Printf(TEXT("Part %d says what it said"), Index), AskedAgain[Index].Explanation, Kept[Index].Explanation);
		}
	}
	return true;
}

/** The timer shows the time left as M:SS in Western digits, rounded up to the whole second, with minutes past 59 as they are. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerTimeLeftTest,
	"Protokite.Playtest.SessionTimer.TheTimeLeftReadsMinutesAndSeconds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerTimeLeftTest::RunTest(const FString& Parameters)
{
	TestEqualSensitive(TEXT("Five minutes start at 5:00"), SProtokitePlaytestSessionTimerWidget::FormatTimeLeft(300.0), TEXT("5:00"));
	TestEqualSensitive(TEXT("Half a second in it still reads 5:00"), SProtokitePlaytestSessionTimerWidget::FormatTimeLeft(299.5), TEXT("5:00"));
	TestEqualSensitive(TEXT("A second in it reads 4:59"), SProtokitePlaytestSessionTimerWidget::FormatTimeLeft(299.0), TEXT("4:59"));
	TestEqualSensitive(TEXT("Ten minutes"), SProtokitePlaytestSessionTimerWidget::FormatTimeLeft(600.0), TEXT("10:00"));
	TestEqualSensitive(TEXT("Minutes run past 59"), SProtokitePlaytestSessionTimerWidget::FormatTimeLeft(4500.0), TEXT("75:00"));
	TestEqualSensitive(TEXT("Seconds keep two digits"), SProtokitePlaytestSessionTimerWidget::FormatTimeLeft(65.0), TEXT("1:05"));
	TestEqualSensitive(TEXT("The last fraction of a second reads 0:01"), SProtokitePlaytestSessionTimerWidget::FormatTimeLeft(0.2), TEXT("0:01"));
	TestEqualSensitive(TEXT("Time up reads 0:00"), SProtokitePlaytestSessionTimerWidget::FormatTimeLeft(0.0), TEXT("0:00"));
	TestEqualSensitive(TEXT("And never less"), SProtokitePlaytestSessionTimerWidget::FormatTimeLeft(-3.0), TEXT("0:00"));
	return true;
}

/** The timer settings start shown, at the top centre, medium, solid and with no hide key. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerDefaultsTest,
	"Protokite.Playtest.SessionTimer.TheTimerSettingsDefaults",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerDefaultsTest::RunTest(const FString& Parameters)
{
	const UProtokitePlaytestSettings* Defaults = NewObject<UProtokitePlaytestSettings>(GetTransientPackage());
	TestTrue(TEXT("Show Session Timer is on"), Defaults->bShowSessionTimer);
	TestEqual(TEXT("Session Timer Position is Top Center"), static_cast<int32>(Defaults->SessionTimerPosition),
		static_cast<int32>(EProtokitePlaytestSessionTimerPosition::TopCenter));
	TestEqual(TEXT("Session Timer Size is Medium"), static_cast<int32>(Defaults->SessionTimerSize),
		static_cast<int32>(EProtokitePlaytestSessionTimerSize::Medium));
	TestEqual(TEXT("Session Timer Opacity is 1"), Defaults->SessionTimerOpacity, 1.f);
	TestFalse(TEXT("Session Timer Hide Key is none"), Defaults->SessionTimerHideKey.IsValid());
	TestTrue(TEXT("Start Session Timer Automatically is on"), Defaults->bStartSessionTimerAutomatically);
	return true;
}

/**
 * The timer is on screen from the player's answer, when the count starts, until the time is up, when it goes as the form
 * opens. No test has a viewport, so this reads what the timer would show: its text, empty while it shows nothing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerOnScreenTest,
	"Protokite.Playtest.SessionTimer.TheTimerShowsFromTheAnswerUntilTimeUp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerOnScreenTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(5.f);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::NotAnswered);
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	TestEqualSensitive(TEXT("Nothing shows while the question waits"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT(""));

	TestTrue(TEXT("The player answers"), Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::VideoAndPlayData));
	TestEqualSensitive(TEXT("The count starts at 5:00"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT("5:00"));
	Clock.Pass(0.5);
	TestEqualSensitive(TEXT("Rounded up to the whole second"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT("5:00"));
	Clock.Pass(0.5);
	TestEqualSensitive(TEXT("A second in"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT("4:59"));
	Clock.Pass(298.0);
	TestEqualSensitive(TEXT("A second left"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT("0:01"));
	Clock.Pass(1.0);
	TestTrue(TEXT("Precondition: the time is up"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());
	TestEqualSensitive(TEXT("And the timer is gone"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT(""));
	return true;
}

/** Show Session Timer off: the count runs and ends the session as before, and nothing is shown. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerHiddenBySettingTest,
	"Protokite.Playtest.SessionTimer.ShowSessionTimerOffShowsNothing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerHiddenBySettingTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(5.f, /*bAskOnEveryLaunch*/ false, /*bShowSessionTimer*/ false);
	FPlaytestFixture Fixture;
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	TestTrue(TEXT("The count runs"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	TestEqualSensitive(TEXT("Nothing shows"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT(""));
	Clock.Pass(300.0);
	TestTrue(TEXT("And the time still ends the session"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());
	return true;
}

/** Session Timer Hide Key hides the timer and shows it again; the count goes on meanwhile. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerHideKeyTest,
	"Protokite.Playtest.SessionTimer.TheHideKeyHidesAndShowsTheTimer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerHideKeyTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(5.f);
	FPlaytestFixture Fixture;
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	TestEqualSensitive(TEXT("Precondition: the timer shows"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT("5:00"));

	Fixture.Playtest->PressSessionTimerHideKeyForTesting();
	TestEqualSensitive(TEXT("The key hides it"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT(""));
	Clock.Pass(10.0);
	Fixture.Playtest->PressSessionTimerHideKeyForTesting();
	TestEqualSensitive(TEXT("Pressed again it shows the time that went on"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT("4:50"));
	return true;
}

/** The timer never takes input or focus, is drawn as solid as the setting says within 0.2 to 1, and Medium is the form title's size. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerWidgetTest,
	"Protokite.Playtest.SessionTimer.TheTimerTakesNoInput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerWidgetTest::RunTest(const FString& Parameters)
{
	const TSharedRef<SProtokitePlaytestSessionTimerWidget> Timer = SNew(SProtokitePlaytestSessionTimerWidget)
		.Text(FText::FromString(TEXT("4:59")))
		.Position(EProtokitePlaytestSessionTimerPosition::BottomRight)
		.Size(EProtokitePlaytestSessionTimerSize::Large)
		.Opacity(0.4f);
	TestTrue(TEXT("Clicks pass through it"), Timer->GetVisibility() == EVisibility::HitTestInvisible);
	TestFalse(TEXT("It takes no keyboard focus"), Timer->SupportsKeyboardFocus());
	TestEqual(TEXT("It is drawn at the opacity given"), Timer->GetRenderOpacity(), 0.4f);

	const TSharedRef<SProtokitePlaytestSessionTimerWidget> Faint = SNew(SProtokitePlaytestSessionTimerWidget).Opacity(0.05f);
	TestEqual(TEXT("Never fainter than 0.2"), Faint->GetRenderOpacity(), 0.2f);

	TestEqual(TEXT("Medium is the form title's size"), SProtokitePlaytestSessionTimerWidget::GetFontSize(EProtokitePlaytestSessionTimerSize::Medium), 22);
	TestTrue(TEXT("Small is smaller"), SProtokitePlaytestSessionTimerWidget::GetFontSize(EProtokitePlaytestSessionTimerSize::Small) < 22);
	TestTrue(TEXT("Large is larger"), SProtokitePlaytestSessionTimerWidget::GetFontSize(EProtokitePlaytestSessionTimerSize::Large) > 22);
	return true;
}

/** Start Session Timer Automatically off: a loaded, answered playtest counts nothing until the game calls Start Session Timer. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerWaitsForTheCallTest,
	"Protokite.Playtest.SessionTimer.StartingItYourselfCountsNothingUntilTheCall",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerWaitsForTheCallTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(10.f, /*bAskOnEveryLaunch*/ false, /*bShowSessionTimer*/ true, /*bStartAutomatically*/ false);
	FPlaytestFixture Fixture;
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	ExpectPlaytestStatus(*this, TEXT("Precondition: the playtest is loaded and answered"), Fixture.Playtest->GetStatus(),
		EProtokitePlaytestStatus::Ready);

	TestFalse(TEXT("Nothing is counted"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	TestEqualSensitive(TEXT("Nothing shows"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT(""));
	Clock.Pass(3600.0);
	TestFalse(TEXT("So an hour ends nothing"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());

	TestTrue(TEXT("The game starts the timer"), Fixture.Playtest->StartSessionTimer());
	TestTrue(TEXT("It counts from the call"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	Clock.Pass(599.0);
	TestFalse(TEXT("A second short of ten minutes it is not up"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());
	Clock.Pass(1.0);
	TestTrue(TEXT("At ten minutes it is"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());
	return true;
}

/** A call before the player has answered is kept, and the count starts at the answer, never before it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerCallBeforeTheAnswerTest,
	"Protokite.Playtest.SessionTimer.ACallBeforeTheAnswerStartsTheCountAtTheAnswer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerCallBeforeTheAnswerTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(10.f, /*bAskOnEveryLaunch*/ false, /*bShowSessionTimer*/ true, /*bStartAutomatically*/ false);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::NotAnswered);
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	ExpectPlaytestStatus(*this, TEXT("Precondition: the player is being asked"), Fixture.Playtest->GetStatus(),
		EProtokitePlaytestStatus::WaitingForPlayerConsent);

	TestTrue(TEXT("The call is taken"), Fixture.Playtest->StartSessionTimer());
	TestFalse(TEXT("But nothing is counted while the question waits"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	Clock.Pass(3600.0);
	TestFalse(TEXT("So an hour at the question ends nothing"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());

	TestTrue(TEXT("The player answers"), Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::Nothing));
	TestTrue(TEXT("The count starts at the answer"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	Clock.Pass(600.0);
	TestTrue(TEXT("And ten minutes later it is up"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());
	return true;
}

/**
 * With Start Session Timer Automatically on, a call before the count has started is taken and changes nothing: the count
 * still starts at the answer, once. A call once it counts, a second call included, is refused and says why.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerCallTwiceTest,
	"Protokite.Playtest.SessionTimer.ACallOnceItCountsIsRefused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerCallTwiceTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(10.f);
	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::NotAnswered);
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	FPlaytestLogCapture Log;

	TestTrue(TEXT("A call before the count starts is taken"), Fixture.Playtest->StartSessionTimer());
	TestFalse(TEXT("And starts nothing before the answer"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	TestTrue(TEXT("The player answers"), Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::VideoAndPlayData));
	TestEqualSensitive(TEXT("The count starts at the answer"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT("10:00"));

	Clock.Pass(60.0);
	TestFalse(TEXT("A call once it counts is refused"), Fixture.Playtest->StartSessionTimer());
	TestFalse(TEXT("And so is another"), Fixture.Playtest->StartSessionTimer());
	TestEqual(TEXT("Each says why, and names the setting to turn off"), Log.LinesContaining(TEXT("The session timer is not started: it is already counting, because Start Session Timer Automatically is on")).Num(), 2);
	TestEqualSensitive(TEXT("And the count goes on where it was"), Fixture.Playtest->GetSessionTimerTextForTesting(), TEXT("9:00"));
	return true;
}

/** Session Length at 0 has nothing to count: the call is refused, says how to set a length, and nothing is counted. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerCallWithNoLengthTest,
	"Protokite.Playtest.SessionTimer.ACallWithNoSessionLengthIsRefused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerCallWithNoLengthTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(0.f, /*bAskOnEveryLaunch*/ false, /*bShowSessionTimer*/ true, /*bStartAutomatically*/ false);
	FPlaytestFixture Fixture;
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	FPlaytestLogCapture Log;

	TestFalse(TEXT("The call is refused"), Fixture.Playtest->StartSessionTimer());
	TestEqual(TEXT("It says how to set a length"), Log.LinesContaining(TEXT("Session Length (Minutes) is not a number above 0, which is no limit. Set it above 0")).Num(), 1);
	const TArray<FPlaytestLogCapture::FLine> Lines = Log.LinesAtLogOrLouder();
	TestTrue(TEXT("It is a warning"), Lines.ContainsByPredicate([](const FPlaytestLogCapture::FLine& Line)
		{ return Line.Verbosity == ELogVerbosity::Warning && Line.Message.Contains(TEXT("The session timer is not started")); }));
	TestFalse(TEXT("Nothing is counted"), Fixture.Playtest->IsSessionTimerRunningForTesting());

	// A length that is not a number has nothing to count either.
	FScopedSessionLength NotANumber(FMath::Sqrt(-1.f), /*bAskOnEveryLaunch*/ false, /*bShowSessionTimer*/ true, /*bStartAutomatically*/ false);
	TestFalse(TEXT("A length that is not a number is refused"), Fixture.Playtest->StartSessionTimer());
	TestFalse(TEXT("Still nothing is counted"), Fixture.Playtest->IsSessionTimerRunningForTesting());

	FScopedSessionLength Infinite(std::numeric_limits<float>::infinity(), /*bAskOnEveryLaunch*/ false, /*bShowSessionTimer*/ true, /*bStartAutomatically*/ false);
	TestFalse(TEXT("An infinite length is refused"), Fixture.Playtest->StartSessionTimer());
	TestFalse(TEXT("And nothing is counted"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	return true;
}

/** With the setting on, a length that is not a finite number counts nothing at the answer either: it is no limit, like 0. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerNotFiniteTest,
	"Protokite.Playtest.SessionTimer.ALengthThatIsNotAFiniteNumberIsNoLimit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerNotFiniteTest::RunTest(const FString& Parameters)
{
	const float NotFinite[] = { FMath::Sqrt(-1.f), std::numeric_limits<float>::infinity() };
	for (const float Minutes : NotFinite)
	{
		FScopedPlaytestSettings Settings(true, UsableUrl);
		FScopedSessionLength Length(Minutes);
		FPlaytestFixture Fixture;
		AnswerConfigWithNoForm(Fixture);
		Fixture.StartFlock();
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		ExpectSessionState(*this, TEXT("Precondition: the session is open"), Fixture.Playtest->GetPlaytestSessionState(),
			EProtokitePlaytestSessionState::Started);
		TestFalse(FString::Printf(TEXT("No time is counted for %f"), Minutes), Fixture.Playtest->IsSessionTimerRunningForTesting());
	}
	return true;
}

/** With the setting off, a second call says to call it once, at the moment the time should start. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerSecondCallWithSettingOffTest,
	"Protokite.Playtest.SessionTimer.ASecondCallWithTheSettingOffSaysToCallOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerSecondCallWithSettingOffTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(10.f, /*bAskOnEveryLaunch*/ false, /*bShowSessionTimer*/ true, /*bStartAutomatically*/ false);
	FPlaytestFixture Fixture;
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	TestTrue(TEXT("Precondition: the first call starts it"), Fixture.Playtest->StartSessionTimer());
	FPlaytestLogCapture Log;
	TestFalse(TEXT("A second call is refused"), Fixture.Playtest->StartSessionTimer());
	TestEqual(TEXT("It says to call it once"), Log.LinesContaining(TEXT("it is already counting. It counts once a launch: call this once")).Num(), 1);
	return true;
}

/** Once the time has run out, which ends the launch's session, a call is refused and says the next launch counts again. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerCallAfterTimeUpTest,
	"Protokite.Playtest.SessionTimer.ACallAfterTimeUpIsRefused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerCallAfterTimeUpTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(10.f, /*bAskOnEveryLaunch*/ false, /*bShowSessionTimer*/ true, /*bStartAutomatically*/ false);
	FPlaytestFixture Fixture;
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	TestTrue(TEXT("Precondition: the game starts the timer"), Fixture.Playtest->StartSessionTimer());
	Clock.Pass(600.0);
	TestTrue(TEXT("Precondition: the time is up and ended the session"), Fixture.Playtest->HasSessionLengthEndedTheSessionForTesting());
	FPlaytestLogCapture Log;

	TestFalse(TEXT("A call is refused"), Fixture.Playtest->StartSessionTimer());
	TestEqual(TEXT("It says the time ran out"), Log.LinesContaining(TEXT("Session Length already ran out this launch")).Num(), 1);
	TestFalse(TEXT("Nothing is counted again"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	Clock.Pass(3600.0);
	TestEqual(TEXT("And the session was ended once"), Fixture.SessionEnds(), 1);
	return true;
}

/** A call belongs to its launch: the next game instance, with the setting off, counts nothing until it is called again. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestSessionTimerCallIsTheLaunchsTest,
	"Protokite.Playtest.SessionTimer.ACallLastsForItsLaunchOnly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestSessionTimerCallIsTheLaunchsTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedSessionLength Length(10.f, /*bAskOnEveryLaunch*/ false, /*bShowSessionTimer*/ true, /*bStartAutomatically*/ false);
	{
		FPlaytestFixture Earlier(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::NotAnswered);
		AnswerConfigWithNoForm(Earlier);
		Earlier.StartFlock();
		TestTrue(TEXT("The earlier launch asks for the timer before its player answers"), Earlier.Playtest->StartSessionTimer());
	}

	FPlaytestFixture Fixture(/*bTurnRetriesOff*/ true, /*bUseTestIdentitySources*/ true, EProtokitePlaytestConsentChoice::NotAnswered);
	const FSessionClock Clock(Fixture);
	AnswerConfigWithNoForm(Fixture);
	Fixture.StartFlock();
	TestTrue(TEXT("This launch's player answers"), Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::VideoAndPlayData));
	TestFalse(TEXT("Nothing is counted: the call was the earlier launch's"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	TestTrue(TEXT("Called again"), Fixture.Playtest->StartSessionTimer());
	TestTrue(TEXT("It counts"), Fixture.Playtest->IsSessionTimerRunningForTesting());
	return true;
}

#endif
