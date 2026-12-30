// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"
#include "Misc/FlockEngineCompat.h"
#include "Providers/FlockShopProvider.h"

#if WITH_AUTOMATION_TESTS

#include "Analytics/FlockFileEventCache.h"
#include "Containers/Ticker.h"
#include "Http/FlockHttpModuleAdapter.h"
#include "Http/FlockHttpShutdown.h"
#include "HttpManager.h"
#include "HttpModule.h"
#include "SocketSubsystem.h"
#include "Sockets.h"

#include "Misc/ScopeExit.h"
#include "Tests/Support/FlockAnalyticsProviderFixture.h"
#include "Tests/Support/FlockTestRetries.h"


using namespace FlockAnalyticsProviderTestHelpers;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsConsentGateTest, "Flock.Analytics.Provider.ConsentGate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsConsentGateTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.bRequireExplicitConsent = true;
	FFixture Fix(Config);
	Fix.Provider->Initialize();

	// Consent is a hard gate: nothing is collected, not even locally.
	TestFalse(TEXT("no consent yet"), Fix.Provider->HasConsent());
	Fix.Provider->LogEvent(TEXT("before consent"));
	TestEqual(TEXT("nothing spooled"), Fix.Provider->GetPendingEventCount(), 0);

	// And no session may start.
	bool bStartFailed = false;
	Fix.Provider->StartSession(TEXT("p-1"), [&bStartFailed](TFlockResult<FString> Result)
	{
		bStartFailed = !Result.bSuccess;
	});
	TestTrue(TEXT("session refused without consent"), bStartFailed);
	TestFalse(TEXT("no active session"), Fix.Provider->HasActiveSession());
	TestEqual(TEXT("no session call made"), Fix.Fake->CountTo(TEXT("analytics/sessions")), 0);

	// Granting opens the gate and raises the event.
	Fix.Provider->SetConsent(true);
	TestTrue(TEXT("consent granted"), Fix.Provider->HasConsent());
	Fix.Provider->LogEvent(TEXT("after consent"));
	TestEqual(TEXT("now spooled"), Fix.Provider->GetPendingEventCount(), 1);

	// Revoking drops what was collected — an opt-out must not leave data behind.
	Fix.Provider->SetConsent(false);
	TestFalse(TEXT("consent revoked"), Fix.Provider->HasConsent());
	TestEqual(TEXT("spool dropped on revoke"), Fix.Provider->GetPendingEventCount(), 0);

	// The decision persists, so a later run stays revoked.
	TestTrue(TEXT("decision recorded"), Fix.Deps.ConsentStore->HasDecision());
	TestFalse(TEXT("recorded as revoked"), Fix.Deps.ConsentStore->ResolveEffective(true));
	return true;
}

/**
 * The opt-in flow end to end: a player signs in while collection is gated, so no session can open.
 * Granting consent later must open the session that could not open then — otherwise a GDPR-style
 * project never gets a session at all, because sign-in has already been and gone.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsConsentOptInTest, "Flock.Analytics.Provider.ConsentOptIn",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsConsentOptInTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.bRequireExplicitConsent = true;
	Config.bAutoStartSession = true;
	FFixture Fix(Config);
	Fix.Provider->Initialize();

	// Sign-in happens while gated: refused, and no call goes out.
	Fix.Provider->StartSession(TEXT("p-1"));
	TestFalse(TEXT("no session while gated"), Fix.Provider->HasActiveSession());
	TestEqual(TEXT("no start call while gated"), Fix.Fake->CountTo(TEXT("analytics/sessions")), 0);

	// Granting opens it, using the player id remembered from the refused attempt.
	Fix.Provider->SetConsent(true);
	TestTrue(TEXT("session opened on consent"), Fix.Provider->HasActiveSession());
	TestEqual(TEXT("start call went out"), Fix.Fake->CountTo(TEXT("analytics/sessions")), 1);
	TestEqual(TEXT("server id adopted"), Fix.Provider->GetCurrentSessionId(), TEXT("srv-1"));

	// Granting again is not a second session.
	Fix.Provider->SetConsent(true);
	TestEqual(TEXT("no duplicate start"), Fix.Fake->CountTo(TEXT("analytics/sessions")), 1);

	// With no player ever seen, granting has nothing to open.
	{
		FFixture Fresh(Config);
		Fresh.Provider->Initialize();
		Fresh.Provider->SetConsent(true);
		TestFalse(TEXT("no session without a known player"), Fresh.Provider->HasActiveSession());
		TestEqual(TEXT("and no call"), Fresh.Fake->CountTo(TEXT("analytics/sessions")), 0);
	}

	// Auto-start off means consent alone never opens one.
	{
		FFlockAnalyticsConfig Manual = Config;
		Manual.bAutoStartSession = false;
		FFixture ManualFix(Manual);
		ManualFix.Provider->Initialize();
		ManualFix.Provider->StartSession(TEXT("p-1"));
		ManualFix.Provider->SetConsent(true);
		TestFalse(TEXT("auto-start off keeps it closed"), ManualFix.Provider->HasActiveSession());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsLogShapesTest, "Flock.Analytics.Provider.LogShapes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsLogShapesTest::RunTest(const FString& Parameters)
{
	// Default config: consent not required, so collection is on.
	FFixture Fix;
	Fix.Provider->Initialize();

	Fix.Provider->LogEvent(TEXT("hello"), TMap<FString, FString>{ { TEXT("playerLevel"), TEXT("7") } });
	{
		FFlockLogEventRequest Event;
		TestTrue(TEXT("spooled"), Fix.FirstSpooled(Event));
		TestTrue(TEXT("plain event is debug"), Event.Data.Type == EFlockLogEventType::Debug);
		TestEqual(TEXT("message"), Event.Message, TEXT("hello"));
		TestEqual(TEXT("game version stamped"), Event.Data.GameVersion, TEXT("gv-1"));
		TestFalse(TEXT("timestamped"), Event.Timestamp.IsEmpty());
		const FString* Level = Event.Data.ExtraData.Find(TEXT("playerLevel"));
		TestTrue(TEXT("caller key preserved end to end"), Level != nullptr);
	}
	Fix.Cache->Clear();

	FFlockLogDetails ErrorDetails;
	ErrorDetails.LogicalExpression = TEXT("hp > 0");
	ErrorDetails.ErrorCode = TEXT("E7");
	Fix.Provider->LogError(TEXT("bad state"), ErrorDetails);
	{
		FFlockLogEventRequest Event;
		TestTrue(TEXT("spooled"), Fix.FirstSpooled(Event));
		TestTrue(TEXT("error is logic_error"), Event.Data.Type == EFlockLogEventType::LogicError);
		TestEqual(TEXT("logical expression"), Event.Data.LogicalExpression, TEXT("hp > 0"));
		TestEqual(TEXT("error code"), Event.Data.ErrorCode, TEXT("E7"));
		TestEqual(TEXT("error message"), Event.Data.ErrorMessage, TEXT("bad state"));
	}
	Fix.Cache->Clear();

	Fix.Provider->LogException(TEXT("boom"), TEXT("at Foo()\nat Bar()"));
	{
		FFlockLogEventRequest Event;
		TestTrue(TEXT("spooled"), Fix.FirstSpooled(Event));
		TestTrue(TEXT("exception type"), Event.Data.Type == EFlockLogEventType::Exception);
		TestEqual(TEXT("traceback kept whole"), Event.Data.ErrorTraceback, TEXT("at Foo()\nat Bar()"));
		TestEqual(TEXT("traceback split into lines"), Event.Data.ErrorTracebackLines.Num(), 2);
		TestEqual(TEXT("first frame"), FlockTestAt(Event.Data.ErrorTracebackLines, 0), TEXT("at Foo()"));
	}

	// Exceptions feed the next launch's termination context from start-up: the marker runs from the launch, not the session.
	TestEqual(TEXT("noted before a session exists"),
		Fix.Deps.TerminationTracker->GetPendingExceptionCount(), 1);

	Fix.Provider->StartSession(TEXT("p-1"));
	TestEqual(TEXT("folded into the marker when the session starts"),
		Fix.Deps.TerminationTracker->GetPendingExceptionCount(), 0);
	Fix.Provider->LogException(TEXT("later boom"));
	TestEqual(TEXT("noted against the marker during the session"),
		Fix.Deps.TerminationTracker->GetPendingExceptionCount(), 1);
	return true;
}

/**
 * The automatic capture path end to end: an engine error reaches the sink, the tick drains it, and it
 * arrives in the spool as an exception carrying its callstack.
 *
 * This exists because the wiring was wrong once and nothing noticed: both capture sites passed an
 * empty stack trace, so every automatically-reported exception reached the backend with no callstack
 * at all. `LogShapes` could not catch it — it exercises the manual API, where the caller supplies
 * the trace.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsAutoCaptureTest, "Flock.Analytics.Provider.AutoCapture",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsAutoCaptureTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.EventBufferFlushIntervalSeconds = 0.f; // no interval flush, so the spool holds for inspection
	Config.bTrackFps = false;
	FFixture Fix(Config);
	Fix.Deps.bEnableLogSink = true;

	// Rebuild with the sink enabled — the fixture defaults it off so other tests do not tap GLog.
	Fix.Provider = MakeShared<FFlockAnalyticsProvider>(Fix.Client, NoRetryPolicy(),
		MakeShared<FFlockNullLogger>(), Fix.Session, Fix.Events, TEXT("http://x/v1"), Fix.Same(Config), Fix.Deps,
		TEXT("gv-1"), TEXT("0.7.0"));
	Fix.Provider->Initialize();

	FFlockLogSink* Sink = Fix.Provider->GetLogSinkForTesting();
	TestNotNull(TEXT("sink is live"), Sink);
	if (Sink == nullptr)
	{
		return false;
	}

	// Drive the real FOutputDevice entry point rather than a stand-in.
	Sink->Serialize(TEXT("engine side failure"), ELogVerbosity::Error, FName(TEXT("LogGame")));
	Fix.Provider->TickForTesting(0.1f);

	// Other engine errors may land here too, so find ours rather than assuming it is alone.
	TArray<FString> Handles;
	TArray<FString> Payloads;
	Fix.Cache->PeekBatch(50, Handles, Payloads);

	bool bFound = false;
	for (const FString& Payload : Payloads)
	{
		FFlockLogEventRequest Event;
		if (!FFlockAnalyticsJson::DeserializeEvent(Payload, Event) ||
			!Event.Message.Equals(TEXT("engine side failure")))
		{
			continue;
		}
		bFound = true;
		TestTrue(TEXT("reported as an exception"), Event.Data.Type == EFlockLogEventType::Exception);
		TestEqual(TEXT("error message carried"), Event.Data.ErrorMessage, TEXT("engine side failure"));
		TestFalse(TEXT("callstack reached the spooled event"), Event.Data.ErrorTraceback.IsEmpty());
		// Module-relative, so the frame survives ASLR and can be symbolicated from a symbol server.
		TestTrue(TEXT("frames are module+offset"),
			Event.Data.ErrorTraceback.Contains(TEXT(".dll+0x")) ||
			Event.Data.ErrorTraceback.Contains(TEXT(".exe+0x")));
		TestFalse(TEXT("no zero offsets (OffsetInModule is not populated on Windows)"),
			Event.Data.ErrorTraceback.Contains(TEXT("+0x0\n")));
		TestTrue(TEXT("callstack split into lines"), Event.Data.ErrorTracebackLines.Num() > 0);
		const FString* Category = Event.Data.ExtraData.Find(TEXT("category"));
		TestTrue(TEXT("originating category recorded"), Category != nullptr);
		if (Category != nullptr)
		{
			TestEqual(TEXT("category"), *Category, TEXT("LogGame"));
		}
	}
	TestTrue(TEXT("the captured error reached the spool"), bFound);

	Fix.Provider->Shutdown();
	return true;
}

/**
 * A manual LogException with no trace must capture one. Before this, the parameter was required and
 * the SDK's own self-test satisfied it with a hand-written "at SelfTest()" placeholder — so real
 * reports arrived with nothing useful in them.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsManualTraceTest, "Flock.Analytics.Provider.ManualExceptionTrace",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsManualTraceTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();

	// No stack trace argument at all.
	Fix.Provider->LogException(TEXT("reported by hand"));

	FFlockLogEventRequest Event;
	TestTrue(TEXT("spooled"), Fix.FirstSpooled(Event));
	TestTrue(TEXT("typed as an exception"), Event.Data.Type == EFlockLogEventType::Exception);
	TestFalse(TEXT("callstack captured without being asked"), Event.Data.ErrorTraceback.IsEmpty());
	TestTrue(TEXT("module-relative frames"),
		Event.Data.ErrorTraceback.Contains(TEXT(".dll+0x")) ||
		Event.Data.ErrorTraceback.Contains(TEXT(".exe+0x")));
	TestTrue(TEXT("split into lines"), Event.Data.ErrorTracebackLines.Num() > 0);
	// The first frame must be the caller, not LogException itself — an off-by-one in the skip count
	// is invisible unless you read a trace, and it silently buries the useful frame.
	TestTrue(TEXT("trace starts at the caller, not inside the SDK"),
		!FlockTestAt(Event.Data.ErrorTracebackLines, 0).Contains(TEXT("FFlockAnalyticsProvider::LogException")));

	// A caller who supplies a better trace keeps it — the SDK must not overwrite it.
	Fix.Cache->Clear();
	Fix.Provider->LogException(TEXT("from a script vm"), TEXT("at Foo()\nat Bar()"));
	TestTrue(TEXT("spooled"), Fix.FirstSpooled(Event));
	TestEqual(TEXT("supplied trace preserved"), Event.Data.ErrorTraceback, TEXT("at Foo()\nat Bar()"));
	TestEqual(TEXT("and split as given"), Event.Data.ErrorTracebackLines.Num(), 2);
	return true;
}

/** Empty player id means "whoever is signed in", so callers need not fetch it themselves. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsImplicitPlayerTest, "Flock.Analytics.Provider.ImplicitPlayerId",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsImplicitPlayerTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();

	// Sign in so the auth session knows a player.
	FString TokenError;
	Fix.Session->SetTokens(MakeTestJwt(TEXT("p-implicit")), TEXT("r-1"), TokenError);
	TestTrue(TEXT("session authenticated"), Fix.Session->IsAuthenticated());

	bool bStarted = false;
	Fix.Provider->StartSession(FString(), [&bStarted](TFlockResult<FString> Result) { bStarted = Result.bSuccess; });

	TestTrue(TEXT("session started without being handed a player id"), bStarted);
	TestTrue(TEXT("active"), Fix.Provider->HasActiveSession());
	TestTrue(TEXT("attributed to the signed-in player"),
		Fix.Fake->LastRequest().JsonBody.Contains(TEXT("\"player_id\":\"p-implicit\""), ESearchCase::CaseSensitive));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsFlushTest, "Flock.Analytics.Provider.Flush",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsFlushTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.CacheFlushBatchSize = 2;
	FFixture Fix(Config);
	Fix.Provider->Initialize();

	for (int32 Index = 0; Index < 5; ++Index)
	{
		Fix.Provider->LogEvent(FString::Printf(TEXT("event %d"), Index));
	}
	TestEqual(TEXT("five spooled"), Fix.Provider->GetPendingEventCount(), 5);

	bool bFlushed = false;
	Fix.Provider->Flush([&bFlushed](TFlockResult<FFlockAnalyticsAck> Result) { bFlushed = Result.bSuccess; });

	TestTrue(TEXT("flush reported success"), bFlushed);
	TestEqual(TEXT("spool drained"), Fix.Provider->GetPendingEventCount(), 0);
	// 5 entries at 2 per batch = 3 batches.
	TestEqual(TEXT("drained batch by batch"), Fix.Fake->CountTo(TEXT("log_event")), 3);

	// Flushing an empty spool is a no-op that still reports success.
	const int32 Before = Fix.Fake->CountTo(TEXT("log_event"));
	bool bEmptyFlush = false;
	Fix.Provider->Flush([&bEmptyFlush](TFlockResult<FFlockAnalyticsAck> Result) { bEmptyFlush = Result.bSuccess; });
	TestTrue(TEXT("empty flush succeeds"), bEmptyFlush);
	TestEqual(TEXT("and sends nothing"), Fix.Fake->CountTo(TEXT("log_event")), Before);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsFlushFailureTest, "Flock.Analytics.Provider.FlushFailure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsFlushFailureTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->LogEvent(TEXT("keep me"));
	Fix.Provider->LogEvent(TEXT("keep me too"));

	// The whole point of the write-ahead spool: a failed send loses nothing.
	Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Offline());

	bool bReportedFailure = false;
	Fix.Provider->Flush([&bReportedFailure](TFlockResult<FFlockAnalyticsAck> Result)
	{
		bReportedFailure = !Result.bSuccess;
	});

	TestTrue(TEXT("failure surfaced"), bReportedFailure);
	TestEqual(TEXT("entries stay spooled"), Fix.Provider->GetPendingEventCount(), 2);

	// Recovery: once the network is back, the same entries go out.
	Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Ok(TEXT("{}")));
	bool bRecovered = false;
	Fix.Provider->Flush([&bRecovered](TFlockResult<FFlockAnalyticsAck> Result) { bRecovered = Result.bSuccess; });
	TestTrue(TEXT("recovered"), bRecovered);
	TestEqual(TEXT("drained after recovery"), Fix.Provider->GetPendingEventCount(), 0);
	return true;
}

/**
 * None of the analytics routes answers with anything the SDK reads, so a 204 with no body is a delivery. A 200 whose
 * body is not JSON (a captive portal's page) is not, and whatever it answered for stays spooled.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsAcceptsNoContentTest, "Flock.Analytics.Provider.AcceptsNoContent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsAcceptsNoContentTest::RunTest(const FString& Parameters)
{
	const FFlockHttpResponse NoContent = FFlockFakeTransport::Status(204, TEXT(""));
	const FFlockHttpResponse NotTheServer = FFlockFakeTransport::Ok(TEXT("<html>captive portal</html>"));

	for (const bool bDelivered : { true, false })
	{
		const FFlockHttpResponse Answer = bDelivered ? NoContent : NotTheServer;
		const FString Label = bDelivered ? TEXT("204") : TEXT("a page that is not JSON");

		// The spooled log entries and gameplay events, sent in batches.
		{
			FFixture Fix;
			Fix.Provider->Initialize();
			Fix.Fake->On(TEXT("log_event"), Answer);
			Fix.Fake->On(TEXT("analytics/events"), Answer);
			Fix.Provider->LogEvent(TEXT("diagnostic"));
			TestTrue(Label + TEXT(": precondition: an event was accepted"), Fix.Provider->TrackEvent(TEXT("level_complete")));

			bool bFlushed = false;
			Fix.Provider->Flush([&bFlushed](TFlockResult<FFlockAnalyticsAck> Result) { bFlushed = Result.bSuccess; });
			TestTrue(Label + TEXT(": both batches were sent"),
				Fix.Fake->CountTo(TEXT("log_event")) == 1 && Fix.Fake->CountTo(TEXT("analytics/events")) == 1);
			TestEqual(Label + TEXT(": flush succeeded"), bFlushed, bDelivered);
			TestEqual(Label + TEXT(": log entries left spooled"), Fix.Provider->GetPendingEventCount(), bDelivered ? 0 : 1);
			TestEqual(Label + TEXT(": gameplay events left spooled"), Fix.Provider->GetPendingAnalyticsEventCount(), bDelivered ? 0 : 1);
		}

		// With nowhere to spool, each entry and event is sent at once, and only a failure is logged.
		{
			FFlockAnalyticsConfig Config;
			Config.MaxCachedEvents = 0;
			FFixture Fix(Config);
			const TSharedRef<FFlockRecordingLogger> Logger = MakeShared<FFlockRecordingLogger>();
			Fix.Provider = MakeShared<FFlockAnalyticsProvider>(Fix.Client, NoRetryPolicy(), Logger, Fix.Session, Fix.Events,
				TEXT("http://x/v1"), Fix.Same(Config), Fix.Deps, TEXT("gv-1"), TEXT("0.7.0"));
			Fix.Provider->Initialize();
			Fix.Fake->On(TEXT("log_event"), Answer);
			Fix.Fake->On(TEXT("analytics/events"), Answer);

			// A failure is logged as "<call> [<origin>] failed: <why>".
			auto Failed = [&Logger](const TCHAR* Call)
			{
				return Logger->Errors.ContainsByPredicate([Call](const FString& Line)
				{
					return Line.StartsWith(Call, ESearchCase::CaseSensitive) && Line.Contains(TEXT(" failed: "), ESearchCase::CaseSensitive);
				});
			};
			Fix.Provider->LogEvent(TEXT("unspoolable diagnostic"));
			Fix.Provider->TrackEvent(TEXT("unspoolable_event"));
			TestTrue(Label + TEXT(": both were sent at once"),
				Fix.Fake->CountTo(TEXT("log_event")) == 1 && Fix.Fake->CountTo(TEXT("analytics/events")) == 1);
			TestEqual(Label + TEXT(": the log entry's send failed"),
				Failed(TEXT("Log event [")), !bDelivered);
			TestEqual(Label + TEXT(": the event's send failed"),
				Failed(TEXT("Track event [")), !bDelivered);
		}

		// A transaction.
		{
			FFixture Fix;
			Fix.Provider->Initialize();
			Fix.Fake->On(TEXT("analytics/transactions"), Answer);
			FFlockAnalyticsTransactionRequest Request;
			Request.Amount = 5.0;
			TOptional<bool> bRecorded;
			Fix.Provider->RecordTransaction(Request, [&bRecorded](TFlockResult<FFlockAnalyticsAck> Result) { bRecorded = Result.bSuccess; });
			TestEqual(Label + TEXT(": transaction sent"), Fix.Fake->CountTo(TEXT("analytics/transactions")), 1);
			TestTrue(Label + TEXT(": transaction answered"), bRecorded.IsSet());
			TestEqual(Label + TEXT(": transaction recorded"), bRecorded.Get(!bDelivered), bDelivered);
		}

		// A session end.
		{
			FFixture Fix;
			Fix.OnClose(TEXT("srv-1"), Answer);
			Fix.Provider->Initialize();
			Fix.Provider->StartSession(TEXT("p-1"));
			TestEqual(Label + TEXT(": precondition: the session registered"), Fix.Provider->GetCurrentSessionId(), TEXT("srv-1"));

			bool bEnded = false;
			Fix.Provider->EndSession(EFlockSessionEndReason::Manual,
				[&bEnded](TFlockResult<FFlockAnalyticsAck> Result) { bEnded = Result.bSuccess; });
			TestEqual(Label + TEXT(": end sent"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-1")), 1);
			TestEqual(Label + TEXT(": end delivered"), bEnded, bDelivered);
			TestEqual(Label + TEXT(": end left spooled"), Fix.EndCache->PendingCount(), bDelivered ? 0 : 1);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionTest, "Flock.Analytics.Provider.Session",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();

	FString StartedId;
	bool bStarted = false;
	Fix.Provider->StartSession(TEXT("p-1"), [&](TFlockResult<FString> Result)
	{
		bStarted = Result.bSuccess;
		StartedId = Result.Value;
	});

	TestTrue(TEXT("session started"), bStarted);
	TestEqual(TEXT("server id returned"), StartedId, TEXT("srv-1"));
	TestEqual(TEXT("server id adopted"), Fix.Provider->GetCurrentSessionId(), TEXT("srv-1"));
	TestTrue(TEXT("session active"), Fix.Provider->HasActiveSession());
	TestEqual(TEXT("one start call"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 1);

	Fix.Provider->RecordScreenView(TEXT("MainMenu"));
	Fix.Provider->RecordScreenView(TEXT("Shop"));
	TestEqual(TEXT("screens counted"), Fix.Provider->GetCurrentSnapshot().ScreensViewed, 2);

	bool bEnded = false;
	Fix.Provider->EndSession(EFlockSessionEndReason::Manual, [&bEnded](TFlockResult<FFlockAnalyticsAck> Result)
	{
		bEnded = Result.bSuccess;
	});

	TestTrue(TEXT("session ended"), bEnded);
	TestFalse(TEXT("no longer active"), Fix.Provider->HasActiveSession());
	// The end call is a PATCH to the id-scoped route.
	TestEqual(TEXT("ended against the server id"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-1")), 1);
	TestEqual(TEXT("delivered, so nothing left spooled"), Fix.EndCache->PendingCount(), 0);

	// Ending twice is harmless.
	bool bSecondEnd = false;
	Fix.Provider->EndSession(EFlockSessionEndReason::Manual, [&bSecondEnd](TFlockResult<FFlockAnalyticsAck> Result)
	{
		bSecondEnd = Result.bSuccess;
	});
	TestTrue(TEXT("second end is a no-op success"), bSecondEnd);
	TestEqual(TEXT("no extra call"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-1")), 1);
	return true;
}

/**
 * Starting while a session is open replaces it rather than ignoring the call. The old behavior handed
 * back the stale id and left the previous session running, so its metrics never reached anyone.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionRestartTest, "Flock.Analytics.Provider.SessionRestart",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionRestartTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();

	UFlockEventTestListener* Listener = NewObject<UFlockEventTestListener>();
	Fix.Events->OnSessionEnded.AddDynamic(Listener, &UFlockEventTestListener::HandleSessionEnded);

	Fix.Provider->StartSession(TEXT("p-1"));
	const FString FirstLocalId = Fix.Provider->GetCurrentSnapshot().SessionId;

	Fix.Provider->StartSession(TEXT("p-1"));
	TestEqual(TEXT("the previous session was ended"), Listener->SessionEndedCount, 1);
	TestTrue(TEXT("reported as Restarted"),
		Listener->LastSessionEnded.Reason == EFlockSessionEndReason::Restarted);
	TestTrue(TEXT("a session is still active"), Fix.Provider->HasActiveSession());
	TestNotEqual(TEXT("and it is a new one"), Fix.Provider->GetCurrentSnapshot().SessionId, FirstLocalId);
	TestEqual(TEXT("two registrations"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 2);
	TestEqual(TEXT("the old session was closed out"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/")), 1);
	return true;
}

/**
 * The durability contract: an end is on disk before anything is sent, a failed send leaves it there,
 * and a later flush delivers it. This is what makes a quit, a crash, or an offline stretch cost
 * nothing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionEndSpoolTest, "Flock.Analytics.Provider.SessionEndSpool",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionEndSpoolTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->StartSession(TEXT("p-1"));
	Fix.Provider->RecordScreenView(TEXT("MainMenu"));

	// The close fails: offline, mid-quit, or signed out — the record must survive it.
	Fix.OnClose(TEXT("srv-1"), FFlockFakeTransport::Offline());

	bool bReportedFailure = false;
	Fix.Provider->EndSession(EFlockSessionEndReason::Quit, [&bReportedFailure](TFlockResult<FFlockAnalyticsAck> Result)
	{
		bReportedFailure = !Result.bSuccess;
	});

	TestTrue(TEXT("the caller is told it did not land"), bReportedFailure);
	TestFalse(TEXT("the session is closed locally regardless"), Fix.Provider->HasActiveSession());
	TestEqual(TEXT("still spooled after the failure"), Fix.EndCache->PendingCount(), 1);

	FFlockSessionSnapshot Spooled;
	TestTrue(TEXT("readable"), Fix.FirstSpooledEnd(Spooled));
	TestEqual(TEXT("carries the server id"), Spooled.ServerSessionId, TEXT("srv-1"));
	TestEqual(TEXT("carries the metrics"), Spooled.ScreensViewed, 1);
	TestFalse(TEXT("stored closed"), Spooled.IsActive);

	// Back online: the ordinary flush drains it, and the entry goes only once it is acknowledged.
	Fix.OnClose(TEXT("srv-1"), FFlockFakeTransport::Ok(TEXT("{}")));
	bool bDrained = false;
	Fix.Provider->Flush([&bDrained](TFlockResult<FFlockAnalyticsAck> Result) { bDrained = Result.bSuccess; });

	TestTrue(TEXT("the retry delivered it"), bDrained);
	TestEqual(TEXT("nothing left spooled"), Fix.EndCache->PendingCount(), 0);
	TestEqual(TEXT("two close attempts in total"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-1")), 2);
	return true;
}

/**
 * A session that never registered — offline at sign-in, or recovered from a run that died before the
 * POST landed — registers itself out of the spool and is then closed. The id is written back into the
 * spooled record, so a close that fails afterwards cannot open a second server session on retry.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionEndRegistersTest, "Flock.Analytics.Provider.SessionEndRegisters",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionEndRegistersTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();

	// Registration is down when the session opens, so it runs with no server id.
	Fix.OnRegistration(FFlockFakeTransport::Offline());
	Fix.Provider->StartSession(TEXT("p-1"));
	TestTrue(TEXT("the session runs anyway"), Fix.Provider->HasActiveSession());
	TestEqual(TEXT("with no server id"), Fix.Provider->GetCurrentSessionId(), FString());

	// It ends while still unregistered, and the close cannot work without an id.
	Fix.Provider->EndSession(EFlockSessionEndReason::Quit);
	TestEqual(TEXT("spooled"), Fix.EndCache->PendingCount(), 1);

	// Registration comes back, but the close still fails. One POST must have happened, and the id it
	// returned must now be in the spooled record.
	Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-late\"}")));
	Fix.OnClose(TEXT("srv-late"), FFlockFakeTransport::Offline());
	Fix.Provider->Flush();

	const int32 PostsAfterFirstDrain = Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions"));
	TestEqual(TEXT("still spooled"), Fix.EndCache->PendingCount(), 1);
	FFlockSessionSnapshot Spooled;
	TestTrue(TEXT("readable"), Fix.FirstSpooledEnd(Spooled));
	TestEqual(TEXT("the id was written back"), Spooled.ServerSessionId, TEXT("srv-late"));

	// The retry closes it — and must NOT register a second time.
	Fix.OnClose(TEXT("srv-late"), FFlockFakeTransport::Ok(TEXT("{}")));
	bool bDrained = false;
	Fix.Provider->Flush([&bDrained](TFlockResult<FFlockAnalyticsAck> Result) { bDrained = Result.bSuccess; });

	TestTrue(TEXT("delivered"), bDrained);
	TestEqual(TEXT("nothing left spooled"), Fix.EndCache->PendingCount(), 0);
	TestEqual(TEXT("registered exactly once"),
		Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), PostsAfterFirstDrain);
	TestEqual(TEXT("closed against the late id"),
		Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-late")), 2);
	return true;
}

/**
 * A 2xx carrying no session id is not a registration. Unguarded this recursed until the stack gave
 * out — the empty id is exactly what routes a record into the register branch, so adopting it and
 * carrying on fed the record straight back in. It cost a process crash, so it is pinned here.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionEndNoIdTest, "Flock.Analytics.Provider.SessionEndNoId",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionEndNoIdTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();

	FFlockSessionSnapshot Unregistered;
	Unregistered.SessionId = TEXT("local-1");
	Unregistered.PlayerId = TEXT("p-1");
	Unregistered.StartTimeUtc = TEXT("2026-07-22T08:00:00Z");
	Fix.EndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(Unregistered));

	// The backend answers 200 with nothing useful in it.
	Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{}")));

	bool bFailed = false;
	Fix.Provider->Flush([&bFailed](TFlockResult<FFlockAnalyticsAck> Result) { bFailed = !Result.bSuccess; });

	TestTrue(TEXT("reported as a failure"), bFailed);
	TestEqual(TEXT("attempted once, did not spin"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 1);
	TestEqual(TEXT("nothing was closed"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/")), 0);
	// Kept, not dropped: the record is fine, it was the answer that was not.
	TestEqual(TEXT("the record survives for the next attempt"), Fix.EndCache->PendingCount(), 1);
	return true;
}

/**
 * Two records can describe one session — a quit spools its end, then a crash-recovery pass spools a
 * staler copy of the same session. Only the first is delivered.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionEndSentOnceTest, "Flock.Analytics.Provider.SessionEndSentOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionEndSentOnceTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();

	FFlockSessionSnapshot Snapshot;
	Snapshot.SessionId = TEXT("local-dupe");
	Snapshot.ServerSessionId = TEXT("srv-1");
	Snapshot.PlayerId = TEXT("p-1");
	Snapshot.DurationSeconds = 120.f;
	Fix.EndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(Snapshot));
	Snapshot.DurationSeconds = 90.f; // the staler copy
	Fix.EndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(Snapshot));

	// A permanently rejected record must not wedge the queue either, so one of those goes in behind.
	FFlockSessionSnapshot Rejected;
	Rejected.SessionId = TEXT("local-bad");
	Rejected.ServerSessionId = TEXT("srv-bad");
	Rejected.PlayerId = TEXT("p-1");
	Fix.EndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(Rejected));
	Fix.OnClose(TEXT("srv-bad"), FFlockFakeTransport::Status(400, TEXT("{}")));

	Fix.Provider->Flush();

	TestEqual(TEXT("the whole queue cleared"), Fix.EndCache->PendingCount(), 0);
	TestEqual(TEXT("the duplicate cost no request"),
		Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-1")), 1);
	TestEqual(TEXT("the rejected one was tried once, then dropped"),
		Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-bad")), 1);
	return true;
}

/**
 * A session the previous run left open is recovered at init, spooled, and delivered. Without this a
 * crashed run's session stays open on the backend forever.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionRecoveryTest, "Flock.Analytics.Provider.SessionRecovery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionRecoveryTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->StartSession(TEXT("p-1"));
	Fix.Provider->TickForTesting(120.f);
	// The run dies here: no EndSession, no Shutdown, and its lock goes with the process.
	Fix.EndLaunchWithoutShuttingDown();

	{
		// Same files, new process. A fresh directory would pass even if nothing were persisted at all.
		FFixture NextLaunch(FFlockAnalyticsConfig(), Fix.Dir);
		NextLaunch.Provider->Initialize();

		TestEqual(TEXT("the orphan was spooled"), NextLaunch.EndCache->PendingCount(), 1);
		FFlockSessionSnapshot Orphan;
		TestTrue(TEXT("readable"), NextLaunch.FirstSpooledEnd(Orphan));
		TestEqual(TEXT("with the id it had registered"), Orphan.ServerSessionId, TEXT("srv-1"));
		TestEqual(TEXT("and the duration it had reached"), Orphan.DurationSeconds, 120.f);
		TestFalse(TEXT("closed"), Orphan.IsActive);

		// Signing in drains it before the new session registers.
		NextLaunch.Provider->StartSession(TEXT("p-1"));
		TestEqual(TEXT("delivered on the next sign-in"), NextLaunch.EndCache->PendingCount(), 0);
		TestEqual(TEXT("closed against the recovered id"),
			NextLaunch.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-1")), 1);

		// This run exits cleanly, so the launch after it has nothing to recover — the same orphan is
		// never reported twice.
		NextLaunch.Provider->EndSession(EFlockSessionEndReason::Quit);
		NextLaunch.EndLaunchWithoutShuttingDown();
		{
			FFixture ThirdLaunch(FFlockAnalyticsConfig(), Fix.Dir);
			ThirdLaunch.Provider->Initialize();
			TestEqual(TEXT("a clean exit leaves nothing to recover"), ThirdLaunch.EndCache->PendingCount(), 0);
		}
	}
	return true;
}

/**
 * A second game started from the same project folder (two game clients on one machine, Play In Editor beside a standalone
 * game) while the first still runs neither reports the first as crashed nor ends its session. Once the first dies, the next
 * launch does both.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSecondLaunchLeavesARunningLaunchAloneTest, "Flock.Analytics.Provider.ASecondLaunchLeavesARunningLaunchAlone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSecondLaunchLeavesARunningLaunchAloneTest::RunTest(const FString& Parameters)
{
	FFixture First;
	First.Provider->Initialize();
	First.Provider->StartSession(TEXT("p-1"));
	First.Provider->TickForTesting(30.f);
	const FString FirstMarker = First.Deps.Launches->GetTerminationMarkerPath();
	const FString FirstRecord = First.Deps.Launches->GetSessionStatePath();
	TestTrue(TEXT("Precondition: the first game leaves a crash marker while it runs"), IFileManager::Get().FileExists(*FirstMarker));
	TestTrue(TEXT("Precondition: and a live-session record"), IFileManager::Get().FileExists(*FirstRecord));

	{
		FFixture Second(FFlockAnalyticsConfig(), First.Dir);
		Second.Provider->Initialize();
		TestEqual(TEXT("A game started while the first still runs does not report it as crashed"), Second.Provider->GetPendingEventCount(), 0);
		TestEqual(TEXT("Nor end its session"), Second.EndCache->PendingCount(), 0);
		TestTrue(TEXT("The first game's marker is still on disk"), IFileManager::Get().FileExists(*FirstMarker));
		TestTrue(TEXT("So is its live-session record"), IFileManager::Get().FileExists(*FirstRecord));
		// It quits cleanly, so the next launch reports only the first game.
		Second.Provider->Shutdown();
	}

	// Control: the first game dies, and the next launch finds what it left.
	First.EndLaunchWithoutShuttingDown();
	{
		FFixture Next(FFlockAnalyticsConfig(), First.Dir);
		Next.Provider->Initialize();
		TestEqual(TEXT("Control: once it has died, it is reported as crashed"), Next.Provider->GetPendingEventCount(), 1);
		TestEqual(TEXT("Control: and its session end is spooled"), Next.EndCache->PendingCount(), 1);
		TestFalse(TEXT("Control: and its folder is deleted"), IFileManager::Get().FileExists(*FirstRecord));
	}
	return true;
}

/** A launch whose session end could not be spooled is kept, so a later launch still ends that session. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsKeepsLaunchWhoseEndCouldNotBeSpooledTest, "Flock.Analytics.Provider.KeepsALaunchWhoseSessionEndCouldNotBeSpooled",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsKeepsLaunchWhoseEndCouldNotBeSpooledTest::RunTest(const FString& Parameters)
{
	FFixture First;
	First.Provider->Initialize();
	First.Provider->StartSession(TEXT("p-1"));
	const FString FirstRecord = First.Deps.Launches->GetSessionStatePath();
	First.EndLaunchWithoutShuttingDown();

	{
		// The spool takes nothing, the way a full disk refuses the write.
		FFlockAnalyticsConfig NothingSpooled;
		NothingSpooled.MaxCachedEvents = 0;
		FFixture Full(NothingSpooled, First.Dir);
		Full.Provider->Initialize();
		TestEqual(TEXT("Precondition: the session end could not be spooled"), Full.EndCache->PendingCount(), 0);
		TestEqual(TEXT("Precondition: the crash is reported, sent straight away as nothing is spooled"),
			Full.CountMethod(TEXT("POST"), TEXT("log_event")), 1);
		TestTrue(TEXT("The ended launch's record is kept for a later launch"), IFileManager::Get().FileExists(*FirstRecord));
		// It quits cleanly: its own crash marker, which runs from start-up, goes with it.
		Full.Provider->Shutdown();
	}
	{
		FFixture Later(FFlockAnalyticsConfig(), First.Dir);
		Later.Provider->Initialize();
		TestEqual(TEXT("Its crash was reported once, not again"), Later.Provider->GetPendingEventCount(), 0);
		TestEqual(TEXT("A later launch spools the session end"), Later.EndCache->PendingCount(), 1);
		TestFalse(TEXT("And then deletes the ended launch"), IFileManager::Get().FileExists(*FirstRecord));
	}
	return true;
}

/** Session numbers carry on from the launches before: a launch's first session is numbered after the last one's. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionNumbersCarryOnTest, "Flock.Analytics.Provider.SessionNumbersCarryOnAcrossLaunches",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionNumbersCarryOnTest::RunTest(const FString& Parameters)
{
	FFixture First;
	First.Provider->Initialize();
	First.Provider->StartSession(TEXT("p-1"));
	First.Provider->EndSession(EFlockSessionEndReason::Quit);
	First.Provider->StartSession(TEXT("p-1"));
	TestEqual(TEXT("Precondition: the first launch counted two sessions"), First.Deps.Session->GetSessionNumber(), 2);
	First.EndLaunchWithoutShuttingDown();

	FFixture Next(FFlockAnalyticsConfig(), First.Dir);
	Next.Provider->Initialize();
	Next.Provider->StartSession(TEXT("p-1"));
	TestEqual(TEXT("The next launch's first session is numbered after them"), Next.Deps.Session->GetSessionNumber(), 3);

	// A launch that starts no session of its own still carries the count on for the launch after it.
	Next.Provider->EndSession(EFlockSessionEndReason::Quit);
	Next.EndLaunchWithoutShuttingDown();
	{
		FFixture NoSessions(FFlockAnalyticsConfig(), First.Dir);
		NoSessions.Provider->Initialize();
		NoSessions.EndLaunchWithoutShuttingDown();
	}
	FFixture Later(FFlockAnalyticsConfig(), First.Dir);
	Later.Provider->Initialize();
	Later.Provider->StartSession(TEXT("p-1"));
	TestEqual(TEXT("A launch that started none still carried the count on"), Later.Deps.Session->GetSessionNumber(), 4);
	return true;
}

/**
 * A registration that failed at start is healed by the heartbeat. Without it the session can never be
 * closed on the server, and its end has to re-register itself out of the spool instead.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsRegistrationHealTest, "Flock.Analytics.Provider.RegistrationHeal",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsRegistrationHealTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.HeartbeatIntervalSeconds = 60.f;
	Config.EventBufferFlushIntervalSeconds = 0.f; // isolate the heartbeat
	Config.bTrackFps = false;
	FFixture Fix(Config);

	// Signed in, so the heal has a bearer to spend a request on.
	FString TokenError;
	Fix.Session->SetTokens(MakeTestJwt(TEXT("p-1")), TEXT("r-1"), TokenError);

	Fix.Provider->Initialize();
	Fix.Fake->On(TEXT("analytics/sessions"), FFlockFakeTransport::Offline());
	Fix.Provider->StartSession(TEXT("p-1"));
	TestEqual(TEXT("no server id yet"), Fix.Provider->GetCurrentSessionId(), FString());
	TestEqual(TEXT("one attempt so far"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 1);

	// Below the interval nothing is retried.
	Fix.Provider->TickForTesting(30.f);
	TestEqual(TEXT("no retry mid-interval"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 1);

	Fix.Fake->On(TEXT("analytics/sessions"), FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-healed\"}")));
	Fix.Provider->TickForTesting(31.f);
	TestEqual(TEXT("the heartbeat retried it"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 2);
	TestEqual(TEXT("and the id was adopted"), Fix.Provider->GetCurrentSessionId(), TEXT("srv-healed"));

	// Once it has an id the heartbeat stops asking.
	Fix.Provider->TickForTesting(61.f);
	TestEqual(TEXT("no further registrations"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 2);
	return true;
}

/**
 * Withdrawing consent discards the session instead of ending it: nothing is spooled, nothing is sent,
 * and no OnSessionEnded fires — a listener reacting to that would be reacting to data the player just
 * asked us to forget.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsConsentDiscardTest, "Flock.Analytics.Provider.ConsentDiscard",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsConsentDiscardTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->StartSession(TEXT("p-1"));
	Fix.Provider->LogEvent(TEXT("something"));

	UFlockEventTestListener* Listener = NewObject<UFlockEventTestListener>();
	Fix.Events->OnSessionEnded.AddDynamic(Listener, &UFlockEventTestListener::HandleSessionEnded);

	const int32 CallsBefore = Fix.Fake->Requests.Num();
	Fix.Provider->SetConsent(false);

	TestFalse(TEXT("the session is closed"), Fix.Provider->HasActiveSession());
	TestEqual(TEXT("no end was spooled"), Fix.EndCache->PendingCount(), 0);
	TestEqual(TEXT("and nothing was sent"), Fix.Fake->Requests.Num(), CallsBefore);
	TestEqual(TEXT("no OnSessionEnded"), Listener->SessionEndedCount, 0);
	TestEqual(TEXT("the queued events went too"), Fix.Provider->GetPendingEventCount(), 0);

	// Withdrawn by the game when it hears that the session it is replacing has ended: the new one must not start.
	{
		FFixture Restart;
		Restart.Provider->Initialize();
		Restart.Provider->StartSession(TEXT("p-1"));
		UFlockEventTestListener* Withdraws = NewObject<UFlockEventTestListener>();
		Withdraws->WhenSessionEnded = [&Restart]() { Restart.Provider->SetConsent(false); };
		Restart.Events->OnSessionEnded.AddDynamic(Withdraws, &UFlockEventTestListener::HandleSessionEnded);

		Restart.Provider->StartSession(TEXT("p-1"));
		TestEqual(TEXT("the earlier session ended"), Withdraws->SessionEndedCount, 1);
		TestFalse(TEXT("no session starts once consent is withdrawn"), Restart.Provider->HasActiveSession());
		TestEqual(TEXT("and none is registered"), Restart.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 1);
	}
	return true;
}

/**
 * The logout case that used to lose every end: signed out, the close is refused with a 401, and auth
 * failures are never retried. The record has to stay spooled and go out after the next sign-in — so
 * this asserts that an Auth failure is not treated as a permanent rejection.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionEndSurvivesAuthTest, "Flock.Analytics.Provider.SessionEndSurvivesAuth",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionEndSurvivesAuthTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->StartSession(TEXT("p-1"));

	Fix.OnClose(TEXT("srv-1"), FFlockFakeTransport::Status(401, TEXT("{}")));
	Fix.Fake->On(TEXT("token/refresh"), FFlockFakeTransport::Status(401, TEXT("{}")));
	Fix.Provider->EndSession(EFlockSessionEndReason::Logout);

	// A 4xx, but not one to drop the record for: the token went bad, which is temporary.
	TestEqual(TEXT("kept for the next sign-in"), Fix.EndCache->PendingCount(), 1);

	// The 401 took the session down with it — the provider base tried a silent refresh, the server
	// refused it, and a refused refresh clears the tokens. So the record waits for a real sign-in, not
	// merely for the route to start answering.
	TestFalse(TEXT("the 401 signed the session out"), Fix.Session->IsAuthenticated());

	Fix.OnClose(TEXT("srv-1"), FFlockFakeTransport::Ok(TEXT("{}")));
	Fix.Provider->Flush();
	TestEqual(TEXT("still waiting while signed out"), Fix.EndCache->PendingCount(), 1);

	FString TokenError;
	Fix.Session->SetTokens(MakeTestJwt(TEXT("p-1")), TEXT("r-1"), TokenError);
	Fix.Provider->Flush();
	TestEqual(TEXT("delivered on the next sign-in"), Fix.EndCache->PendingCount(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsGameVersionNotFoundTest, "Flock.Analytics.Provider.AGameVersionTheServerCannotFindDropsNothing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsGameVersionNotFoundTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->StartSession(TEXT("p-1"));
	const FFlockHttpResponse NoSuchVersion = FFlockFakeTransport::Coded(404, TEXT("game_version.game_version_not_found"));
	Fix.Fake->On(TEXT("analytics/events"), NoSuchVersion);
	Fix.OnClose(TEXT("srv-1"), NoSuchVersion);
	Fix.Fake->On(TEXT("log_event"), NoSuchVersion);

	Fix.Provider->TrackEvent(TEXT("kept"));
	Fix.Provider->LogEvent(TEXT("kept"));
	const int32 Events = Fix.Provider->GetPendingAnalyticsEventCount();
	Fix.Provider->EndSession(EFlockSessionEndReason::Logout);
	Fix.Provider->Flush();
	TestTrue(TEXT("the events are kept"), Events > 0 && Fix.Provider->GetPendingAnalyticsEventCount() >= Events);
	TestEqual(TEXT("the log entry is kept"), Fix.Cache->PendingCount(), 1);
	TestEqual(TEXT("the session end is kept"), Fix.EndCache->PendingCount(), 1);

	// Counted by the interval flush as an answer, so it waits longer each time rather than sending every interval for good.
	Fix.Provider->TickForTesting(FFlockAnalyticsProvider::MaxFlushWaitSeconds);
	TestTrue(TEXT("the interval flush waits longer"), Fix.Provider->GetFlushWaitSecondsForTesting() > 0.f);

	// Control: a 404 about the session itself drops its end.
	Fix.OnClose(TEXT("srv-1"), FFlockFakeTransport::Coded(404, TEXT("analytics.session_not_found")));
	Fix.Provider->Flush();
	TestEqual(TEXT("an end for a session the server does not have goes"), Fix.EndCache->PendingCount(), 0);
	return true;
}

/**
 * Signed out, the drain does not run at all. Every session route needs a bearer, so attempting one
 * is guaranteed-wasted traffic — and on the flush interval it produced a 401 error line every few
 * seconds for the whole run, which is what this pins.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionEndWaitsForAuthTest, "Flock.Analytics.Provider.SessionEndWaitsForAuth",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionEndWaitsForAuthTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.EventBufferFlushIntervalSeconds = 10.f;
	Config.bTrackFps = false;
	FFixture Fix(Config);
	Fix.Provider->Initialize();

	// A previous run left an end behind, and nobody has signed in yet this run.
	FFlockSessionSnapshot Orphan;
	Orphan.SessionId = TEXT("local-old");
	Orphan.ServerSessionId = TEXT("srv-old");
	Orphan.PlayerId = TEXT("p-1");
	Fix.EndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(Orphan));
	Fix.Session->ClearTokens();

	const int32 CallsBefore = Fix.Fake->Requests.Num();
	Fix.Provider->Flush();
	Fix.Provider->TickForTesting(11.f); // crosses the flush interval
	Fix.Provider->TickForTesting(11.f);

	TestEqual(TEXT("no request while signed out"), Fix.Fake->Requests.Num(), CallsBefore);
	TestEqual(TEXT("and the record is still waiting"), Fix.EndCache->PendingCount(), 1);

	// Signing in is the first moment it could have worked, and it goes then.
	FString TokenError;
	Fix.Session->SetTokens(MakeTestJwt(TEXT("p-1")), TEXT("r-1"), TokenError);
	Fix.Provider->Flush();

	TestEqual(TEXT("delivered on sign-in"), Fix.EndCache->PendingCount(), 0);
	TestEqual(TEXT("closed against its id"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-old")), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTerminationReportTest, "Flock.Analytics.Provider.TerminationReport",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTerminationReportTest::RunTest(const FString& Parameters)
{
	// Owns the temporary folder; its own launch still runs and has nothing to report.
	FFixture Owner;

	// Leave behind a tombstone as if an earlier launch died backgrounded.
	const FString Marker =
		TEXT("{\"last_state\":\"background\",\"session_id\":\"old-1\",\"server_session_id\":\"srv-old\",")
		TEXT("\"player_id\":\"p-1\",\"last_alive_utc\":\"2026-07-20T10:00:00Z\",\"exception_count\":2,")
		TEXT("\"app_version\":\"1.2.3\",\"sdk_version\":\"0.6.0\"}");
	FFixture::SaveInAnEndedLaunch(Owner.Dir, FFlockAnalyticsLaunches::TerminationMarkerFileName, Marker);

	FFixture Fix(FFlockAnalyticsConfig(), Owner.Dir);
	Fix.Provider->Initialize();

	TestEqual(TEXT("one termination event queued"), Fix.Provider->GetPendingEventCount(), 1);

	FFlockLogEventRequest Event;
	TestTrue(TEXT("spooled"), Fix.FirstSpooled(Event));
	TestEqual(TEXT("named app_termination"), Event.Message, TEXT("app_termination"));
	// Debug, not exception: it is a record *about* a crash, and must not inflate exception stats.
	TestTrue(TEXT("reported as debug"), Event.Data.Type == EFlockLogEventType::Debug);

	const FString* Classification = Event.Data.ExtraData.Find(TEXT("classification"));
	TestTrue(TEXT("classification present"), Classification != nullptr);
	if (Classification != nullptr)
	{
		TestEqual(TEXT("died backgrounded"), *Classification, TEXT("background_kill"));
	}
	const FString* Previous = Event.Data.ExtraData.Find(TEXT("previous_session_id"));
	TestTrue(TEXT("previous session present"), Previous != nullptr);
	if (Previous != nullptr)
	{
		TestEqual(TEXT("prefers the server id"), *Previous, TEXT("srv-old"));
	}
	const FString* Exceptions = Event.Data.ExtraData.Find(TEXT("unhandled_exception_count"));
	TestTrue(TEXT("exception count carried"), Exceptions != nullptr);
	if (Exceptions != nullptr)
	{
		TestEqual(TEXT("count"), *Exceptions, TEXT("2"));
	}

	// Reported once only. This must relaunch over the SAME files — a fresh directory would pass even
	// if the marker were never cleared, which is exactly the bug this guards against.
	Fix.Cache->Clear();
	// This launch quits cleanly, so its own marker (which runs from start-up) is not a death to report.
	Fix.Provider->Shutdown();
	Fix.EndLaunchWithoutShuttingDown();
	{
		FFixture NextLaunch(FFlockAnalyticsConfig(), Owner.Dir);
		NextLaunch.Provider->Initialize();
		TestEqual(TEXT("the same death is not reported twice"), NextLaunch.Provider->GetPendingEventCount(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTickTest, "Flock.Analytics.Provider.Tick",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTickTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.EventBufferFlushIntervalSeconds = 10.f;
	Config.HeartbeatIntervalSeconds = 60.f;
	Config.bTrackFps = false;
	FFixture Fix(Config);
	Fix.Provider->Initialize();
	Fix.Provider->StartSession(TEXT("p-1"));

	Fix.Provider->LogEvent(TEXT("queued"));
	TestEqual(TEXT("spooled"), Fix.Provider->GetPendingEventCount(), 1);

	// Below the flush interval nothing goes out.
	Fix.Provider->TickForTesting(5.f);
	TestEqual(TEXT("not flushed yet"), Fix.Provider->GetPendingEventCount(), 1);

	// Crossing it drains the spool without an explicit Flush call.
	Fix.Provider->TickForTesting(6.f);
	TestEqual(TEXT("interval flush drained it"), Fix.Provider->GetPendingEventCount(), 0);

	// Session time accrues from the ticks.
	TestEqual(TEXT("duration accumulated"), Fix.Provider->GetCurrentSnapshot().DurationSeconds, 11.f);

	// The heartbeat is local: it refreshes the on-disk death-time estimate and stamps the session,
	// and must not cost a round trip. The spool was drained above, so an interval flush issues no
	// request either — which makes ANY new request here proof that the heartbeat hit the network.
	const int32 CallsBefore = Fix.Fake->Requests.Num();
	Fix.Provider->TickForTesting(60.f);
	const FFlockSessionSnapshot Snapshot = Fix.Provider->GetCurrentSnapshot();
	TestFalse(TEXT("heartbeat stamped the session"), Snapshot.LastHeartbeatUtc.IsEmpty());
	TestEqual(TEXT("heartbeat issued no request"), Fix.Fake->Requests.Num(), CallsBefore);
	return true;
}

// ── Gameplay events: POST analytics/events ──

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTrackEventShapeTest, "Flock.Analytics.Provider.TrackEvent.Shape",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTrackEventShapeTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->StartSession(TEXT("p-fixture"));
	TestEqual(TEXT("precondition: the session registered"), Fix.Provider->GetCurrentSessionId(), TEXT("srv-1"));

	FFlockCommandData Properties;
	Properties.Set(TEXT("level"), 3).Set(TEXT("won"), true).Set(TEXT("playerLevel"), TEXT("gold"));
	TestTrue(TEXT("accepted"), Fix.Provider->TrackEvent(TEXT("level_complete"), Properties, TEXT("progression")));

	// Recording never touches the network.
	TestEqual(TEXT("spooled"), Fix.Provider->GetPendingAnalyticsEventCount(), 1);
	TestEqual(TEXT("not sent"), Fix.Fake->CountTo(TEXT("analytics/events")), 0);

	bool bFlushed = false;
	Fix.Provider->Flush([&bFlushed](TFlockResult<FFlockAnalyticsAck> Result) { bFlushed = Result.bSuccess; });
	TestTrue(TEXT("flush succeeded"), bFlushed);
	TestEqual(TEXT("delivered"), Fix.Provider->GetPendingAnalyticsEventCount(), 0);

	const TArray<TArray<TSharedPtr<FJsonObject>>> Batches = Fix.SentEventBatches();
	TestEqual(TEXT("one request"), Batches.Num(), 1);
	TestEqual(TEXT("one event in it"), FlockTestAt(Batches, 0).Num(), 1);
	const TSharedPtr<FJsonObject> Event = FlockTestAt(FlockTestAt(Batches, 0), 0);
	TestEqual(TEXT("player"), JsonString(Event, TEXT("player_id")), TEXT("p-fixture"));
	TestEqual(TEXT("name"), JsonString(Event, TEXT("event_name")), TEXT("level_complete"));
	TestEqual(TEXT("category"), JsonString(Event, TEXT("event_category")), TEXT("progression"));
	TestEqual(TEXT("the player's own session"), JsonString(Event, TEXT("session_id")), TEXT("srv-1"));
	TestNotEqual(TEXT("timestamped"), JsonString(Event, TEXT("timestamp")), FString(TEXT("<absent>")));

	const TSharedPtr<FJsonObject>* Props = nullptr;
	const bool bHasProps = Event.IsValid() && Event->TryGetObjectField(TEXT("properties"), Props) && Props->IsValid();
	TestTrue(TEXT("properties is an object"), bHasProps);
	if (bHasProps)
	{
		TestTrue(TEXT("an int stays a number"), FlockTestSpelling::HasMemberSpelled(*Props, TEXT("level")) && (*Props)->HasTypedField<EJson::Number>(TEXT("level")));
		TestTrue(TEXT("a bool stays a bool"), FlockTestSpelling::HasMemberSpelled(*Props, TEXT("won")) && (*Props)->HasTypedField<EJson::Boolean>(TEXT("won")));
		TestTrue(TEXT("keys kept verbatim"), FlockTestSpelling::HasMemberSpelled(*Props, TEXT("playerLevel")));
	}

	// Spool bookkeeping never reaches the wire.
	const FFlockHttpRequest* Sent = Fix.Fake->Requests.FindByPredicate(
		[](const FFlockHttpRequest& Request) { return Request.Url.Contains(TEXT("analytics/events")); });
	TestTrue(TEXT("no attempt counter on the wire"), Sent != nullptr && !Sent->JsonBody.Contains(TEXT("_flock_failed_sends")));
	TestTrue(TEXT("no local session id on the wire"), Sent != nullptr && !Sent->JsonBody.Contains(TEXT("local_session_id")));

	// Nothing optional given: the category is omitted, and properties is still an object.
	Fix.Provider->TrackEvent(TEXT("menu_open"));
	Fix.Provider->Flush();
	const TArray<TArray<TSharedPtr<FJsonObject>>> After = Fix.SentEventBatches();
	TestEqual(TEXT("second request"), After.Num(), 2);
	const TSharedPtr<FJsonObject> Bare = FlockTestAt(FlockTestAt(After, 1), 0);
	TestTrue(TEXT("precondition: the bare event was sent"), Bare.IsValid());
	TestFalse(TEXT("no category member"), Bare.IsValid() && Bare->HasField(TEXT("event_category")));
	TestTrue(TEXT("empty properties still an object"), FlockTestSpelling::HasMemberSpelled(Bare, TEXT("properties")) && Bare->HasTypedField<EJson::Object>(TEXT("properties")));

	// A player switch without the session ending: the previous player's session is never attached to the new one's event.
	FString TokenError;
	Fix.Session->SetTokens(MakeTestJwt(TEXT("p-other")), TEXT("r-o"), TokenError);
	TestTrue(TEXT("precondition: the previous session is still open"), Fix.Provider->HasActiveSession());
	Fix.Provider->TrackEvent(TEXT("after_switch"));
	const TArray<FFlockSpooledAnalyticsEvent> Switched = Fix.SpooledEvents();
	TestEqual(TEXT("recorded under the new player"), FlockTestAt(Switched, 0).Event.PlayerId, TEXT("p-other"));
	TestTrue(TEXT("without the previous player's session id"), FlockTestAt(Switched, 0).Event.SessionId.IsEmpty());
	TestTrue(TEXT("or its local session"), FlockTestAt(Switched, 0).LocalSessionId.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTrackEventRefusalTest, "Flock.Analytics.Provider.TrackEvent.Refusals",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTrackEventRefusalTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();

	TestFalse(TEXT("an empty name is refused"), Fix.Provider->TrackEvent(FString()));
	TestFalse(TEXT("a blank name is refused"), Fix.Provider->TrackEvent(TEXT("  \t ")));
	// The server writes session_started when a session starts, and would count a client's copy as a second session.
	TestFalse(TEXT("session_started is refused"), Fix.Provider->TrackEvent(FFlockAnalyticsProvider::ReservedSessionStartedEvent));
	// The server cannot store a longer name or category, and fails the whole request for one.
	const FString LongestName = FString::ChrN(FFlockAnalyticsProvider::MaxEventNameLength, TEXT('n'));
	const FString LongestCategory = FString::ChrN(FFlockAnalyticsProvider::MaxEventCategoryLength, TEXT('c'));
	TestFalse(TEXT("a name one character over the limit is refused"), Fix.Provider->TrackEvent(LongestName + TEXT("n")));
	TestFalse(TEXT("a category one character over the limit is refused"),
		Fix.Provider->TrackEvent(TEXT("level_complete"), FFlockCommandData(), LongestCategory + TEXT("c")));
	TestEqual(TEXT("nothing spooled"), Fix.Provider->GetPendingAnalyticsEventCount(), 0);

	// Only that exact name is reserved.
	TestTrue(TEXT("a longer name is fine"), Fix.Provider->TrackEvent(TEXT("session_started_tutorial")));
	TestTrue(TEXT("a different case is a different name"), Fix.Provider->TrackEvent(TEXT("Session_Started")));
	TestTrue(TEXT("Session_End is a different name from the SDK's session_end"), Fix.Provider->TrackEvent(TEXT("Session_End")));
	TestTrue(TEXT("the longest name and category the server stores are fine"),
		Fix.Provider->TrackEvent(LongestName, FFlockCommandData(), LongestCategory));
	TestEqual(TEXT("all four spooled"), Fix.Provider->GetPendingAnalyticsEventCount(), 4);

	Fix.Provider->EraseLocalData();
	TestEqual(TEXT("erasing local data takes them"), Fix.Provider->GetPendingAnalyticsEventCount(), 0);

	// Consent is the same hard gate it is for everything else.
	{
		FFlockAnalyticsConfig Config;
		Config.bRequireExplicitConsent = true;
		FFixture Gated(Config);
		Gated.Provider->Initialize();
		TestFalse(TEXT("refused without consent"), Gated.Provider->TrackEvent(TEXT("level_complete")));
		TestEqual(TEXT("and not held either"), Gated.Provider->GetPendingAnalyticsEventCount(), 0);
		Gated.Provider->SetConsent(true);
		TestTrue(TEXT("accepted once granted"), Gated.Provider->TrackEvent(TEXT("level_complete")));
		Gated.Provider->SetConsent(false);
		TestEqual(TEXT("withdrawing drops spooled gameplay events"), Gated.Provider->GetPendingAnalyticsEventCount(), 0);
	}

	{
		FFlockAnalyticsConfig Config;
		Config.bEnabled = false;
		FFixture Off(Config);
		Off.Provider->Initialize();
		TestFalse(TEXT("refused when analytics is off"), Off.Provider->TrackEvent(TEXT("level_complete")));
		TestEqual(TEXT("nothing spooled when off"), Off.Provider->GetPendingAnalyticsEventCount(), 0);
	}
	return true;
}

/**
 * An event recorded while nobody is signed in is held — the server refuses one with no player — and belongs to whoever
 * signs in next. One recorded earlier keeps the player it was recorded under, and each player's events travel apart.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTrackEventAttributionTest, "Flock.Analytics.Provider.TrackEvent.Attribution",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTrackEventAttributionTest::RunTest(const FString& Parameters)
{
	{
		FFixture Out;
		Out.Session->ClearTokens();
		Out.Provider->Initialize();
		TestTrue(TEXT("accepted while signed out"), Out.Provider->TrackEvent(TEXT("title_screen")));
		Out.Provider->Flush();
		TestEqual(TEXT("a held event costs no request"), Out.Fake->CountTo(TEXT("analytics/events")), 0);
		TestEqual(TEXT("and stays held"), Out.Provider->GetPendingAnalyticsEventCount(), 1);
		Out.Provider->HandleAuthenticated(FString());
		TestTrue(TEXT("an empty sign-in attributes nothing"), FlockTestAt(Out.SpooledEvents(), 0).Event.PlayerId.IsEmpty());
		TestEqual(TEXT("and sends nothing"), Out.Fake->CountTo(TEXT("analytics/events")), 0);
	}

	// An event that already has its player waits while nobody is signed in, and goes once someone is.
	{
		FFixture Waiting;
		Waiting.Provider->Initialize();
		Waiting.Provider->TrackEvent(TEXT("played_then_signed_out"));
		Waiting.Session->ClearTokens();
		Waiting.Provider->Flush();
		TestEqual(TEXT("nothing sent while nobody is signed in"), Waiting.Fake->CountTo(TEXT("analytics/events")), 0);
		FString TokenError;
		Waiting.Session->SetTokens(MakeTestJwt(TEXT("p-fixture")), TEXT("r-1"), TokenError);
		Waiting.Provider->Flush();
		TestEqual(TEXT("sent once someone is"), Waiting.Fake->CountTo(TEXT("analytics/events")), 1);
	}

	// A held event is never sent without a player, even after a sign-in that nobody told analytics about.
	{
		FFixture Unattributed;
		Unattributed.Provider->Initialize();
		Unattributed.Session->ClearTokens();
		Unattributed.Provider->TrackEvent(TEXT("held_through_a_quiet_sign_in"));
		FString TokenError;
		Unattributed.Session->SetTokens(MakeTestJwt(TEXT("p-fixture")), TEXT("r-1"), TokenError);
		Unattributed.Provider->Flush();
		TestEqual(TEXT("a held event is not sent without a player"), Unattributed.Fake->CountTo(TEXT("analytics/events")), 0);
		TestEqual(TEXT("and stays held"), Unattributed.Provider->GetPendingAnalyticsEventCount(), 1);
	}

	FFixture Fix;
	Fix.Provider->Initialize();

	// Played as p-fixture while the route was down, then signed out and kept playing.
	Fix.Fake->On(TEXT("analytics/events"), FFlockFakeTransport::Offline());
	Fix.Provider->TrackEvent(TEXT("played_as_fixture"));
	Fix.Session->ClearTokens();
	Fix.Provider->TrackEvent(TEXT("played_signed_out"));

	TArray<FFlockSpooledAnalyticsEvent> Spooled = Fix.SpooledEvents();
	TestEqual(TEXT("both spooled"), Spooled.Num(), 2);
	TestEqual(TEXT("recorded under the signed-in player"), FlockTestAt(Spooled, 0).Event.PlayerId, TEXT("p-fixture"));
	TestTrue(TEXT("held without a player"), FlockTestAt(Spooled, 1).Event.PlayerId.IsEmpty());
	TestTrue(TEXT("a held event carries no session"), FlockTestAt(Spooled, 1).LocalSessionId.IsEmpty());

	FString TokenError;
	Fix.Session->SetTokens(MakeTestJwt(TEXT("p-2")), TEXT("r-2"), TokenError);
	Fix.Provider->HandleAuthenticated(TEXT("p-2"));

	Spooled = Fix.SpooledEvents();
	TestEqual(TEXT("already attributed: keeps its player"), FlockTestAt(Spooled, 0).Event.PlayerId, TEXT("p-fixture"));
	TestEqual(TEXT("held: now the new player's"), FlockTestAt(Spooled, 1).Event.PlayerId, TEXT("p-2"));

	// Back online: one request per player, never a mixed batch.
	Fix.Fake->On(TEXT("analytics/events"), FFlockFakeTransport::Ok(TEXT("{\"ok\":true}")));
	const int32 Before = Fix.Fake->CountTo(TEXT("analytics/events"));
	bool bFlushed = false;
	Fix.Provider->Flush([&bFlushed](TFlockResult<FFlockAnalyticsAck> Result) { bFlushed = Result.bSuccess; });
	TestTrue(TEXT("delivered"), bFlushed);
	TestEqual(TEXT("nothing left"), Fix.Provider->GetPendingAnalyticsEventCount(), 0);
	TestEqual(TEXT("one request per player"), Fix.Fake->CountTo(TEXT("analytics/events")) - Before, 2);

	const TArray<TArray<TSharedPtr<FJsonObject>>> Batches = Fix.SentEventBatches();
	const TArray<TSharedPtr<FJsonObject>> ForFixture = FlockTestAt(Batches, Batches.Num() - 2);
	const TArray<TSharedPtr<FJsonObject>> ForSecond = FlockTestAt(Batches, Batches.Num() - 1);
	TestEqual(TEXT("first batch holds one event"), ForFixture.Num(), 1);
	TestEqual(TEXT("first batch is p-fixture's"), JsonString(FlockTestAt(ForFixture, 0), TEXT("player_id")), TEXT("p-fixture"));
	TestEqual(TEXT("second batch holds one event"), ForSecond.Num(), 1);
	TestEqual(TEXT("second batch is p-2's"), JsonString(FlockTestAt(ForSecond, 0), TEXT("player_id")), TEXT("p-2"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTrackEventRefusedPlayerTest, "Flock.Analytics.Provider.TrackEvent.RefusedPlayer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTrackEventRefusedPlayerTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->TrackEvent(TEXT("from_deleted_player"));
	FString TokenError;
	Fix.Session->SetTokens(MakeTestJwt(TEXT("p-b")), TEXT("r-b"), TokenError);
	Fix.Provider->TrackEvent(TEXT("from_live_player"));

	// The route refuses a whole batch for one player it does not know. That must cost only that player's events.
	Fix.Fake->OnSequence(TEXT("analytics/events"),
		{ FFlockFakeTransport::Coded(404, TEXT("analytics.player_not_found")), FFlockFakeTransport::Ok(TEXT("{\"ok\":true}")) });
	bool bFlushed = true;
	FFlockError Reported;
	Fix.Provider->Flush([&bFlushed, &Reported](TFlockResult<FFlockAnalyticsAck> Result)
	{
		bFlushed = Result.bSuccess;
		Reported = Result.Error;
	});
	TestFalse(TEXT("the refusal is reported: those events were lost"), bFlushed);
	TestEqual(TEXT("by the server's code"), Reported.Code, TEXT("analytics.player_not_found"));
	TestEqual(TEXT("refused events dropped, not retried forever"), Fix.Provider->GetPendingAnalyticsEventCount(), 0);
	const TArray<TArray<TSharedPtr<FJsonObject>>> Batches = Fix.SentEventBatches();
	TestEqual(TEXT("two requests"), Batches.Num(), 2);
	TestEqual(TEXT("the refused batch was p-fixture's"),
		JsonString(FlockTestAt(FlockTestAt(Batches, 0), 0), TEXT("player_id")), TEXT("p-fixture"));
	TestEqual(TEXT("the other player's events still went"),
		JsonString(FlockTestAt(FlockTestAt(Batches, 1), 0), TEXT("player_id")), TEXT("p-b"));

	// A failure the server did not decide stops the pass and keeps everything.
	{
		FFixture Busy;
		Busy.Provider->Initialize();
		Busy.Provider->TrackEvent(TEXT("from_a"));
		FString Error;
		Busy.Session->SetTokens(MakeTestJwt(TEXT("p-b")), TEXT("r-b"), Error);
		Busy.Provider->TrackEvent(TEXT("from_b"));
		Busy.Fake->On(TEXT("analytics/events"), FFlockFakeTransport::Status(500, TEXT("{}")));
		bool bFailed = false;
		Busy.Provider->Flush([&bFailed](TFlockResult<FFlockAnalyticsAck> Result) { bFailed = !Result.bSuccess; });
		TestTrue(TEXT("the failure is reported"), bFailed);
		TestEqual(TEXT("both kept"), Busy.Provider->GetPendingAnalyticsEventCount(), 2);
		TestEqual(TEXT("the pass stopped at the first player"), Busy.Fake->CountTo(TEXT("analytics/events")), 1);
		const TArray<FFlockSpooledAnalyticsEvent> Spooled = Busy.SpooledEvents();
		TestEqual(TEXT("the sent event counts a failed send"), FlockTestAt(Spooled, 0).FailedSends, 1);
		TestEqual(TEXT("the unsent one is not"), FlockTestAt(Spooled, 1).FailedSends, 0);
	}
	return true;
}

// ── Player ids are compared letter for letter: two players spelled otherwise are two batches ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTrackEventPlayersSpelledOtherwiseTest, "Flock.Analytics.Provider.TrackEvent.PlayersSpelledOtherwiseAreTwoBatches",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTrackEventPlayersSpelledOtherwiseTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->TrackEvent(TEXT("from_lower"));
	FString TokenError;
	Fix.Session->SetTokens(MakeTestJwt(TEXT("P-FIXTURE")), TEXT("r-b"), TokenError);
	Fix.Provider->TrackEvent(TEXT("from_upper"));
	Fix.Fake->On(TEXT("analytics/events"), FFlockFakeTransport::Ok(TEXT("{\"ok\":true}")));

	bool bFlushed = false;
	Fix.Provider->Flush([&bFlushed](TFlockResult<FFlockAnalyticsAck> Result) { bFlushed = Result.bSuccess; });
	TestTrue(TEXT("the flush succeeded"), bFlushed);
	const TArray<TArray<TSharedPtr<FJsonObject>>> Batches = Fix.SentEventBatches();
	if (TestEqual(TEXT("one batch a player: the ids differ only in case and are two players"), Batches.Num(), 2))
	{
		TestEqualSensitive(TEXT("the first batch is the first player's"),
			JsonString(FlockTestAt(FlockTestAt(Batches, 0), 0), TEXT("player_id")), FString(TEXT("p-fixture")));
		TestEqualSensitive(TEXT("the second the other's"),
			JsonString(FlockTestAt(FlockTestAt(Batches, 1), 0), TEXT("player_id")), FString(TEXT("P-FIXTURE")));
	}
	return true;
}

/**
 * A build that did not check lengths may have queued an event the server cannot store. It is dropped when found, never
 * sent: the server fails the whole request for it, so every event beside it would be held back until its attempts ran out.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTrackEventTooLongToStoreTest, "Flock.Analytics.Provider.TrackEvent.TooLongToStoreIsNotSent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTrackEventTooLongToStoreTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->TrackEventAsPlayerForTesting(TEXT("p-fixture"), FString::ChrN(FFlockAnalyticsProvider::MaxEventNameLength + 1, TEXT('n')));
	Fix.Provider->TrackEventAsPlayerForTesting(TEXT("p-fixture"), FString::ChrN(FFlockAnalyticsProvider::MaxEventNameLength, TEXT('n')));
	TestTrue(TEXT("an ordinary event is accepted"), Fix.Provider->TrackEvent(TEXT("level_complete")));
	TestEqual(TEXT("precondition: all three queued"), Fix.Provider->GetPendingAnalyticsEventCount(), 3);

	Fix.Fake->On(TEXT("analytics/events"), FFlockFakeTransport::Ok(TEXT("{\"ok\":true}")));
	bool bFlushed = false;
	Fix.Provider->Flush([&bFlushed](TFlockResult<FFlockAnalyticsAck> Result) { bFlushed = Result.bSuccess; });
	TestTrue(TEXT("the flush succeeded"), bFlushed);
	TestEqual(TEXT("nothing is left queued"), Fix.Provider->GetPendingAnalyticsEventCount(), 0);

	const TArray<TArray<TSharedPtr<FJsonObject>>> Batches = Fix.SentEventBatches();
	TestEqual(TEXT("one request"), Batches.Num(), 1);
	TestEqual(TEXT("carrying the two events the server can store"), FlockTestAt(Batches, 0).Num(), 2);
	for (const TSharedPtr<FJsonObject>& Event : FlockTestAt(Batches, 0))
	{
		TestTrue(TEXT("no event name longer than the server stores"),
			JsonString(Event, TEXT("event_name")).Len() <= FFlockAnalyticsProvider::MaxEventNameLength);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTrackEventSessionConflictTest, "Flock.Analytics.Provider.TrackEvent.SessionConflict",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTrackEventSessionConflictTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->StartSession(TEXT("p-fixture"));
	Fix.Provider->TrackEvent(TEXT("in_session"));

	// A session id the server does not know answers 409. The event itself is fine, so it goes once more without one.
	Fix.Fake->OnSequence(TEXT("analytics/events"),
		{ FFlockFakeTransport::Coded(409, TEXT("request.conflict")), FFlockFakeTransport::Ok(TEXT("{\"ok\":true}")) });
	bool bFlushed = false;
	Fix.Provider->Flush([&bFlushed](TFlockResult<FFlockAnalyticsAck> Result) { bFlushed = Result.bSuccess; });
	TestTrue(TEXT("delivered"), bFlushed);
	TestEqual(TEXT("nothing left"), Fix.Provider->GetPendingAnalyticsEventCount(), 0);
	const TArray<TArray<TSharedPtr<FJsonObject>>> Batches = Fix.SentEventBatches();
	TestEqual(TEXT("sent twice"), Batches.Num(), 2);
	TestEqual(TEXT("first with the session"), JsonString(FlockTestAt(FlockTestAt(Batches, 0), 0), TEXT("session_id")), TEXT("srv-1"));
	TestEqual(TEXT("then without it"), JsonString(FlockTestAt(FlockTestAt(Batches, 1), 0), TEXT("session_id")), TEXT("<absent>"));
	TestEqual(TEXT("the same event"), JsonString(FlockTestAt(FlockTestAt(Batches, 1), 0), TEXT("event_name")), TEXT("in_session"));

	// The live session keeps that id for its own end, but no later event carries it into another refusal.
	Fix.Provider->TrackEvent(TEXT("later_in_session"));
	const TArray<FFlockSpooledAnalyticsEvent> Later = Fix.SpooledEvents();
	TestTrue(TEXT("recorded without the refused session id"), FlockTestAt(Later, 0).Event.SessionId.IsEmpty());
	TestTrue(TEXT("or its local session"), FlockTestAt(Later, 0).LocalSessionId.IsEmpty());
	Fix.Provider->Flush();
	TestEqual(TEXT("sent once, with no second refusal"), Fix.Fake->CountTo(TEXT("analytics/events")), 3);

	// A second 409 is a refusal, not a loop.
	{
		FFixture Twice;
		Twice.Provider->Initialize();
		Twice.Provider->StartSession(TEXT("p-fixture"));
		Twice.Provider->TrackEvent(TEXT("in_session"));
		Twice.Fake->On(TEXT("analytics/events"), FFlockFakeTransport::Coded(409, TEXT("request.conflict")));
		Twice.Provider->Flush();
		TestEqual(TEXT("retried once, not again"), Twice.Fake->CountTo(TEXT("analytics/events")), 2);
		TestEqual(TEXT("then dropped"), Twice.Provider->GetPendingAnalyticsEventCount(), 0);
	}

	// Without a session id there is nothing to strip, so a 409 is a refusal at once.
	{
		FFixture Sessionless;
		Sessionless.Provider->Initialize();
		Sessionless.Provider->TrackEvent(TEXT("no_session"));
		Sessionless.Fake->On(TEXT("analytics/events"), FFlockFakeTransport::Coded(409, TEXT("request.conflict")));
		Sessionless.Provider->Flush();
		TestEqual(TEXT("not retried"), Sessionless.Fake->CountTo(TEXT("analytics/events")), 1);
		TestEqual(TEXT("dropped"), Sessionless.Provider->GetPendingAnalyticsEventCount(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsConflictSplitTest, "Flock.Analytics.Provider.TrackEvent.AConflictCostsOnlyTheEntryThatCausedIt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsConflictSplitTest::RunTest(const FString& Parameters)
{
	const auto Queue = [](FFixture& Fix, const TCHAR* Name, const TCHAR* SessionId)
	{
		FFlockSpooledAnalyticsEvent Entry;
		Entry.Event.PlayerId = TEXT("p-fixture");
		Entry.Event.EventName = Name;
		Entry.Event.Timestamp = TEXT("2026-12-01T10:00:00.000Z");
		Entry.Event.SessionId = SessionId;
		Fix.EventCache->Enqueue(FFlockAnalyticsJson::SerializeSpooledAnalyticsEvent(Entry));
	};
	const FFlockHttpResponse Conflict = FFlockFakeTransport::Coded(409, TEXT("request.conflict"));
	const FFlockHttpResponse Stored = FFlockFakeTransport::Ok(TEXT("{\"ok\":true}"));

	// Events of three sessions, the second unknown to the server: only its events lose their session id.
	{
		FFixture Fix;
		Fix.Provider->Initialize();
		Queue(Fix, TEXT("first"), TEXT("srv-known"));
		Queue(Fix, TEXT("second"), TEXT("srv-gone"));
		Queue(Fix, TEXT("third"), TEXT("srv-other"));
		Queue(Fix, TEXT("fourth"), TEXT("srv-gone"));
		Fix.Fake->OnSequence(TEXT("analytics/events"), { Conflict, Stored, Conflict, Stored });
		Fix.Provider->Flush();
		const TArray<TArray<TSharedPtr<FJsonObject>>> Batches = Fix.SentEventBatches();
		if (!TestEqual(TEXT("Together, then one at a time, the refused one twice"), Batches.Num(), 6))
		{
			return false;
		}
		TestEqual(TEXT("The first keeps its session"), JsonString(FlockTestAt(Batches[1], 0), TEXT("session_id")), TEXT("srv-known"));
		TestEqual(TEXT("The second is refused with its own"), JsonString(FlockTestAt(Batches[2], 0), TEXT("session_id")), TEXT("srv-gone"));
		TestEqual(TEXT("and sent without it"), JsonString(FlockTestAt(Batches[3], 0), TEXT("session_id")), TEXT("<absent>"));
		TestEqual(TEXT("still the second"), JsonString(FlockTestAt(Batches[3], 0), TEXT("event_name")), TEXT("second"));
		TestEqual(TEXT("The third keeps its session"), JsonString(FlockTestAt(Batches[4], 0), TEXT("session_id")), TEXT("srv-other"));
		TestEqual(TEXT("The fourth goes without the refused one at once"), JsonString(FlockTestAt(Batches[5], 0), TEXT("session_id")), TEXT("<absent>"));
		TestEqual(TEXT("Nothing left"), Fix.Provider->GetPendingAnalyticsEventCount(), 0);
	}

	// A conflict that is not about a session: only the entry refused alone goes.
	{
		FFixture Fix;
		Fix.Provider->Initialize();
		Queue(Fix, TEXT("first"), TEXT(""));
		Queue(Fix, TEXT("second"), TEXT(""));
		Queue(Fix, TEXT("third"), TEXT(""));
		Fix.Fake->OnSequence(TEXT("analytics/events"), { Conflict, Stored, Conflict, Stored });
		Fix.Provider->Flush();
		const TArray<TArray<TSharedPtr<FJsonObject>>> Batches = Fix.SentEventBatches();
		TestEqual(TEXT("Together, then each alone"), Batches.Num(), 4);
		TestEqual(TEXT("The one after the refused one was sent"), Batches.Num() == 4 ? JsonString(FlockTestAt(Batches[3], 0), TEXT("event_name")) : FString(), TEXT("third"));
	}

	// The log entries too.
	{
		FFixture Fix;
		Fix.Provider->Initialize();
		Fix.Provider->LogEvent(TEXT("first"));
		Fix.Provider->LogEvent(TEXT("second"));
		Fix.Fake->OnSequence(TEXT("log_event"), { Conflict, Conflict, Stored });
		Fix.Provider->Flush();
		TestEqual(TEXT("Together, then each alone"), Fix.Fake->CountTo(TEXT("log_event")), 3);
		TestEqual(TEXT("Nothing left"), Fix.Provider->GetPendingEventCount(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsWrongAddressTest, "Flock.Analytics.Provider.AWrongApiUrlEmptiesNoQueue",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsWrongAddressTest::RunTest(const FString& Parameters)
{
	const TArray<FFlockHttpResponse> NoRoute = { FFlockFakeTransport::Status(404, TEXT("<html>not here</html>")),
		FFlockFakeTransport::Status(404, TEXT("{\"detail\":{\"code\":\"request.not_found\",\"message\":\"Not Found\"}}")),
		FFlockFakeTransport::Status(405, TEXT("{\"detail\":\"Method Not Allowed\"}")) };
	for (const FFlockHttpResponse& Answer : NoRoute)
	{
		FFixture Fix;
		Fix.Provider->Initialize();
		Fix.Provider->LogEvent(TEXT("diagnostic"));
		Fix.Provider->TrackEvent(TEXT("gameplay"));
		FFlockSessionSnapshot End;
		End.SessionId = TEXT("local-1");
		End.ServerSessionId = TEXT("srv-9");
		End.PlayerId = TEXT("p-fixture");
		Fix.EndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(End));
		Fix.Fake->On(TEXT("log_event"), Answer);
		Fix.Fake->On(TEXT("analytics/events"), Answer);
		Fix.OnClose(TEXT("srv-9"), Answer);
		Fix.Fake->On(TEXT("log_event"), Answer);
		for (int32 Time = 0; Time < FFlockAnalyticsProvider::MaxFailedSends + 2; ++Time)
		{
			Fix.Provider->Flush();
		}
		TestEqual(TEXT("The log entry waits"), Fix.Provider->GetPendingEventCount(), 1);
		TestEqual(TEXT("The event waits"), Fix.Provider->GetPendingAnalyticsEventCount(), 1);
		TestEqual(TEXT("The session end waits"), Fix.EndCache->PendingCount(), 1);
	}

	// Counter-case: the server's own word on the session.
	FFixture Fix;
	Fix.Provider->Initialize();
	FFlockSessionSnapshot End;
	End.SessionId = TEXT("local-1");
	End.ServerSessionId = TEXT("srv-9");
	End.PlayerId = TEXT("p-fixture");
	Fix.EndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(End));
	Fix.OnClose(TEXT("srv-9"), FFlockFakeTransport::Status(404, TEXT("{\"detail\":{\"code\":\"request.not_found\",\"message\":\"Session not found\"}}")));
	Fix.Provider->Flush();
	TestEqual(TEXT("An end of a session the server does not have goes"), Fix.EndCache->PendingCount(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsWaitEndsTest, "Flock.Analytics.Provider.AnyDeliveryEndsTheLongerWaitAfterAnOutage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsWaitEndsTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.EventBufferFlushIntervalSeconds = 10.f;
	Config.HeartbeatIntervalSeconds = 0.f;
	Config.bTrackFps = false;
	FFixture Fix(Config);
	Fix.Provider->Initialize();
	Fix.Provider->LogEvent(TEXT("one"));
	Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Status(503, TEXT("{}")));
	Fix.Provider->TickForTesting(11.f);
	Fix.Provider->TickForTesting(21.f);
	TestTrue(TEXT("Precondition: the wait grew"), Fix.Provider->GetFlushWaitSecondsForTesting() > 10.f);

	// The game's own flush, still refused: it learned nothing new.
	Fix.Provider->Flush();
	TestTrue(TEXT("A failed one leaves the wait"), Fix.Provider->GetFlushWaitSecondsForTesting() > 10.f);

	// One that found another flush on its way says nothing either.
	Fix.Fake->bDeferred = true;
	Fix.Provider->Flush();
	Fix.Provider->Flush();
	TestTrue(TEXT("Nor does one that sent nothing"), Fix.Provider->GetFlushWaitSecondsForTesting() > 10.f);
	Fix.Provider->TickForTesting(1000.f);
	TestTrue(TEXT("Nor a periodic one that sent nothing"), Fix.Provider->GetFlushWaitSecondsForTesting() > 10.f);
	Fix.Fake->FlushPending();
	Fix.Fake->bDeferred = false;

	Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Ok(TEXT("{}")));
	Fix.Provider->Flush();
	TestEqual(TEXT("Precondition: delivered"), Fix.Provider->GetPendingEventCount(), 0);
	TestEqual(TEXT("Back to the ordinary interval"), Fix.Provider->GetFlushWaitSecondsForTesting(), 0.f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsStartOnceTest, "Flock.Analytics.Provider.ASessionStartWhoseAnswerWasLostIsNotSentAgainAtOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsStartOnceTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.HeartbeatIntervalSeconds = 60.f;
	Config.EventBufferFlushIntervalSeconds = 0.f;
	Config.bTrackFps = false;
	const TPair<FFlockHttpResponse, bool> Lost[] = { { FFlockFakeTransport::Timeout(), true }, { FFlockFakeTransport::Dropped(), true },
		{ FFlockFakeTransport::Offline(), false } };
	for (const TPair<FFlockHttpResponse, bool>& Answer : Lost)
	{
		const bool bReachedTheServer = Answer.Value;
		FFixture Fix(Config);
		FFlockRetryPolicy Retries;
		Retries.MaxRetries = 3;
		Retries.InitialDelaySeconds = 0.f;
		Retries.MaxDelaySeconds = 0.f;
		Fix.Provider = MakeShared<FFlockAnalyticsProvider>(Fix.Client, Retries, MakeShared<FFlockNullLogger>(), Fix.Session, Fix.Events,
			TEXT("http://x/v1"), Fix.Same(Config), Fix.Deps, TEXT("gv-1"), TEXT("0.7.0"));
		double Now = 1000.0;
		Fix.Provider->SetClockForTesting([&Now]() { return Now; });
		Fix.Provider->Initialize();
		const auto Starts = [&Fix]() { return Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")); };
		const auto Beat = [&Fix, &Now](double Seconds) { Now += Seconds; Fix.Provider->TickForTesting(static_cast<float>(Seconds)); };

		Fix.OnRegistration(Answer.Key);
		Fix.Provider->StartSession(TEXT("p-fixture"));
		for (int32 Frame = 0; Frame < 5; ++Frame)
		{
			FTSTicker::GetCoreTicker().Tick(0.1f);
		}
		TestEqual(TEXT("Sent once"), Starts(), 1);
		Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-late\"}")));
		Beat(61.0);
		if (!bReachedTheServer)
		{
			TestEqual(TEXT("One that never reached the server goes at the next heartbeat"), Starts(), 2);
			continue;
		}
		TestEqual(TEXT("The next heartbeat leaves it"), Starts(), 1);
		// Its end, queued meanwhile, does not register it either.
		Fix.Provider->EndSession(EFlockSessionEndReason::Manual);
		Fix.Provider->Flush();
		TestEqual(TEXT("Nor does its end"), Starts(), 1);
		TestEqual(TEXT("which waits"), Fix.EndCache->PendingCount(), 1);
		Beat(61.0);
		Fix.Provider->Flush();
		TestEqual(TEXT("Two heartbeats later it goes"), Starts(), 2);
		TestEqual(TEXT("and is closed"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-late")), 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsUnqueuedEndWaitsTest, "Flock.Analytics.Provider.AnEndWithNoQueueWaitsForItsSessionsStartToo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsUnqueuedEndWaitsTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.HeartbeatIntervalSeconds = 60.f;
	Config.EventBufferFlushIntervalSeconds = 0.f;
	Config.bTrackFps = false;
	const auto Starts = [](const FFixture& Fix) { return Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")); };
	// No automatic retries, so a flush is what sends again.
	FFlockRetryPolicy NoRetries;
	NoRetries.MaxRetries = 0;
	const auto Rebuild = [&Config, &NoRetries](FFixture& Fix)
	{
		Fix.Provider = MakeShared<FFlockAnalyticsProvider>(Fix.Client, NoRetries, MakeShared<FFlockNullLogger>(),
			Fix.Session, Fix.Events, TEXT("http://x/v1"), Fix.Same(Config), Fix.Deps, TEXT("gv-1"), TEXT("0.7.0"));
		Fix.Provider->Initialize();
	};

	// The start's answer was lost: the end registers nothing until the wait is over, and then goes with a flush.
	{
		FFixture Fix(Config);
		Fix.Deps.SessionEndCache.Reset();
		Rebuild(Fix);
		double Now = 1000.0;
		Fix.Provider->SetClockForTesting([&Now]() { return Now; });
		Fix.OnRegistration(FFlockFakeTransport::Timeout());
		Fix.Provider->StartSession(TEXT("p-fixture"));
		Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-late\"}")));
		Fix.Provider->EndSession(EFlockSessionEndReason::Manual);
		Fix.Provider->Flush();
		TestEqual(TEXT("Lost: not asked for again yet"), Starts(Fix), 1);
		Now += 121.0;
		Fix.Provider->Flush();
		TestEqual(TEXT("Lost: once the wait is over"), Starts(Fix), 2);
		TestEqual(TEXT("Lost: and closed"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-late")), 1);
	}

	// The start is still on its way: its answer names the session the end closes.
	{
		FFixture Fix(Config);
		Fix.Deps.SessionEndCache.Reset();
		Rebuild(Fix);
		Fix.Fake->bDeferred = true;
		Fix.Provider->StartSession(TEXT("p-fixture"));
		Fix.Provider->EndSession(EFlockSessionEndReason::Manual);
		TestEqual(TEXT("On its way: asked for once"), Starts(Fix), 1);
		Fix.Fake->bDeferred = false;
		Fix.Fake->FlushPending();
		TestEqual(TEXT("On its way: still once"), Starts(Fix), 1);
		TestEqual(TEXT("On its way: closed"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/")), 1);
	}

	// The game ends inside the wait. With no queue nothing keeps the end, so it goes now; a queued one waits for the next launch.
	for (const bool bQueued : { false, true })
	{
		for (const bool bEndedBefore : { false, true })
		{
			const FString Case = FString::Printf(TEXT("Game ends, queued %d, ended before %d"), bQueued, bEndedBefore);
			FFixture Fix(Config);
			if (!bQueued)
			{
				Fix.Deps.SessionEndCache.Reset();
			}
			Rebuild(Fix);
			Fix.OnRegistration(FFlockFakeTransport::Timeout());
			Fix.Provider->StartSession(TEXT("p-fixture"));
			Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-late\"}")));
			if (bEndedBefore)
			{
				Fix.Provider->EndSession(EFlockSessionEndReason::Manual);
			}
			Fix.Provider->Shutdown();
			TestEqual(Case + TEXT(": starts"), Starts(Fix), bQueued ? 1 : 2);
			TestEqual(Case + TEXT(": closed"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-late")), bQueued ? 0 : 1);
		}
	}

	// Its close failed after it was registered: a later flush sends the close again, not the start.
	{
		FFixture Fix(Config);
		Fix.Deps.SessionEndCache.Reset();
		Rebuild(Fix);
		double Now = 1000.0;
		Fix.Provider->SetClockForTesting([&Now]() { return Now; });
		Fix.OnRegistration(FFlockFakeTransport::Timeout());
		Fix.Provider->StartSession(TEXT("p-fixture"));
		Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-late\"}")));
		Fix.OnClose(TEXT("srv-late"), FFlockFakeTransport::Offline());
		Fix.Provider->EndSession(EFlockSessionEndReason::Manual);
		Now += 121.0;
		Fix.Provider->Flush();
		const int32 ClosesBefore = Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-late"));
		TestTrue(TEXT("Precondition: the close was tried"), ClosesBefore > 0);
		Fix.OnClose(TEXT("srv-late"), FFlockFakeTransport::Ok(TEXT("{}")));
		Fix.Provider->Flush();
		TestEqual(TEXT("Close failed: closed by the next flush"), Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-late")), ClosesBefore + 1);
		TestEqual(TEXT("Close failed: registered once more only"), Starts(Fix), 2);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsOwnWaitTest, "Flock.Analytics.Provider.ALostSessionStartHoldsUpNoOtherSession",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsOwnWaitTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.HeartbeatIntervalSeconds = 60.f;
	Config.EventBufferFlushIntervalSeconds = 0.f;
	Config.bTrackFps = false;
	const auto Starts = [](const FFixture& Fix) { return Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")); };

	// The next session begins while the first one's start is on its way, and that one's answer is lost.
	{
		FFixture Fix(Config);
		Fix.Provider->Initialize();
		Fix.OnRegistration(FFlockFakeTransport::Timeout());
		Fix.Fake->bDeferred = true;
		Fix.Provider->StartSession(TEXT("p-fixture"));
		Fix.Provider->StartSession(TEXT("p-fixture"));
		TestEqual(TEXT("Precondition: one start on its way"), Starts(Fix), 1);
		Fix.Fake->bDeferred = false;
		Fix.Fake->FlushPending();
		TestEqual(TEXT("The running session's start goes once the other's is answered"), Starts(Fix), 2);
	}

	// The next session registers at once: the first one's end still waits.
	FFixture Fix(Config);
	double Now = 1000.0;
	Fix.Provider->SetClockForTesting([&Now]() { return Now; });
	Fix.Provider->Initialize();
	Fix.OnRegistration(FFlockFakeTransport::Timeout());
	Fix.Provider->StartSession(TEXT("p-fixture"));
	Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-next\"}")));
	Fix.Provider->StartSession(TEXT("p-fixture"));
	TestEqual(TEXT("Registered"), Fix.Provider->GetCurrentSessionId(), TEXT("srv-next"));
	Fix.Provider->Flush();
	TestEqual(TEXT("The first one is not asked for again yet"), Starts(Fix), 2);
	Now += 121.0;
	Fix.Provider->Flush();
	TestEqual(TEXT("Once its own wait is over"), Starts(Fix), 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsNoHeartbeatRegistersTest, "Flock.Analytics.Provider.WithHeartbeatsOffAFailedSessionStartGoesWithAFlush",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsNoHeartbeatRegistersTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.HeartbeatIntervalSeconds = 0.f;
	Config.EventBufferFlushIntervalSeconds = 10.f;
	Config.bTrackFps = false;
	for (const bool bLost : { false, true })
	{
		FFixture Fix(Config);
		double Now = 1000.0;
		Fix.Provider->SetClockForTesting([&Now]() { return Now; });
		Fix.Provider->Initialize();
		Fix.OnRegistration(bLost ? FFlockFakeTransport::Timeout() : FFlockFakeTransport::Offline());
		Fix.Provider->StartSession(TEXT("p-fixture"));
		Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-late\"}")));
		Now += 11.0;
		Fix.Provider->TickForTesting(11.f);
		TestEqual(TEXT("One that never reached the server is registered by the next flush"), Fix.Provider->GetCurrentSessionId().IsEmpty(), bLost);
		Now += 60.0;
		Fix.Provider->TickForTesting(11.f);
		TestEqual(TEXT("A lost one once its wait is over"), Fix.Provider->GetCurrentSessionId(), TEXT("srv-late"));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsStartSaysWhatWaitsTest, "Flock.Analytics.Provider.ASessionStartSaysItsSdkVersionAndWhatEarlierLaunchesLeft",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsStartSaysWhatWaitsTest::RunTest(const FString& Parameters)
{
	const auto StartOf = [](const FFixture& Fix)
	{
		TSharedPtr<FJsonObject> Body = MakeShared<FJsonObject>();
		for (const FFlockHttpRequest& Request : Fix.Fake->Requests)
		{
			if (Request.Method == TEXT("POST") && Request.Url.EndsWith(TEXT("analytics/sessions")))
			{
				FFlockJsonUtils::TryParseObject(Request.JsonBody, Body);
			}
		}
		return Body;
	};
	const auto Count = [](const TSharedPtr<FJsonObject>& Object, const TCHAR* Key)
	{
		int32 Value = -1;
		return Object.IsValid() && FlockTestSpelling::HasMemberSpelled(Object, Key) && Object->TryGetNumberField(Key, Value) ? Value : -1;
	};

	{
		FFixture Fix;
		// Saved by launches before this one, sent by nobody yet.
		FFlockSpooledAnalyticsEvent Event;
		Event.Event.PlayerId = TEXT("p-fixture");
		Event.Event.EventName = TEXT("earlier");
		Event.Event.Timestamp = TEXT("2026-12-02T10:00:00.000Z");
		Fix.EventCache->Enqueue(FFlockAnalyticsJson::SerializeSpooledAnalyticsEvent(Event));
		Fix.EventCache->Enqueue(FFlockAnalyticsJson::SerializeSpooledAnalyticsEvent(Event));
		FFlockSessionSnapshot End;
		End.SessionId = TEXT("local-1");
		End.ServerSessionId = TEXT("srv-9");
		End.PlayerId = TEXT("p-fixture");
		End.StartTimeUtc = TEXT("2026-12-01T09:00:00.000Z");
		End.EndTimeUtc = TEXT("2026-12-01T10:00:00.000Z");
		Fix.EndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(End));
		Fix.OnClose(TEXT("srv-9"), FFlockFakeTransport::Offline());
		Fix.Provider->Initialize();
		// This launch's own are not what earlier launches left.
		Fix.Provider->TrackEvent(TEXT("mine"));
		Fix.Provider->LogEvent(TEXT("mine"));
		Fix.Provider->StartSession(TEXT("p-fixture"));

		const TSharedPtr<FJsonObject> Body = StartOf(Fix);
		TestEqual(TEXT("sdk_version"), JsonString(Body, TEXT("sdk_version")), TEXT("0.7.0"));
		const TSharedPtr<FJsonObject>* Pending = nullptr;
		if (!TestTrue(TEXT("pending is an object"), FlockTestSpelling::HasMemberSpelled(Body, TEXT("pending")) && Body->TryGetObjectField(TEXT("pending"), Pending)))
		{
			return false;
		}
		TestEqual(TEXT("events"), Count(*Pending, TEXT("events")), 2);
		TestEqual(TEXT("log_events"), Count(*Pending, TEXT("log_events")), 0);
		TestEqual(TEXT("session_ends"), Count(*Pending, TEXT("session_ends")), 1);
		TestEqual(TEXT("oldest_at"), JsonString(*Pending, TEXT("oldest_at")), TEXT("2026-12-01T10:00:00.000Z"));
	}

	// A restart: the end of this launch's own session, still on its way, is not what an earlier launch left.
	{
		FFixture Fix;
		Fix.Provider->Initialize();
		Fix.Provider->StartSession(TEXT("p-fixture"));
		Fix.Fake->Requests.Reset();
		Fix.Fake->bDeferred = true;
		Fix.Provider->StartSession(TEXT("p-fixture"));
		TestEqual(TEXT("Precondition: the end waits"), Fix.EndCache->PendingCount(), 1);
		TestEqual(TEXT("Precondition: the start went out"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 1);
		TestFalse(TEXT("Restarted: no pending"), StartOf(Fix)->HasField(TEXT("pending")));
	}

	// Nothing waits: left out, not sent empty.
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->TrackEvent(TEXT("mine"));
	Fix.Provider->StartSession(TEXT("p-fixture"));
	TestEqual(TEXT("sdk_version still"), JsonString(StartOf(Fix), TEXT("sdk_version")), TEXT("0.7.0"));
	TestFalse(TEXT("No pending"), StartOf(Fix)->HasField(TEXT("pending")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTrackEventSessionIdAtDrainTest, "Flock.Analytics.Provider.TrackEvent.SessionIdAtDrain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTrackEventSessionIdAtDrainTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.HeartbeatIntervalSeconds = 1.f;
	Config.EventBufferFlushIntervalSeconds = 0.f;
	Config.bTrackFps = false;
	FFixture Fix(Config);
	Fix.OnRegistration(FFlockFakeTransport::Offline());
	Fix.Provider->Initialize();
	Fix.Provider->StartSession(TEXT("p-fixture"));
	TestTrue(TEXT("precondition: the session is open locally"), Fix.Provider->HasActiveSession());
	TestTrue(TEXT("precondition: the server has not named it"), Fix.Provider->GetCurrentSessionId().IsEmpty());

	Fix.Provider->TrackEvent(TEXT("before_registration"));
	const TArray<FFlockSpooledAnalyticsEvent> Spooled = Fix.SpooledEvents();
	TestTrue(TEXT("no server id to record yet"), FlockTestAt(Spooled, 0).Event.SessionId.IsEmpty());
	TestFalse(TEXT("the local session is remembered"), FlockTestAt(Spooled, 0).LocalSessionId.IsEmpty());

	// The heartbeat registers the session later.
	Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-late\"}")));
	Fix.Provider->TickForTesting(1.f);
	TestEqual(TEXT("precondition: registered"), Fix.Provider->GetCurrentSessionId(), TEXT("srv-late"));

	Fix.Provider->Flush();
	TestEqual(TEXT("sent with the id the server knows the session by"),
		JsonString(FlockTestAt(FlockTestAt(Fix.SentEventBatches(), 0), 0), TEXT("session_id")), TEXT("srv-late"));

	// An event recorded outside any session carries none.
	Fix.Provider->EndSession();
	Fix.Provider->TrackEvent(TEXT("after_session"));
	Fix.Provider->Flush();
	const TArray<TArray<TSharedPtr<FJsonObject>>> Batches = Fix.SentEventBatches();
	TestEqual(TEXT("precondition: sent"), JsonString(FlockTestAt(FlockTestAt(Batches, Batches.Num() - 1), 0), TEXT("event_name")),
		TEXT("after_session"));
	TestEqual(TEXT("no session once it has ended"),
		JsonString(FlockTestAt(FlockTestAt(Batches, Batches.Num() - 1), 0), TEXT("session_id")), TEXT("<absent>"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTrackEventIndependentDeliveryTest, "Flock.Analytics.Provider.TrackEvent.IndependentDelivery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTrackEventIndependentDeliveryTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Session->ClearTokens();
	Fix.Provider->Initialize();
	Fix.Provider->LogEvent(TEXT("a diagnostic"));
	Fix.Provider->TrackEvent(TEXT("held_gameplay"));

	Fix.Fake->bDeferred = true;
	Fix.Provider->Flush();
	TestEqual(TEXT("precondition: the log batch is away"), Fix.Fake->CountTo(TEXT("log_event")), 1);
	TestEqual(TEXT("precondition: no gameplay request yet"), Fix.Fake->CountTo(TEXT("analytics/events")), 0);

	// Signing in mid-flush delivers the held events at once: a log batch in flight must not hold them back.
	FString TokenError;
	Fix.Session->SetTokens(MakeTestJwt(TEXT("p-2")), TEXT("r-2"), TokenError);
	Fix.Provider->HandleAuthenticated(TEXT("p-2"));
	TestEqual(TEXT("sent while the log batch is still away"), Fix.Fake->CountTo(TEXT("analytics/events")), 1);

	// When the log batch lands the flush reaches the events queue, which is already being delivered.
	Fix.Fake->FlushPending();
	Fix.Fake->FlushPending();
	TestEqual(TEXT("sent once, not twice"), Fix.Fake->CountTo(TEXT("analytics/events")), 1);
	TestEqual(TEXT("log spool drained"), Fix.Provider->GetPendingEventCount(), 0);
	TestEqual(TEXT("events spool drained"), Fix.Provider->GetPendingAnalyticsEventCount(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTrackEventAttemptBudgetTest, "Flock.Analytics.Provider.TrackEvent.AttemptBudget",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTrackEventAttemptBudgetTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	Fix.Provider->TrackEvent(TEXT("stuck"));

	// Unanswered sends are free: a flush fires every interval, and hours offline must not cost the event.
	Fix.Fake->On(TEXT("analytics/events"), FFlockFakeTransport::Offline());
	for (int32 Index = 0; Index < FFlockAnalyticsProvider::MaxFailedSends + 5; ++Index)
	{
		Fix.Provider->Flush();
	}
	Fix.Fake->On(TEXT("analytics/events"), FFlockFakeTransport::Timeout());
	Fix.Provider->Flush();
	TestEqual(TEXT("kept through any number of unanswered sends"), Fix.Provider->GetPendingAnalyticsEventCount(), 1);
	TestEqual(TEXT("and counted nothing"), FlockTestAt(Fix.SpooledEvents(), 0).FailedSends, 0);

	// Answered failures are counted, and the budget ends it.
	Fix.Fake->On(TEXT("analytics/events"), FFlockFakeTransport::Status(500, TEXT("{}")));
	for (int32 Index = 1; Index < FFlockAnalyticsProvider::MaxFailedSends; ++Index)
	{
		Fix.Provider->Flush();
	}
	TestEqual(TEXT("kept below the budget"), Fix.Provider->GetPendingAnalyticsEventCount(), 1);
	TestEqual(TEXT("each answered failure counted"), FlockTestAt(Fix.SpooledEvents(), 0).FailedSends,
		FFlockAnalyticsProvider::MaxFailedSends - 1);
	Fix.Provider->Flush();
	TestEqual(TEXT("dropped when the budget is spent"), Fix.Provider->GetPendingAnalyticsEventCount(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsLogSpoolRefusalTest, "Flock.Analytics.Provider.LogSpoolRefusal",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsLogSpoolRefusalTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.CacheFlushBatchSize = 1;
	FFixture Fix(Config);
	Fix.Provider->Initialize();
	Fix.Provider->LogEvent(TEXT("refused"));
	Fix.Provider->LogEvent(TEXT("accepted"));

	// A body the server refuses is refused on every flush, forever, with every later entry queued behind it.
	Fix.Fake->OnSequence(TEXT("log_event"),
		{ FFlockFakeTransport::Coded(422, TEXT("request.validation_failed")), FFlockFakeTransport::Ok(TEXT("{}")) });
	bool bFlushed = false;
	FFlockError Reported;
	Fix.Provider->Flush([&bFlushed, &Reported](TFlockResult<FFlockAnalyticsAck> Result)
	{
		bFlushed = Result.bSuccess;
		Reported = Result.Error;
	});
	TestFalse(TEXT("the refusal is reported: an entry was lost"), bFlushed);
	TestEqual(TEXT("by the server's code"), Reported.Code, TEXT("request.validation_failed"));
	TestEqual(TEXT("the refused entry went"), Fix.Provider->GetPendingEventCount(), 0);
	TestEqual(TEXT("and the next one was delivered"), Fix.Fake->CountTo(TEXT("log_event")), 2);

	// A failure the server did not decide keeps the entry.
	Fix.Provider->LogEvent(TEXT("kept"));
	const auto FailedSendsOnDisk = [&Fix]()
	{
		TArray<FString> Handles;
		TArray<FString> Payloads;
		Fix.Cache->PeekBatch(1, Handles, Payloads);
		return Payloads.Num() > 0 ? FFlockAnalyticsJson::ReadFailedSendCount(Payloads[0]) : -1;
	};

	Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Offline());
	Fix.Provider->Flush();
	TestEqual(TEXT("kept while unreachable"), Fix.Provider->GetPendingEventCount(), 1);
	TestEqual(TEXT("an unanswered send is free"), FailedSendsOnDisk(), 0);

	Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Status(500, TEXT("{}")));
	Fix.Provider->Flush();
	TestEqual(TEXT("kept after a server error"), Fix.Provider->GetPendingEventCount(), 1);
	TestEqual(TEXT("an answered failure is counted"), FailedSendsOnDisk(), 1);

	// A bare 403 is a proxy between the game and the server, not the server refusing the entry.
	Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Status(403, TEXT("<html>Forbidden</html>")));
	Fix.Provider->Flush();
	TestEqual(TEXT("kept after a bare 403"), Fix.Provider->GetPendingEventCount(), 1);

	// The counter is the spool's, never the server's.
	Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Status(500, TEXT("{}")));
	Fix.Provider->Flush();
	TestTrue(TEXT("precondition: the entry sent had already been counted"), FailedSendsOnDisk() >= 3);
	TestFalse(TEXT("the attempt counter never reaches the wire"),
		Fix.Fake->LastRequest().JsonBody.Contains(TEXT("_flock_failed_sends")));

	// The answered budget still ends it.
	for (int32 Guard = 0; Guard < FFlockAnalyticsProvider::MaxFailedSends
		&& FailedSendsOnDisk() >= 0 && FailedSendsOnDisk() < FFlockAnalyticsProvider::MaxFailedSends - 1; ++Guard)
	{
		Fix.Provider->Flush();
	}
	TestEqual(TEXT("kept below the budget"), Fix.Provider->GetPendingEventCount(), 1);
	TestEqual(TEXT("counted up to the limit"), FailedSendsOnDisk(), FFlockAnalyticsProvider::MaxFailedSends - 1);
	Fix.Provider->Flush();
	TestEqual(TEXT("dropped when the budget is spent"), Fix.Provider->GetPendingEventCount(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsCachingOffTest, "Flock.Analytics.Provider.CachingOff",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsCachingOffTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.MaxCachedEvents = 0; // what switching caching off builds: a spool that stores nothing
	FFixture Fix(Config);
	Fix.Provider->Initialize();

	Fix.Provider->LogEvent(TEXT("unspoolable diagnostic"));
	TestEqual(TEXT("a log entry the spool cannot take is sent at once"), Fix.Fake->CountTo(TEXT("log_event")), 1);
	TestEqual(TEXT("and is not pending"), Fix.Provider->GetPendingEventCount(), 0);

	TestTrue(TEXT("a gameplay event is accepted"), Fix.Provider->TrackEvent(TEXT("unspoolable_event")));
	TestEqual(TEXT("and sent at once"), Fix.Fake->CountTo(TEXT("analytics/events")), 1);
	TestEqual(TEXT("with its player"),
		JsonString(FlockTestAt(FlockTestAt(Fix.SentEventBatches(), 0), 0), TEXT("player_id")), TEXT("p-fixture"));

	// Nobody signed in and nowhere to hold it: refused, rather than sent to a certain refusal.
	Fix.Session->ClearTokens();
	TestFalse(TEXT("refused"), Fix.Provider->TrackEvent(TEXT("orphan")));
	TestEqual(TEXT("nothing sent"), Fix.Fake->CountTo(TEXT("analytics/events")), 1);
	return true;
}

// ── Exception capture ──

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsRepeatedExceptionsTest, "Flock.Analytics.Provider.RepeatedExceptions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsRepeatedExceptionsTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.EventBufferFlushIntervalSeconds = 0.f; // hold the spool for inspection
	Config.HeartbeatIntervalSeconds = 0.f;
	Config.bTrackFps = false;
	FFixture Fix(Config);
	Fix.EnableLogSink(Config);
	double Now = 1000.0;
	Fix.Provider->SetClockForTesting([&Now]() { return Now; });

	// Where the engine's Blueprint debugger is loaded it already listens, and the sink writes nothing back.
	const FString ScriptStack = TEXT("Script call stack:\n\tBP_Flock_RepeatProbe_C.ReceiveTick");
	if (!FBlueprintCoreDelegates::OnScriptException.IsBound())
	{
		AddExpectedMessagePlain(TEXT("BP_Flock_RepeatProbe_C.ReceiveTick"), ELogVerbosity::Warning,
			EAutomationExpectedMessageFlags::Contains, 0);
	}

	Fix.Provider->Initialize();
	FFlockLogSink* Sink = Fix.Provider->GetLogSinkForTesting();
	TestNotNull(TEXT("sink is live"), Sink);
	if (Sink == nullptr)
	{
		return false;
	}
	// A session is open, so the next launch's termination report is counting exceptions.
	Fix.Provider->StartSession(TEXT("p-fixture"));

	const auto Matching =[&Fix](const FString& Needle, bool bSummaries)
	{
		TArray<FFlockLogEventRequest> Out;
		for (const FFlockLogEventRequest& Event : Fix.AllSpooled())
		{
			if (Event.Message.Contains(Needle) && Event.Data.ExtraData.Contains(TEXT("repeat_count")) == bSummaries)
			{
				Out.Add(Event);
			}
		}
		return Out;
	};

	// Four occurrences of one fault inside a minute. The node number in the message differs; the fault does not.
	for (int32 Index = 0; Index < 4; ++Index)
	{
		Sink->SimulateScriptExceptionForTesting(EBlueprintExceptionType::AccessViolation,
			FString::Printf(TEXT("Accessed None reading Weapon (node %d)"), 10 + Index), ScriptStack);
		Now += 5.0;
	}
	Fix.Provider->TickForTesting(0.1f);

	const TArray<FFlockLogEventRequest> Reports = Matching(TEXT("Accessed None reading Weapon"), false);
	TestEqual(TEXT("reported once"), Reports.Num(), 1);
	const FFlockLogEventRequest First = FlockTestAt(Reports, 0);
	TestTrue(TEXT("as an exception"), First.Data.Type == EFlockLogEventType::Exception);
	TestEqual(TEXT("from Blueprint"), ExtraValue(First, TEXT("exception_source")), TEXT("blueprint"));
	TestEqual(TEXT("with its kind"), ExtraValue(First, TEXT("blueprint_exception_type")), TEXT("access_violation"));
	TestEqual(TEXT("under the engine's script category"), ExtraValue(First, TEXT("category")), TEXT("LogScript"));
	TestEqual(TEXT("carrying the Blueprint call stack"), First.Data.ErrorTraceback, ScriptStack);
	TestEqual(TEXT("no summary while the window is open"), Matching(TEXT("Accessed None reading Weapon"), true).Num(), 0);
	TestEqual(TEXT("every occurrence still counts toward the termination report"),
		Fix.Deps.TerminationTracker->GetPendingExceptionCount(), 4);

	// A different fault in the same minute is its own report.
	Sink->SimulateScriptExceptionForTesting(EBlueprintExceptionType::InfiniteLoop, TEXT("Runaway loop in BP_Flock_RepeatProbe"), ScriptStack);
	Fix.Provider->TickForTesting(0.1f);
	TestEqual(TEXT("a different fault is reported"), Matching(TEXT("Runaway loop"), false).Num(), 1);

	// The window closes: the repeats are reported with their count.
	Now += 60.0;
	Fix.Provider->TickForTesting(0.1f);
	TArray<FFlockLogEventRequest> Summaries = Matching(TEXT("Accessed None reading Weapon"), true);
	TestEqual(TEXT("one summary"), Summaries.Num(), 1);
	TestEqual(TEXT("counting the three held-back repeats"), ExtraValue(FlockTestAt(Summaries, 0), TEXT("repeat_count")), TEXT("3"));
	TestEqual(TEXT("and the window"), ExtraValue(FlockTestAt(Summaries, 0), TEXT("repeat_window_seconds")),
		FString::SanitizeFloat(Config.ExceptionRepeatWindowSeconds));
	// Counted where the first report was: same source, kind and category.
	TestEqual(TEXT("the repeat report keeps the Blueprint source"), ExtraValue(FlockTestAt(Summaries, 0), TEXT("exception_source")), TEXT("blueprint"));
	TestEqual(TEXT("and the kind"), ExtraValue(FlockTestAt(Summaries, 0), TEXT("blueprint_exception_type")), TEXT("access_violation"));
	TestEqual(TEXT("and the category"), ExtraValue(FlockTestAt(Summaries, 0), TEXT("category")), TEXT("LogScript"));
	TestEqual(TEXT("a fault that never repeated owes no summary"), Matching(TEXT("Runaway loop"), true).Num(), 0);
	// Four occurrences plus the loop: the summary itself is not counted a second time.
	TestEqual(TEXT("a summary is not counted again"), Fix.Deps.TerminationTracker->GetPendingExceptionCount(), 5);

	// After its window the same fault is news again.
	Sink->SimulateScriptExceptionForTesting(EBlueprintExceptionType::AccessViolation, TEXT("Accessed None reading Weapon (node 99)"), ScriptStack);
	Fix.Provider->TickForTesting(0.1f);
	TestEqual(TEXT("reported again in a new window"), Matching(TEXT("Accessed None reading Weapon"), false).Num(), 2);

	// A fault reported by hand is never folded into another.
	Fix.Provider->LogException(TEXT("reported by hand"), TEXT("at Foo()"));
	Fix.Provider->LogException(TEXT("reported by hand"), TEXT("at Foo()"));
	TestEqual(TEXT("both manual reports kept"), Matching(TEXT("reported by hand"), false).Num(), 2);

	// Repeats still inside an open window at shutdown are not lost.
	Sink->SimulateScriptExceptionForTesting(EBlueprintExceptionType::AccessViolation, TEXT("Accessed None reading Weapon (node 100)"), ScriptStack);
	Fix.Provider->Shutdown();
	Summaries = Matching(TEXT("Accessed None reading Weapon"), true);
	TestEqual(TEXT("the open window is summarised at shutdown"), Summaries.Num(), 2);
	TestEqual(TEXT("with its one repeat"), ExtraValue(FlockTestAt(Summaries, 1), TEXT("repeat_count")), TEXT("1"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsExceptionCaptureConfigTest, "Flock.Analytics.Provider.ExceptionCaptureConfig",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsExceptionCaptureConfigTest::RunTest(const FString& Parameters)
{
	{
		const FFlockAnalyticsConfig Defaults;
		TestTrue(TEXT("capture on by default"), Defaults.bCaptureExceptions);
		TestTrue(TEXT("automation controller noise excluded by default"),
			Defaults.ExcludedExceptionCategories.Contains(TEXT("LogAutomationController")));
		TestTrue(TEXT("automation command line noise excluded by default"),
			Defaults.ExcludedExceptionCategories.Contains(TEXT("LogAutomationCommandLine")));
		TestEqual(TEXT("a one-minute window by default"), Defaults.ExceptionRepeatWindowSeconds, 60.f);
	}

	// A project's own exclusions reach the sink, and the SDK's own category stays excluded whatever the list says.
	{
		FFlockAnalyticsConfig Config;
		Config.ExcludedExceptionCategories = { TEXT("LogNoisyPlugin"), FString() };
		FFixture Fix(Config);
		Fix.EnableLogSink(Config);
		Fix.Provider->Initialize();
		const FFlockLogSink* Sink = Fix.Provider->GetLogSinkForTesting();
		TestNotNull(TEXT("sink is live"), Sink);
		if (Sink != nullptr)
		{
			TestTrue(TEXT("configured category excluded"), Sink->IsExcluded(FName(TEXT("LogNoisyPlugin"))));
			TestTrue(TEXT("the SDK's own category always excluded"), Sink->IsExcluded(FName(TEXT("LogFlock"))));
			TestFalse(TEXT("an unlisted category is captured"), Sink->IsExcluded(FName(TEXT("LogGame"))));
			TestFalse(TEXT("a blank entry excludes nothing"), Sink->IsExcluded(NAME_None));
		}
		TestTrue(TEXT("coverage reports capture on"), Fix.Provider->GetExceptionCaptureCoverage().bEnabled);
		Fix.Provider->Shutdown();
		TestFalse(TEXT("and off once shut down"), Fix.Provider->GetExceptionCaptureCoverage().bEnabled);
	}

	// Switched off by the project: nothing taps the log and nothing listens for Blueprint faults.
	{
		FFlockAnalyticsConfig Config;
		Config.bCaptureExceptions = false;
		FFixture Fix(Config);
		Fix.EnableLogSink(Config);
		Fix.Provider->Initialize();
		TestNull(TEXT("no sink when the project switched capture off"), Fix.Provider->GetLogSinkForTesting());
		TestFalse(TEXT("coverage reports capture off"), Fix.Provider->GetExceptionCaptureCoverage().bEnabled);
	}

	// The process switch alone keeps it off too: the automation runner's own errors are not a game's.
	{
		FFixture Fix;
		Fix.Provider->Initialize();
		TestNull(TEXT("no sink without the process switch"), Fix.Provider->GetLogSinkForTesting());
		TestFalse(TEXT("and coverage says so"), Fix.Provider->GetExceptionCaptureCoverage().bEnabled);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsExceptionCaptureCoverageTest, "Flock.Analytics.Provider.ExceptionCaptureCoverage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsExceptionCaptureCoverageTest::RunTest(const FString& Parameters)
{
	const FFlockExceptionCaptureCoverage Full = FFlockAnalyticsProvider::ComputeCoverage(true, true, true, true, TEXT("Development"));
	TestTrue(TEXT("a Development build sees everything"), Full.IsComplete());

	const FFlockExceptionCaptureCoverage Shipping = FFlockAnalyticsProvider::ComputeCoverage(true, false, false, false, TEXT("Shipping"));
	TestFalse(TEXT("Shipping: no error log lines"), Shipping.bLogErrors);
	TestFalse(TEXT("Shipping: no ensures"), Shipping.bEnsures);
	TestTrue(TEXT("Shipping: Blueprint exceptions are still broadcast"), Shipping.bBlueprintExceptions);
	TestFalse(TEXT("Shipping: no infinite-loop detection"), Shipping.bBlueprintInfiniteLoops);
	TestTrue(TEXT("Shipping: crashes"), Shipping.bCrashes);
	TestFalse(TEXT("Shipping is not complete"), Shipping.IsComplete());
	TestEqual(TEXT("names its configuration"), Shipping.BuildConfiguration, TEXT("Shipping"));

	// An ensure arrives as an Error line, so it needs logging as well as ensures.
	TestFalse(TEXT("ensures without logging are invisible"),
		FFlockAnalyticsProvider::ComputeCoverage(true, false, true, true, TEXT("Test")).bEnsures);
	const FFlockExceptionCaptureCoverage NoEnsures = FFlockAnalyticsProvider::ComputeCoverage(true, true, false, true, TEXT("Test"));
	TestFalse(TEXT("logging without ensures has none"), NoEnsures.bEnsures);
	TestTrue(TEXT("and still has error lines"), NoEnsures.bLogErrors);

	const FFlockExceptionCaptureCoverage Off = FFlockAnalyticsProvider::ComputeCoverage(false, true, true, true, TEXT("Development"));
	TestFalse(TEXT("capture off sees nothing"),
		Off.bEnabled || Off.bLogErrors || Off.bEnsures || Off.bBlueprintExceptions || Off.bBlueprintInfiniteLoops || Off.bCrashes);

	const auto Notices = [](const FFixture& Fix)
	{
		TArray<FFlockLogEventRequest> Out;
		for (const FFlockLogEventRequest& Event : Fix.AllSpooled())
		{
			if (Event.Message == TEXT("exception_capture_limited"))
			{
				Out.Add(Event);
			}
		}
		return Out;
	};

	// A build that cannot see everything says so once, on the diagnostics dashboard.
	{
		FFixture Fix;
		Fix.Provider->SetCoverageForTesting(Shipping);
		Fix.Provider->Initialize();
		Fix.Provider->Initialize();
		const TArray<FFlockLogEventRequest> Found = Notices(Fix);
		TestEqual(TEXT("one notice"), Found.Num(), 1);
		const FFlockLogEventRequest Notice = FlockTestAt(Found, 0);
		TestTrue(TEXT("a diagnostic entry, not an exception"), Notice.Data.Type == EFlockLogEventType::Debug);
		TestEqual(TEXT("names the configuration"), ExtraValue(Notice, TEXT("build_configuration")), TEXT("Shipping"));
		TestEqual(TEXT("log errors"), ExtraValue(Notice, TEXT("log_errors")), TEXT("false"));
		TestEqual(TEXT("ensures"), ExtraValue(Notice, TEXT("ensures")), TEXT("false"));
		TestEqual(TEXT("blueprint exceptions"), ExtraValue(Notice, TEXT("blueprint_exceptions")), TEXT("true"));
		TestEqual(TEXT("blueprint infinite loops"), ExtraValue(Notice, TEXT("blueprint_infinite_loops")), TEXT("false"));
		TestEqual(TEXT("crashes"), ExtraValue(Notice, TEXT("crashes")), TEXT("true"));
	}

	// Once per build: the next launch of the same build, over the same disk, says nothing more.
	{
		FFixture First;
		First.Provider->SetCoverageForTesting(Shipping);
		First.Provider->Initialize();
		TestEqual(TEXT("sent on the first launch"), Notices(First).Num(), 1);
		const FString RecordPath = FPaths::Combine(First.Dir, TEXT("coverage_notice.txt"));
		{
			FFixture NextLaunch(FFlockAnalyticsConfig(), First.Dir);
			NextLaunch.Provider->SetCoverageForTesting(Shipping);
			NextLaunch.Provider->Initialize();
			TestEqual(TEXT("not again on the next launch of the same build"), Notices(NextLaunch).Num(), 0);
		}
		// That fixture removed the folder on its way out; a record from a different build stands in for it.
		FFileHelper::SaveStringToFile(TEXT("Development|gv-0|0.6.0"), *RecordPath);
		{
			FFixture NewBuild(FFlockAnalyticsConfig(), First.Dir);
			NewBuild.Provider->SetCoverageForTesting(Shipping);
			NewBuild.Provider->Initialize();
			TestEqual(TEXT("sent again by a different build"), Notices(NewBuild).Num(), 1);
		}
	}

	// Nothing is recorded as sent while nothing is collected, so a consent gate cannot swallow the notice for good.
	{
		FFlockAnalyticsConfig Gated;
		Gated.bRequireExplicitConsent = true;
		FFixture Fix(Gated);
		Fix.Provider->SetCoverageForTesting(Shipping);
		Fix.Provider->Initialize();
		TestEqual(TEXT("no notice without consent"), Notices(Fix).Num(), 0);
		TestFalse(TEXT("and no record that one was sent"), FPaths::FileExists(FPaths::Combine(Fix.Dir, TEXT("coverage_notice.txt"))));
	}
	{
		FFixture Fix;
		Fix.Provider->SetCoverageForTesting(Full);
		Fix.Provider->Initialize();
		TestEqual(TEXT("silent when nothing is out of reach"), Notices(Fix).Num(), 0);
	}
	{
		FFixture Fix;
		Fix.Provider->SetCoverageForTesting(Off);
		Fix.Provider->Initialize();
		TestEqual(TEXT("silent when the project switched capture off"), Notices(Fix).Num(), 0);
	}

	// This build's own answer.
	{
		FFixture Fix;
		Fix.EnableLogSink(FFlockAnalyticsConfig());
		Fix.Provider->Initialize();
		const FFlockExceptionCaptureCoverage Coverage = Fix.Provider->GetExceptionCaptureCoverage();
		TestTrue(TEXT("capturing"), Coverage.bEnabled);
		TestTrue(TEXT("Blueprint exceptions in every configuration"), Coverage.bBlueprintExceptions);
		TestEqual(TEXT("names this build"), Coverage.BuildConfiguration, FString(LexToString(FApp::GetBuildConfiguration())));
		Fix.Provider->Shutdown();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsJsonSpooledEventTest, "Flock.Analytics.Json.SpooledAnalyticsEvent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsJsonSpooledEventTest::RunTest(const FString& Parameters)
{
	FFlockSpooledAnalyticsEvent Entry;
	Entry.Event.PlayerId = TEXT("p-1");
	Entry.Event.EventName = TEXT("level_complete");
	Entry.Event.EventCategory = TEXT("progression");
	Entry.Event.SessionId = TEXT("srv-1");
	Entry.Event.Timestamp = TEXT("2026-09-14T10:00:00.000Z");
	Entry.Event.Properties.Set(TEXT("level"), 3).Set(TEXT("playerLevel"), TEXT("gold"));
	Entry.LocalSessionId = TEXT("local-1");
	Entry.FailedSends = 7;

	FFlockSpooledAnalyticsEvent Back;
	TestTrue(TEXT("round trips"), FFlockAnalyticsJson::DeserializeSpooledAnalyticsEvent(
		FFlockAnalyticsJson::SerializeSpooledAnalyticsEvent(Entry), Back));
	TestEqual(TEXT("player"), Back.Event.PlayerId, Entry.Event.PlayerId);
	TestEqual(TEXT("name"), Back.Event.EventName, Entry.Event.EventName);
	TestEqual(TEXT("category"), Back.Event.EventCategory, Entry.Event.EventCategory);
	TestEqual(TEXT("session"), Back.Event.SessionId, Entry.Event.SessionId);
	TestEqual(TEXT("timestamp"), Back.Event.Timestamp, Entry.Event.Timestamp);
	TestEqual(TEXT("local session"), Back.LocalSessionId, Entry.LocalSessionId);
	TestEqual(TEXT("attempts"), Back.FailedSends, 7);
	TestTrue(TEXT("properties keep their keys"), FlockTestSpelling::HasMemberSpelled(Back.Event.Properties.ToJsonObject(), TEXT("playerLevel")));
	TestTrue(TEXT("and their types"), FlockTestSpelling::HasMemberSpelled(Back.Event.Properties.ToJsonObject(), TEXT("level"))
		&& Back.Event.Properties.ToJsonObject()->HasTypedField<EJson::Number>(TEXT("level")));

	FFlockSpooledAnalyticsEvent Held;
	Held.Event.EventName = TEXT("title_screen");
	TestTrue(TEXT("a held event round trips"), FFlockAnalyticsJson::DeserializeSpooledAnalyticsEvent(
		FFlockAnalyticsJson::SerializeSpooledAnalyticsEvent(Held), Back));
	TestTrue(TEXT("still unattributed"), Back.Event.PlayerId.IsEmpty());

	// Anything that is not an event is refused rather than sent as one.
	TestFalse(TEXT("no name"), FFlockAnalyticsJson::DeserializeSpooledAnalyticsEvent(TEXT("{\"event\":{\"player_id\":\"p-1\"}}"), Back));
	TestFalse(TEXT("no event"), FFlockAnalyticsJson::DeserializeSpooledAnalyticsEvent(TEXT("{}"), Back));
	TestFalse(TEXT("not JSON"), FFlockAnalyticsJson::DeserializeSpooledAnalyticsEvent(TEXT("not json"), Back));

	// The attempt counter rides a log entry without disturbing it.
	FFlockLogEventRequest Log;
	Log.Message = TEXT("spooled diagnostic");
	const FString Spooled = FFlockAnalyticsJson::SerializeEvent(Log);
	TestEqual(TEXT("an uncounted entry reads 0"), FFlockAnalyticsJson::ReadFailedSendCount(Spooled), 0);
	const FString Counted = FFlockAnalyticsJson::WithFailedSendCount(Spooled, 3);
	TestEqual(TEXT("the count reads back"), FFlockAnalyticsJson::ReadFailedSendCount(Counted), 3);
	FFlockLogEventRequest LogBack;
	TestTrue(TEXT("a counted entry is still a log entry"), FFlockAnalyticsJson::DeserializeEvent(Counted, LogBack));
	TestEqual(TEXT("unchanged"), LogBack.Message, Log.Message);
	TestFalse(TEXT("reserialised without the counter"), FFlockAnalyticsJson::SerializeEvent(LogBack).Contains(TEXT("_flock_failed_sends")));
	TestEqual(TEXT("an unreadable entry is left alone"), FFlockAnalyticsJson::WithFailedSendCount(TEXT("not json"), 3), FString(TEXT("not json")));
	TestEqual(TEXT("and reads 0"), FFlockAnalyticsJson::ReadFailedSendCount(TEXT("not json")), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsFlushWaitAfterFailuresTest, "Flock.Analytics.Provider.FlushWaitAfterFailures",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsFlushWaitAfterFailuresTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.EventBufferFlushIntervalSeconds = 10.f;
	Config.HeartbeatIntervalSeconds = 0.f;
	Config.bTrackFps = false;
	FFixture Fix(Config);
	Fix.Provider->Initialize();
	Fix.Provider->LogEvent(TEXT("kept through an outage"));
	Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Status(500, TEXT("{}")));

	// Each failure the server answered doubles the wait before the next interval flush, so an outage does not use up
	// every entry's failed-send limit in minutes.
	Fix.Provider->TickForTesting(10.f);
	TestEqual(TEXT("first interval flush"), Fix.Fake->CountTo(TEXT("log_event")), 1);
	TestEqual(TEXT("then waits twice as long"), Fix.Provider->GetFlushWaitSecondsForTesting(), 20.f);
	Fix.Provider->TickForTesting(10.f);
	TestEqual(TEXT("not at the plain interval"), Fix.Fake->CountTo(TEXT("log_event")), 1);
	Fix.Provider->TickForTesting(10.f);
	TestEqual(TEXT("at the longer one"), Fix.Fake->CountTo(TEXT("log_event")), 2);
	TestEqual(TEXT("and doubles again"), Fix.Provider->GetFlushWaitSecondsForTesting(), 40.f);

	// The wait has a limit, so a long outage still retries.
	for (int32 Index = 0; Index < 12; ++Index)
	{
		Fix.Provider->TickForTesting(FFlockAnalyticsProvider::MaxFlushWaitSeconds);
	}
	TestEqual(TEXT("never waits longer than the limit"), Fix.Provider->GetFlushWaitSecondsForTesting(),
		FFlockAnalyticsProvider::MaxFlushWaitSeconds);
	TestEqual(TEXT("fourteen sends in hours, not minutes"), Fix.Fake->CountTo(TEXT("log_event")), 14);
	TestEqual(TEXT("and the entry is still kept"), Fix.Provider->GetPendingEventCount(), 1);

	// A flush that delivers resets it.
	Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Ok(TEXT("{}")));
	Fix.Provider->TickForTesting(FFlockAnalyticsProvider::MaxFlushWaitSeconds);
	TestEqual(TEXT("delivered"), Fix.Provider->GetPendingEventCount(), 0);
	TestEqual(TEXT("and the wait is back to the interval"), Fix.Provider->GetFlushWaitSecondsForTesting(), 0.f);

	// A send that never reached the server counts nothing, so it stretches nothing.
	Fix.Provider->LogEvent(TEXT("kept while offline"));
	Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Offline());
	const int32 Before = Fix.Fake->CountTo(TEXT("log_event"));
	Fix.Provider->TickForTesting(10.f);
	Fix.Provider->TickForTesting(10.f);
	TestEqual(TEXT("offline keeps the plain interval"), Fix.Fake->CountTo(TEXT("log_event")) - Before, 2);
	TestEqual(TEXT("with no longer wait"), Fix.Provider->GetFlushWaitSecondsForTesting(), 0.f);
	return true;
}

/**
 * One entry can make the server refuse a whole batch for what is in it. Sending the batch apart loses only that entry;
 * a refusal about who is asking cannot come from one entry, so it drops the batch without the extra requests.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsRefusedBatchSentApartTest, "Flock.Analytics.Provider.RefusedBatchSentApart",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsRefusedBatchSentApartTest::RunTest(const FString& Parameters)
{
	const FFlockHttpResponse RefusedContent = FFlockFakeTransport::Coded(422, TEXT("request.validation_failed"));
	const FFlockHttpResponse Accepted = FFlockFakeTransport::Ok(TEXT("{\"ok\":true}"));

	{
		FFlockAnalyticsConfig Config;
		Config.CacheFlushBatchSize = 3;
		FFixture Fix(Config);
		Fix.Provider->Initialize();
		Fix.Provider->LogEvent(TEXT("first good entry"));
		Fix.Provider->LogEvent(TEXT("the refused entry"));
		Fix.Provider->LogEvent(TEXT("second good entry"));
		Fix.Fake->OnSequence(TEXT("log_event"), { RefusedContent, Accepted, RefusedContent, Accepted });

		bool bFlushed = true;
		FFlockError Reported;
		Fix.Provider->Flush([&bFlushed, &Reported](TFlockResult<FFlockAnalyticsAck> Result)
		{
			bFlushed = Result.bSuccess;
			Reported = Result.Error;
		});
		TestEqual(TEXT("the batch, then each entry on its own"), Fix.Fake->CountTo(TEXT("log_event")), 4);
		TestEqual(TEXT("nothing left"), Fix.Provider->GetPendingEventCount(), 0);
		TestFalse(TEXT("the one refusal is reported"), bFlushed);
		TestEqual(TEXT("by its code"), Reported.Code, TEXT("request.validation_failed"));

		TArray<FString> LogBodies;
		for (const FFlockHttpRequest& Request : Fix.Fake->Requests)
		{
			if (Request.Url.Contains(TEXT("log_event")))
			{
				LogBodies.Add(Request.JsonBody);
			}
		}
		TestTrue(TEXT("the first good entry went on its own"), FlockTestAt(LogBodies, 1).Contains(TEXT("first good entry")));
		TestTrue(TEXT("the refused one alone"), FlockTestAt(LogBodies, 2).Contains(TEXT("the refused entry")));
		TestTrue(TEXT("and the second good entry after it"), FlockTestAt(LogBodies, 3).Contains(TEXT("second good entry")));
	}

	// A refusal about who is asking is not taken apart: it would only be repeated entry by entry.
	{
		FFlockAnalyticsConfig Config;
		Config.CacheFlushBatchSize = 3;
		FFixture Fix(Config);
		Fix.Provider->Initialize();
		Fix.Provider->LogEvent(TEXT("a"));
		Fix.Provider->LogEvent(TEXT("b"));
		Fix.Provider->LogEvent(TEXT("c"));
		Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Coded(403, TEXT("request.forbidden")));
		Fix.Provider->Flush();
		TestEqual(TEXT("one request, not one per entry"), Fix.Fake->CountTo(TEXT("log_event")), 1);
		TestEqual(TEXT("dropped together"), Fix.Provider->GetPendingEventCount(), 0);
	}

	// Gameplay events: the same, inside one player's batch.
	{
		FFlockAnalyticsConfig Config;
		Config.CacheFlushBatchSize = 3;
		FFixture Fix(Config);
		Fix.Provider->Initialize();
		Fix.Provider->TrackEvent(TEXT("first_good_event"));
		Fix.Provider->TrackEvent(TEXT("the_refused_event"));
		Fix.Provider->TrackEvent(TEXT("second_good_event"));
		Fix.Fake->OnSequence(TEXT("analytics/events"), { RefusedContent, Accepted, RefusedContent, Accepted });
		Fix.Provider->Flush();

		const TArray<TArray<TSharedPtr<FJsonObject>>> Batches = Fix.SentEventBatches();
		TestEqual(TEXT("the batch, then each event on its own"), Batches.Num(), 4);
		TestEqual(TEXT("nothing left"), Fix.Provider->GetPendingAnalyticsEventCount(), 0);
		TestEqual(TEXT("the first good event alone"), JsonString(FlockTestAt(FlockTestAt(Batches, 1), 0), TEXT("event_name")),
			TEXT("first_good_event"));
		TestEqual(TEXT("the refused one alone"), JsonString(FlockTestAt(FlockTestAt(Batches, 2), 0), TEXT("event_name")),
			TEXT("the_refused_event"));
		TestEqual(TEXT("the second good event alone"), JsonString(FlockTestAt(FlockTestAt(Batches, 3), 0), TEXT("event_name")),
			TEXT("second_good_event"));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsFatalCaptureDetailsTest, "Flock.Analytics.Provider.FatalCaptureDetails",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsFatalCaptureDetailsTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.EventBufferFlushIntervalSeconds = 0.f;
	FFixture Fix(Config);
	Fix.EnableLogSink(Config);
	Fix.Provider->Initialize();
	FFlockLogSink* Sink = Fix.Provider->GetLogSinkForTesting();
	TestNotNull(TEXT("sink is live"), Sink);
	if (Sink == nullptr)
	{
		return false;
	}

	// A crash has no tick after it, so it takes the path that writes straight to disk — and still says where it came from.
	Sink->SimulateSystemErrorForTesting();
	bool bFound = false;
	for (const FFlockLogEventRequest& Event : Fix.AllSpooled())
	{
		if (Event.Message != TEXT("Unhandled system error"))
		{
			continue;
		}
		bFound = true;
		TestEqual(TEXT("category"), ExtraValue(Event, TEXT("category")), TEXT("SystemError"));
		TestEqual(TEXT("source"), ExtraValue(Event, TEXT("exception_source")), TEXT("crash"));
	}
	TestTrue(TEXT("the crash was spooled"), bFound);
	Fix.Provider->Shutdown();
	return true;
}

/**
 * OnSessionRegistered hands listeners the id a session's records are filed under, once per session, from that
 * session's own registration. A heartbeat on a session that already has its id raises nothing more.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionRegisteredOncePerSessionTest,
	"Flock.Analytics.Provider.SessionRegistered.OncePerSession",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionRegisteredOncePerSessionTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	UFlockEventTestListener* Listener = NewObject<UFlockEventTestListener>();
	Fix.Events->OnSessionRegistered.AddDynamic(Listener, &UFlockEventTestListener::HandleSessionRegistered);

	Fix.Provider->StartSession(TEXT("p-1"));
	const FString FirstLocalId = Fix.Provider->GetCurrentSnapshot().SessionId;
	TestEqual(TEXT("Raised once the server answered"), Listener->SessionRegisteredCount, 1);
	TestEqual(TEXT("With the local id OnSessionStarted carried"), Listener->LastRegisteredSessionId, FirstLocalId);
	TestEqual(TEXT("And the server's id"), Listener->LastRegisteredServerSessionId, FString(TEXT("srv-1")));

	Fix.Provider->TickForTesting(120.f);
	TestEqual(TEXT("A heartbeat on a registered session raises nothing more"), Listener->SessionRegisteredCount, 1);

	Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-2\"}")));
	Fix.Provider->StartSession(TEXT("p-1"));
	TestEqual(TEXT("The next session raises for itself"), Listener->SessionRegisteredCount, 2);
	TestEqual(TEXT("With its own server id"), Listener->LastRegisteredServerSessionId, FString(TEXT("srv-2")));
	TestNotEqual(TEXT("And its own local id"), Listener->LastRegisteredSessionId, FirstLocalId);
	return true;
}

/** Nothing is raised until the server has handed over an id; the heartbeat retry that gets one raises it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionRegisteredOnlyWithAServerIdTest,
	"Flock.Analytics.Provider.SessionRegistered.OnlyWithAServerId",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionRegisteredOnlyWithAServerIdTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.HeartbeatIntervalSeconds = 60.f;
	Config.EventBufferFlushIntervalSeconds = 0.f; // isolate the heartbeat
	Config.bTrackFps = false;
	FFixture Fix(Config);
	Fix.Provider->Initialize();
	double Now = 1000.0;
	Fix.Provider->SetClockForTesting([&Now]() { return Now; });
	UFlockEventTestListener* Listener = NewObject<UFlockEventTestListener>();
	Fix.Events->OnSessionRegistered.AddDynamic(Listener, &UFlockEventTestListener::HandleSessionRegistered);

	Fix.OnRegistration(FFlockFakeTransport::Offline());
	Fix.Provider->StartSession(TEXT("p-1"));
	TestEqual(TEXT("A registration that never reached the server raises nothing"), Listener->SessionRegisteredCount, 0);

	Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{}")));
	Fix.Provider->TickForTesting(61.f);
	TestEqual(TEXT("The heartbeat retried"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 2);
	TestEqual(TEXT("A 2xx with no id raises nothing"), Listener->SessionRegisteredCount, 0);

	Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-healed\"}")));
	Fix.Provider->TickForTesting(61.f);
	TestEqual(TEXT("It may have made the session, so the next heartbeat leaves it"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 2);
	Now += 121.0;
	Fix.Provider->TickForTesting(61.f);
	TestEqual(TEXT("The retry that got an id raises it"), Listener->SessionRegisteredCount, 1);
	TestEqual(TEXT("With that id"), Listener->LastRegisteredServerSessionId, FString(TEXT("srv-healed")));
	return true;
}

/**
 * A session that ends before its registration reply lands is closed from the spool, and its id reaches the spooled
 * record, not the listeners: the session they would be told about is already over.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionRegisteredNotForAnEndedSessionTest,
	"Flock.Analytics.Provider.SessionRegistered.NotForASessionThatEndedFirst",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionRegisteredNotForAnEndedSessionTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	UFlockEventTestListener* Listener = NewObject<UFlockEventTestListener>();
	Fix.Events->OnSessionRegistered.AddDynamic(Listener, &UFlockEventTestListener::HandleSessionRegistered);

	Fix.Fake->bDeferred = true;
	Fix.Provider->StartSession(TEXT("p-1"));
	Fix.Provider->EndSession(EFlockSessionEndReason::Logout);
	// The registration reply for the ended session, then whatever the spool drain sends after it.
	for (int32 Round = 0; Round < 4; ++Round)
	{
		Fix.Fake->FlushPending();
	}

	TestTrue(TEXT("The session did register"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")) >= 1);
	TestEqual(TEXT("A reply for a session that already ended raises nothing"), Listener->SessionRegisteredCount, 0);
	return true;
}

/** An end spooled by an earlier run registers itself on the next flush, and that is not this run's session. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionRegisteredNotForASpooledEndTest,
	"Flock.Analytics.Provider.SessionRegistered.NotForASpooledEnd",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionRegisteredNotForASpooledEndTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	UFlockEventTestListener* Listener = NewObject<UFlockEventTestListener>();
	Fix.Events->OnSessionRegistered.AddDynamic(Listener, &UFlockEventTestListener::HandleSessionRegistered);

	FFlockSessionSnapshot Unregistered;
	Unregistered.SessionId = TEXT("local-earlier-run");
	Unregistered.PlayerId = TEXT("p-1");
	Unregistered.StartTimeUtc = TEXT("2026-07-22T08:00:00Z");
	Fix.EndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(Unregistered));
	Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-earlier-run\"}")));
	Fix.OnClose(TEXT("srv-earlier-run"), FFlockFakeTransport::Ok(TEXT("{}")));

	Fix.Provider->Flush();

	TestEqual(TEXT("The spooled end registered itself"), Fix.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 1);
	TestEqual(TEXT("An earlier run's session raises nothing"), Listener->SessionRegisteredCount, 0);
	return true;
}

namespace FlockAnalyticsProviderTestHelpers
{
	/** The platform the latest session registration sent, or "<absent>". */
	inline FString RegisteredPlatform(const FFixture& Fix)
	{
		for (int32 Index = Fix.Fake->Requests.Num() - 1; Index >= 0; --Index)
		{
			const FFlockHttpRequest& Request = Fix.Fake->Requests[Index];
			if (Request.Method == TEXT("POST") && Request.Url.EndsWith(TEXT("analytics/sessions")))
			{
				TSharedPtr<FJsonObject> Body;
				const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Request.JsonBody);
				return FJsonSerializer::Deserialize(Reader, Body) ? JsonString(Body, TEXT("platform")) : FString(TEXT("<unreadable>"));
			}
		}
		return TEXT("<absent>");
	}
}

/** Session Platform replaces the engine's platform name on a session start, and a stray space is refused with a warning. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSessionPlatformIsSentTest, "Flock.Analytics.Provider.SessionPlatformIsSent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSessionPlatformIsSentTest::RunTest(const FString& Parameters)
{
	const FString EnginePlatformName = FPlatformProperties::IniPlatformName();
	{
		FFixture Fix;
		Fix.Provider->Initialize();
		Fix.Provider->StartSession(TEXT("p-1"));
		TestEqual(TEXT("Unset sends the engine's platform name"), RegisteredPlatform(Fix), EnginePlatformName);
	}

	struct FCase
	{
		const TCHAR* Setting;
		FString Expected;
		bool bWarns;
	};
	const FCase Cases[] = {
		{ TEXT("steam"), TEXT("steam"), false },
		{ TEXT("steam "), EnginePlatformName, true },
	};
	for (const FCase& Case : Cases)
	{
		FFlockAnalyticsConfig Config;
		Config.SessionPlatform = Case.Setting;
		FFixture Fix(Config);
		const TSharedRef<FFlockRecordingLogger> Logger = MakeShared<FFlockRecordingLogger>();
		Fix.Provider = MakeShared<FFlockAnalyticsProvider>(Fix.Client, NoRetryPolicy(), Logger, Fix.Session, Fix.Events,
			TEXT("http://x/v1"), Fix.Same(Config), Fix.Deps, TEXT("gv-1"), TEXT("0.7.0"));
		Fix.Provider->Initialize();
		Fix.Provider->StartSession(TEXT("p-1"));

		TestEqual(FString::Printf(TEXT("'%s' sends the expected platform"), Case.Setting), RegisteredPlatform(Fix), Case.Expected);
		TestEqual(FString::Printf(TEXT("'%s' warns only when it is not used"), Case.Setting),
			FFlockRecordingLogger::AnyContains(Logger->Warnings, FString::Printf(TEXT("'%s'"), Case.Setting)), Case.bWarns);
	}
	return true;
}

// ── A diagnostic from another thread is queued on the game thread, which owns the queue ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsDiagnosticsFromAnotherThreadTest, "Flock.Analytics.Provider.DiagnosticsFromAnotherThreadAreQueuedOnTheGameThread",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsDiagnosticsFromAnotherThreadTest::RunTest(const FString& Parameters)
{
	FFixture Fix;
	Fix.Provider->Initialize();
	const int32 Before = Fix.Cache->PendingCount();

	Async(EAsyncExecution::Thread, [&Fix]()
	{
		Fix.Provider->LogEvent(TEXT("from a worker"));
		Fix.Provider->LogError(TEXT("worker logic fault"));
		Fix.Provider->LogException(TEXT("worker fault"));
	}).Wait();
	TestEqual(TEXT("Nothing touched the queue off the game thread"), Fix.Cache->PendingCount(), Before);

	FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
	TestEqual(TEXT("All three are queued once the game thread runs"), Fix.Cache->PendingCount(), Before + 3);

	TArray<FString> Handles;
	TArray<FString> Payloads;
	Fix.Cache->PeekBatch(50, Handles, Payloads);
	bool bExceptionHasItsStack = false;
	for (const FString& Payload : Payloads)
	{
		FFlockLogEventRequest Event;
		if (FFlockAnalyticsJson::DeserializeEvent(Payload, Event) && Event.Message.Equals(TEXT("worker fault"), ESearchCase::CaseSensitive))
		{
			bExceptionHasItsStack = !Event.Data.ErrorTraceback.IsEmpty();
		}
	}
	TestTrue(TEXT("The exception keeps the stack walked on the worker"), bExceptionHasItsStack);
	return true;
}

namespace
{
	/** A server on this machine that gives every request the same answer, on a thread of its own. */
	struct FOneAnswerServer
	{
		FSocket* Listener = nullptr;
		int32 Port = 0;
		TAtomic<bool> bStop{ false };
		TAtomic<int32> Answered{ 0 };
		TFuture<void> Thread;

		explicit FOneAnswerServer(const FString& Body)
		{
			ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
			Listener = Sockets->CreateSocket(NAME_Stream, TEXT("Flock one answer server"), false);
			const TSharedRef<FInternetAddr> Address = Sockets->CreateInternetAddr();
			bool bValidIp = false;
			Address->SetIp(TEXT("127.0.0.1"), bValidIp);
			Address->SetPort(0);
			if (Listener == nullptr || !Listener->Bind(*Address) || !Listener->Listen(8))
			{
				return;
			}
			Port = Listener->GetPortNo();
			Thread = Async(EAsyncExecution::Thread, [this, Body]()
			{
				while (!bStop)
				{
					bool bWaiting = false;
					if (!Listener->WaitForPendingConnection(bWaiting, FTimespan::FromMilliseconds(50)) || !bWaiting)
					{
						continue;
					}
					if (FSocket* Caller = Listener->Accept(TEXT("Flock one answer caller")))
					{
						Answer(*Caller, Body);
						Caller->Close();
						ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(Caller);
					}
				}
			});
		}

		~FOneAnswerServer()
		{
			bStop = true;
			if (Thread.IsValid())
			{
				Thread.Wait();
			}
			if (Listener != nullptr)
			{
				Listener->Close();
				ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(Listener);
			}
		}

		void Answer(FSocket& Caller, const FString& Body)
		{
			// The whole request first: headers, then as many bytes as they say.
			FString Request;
			int32 Expected = MAX_int32;
			const double GiveUpAt = FPlatformTime::Seconds() + 5.0;
			while (Request.Len() < Expected && FPlatformTime::Seconds() < GiveUpAt)
			{
				uint8 Bytes[4096];
				int32 Read = 0;
				if (Caller.Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(50)) && Caller.Recv(Bytes, sizeof(Bytes), Read))
				{
					for (int32 Index = 0; Index < Read; ++Index)
					{
						Request.AppendChar(static_cast<TCHAR>(Bytes[Index]));
					}
				}
				const int32 End = Request.Find(TEXT("\r\n\r\n"));
				const int32 Length = Request.Find(TEXT("Content-Length:"));
				if (End != INDEX_NONE)
				{
					Expected = End + 4 + (Length != INDEX_NONE ? FCString::Atoi(*Request.Mid(Length + 15, 12)) : 0);
				}
			}
			const FTCHARToUTF8 Reply(*FString::Printf(TEXT("HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s"), Body.Len(), *Body));
			int32 Sent = 0;
			Caller.Send(reinterpret_cast<const uint8*>(Reply.Get()), Reply.Length(), Sent);
			++Answered;
		}
	};
}

// ── What the server took leaves the disk without another frame: a phone game in the background runs none, and the next launch sends what is left ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsSentInTheBackgroundTest, "Flock.Analytics.Provider.WhatTheServerTookLeavesTheDiskWithoutAFrame",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsSentInTheBackgroundTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		const TCHAR* What;
		const TCHAR* Queue;
		const TCHAR* Answer;
		bool bTaken;
	};
	const FCase Cases[] = {
		{ TEXT("a log entry"), FFlockAnalyticsLaunches::LogEventsQueueName, TEXT("{}"), true },
		{ TEXT("a gameplay event"), FFlockAnalyticsLaunches::AnalyticsEventsQueueName, TEXT("{}"), true },
		{ TEXT("a page that is not the server's"), FFlockAnalyticsLaunches::LogEventsQueueName, TEXT("<html>Sign in to the Wi-Fi</html>"), false },
	};
	for (const FCase& Case : Cases)
	{
		FOneAnswerServer Server(Case.Answer);
		if (!TestTrue(TEXT("Precondition: a server"), Server.Port > 0))
		{
			return false;
		}
		FFlockAnalyticsConfig Config;
		Config.EventBufferFlushIntervalSeconds = 0.f;
		Config.CacheFlushBatchSize = 1;
		FFixture Fix(Config);
		const FString Folder = Fix.Deps.Launches->GetFolder();
		Fix.Deps.LogEventCache = MakeShared<FFlockFileEventCache>(FFlockAnalyticsLaunches::LogEventsQueueName, 100, Folder);
		Fix.Deps.AnalyticsEventCache = MakeShared<FFlockFileEventCache>(FFlockAnalyticsLaunches::AnalyticsEventsQueueName, 100, Folder);
		const TSharedRef<FFlockHttpClient> Client = MakeShared<FFlockHttpClient>(MakeShared<FFlockHttpModuleAdapter>(5.f), MakeShared<FFlockNullLogger>());
		Fix.Provider = MakeShared<FFlockAnalyticsProvider>(Client, NoRetryPolicy(), MakeShared<FFlockNullLogger>(), Fix.Session, Fix.Events,
			FString::Printf(TEXT("http://127.0.0.1:%d/v1"), Server.Port), Fix.Same(Config), Fix.Deps, TEXT("gv-1"), TEXT("0.7.0"));
		Fix.Provider->Initialize();
		// A coverage notice may wait in the log queue: only the entry under test is wanted.
		Fix.Deps.LogEventCache->Clear();
		if (FCString::Strcmp(Case.Queue, FFlockAnalyticsLaunches::LogEventsQueueName) == 0)
		{
			Fix.Provider->LogEvent(TEXT("before the player left"));
			Fix.Provider->LogEvent(TEXT("not in the batch that is sent"));
		}
		else
		{
			Fix.Provider->TrackEvent(TEXT("level_finished"));
			Fix.Provider->TrackEvent(TEXT("not_in_the_batch_that_is_sent"));
		}
		auto Files = [&Folder, &Case]()
		{
			TArray<FString> Found;
			IFileManager::Get().FindFiles(Found, *FPaths::Combine(Folder, Case.Queue, TEXT("*.json")), true, false);
			return Found.Num();
		};
		TestEqual(FString::Printf(TEXT("%s waits on disk, with another"), Case.What), Files(), 2);

		Fix.Provider->Flush();
		// No tick from here on: the game thread stands still, as it does in a phone's background.
		const double Started = FPlatformTime::Seconds();
		while (FPlatformTime::Seconds() - Started < 10.0 && (Server.Answered == 0 || (Case.bTaken && Files() > 1)))
		{
			FPlatformProcess::Sleep(0.02f);
		}
		// Long enough for a file that must stay to be deleted, were it.
		FPlatformProcess::Sleep(0.5f);
		TestEqual(FString::Printf(TEXT("%s reached the server once"), Case.What), static_cast<int32>(Server.Answered), 1);
		TestEqual(FString::Printf(TEXT("%s: files a next launch would send"), Case.What), Files(), Case.bTaken ? 1 : 2);

		// The next frame hears the answer as ever.
		const TSharedPtr<IFlockEventCache> Queue = Fix.Deps.LogEventCache->PendingCount() > 0 ? Fix.Deps.LogEventCache : Fix.Deps.AnalyticsEventCache;
		TestEqual(TEXT("still counted, as no frame has run"), Queue->PendingCount(), 2);
		const double Resumed = FPlatformTime::Seconds();
		while (FPlatformTime::Seconds() - Resumed < 5.0 && Case.bTaken && Queue->PendingCount() > 0)
		{
			FTSTicker::GetCoreTicker().Tick(0.02f);
			FPlatformProcess::Sleep(0.02f);
		}
		FTSTicker::GetCoreTicker().Tick(0.02f);
		TestEqual(FString::Printf(TEXT("%s: waiting after the frames that follow"), Case.What), Queue->PendingCount(), Case.bTaken ? 0 : 2);
	}
	return true;
}

// ── The wait at the game's end hears an answer that came on the engine's own thread, though no frame follows it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpAnswerHeardAtTheEndTest, "Flock.Http.Client.TheWaitAtTheEndHearsAnAnswerFromAnotherThread",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpAnswerHeardAtTheEndTest::RunTest(const FString& Parameters)
{
	FOneAnswerServer Server(TEXT("{}"));
	if (!TestTrue(TEXT("Precondition: a server"), Server.Port > 0))
	{
		return false;
	}
	struct FHeardHere
	{
		TArray<FString> Answers;
		TAtomic<bool> bElsewhere{ false };
	};
	FFlockHttpModuleAdapter Adapter(5.f);
	// Every turn's answers are kept for as long as a late one could come.
	const auto Send = [&Adapter, &Server](const TSharedRef<FHeardHere>& Heard, float SecondsToHear, TFunction<void()> ThenDo, bool bElsewhere = true)
	{
		FFlockHttpRequest Request;
		Request.Method = TEXT("POST");
		Request.Url = FString::Printf(TEXT("http://127.0.0.1:%d/v1/any"), Server.Port);
		Request.bHasBody = true;
		Request.JsonBody = TEXT("{}");
		if (bElsewhere)
		{
			Request.WhenAnswered = [Heard, SecondsToHear](const FFlockHttpResponse&)
			{
				Heard->bElsewhere = !IsInGameThread();
				FPlatformProcess::Sleep(SecondsToHear);
			};
		}
		return Adapter.SendAsync(Request, [Heard, ThenDo](FFlockHttpResponse Response)
		{
			Heard->Answers.Add(!IsInGameThread() ? TEXT("another thread") : Response.Result == EFlockHttpResult::Success ? TEXT("success")
				: Response.Result == EFlockHttpResult::Cancelled ? TEXT("cancelled") : TEXT("failure"));
			if (ThenDo)
			{
				ThenDo();
			}
		});
	};
	const auto RunFrames = [](const TSharedRef<FHeardHere>& Heard)
	{
		const double Started = FPlatformTime::Seconds();
		while (Heard->Answers.Num() == 0 && FPlatformTime::Seconds() - Started < 8.0)
		{
			FTSTicker::GetCoreTicker().Tick(0.02f);
			FPlatformProcess::Sleep(0.02f);
		}
	};
	{
		// Longer than the engine's own wait looks away for: it may see the request done while its answer is still being heard.
		const TSharedRef<FHeardHere> Heard = MakeShared<FHeardHere>();
		Send(Heard, 0.7f, nullptr);
		FlockFinishRequestsBeforeShutdown();
		TestTrue(TEXT("answered on the engine's thread"), Heard->bElsewhere);
		TestEqual(TEXT("and completed once, on the game thread, before the wait ends"), FString::Join(Heard->Answers, TEXT(",")), FString(TEXT("success")));
	}
	for (const bool bElsewhere : { true, false })
	{
		// What the answer sends next is waited for too: the next batch of events, or an ordinary request such as a new token's.
		const TSharedRef<FHeardHere> First = MakeShared<FHeardHere>();
		const TSharedRef<FHeardHere> Next = MakeShared<FHeardHere>();
		Send(First, 0.f, [&Send, Next, bElsewhere]() { Send(Next, 0.f, nullptr, bElsewhere); });
		FlockFinishRequestsBeforeShutdown();
		TestEqual(TEXT("a request sent by an answer is heard before the wait ends"), FString::Join(Next->Answers, TEXT(",")), FString(TEXT("success")));
	}
	// The wait covers every request the engine has open, so the editor's own can make one long. A wait for itself is long every time.
	constexpr int32 Tries = 3;
	for (const bool bElsewhere : { true, false })
	{
		// A game may shut Flock down from what it does with an answer, which waits for the requests on their way.
		double Waited = 1.0;
		for (int32 Try = 0; Try < Tries && Waited >= 1.0; ++Try)
		{
			const TSharedRef<FHeardHere> Heard = MakeShared<FHeardHere>();
			Send(Heard, 0.f, [&Waited]()
			{
				const double Started = FPlatformTime::Seconds();
				FlockFinishRequestsBeforeShutdown();
				Waited = FPlatformTime::Seconds() - Started;
			}, bElsewhere);
			RunFrames(Heard);
			TestEqual(TEXT("an answer that waits for the others is heard once"), FString::Join(Heard->Answers, TEXT(",")), FString(TEXT("success")));
		}
		TestTrue(FString::Printf(TEXT("and does not wait for itself (%.2f s, heard on %s thread)"), Waited, bElsewhere ? TEXT("the engine's") : TEXT("the game")), Waited < 1.0);
	}
	{
		const TSharedRef<FHeardHere> Heard = MakeShared<FHeardHere>();
		FFlockRequestHandle Handle = Send(Heard, 0.f, nullptr);
		Handle.Cancel();
		RunFrames(Heard);
		FlockFinishRequestsBeforeShutdown();
		TestEqual(TEXT("a cancelled one is answered once, as cancelled"), FString::Join(Heard->Answers, TEXT(",")), FString(TEXT("cancelled")));
	}
	{
		AddExpectedMessagePlain(TEXT("No URL was specified"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
		FFlockHttpRequest Refused;
		Refused.Method = TEXT("GET");
		Refused.WhenAnswered = [](const FFlockHttpResponse&) {};
		double Waited = 1.0;
		for (int32 Try = 0; Try < Tries && Waited >= 1.0; ++Try)
		{
			int32 Answers = 0;
			Adapter.SendAsync(Refused, [&Answers](FFlockHttpResponse) { ++Answers; });
			const double Started = FPlatformTime::Seconds();
			FlockFinishRequestsBeforeShutdown();
			Waited = FPlatformTime::Seconds() - Started;
			TestEqual(TEXT("a request the engine refuses to start is answered once"), Answers, 1);
		}
		TestTrue(FString::Printf(TEXT("and is not waited for (%.2f s)"), Waited), Waited < 1.0);
	}
	return true;
}

// ── A crash's report is written to disk for the next launch, and no request is started from the crashing thread ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsCrashReportIsKeptToDiskOnlyTest, "Flock.Analytics.Provider.ACrashReportIsKeptToDiskOnly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsCrashReportIsKeptToDiskOnlyTest::RunTest(const FString& Parameters)
{
	for (const bool bCaching : { true, false })
	{
		const FString Label = bCaching ? TEXT("caching on") : TEXT("caching off");
		FFlockAnalyticsConfig Config;
		Config.MaxCachedEvents = bCaching ? 100 : 0;
		Config.EventBufferFlushIntervalSeconds = 0.f;
		FFixture Fix(Config);
		Fix.EnableLogSink(Config);
		Fix.Provider->Initialize();
		FFlockLogSink* Sink = Fix.Provider->GetLogSinkForTesting();
		if (!TestNotNull(*FString::Printf(TEXT("%s: the sink is live"), *Label), Sink))
		{
			continue;
		}
		const int32 RequestsBefore = Fix.Fake->Requests.Num();
		FFlockCapturedLog Captured;
		Captured.Message = TEXT("fatal fault");
		Captured.Category = FName(TEXT("LogGame"));
		Captured.bFatal = true;
		Captured.Source = TEXT("crash");
		Captured.StackTrace = TEXT("Game.exe+0x10\nGame.exe+0x20");
		Sink->OnFatal.Broadcast(Captured);

		TestEqual(*FString::Printf(TEXT("%s: no request is started from the crashing thread"), *Label), Fix.Fake->Requests.Num(), RequestsBefore);
		TestEqual(*FString::Printf(TEXT("%s: the report is kept for the next launch when a queue can keep it"), *Label),
			Fix.Cache->PendingCount(), bCaching ? 1 : 0);
		Fix.Provider->Shutdown();
	}
	return true;
}

// ── A crash marker stays until its report is queued, so a game killed in between reports it rather than losing it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsCrashMarkerStaysUntilQueuedTest, "Flock.Analytics.Provider.TheCrashMarkerStaysUntilItsReportIsQueued",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsCrashMarkerStaysUntilQueuedTest::RunTest(const FString& Parameters)
{
	class FMarkerWatchingCache : public FFlockMemoryEventCache
	{
	public:
		TArray<FString> MarkerPaths;
		TOptional<bool> bMarkerThereWhenQueued;

		virtual FString Enqueue(const FString& Payload) override
		{
			if (!bMarkerThereWhenQueued.IsSet() && Payload.Contains(TEXT("app_termination"), ESearchCase::CaseSensitive))
			{
				bMarkerThereWhenQueued = MarkerPaths.ContainsByPredicate([](const FString& Path) { return IFileManager::Get().FileExists(*Path); });
			}
			return FFlockMemoryEventCache::Enqueue(Payload);
		}
	};

	FFixture Owner;
	FFixture::SaveInAnEndedLaunch(Owner.Dir, FFlockAnalyticsLaunches::TerminationMarkerFileName,
		TEXT("{\"last_state\":\"foreground\",\"session_id\":\"old-1\",\"player_id\":\"p-1\",\"last_alive_utc\":\"2026-07-20T10:00:00Z\"}"));

	FFixture Fix(FFlockAnalyticsConfig(), Owner.Dir);
	const TSharedRef<FMarkerWatchingCache> Watching = MakeShared<FMarkerWatchingCache>();
	for (const FFlockEndedLaunchRecords& Records : Fix.Deps.Launches->GetEndedLaunchRecords())
	{
		Watching->MarkerPaths.Add(Records.TerminationMarkerPath);
	}
	TestEqual(TEXT("Precondition: one ended launch left a marker"), Watching->MarkerPaths.Num(), 1);
	Fix.Deps.LogEventCache = Watching;
	Fix.Provider = MakeShared<FFlockAnalyticsProvider>(Fix.Client, NoRetryPolicy(), MakeShared<FFlockNullLogger>(),
		Fix.Session, Fix.Events, TEXT("http://x/v1"), Fix.Same(FFlockAnalyticsConfig()), Fix.Deps, TEXT("gv-1"), TEXT("0.7.0"));
	Fix.Provider->Initialize();

	TestTrue(TEXT("The report was queued"), Watching->bMarkerThereWhenQueued.IsSet());
	TestTrue(TEXT("While the marker was still there"), Watching->bMarkerThereWhenQueued.Get(false));
	TestFalse(TEXT("And the marker is gone afterwards"), IFileManager::Get().FileExists(*FlockTestAt(Watching->MarkerPaths, 0)));
	return true;
}

// ── A transaction the server may already hold is never sent again, so its revenue never counts twice ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsTransactionIsSentOnceTest, "Flock.Analytics.Provider.ATransactionIsSentOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsTransactionIsSentOnceTest::RunTest(const FString& Parameters)
{
	FFlockRetryPolicy Policy;
	Policy.MaxRetries = 2;
	Policy.InitialDelaySeconds = 0.f;
	Policy.bUseJitter = false;
	auto Attempts = [this, &Policy](const FFlockHttpResponse& Answer)
	{
		FFixture Fix;
		Fix.Provider = MakeShared<FFlockAnalyticsProvider>(Fix.Client, Policy, MakeShared<FFlockNullLogger>(),
			Fix.Session, Fix.Events, TEXT("http://x/v1"), Fix.Same(FFlockAnalyticsConfig()), Fix.Deps, TEXT("gv-1"), TEXT("0.7.0"));
		Fix.Provider->Initialize();
		Fix.Fake->On(TEXT("analytics/transactions"), Answer);
		FFlockAnalyticsTransactionRequest Request;
		Request.Amount = 5.0;
		Fix.Provider->RecordTransaction(Request, nullptr);
		for (int32 Tick = 0; Tick < 8; ++Tick)
		{
			FTSTicker::GetCoreTicker().Tick(1.f);
		}
		return Fix.Fake->CountTo(TEXT("analytics/transactions"));
	};
	TestEqual(TEXT("A 500 (the server may have stored it) is not sent again"), Attempts(FFlockFakeTransport::Status(500, TEXT(""))), 1);
	TestEqual(TEXT("A 429 (the server provably did not) is retried"), Attempts(FFlockFakeTransport::Status(429, TEXT(""))), 3);
	return true;
}

// ── A fault captured without consent, or before the local data was erased, is never reported ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsCapturedFaultsForgottenTest, "Flock.Analytics.Provider.CapturedFaultsAreForgottenWithTheLocalData",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsCapturedFaultsForgottenTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig Config;
	Config.EventBufferFlushIntervalSeconds = 0.f; // hold the spool for inspection
	Config.bAutoStartSession = false;

	// What the player does between a fault being captured and the frame that would report it.
	const TCHAR* Cases[] = { TEXT("nothing happens"), TEXT("local data is erased"), TEXT("consent was withheld") };
	for (int32 Case = 0; Case < 3; ++Case)
	{
		FFixture Fix(Config);
		Fix.EnableLogSink(Config);
		double Now = 1000.0;
		Fix.Provider->SetClockForTesting([&Now]() { return Now; });
		Fix.Provider->Initialize();
		FFlockLogSink* Sink = Fix.Provider->GetLogSinkForTesting();
		if (!TestNotNull(TEXT("sink is live"), Sink))
		{
			return false;
		}
		const auto Capture = [Sink](int32 Times)
		{
			for (int32 Index = 0; Index < Times; ++Index)
			{
				Sink->Serialize(TEXT("fault to forget"), ELogVerbosity::Error, FName(TEXT("LogGame")));
			}
		};
		const auto Reports = [&Fix]()
		{
			return Fix.AllSpooled().FilterByPredicate([](const FFlockLogEventRequest& Event) { return Event.Message.Contains(TEXT("fault to forget")); }).Num();
		};

		// The first is reported, its repeat counted, and the last still waits for the next frame.
		if (Case != 2)
		{
			Capture(2);
			Fix.Provider->TickForTesting(0.1f);
			TestEqual(TEXT("one report, one repeat counted"), Reports(), 1);
		}
		else
		{
			Fix.Provider->SetConsent(false);
		}
		Capture(1);
		if (Case == 1)
		{
			Fix.Provider->EraseLocalData();
		}
		else if (Case == 2)
		{
			Fix.Provider->SetConsent(true);
		}
		Now += 61.0;
		Fix.Provider->TickForTesting(0.1f);
		Now += 61.0;
		Fix.Provider->TickForTesting(0.1f);
		if (Case == 0)
		{
			TestTrue(TEXT("Reports when nothing happens"), Reports() > 1);
		}
		else
		{
			TestEqual(FString::Printf(TEXT("Reports when %s"), Cases[Case]), Reports(), 0);
		}
		Fix.Provider->Shutdown();
	}
	return true;
}

// ── A request waiting to be sent again is not sent once the player withdrew consent or erased their data ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsStoppedRetriesTest, "Flock.Analytics.Provider.NothingIsSentAgainOnceConsentIsWithdrawnOrDataErased",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsStoppedRetriesTest::RunTest(const FString& Parameters)
{
	/** What the player does between the first try, which the server refuses for now, and the next one. */
	enum class EWhileItWaits { Nothing, WithdrawsConsent, ErasesLocalData, WithdrawsAndGivesConsentAgain, WithdrawsAfterTheSdkStartedAgain };
	const TPair<EWhileItWaits, const TCHAR*> Actions[] = {
		{ EWhileItWaits::Nothing, TEXT("nothing happens") },
		{ EWhileItWaits::WithdrawsConsent, TEXT("consent is withdrawn") },
		{ EWhileItWaits::ErasesLocalData, TEXT("local data is erased") },
		{ EWhileItWaits::WithdrawsAndGivesConsentAgain, TEXT("consent is withdrawn and given again") },
		{ EWhileItWaits::WithdrawsAfterTheSdkStartedAgain, TEXT("consent is withdrawn after the SDK started again") } };

	FFlockRetryPolicy OneRetry;
	OneRetry.MaxRetries = 1;
	OneRetry.InitialDelaySeconds = 1.f;
	OneRetry.bUseJitter = false;
	FFlockAnalyticsConfig Config;
	Config.bAutoStartSession = false;
	// The periodic flush would send what stays queued again, which is not the retry counted here.
	Config.EventBufferFlushIntervalSeconds = 0.f;

	auto Rebuild = [&OneRetry, &Config](FFixture& Fix)
	{
		Fix.Provider = MakeShared<FFlockAnalyticsProvider>(Fix.Client, OneRetry, MakeShared<FFlockNullLogger>(),
			Fix.Session, Fix.Events, TEXT("http://x/v1"), Fix.Same(Config), Fix.Deps, TEXT("gv-1"), TEXT("0.7.0"));
		Fix.Provider->Initialize();
	};
	auto Act = [&Config](FFixture& Fix, EWhileItWaits Action)
	{
		switch (Action)
		{
		case EWhileItWaits::WithdrawsConsent:
			Fix.Provider->SetConsent(false);
			break;
		case EWhileItWaits::ErasesLocalData:
			Fix.Provider->EraseLocalData();
			break;
		case EWhileItWaits::WithdrawsAndGivesConsentAgain:
			Fix.Provider->SetConsent(false);
			Fix.Provider->SetConsent(true);
			break;
		case EWhileItWaits::WithdrawsAfterTheSdkStartedAgain:
		{
			Fix.Provider->Shutdown();
			Fix.Provider.Reset();
			FFixture Next(Config, Fix.Dir);
			Next.Provider->SetConsent(false);
			break;
		}
		default:
			break;
		}
	};

	const FFlockHttpResponse Unavailable = FFlockFakeTransport::Status(503, TEXT(""));
	// What a session's start gets here: a 503 may hide a session the server made, so a start is not tried again after one.
	const FFlockHttpResponse RateLimited = FFlockFakeTransport::Status(429, TEXT(""));

	// Erased by the game when it hears of the end: with no queue that end is not sent.
	for (const bool bErases : { true, false })
	{
		FFixture Ended(Config);
		Ended.Deps.SessionEndCache.Reset();
		Rebuild(Ended);
		Ended.Provider->StartSession(TEXT("p-fixture"));
		UFlockEventTestListener* Erases = NewObject<UFlockEventTestListener>();
		Erases->WhenSessionEnded = [&Ended, bErases]()
		{
			if (bErases)
			{
				Ended.Provider->EraseLocalData();
			}
		};
		Ended.Events->OnSessionEnded.AddDynamic(Erases, &UFlockEventTestListener::HandleSessionEnded);
		int32 Answers = 0;
		Ended.Provider->EndSession(EFlockSessionEndReason::Manual, [&Answers](TFlockResult<FFlockAnalyticsAck>) { ++Answers; });
		TestEqual(bErases ? TEXT("an end erased in its own handler is not sent") : TEXT("an end is sent"),
			Ended.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions")), bErases ? 0 : 1);
		TestEqual(TEXT("ending the session is answered once"), Answers, 1);
	}

	// Consent given again while the withdrawn session's registration waits: the new session's goes out at once, and is tried again.
	{
		FFixture Again(Config);
		Again.OnRegistration(RateLimited);
		Rebuild(Again);
		Again.Provider->StartSession(TEXT("p-fixture"));
		Again.Provider->SetConsent(false);
		Again.Provider->SetConsent(true);
		if (!Again.Provider->HasActiveSession())
		{
			Again.Provider->StartSession(TEXT("p-fixture"));
		}
		TestEqual(TEXT("the new session is registered at once"), Again.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 2);
		FlockTestRetries::Pump();
		TestEqual(TEXT("and only its registration is tried again"), Again.CountMethod(TEXT("POST"), TEXT("analytics/sessions")), 3);
	}

	for (const TPair<EWhileItWaits, const TCHAR*>& Action : Actions)
	{
		// Starts a request whose first try fails, lets the player act, and counts what went out once every wait is over.
		auto Requests = [&](const TCHAR* Method, const TCHAR* Fragment, TFunctionRef<void(FFixture&)> SetUp, TFunctionRef<void(FFixture&)> Send)
		{
			FFixture Fix(Config);
			SetUp(Fix);
			Rebuild(Fix);
			Send(Fix);
			const int32 FirstTry = Fix.CountMethod(Method, Fragment);
			TestEqual(FString::Printf(TEXT("%s %s: one try before %s"), Method, Fragment, Action.Value), FirstTry, 1);
			Act(Fix, Action.Key);
			FlockTestRetries::Pump();
			return Fix.CountMethod(Method, Fragment);
		};
		const int32 Expected = Action.Key == EWhileItWaits::Nothing ? 2 : 1;
		auto What = [&Action](const TCHAR* Request) { return FString::Printf(TEXT("%s, when %s"), Request, Action.Value); };
		auto StartAndEnd = [](FFixture& Fix)
		{
			Fix.Provider->StartSession(TEXT("p-fixture"));
			Fix.Provider->EndSession(EFlockSessionEndReason::Manual);
		};

		TestEqual(What(TEXT("Queued log events")), Requests(TEXT("POST"), TEXT("log_event"),
			[&](FFixture& Fix) { Fix.Fake->On(TEXT("log_event"), Unavailable); },
			[](FFixture& Fix) { Fix.Provider->LogEvent(TEXT("queued")); Fix.Provider->Flush(); }), Expected);

		TestEqual(What(TEXT("A log event with no queue")), Requests(TEXT("POST"), TEXT("log_event"),
			[&](FFixture& Fix) { Fix.Fake->On(TEXT("log_event"), Unavailable); Fix.Deps.LogEventCache.Reset(); },
			[](FFixture& Fix) { Fix.Provider->LogEvent(TEXT("sent at once")); }), Expected);

		TestEqual(What(TEXT("Queued gameplay events")), Requests(TEXT("POST"), TEXT("analytics/events"),
			[&](FFixture& Fix) { Fix.Fake->On(TEXT("analytics/events"), RateLimited); },
			[](FFixture& Fix) { Fix.Provider->TrackEvent(TEXT("level_done")); Fix.Provider->Flush(); }), Expected);

		TestEqual(What(TEXT("A gameplay event with no queue")), Requests(TEXT("POST"), TEXT("analytics/events"),
			[&](FFixture& Fix) { Fix.Fake->On(TEXT("analytics/events"), RateLimited); Fix.Deps.AnalyticsEventCache.Reset(); },
			[](FFixture& Fix) { Fix.Provider->TrackEvent(TEXT("level_done")); }), Expected);

		TestEqual(What(TEXT("A queued session end")), Requests(TEXT("PATCH"), TEXT("analytics/sessions/srv-1"),
			[&](FFixture& Fix) { Fix.OnClose(TEXT("srv-1"), Unavailable); }, StartAndEnd), Expected);

		TestEqual(What(TEXT("A session end with no queue")), Requests(TEXT("PATCH"), TEXT("analytics/sessions/srv-1"),
			[&](FFixture& Fix) { Fix.OnClose(TEXT("srv-1"), Unavailable); Fix.Deps.SessionEndCache.Reset(); }, StartAndEnd), Expected);

		// Ended while its registration waits: what it would register is a session the player no longer wants kept.
		if (Action.Key != EWhileItWaits::Nothing)
		{
			TestEqual(What(TEXT("The registration of a session that ended")), Requests(TEXT("POST"), TEXT("analytics/sessions"),
				[&](FFixture& Fix) { Fix.OnRegistration(RateLimited); }, StartAndEnd), 1);
		}

		// An end whose session never registered: the end registers it first, and that is tried again too.
		for (const bool bQueued : { true, false })
		{
			TestEqual(What(bQueued ? TEXT("A queued end's registration") : TEXT("An unqueued end's registration")),
				Requests(TEXT("POST"), TEXT("analytics/sessions"),
					[&](FFixture& Fix)
					{
						Fix.OnRegistration(FFlockFakeTransport::Status(400, TEXT("")));
						if (!bQueued)
						{
							Fix.Deps.SessionEndCache.Reset();
						}
					},
					[&](FFixture& Fix)
					{
						Fix.Provider->StartSession(TEXT("p-fixture"));
						Fix.Fake->Requests.Reset();
						Fix.OnRegistration(RateLimited);
						Fix.Provider->EndSession(EFlockSessionEndReason::Manual);
					}), Expected);
		}

		// Only what was already being sent stops: what is recorded afterwards goes out.
		if (Action.Key == EWhileItWaits::ErasesLocalData || Action.Key == EWhileItWaits::WithdrawsAndGivesConsentAgain)
		{
			FFixture Fix(Config);
			Fix.Fake->On(TEXT("log_event"), Unavailable);
			Rebuild(Fix);
			Fix.Provider->LogEvent(TEXT("recorded before"));
			int32 Answers = 0;
			FString Reason;
			Fix.Provider->Flush([&Answers, &Reason](TFlockResult<FFlockAnalyticsAck> Result) { ++Answers; Reason = Result.Error.Message; });
			Act(Fix, Action.Key);
			FlockTestRetries::Pump();
			TestEqual(What(TEXT("Answers to the stopped flush")), Answers, 1);
			TestTrue(What(TEXT("The stopped flush says why")), Reason.Contains(TEXT("was not sent, or not sent again: the player withdrew consent, or their local analytics data was erased")));

			Fix.Fake->On(TEXT("log_event"), FFlockFakeTransport::Ok(TEXT("{}")));
			Fix.Fake->Requests.Reset();
			Fix.Provider->LogEvent(TEXT("recorded afterwards"));
			Fix.Provider->TrackEvent(TEXT("level_done"));
			Fix.Provider->Flush();
			TestEqual(What(TEXT("Log events recorded afterwards")), Fix.Fake->CountTo(TEXT("log_event")), 1);
			TestEqual(What(TEXT("Gameplay events recorded afterwards")), Fix.Fake->CountTo(TEXT("analytics/events")), 1);
		}

		// Erasing stops nothing here: the session goes on, so its registration is not something recorded before the erase.
		if (Action.Key != EWhileItWaits::WithdrawsAndGivesConsentAgain && Action.Key != EWhileItWaits::WithdrawsAfterTheSdkStartedAgain)
		{
			TestEqual(What(TEXT("The registration of a running session")), Requests(TEXT("POST"), TEXT("analytics/sessions"),
				[&](FFixture& Fix) { Fix.OnRegistration(RateLimited); },
				[](FFixture& Fix) { Fix.Provider->StartSession(TEXT("p-fixture")); }),
				Action.Key == EWhileItWaits::WithdrawsConsent ? 1 : 2);
		}

		// Consent does not gate a purchase record, so nothing the player does about analytics stops it.
		TestEqual(What(TEXT("A transaction")), Requests(TEXT("POST"), TEXT("analytics/transactions"),
			[&](FFixture& Fix) { Fix.Fake->On(TEXT("analytics/transactions"), RateLimited); },
			[](FFixture& Fix)
			{
				FFlockAnalyticsTransactionRequest Request;
				Request.Amount = 5.0;
				Fix.Provider->RecordTransaction(Request, nullptr);
			}), 2);

		// The records the shop makes by itself, Started and Purchased, need consent.
		{
			FFixture Fix(Config);
			Fix.Fake->On(TEXT("analytics/transactions"), RateLimited);
			Fix.Fake->On(TEXT("shop_item/item-1"), FFlockFakeTransport::Ok(TEXT("{\"id\":\"item-1\",\"name\":\"Gold Pack\",\"type\":\"currency_pack\",\"price\":100,\"currency\":\"USD\"}")));
			Fix.Fake->On(TEXT("shop/transaction"), FFlockFakeTransport::Ok(TEXT("{\"purchase_id\":\"pur-1\",\"item_type\":\"currency_pack\"}")));
			Rebuild(Fix);
			const TSharedRef<FFlockShopProvider> Shop = MakeShared<FFlockShopProvider>(Fix.Client, FFlockRetryPolicy(), MakeShared<FFlockNullLogger>(),
				Fix.Session, TEXT("http://x/v1"), MakeShared<FFlockSnapshotStore>(Fix.Dir, MakeShared<FFlockNullLogger>(), TEXT("9.9.9")), TEXT("gv-1"));
			Shop->SetAnalyticsProvider(Fix.Provider);
			Shop->Purchase(TEXT("item-1"), FString(), nullptr);
			TestEqual(What(TEXT("A shop's own transactions, first tries")), Fix.Fake->CountTo(TEXT("analytics/transactions")), 2);
			Act(Fix, Action.Key);
			FlockTestRetries::Pump();
			TestEqual(What(TEXT("A shop's own transactions")), Fix.Fake->CountTo(TEXT("analytics/transactions")), 2 * Expected);
		}

		// An ended session's registration answered only after the player acted: its end does not follow.
		for (const bool bQueued : { true, false })
		{
			FFixture Fix(Config);
			if (!bQueued)
			{
				Fix.Deps.SessionEndCache.Reset();
			}
			Fix.OnRegistration(FFlockFakeTransport::Status(400, TEXT("")));
			Rebuild(Fix);
			Fix.Provider->StartSession(TEXT("p-fixture"));
			Fix.OnRegistration(FFlockFakeTransport::Ok(TEXT("{\"session_id\":\"srv-1\"}")));
			Fix.Fake->bDeferred = true;
			Fix.Provider->EndSession(EFlockSessionEndReason::Manual);
			Act(Fix, Action.Key);
			Fix.Fake->bDeferred = false;
			Fix.Fake->FlushPending();
			FlockTestRetries::Pump();
			const int32 Ends = Fix.CountMethod(TEXT("PATCH"), TEXT("analytics/sessions/srv-1"));
			TestEqual(What(bQueued ? TEXT("A queued end whose registration was on its way") : TEXT("An unqueued end whose registration was on its way")),
				Ends, Action.Key == EWhileItWaits::Nothing ? 1 : 0);
		}
	}
	return true;
}

// ── An answer that changes nothing now is still the player's answer: the next build has to find it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsUnchangedAnswerIsSavedTest, "Flock.Analytics.Provider.AnAnswerThatChangesNothingNowIsStillSaved",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsUnchangedAnswerIsSavedTest::RunTest(const FString& Parameters)
{
	FFlockAnalyticsConfig AsksFirst;
	AsksFirst.bRequireExplicitConsent = true;
	{
		FFixture Collecting;
		Collecting.Provider->Initialize();
		FFixture NotAsked(AsksFirst, Collecting.Dir);
		TestFalse(TEXT("Counter-case: nobody answered, so a build that asks does not collect"), NotAsked.Provider->HasConsent());

		Collecting.Provider->SetConsent(true);
		FFixture Next(AsksFirst, Collecting.Dir);
		TestTrue(TEXT("A yes given while already collecting is found by a build that asks"), Next.Provider->HasConsent());
	}
	{
		FFixture SaidNo;
		SaidNo.Provider->Initialize();
		SaidNo.Provider->SetConsent(false);
		SaidNo.Provider->EraseLocalData();
		SaidNo.Provider->SetConsent(false);
		FFixture Next(FFlockAnalyticsConfig(), SaidNo.Dir);
		TestFalse(TEXT("A no given again after an erase is found by a build that does not ask"), Next.Provider->HasConsent());
	}
	{
		FFixture First;
		First.Provider->Initialize();
		First.Provider->SetConsent(true);
		FFixture SecondCopy(FFlockAnalyticsConfig(), First.Dir);
		SecondCopy.Provider->SetConsent(false);
		First.Provider->SetConsent(true);
		FFixture Next(AsksFirst, First.Dir);
		TestTrue(TEXT("The last answer given stands, whichever running copy of the game heard it"), Next.Provider->HasConsent());
	}
	return true;
}

// ── What an earlier launch queued is not sent while the player's answer is no, or while a build that asks waits for one ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsQueuesWaitForConsentTest, "Flock.Analytics.Provider.WhatAnEarlierLaunchQueuedWaitsForConsent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsQueuesWaitForConsentTest::RunTest(const FString& Parameters)
{
	FFixture Earlier;
	Earlier.OnRegistration(FFlockFakeTransport::Offline());
	Earlier.Provider->Initialize();
	Earlier.Provider->StartSession(TEXT("p-fixture"));
	Earlier.Provider->LogEvent(TEXT("left behind"));
	Earlier.Provider->TrackEvent(TEXT("left_behind"));
	Earlier.Provider->EndSession(EFlockSessionEndReason::Manual);

	enum class EAnswer : uint8 { SavedNo, NoneInABuildThatAsks, Yes };
	for (const EAnswer Answer : { EAnswer::SavedNo, EAnswer::NoneInABuildThatAsks, EAnswer::Yes })
	{
		const FString Dir = TempDir();
		ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*Dir, false, true); };
		if (Answer != EAnswer::NoneInABuildThatAsks)
		{
			FFlockConsentStore(FPaths::Combine(Dir, TEXT("consent.json"))).Save(Answer == EAnswer::Yes);
		}
		FFlockAnalyticsConfig Config;
		Config.bRequireExplicitConsent = Answer == EAnswer::NoneInABuildThatAsks;
		FFixture Fix(Config, Dir);
		Fix.Fake->On(TEXT("analytics/events"), FFlockFakeTransport::Ok(TEXT("{}")));
		const TPair<TSharedPtr<FFlockMemoryEventCache>, TSharedPtr<FFlockMemoryEventCache>> Queues[] = {
			{ Earlier.Cache, Fix.Cache }, { Earlier.EndCache, Fix.EndCache }, { Earlier.EventCache, Fix.EventCache } };
		for (const auto& Queue : Queues)
		{
			TArray<FString> Handles;
			TArray<FString> Payloads;
			Queue.Key->PeekBatch(100, Handles, Payloads);
			TestTrue(TEXT("Precondition: the earlier launch left something in every queue"), Payloads.Num() > 0);
			for (const FString& Payload : Payloads)
			{
				Queue.Value->Enqueue(Payload);
			}
		}

		Fix.Provider->Initialize();
		Fix.Provider->HandleAuthenticated(TEXT("p-fixture"));
		Fix.Provider->Flush();
		const bool bYes = Answer == EAnswer::Yes;
		const TCHAR* const Routes[] = { TEXT("log_event"), TEXT("analytics/sessions"), TEXT("analytics/events") };
		for (const TCHAR* Route : Routes)
		{
			TestEqual(FString::Printf(TEXT("Sent to %s with answer %d"), Route, static_cast<int32>(Answer)), Fix.Fake->CountTo(Route) > 0, bYes);
		}

		if (Answer == EAnswer::NoneInABuildThatAsks)
		{
			Fix.Provider->SetConsent(true);
			Fix.Provider->Flush();
			for (const TCHAR* Route : Routes)
			{
				TestTrue(TEXT("Kept until the player agrees, then sent"), Fix.Fake->CountTo(Route) > 0);
			}
		}
	}
	return true;
}

// ── Erasing, and withdrawing consent, reach what an earlier launch's disk refused to hand over ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockAnalyticsEraseReachesEndedLaunchesTest, "Flock.Analytics.Provider.ErasingAndWithdrawingReachWhatAnEndedLaunchKept",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockAnalyticsEraseReachesEndedLaunchesTest::RunTest(const FString& Parameters)
{
	for (const int32 Case : { 1, 2, 3 })
	{
		const FString Dir = TempDir();
		ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*Dir, false, true); };
		// Two ended launches, both with a queue: the second's entries are moved one by one, and the disk refuses them.
		for (const TCHAR* Entry : { TEXT("log_events/1789000000001_00000001.json"), TEXT("log_events/1789000000002_00000001.json") })
		{
			FFixture::SaveInAnEndedLaunch(Dir, Entry, TEXT("{}"));
		}
		FFlockAnalyticsLaunches::SetEntryMoveFailsForTesting([](const FString&) { return true; });
		FFlockAnalyticsConfig Config;
		// The first answer in a build that asks, after a build that did not: a no that turns nothing off.
		Config.bRequireExplicitConsent = Case == 3;
		FFixture Fix(Config, Dir);
		FFlockAnalyticsLaunches::SetEntryMoveFailsForTesting(nullptr);
		Fix.Provider->Initialize();
		const FString Launches = FFlockAnalyticsLaunches::LaunchesFolderOf(Dir, AnalyticsTestGame);
		TestEqual(TEXT("Precondition: one ended launch kept its folder beside this one's"), FFlockLaunchFolder::FindFolders(Launches).Num(), 2);
		// The fixture's queue is in memory, so what this launch would have taken over from the other is put there.
		Fix.Cache->Enqueue(TEXT("{}"));

		if (Case == 1)
		{
			Fix.Provider->EraseLocalData();
		}
		else
		{
			Fix.Provider->SetConsent(false);
		}
		TestEqual(Case == 1 ? TEXT("Erasing takes it") : Case == 2 ? TEXT("Withdrawing takes it") : TEXT("A first no takes it"),
			FFlockLaunchFolder::FindFolders(Launches).Num(), 1);
		TestEqual(TEXT("With what this launch took over from it"), Fix.Provider->GetPendingEventCount(), 0);
	}
	return true;
}

#endif // WITH_AUTOMATION_TESTS
