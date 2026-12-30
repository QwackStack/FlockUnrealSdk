// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"
#include "Misc/FlockEngineCompat.h"

#if WITH_AUTOMATION_TESTS

#include "Http/FlockHttpClient.h"
#include "Http/FlockResult.h"
#include "Models/FlockGameModels.h"
#include "FlockLogger.h"
#include "Tests/Support/FlockFakeTransport.h"
#include "Tests/Support/FlockRecordingLogger.h"
#include "Tests/Support/FlockTestSafeIndex.h"

namespace
{
	TSharedRef<FFlockHttpClient> MakeClient(const TSharedRef<FFlockFakeTransport>& Fake)
	{
		const TSharedRef<IFlockLogger> Logger = MakeShared<FFlockNullLogger>();
		return MakeShared<FFlockHttpClient>(Fake, Logger);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientStatusMappingTest, "Flock.Http.Client.StatusMapping",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientStatusMappingTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockHttpClient> Client = MakeClient(Fake);

	auto TypeFor = [&](const FFlockHttpResponse& Response) -> int32
	{
		Fake->On(TEXT("test"), Response);
		EFlockErrorType Type = EFlockErrorType::None;
		Client->Get<FFlockGameVersionSchema>(TEXT("http://x/test"), {},
			[&Type](TFlockResult<FFlockGameVersionSchema> R) { Type = R.Error.Type; });
		return static_cast<int32>(Type);
	};

	TestEqual(TEXT("401 -> Auth"), TypeFor(FFlockFakeTransport::Status(401, TEXT(""))), static_cast<int32>(EFlockErrorType::Auth));
	TestEqual(TEXT("403 -> Auth"), TypeFor(FFlockFakeTransport::Status(403, TEXT(""))), static_cast<int32>(EFlockErrorType::Auth));
	TestEqual(TEXT("400 -> Validation"), TypeFor(FFlockFakeTransport::Status(400, TEXT(""))), static_cast<int32>(EFlockErrorType::Validation));
	TestEqual(TEXT("422 -> Validation"), TypeFor(FFlockFakeTransport::Status(422, TEXT(""))), static_cast<int32>(EFlockErrorType::Validation));
	TestEqual(TEXT("500 -> Network"), TypeFor(FFlockFakeTransport::Status(500, TEXT(""))), static_cast<int32>(EFlockErrorType::Network));
	TestEqual(TEXT("offline -> Connection"), TypeFor(FFlockFakeTransport::Offline()), static_cast<int32>(EFlockErrorType::Connection));
	TestEqual(TEXT("timeout -> Timeout"), TypeFor(FFlockFakeTransport::Timeout()), static_cast<int32>(EFlockErrorType::Timeout));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientDeserializeTest, "Flock.Http.Client.Deserialize",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientDeserializeTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockHttpClient> Client = MakeClient(Fake);
	const FString Url = TEXT("http://x/game_version/by-name/v1");

	Fake->On(TEXT("game_version"), FFlockFakeTransport::Ok(TEXT("{\"result\":{\"id\":\"ver-1\"}}")));
	bool bSuccess = false;
	FString Id;
	Client->Get<FFlockGameVersionSchema>(Url, {}, [&](TFlockResult<FFlockGameVersionSchema> R)
	{
		bSuccess = R.bSuccess;
		Id = R.Value.Id;
	});
	TestTrue(TEXT("success unwrapped"), bSuccess);
	TestEqual(TEXT("id deserialized"), Id, FString(TEXT("ver-1")));

	Fake->On(TEXT("game_version"), FFlockFakeTransport::Ok(TEXT("not json")));
	EFlockErrorType MalformedType = EFlockErrorType::None;
	Client->Get<FFlockGameVersionSchema>(Url, {}, [&](TFlockResult<FFlockGameVersionSchema> R) { MalformedType = R.Error.Type; });
	TestEqual(TEXT("malformed -> Serialization"), static_cast<int32>(MalformedType), static_cast<int32>(EFlockErrorType::Serialization));

	Fake->On(TEXT("game_version"), FFlockFakeTransport::Ok(TEXT("")));
	EFlockErrorType EmptyType = EFlockErrorType::None;
	FString EmptyMessage;
	Client->Get<FFlockGameVersionSchema>(Url, {}, [&](TFlockResult<FFlockGameVersionSchema> R) { EmptyType = R.Error.Type; EmptyMessage = R.Error.Message; });
	TestEqual(TEXT("empty body -> Serialization"), static_cast<int32>(EmptyType), static_cast<int32>(EFlockErrorType::Serialization));
	// The message says what happened, rather than reporting a parse error for a body that was never there.
	TestTrue(TEXT("empty body -> named as empty"), EmptyMessage.Contains(TEXT("answer was empty"), ESearchCase::CaseSensitive));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientAcceptsNoContentTest, "Flock.Http.Client.AcceptsNoContent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientAcceptsNoContentTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		FFlockHttpResponse Response;
		EFlockErrorType Expected;
		const TCHAR* ExpectedId;
		const TCHAR* What;
	};
	const FCase Cases[] = {
		{ FFlockFakeTransport::Status(204, TEXT("")), EFlockErrorType::None, TEXT(""), TEXT("204 with no body") },
		{ FFlockFakeTransport::Status(200, TEXT("")), EFlockErrorType::None, TEXT(""), TEXT("200 with no body") },
		{ FFlockFakeTransport::Status(202, TEXT("")), EFlockErrorType::None, TEXT(""), TEXT("202 with no body") },
		{ FFlockFakeTransport::Status(200, TEXT(" \r\n")), EFlockErrorType::None, TEXT(""), TEXT("200 with only whitespace") },
		// A JSON body is accepted and nothing in it is read.
		{ FFlockFakeTransport::Ok(TEXT("{\"id\":\"ver-1\"}")), EFlockErrorType::None, TEXT(""), TEXT("200 with an object") },
		{ FFlockFakeTransport::Ok(TEXT("null")), EFlockErrorType::None, TEXT(""), TEXT("200 with null") },
		{ FFlockFakeTransport::Ok(TEXT("[]")), EFlockErrorType::None, TEXT(""), TEXT("200 with an array") },
		// A captive portal's page is not the server's answer, so nothing may count as delivered.
		{ FFlockFakeTransport::Ok(TEXT("<html>captive portal</html>")), EFlockErrorType::Serialization, TEXT(""), TEXT("200 that is not JSON") },
		{ FFlockFakeTransport::Status(401, TEXT("")), EFlockErrorType::Auth, TEXT(""), TEXT("401") },
		{ FFlockFakeTransport::Status(422, TEXT("")), EFlockErrorType::Validation, TEXT(""), TEXT("422") },
		{ FFlockFakeTransport::Status(500, TEXT("")), EFlockErrorType::Network, TEXT(""), TEXT("500") },
		{ FFlockFakeTransport::Offline(), EFlockErrorType::Connection, TEXT(""), TEXT("offline") },
	};
	const TCHAR* const Methods[] = { TEXT("POST"), TEXT("PATCH") };

	for (const TCHAR* Method : Methods)
	{
		for (const FCase& Case : Cases)
		{
			const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
			const TSharedRef<FFlockHttpClient> Client = MakeClient(Fake);
			Fake->On(TEXT("test"), Case.Response);

			TOptional<TFlockResult<FFlockGameVersionSchema>> Outcome;
			auto Record = [&Outcome](TFlockResult<FFlockGameVersionSchema> R) { Outcome = R; };
			if (FCString::Strcmp(Method, TEXT("POST")) == 0)
			{
				Client->PostJsonAcceptingNoContent<FFlockGameVersionSchema>(TEXT("http://x/test"), {}, TEXT("{}"), Record);
			}
			else
			{
				Client->PatchJsonAcceptingNoContent<FFlockGameVersionSchema>(TEXT("http://x/test"), {}, TEXT("{}"), Record);
			}

			const FString Label = FString::Printf(TEXT("%s, %s"), Method, Case.What);
			if (!TestTrue(Label + TEXT(": answered"), Outcome.IsSet()))
			{
				continue;
			}
			TestEqual(Label + TEXT(": succeeded"), Outcome->bSuccess, Case.Expected == EFlockErrorType::None);
			TestEqual(Label + TEXT(": error type"), static_cast<int32>(Outcome->Error.Type), static_cast<int32>(Case.Expected));
			TestEqualSensitive(Label + TEXT(": value"), Outcome->Value.Id, FString(Case.ExpectedId));
			if (Fake->Requests.Num() == 1)
			{
				TestEqualSensitive(Label + TEXT(": method"), FlockTestAt(Fake->Requests, 0).Method, FString(Method));
			}
			else
			{
				AddError(Label + TEXT(": expected one request"));
			}
		}
	}

	// The reads keep refusing a success with no body: a read exists for what the body carries.
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockHttpClient> Client = MakeClient(Fake);
	Fake->On(TEXT("test"), FFlockFakeTransport::Status(204, TEXT("")));
	EFlockErrorType RawType = EFlockErrorType::None;
	FString RawMessage;
	Client->PostJsonRaw<FFlockGameVersionSchema>(TEXT("http://x/test"), {}, TEXT("{}"),
		[&RawType, &RawMessage](TFlockResult<FFlockGameVersionSchema> R) { RawType = R.Error.Type; RawMessage = R.Error.Message; });
	TestEqual(TEXT("bare read, 204 -> Serialization"), static_cast<int32>(RawType), static_cast<int32>(EFlockErrorType::Serialization));
	TestTrue(TEXT("bare read, 204 -> named as empty"), RawMessage.Contains(TEXT("answer was empty"), ESearchCase::CaseSensitive));
	EFlockErrorType PatchRawType = EFlockErrorType::None;
	Client->PatchJsonRaw<FFlockGameVersionSchema>(TEXT("http://x/test"), {}, TEXT("{}"),
		[&PatchRawType](TFlockResult<FFlockGameVersionSchema> R) { PatchRawType = R.Error.Type; });
	TestEqual(TEXT("bare PATCH read, 204 -> Serialization"), static_cast<int32>(PatchRawType), static_cast<int32>(EFlockErrorType::Serialization));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientPaginatedTest, "Flock.Http.Client.Paginated",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientPaginatedTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockHttpClient> Client = MakeClient(Fake);
	const FString Url = TEXT("http://x/game_version?page=1");

	Fake->On(TEXT("game_version"), FFlockFakeTransport::Ok(
		TEXT("{\"result\":{\"items\":[{\"id\":\"a\"},{\"id\":\"b\"}],\"total\":2,\"page\":1,\"limit\":10}}")));
	bool bSuccess = false;
	TFlockPage<FFlockGameVersionSchema> Page;
	Client->GetPaged<FFlockGameVersionSchema>(Url, {}, [&](TFlockResult<TFlockPage<FFlockGameVersionSchema>> R)
	{
		bSuccess = R.bSuccess;
		Page = R.Value;
	});
	TestTrue(TEXT("paged success"), bSuccess);
	TestEqual(TEXT("two items"), Page.Items.Num(), 2);
	if (Page.Items.Num() == 2)
	{
		TestEqual(TEXT("item ids deserialized"), Page.Items[1].Id, FString(TEXT("b")));
	}
	TestEqual(TEXT("total carried"), Page.Total, 2);
	TestEqual(TEXT("page carried"), Page.Page, 1);
	TestEqual(TEXT("limit carried"), Page.Limit, 10);

	// Non-2xx goes through the same status->error mapping as the other verbs.
	Fake->On(TEXT("game_version"), FFlockFakeTransport::Coded(404, TEXT("game_version.game_version_not_found")));
	FFlockError Error;
	Client->GetPaged<FFlockGameVersionSchema>(Url, {}, [&Error](TFlockResult<TFlockPage<FFlockGameVersionSchema>> R) { Error = R.Error; });
	TestEqual(TEXT("paged error classified"), static_cast<int32>(Error.Type), static_cast<int32>(EFlockErrorType::Network));
	TestEqual(TEXT("paged error keeps code"), static_cast<int32>(Error.ErrorCode),
		static_cast<int32>(EFlockErrorCode::GameVersionGameVersionNotFound));

	// A 2xx body without items is a Serialization failure, not a silent empty page.
	Fake->On(TEXT("game_version"), FFlockFakeTransport::Ok(TEXT("{\"result\":{}}")));
	EFlockErrorType MissingItemsType = EFlockErrorType::None;
	Client->GetPaged<FFlockGameVersionSchema>(Url, {}, [&MissingItemsType](TFlockResult<TFlockPage<FFlockGameVersionSchema>> R) { MissingItemsType = R.Error.Type; });
	TestEqual(TEXT("missing items -> Serialization"), static_cast<int32>(MissingItemsType),
		static_cast<int32>(EFlockErrorType::Serialization));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientCodedErrorTest, "Flock.Http.Client.CodedError",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientCodedErrorTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockHttpClient> Client = MakeClient(Fake);

	Fake->On(TEXT("game_version"), FFlockFakeTransport::Coded(404, TEXT("game_version.game_version_by_name_not_found")));
	FFlockError Error;
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/game_version/by-name/v1"), {},
		[&Error](TFlockResult<FFlockGameVersionSchema> R) { Error = R.Error; });

	TestEqual(TEXT("status carried"), Error.StatusCode, 404);
	TestEqual(TEXT("raw code parsed"), Error.Code, FString(TEXT("game_version.game_version_by_name_not_found")));
	TestEqual(TEXT("typed error code"), static_cast<int32>(Error.ErrorCode),
		static_cast<int32>(EFlockErrorCode::GameVersionGameVersionByNameNotFound));
	TestEqual(TEXT("server message parsed"), Error.ServerMessage, FString(TEXT("test")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientPostJsonTest, "Flock.Http.Client.PostJson",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientPostJsonTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockHttpClient> Client = MakeClient(Fake);

	Fake->On(TEXT("login"), FFlockFakeTransport::Ok(TEXT("{\"result\":{\"id\":\"p-1\"}}")));
	bool bSuccess = false;
	FString Id;
	Client->PostJson<FFlockGameVersionSchema>(TEXT("http://x/login"), {}, TEXT("{\"login_type\":\"email\"}"),
		[&](TFlockResult<FFlockGameVersionSchema> R) { bSuccess = R.bSuccess; Id = R.Value.Id; });

	TestTrue(TEXT("success"), bSuccess);
	TestEqual(TEXT("unwrapped"), Id, FString(TEXT("p-1")));
	TestEqual(TEXT("one request"), Fake->CountTo(TEXT("login")), 1);
	TestEqual(TEXT("method"), Fake->LastRequest().Method, FString(TEXT("POST")));
	TestEqual(TEXT("body passed through"), Fake->LastRequest().JsonBody, FString(TEXT("{\"login_type\":\"email\"}")));
	TestTrue(TEXT("has body"), Fake->LastRequest().bHasBody);
	return true;
}


// ── Every call is traced, so a graph that does nothing visible can still be accounted for ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientTraceTest, "Flock.Http.Client.TracesEveryCall",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientTraceTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockRecordingLogger> Log = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> Client = MakeShared<FFlockHttpClient>(Fake, Log);

	Fake->On(TEXT("version"), FFlockFakeTransport::Status(200, TEXT("{\"result\":{\"id\":\"v1\"}}")));
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/version"), {},
		[](TFlockResult<FFlockGameVersionSchema>) {});

	// Both halves. The request line alone was already there and is not the gap — a call that went out and
	// never came back looks identical to one that succeeded without it.
	TestTrue(TEXT("the request is traced"),
		FFlockRecordingLogger::AnyContains(Log->Debugs, TEXT("-> GET http://x/version")));
	TestTrue(TEXT("and so is the response"),
		FFlockRecordingLogger::AnyContains(Log->Debugs, TEXT("<- 200 GET http://x/version")));
	TestEqual(TEXT("a success stays out of the warning channel"), Log->Warnings.Num(), 0);

	// A failure is a warning, not a debug line: whoever is chasing one has usually not enabled debug
	// logging yet, which is exactly why they cannot see what went wrong.
	const TSharedRef<FFlockRecordingLogger> FailLog = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> FailClient = MakeShared<FFlockHttpClient>(Fake, FailLog);
	Fake->On(TEXT("boom"), FFlockFakeTransport::Status(422, TEXT("{\"error\":\"template_validation_failed\"}")));
	FailClient->Get<FFlockGameVersionSchema>(TEXT("http://x/boom"), {},
		[](TFlockResult<FFlockGameVersionSchema>) {});

	TestTrue(TEXT("a failed call warns"),
		FFlockRecordingLogger::AnyContains(FailLog->Warnings, TEXT("<- 422 GET http://x/boom")));
	// The server's coded reason is the most useful line in the trace, so it must survive into the log.
	TestTrue(TEXT("and carries the server's reason"),
		FFlockRecordingLogger::AnyContains(FailLog->Warnings, TEXT("template_validation_failed")));

	// An unreachable server is distinguishable from a rejection — different fix, so different wording.
	const TSharedRef<FFlockRecordingLogger> OfflineLog = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> OfflineClient = MakeShared<FFlockHttpClient>(Fake, OfflineLog);
	Fake->On(TEXT("gone"), FFlockFakeTransport::Offline());
	OfflineClient->Get<FFlockGameVersionSchema>(TEXT("http://x/gone"), {},
		[](TFlockResult<FFlockGameVersionSchema>) {});

	TestTrue(TEXT("an unreachable server says so"),
		FFlockRecordingLogger::AnyContains(OfflineLog->Warnings, TEXT("failed to reach the server")));

	// A cancel is a choice, not a failure: it stays at debug and never says the server was unreachable.
	const TSharedRef<FFlockRecordingLogger> CancelLog = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> CancelClient = MakeShared<FFlockHttpClient>(Fake, CancelLog);
	FFlockHttpResponse Cancelled;
	Cancelled.Result = EFlockHttpResult::Cancelled;
	Fake->On(TEXT("dropped"), Cancelled);
	CancelClient->Get<FFlockGameVersionSchema>(TEXT("http://x/dropped"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("a cancelled call is traced as cancelled"),
		FFlockRecordingLogger::AnyContains(CancelLog->Debugs, TEXT("<- GET http://x/dropped [C++] cancelled")));
	TestEqual(TEXT("and warns nothing"), CancelLog->Warnings.Num(), 0);

	// A timeout reached the network, so it is not reported as an unreachable server either.
	const TSharedRef<FFlockRecordingLogger> SlowLog = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> SlowClient = MakeShared<FFlockHttpClient>(Fake, SlowLog);
	Fake->On(TEXT("slow"), FFlockFakeTransport::Timeout());
	SlowClient->Get<FFlockGameVersionSchema>(TEXT("http://x/slow"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("a timeout says it had no answer in time"),
		FFlockRecordingLogger::AnyContains(SlowLog->Warnings, TEXT("had no answer within the timeout")));
	TestFalse(TEXT("and not that the server was unreachable"),
		FFlockRecordingLogger::AnyContains(SlowLog->Warnings, TEXT("failed to reach the server")));

	return true;
}

// ── "The player's search" answered not found is an answer a party refresh gets every few seconds, so it is traced at debug ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientNoSearchTraceTest, "Flock.Http.Client.APlayerWithNoSearchIsTracedAtDebugAndNothingElseIs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientNoSearchTraceTest::RunTest(const FString& Parameters)
{
	const FString NoSearch = TEXT("{\"detail\":{\"code\":\"matchmaking.ticket_not_found\",\"message\":\"Ticket not found\"}}");
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockRecordingLogger> Log = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> Client = MakeShared<FFlockHttpClient>(Fake, Log);
	Fake->On(TEXT("ticket/current"), FFlockFakeTransport::Status(404, NoSearch));
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/v1/matchmaking/ticket/current"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("traced at debug, saying what it means"),
		FFlockRecordingLogger::AnyContains(Log->Debugs, TEXT("<- 404 GET http://x/v1/matchmaking/ticket/current")));
	TestTrue(TEXT("the player has no search"), FFlockRecordingLogger::AnyContains(Log->Debugs, TEXT("the player has no search")));
	TestEqual(TEXT("no warning"), Log->Warnings.Num(), 0);

	// The player's session is asked for as often, and is still a warning by its id.
	const FString NoSession = TEXT("{\"detail\":{\"code\":\"multiplayer.session_not_found\",\"message\":\"Session not found\"}}");
	Fake->On(TEXT("sessions/current"), FFlockFakeTransport::Status(404, NoSession));
	Fake->On(TEXT("sessions/01SESSION"), FFlockFakeTransport::Status(404, NoSession));
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/v1/multiplayer/sessions/current"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("the player has no session"), FFlockRecordingLogger::AnyContains(Log->Debugs, TEXT("the player has no session")));
	TestEqual(TEXT("no warning either"), Log->Warnings.Num(), 0);
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/v1/multiplayer/sessions/01SESSION"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestEqual(TEXT("a session read by its id and not found warns"), Log->Warnings.Num(), 1);

	// Counter-cases, each still a warning: the same code from another route, and another code from this route.
	const TSharedRef<FFlockRecordingLogger> TicketLog = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> TicketClient = MakeShared<FFlockHttpClient>(Fake, TicketLog);
	Fake->On(TEXT("ticket/01TICKET"), FFlockFakeTransport::Status(404, NoSearch));
	TicketClient->Get<FFlockGameVersionSchema>(TEXT("http://x/v1/matchmaking/ticket/01TICKET000000000000000001"), {},
		[](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("a search read by its id and not found warns"),
		FFlockRecordingLogger::AnyContains(TicketLog->Warnings, TEXT("<- 404 GET http://x/v1/matchmaking/ticket/01TICKET")));

	const TSharedRef<FFlockRecordingLogger> OtherLog = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> OtherClient = MakeShared<FFlockHttpClient>(Fake, OtherLog);
	Fake->On(TEXT("ticket/current"), FFlockFakeTransport::Status(404, TEXT("{\"detail\":{\"code\":\"request.not_found\",\"message\":\"Not Found\"}}")));
	OtherClient->Get<FFlockGameVersionSchema>(TEXT("http://x/v1/matchmaking/ticket/current"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("another 404 from the same route warns, with its code"),
		FFlockRecordingLogger::AnyContains(OtherLog->Warnings, TEXT("request.not_found")));
	TestFalse(TEXT("and never says the player has no search"), FFlockRecordingLogger::AnyContains(OtherLog->Debugs, TEXT("no search")));
	return true;
}

// ── A join token Flock did not vouch for is an answer the host's check acts on, and anyone can send one: traced at debug ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientRefusedJoinTokenTraceTest, "Flock.Http.Client.AJoinTokenFlockDidNotVouchForIsTracedAtDebugAndNothingElseIs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientRefusedJoinTokenTraceTest::RunTest(const FString& Parameters)
{
	const FString NotVouched = TEXT("{\"detail\":{\"code\":\"multiplayer.invalid_join_token\",\"message\":\"Join token is not valid\"}}");
	const FString Route = TEXT("http://x/v1/multiplayer/sessions/01SESSION/verify-join-token");
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockRecordingLogger> Log = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> Client = MakeShared<FFlockHttpClient>(Fake, Log);
	Fake->On(TEXT("verify-join-token"), FFlockFakeTransport::Status(400, NotVouched));
	Client->Get<FFlockGameVersionSchema>(Route, {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("traced at debug, saying what it means"),
		FFlockRecordingLogger::AnyContains(Log->Debugs, TEXT("<- 400 GET http://x/v1/multiplayer/sessions/01SESSION/verify-join-token")));
	TestTrue(TEXT("the host turns that player away"), FFlockRecordingLogger::AnyContains(Log->Debugs, TEXT("so the host turns that player away")));
	TestEqual(TEXT("no warning"), Log->Warnings.Num(), 0);

	// Counter-cases, each still a warning: the same code from another route, another code from this route, and this route turning
	// the host's checks away for volume (what the host's warning on an unanswered check points at).
	const TSharedRef<FFlockRecordingLogger> TokenLog = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> TokenClient = MakeShared<FFlockHttpClient>(Fake, TokenLog);
	Fake->On(TEXT("join-token-elsewhere"), FFlockFakeTransport::Status(400, NotVouched));
	TokenClient->Get<FFlockGameVersionSchema>(TEXT("http://x/v1/multiplayer/sessions/01SESSION/join-token-elsewhere"), {},
		[](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("the same code from another route warns"), FFlockRecordingLogger::AnyContains(TokenLog->Warnings, TEXT("multiplayer.invalid_join_token")));

	const TSharedRef<FFlockRecordingLogger> OtherLog = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> OtherClient = MakeShared<FFlockHttpClient>(Fake, OtherLog);
	Fake->On(TEXT("verify-join-token"), FFlockFakeTransport::Status(403, TEXT("{\"detail\":{\"code\":\"multiplayer.not_host\",\"message\":\"Not the host\"}}")));
	OtherClient->Get<FFlockGameVersionSchema>(Route, {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("another code from this route warns, with its code"), FFlockRecordingLogger::AnyContains(OtherLog->Warnings, TEXT("multiplayer.not_host")));
	TestFalse(TEXT("and never says the host turns a player away"), FFlockRecordingLogger::AnyContains(OtherLog->Debugs, TEXT("turns that player away")));

	const TSharedRef<FFlockRecordingLogger> BusyLog = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> BusyClient = MakeShared<FFlockHttpClient>(Fake, BusyLog);
	Fake->On(TEXT("verify-join-token"), FFlockFakeTransport::Status(429,
		TEXT("{\"detail\":{\"code\":\"request.rate_limited\",\"message\":\"More than 60 join token checks a minute from this host\"}}")));
	BusyClient->Get<FFlockGameVersionSchema>(Route, {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("checks turned away for volume warn"), FFlockRecordingLogger::AnyContains(BusyLog->Warnings, TEXT("<- 429 GET")));
	return true;
}

// ── A Retry-After the server got wrong never makes a retry wait less than nothing ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientNegativeRetryAfterTest, "Flock.Http.Client.NegativeRetryAfterMeansNow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientNegativeRetryAfterTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockHttpClient> Client = MakeClient(Fake);

	FFlockHttpResponse Busy = FFlockFakeTransport::Status(429, TEXT(""));
	Busy.RetryAfterHeader = TEXT("-5");
	Fake->On(TEXT("busy"), Busy);
	FFlockError Error;
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/busy"), {},
		[&Error](TFlockResult<FFlockGameVersionSchema> R) { Error = R.Error; });
	TestTrue(TEXT("the header was read"), Error.bHasRetryAfter);
	TestEqual(TEXT("a negative wait reads as none"), Error.RetryAfterSeconds, 0.f);

	Busy.RetryAfterHeader = TEXT("7");
	Fake->On(TEXT("busy"), Busy);
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/busy"), {},
		[&Error](TFlockResult<FFlockGameVersionSchema> R) { Error = R.Error; });
	TestEqual(TEXT("a positive wait is kept as it is"), Error.RetryAfterSeconds, 7.f);
	return true;
}

// ── The trace names its caller, on both halves, and cannot be misattributed by a later call ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientOriginTest, "Flock.Http.Client.TraceNamesTheCaller",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientOriginTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockRecordingLogger> Log = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> Client = MakeShared<FFlockHttpClient>(Fake, Log);
	Fake->On(TEXT("thing"), FFlockFakeTransport::Status(200, TEXT("{\"result\":{\"id\":\"v1\"}}")));

	// Default attribution, for a call the SDK makes on its own behalf (a token refresh, a session ping).
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/thing"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("an SDK-internal call is attributed to C++"),
		FFlockRecordingLogger::AnyContains(Log->Debugs, TEXT("[C++]")));

	// What a Blueprint node's origin scope publishes. The provider sets this; the HTTP layer sits below
	// the provider and can only see it because it is ambient.
	FFlockCallOrigin::Set(TEXT("Blueprint 'bpTest'"));
	const TSharedRef<FFlockRecordingLogger> BpLog = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> BpClient = MakeShared<FFlockHttpClient>(Fake, BpLog);
	BpClient->Get<FFlockGameVersionSchema>(TEXT("http://x/thing"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});

	// Both halves, or a failing call names its caller on the line that says it succeeded and not on the
	// one that says it failed.
	TestTrue(TEXT("the request names the graph"),
		FFlockRecordingLogger::AnyContains(BpLog->Debugs, TEXT("-> GET http://x/thing [Blueprint 'bpTest']")));
	TestTrue(TEXT("and so does the response"),
		FFlockRecordingLogger::AnyContains(BpLog->Debugs, TEXT("<- 200 GET http://x/thing (")));
	TestTrue(TEXT("the response carries the origin too"),
		FFlockRecordingLogger::AnyContains(BpLog->Debugs, TEXT("[Blueprint 'bpTest']")));

	// The reason the origin is copied at request time rather than read when the response lands: by then
	// some other call has usually started, and re-reading would attribute this response to that caller.
	const TSharedRef<FFlockRecordingLogger> DeferredLog = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> DeferredClient = MakeShared<FFlockHttpClient>(Fake, DeferredLog);
	Fake->bDeferred = true;
	DeferredClient->Get<FFlockGameVersionSchema>(TEXT("http://x/thing"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	FFlockCallOrigin::Set(TEXT("Blueprint 'somethingElse'"));
	Fake->FlushPending();
	Fake->bDeferred = false;

	TestTrue(TEXT("a late response keeps the origin it was sent with"),
		FFlockRecordingLogger::AnyContains(DeferredLog->Debugs, TEXT("<- 200 GET http://x/thing (")));
	TestFalse(TEXT("and is not attributed to whatever started meanwhile"),
		FFlockRecordingLogger::AnyContains(DeferredLog->Debugs, TEXT("somethingElse")));

	FFlockCallOrigin::Set(TEXT("C++"));
	return true;
}

// ── Reachability latch ──

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientOfflineLatchTest, "Flock.Http.Client.OfflineLatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientOfflineLatchTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockHttpClient> Client = MakeClient(Fake);
	const FString Url = TEXT("http://x/test");

	auto Send = [&](const FFlockHttpResponse& Response)
	{
		Fake->On(TEXT("test"), Response);
		Client->Get<FFlockGameVersionSchema>(Url, {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	};

	TestFalse(TEXT("a client nobody has sent through reads as online"), Client->IsLikelyOffline());

	Send(FFlockFakeTransport::Offline());
	TestTrue(TEXT("a connection failure latches offline"), Client->IsLikelyOffline());

	// The point of the whole rule: the server answering *at all* proves the network works, whatever it
	// thought of the request. A 500 has to clear the latch as firmly as a 200 would.
	Send(FFlockFakeTransport::Status(500, TEXT("")));
	TestFalse(TEXT("a 500 clears it — the server answered"), Client->IsLikelyOffline());

	Send(FFlockFakeTransport::Offline());
	TestTrue(TEXT("latched again"), Client->IsLikelyOffline());
	Send(FFlockFakeTransport::Status(401, TEXT("")));
	TestFalse(TEXT("a 401 clears it too"), Client->IsLikelyOffline());

	Send(FFlockFakeTransport::Ok(TEXT("{\"result\":{}}")));
	TestFalse(TEXT("and so does a success"), Client->IsLikelyOffline());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientTimeoutDoesNotLatchTest, "Flock.Http.Client.TimeoutDoesNotLatchOffline",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientTimeoutDoesNotLatchTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockHttpClient> Client = MakeClient(Fake);

	// A slow server is not a dead network, and the two mistakes are not symmetric: a false offline serves
	// stale cache without ever attempting the network, while a false online costs one attempt. So only a
	// genuine "couldn't reach it" latches.
	Fake->On(TEXT("test"), FFlockFakeTransport::Timeout());
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/test"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestFalse(TEXT("a timeout does not latch offline"), Client->IsLikelyOffline());

	// Nor does a cancellation — the caller stopped it, the network never said anything.
	FFlockHttpResponse Cancelled;
	Cancelled.Result = EFlockHttpResult::Cancelled;
	Fake->On(TEXT("test"), Cancelled);
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/test"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestFalse(TEXT("nor does a cancellation"), Client->IsLikelyOffline());

	// And a timeout must not *clear* a latch either — it carries no information in either direction.
	Fake->On(TEXT("test"), FFlockFakeTransport::Offline());
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/test"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	Fake->On(TEXT("test"), FFlockFakeTransport::Timeout());
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/test"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("a timeout leaves an existing latch alone"), Client->IsLikelyOffline());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockHttpClientOfflineLatchExpiresTest, "Flock.Http.Client.OfflineLatchExpires",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockHttpClientOfflineLatchExpiresTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
	const TSharedRef<FFlockHttpClient> Client = MakeClient(Fake);

	// Expiry is what makes the latch self-healing: without it, a device that went offline once and never
	// completed another request would serve cache forever, because only a completion can clear it.
	Client->SetOfflineLatchSecondsForTesting(0.05f);
	Fake->On(TEXT("test"), FFlockFakeTransport::Offline());
	Client->Get<FFlockGameVersionSchema>(TEXT("http://x/test"), {}, [](TFlockResult<FFlockGameVersionSchema>) {});
	TestTrue(TEXT("latched"), Client->IsLikelyOffline());

	FPlatformProcess::Sleep(0.1f);
	TestFalse(TEXT("the latch lapses so the next read re-tests the network for real"), Client->IsLikelyOffline());

	return true;
}

#endif // WITH_AUTOMATION_TESTS
