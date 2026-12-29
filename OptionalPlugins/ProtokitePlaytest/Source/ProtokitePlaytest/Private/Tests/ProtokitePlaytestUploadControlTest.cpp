// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"
#include "Misc/FlockEngineCompat.h"

#if WITH_AUTOMATION_TESTS

#include "ProtokitePlaytestLibrary.h"
#include "ProtokitePlaytestSubsystem.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ProtokitePlaytestRecordingsFolder.h"
#include "ProtokitePlaytestSelfTest.h"
#include "Tests/ProtokitePlaytestFakeFileUploader.h"
#include "Tests/ProtokitePlaytestRecordingUploadTestSupport.h"
#include "Tests/ProtokitePlaytestSubsystemTestSupport.h"
#include "Tests/ProtokitePlaytestTestSupport.h"
#if WITH_PROTOKITE_PLAYTEST_VIDEO
#include "Tests/ProtokitePlaytestVideoTestSupport.h"
#endif

using namespace ProtokitePlaytestSubsystemTesting;
using namespace ProtokitePlaytestFixtures;
using namespace ProtokitePlaytestRecordingUploadTesting;

namespace
{
	/** Sets Start Session And Recording Automatically for one test and puts the previous value back when it ends. */
	struct FScopedStartAutomatically
	{
		UProtokitePlaytestSettings* Settings = GetMutableDefault<UProtokitePlaytestSettings>();
		bool bSaved = Settings->bStartSessionAndRecordingAutomatically;

		explicit FScopedStartAutomatically(bool bStartAutomatically) { Settings->bStartSessionAndRecordingAutomatically = bStartAutomatically; }
		~FScopedStartAutomatically() { Settings->bStartSessionAndRecordingAutomatically = bSaved; }
	};

	/** The id Protokite gives a launch's second session. */
	const FString SecondPlaytestSessionId = TEXT("01KX0PLAYTESTSESSION000002");

	FString UploadLinkBodyFor(const FString& SessionId)
	{
		return EnvelopedLinkBody(FString::Printf(TEXT("http://storage.local/put/%s.webm?signature=abc"), *SessionId));
	}

	/** Hears the session event for a test: each (session id, started) in order. */
	struct FSessionChangesHeard
	{
		TStrongObjectPtr<UProtokitePlaytestSelfTestListener> Listener{ NewObject<UProtokitePlaytestSelfTestListener>() };
		TSharedRef<TArray<TPair<FString, bool>>> Heard = MakeShared<TArray<TPair<FString, bool>>>();

		explicit FSessionChangesHeard(UProtokitePlaytestSubsystem* Playtest)
		{
			const TSharedRef<TArray<TPair<FString, bool>>> Into = Heard;
			Listener->OnSessionChanged = [Into](const FString& SessionId, bool bStarted) { Into->Add({ SessionId, bStarted }); };
			Playtest->OnPlaytestSessionChanged.AddDynamic(Listener.Get(), &UProtokitePlaytestSelfTestListener::HandlePlaytestSessionChanged);
		}
	};

	int32 CountRecordingFiles(const FPlaytestFixture& Fixture)
	{
		TArray<FString> Files;
		IFileManager::Get().FindFilesRecursive(Files, *FPaths::Combine(Fixture.Folder, TEXT("Recordings")), TEXT("*.webm"), true, false);
		return Files.Num();
	}

#if WITH_PROTOKITE_PLAYTEST_VIDEO
	/**
	 * A playtest that records video, with storage and an upload link standing by for both sessions a test may start.
	 * Returns the uploader every upload goes through.
	 */
	TSharedRef<FProtokitePlaytestFakeFileUploader> ReadyToRecord(FPlaytestFixture& Fixture)
	{
		const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = MakeShared<FProtokitePlaytestFakeFileUploader>();
		Uploader->On(TEXT("/put/"));
		Fixture.Playtest->SetFileUploaderForTesting(Uploader);
		Fixture.Transport->Answer(UploadLinkRouteFor(PlaytestSessionId), FProtokitePlaytestFakeTransport::Status(200, UploadLinkBodyFor(PlaytestSessionId)));
		Fixture.Transport->Answer(UploadLinkRouteFor(SecondPlaytestSessionId),
			FProtokitePlaytestFakeTransport::Status(200, UploadLinkBodyFor(SecondPlaytestSessionId)));
		Fixture.Playtest->SetVideoFrameSourceFactoryForTesting([](FIntPoint MaxVideoSize, FString&) -> TSharedPtr<IProtokitePlaytestVideoFrameSource>
		{
			return MakeShared<ProtokitePlaytestVideoTesting::FTestVideoFrameSource>(
				FitVideoSizeInside(FIntPoint(1280, 720), MaxVideoSize));
		});
		Fixture.AnswerConfig(FProtokitePlaytestFakeTransport::Status(200, ConfigBody(GameVersionId, false, /*bVideoRecording*/ true)));
		return Uploader;
	}

	/** Half a second of frames, waiting after each for the worker, so the file has something in it. */
	void RecordHalfASecondOfPlay(FPlaytestFixture& Fixture)
	{
		for (int32 Frame = 0; Frame < 30; ++Frame)
		{
			Fixture.Playtest->TickVideoRecordingForTesting(1.f / 60.f);
			Fixture.Playtest->WaitUntilVideoWrittenForTesting();
		}
	}

	/** Waits for a stopped recording's file and hands the finish over on the next video frame, where an upload begins. */
	void ApplyTheFinishedRecording(FPlaytestFixture& Fixture)
	{
		Fixture.Playtest->WaitUntilVideoWrittenForTesting();
		Fixture.Playtest->TickVideoRecordingForTesting(1.f / 60.f);
	}
#endif
}

/**
 * With Start Session And Recording Automatically off nothing starts by itself, ready as the playtest is; the start calls
 * are what start a session and a recording. The counter-case is the calls themselves, so a build where nothing ever starts
 * fails here too.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlAutomaticOffStartsNothingTest,
	"Protokite.Playtest.UploadControl.AutomaticOffStartsNothingUntilAsked",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlAutomaticOffStartsNothingTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedStartAutomatically Automatic(false);
	FPlaytestFixture Fixture;
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	// Another player signs in: their Flock session is the latest.
	Fixture.RegisterFlockSession(SecondFlockSessionId);
	ExpectPlaytestStatus(*this, TEXT("Ready"), Fixture.Playtest->GetStatus(), EProtokitePlaytestStatus::Ready);
	TestEqual(TEXT("No session starts by itself"), Fixture.SessionStarts(), 0);
	ExpectSessionState(*this, TEXT("Not started"), Fixture.Playtest->GetPlaytestSessionState(), EProtokitePlaytestSessionState::NotStarted);

	TestTrue(TEXT("The game starts one"), Fixture.Playtest->StartPlaytestSession());
	TestEqual(TEXT("It is sent"), Fixture.SessionStarts(), 1);
	TestEqualSensitive(TEXT("Naming the latest Flock session"), StringMember(Fixture.LastSessionStartBody(), TEXT("flock_session_id")),
		FString(SecondFlockSessionId));
	ExpectSessionState(*this, TEXT("Started"), Fixture.Playtest->GetPlaytestSessionState(), EProtokitePlaytestSessionState::Started);
	return true;
}

/** Every refusal of StartPlaytestSession: not ready, one starting, one open, a player who chose nothing. Each says why. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlStartSessionRefusalsTest,
	"Protokite.Playtest.UploadControl.StartingASessionTwiceIsRefused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlStartSessionRefusalsTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	{
		FScopedStartAutomatically Automatic(false);
		FPlaytestFixture Fixture;
		FPlaytestLogCapture Capture;
		TestFalse(TEXT("Not ready before the Flock SDK is"), Fixture.Playtest->StartPlaytestSession());
		TestEqual(TEXT("Saying so, with the status"), Capture.LinesContaining(DescribePlaytestStatus(Fixture.Playtest->GetStatus())).Num(), 1);

		Fixture.StartFlock();
		TestTrue(TEXT("Ready, it is asked for"), Fixture.Playtest->StartPlaytestSession());
		TestEqual(TEXT("And waits for a Flock session"), Fixture.SessionStarts(), 0);
		TestFalse(TEXT("A second ask while it waits is refused"), Fixture.Playtest->StartPlaytestSession());
		TestEqual(TEXT("As already starting"), Capture.LinesContaining(TEXT("one is already starting")).Num(), 1);

		Fixture.RegisterFlockSession(FirstFlockSessionId);
		TestEqual(TEXT("One start is sent"), Fixture.SessionStarts(), 1);
		TestFalse(TEXT("A start while it is open is refused"), Fixture.Playtest->StartPlaytestSession());
		TestEqual(TEXT("As open"), Capture.LinesContaining(TEXT("one is open")).Num(), 1);
		TestEqual(TEXT("Still one start"), Fixture.SessionStarts(), 1);
	}
	{
		// The launch's own start is already asked for while the setting is on.
		FScopedStartAutomatically Automatic(true);
		FPlaytestFixture Fixture;
		Fixture.StartFlock();
		TestFalse(TEXT("With the setting on, the launch's start is already on its way"), Fixture.Playtest->StartPlaytestSession());
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		TestEqual(TEXT("One start"), Fixture.SessionStarts(), 1);
	}
	{
		FScopedStartAutomatically Automatic(false);
		FPlaytestFixture Fixture(true, true, EProtokitePlaytestConsentChoice::Nothing);
		FPlaytestLogCapture Capture;
		Fixture.StartFlock();
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		TestFalse(TEXT("A player who chose nothing gets no session"), Fixture.Playtest->StartPlaytestSession());
		TestEqual(TEXT("Nothing is sent"), Fixture.SessionStarts(), 0);
		TestEqual(TEXT("The reason is the player's answer"),
			Capture.LinesContaining(FString(TEXT("No Protokite session is started: ")) + DescribePlaytestStatus(EProtokitePlaytestStatus::PlayerRefusedPlaytest)).Num(), 1);
	}
	return true;
}

/** After an end, StartPlaytestSession starts a new one, naming the latest Flock session (owner, 2026-11-19). */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlStartAfterEndTest,
	"Protokite.Playtest.UploadControl.StartingAfterAnEndNamesTheLatestFlockSession",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlStartAfterEndTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Fixture;
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	TestTrue(TEXT("Precondition: the first session ends"), Fixture.Playtest->EndPlaytestSession());

	// A later Flock session: the open-session rule kept the first one named, the next start names this one.
	Fixture.RegisterFlockSession(SecondFlockSessionId);
	TestEqual(TEXT("Nothing starts by itself after an end"), Fixture.SessionStarts(), 1);
	Fixture.Transport->Answer(PlaytestSessionStartRoute, FProtokitePlaytestFakeTransport::Status(200, SessionStartBody(SecondPlaytestSessionId)));
	TestTrue(TEXT("The game starts another"), Fixture.Playtest->StartPlaytestSession());
	TestEqual(TEXT("A second start is sent"), Fixture.SessionStarts(), 2);
	TestEqualSensitive(TEXT("Naming the latest Flock session"), StringMember(Fixture.LastSessionStartBody(), TEXT("flock_session_id")),
		FString(SecondFlockSessionId));
	TestEqualSensitive(TEXT("And it is the session now"), Fixture.Playtest->GetPlaytestSessionId(), SecondPlaytestSessionId);

	TestTrue(TEXT("It ends in turn"), Fixture.Playtest->EndPlaytestSession());
	TestEqual(TEXT("Its own end is sent"),
		Fixture.Transport->CountRequestsEndingWith(FString::Printf(TEXT("/%s/end"), *SecondPlaytestSessionId)), 1);
	return true;
}

/**
 * The Blueprint nodes reach the calls: in the running game, under -game, each node's call answers and logs why when it
 * refuses, which a node that found no subsystem never does. Without a playtest subsystem they answer false.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlNodesTest,
	"Protokite.Playtest.UploadControl.BlueprintNodesReachTheCalls",
	EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlNodesTest::RunTest(const FString& Parameters)
{
	TestFalse(TEXT("No context: no session"), UProtokitePlaytestLibrary::StartPlaytestSession(nullptr));
	TestFalse(TEXT("No context: no recording"), UProtokitePlaytestLibrary::StartVideoRecording(nullptr));

	UGameInstance* GameInstance = nullptr;
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		if (Context.WorldType == EWorldType::Game && Context.OwningGameInstance != nullptr)
		{
			GameInstance = Context.OwningGameInstance;
		}
	}
	const UProtokitePlaytestSubsystem* Playtest = GameInstance != nullptr ? GameInstance->GetSubsystem<UProtokitePlaytestSubsystem>() : nullptr;
	if (!TestNotNull(TEXT("A game is running, with its playtest subsystem"), Playtest))
	{
		return false;
	}
	if (Playtest->GetStatus() == EProtokitePlaytestStatus::Ready)
	{
		// A ready playtest would really start them, which a test must not do to the running game.
		AddInfo(TEXT("This project's playtest is ready, so the nodes are not called here."));
		return true;
	}
	FPlaytestLogCapture Capture;
	TestFalse(TEXT("The session node is refused"), UProtokitePlaytestLibrary::StartPlaytestSession(GameInstance->GetWorld()));
	TestEqual(TEXT("By the call, which says why"), Capture.LinesContaining(FString(TEXT("No Protokite session is started: "))
		+ DescribePlaytestStatus(Playtest->GetStatus())).Num(), 1);
	TestFalse(TEXT("The recording node is refused"), UProtokitePlaytestLibrary::StartVideoRecording(GameInstance->GetWorld()));
	TestEqual(TEXT("By the call, which says why"), Capture.LinesContaining(TEXT("No video recording is started")).Num(), 1);
	return true;
}

/**
 * The session event: started with the id once Protokite answers, ended with the same id when the end is sent, after which
 * the id is empty. A failed start raises nothing, and neither does a quit's own end.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlSessionEventTest,
	"Protokite.Playtest.UploadControl.TheSessionEventSaysWhenASessionOpensAndCloses",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlSessionEventTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	{
		FPlaytestFixture Fixture;
		FSessionChangesHeard Sessions(Fixture.Playtest);
		Fixture.StartFlock();
		TestEqual(TEXT("Nothing before a session starts"), Sessions.Heard->Num(), 0);
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		if (TestEqual(TEXT("Started once"), Sessions.Heard->Num(), 1))
		{
			TestEqualSensitive(TEXT("With its id"), (*Sessions.Heard)[0].Key, FString(PlaytestSessionId));
			TestTrue(TEXT("As started"), (*Sessions.Heard)[0].Value);
		}
		TestEqualSensitive(TEXT("The id is readable"), Fixture.Playtest->GetPlaytestSessionId(), FString(PlaytestSessionId));

		TestTrue(TEXT("The game ends it"), Fixture.Playtest->EndPlaytestSession());
		if (TestEqual(TEXT("Ended once"), Sessions.Heard->Num(), 2))
		{
			TestEqualSensitive(TEXT("With the same id"), (*Sessions.Heard)[1].Key, FString(PlaytestSessionId));
			TestFalse(TEXT("As ended"), (*Sessions.Heard)[1].Value);
		}
		TestTrue(TEXT("The id is empty once ended"), Fixture.Playtest->GetPlaytestSessionId().IsEmpty());

		TestTrue(TEXT("Another starts"), Fixture.Playtest->StartPlaytestSession());
		Sessions.Heard->Reset();
		Fixture.Playtest->Deinitialize();
		TestEqual(TEXT("A quit's own end sends the end"), Fixture.SessionEnds(), 2);
		TestEqual(TEXT("And raises nothing"), Sessions.Heard->Num(), 0);
	}
	{
		FScopedStartAutomatically Automatic(false);
		FPlaytestFixture Fixture;
		FSessionChangesHeard Sessions(Fixture.Playtest);
		Fixture.Transport->Answer(PlaytestSessionStartRoute, FProtokitePlaytestFakeTransport::Status(500, TEXT("{\"detail\":\"Internal Server Error\"}")));
		Fixture.StartFlock();
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		TestTrue(TEXT("Precondition: a start is asked for"), Fixture.Playtest->StartPlaytestSession());
		TestEqual(TEXT("Precondition: it was sent"), Fixture.SessionStarts(), 1);
		TestEqual(TEXT("A failed start raises nothing"), Sessions.Heard->Num(), 0);
	}
	return true;
}

#if WITH_PROTOKITE_PLAYTEST_VIDEO

/**
 * Several finished recordings this launch holds count at the size they are, not at the room each reserved to grow into: a
 * launch that records several short parts before any session does not run out of budget. When the budget is truly full,
 * StartVideoRecording says no, with the reason.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlDiskBudgetTest,
	"Protokite.Playtest.UploadControl.HeldRecordingsCountAtTheirSize",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlDiskBudgetTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedStartAutomatically Automatic(false);
	UProtokitePlaytestSettings* Video = GetMutableDefault<UProtokitePlaytestSettings>();
	const int32 SavedBudgetMb = Video->RecordingsDiskBudgetMb;
	const int32 SavedSizeMb = Video->MaxRecordingSizeMb;
	ON_SCOPE_EXIT
	{
		Video->RecordingsDiskBudgetMb = SavedBudgetMb;
		Video->MaxRecordingSizeMb = SavedSizeMb;
	};
	// Room for three recordings at their size limit.
	Video->RecordingsDiskBudgetMb = 3;
	Video->MaxRecordingSizeMb = 1;
	{
		FPlaytestFixture Fixture;
		ReadyToRecord(Fixture);
		Fixture.StartFlock();
		for (int32 Recording = 0; Recording < 5; ++Recording)
		{
			if (!TestTrue(FString::Printf(TEXT("Recording %d starts"), Recording + 1), Fixture.Playtest->StartVideoRecording()))
			{
				break;
			}
			RecordHalfASecondOfPlay(Fixture);
			Fixture.Playtest->StopVideoRecording();
			ApplyTheFinishedRecording(Fixture);
		}
		TestEqual(TEXT("All five are kept, waiting for a session"), CountRecordingFiles(Fixture), 5);
	}
	{
		FPlaytestFixture Fixture;
		FPlaytestLogCapture Capture;
		ReadyToRecord(Fixture);
		Fixture.StartFlock();
		// Another game still recording holds the whole budget.
		FString Error;
		const TSharedPtr<FProtokitePlaytestRecordingRun> StillRunning = FProtokitePlaytestRecordingRun::Create(
			FPaths::Combine(Fixture.Folder, TEXT("Recordings")), EProtokitePlaytestRecordingKind::Playtest, 3 * 1024 * 1024, Error);
		TestTrue(TEXT("Precondition: the other game's run"), StillRunning.IsValid());
		TestFalse(TEXT("No room: the start is refused"), Fixture.Playtest->StartVideoRecording());
		TestEqual(TEXT("Naming the budget"), Capture.LinesContaining(TEXT("Recordings Disk Budget")).Num(), 1);
	}
	return true;
}

/**
 * Ending a session stops its recording, uploads it to that session and sends the end only once the upload has answered.
 * Meanwhile the session is still ending, so neither another end nor a new start gets in.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlEndWaitsForTheUploadTest,
	"Protokite.Playtest.UploadControl.EndingUploadsTheRecordingBeforeTheEnd",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlEndWaitsForTheUploadTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Fixture;
	const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
	Uploader->bDeferred = true;
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	RecordHalfASecondOfPlay(Fixture);
	FUploadUpdatesHeard Heard(Fixture.Playtest);

	TArray<bool> Ended;
	TestTrue(TEXT("The end is taken"), Fixture.Playtest->EndPlaytestSession([&Ended](bool bEnded, const FString&) { Ended.Add(bEnded); }));
	TestFalse(TEXT("The recording stopped"), Fixture.Playtest->IsRecordingVideo());
	TestEqual(TEXT("Its upload began"), Uploader->Uploads.Num(), 1);
	TestEqual(TEXT("To this session"), Uploader->CountUploadsContaining(PlaytestSessionId), 1);
	TestEqual(TEXT("The end waits for its answer"), Fixture.SessionEnds(), 0);
	TestEqual(TEXT("And has not answered"), Ended.Num(), 0);
	TestFalse(TEXT("A second end is refused while it waits"), Fixture.Playtest->EndPlaytestSession());
	TestFalse(TEXT("And so is a new start"), Fixture.Playtest->StartPlaytestSession());

	// A game that starts the next session on hearing the upload: the end has gone by then, so it is not refused.
	TArray<bool> StartedOnTheAnswer;
	UProtokitePlaytestSubsystem* Playtest = Fixture.Playtest;
	const TSharedRef<TArray<FProtokitePlaytestUploadUpdate>> Into = Heard.Heard;
	Heard.Listener->OnUploadChanged = [Into, Playtest, &StartedOnTheAnswer](const FProtokitePlaytestUploadUpdate& Update)
	{
		Into->Add(Update);
		if (Update.State == EProtokitePlaytestUploadState::Uploaded)
		{
			StartedOnTheAnswer.Add(Playtest->StartPlaytestSession());
		}
	};
	Uploader->FlushAll();
	TestEqual(TEXT("The upload answered, so the end is sent"), Fixture.SessionEnds(), 1);
	if (TestEqual(TEXT("The handler tried once"), StartedOnTheAnswer.Num(), 1))
	{
		TestTrue(TEXT("And the next session started"), StartedOnTheAnswer[0]);
	}
	if (TestEqual(TEXT("And answered once"), Ended.Num(), 1))
	{
		TestTrue(TEXT("As ended"), Ended[0]);
	}
	if (TestEqual(TEXT("The upload was heard start and finish"), Heard.Heard->Num(), 2))
	{
		TestTrue(TEXT("Uploaded"), (*Heard.Heard)[1].State == EProtokitePlaytestUploadState::Uploaded);
		TestEqualSensitive(TEXT("To this session"), (*Heard.Heard)[1].PlaytestSessionId, FString(PlaytestSessionId));
	}
	TestEqual(TEXT("A second start was sent"), Fixture.SessionStarts(), 2);
	return true;
}

/**
 * A game that closes while its end waits for an upload still ends the session: the upload cannot finish inside a
 * shutdown, so the end goes at once, and the game's callback hears it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlClosingWhileEndingTest,
	"Protokite.Playtest.UploadControl.ClosingWhileAnEndWaitsSendsTheEnd",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlClosingWhileEndingTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Fixture;
	const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
	Uploader->bDeferred = true;
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	RecordHalfASecondOfPlay(Fixture);

	FUploadUpdatesHeard Heard(Fixture.Playtest);
	FSessionChangesHeard Sessions(Fixture.Playtest);
	TArray<bool> Ended;
	TArray<bool> StartedFromTheCallback;
	UProtokitePlaytestSubsystem* Playtest = Fixture.Playtest;
	TestTrue(TEXT("The end is taken"), Fixture.Playtest->EndPlaytestSession([&Ended, &StartedFromTheCallback, Playtest](bool bEnded, const FString&)
	{
		Ended.Add(bEnded);
		StartedFromTheCallback.Add(Playtest->StartPlaytestSession());
	}));
	TestEqual(TEXT("Precondition: it waits for the upload"), Fixture.SessionEnds(), 0);

	Fixture.Playtest->Deinitialize();
	TestEqual(TEXT("Closing sends the end"), Fixture.SessionEnds(), 1);
	TestEqual(TEXT("And the game hears it"), Ended.Num(), 1);
	TestTrue(TEXT("A start from that callback is refused"), StartedFromTheCallback.Num() == 1 && !StartedFromTheCallback[0]);
	TestEqual(TEXT("So no session is left open"), Fixture.SessionStarts(), 1);
	TestEqual(TEXT("And the closing game hears no session end"), Sessions.Heard->Num(), 0);
	Uploader->FlushAll();
	TestEqual(TEXT("The upload answering later sends no second end"), Fixture.SessionEnds(), 1);
	TestEqual(TEXT("Nor raises anything into the closing game"), Heard.Answers().Num(), 0);
	return true;
}

/** The counter-case: an upload that fails still lets the end go, and the recording is kept on disk. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlEndAfterAFailedUploadTest,
	"Protokite.Playtest.UploadControl.EndingAfterAFailedUploadKeepsTheRecording",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlEndAfterAFailedUploadTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Fixture;
	const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
	Uploader->OnStatus(TEXT("/put/"), 500, TEXT("storage is down"));
	Uploader->bDeferred = true;
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	RecordHalfASecondOfPlay(Fixture);
	FUploadUpdatesHeard Heard(Fixture.Playtest);

	TestTrue(TEXT("The end is taken"), Fixture.Playtest->EndPlaytestSession());
	TestEqual(TEXT("The end waits for the upload"), Fixture.SessionEnds(), 0);
	Uploader->FlushAll();
	TestEqual(TEXT("The failed upload answered, so the end is sent"), Fixture.SessionEnds(), 1);
	if (TestEqual(TEXT("Answered once"), Heard.Answers().Num(), 1))
	{
		TestTrue(TEXT("As kept"), Heard.Answers()[0].State == EProtokitePlaytestUploadState::Kept);
		TestTrue(TEXT("Saying why"), Heard.Answers()[0].WhyNot.Contains(TEXT("500")));
	}
	TestEqual(TEXT("The recording is kept on disk"), CountRecordingFiles(Fixture), 1);
	return true;
}

/**
 * A recording made while no session is open waits for the next one started, and so does a second one made meanwhile
 * (owner, 2026-11-19). Each is answered Kept, with no session, then uploaded once a session starts.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlRecordingsWaitForTheNextSessionTest,
	"Protokite.Playtest.UploadControl.RecordingsMadeWithoutASessionGoToTheNextOne",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlRecordingsWaitForTheNextSessionTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedStartAutomatically Automatic(false);
	FPlaytestFixture Fixture;
	FPlaytestLogCapture Capture;
	const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	FUploadUpdatesHeard Heard(Fixture.Playtest);
	TestFalse(TEXT("Nothing records by itself"), Fixture.Playtest->IsRecordingVideo());

	for (int32 Recording = 0; Recording < 2; ++Recording)
	{
		TestTrue(TEXT("The game starts a recording"), Fixture.Playtest->StartVideoRecording());
		TestFalse(TEXT("A second start while it records is refused"), Fixture.Playtest->StartVideoRecording());
		RecordHalfASecondOfPlay(Fixture);
		TestTrue(TEXT("It stops"), Fixture.Playtest->StopVideoRecording());
		ApplyTheFinishedRecording(Fixture);
	}
	TestEqual(TEXT("Each refusal said why"), Capture.LinesContaining(TEXT("one is already recording")).Num(), 2);
	TestEqual(TEXT("Nothing is uploaded without a session"), Uploader->Uploads.Num(), 0);
	if (TestEqual(TEXT("Both were answered"), Heard.Heard->Num(), 2))
	{
		for (const FProtokitePlaytestUploadUpdate& Update : *Heard.Heard)
		{
			TestTrue(TEXT("As kept"), Update.State == EProtokitePlaytestUploadState::Kept);
			TestTrue(TEXT("With no session"), Update.PlaytestSessionId.IsEmpty());
			TestTrue(TEXT("Waiting for the next one"), Update.WhyNot.Contains(TEXT("next one")));
		}
	}
	TestEqual(TEXT("Both are on disk"), CountRecordingFiles(Fixture), 2);

	Heard.Heard->Reset();
	Uploader->bDeferred = true;
	TestTrue(TEXT("A session starts"), Fixture.Playtest->StartPlaytestSession());
	TestEqual(TEXT("Both are sent to it"), Uploader->CountUploadsContaining(PlaytestSessionId), 2);

	// Its end waits for both answers, not the first.
	TestTrue(TEXT("The session ends"), Fixture.Playtest->EndPlaytestSession());
	Uploader->FlushOne();
	TestEqual(TEXT("One answer is not enough"), Fixture.SessionEnds(), 0);
	Uploader->FlushOne();
	TestEqual(TEXT("Both answered, the end is sent"), Fixture.SessionEnds(), 1);
	TestEqual(TEXT("Each heard start and finish"), Heard.Starts(), 2);
	TestEqual(TEXT("Both uploaded"), Heard.Answers().FilterByPredicate([](const FProtokitePlaytestUploadUpdate& Update)
		{ return Update.State == EProtokitePlaytestUploadState::Uploaded; }).Num(), 2);
	TestEqual(TEXT("And deleted"), CountRecordingFiles(Fixture), 0);
	return true;
}

/**
 * With the setting on, a session the game starts after an end records again (owner, 2026-11-19), and the recording the
 * ended session uploaded is gone from disk before the next one starts. With it off, the new session records nothing by
 * itself.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlEachSessionRecordsTest,
	"Protokite.Playtest.UploadControl.EachSessionStartedRecordsWhileTheSettingIsOn",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlEachSessionRecordsTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	{
		FPlaytestFixture Fixture;
		const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
		Fixture.StartFlock();
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		RecordHalfASecondOfPlay(Fixture);
		TestTrue(TEXT("Precondition: the first session ends"), Fixture.Playtest->EndPlaytestSession());
		TestEqual(TEXT("Its recording was uploaded"), Uploader->Uploads.Num(), 1);
		TestEqual(TEXT("And deleted before anything else starts"), CountRecordingFiles(Fixture), 0);
		TestFalse(TEXT("Nothing records after the end"), Fixture.Playtest->IsRecordingVideo());

		// A recording made between the two sessions never goes to the one that ended: it waits for the next.
		FUploadUpdatesHeard Heard(Fixture.Playtest);
		TestTrue(TEXT("The game records between sessions"), Fixture.Playtest->StartVideoRecording());
		RecordHalfASecondOfPlay(Fixture);
		Fixture.Playtest->StopVideoRecording();
		ApplyTheFinishedRecording(Fixture);
		TestEqual(TEXT("It is not sent to the ended session"), Uploader->Uploads.Num(), 1);
		if (TestEqual(TEXT("It is answered once"), Heard.Heard->Num(), 1))
		{
			TestTrue(TEXT("Kept, waiting for a session"), (*Heard.Heard)[0].PlaytestSessionId.IsEmpty()
				&& (*Heard.Heard)[0].State == EProtokitePlaytestUploadState::Kept);
		}

		Fixture.Transport->Answer(PlaytestSessionStartRoute, FProtokitePlaytestFakeTransport::Status(200, SessionStartBody(SecondPlaytestSessionId)));
		TestTrue(TEXT("The game starts another session"), Fixture.Playtest->StartPlaytestSession());
		TestEqual(TEXT("The one made between sessions goes to it"), Uploader->CountUploadsContaining(SecondPlaytestSessionId), 1);
		TestTrue(TEXT("And the new session records"), Fixture.Playtest->IsRecordingVideo());
		RecordHalfASecondOfPlay(Fixture);
		TestTrue(TEXT("It is sent with its session"), Fixture.Playtest->StopVideoRecordingAndUploadIt());
		TestEqual(TEXT("To the second session too"), Uploader->CountUploadsContaining(SecondPlaytestSessionId), 2);
		TestEqual(TEXT("Each deleted once uploaded, none left"), CountRecordingFiles(Fixture), 0);
	}
	{
		// A session started on the frame the last recording is still being saved records once it is.
		FPlaytestFixture Fixture;
		const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
		Fixture.StartFlock();
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		TestTrue(TEXT("Precondition: the first session ends"), Fixture.Playtest->EndPlaytestSession());
		TestTrue(TEXT("Precondition: a recording between sessions"), Fixture.Playtest->StartVideoRecording());
		RecordHalfASecondOfPlay(Fixture);
		Fixture.Playtest->StopVideoRecording();
		Fixture.Transport->Answer(PlaytestSessionStartRoute, FProtokitePlaytestFakeTransport::Status(200, SessionStartBody(SecondPlaytestSessionId)));
		TestTrue(TEXT("A session starts while it is saved"), Fixture.Playtest->StartPlaytestSession());
		ApplyTheFinishedRecording(Fixture);
		Fixture.Playtest->TickVideoRecordingForTesting(1.f / 60.f);
		TestTrue(TEXT("The new session records once the last one is saved"), Fixture.Playtest->IsRecordingVideo());
		TestEqual(TEXT("And the saved one went to the new session"), Uploader->CountUploadsContaining(SecondPlaytestSessionId), 1);
	}
	{
		FScopedStartAutomatically Automatic(false);
		FPlaytestFixture Fixture;
		ReadyToRecord(Fixture);
		Fixture.StartFlock();
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		TestTrue(TEXT("Precondition: a session starts"), Fixture.Playtest->StartPlaytestSession());
		TestFalse(TEXT("With the setting off, it records nothing by itself"), Fixture.Playtest->IsRecordingVideo());
	}
	return true;
}

/** Every refusal of StartVideoRecording says why: not ready, the player's answer, the playtest's config, a recording still saving. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlStartRecordingRefusalsTest,
	"Protokite.Playtest.UploadControl.StartingARecordingIsRefusedWithTheReason",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlStartRecordingRefusalsTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedStartAutomatically Automatic(false);
	{
		FPlaytestFixture Fixture;
		FPlaytestLogCapture Capture;
		ReadyToRecord(Fixture);
		TestFalse(TEXT("Not ready"), Fixture.Playtest->StartVideoRecording());
		Fixture.StartFlock();
		TestTrue(TEXT("Ready, it starts"), Fixture.Playtest->StartVideoRecording());
		RecordHalfASecondOfPlay(Fixture);
		Fixture.Playtest->StopVideoRecording();
		TestFalse(TEXT("Refused while the last one is still being saved"), Fixture.Playtest->StartVideoRecording());
		TestEqual(TEXT("Saying so"), Capture.LinesContaining(TEXT("still being saved")).Num(), 1);
		ApplyTheFinishedRecording(Fixture);
		TestTrue(TEXT("Once saved, another starts"), Fixture.Playtest->StartVideoRecording());
	}
	{
		FPlaytestFixture Fixture(true, true, EProtokitePlaytestConsentChoice::PlayDataOnly);
		FPlaytestLogCapture Capture;
		ReadyToRecord(Fixture);
		Fixture.StartFlock();
		TestFalse(TEXT("The player's answer does not allow it"), Fixture.Playtest->StartVideoRecording());
		TestEqual(TEXT("Saying so"), Capture.LinesContaining(TEXT("does not allow recording the screen")).Num(), 1);
	}
	{
		FPlaytestFixture Fixture;
		FPlaytestLogCapture Capture;
		ReadyToRecord(Fixture);
		Fixture.AnswerConfig(FProtokitePlaytestFakeTransport::Status(200, ConfigBody(GameVersionId, false, /*bVideoRecording*/ false)));
		Fixture.StartFlock();
		TestFalse(TEXT("The playtest does not record video"), Fixture.Playtest->StartVideoRecording());
		TestEqual(TEXT("Saying so"), Capture.LinesContaining(TEXT("does not record video")).Num(), 1);
	}
	return true;
}

/** Recordings an earlier launch left are reported too, marked as from an earlier launch. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlEarlierLaunchTest,
	"Protokite.Playtest.UploadControl.AnEarlierLaunchsRecordingIsReportedAsSuch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlEarlierLaunchTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Earlier;
	ReadyToRecord(Earlier);
	Earlier.StartFlock();
	Earlier.RegisterFlockSession(FirstFlockSessionId);
	RecordHalfASecondOfPlay(Earlier);
	// The game closes while recording: the recording is kept for a later launch.
	Earlier.Playtest->Deinitialize();

	FPlaytestFixture Next;
	const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Next);
	Next.Playtest->SetVideoRecordingFolderForTesting(FPaths::Combine(Earlier.Folder, TEXT("Recordings")));
	FUploadUpdatesHeard Heard(Next.Playtest);
	Next.StartFlock();
	// What earlier launches left is pushed from a ticker once the Flock SDK is up.
	Heard.TickUntilHeard(5.f);

	TestEqual(TEXT("The earlier recording was uploaded"), Uploader->CountUploadsContaining(PlaytestSessionId), 1);
	if (TestTrue(TEXT("Its start and finish were heard"), Heard.Heard->Num() >= 2 && Heard.Answers().Num() >= 1))
	{
		TestTrue(TEXT("Started first"), (*Heard.Heard)[0].State == EProtokitePlaytestUploadState::Started);
		TestTrue(TEXT("From an earlier launch"), (*Heard.Heard)[0].bFromAnEarlierLaunch);
		TestEqualSensitive(TEXT("To its own session"), (*Heard.Heard)[0].PlaytestSessionId, FString(PlaytestSessionId));
		TestTrue(TEXT("Then uploaded"), Heard.Answers()[0].State == EProtokitePlaytestUploadState::Uploaded);
		TestTrue(TEXT("From an earlier launch"), Heard.Answers()[0].bFromAnEarlierLaunch);
		TestTrue(TEXT("With its bytes"), Heard.Answers()[0].BytesSent > 0);
	}
	return true;
}

namespace
{
	/** Ends the recording in progress with the session still open, its upload held at the first attempt, which storage refuses. */
	TSharedRef<FProtokitePlaytestFakeFileUploader> FirstAttemptOnItsWay(FPlaytestFixture& Fixture)
	{
		const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
		Uploader->OnStatus(TEXT("/put/"), 500, TEXT("storage is down"));
		Uploader->bDeferred = true;
		Fixture.StartFlock();
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		RecordHalfASecondOfPlay(Fixture);
		Fixture.Playtest->StopVideoRecordingAndUploadIt();
		return Uploader;
	}
}

/**
 * A player who takes the screen recording back while its first attempt is failing: nothing is sent a second time, and the
 * recording is deleted. The counter-case, a player who still allows it, gets the second attempt and keeps the recording.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlNoSecondAttemptAfterANoTest,
	"Protokite.Playtest.UploadControl.NothingIsSentAgainAfterThePlayerSaidNo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlNoSecondAttemptAfterANoTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	using EChoice = EProtokitePlaytestConsentChoice;
	const TArray<TArray<EChoice>> EveryAnswer = { { EChoice::Nothing }, { EChoice::PlayDataOnly }, { EChoice::VideoAndPlayData },
		{ EChoice::PlayDataOnly, EChoice::VideoAndPlayData } };
	for (const TArray<EChoice>& Answers : EveryAnswer)
	{
		// A yes after a no is for what comes next: what was recorded before the no is still taken back.
		const bool bStillAllowed = Answers[0] == EChoice::VideoAndPlayData;
		AddInfo(FString::Printf(TEXT("%s Answers given: %d"), *ProtokitePlaytestConsent::Describe(Answers[0]), Answers.Num()));
		FPlaytestFixture Fixture;
		const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = FirstAttemptOnItsWay(Fixture);
		FUploadUpdatesHeard Heard(Fixture.Playtest);
		TestEqual(TEXT("Precondition: the first attempt is on its way"), Uploader->Uploads.Num(), 1);

		const FString Recording = Uploader->Uploads[0].SourcePath;
		for (const EChoice Answer : Answers)
		{
			TestTrue(TEXT("The player answers"), Fixture.Playtest->SetPlaytestConsent(Answer));
		}
		TestTrue(TEXT("A file being sent is not deleted under it"), IFileManager::Get().FileExists(*Recording));
		Uploader->FlushAll();

		TestEqual(TEXT("Attempts made"), Uploader->Uploads.Num(), bStillAllowed ? 2 : 1);
		TestEqual(TEXT("Links asked for"), Fixture.Transport->CountRequestsEndingWith(UploadLinkRouteFor(PlaytestSessionId)), bStillAllowed ? 2 : 1);
		TestEqual(TEXT("The recording is left on disk"), IFileManager::Get().FileExists(*Recording), bStillAllowed);
		if (TestEqual(TEXT("The game that heard it start hears how it ended"), Heard.Answers().Num(), 1))
		{
			TestTrue(TEXT("As not sent"), Heard.Answers()[0].State == EProtokitePlaytestUploadState::Kept);
			TestEqual(TEXT("Because of the player's answer"), Heard.Answers()[0].WhyNot.Contains(TEXT("deleted")), !bStillAllowed);
		}
	}
	return true;
}

/** The no came as the file was being sent and it arrived all the same: the game hears that, and nothing stays on the device. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlNoDuringAnUploadThatArrivesTest,
	"Protokite.Playtest.UploadControl.ANoDuringAnUploadThatArrivesReportsItAsUploaded",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlNoDuringAnUploadThatArrivesTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Fixture;
	const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
	Uploader->bDeferred = true;
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	RecordHalfASecondOfPlay(Fixture);
	FUploadUpdatesHeard Heard(Fixture.Playtest);
	Fixture.Playtest->StopVideoRecordingAndUploadIt();
	Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::Nothing);
	Uploader->FlushAll();
	TestEqual(TEXT("Nothing stays on the device"), CountRecordingFiles(Fixture), 0);
	if (TestEqual(TEXT("Answered once"), Heard.Answers().Num(), 1))
	{
		TestTrue(TEXT("As uploaded, which it was"), Heard.Answers()[0].State == EProtokitePlaytestUploadState::Uploaded);
	}
	return true;
}

/** A link request the server failed to answer waits to be sent again; a no in between stops it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlNoWhileALinkRequestWaitsTest,
	"Protokite.Playtest.UploadControl.ALinkIsNotAskedForAgainAfterThePlayerSaidNo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlNoWhileALinkRequestWaitsTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedFlockRetrySettings Retries(/*RetryMaxRetries*/ 2, /*bRetryUseJitter*/ false);
	for (const bool bSaysNo : { true, false })
	{
		FPlaytestFixture Fixture(/*bTurnRetriesOff*/ false);
		ReadyToRecord(Fixture);
		Fixture.StartFlock();
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		RecordHalfASecondOfPlay(Fixture);
		Fixture.Transport->Answer(UploadLinkRouteFor(PlaytestSessionId), FProtokitePlaytestFakeTransport::Status(500, TEXT("{}")));
		FUploadUpdatesHeard Heard(Fixture.Playtest);
		Fixture.Playtest->StopVideoRecordingAndUploadIt();
		TestEqual(TEXT("Precondition: a link was asked for once"), Fixture.Transport->CountRequestsEndingWith(UploadLinkRouteFor(PlaytestSessionId)), 1);
		if (bSaysNo)
		{
			Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::PlayDataOnly);
		}
		RunPendingPlaytestRetries();
		TestEqual(TEXT("Links asked for"), Fixture.Transport->CountRequestsEndingWith(UploadLinkRouteFor(PlaytestSessionId)), bSaysNo ? 1 : 3);
		TestEqual(TEXT("Recordings left on disk"), CountRecordingFiles(Fixture), bSaysNo ? 0 : 1);
		if (TestEqual(TEXT("Answered once"), Heard.Answers().Num(), 1))
		{
			TestEqual(TEXT("Because of the player's answer"), Heard.Answers()[0].WhyNot.Contains(TEXT("deleted")), bSaysNo);
		}
	}
	return true;
}

/** A no takes back the recording being made, also when a yes follows before its file is finished. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlNoThenYesWhileRecordingTest,
	"Protokite.Playtest.UploadControl.ARecordingStoppedByANoIsNotSentByAYesRightAfter",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlNoThenYesWhileRecordingTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedStartAutomatically Automatic(false);
	for (const bool bSaysNo : { true, false })
	{
		FPlaytestFixture Fixture;
		const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
		Fixture.StartFlock();
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		TestTrue(TEXT("Precondition: a session starts"), Fixture.Playtest->StartPlaytestSession());
		TestTrue(TEXT("Precondition: a recording starts"), Fixture.Playtest->StartVideoRecording());
		RecordHalfASecondOfPlay(Fixture);
		if (bSaysNo)
		{
			Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::PlayDataOnly);
			Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::VideoAndPlayData);
		}
		else
		{
			Fixture.Playtest->StopVideoRecording();
		}
		ApplyTheFinishedRecording(Fixture);
		TestEqual(TEXT("Files sent"), Uploader->Uploads.Num(), bSaysNo ? 0 : 1);
		TestEqual(TEXT("Recordings left on disk"), CountRecordingFiles(Fixture), 0);
		if (bSaysNo)
		{
			TestTrue(TEXT("The yes allows another"), Fixture.Playtest->StartVideoRecording());
			RecordHalfASecondOfPlay(Fixture);
			Fixture.Playtest->StopVideoRecording();
			ApplyTheFinishedRecording(Fixture);
			TestEqual(TEXT("Which is sent"), Uploader->Uploads.Num(), 1);
		}
	}
	return true;
}

/** A game that takes the no in its own handler, as the upload starts, sends nothing. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlNoAsTheUploadStartsTest,
	"Protokite.Playtest.UploadControl.ANoGivenAsTheUploadStartsStopsIt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlNoAsTheUploadStartsTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Fixture;
	const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	RecordHalfASecondOfPlay(Fixture);
	FUploadUpdatesHeard Heard(Fixture.Playtest);
	UProtokitePlaytestSubsystem* Playtest = Fixture.Playtest;
	Heard.Listener->OnUploadChanged = [Playtest, Into = Heard.Heard](const FProtokitePlaytestUploadUpdate& Update)
	{
		Into->Add(Update);
		if (Update.State == EProtokitePlaytestUploadState::Started)
		{
			Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::Nothing);
		}
	};
	Fixture.Playtest->StopVideoRecordingAndUploadIt();
	TestEqual(TEXT("Links asked for"), Fixture.Transport->CountRequestsEndingWith(UploadLinkRouteFor(PlaytestSessionId)), 0);
	TestEqual(TEXT("Files sent"), Uploader->Uploads.Num(), 0);
	TestEqual(TEXT("Recordings left on disk"), CountRecordingFiles(Fixture), 0);
	if (TestEqual(TEXT("Answered once"), Heard.Answers().Num(), 1))
	{
		TestTrue(TEXT("Saying it is deleted"), Heard.Answers()[0].WhyNot.Contains(TEXT("deleted")));
	}
	return true;
}

/** A game closed before the attempt a player's no came during has answered: no later launch finds the recording to send. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlClosingAfterANoTest,
	"Protokite.Playtest.UploadControl.ARecordingTakenBackAsItUploadsIsNotLeftForALaterLaunch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlClosingAfterANoTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	for (const bool bSaysNo : { true, false })
	{
		FPlaytestFixture Fixture;
		const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = FirstAttemptOnItsWay(Fixture);
		if (bSaysNo)
		{
			Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::Nothing);
		}
		Fixture.Playtest->Deinitialize();
		// Lets go of the recording, as the process ending would: one still held is never listed.
		Uploader->FlushAll();
		TestEqual(TEXT("Waiting for a later launch to send"), FProtokitePlaytestRecordingsFolder::FindRecordingsWaitingToUpload(
			FPaths::Combine(Fixture.Folder, TEXT("Recordings"))).Num(), bSaysNo ? 0 : 1);
	}
	return true;
}

/** The answer also stops an attempt still waiting for its link: the link arrives and the file is not sent to it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlNoWhileTheLinkIsOnItsWayTest,
	"Protokite.Playtest.UploadControl.ALinkArrivingAfterThePlayerSaidNoIsNotUsed",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlNoWhileTheLinkIsOnItsWayTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	for (const bool bSaysNo : { true, false })
	{
		FPlaytestFixture Fixture;
		const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
		Fixture.StartFlock();
		Fixture.RegisterFlockSession(FirstFlockSessionId);
		RecordHalfASecondOfPlay(Fixture);
		Fixture.Transport->HoldRepliesToUrlsContaining.Add(UploadLinkRouteFor(PlaytestSessionId));
		Fixture.Playtest->StopVideoRecordingAndUploadIt();
		TestEqual(TEXT("Precondition: a link was asked for"), Fixture.Transport->CountRequestsEndingWith(UploadLinkRouteFor(PlaytestSessionId)), 1);

		Fixture.Playtest->SetPlaytestConsent(bSaysNo ? EProtokitePlaytestConsentChoice::Nothing : EProtokitePlaytestConsentChoice::VideoAndPlayData);
		Fixture.Transport->ReleaseAllHeldReplies();
		TestEqual(TEXT("Files sent"), Uploader->Uploads.Num(), bSaysNo ? 0 : 1);
		TestEqual(TEXT("Recordings left on disk"), CountRecordingFiles(Fixture), 0);
	}
	return true;
}

/**
 * A recording whose upload failed waits on disk. While its session is open the answer is its own player's, so a no deletes
 * it; once the game has ended the session the next answer is the next player's, and leaves it alone.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlNoAfterAFailedUploadTest,
	"Protokite.Playtest.UploadControl.ANoDeletesTheOpenSessionsRecordingAndNoEarlierOne",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlNoAfterAFailedUploadTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	for (const bool bSessionEndedFirst : { false, true })
	{
		FPlaytestFixture Fixture;
		const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = FirstAttemptOnItsWay(Fixture);
		Uploader->FlushAll();
		TestEqual(TEXT("Precondition: the failed recording is kept"), CountRecordingFiles(Fixture), 1);
		if (bSessionEndedFirst)
		{
			TestTrue(TEXT("Precondition: the game ends the session"), Fixture.Playtest->EndPlaytestSession());
		}

		TestTrue(TEXT("The answer is no"), Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::Nothing));
		TestEqual(bSessionEndedFirst ? TEXT("The last player's recording stays") : TEXT("This player's recording is deleted"),
			CountRecordingFiles(Fixture), bSessionEndedFirst ? 1 : 0);
		Fixture.Playtest->Deinitialize();
		TestEqual(TEXT("Waiting for a later launch to send"), FProtokitePlaytestRecordingsFolder::FindRecordingsWaitingToUpload(
			FPaths::Combine(Fixture.Folder, TEXT("Recordings"))).Num(), bSessionEndedFirst ? 1 : 0);
	}
	return true;
}

/** An answer given while an ended session waits for its upload is the next player's: nothing more is sent now, and the recording stays. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlNoWhileTheSessionEndsTest,
	"Protokite.Playtest.UploadControl.ANoWhileTheSessionEndsKeepsTheLastPlayersRecording",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlNoWhileTheSessionEndsTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FPlaytestFixture Fixture;
	const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = FirstAttemptOnItsWay(Fixture);
	FUploadUpdatesHeard Heard(Fixture.Playtest);
	TestTrue(TEXT("The game ends the session"), Fixture.Playtest->EndPlaytestSession());
	TestEqual(TEXT("Precondition: the end waits for the upload"), Fixture.SessionEnds(), 0);

	Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::Nothing);
	Uploader->FlushAll();
	TestEqual(TEXT("No second attempt is made"), Uploader->Uploads.Num(), 1);
	TestEqual(TEXT("The end is sent"), Fixture.SessionEnds(), 1);
	TestEqual(TEXT("The recording stays"), CountRecordingFiles(Fixture), 1);
	if (TestEqual(TEXT("Answered once"), Heard.Answers().Num(), 1))
	{
		TestTrue(TEXT("Saying the player's answer stopped it"), Heard.Answers()[0].WhyNot.Contains(TEXT("no longer allows")));
	}
	return true;
}

/** Made with no session open, a recording is this player's too: a no deletes it, so a later yes does not send it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlNoBeforeASessionTest,
	"Protokite.Playtest.UploadControl.ANoDeletesARecordingWaitingForASession",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlNoBeforeASessionTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	FScopedStartAutomatically Automatic(false);
	FPlaytestFixture Fixture;
	const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Fixture);
	Fixture.StartFlock();
	Fixture.RegisterFlockSession(FirstFlockSessionId);
	TestTrue(TEXT("Precondition: a recording starts"), Fixture.Playtest->StartVideoRecording());
	RecordHalfASecondOfPlay(Fixture);
	Fixture.Playtest->StopVideoRecording();
	ApplyTheFinishedRecording(Fixture);
	TestEqual(TEXT("Precondition: it waits for a session"), CountRecordingFiles(Fixture), 1);

	Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::PlayDataOnly);
	TestEqual(TEXT("It is deleted"), CountRecordingFiles(Fixture), 0);
	Fixture.Playtest->SetPlaytestConsent(EProtokitePlaytestConsentChoice::VideoAndPlayData);
	TestTrue(TEXT("A session starts"), Fixture.Playtest->StartPlaytestSession());
	ExpectSessionState(*this, TEXT("And reached the server"), Fixture.Playtest->GetPlaytestSessionState(), EProtokitePlaytestSessionState::Started);
	TestEqual(TEXT("And nothing recorded before the no is sent to it"), Uploader->Uploads.Num(), 0);
	return true;
}

/**
 * Recordings an earlier launch left are not sent once this launch's player asks for nothing, neither the one whose first
 * attempt just failed nor the ones after it. They stay on disk, as they do when the answer came before the first of them.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestUploadControlEarlierLaunchStopsAtANoTest,
	"Protokite.Playtest.UploadControl.EarlierRecordingsStopBeingSentOnceThePlayerSaysNo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestUploadControlEarlierLaunchStopsAtANoTest::RunTest(const FString& Parameters)
{
	FScopedPlaytestSettings Settings(true, UsableUrl);
	// Play data only still sends them: whoever they show agreed. A game that closed, or a question put again, sends nothing more.
	enum class EWhat : uint8 { Nothing, AskedAgain, GameCloses, PlayDataOnly, VideoAndPlayData };
	for (const EWhat What : { EWhat::Nothing, EWhat::AskedAgain, EWhat::GameCloses, EWhat::PlayDataOnly, EWhat::VideoAndPlayData })
	{
		FPlaytestFixture Next;
		const TSharedRef<FProtokitePlaytestFakeFileUploader> Uploader = ReadyToRecord(Next);
		Uploader->OnStatus(TEXT("/put/"), 500, TEXT("storage is down"));
		Uploader->bDeferred = true;
		TArray<FString> Left;
		for (const TCHAR* Name : { TEXT("20200101-000000-aaaaaaaa"), TEXT("20200101-000001-bbbbbbbb") })
		{
			FString Error;
			const TSharedPtr<FProtokitePlaytestRecordingRun> Run = FProtokitePlaytestRecordingRun::CreateNamedForTesting(
				FPaths::Combine(Next.Folder, TEXT("Recordings")), EProtokitePlaytestRecordingKind::Playtest, Name, 0, Error);
			FProtokitePlaytestRecordingSession Session;
			Session.ProtokiteSessionId = PlaytestSessionId;
			Session.ProtokiteApiUrl = UsableUrl;
			Session.FlockGameVersionId = GameVersionId;
			if (!TestTrue(TEXT("Precondition: an earlier launch left a recording"), Run.IsValid()
				&& FFileHelper::SaveStringToFile(TEXT("video"), *Run->GetVideoFilePath()) && Run->SaveSession(Session, Error)))
			{
				return false;
			}
			Left.Add(Run->GetVideoFilePath());
		}
		FUploadUpdatesHeard Heard(Next.Playtest);
		Next.StartFlock();
		for (float Waited = 0.f; Uploader->Uploads.Num() == 0 && Waited < 5.f; Waited += 0.1f)
		{
			FTSTicker::GetCoreTicker().Tick(0.1f);
		}
		TestEqual(TEXT("Precondition: the first attempt is on its way"), Uploader->Uploads.Num(), 1);

		const bool bStops = What <= EWhat::GameCloses;
		AddInfo(FString::Printf(TEXT("Case %d"), static_cast<int32>(What)));
		if (What == EWhat::GameCloses)
		{
			Next.Playtest->Deinitialize();
		}
		else
		{
			Next.Playtest->SetPlaytestConsent(What == EWhat::Nothing ? EProtokitePlaytestConsentChoice::Nothing
				: What == EWhat::AskedAgain ? EProtokitePlaytestConsentChoice::NotAnswered
				: What == EWhat::PlayDataOnly ? EProtokitePlaytestConsentChoice::PlayDataOnly : EProtokitePlaytestConsentChoice::VideoAndPlayData);
		}
		Uploader->FlushAll();
		TestEqual(TEXT("Attempts made"), Uploader->Uploads.Num(), bStops ? 1 : 4);
		TestEqual(TEXT("Uploads the game heard start"), Heard.Starts(), bStops ? 1 : 2);
		for (const FString& File : Left)
		{
			TestTrue(TEXT("Each stays on disk"), IFileManager::Get().FileExists(*File));
		}
	}
	return true;
}

#endif // WITH_PROTOKITE_PLAYTEST_VIDEO

#endif // WITH_AUTOMATION_TESTS
