// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"
#include "Misc/FlockEngineCompat.h"

#if WITH_AUTOMATION_TESTS

#include "ProtokitePlaytestSettings.h"
#include "ProtokitePlaytestSubsystem.h"
#include "SProtokitePlaytestConsentWidget.h"
#include "Tests/ProtokitePlaytestSubsystemTestSupport.h"
#include "Tests/ProtokitePlaytestTestSupport.h"

using namespace ProtokitePlaytestSubsystemTesting;
using namespace ProtokitePlaytestFixtures;

namespace
{
	/** Sets Session Length, Ask For Playtest Consent On Every Launch and Show Session Timer for one test and puts the previous values back. */
	struct FScopedSessionLength
	{
		UProtokitePlaytestSettings* Settings = GetMutableDefault<UProtokitePlaytestSettings>();
		float SavedMinutes = Settings->SessionLengthMinutes;
		bool bSavedAskOnEveryLaunch = Settings->bAskForPlaytestConsentOnEveryLaunch;
		bool bSavedShowSessionTimer = Settings->bShowSessionTimer;

		explicit FScopedSessionLength(float Minutes, bool bAskOnEveryLaunch = false, bool bShowSessionTimer = true)
		{
			Settings->SessionLengthMinutes = Minutes;
			Settings->bAskForPlaytestConsentOnEveryLaunch = bAskOnEveryLaunch;
			Settings->bShowSessionTimer = bShowSessionTimer;
		}

		~FScopedSessionLength()
		{
			Settings->SessionLengthMinutes = SavedMinutes;
			Settings->bAskForPlaytestConsentOnEveryLaunch = bSavedAskOnEveryLaunch;
			Settings->bShowSessionTimer = bSavedShowSessionTimer;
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
	ExpectPlaytestStatus(*this, TEXT("Their answer holds for the launch"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
	TestEqual(TEXT("And is the one collected under"), static_cast<int32>(Fixture.Playtest->GetPlaytestConsent()),
		static_cast<int32>(EProtokitePlaytestConsentChoice::VideoOnly));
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

/** The five timer settings start shown, at the top centre, medium, solid and with no hide key. */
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

#endif
