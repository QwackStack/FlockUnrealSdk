// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"
#include "Misc/FlockEngineCompat.h"
#include "Algo/AnyOf.h"

#if WITH_AUTOMATION_TESTS

#include "Auth/FlockAuthSession.h"
#include "Config/FlockConfig.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "FlockInitConfig.h"
#include "FlockSubsystem.h"
#include "Http/FlockErrorHints.h"
#include "Http/FlockHttpClient.h"
#include "Misc/Base64.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Multiplayer/FlockMultiplayerSession.h"
#include "Multiplayer/FlockMultiplayerSessions.h"
#include "Providers/FlockMultiplayerProvider.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Tests/Support/FlockFakeSessionServer.h"
#include "Tests/Support/FlockMemoryTokenStore.h"
#include "Tests/Support/FlockRecordingLogger.h"
#include "Tests/Support/FlockSessionTestListener.h"
#include "Tests/Support/FlockTestRetries.h"
#include "Tests/Support/FlockTestSdk.h"
#include "Tests/Support/FlockTestSpelling.h"
#include "Tests/Support/FlockTestSafeIndex.h"
#include "UObject/StrongObjectPtr.h"

namespace FlockSessionsTestHelpers
{
	using ERoute = FFlockFakeSessionServer::ERoute;

	const FString SessionPlayerA = TEXT("player-a");
	const FString SessionPlayerB = TEXT("player-b");
	const FString SessionPlayerC = TEXT("player-c");
	const FString SessionPlayerD = TEXT("player-d");

	/** A JWT naming PlayerId as its subject; the fake server reads the requester from it. */
	inline FString SessionJwt(const FString& PlayerId, int32 Variant = 0)
	{
		const int64 Exp = FDateTime::UtcNow().ToUnixTimestamp() + 3600 + Variant;
		FString Payload = FBase64::Encode(FString::Printf(TEXT("{\"sub\":\"%s\",\"exp\":%lld}"), *PlayerId, Exp));
		Payload.ReplaceInline(TEXT("+"), TEXT("-"));
		Payload.ReplaceInline(TEXT("/"), TEXT("_"));
		Payload.ReplaceInline(TEXT("="), TEXT(""));
		return FString::Printf(TEXT("h.%s.s"), *Payload);
	}

	/** What a session call answered; bAnswered stays false while its request is held. */
	template <typename T>
	struct TCallAnswer
	{
		bool bAnswered = false;
		TFlockResult<T> Result;

		bool Succeeded() const { return bAnswered && Result.bSuccess; }
		EFlockErrorType FailureType() const { return Result.Error.Type; }
		EFlockErrorCode FailureCode() const { return Result.Error.ErrorCode; }
		bool FailedWith(EFlockErrorCode Code) const { return bAnswered && !Result.bSuccess && Result.Error.ErrorCode == Code; }
	};
	using FSessionAnswer = TCallAnswer<UFlockMultiplayerSession*>;
	using FSessionAnswerRef = TSharedRef<FSessionAnswer>;

	template <typename T>
	TFunction<void(TFlockResult<T>)> Into(const TSharedRef<TCallAnswer<T>>& Answer)
	{
		return [Answer](TFlockResult<T> Result)
		{
			Answer->bAnswered = true;
			Answer->Result = Result;
		};
	}

	inline FSessionAnswerRef NewAnswer() { return MakeShared<FSessionAnswer>(); }

	inline FString PlayersOf(const UFlockMultiplayerSession* Session)
	{
		TArray<FString> Ids;
		if (Session != nullptr)
		{
			for (const FFlockMultiplayerSessionPlayer& Player : Session->GetPlayers())
			{
				Ids.Add(Player.PlayerId);
			}
		}
		return FString::Join(Ids, TEXT(","));
	}

	inline TSharedPtr<FJsonObject> SessionBodyOf(const FFlockHttpRequest& Request)
	{
		TSharedPtr<FJsonObject> Body;
		FJsonSerializer::Deserialize(TJsonReaderFactory<TCHAR>::Create(Request.JsonBody), Body);
		return Body;
	}

	inline TSharedRef<FJsonObject> DirectConnection(const FString& Address)
	{
		const TSharedRef<FJsonObject> Connection = MakeShared<FJsonObject>();
		Connection->SetStringField(TEXT("mode"), TEXT("direct"));
		Connection->SetStringField(TEXT("address"), Address);
		Connection->SetNumberField(TEXT("port"), 7777);
		return Connection;
	}

	/** The session stack as the provider builds it, over a fake session server, with time moved by hand. */
	struct FSessionsFixture
	{
		TSharedRef<double> Now = MakeShared<double>(1000.0);
		TSharedRef<FFlockFakeSessionServer> Server = MakeShared<FFlockFakeSessionServer>();
		TSharedRef<FFlockRecordingLogger> Log = MakeShared<FFlockRecordingLogger>();
		TSharedRef<FFlockHttpClient> Client;
		TSharedRef<FFlockAuthSession> Session;
		TSharedRef<FFlockMultiplayerProvider> Provider;
		TArray<TStrongObjectPtr<UFlockSessionTestListener>> Listeners;
		/** Every session a call answered with, kept past its end as a game would in a UPROPERTY, whenever the answer lands. */
		TSharedRef<TArray<TStrongObjectPtr<UFlockMultiplayerSession>>> Kept = MakeShared<TArray<TStrongObjectPtr<UFlockMultiplayerSession>>>();

		static FFlockRetryPolicy Retries(int32 MaxRetries)
		{
			FFlockRetryPolicy Policy;
			Policy.MaxRetries = MaxRetries;
			Policy.InitialDelaySeconds = 0.f;
			Policy.bUseJitter = false;
			return Policy;
		}

		explicit FSessionsFixture(int32 MaxRetries = 0)
			: Client(MakeShared<FFlockHttpClient>(Server, Log))
			, Session(MakeShared<FFlockAuthSession>(Client, MakeShared<FFlockMemoryTokenStore>(), Log, TEXT("http://x/v1"),
				TMap<FString, FString>{ { TEXT("X-Flock-API-Key"), TEXT("k") }, { TEXT("X-Game-Version-ID"), FFlockFakeSessionServer::GameBuild } }))
			, Provider(MakeShared<FFlockMultiplayerProvider>(Client, Retries(MaxRetries), Log, Session, TEXT("http://x/v1"), 0.0))
		{
			const TSharedRef<double> Clock = Now;
			Provider->GetRepeatingCalls().SetClockForTesting([Clock]() { return *Clock; }, []() { return 0.5; });
		}

		~FSessionsFixture()
		{
			Provider->Shutdown();
		}

		void SignIn(const FString& PlayerId, int32 Variant = 0)
		{
			FString Error;
			Session->SetTokens(SessionJwt(PlayerId, Variant), TEXT("r-1"), Error);
		}

		void SignOut() { Session->ClearTokens(); }

		/** One frame of the provider: a session of an ended sign-in ends, then the calls due are sent. */
		void Frame() { Provider->TickForTesting(); }

		/** Moves time on and runs a frame; a heartbeat due by then is sent, and answered unless held. */
		void Advance(double Seconds)
		{
			*Now += Seconds;
			Frame();
		}

		FFlockMultiplayerSessions& Sessions() { return Provider->GetSessionsForTesting(); }
		UFlockMultiplayerSession* Held() { return Sessions().GetHeld(); }

		FSessionAnswerRef Host(TOptional<int32> MaxPlayers = TOptional<int32>(), const FFlockCommandData& Data = FFlockCommandData(),
			bool bSameVersionOnly = true)
		{
			const FSessionAnswerRef Answer = NewAnswer();
			Provider->HostSession(MaxPlayers, Data, bSameVersionOnly, KeepingInto(Answer));
			return Answer;
		}

		FSessionAnswerRef HostWith(const FFlockMultiplayerSessionSettings& Settings)
		{
			const FSessionAnswerRef Answer = NewAnswer();
			Provider->HostSession(Settings, KeepingInto(Answer));
			return Answer;
		}

		FSessionAnswerRef QuickJoin(const FFlockMultiplayerSessionSettings& Settings)
		{
			const FSessionAnswerRef Answer = NewAnswer();
			Provider->QuickJoin(Settings, KeepingInto(Answer));
			return Answer;
		}

		FSessionAnswerRef JoinById(const FString& SessionId)
		{
			const FSessionAnswerRef Answer = NewAnswer();
			Provider->JoinSessionById(SessionId, KeepingInto(Answer));
			return Answer;
		}

		TSharedRef<TCallAnswer<FFlockMultiplayerSessionListPage>> Browse(const FString& Mode = FString(), const FString& Map = FString(), int32 Page = 1, int32 Limit = 20)
		{
			const TSharedRef<TCallAnswer<FFlockMultiplayerSessionListPage>> Answer = MakeShared<TCallAnswer<FFlockMultiplayerSessionListPage>>();
			Provider->BrowseSessions(Mode, Map, Page, Limit, Into(Answer));
			return Answer;
		}

		FSessionAnswerRef Update(UFlockMultiplayerSession* Of, const FFlockMultiplayerSessionSettings& Settings)
		{
			const FSessionAnswerRef A = NewAnswer();
			Of->Update(Settings, Into(A));
			return A;
		}

		FSessionAnswerRef Kick(UFlockMultiplayerSession* Of, const FString& PlayerId) { const FSessionAnswerRef A = NewAnswer(); Of->Kick(PlayerId, Into(A)); return A; }
		FSessionAnswerRef NewJoinCode(UFlockMultiplayerSession* Of) { const FSessionAnswerRef A = NewAnswer(); Of->NewJoinCode(Into(A)); return A; }

		FSessionAnswerRef FindReplacements(UFlockMultiplayerSession* Of, int32 Seconds = 0) { const FSessionAnswerRef A = NewAnswer(); Of->FindReplacementPlayers(Seconds, Into(A)); return A; }
		FSessionAnswerRef StopReplacements(UFlockMultiplayerSession* Of) { const FSessionAnswerRef A = NewAnswer(); Of->StopFindingReplacementPlayers(Into(A)); return A; }

		FSessionAnswerRef Join(const FString& Code)
		{
			const FSessionAnswerRef Answer = NewAnswer();
			Provider->JoinSession(Code, KeepingInto(Answer));
			return Answer;
		}

		FSessionAnswerRef Get(const FString& SessionId)
		{
			const FSessionAnswerRef Answer = NewAnswer();
			Provider->GetSession(SessionId, KeepingInto(Answer));
			return Answer;
		}

		FSessionAnswerRef GetMine()
		{
			const FSessionAnswerRef Answer = NewAnswer();
			Provider->GetMySession(KeepingInto(Answer));
			return Answer;
		}

		/** A session this test hosted and kept, or null with the test failed. */
		UFlockMultiplayerSession* Hosted(FAutomationTestBase& Test, TOptional<int32> MaxPlayers = TOptional<int32>(),
			const FFlockCommandData& Data = FFlockCommandData())
		{
			const FSessionAnswerRef Made = Host(MaxPlayers, Data);
			Test.TestTrue(TEXT("precondition: the session was hosted"), Made->Succeeded() && Made->Result.Value != nullptr);
			return Made->Result.Value;
		}

		/** A session this test joined by code and kept, or null with the test failed. */
		UFlockMultiplayerSession* Joined(FAutomationTestBase& Test, const FString& Code)
		{
			const FSessionAnswerRef Made = Join(Code);
			Test.TestTrue(TEXT("precondition: the session was joined"), Made->Succeeded() && Made->Result.Value != nullptr);
			return Made->Result.Value;
		}

		UFlockSessionTestListener* Listen(UFlockMultiplayerSession* Of)
		{
			UFlockSessionTestListener* Listener = NewObject<UFlockSessionTestListener>();
			Listeners.Emplace(Listener);
			if (Of != nullptr)
			{
				Listener->Listen(Of);
			}
			return Listener;
		}

		FSessionAnswerRef Leave(UFlockMultiplayerSession* Of) { const FSessionAnswerRef A = NewAnswer(); Of->Leave(Into(A)); return A; }
		FSessionAnswerRef End(UFlockMultiplayerSession* Of) { const FSessionAnswerRef A = NewAnswer(); Of->End(Into(A)); return A; }
		FSessionAnswerRef MakeHost(UFlockMultiplayerSession* Of, const FString& PlayerId)
		{
			const FSessionAnswerRef A = NewAnswer();
			Of->MakeHost(PlayerId, Into(A));
			return A;
		}
		FSessionAnswerRef Publish(UFlockMultiplayerSession* Of, const FString& Mode, const FFlockCommandData& Values = FFlockCommandData())
		{
			const FSessionAnswerRef A = NewAnswer();
			Of->PublishConnection(Mode, Values, Into(A));
			return A;
		}

	private:
		/** Records the answer and keeps its session the moment it lands, a held request's later answer included. */
		FFlockOnMultiplayerSession KeepingInto(const FSessionAnswerRef& Answer) const
		{
			const TSharedRef<TArray<TStrongObjectPtr<UFlockMultiplayerSession>>> KeptSessions = Kept;
			return [Answer, KeptSessions](TFlockResult<UFlockMultiplayerSession*> Result)
			{
				Answer->bAnswered = true;
				Answer->Result = Result;
				if (Result.Value != nullptr)
				{
					KeptSessions->Emplace(Result.Value);
				}
			};
		}
	};

	using FTokenAnswer = TCallAnswer<FFlockMultiplayerSessionJoinToken>;
	using FPlayerAnswer = TCallAnswer<FString>;
}

using namespace FlockSessionsTestHelpers;

#define FLOCK_SESSION_TEST(TestClass, Name) \
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(TestClass, "Flock.Multiplayer.Sessions." Name, \
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

// ---- getting a session ----

FLOCK_SESSION_TEST(FFlockSessionHostTest, "HostHoldsThePlayerAsHostAndOnlyPlayerAndSendsOnlyWhatWasGiven")
bool FFlockSessionHostTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	const FSessionAnswerRef Hosted = F.Host();
	if (!TestTrue(TEXT("hosted"), Hosted->Succeeded()) || !TestNotNull(TEXT("a session"), Hosted->Result.Value))
	{
		return false;
	}
	UFlockMultiplayerSession* Session = Hosted->Result.Value;
	TestEqualSensitive(TEXT("its only player is the player"), PlayersOf(Session), SessionPlayerA);
	TestTrue(TEXT("the player hosts it"), Session->IsHost());
	TestEqualSensitive(TEXT("the server's id"), Session->GetId(), FString(TEXT("01SESSION00000000000000001")));
	TestEqualSensitive(TEXT("the server's join code"), Session->GetJoinCode(), FString(TEXT("S10001")));
	TestEqual(TEXT("the server's own default size"), Session->GetMaxPlayers(), 8);
	TestFalse(TEXT("no connection before the host publishes"), Session->HasConnection());
	TestFalse(TEXT("not ended"), Session->HasEnded());
	TestTrue(TEXT("no end reason while it lasts"), Session->GetEndReason().IsEmpty());
	if (TestEqual(TEXT("one request"), F.Server->Requests.Num(), 1))
	{
		TestEqualSensitive(TEXT("nothing given, nothing sent"), FlockTestAt(F.Server->Requests, 0).JsonBody, FString(TEXT("{}")));
	}
	TestTrue(TEXT("held"), F.Held() == Session);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHostSendsTest, "HostSendsTheSizeAndDataAsGivenAndGetDataReadsThem")
bool FFlockSessionHostSendsTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this, 4, FFlockCommandData().Set(TEXT("Map"), TEXT("dust")).Set(TEXT("level"), 3));
	if (Session == nullptr)
	{
		return false;
	}
	const TSharedPtr<FJsonObject> Sent = SessionBodyOf(FlockTestAt(F.Server->Requests, 0));
	int32 SentSize = 0;
	const TSharedPtr<FJsonObject>* SentData = nullptr;
	TestTrue(TEXT("the size was sent"), Sent.IsValid() && Sent->TryGetNumberField(TEXT("max_players"), SentSize) && SentSize == 4);
	TestTrue(TEXT("the data was sent"), Sent.IsValid() && Sent->TryGetObjectField(TEXT("data"), SentData));
	if (SentData != nullptr)
	{
		TestTrue(TEXT("a data key is sent as written"), FlockTestSpelling::HasMemberSpelled(*SentData, TEXT("Map")));
	}
	TestFalse(TEXT("same version only is the server's default, so it is not sent"), Sent.IsValid() && Sent->HasField(TEXT("same_version_only")));
	TestEqual(TEXT("the size held"), Session->GetMaxPlayers(), 4);
	FString Map;
	TestTrue(TEXT("the data reads back"), Session->GetData().TryGetString(TEXT("Map"), Map));
	TestEqualSensitive(TEXT("as sent"), Map, FString(TEXT("dust")));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionJoinTest, "JoinByCodeShowsEveryPlayerLongestSeatedFirst")
bool FFlockSessionJoinTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.Server->Joins(Theirs, SessionPlayerC);
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Joined(*this, TEXT(" s10001 "));
	if (Session == nullptr)
	{
		return false;
	}
	TestEqualSensitive(TEXT("the host, the next, then the player"), PlayersOf(Session), FString(TEXT("player-b,player-c,player-a")));
	TestFalse(TEXT("the player does not host"), Session->IsHost());
	TestEqualSensitive(TEXT("the host"), Session->GetHostPlayerId(), SessionPlayerB);
	TestTrue(TEXT("held"), F.Held() == Session);
	TestEqual(TEXT("no read after the join: its answer is the whole session"), F.Server->Count(ERoute::Read), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionGetHeldTest, "GetSessionReturnsTheHeldObjectAndRefusesASessionNeverSeatedIn")
bool FFlockSessionGetHeldTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const FSessionAnswerRef Again = F.Get(Session->GetId());
	TestTrue(TEXT("read"), Again->Succeeded());
	TestTrue(TEXT("the same object"), Again->Result.Value == Session);

	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	const FSessionAnswerRef Other = F.Get(Theirs->Id);
	TestTrue(TEXT("a session never seated in is refused on its code"), Other->FailedWith(EFlockErrorCode::MultiplayerSessionNotFound));
	TestTrue(TEXT("the held one carries on"), F.Held() == Session && !Session->HasEnded());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionGetLeftTest, "GetSessionOfASessionThePlayerLeftComesBackEndedAndIsNotHeld")
bool FFlockSessionGetLeftTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.Server->Joins(Theirs, SessionPlayerA);
	F.Server->Leaves(Theirs, SessionPlayerA);
	F.SignIn(SessionPlayerA);
	const FSessionAnswerRef Read = F.Get(Theirs->Id);
	if (!TestTrue(TEXT("read"), Read->Succeeded() && Read->Result.Value != nullptr))
	{
		return false;
	}
	TestTrue(TEXT("handed back ended"), Read->Result.Value->HasEnded());
	TestEqualSensitive(TEXT("as left"), Read->Result.Value->GetEndReason(), FString(FlockMultiplayerSessionEndReasons::Left));
	TestNull(TEXT("not held"), F.Held());
	TestEqual(TEXT("no heartbeat starts for it"), F.Provider->GetRepeatingCalls().GetCallCountForTesting(), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionGetLeftWhileHoldingTest, "AReadOfASessionThePlayerLeftIsNotReadAgainForTheHeldSessionsAnswers")
bool FFlockSessionGetLeftWhileHoldingTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.Server->Joins(Theirs, SessionPlayerA);
	F.Server->Leaves(Theirs, SessionPlayerA);
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Mine = F.Hosted(*this);
	if (Mine == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Read);
	const FSessionAnswerRef Read = F.Get(Theirs->Id);
	// The held session's heartbeat is sent and answered while the past session's read is on its way.
	F.Advance(20.0);
	TestEqual(TEXT("precondition: the held session heartbeated"), F.Server->Count(ERoute::Heartbeat), 1);
	Answer->Release();
	if (!TestTrue(TEXT("read"), Read->Succeeded() && Read->Result.Value != nullptr))
	{
		return false;
	}
	TestEqual(TEXT("read once: the held session's answers say nothing about it"), F.Server->Count(ERoute::Read), 1);
	TestEqualSensitive(TEXT("handed back ended as left"), Read->Result.Value->GetEndReason(), FString(FlockMultiplayerSessionEndReasons::Left));
	TestTrue(TEXT("the held session is untouched"), F.Held() == Mine && !Mine->HasEnded());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHostAnotherTest, "HostingAnotherSessionEndsTheHeldOneAtOnceAsMovedToAnotherSession")
bool FFlockSessionHostAnotherTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* First = F.Hosted(*this);
	if (First == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(First);
	UFlockMultiplayerSession* Second = F.Hosted(*this);
	TestEqualSensitive(TEXT("the first ended once, at once"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::MovedToAnotherSession));
	TestTrue(TEXT("the second is held"), Second != nullptr && F.Held() == Second);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionJoinAnotherTest, "JoiningAnotherSessionEndsTheHeldOneAtOnceAsMovedToAnotherSession")
bool FFlockSessionJoinAnotherTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* First = F.Hosted(*this);
	if (First == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(First);
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	UFlockMultiplayerSession* Second = F.Joined(*this, Theirs->Code);
	TestEqualSensitive(TEXT("the first ended once, at once"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::MovedToAnotherSession));
	TestTrue(TEXT("the joined one is held"), Second != nullptr && F.Held() == Second);
	return true;
}

// ---- one writer: numbered readings and epochs ----

FLOCK_SESSION_TEST(FFlockSessionReadBeforeChangeTest, "AReadSentBeforeThisGamesChangeFinishedIsReadAgainAndChangesNothingBack")
bool FFlockSessionReadBeforeChangeTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> OldRead = F.Server->HoldNext(ERoute::Read);
	const FSessionAnswerRef Read = F.Get(Session->GetId());
	TestTrue(TEXT("the read is on its way, from before the publish"), OldRead->bArrived);
	TestTrue(TEXT("the publish finished"), F.Publish(Session, TEXT("direct"), FFlockCommandData().Set(TEXT("address"), TEXT("10.0.0.2")))->Succeeded());
	TestTrue(TEXT("precondition: the publish's answer shows the address"), Session->HasConnection());
	OldRead->Release();
	TestTrue(TEXT("the read answered"), Read->Succeeded());
	TestTrue(TEXT("the address is still there"), Session->HasConnection());
	TestEqual(TEXT("the overtaken read was sent again"), F.Server->Count(ERoute::Read), 2);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionOlderReadTest, "AnOlderReadLandingAfterANewerOneChangesNothing")
bool FFlockSessionOlderReadTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	const TSharedRef<FFlockFakePartyServer::FHeld> OldRead = F.Server->HoldNext(ERoute::Read);
	F.Get(Session->GetId());
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Get(Session->GetId());
	TestEqualSensitive(TEXT("the newer read showed B"), PlayersOf(Session), FString(TEXT("player-a,player-b")));
	OldRead->Release();
	TestEqualSensitive(TEXT("the older read did not take B away"), PlayersOf(Session), FString(TEXT("player-a,player-b")));
	TestEqual(TEXT("players changed once"), Listener->PlayersChanged, 1);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionKeepsChangingTest, "AReadOvertakenEveryTimeGivesUpAndSaysWhy")
bool FFlockSessionKeepsChangingTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	// Every read the call sends is held, and overtaken by a change finishing before it lands.
	TSharedRef<FFlockFakePartyServer::FHeld> Pending = F.Server->HoldNext(ERoute::Read);
	const FSessionAnswerRef Read = F.Get(Session->GetId());
	for (int32 Round = 1; Round <= FFlockMultiplayerSessions::MostReadsWhileTheSessionChanges; ++Round)
	{
		TestTrue(FString::Printf(TEXT("round %d: the change finished"), Round),
			F.Publish(Session, TEXT("direct"), FFlockCommandData().Set(TEXT("round"), Round))->Succeeded());
		const TSharedRef<FFlockFakePartyServer::FHeld> Next = F.Server->HoldNext(ERoute::Read);
		Pending->Release();
		Pending = Next;
	}
	TestTrue(TEXT("the call gave up"), Read->bAnswered && !Read->Result.bSuccess);
	TestTrue(TEXT("it says the session kept changing"), Read->Result.Error.Message.Contains(TEXT("kept changing")));
	TestEqual(TEXT("it read as many times as it may"), F.Server->Count(ERoute::Read), FFlockMultiplayerSessions::MostReadsWhileTheSessionChanges);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionPublishOrderTest, "TwoPublishesAnsweredOutOfOrderKeepTheNewerConnection")
bool FFlockSessionPublishOrderTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> First = F.Server->HoldNext(ERoute::Publish);
	F.Publish(Session, TEXT("direct"), FFlockCommandData().Set(TEXT("address"), TEXT("first")));
	F.Publish(Session, TEXT("direct"), FFlockCommandData().Set(TEXT("address"), TEXT("second")));
	First->Release();
	FString Address;
	Session->GetConnection().Values.TryGetString(TEXT("address"), Address);
	TestEqualSensitive(TEXT("the newer publish stays"), Address, FString(TEXT("second")));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionOlderChangeAnswerTest, "AChangeAnswerOlderThanAReadAlreadyTakenChangesNothing")
bool FFlockSessionOlderChangeAnswerTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Publish);
	F.Publish(Session, TEXT("direct"), FFlockCommandData().Set(TEXT("address"), TEXT("first")));
	// The host publishes again from another device, and this game reads it before the first answer lands.
	F.Server->Publishes(F.Server->Sessions[0], DirectConnection(TEXT("second")));
	F.Get(Session->GetId());
	Answer->Release();
	FString Address;
	Session->GetConnection().Values.TryGetString(TEXT("address"), Address);
	TestEqualSensitive(TEXT("the reading with the higher connection epoch stays"), Address, FString(TEXT("second")));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionOlderHostAnswerTest, "AChangeAnswerWithAnOlderHostEpochChangesNothing")
bool FFlockSessionOlderHostAnswerTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Publish);
	F.Publish(Session, TEXT("direct"));
	TestTrue(TEXT("A's publish is on its way, its answer showing A hosting"), Answer->bArrived);
	// Hosting moves to B on the server (the connection epoch stays), and this game reads it before the publish's answer lands.
	F.Server->MakesHost(F.Server->Sessions[0], SessionPlayerB);
	F.Get(Session->GetId());
	TestEqualSensitive(TEXT("precondition: B hosts"), Session->GetHostPlayerId(), SessionPlayerB);
	Answer->Release();
	TestEqualSensitive(TEXT("the older answer did not put A back as host"), Session->GetHostPlayerId(), SessionPlayerB);
	TestFalse(TEXT("nor the address the hand-over cleared"), Session->HasConnection());
	return true;
}

// ---- events ----

FLOCK_SESSION_TEST(FFlockSessionEventsTest, "EventsSeeTheSessionAlreadyUpdated")
bool FFlockSessionEventsTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	TestTrue(TEXT("published"), F.Publish(Session, TEXT("direct"), FFlockCommandData().Set(TEXT("address"), TEXT("10.0.0.2")))->Succeeded());
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Server->MakesHost(F.Server->Sessions[0], SessionPlayerB);
	TestTrue(TEXT("read"), F.Get(Session->GetId())->Succeeded());
	TestTrue(TEXT("players changed, seen with two"), Listener->PlayersSeen.Num() == 1 && Listener->PlayersSeen[0] == 2);
	TestTrue(TEXT("host changed, seen with B hosting"), Listener->HostsSeen.Num() == 1 && Listener->HostsSeen[0] == SessionPlayerB);
	TestTrue(TEXT("connection changed, seen cleared"), Listener->ConnectionSeen.Num() == 1 && !Listener->ConnectionSeen[0]);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionEventsAfterHeartbeatTest, "EventsSeeTheHeartbeatAlreadyFollowingTheReading")
bool FFlockSessionEventsAfterHeartbeatTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	double IntervalSeen = 0.0;
	FFlockMultiplayerSessions& Sessions = F.Sessions();
	Listener->AlsoInHandler = [&Sessions, &IntervalSeen]()
	{
		IntervalSeen = Sessions.GetHeartbeatForTesting().IsValid() ? Sessions.GetHeartbeatForTesting()->GetIntervalSeconds() : 0.0;
	};
	// One reading brings a new player and a new interval together.
	F.Server->HeartbeatSeconds = 8;
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Get(Session->GetId());
	TestEqual(TEXT("players changed"), Listener->PlayersChanged, 1);
	TestEqual(TEXT("inside the handler the heartbeat already follows the reading's interval"), IntervalSeen, 8.0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionPlayerReplacedTest, "APlayerReplacedByAnotherRaisesPlayersChanged")
bool FFlockSessionPlayerReplacedTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Get(Session->GetId());
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Server->Leaves(F.Server->Sessions[0], SessionPlayerB);
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerC);
	F.Get(Session->GetId());
	TestEqualSensitive(TEXT("C is seen in B's place"), PlayersOf(Session), FString(TEXT("player-a,player-c")));
	TestEqual(TEXT("players changed, though the count did not"), Listener->PlayersChanged, 1);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHostEpochTest, "HostChangedFollowsTheHostEpochEvenWhenHostingCameBack")
bool FFlockSessionHostEpochTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Server->MakesHost(F.Server->Sessions[0], SessionPlayerB);
	F.Server->MakesHost(F.Server->Sessions[0], SessionPlayerA);
	F.Get(Session->GetId());
	TestEqual(TEXT("host changed once, though the same player hosts"), Listener->HostChanged, 1);
	TestTrue(TEXT("the player hosts again"), Session->IsHost());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionConnectionEpochTest, "ConnectionChangedFollowsTheConnectionEpochEvenWithTheSameValues")
bool FFlockSessionConnectionEpochTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	const FFlockCommandData Values = FFlockCommandData().Set(TEXT("address"), TEXT("10.0.0.2"));
	F.Publish(Session, TEXT("direct"), Values);
	F.Publish(Session, TEXT("direct"), Values);
	TestEqual(TEXT("raised for each publish"), Listener->ConnectionChanged, 2);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionQuietReadTest, "AReadingThatChangesNothingRaisesNothing")
bool FFlockSessionQuietReadTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Get(Session->GetId());
	F.Advance(20.0);
	TestEqual(TEXT("precondition: a heartbeat was taken too"), F.Server->Count(ERoute::Heartbeat), 1);
	TestEqual(TEXT("nothing raised"), Listener->PlayersChanged + Listener->HostChanged + Listener->ConnectionChanged + Listener->Ended.Num(), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHostChangeClearsTest, "AHostChangeClearsTheConnectionAndRaisesConnectionChanged")
bool FFlockSessionHostChangeClearsTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.Server->Publishes(Theirs, DirectConnection(TEXT("10.0.0.9")));
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Joined(*this, Theirs->Code);
	if (Session == nullptr)
	{
		return false;
	}
	TestTrue(TEXT("precondition: the player sees the host's address"), Session->HasConnection());
	TestEqualSensitive(TEXT("its mode"), Session->GetConnection().Mode, FString(TEXT("direct")));
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Server->Leaves(Theirs, SessionPlayerB);
	F.Get(Session->GetId());
	TestTrue(TEXT("the player hosts now"), Session->IsHost());
	TestFalse(TEXT("the old host's address is gone"), Session->HasConnection());
	TestTrue(TEXT("and the connection's mode with it"), Session->GetConnection().Mode.IsEmpty());
	TestEqual(TEXT("connection changed for it"), Listener->ConnectionChanged, 1);
	return true;
}

// ---- calls on a session ----

FLOCK_SESSION_TEST(FFlockSessionPublishTest, "PublishConnectionSendsTheModeWithItsValuesAndRefusesWhatIsNotAllowed")
bool FFlockSessionPublishTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const FSessionAnswerRef Published = F.Publish(Session, TEXT("direct"),
		FFlockCommandData().Set(TEXT("Address"), TEXT("10.0.0.2")).Set(TEXT("port"), 7777).Set(TEXT("mode"), TEXT("ignored")));
	TestTrue(TEXT("published"), Published->Succeeded());
	const TSharedPtr<FJsonObject> Sent = SessionBodyOf(F.Server->RequestsTo(ERoute::Publish)[0]);
	const TSharedPtr<FJsonObject>* Connection = nullptr;
	if (TestTrue(TEXT("connection_info was sent"), Sent.IsValid() && Sent->TryGetObjectField(TEXT("connection_info"), Connection)))
	{
		FString Mode;
		(*Connection)->TryGetStringField(TEXT("mode"), Mode);
		TestEqualSensitive(TEXT("the mode given goes with the values"), Mode, FString(TEXT("direct")));
		TestTrue(TEXT("a value's key as written"), FlockTestSpelling::HasMemberSpelled(*Connection, TEXT("Address")));
	}
	TestTrue(TEXT("the session has the connection"), Session->HasConnection());
	TestEqualSensitive(TEXT("its mode"), Session->GetConnection().Mode, FString(TEXT("direct")));
	FString Address;
	TestTrue(TEXT("its values"), Session->GetConnection().Values.TryGetString(TEXT("Address"), Address) && Address == TEXT("10.0.0.2"));

	const int32 Sent0 = F.Server->Count(ERoute::Publish);
	TestEqual(TEXT("an empty mode is refused"), F.Publish(Session, FString())->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("and sends nothing"), F.Server->Count(ERoute::Publish), Sent0);
	const FSessionAnswerRef TooLong = F.Publish(Session, FString::ChrN(33, TEXT('m')));
	TestEqual(TEXT("a mode over 32 characters is the server's refusal"), TooLong->FailureType(), EFlockErrorType::Validation);
	TestFalse(TEXT("which ends nothing"), Session->HasEnded());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionNotHostTest, "ANotHostRefusalEndsNothingAndReadsNothing")
bool FFlockSessionNotHostTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Joined(*this, Theirs->Code);
	if (Session == nullptr)
	{
		return false;
	}
	TestTrue(TEXT("publish refused on its code"), F.Publish(Session, TEXT("direct"))->FailedWith(EFlockErrorCode::MultiplayerNotHost));
	TestTrue(TEXT("end refused on its code"), F.End(Session)->FailedWith(EFlockErrorCode::MultiplayerNotHost));
	TestTrue(TEXT("make host refused on its code"), F.MakeHost(Session, SessionPlayerB)->FailedWith(EFlockErrorCode::MultiplayerNotHost));
	TestFalse(TEXT("nothing ended"), Session->HasEnded());
	TestEqual(TEXT("not read to learn why: the player is still seated"), F.Server->Count(ERoute::Read), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionMakeHostTest, "MakeHostHandsHostingOverAndTheServersRefusalsKeepTheirCodes")
bool FFlockSessionMakeHostTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	TestTrue(TEXT("a player not in the session is refused on its code"),
		F.MakeHost(Session, SessionPlayerD)->FailedWith(EFlockErrorCode::MultiplayerTargetNotAParticipant));
	TestEqual(TEXT("an empty player id is refused"), F.MakeHost(Session, FString())->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("both sent at most the server's one"), F.Server->Count(ERoute::MakeHost), 1);
	F.Publish(Session, TEXT("direct"));
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	UFlockSessionTestListener* Listener = F.Listen(Session);
	TestTrue(TEXT("handed over"), F.MakeHost(Session, SessionPlayerB)->Succeeded());
	TestFalse(TEXT("the player no longer hosts"), Session->IsHost());
	TestFalse(TEXT("the old address is cleared"), Session->HasConnection());
	TestEqual(TEXT("host changed"), Listener->HostChanged, 1);
	TestEqual(TEXT("connection changed"), Listener->ConnectionChanged, 1);
	TestTrue(TEXT("a second hand-over is refused on its code"), F.MakeHost(Session, SessionPlayerB)->FailedWith(EFlockErrorCode::MultiplayerNotHost));
	TestFalse(TEXT("nothing ended"), Session->HasEnded());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionJoinTokensTest, "JoinTokensAMemberAsksTheHostVerifiesAndAWrongOneIsRefused")
bool FFlockSessionJoinTokensTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	const TSharedRef<FTokenAnswer> Token = MakeShared<FTokenAnswer>();
	Session->RequestJoinToken(Into(Token));
	TestTrue(TEXT("a token"), Token->Succeeded() && !Token->Result.Value.Token.IsEmpty());
	TestEqual(TEXT("good for 60 s"), Token->Result.Value.ExpiresInSeconds, 60);

	const TSharedRef<FPlayerAnswer> Verified = MakeShared<FPlayerAnswer>();
	Session->VerifyJoinToken(F.Server->MintsJoinToken(F.Server->Sessions[0], SessionPlayerB), Into(Verified));
	TestTrue(TEXT("the host verifies B's token"), Verified->Succeeded());
	TestEqualSensitive(TEXT("and learns it is B"), Verified->Result.Value, SessionPlayerB);

	const TSharedRef<FPlayerAnswer> Wrong = MakeShared<FPlayerAnswer>();
	Session->VerifyJoinToken(TEXT("token-made-up"), Into(Wrong));
	TestTrue(TEXT("a wrong token is refused on its code"), Wrong->FailedWith(EFlockErrorCode::MultiplayerInvalidJoinToken));
	const TSharedRef<FPlayerAnswer> Empty = MakeShared<FPlayerAnswer>();
	const int32 Before = F.Server->Count(ERoute::Verify);
	Session->VerifyJoinToken(FString(), Into(Empty));
	TestEqual(TEXT("an empty token is refused"), Empty->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("without a request"), F.Server->Count(ERoute::Verify), Before);

	TestTrue(TEXT("handed over"), F.MakeHost(Session, SessionPlayerB)->Succeeded());
	const TSharedRef<FPlayerAnswer> NotHost = MakeShared<FPlayerAnswer>();
	Session->VerifyJoinToken(TEXT("token-anything"), Into(NotHost));
	TestTrue(TEXT("a player who no longer hosts cannot verify"), NotHost->FailedWith(EFlockErrorCode::MultiplayerNotHost));
	TestFalse(TEXT("nothing ended"), Session->HasEnded());
	return true;
}

// ---- ending ----

FLOCK_SESSION_TEST(FFlockSessionLeaveTest, "LeavingEndsAsLeftOnceAndLaterCallsAreRefusedWithoutARequest")
bool FFlockSessionLeaveTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	UFlockSessionTestListener* Listener = F.Listen(Session);
	TestTrue(TEXT("left"), F.Leave(Session)->Succeeded());
	TestEqualSensitive(TEXT("ended once, as left"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::Left));
	TestTrue(TEXT("the handler found it over"), Listener->EndedSawSessionOver.Num() == 1 && Listener->EndedSawSessionOver[0]);
	TestNull(TEXT("nothing held"), F.Held());
	const int32 Sent = F.Server->Requests.Num();
	TestEqual(TEXT("a publish afterwards is refused"), F.Publish(Session, TEXT("direct"))->FailureType(), EFlockErrorType::Validation);
	const TSharedRef<FTokenAnswer> Token = MakeShared<FTokenAnswer>();
	Session->RequestJoinToken(Into(Token));
	TestEqual(TEXT("a token afterwards is refused"), Token->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("a second leave is refused"), F.Leave(Session)->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("and none of them sent anything"), F.Server->Requests.Num(), Sent);
	TestTrue(TEXT("the server passed hosting on"), F.Server->Sessions[0]->HostId == SessionPlayerB);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionLeaveAlreadyOutTest, "LeavingWhenTheServerSaysThePlayerIsAlreadyOutStillEndsAsLeft")
bool FFlockSessionLeaveAlreadyOutTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Server->Leaves(F.Server->Sessions[0], SessionPlayerA);
	UFlockSessionTestListener* Listener = F.Listen(Session);
	const FSessionAnswerRef Left = F.Leave(Session);
	TestTrue(TEXT("the leave counts"), Left->Succeeded());
	TestEqualSensitive(TEXT("ended as left"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::Left));
	TestEqual(TEXT("not logged as a failed call (the HTTP trace notes every 4xx as a warning)"), F.Log->Errors.Num(), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionLeaveRefusedTest, "ALeaveTheServerRefusesForAnotherReasonKeepsTheSession")
bool FFlockSessionLeaveRefusedTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->AnswerNext(ERoute::Leave, FFlockFakeSessionServer::Refused(400, TEXT("request.validation_failed")));
	TestFalse(TEXT("the leave failed"), F.Leave(Session)->Succeeded());
	TestFalse(TEXT("the session carries on"), Session->HasEnded());
	// The leave's own flag is put back: a later reading that finds the player out is not taken for this game's leave.
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Server->Drops(F.Server->Sessions[0], SessionPlayerA);
	F.Get(Session->GetId());
	TestEqualSensitive(TEXT("a later drop reads as dropped"), Session->GetEndReason(), FString(FlockMultiplayerSessionEndReasons::Dropped));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionLeaveOfAnotherTest, "ALeaveOnItsWayForOneSessionLeavesAnotherSessionsEndAsTheServerGivesIt")
bool FFlockSessionLeaveOfAnotherTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* First = F.Hosted(*this);
	if (First == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Leave);
	F.Leave(First);
	TestTrue(TEXT("precondition: the leave of the first is on its way"), Answer->bArrived && !Answer->bDelivered);
	UFlockMultiplayerSession* Second = F.Hosted(*this);
	if (Second == nullptr)
	{
		return false;
	}
	// The second session expires on the server while the first's leave is still on its way, and this game reads it.
	F.Server->Ends(F.Server->Sessions[1], TEXT("expired"));
	F.Get(Second->GetId());
	TestEqualSensitive(TEXT("the second ends with the server's reason, not as the first's leave"), Second->GetEndReason(), FString(TEXT("expired")));
	Answer->Release();
	TestEqualSensitive(TEXT("the first stays as it ended"), First->GetEndReason(), FString(FlockMultiplayerSessionEndReasons::MovedToAnotherSession));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionEarlierLeaveAnsweredTest, "ALeaveAnsweredForAnEarlierSessionKeepsTheNewerLeaveThisGames")
bool FFlockSessionEarlierLeaveAnsweredTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* First = F.Hosted(*this);
	if (First == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> FirstLeave = F.Server->HoldNext(ERoute::Leave);
	F.Leave(First);
	UFlockMultiplayerSession* Second = F.Hosted(*this);
	if (Second == nullptr)
	{
		return false;
	}
	// The second is left too, alone, which closes it as host_left on the server.
	const TSharedRef<FFlockFakePartyServer::FHeld> SecondLeave = F.Server->HoldNext(ERoute::Leave);
	F.Leave(Second);
	TestTrue(TEXT("precondition: both leaves are on their way"), FirstLeave->bArrived && SecondLeave->bArrived && !SecondLeave->bDelivered);
	FirstLeave->Release();
	F.Get(Second->GetId());
	TestEqualSensitive(TEXT("the first leave's answer did not forget the second: the game's own leave is left"), Second->GetEndReason(),
		FString(FlockMultiplayerSessionEndReasons::Left));
	SecondLeave->Release();
	TestEqualSensitive(TEXT("and stays so"), Second->GetEndReason(), FString(FlockMultiplayerSessionEndReasons::Left));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionReadBeforeLeavingTest, "AReadSentBeforeLeavingDoesNotBringTheSessionBack")
bool FFlockSessionReadBeforeLeavingTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Read);
	const FSessionAnswerRef Read = F.Get(Session->GetId());
	TestTrue(TEXT("precondition: the read was answered while A was seated"), Answer->bArrived && !Answer->bDelivered);
	TestTrue(TEXT("left"), F.Leave(Session)->Succeeded());
	Answer->Release();
	if (!TestTrue(TEXT("the read finished"), Read->Succeeded() && Read->Result.Value != nullptr))
	{
		return false;
	}
	TestNull(TEXT("the older read did not take the session back up"), F.Held());
	TestTrue(TEXT("what it handed back has ended"), Read->Result.Value->HasEnded());
	TestFalse(TEXT("no heartbeat runs for it"), F.Sessions().GetHeartbeatForTesting().IsValid());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHostLeavesAloneTest, "TheHostLeavingAloneEndsAsLeftNotAsHostLeft")
bool FFlockSessionHostLeavesAloneTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	TestTrue(TEXT("left"), F.Leave(Session)->Succeeded());
	TestEqualSensitive(TEXT("precondition: the server closed it as host_left"), F.Server->Sessions[0]->EndedReason, FString(TEXT("host_left")));
	TestEqualSensitive(TEXT("the game's own leave is left"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::Left));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionEndTest, "EndingEndsAsEndedByHost")
bool FFlockSessionEndTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	TestTrue(TEXT("ended"), F.End(Session)->Succeeded());
	TestEqualSensitive(TEXT("as ended by host, once"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::EndedByHost));
	TestNull(TEXT("nothing held"), F.Held());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionOverTest, "ACallThatFindsTheSessionOverReadsWhyAndEndsWithTheServersReason")
bool FFlockSessionOverTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Joined(*this, Theirs->Code);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Server->Ends(Theirs, TEXT("expired"));
	const TSharedRef<FTokenAnswer> Token = MakeShared<FTokenAnswer>();
	Session->RequestJoinToken(Into(Token));
	TestTrue(TEXT("the call fails on its code"), Token->FailedWith(EFlockErrorCode::MultiplayerSessionNotFound));
	TestEqual(TEXT("the session was read once to learn why"), F.Server->Count(ERoute::Read), 1);
	TestEqualSensitive(TEXT("ended with the server's reason, before the call was answered"), Listener->EndedAs(), FString(TEXT("expired")));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionDroppedTest, "ACallThatFindsThePlayerDroppedEndsAsDropped")
bool FFlockSessionDroppedTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Server->Drops(F.Server->Sessions[0], SessionPlayerA);
	UFlockSessionTestListener* Listener = F.Listen(Session);
	TestTrue(TEXT("the publish fails on its code"), F.Publish(Session, TEXT("direct"))->FailedWith(EFlockErrorCode::MultiplayerSessionNotFound));
	TestEqualSensitive(TEXT("ended as dropped"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::Dropped));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionUnreadableTest, "ACallWhoseSessionCannotBeReadAgainEndsAsDropped")
bool FFlockSessionUnreadableTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Server->AnswerNext(ERoute::JoinToken, FFlockFakeSessionServer::Refused(404, TEXT("multiplayer.session_not_found")));
	F.Server->AnswerNext(ERoute::Read, FFlockFakeSessionServer::Refused(404, TEXT("multiplayer.session_not_found")));
	const TSharedRef<FTokenAnswer> Token = MakeShared<FTokenAnswer>();
	Session->RequestJoinToken(Into(Token));
	TestTrue(TEXT("the call fails on its code"), Token->FailedWith(EFlockErrorCode::MultiplayerSessionNotFound));
	TestEqualSensitive(TEXT("ended as dropped"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::Dropped));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionEndedHandlerTest, "AnEndHandlerThatCallsBackInFindsTheSessionOver")
bool FFlockSessionEndedHandlerTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	UFlockMultiplayerSession* HeldInHandler = Session;
	FSessionAnswerRef LeaveInHandler = NewAnswer();
	Listener->AlsoInHandler = [&]()
	{
		HeldInHandler = F.Held();
		Session->Leave(Into(LeaveInHandler));
	};
	F.End(Session);
	TestEqualSensitive(TEXT("ended once"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::EndedByHost));
	TestTrue(TEXT("the handler found it over"), Listener->EndedSawSessionOver.Num() == 1 && Listener->EndedSawSessionOver[0]);
	TestNull(TEXT("the handler found nothing held"), HeldInHandler);
	TestEqual(TEXT("a call from the handler is refused"), LeaveInHandler->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("and sends nothing"), F.Server->Count(ERoute::Leave), 0);
	return true;
}

// ---- sign-in ----

FLOCK_SESSION_TEST(FFlockSessionSignOutTest, "SignOutEndsTheSessionAtOnceRaisesEndedOnTheNextFrameAndRefusesItsCalls")
bool FFlockSessionSignOutTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.SignOut();
	TestTrue(TEXT("ended in the same frame as the sign-out"), Session->HasEnded());
	TestEqualSensitive(TEXT("as signed out"), Session->GetEndReason(), FString(FlockMultiplayerSessionEndReasons::SignedOut));
	TestEqual(TEXT("not raised before the next frame"), Listener->Ended.Num(), 0);
	TestEqual(TEXT("a call on it is refused"), F.Publish(Session, TEXT("direct"))->FailureType(), EFlockErrorType::Validation);
	F.Frame();
	TestEqualSensitive(TEXT("raised once on the next frame"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::SignedOut));
	F.Advance(20.0);
	F.Advance(20.0);
	TestEqualSensitive(TEXT("still once"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::SignedOut));
	TestEqual(TEXT("no heartbeat after the sign-out"), F.Server->Count(ERoute::Heartbeat), 0);
	TestEqual(TEXT("the refused publish sent nothing"), F.Server->Count(ERoute::Publish), 0);
	TestNull(TEXT("nothing held"), F.Held());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionSwitchThenMineTest, "APlayerSwitchThenGettingMySessionEndsTheOldPlayersSessionAsSignedOut")
bool FFlockSessionSwitchThenMineTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	// PlayerB signs in with no sign-out between, and asks in the same frame, before the frame check runs.
	F.SignIn(SessionPlayerB);
	const FSessionAnswerRef Mine = F.GetMine();
	TestTrue(TEXT("B is seated nowhere"), Mine->Succeeded() && Mine->Result.Value == nullptr);
	TestEqualSensitive(TEXT("A's session ended as signed out"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::SignedOut));
	TestEqual(TEXT("and was not read for B"), F.Server->Count(ERoute::Read), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionLeaveAfterSwitchTest, "ALeaveAnsweredAfterTheSignInEndedEndsTheSessionAsSignedOut")
bool FFlockSessionLeaveAfterSwitchTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Leave);
	F.Leave(Session);
	TestTrue(TEXT("A's leave is on its way"), Answer->bArrived);
	// PlayerB signs in, and PlayerA's leave lands before the frame check runs.
	F.SignIn(SessionPlayerB);
	Answer->Release();
	F.Frame();
	TestEqualSensitive(TEXT("ended once, with the reason it already read as"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::SignedOut));
	TestEqualSensitive(TEXT("signed out"), Session->GetEndReason(), FString(FlockMultiplayerSessionEndReasons::SignedOut));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionAlreadyOutAfterSwitchTest, "ALeaveRefusedAsAlreadyOutAfterTheSignInEndedEndsTheSessionAsSignedOut")
bool FFlockSessionAlreadyOutAfterSwitchTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Server->Leaves(F.Server->Sessions[0], SessionPlayerA);
	UFlockSessionTestListener* Listener = F.Listen(Session);
	const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Leave);
	F.Leave(Session);
	TestTrue(TEXT("A's leave is on its way, to be answered \"not a participant\""), Answer->bArrived);
	F.SignIn(SessionPlayerC);
	Answer->Release();
	F.Frame();
	TestEqualSensitive(TEXT("ended once, as signed out"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::SignedOut));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionSwitchSameSessionTest, "APlayerSwitchThenReadingTheSameSessionGivesTheNewPlayerItsOwnObject")
bool FFlockSessionSwitchSameSessionTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* OfA = F.Hosted(*this);
	if (OfA == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	UFlockSessionTestListener* Listener = F.Listen(OfA);
	// PlayerB signs in with no sign-out between, and reads the same session in the same frame, before the frame check runs.
	F.SignIn(SessionPlayerB);
	const FSessionAnswerRef SeenByB = F.Get(OfA->GetId());
	UFlockMultiplayerSession* OfB = SeenByB->Result.Value;
	if (!TestTrue(TEXT("B read it"), SeenByB->Succeeded() && OfB != nullptr))
	{
		return false;
	}
	TestTrue(TEXT("B gets an object of its own"), OfB != OfA);
	TestFalse(TEXT("which knows B does not host"), OfB->IsHost());
	TestEqualSensitive(TEXT("A's ended as signed out"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::SignedOut));
	TestTrue(TEXT("B's is held"), F.Held() == OfB);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionLateChangeReadTest, "ALateChangeAnswerFromTheLastSignInDoesNotSendTheNewPlayersReadAgain")
bool FFlockSessionLateChangeReadTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> Publish = F.Server->HoldNext(ERoute::Publish);
	F.Publish(Session, TEXT("direct"));
	TestTrue(TEXT("A's publish is on its way"), Publish->bArrived);

	F.SignIn(SessionPlayerD);
	F.Server->HostedBy(SessionPlayerD);
	const TSharedRef<FFlockFakePartyServer::FHeld> Read = F.Server->HoldNext(ERoute::Current);
	const FSessionAnswerRef Mine = F.GetMine();
	TestTrue(TEXT("D's read is on its way"), Read->bArrived);
	Publish->Release();
	Read->Release();
	TestTrue(TEXT("D's read was taken"), Mine->Succeeded() && Mine->Result.Value != nullptr);
	TestEqual(TEXT("A's answer did not send D's read again"), F.Server->Count(ERoute::Current), 1);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionLateChangeAloneTest, "ALateChangeAnswerFromTheLastSignInLeavesTheNewPlayersSessionAlone")
bool FFlockSessionLateChangeAloneTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* OfA = F.Hosted(*this);
	if (OfA == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	const TSharedRef<FFlockFakePartyServer::FHeld> Publish = F.Server->HoldNext(ERoute::Publish);
	F.Publish(OfA, TEXT("direct"));
	TestTrue(TEXT("A's publish is on its way, its answer showing A and B"), Publish->bArrived);

	// B signs in on this device; C joins the same session, and B reads it.
	F.SignIn(SessionPlayerB);
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerC);
	const FSessionAnswerRef SeenByB = F.Get(OfA->GetId());
	UFlockMultiplayerSession* OfB = SeenByB->Result.Value;
	if (!TestTrue(TEXT("B read the session"), SeenByB->Succeeded() && OfB != nullptr))
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(OfB);
	Publish->Release();
	TestEqualSensitive(TEXT("an answer A asked for changes nothing for B"), PlayersOf(OfB), FString(TEXT("player-a,player-b,player-c")));
	TestEqual(TEXT("nothing raised on B's"), Listener->PlayersChanged + Listener->HostChanged + Listener->ConnectionChanged + Listener->Ended.Num(), 0);
	TestTrue(TEXT("B's session is held"), F.Held() == OfB);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionSignInEndedOnTheWayTest, "ACallWhoseSignInEndedOnTheWayIsCancelledAndHoldsNothing")
bool FFlockSessionSignInEndedOnTheWayTest::RunTest(const FString& Parameters)
{
	{
		FSessionsFixture F;
		F.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Host);
		const FSessionAnswerRef Hosted = F.Host();
		F.SignOut();
		Answer->Release();
		TestEqual(TEXT("host: cancelled"), Hosted->FailureType(), EFlockErrorType::Cancelled);
		TestNull(TEXT("host: nothing held"), F.Held());
	}
	{
		FSessionsFixture F;
		const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
		F.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Join);
		const FSessionAnswerRef Joined = F.Join(Theirs->Code);
		F.SignIn(SessionPlayerC);
		Answer->Release();
		TestEqual(TEXT("join: cancelled"), Joined->FailureType(), EFlockErrorType::Cancelled);
		TestNull(TEXT("join: nothing held"), F.Held());
	}
	{
		FSessionsFixture F;
		const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
		F.Server->Joins(Theirs, SessionPlayerA);
		F.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Read);
		const FSessionAnswerRef Read = F.Get(Theirs->Id);
		F.SignOut();
		Answer->Release();
		TestEqual(TEXT("get: cancelled"), Read->FailureType(), EFlockErrorType::Cancelled);
		TestNull(TEXT("get: nothing held"), F.Held());
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionRetryAfterSwitchTest, "ARetryAfterAPlayerSwitchIsNotSentAsTheNewPlayer")
bool FFlockSessionRetryAfterSwitchTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F(/*MaxRetries*/ 1);
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.SignIn(SessionPlayerA);
	F.Server->AnswerNext(ERoute::Join, FFlockFakeSessionServer::Refused(429, TEXT("request.rate_limited")));
	const TSharedRef<FFlockFakePartyServer::FHeld> FirstTry = F.Server->HoldNext(ERoute::Join);
	const FSessionAnswerRef Joined = F.Join(Theirs->Code);
	TestTrue(TEXT("the join's first try is on its way"), FirstTry->bArrived);
	F.SignIn(SessionPlayerD);
	FirstTry->Release();
	FlockTestRetries::Pump();
	TestEqual(TEXT("a request whose sign-in ended is cancelled"), Joined->FailureType(), EFlockErrorType::Cancelled);
	TestEqual(TEXT("the retry did not go out as the new player"), F.Server->Count(ERoute::Join), 1);
	TestFalse(TEXT("D was never seated"), Theirs->IsSeated(SessionPlayerD));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionRetryControlTest, "AJoinRefusedForALimitIsTriedAgainForTheSameSignIn")
bool FFlockSessionRetryControlTest::RunTest(const FString& Parameters)
{
	// The control for the switch test above: with no switch the same 429 is tried again.
	FSessionsFixture F(/*MaxRetries*/ 1);
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.SignIn(SessionPlayerA);
	F.Server->AnswerNext(ERoute::Join, FFlockFakeSessionServer::Refused(429, TEXT("request.rate_limited")));
	const FSessionAnswerRef Joined = F.Join(Theirs->Code);
	FlockTestRetries::Pump();
	TestTrue(TEXT("joined on the second try"), Joined->Succeeded());
	TestEqual(TEXT("sent twice"), F.Server->Count(ERoute::Join), 2);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionSignedOutTest, "SignedOutAndEmptyInputsAreRefusedWithoutARequest")
bool FFlockSessionSignedOutTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FSessionAnswerRef SignedOut = F.Host();
	TestEqual(TEXT("host refused"), SignedOut->FailureType(), EFlockErrorType::Auth);
	TestTrue(TEXT("saying nobody is signed in"), SignedOut->Result.Error.Message.Contains(TEXT("No player is signed in")));
	TestEqual(TEXT("join refused"), F.Join(TEXT("S10001"))->FailureType(), EFlockErrorType::Auth);
	TestEqual(TEXT("get refused"), F.Get(TEXT("01SESSION"))->FailureType(), EFlockErrorType::Auth);
	TestEqual(TEXT("get mine refused"), F.GetMine()->FailureType(), EFlockErrorType::Auth);
	F.SignIn(SessionPlayerA);
	TestEqual(TEXT("an empty join code is refused"), F.Join(FString())->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("an empty session id is refused"), F.Get(FString())->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("no request"), F.Server->Requests.Num(), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionNoPlayerIdTest, "ASignInThatNamesNoPlayerIsRefusedWithoutARequest")
bool FFlockSessionNoPlayerIdTest::RunTest(const FString& Parameters)
{
	// A call's reading is told from a heartbeat's by the player id, so a sign-in whose token names no player must send nothing.
	FSessionsFixture F;
	F.SignIn(FString());
	if (!TestTrue(TEXT("precondition: signed in with a token that names no player"), F.Session->IsAuthenticated()
		&& F.Session->GetPlayerId().IsEmpty()))
	{
		return false;
	}
	const FSessionAnswerRef Hosted = F.Host();
	TestEqual(TEXT("host refused"), Hosted->FailureType(), EFlockErrorType::Auth);
	TestTrue(TEXT("saying the sign-in names no player"), Hosted->Result.Error.Message.Contains(TEXT("names no player")));
	TestEqual(TEXT("get mine refused"), F.GetMine()->FailureType(), EFlockErrorType::Auth);
	TestEqual(TEXT("no request"), F.Server->Requests.Num(), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionTokenAfterRefreshTest, "ACallRefusedAsSignedOutIsSentAgainWithTheRefreshedToken")
bool FFlockSessionTokenAfterRefreshTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const FString Refreshed = SessionJwt(SessionPlayerA, 7);
	const TSharedRef<FJsonObject> TokenReply = MakeShared<FJsonObject>();
	TokenReply->SetStringField(TEXT("player_id"), SessionPlayerA);
	TokenReply->SetStringField(TEXT("access_token"), Refreshed);
	TokenReply->SetStringField(TEXT("refresh_token"), TEXT("r-2"));
	F.Server->AnswerNext(ERoute::Publish, FFlockFakeSessionServer::Refused(401, TEXT("player.invalid_access_token")));
	F.Server->AnswerNext(ERoute::Other, FFlockFakePartyServer::Answer(200, TokenReply));
	TestTrue(TEXT("the publish went through after the refresh"), F.Publish(Session, TEXT("direct"))->Succeeded());
	const TArray<FFlockHttpRequest> Publishes = F.Server->RequestsTo(ERoute::Publish);
	if (TestEqual(TEXT("sent twice"), Publishes.Num(), 2))
	{
		TestEqualSensitive(TEXT("the replay carries the refreshed token"), Publishes[1].Headers.FindRef(TEXT("Authorization")), TEXT("Bearer ") + Refreshed);
	}
	TestFalse(TEXT("the sign-in carried on"), Session->HasEnded());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionRetriesTest, "ChangesALostAnswerCouldRepeatAreNeverSentTwice")
bool FFlockSessionRetriesTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F(/*MaxRetries*/ 1);
	F.SignIn(SessionPlayerA);
	auto Tries = [&F](ERoute Route, TFunction<void()> Call)
	{
		const int32 Before = F.Server->Count(Route);
		F.Server->AnswerNext(Route, FFlockFakeSessionServer::Refused(500, TEXT("server.error")));
		Call();
		FlockTestRetries::Pump();
		return F.Server->Count(Route) - Before;
	};
	TestEqual(TEXT("host: once"), Tries(ERoute::Host, [&]() { F.Host(); }), 1);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions.Last(), SessionPlayerB);
	TestEqual(TEXT("end: once"), Tries(ERoute::End, [&]() { F.End(Session); }), 1);
	TestEqual(TEXT("make host: once"), Tries(ERoute::MakeHost, [&]() { F.MakeHost(Session, SessionPlayerB); }), 1);
	TestFalse(TEXT("none of those ended the session"), Session->HasEnded());
	// Controls: the calls a repeat cannot hurt are tried again.
	TestEqual(TEXT("publish: again"), Tries(ERoute::Publish, [&]() { F.Publish(Session, TEXT("direct")); }), 2);
	TestEqual(TEXT("join token: again"), Tries(ERoute::JoinToken, [&]() { Session->RequestJoinToken([](TFlockResult<FFlockMultiplayerSessionJoinToken>) {}); }), 2);
	TestEqual(TEXT("join: again"), Tries(ERoute::Join, [&]() { F.Join(Session->GetJoinCode()); }), 2);
	TestEqual(TEXT("leave: again"), Tries(ERoute::Leave, [&]() { F.Leave(Session); }), 2);
	TestEqualSensitive(TEXT("the leave went through on its second try"), Session->GetEndReason(), FString(FlockMultiplayerSessionEndReasons::Left));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionCancelTest, "CancellingACallStopsTheRequestOnItsWayAndSendsNoOther")
bool FFlockSessionCancelTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Read);
	const FSessionAnswerRef Read = NewAnswer();
	FFlockRequestHandle Handle = F.Provider->GetSession(Session->GetId(), Into(Read));
	TestTrue(TEXT("the read is on its way"), Answer->bArrived);
	Handle.Cancel();
	TestEqual(TEXT("a read cancelled on its way"), Read->FailureType(), EFlockErrorType::Cancelled);
	TestEqual(TEXT("no other request after it"), F.Server->Count(ERoute::Read), 1);
	TestFalse(TEXT("the session carries on"), Session->HasEnded());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionNoSessionAnswerTest, "AnAnswerThatNamesNoSessionIsAFailureAndHoldsNothing")
bool FFlockSessionNoSessionAnswerTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	const TSharedRef<FJsonObject> Empty = MakeShared<FJsonObject>();
	Empty->SetStringField(TEXT("id"), FString());
	const TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
	Body->SetObjectField(TEXT("result"), Empty);
	F.Server->AnswerNext(ERoute::Host, FFlockFakePartyServer::Answer(200, Body));
	const FSessionAnswerRef Hosted = F.Host();
	TestTrue(TEXT("a failure"), Hosted->bAnswered && !Hosted->Result.bSuccess);
	TestTrue(TEXT("saying the answer names no session"), Hosted->Result.Error.Message.Contains(TEXT("names no session")));
	TestNull(TEXT("nothing held"), F.Held());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionReadingTest, "AReadingTakesTheConnectionOnlyWithAModeAndRefusesASeatWithNoPlayer")
bool FFlockSessionReadingTest::RunTest(const FString& Parameters)
{
	auto Parse = [](const FString& Json, FFlockMultiplayerSessionReading& Out, FString& Error)
	{
		TSharedPtr<FJsonObject> Object;
		FJsonSerializer::Deserialize(TJsonReaderFactory<TCHAR>::Create(Json), Object);
		return Object.IsValid() && FFlockMultiplayerSessionReading::FromWireObject(Object.ToSharedRef(), Out, Error);
	};
	FFlockMultiplayerSessionReading Reading;
	FString Error;
	TestTrue(TEXT("an empty connection is none"), Parse(TEXT(R"JSON({"id":"s","connection_info":{},"participants":[]})JSON"), Reading, Error)
		&& !Reading.bHasConnection);
	TestTrue(TEXT("a connection with a mode is one"), Parse(TEXT(R"JSON({"id":"s","connection_info":{"mode":"relay","Port":1}})JSON"), Reading, Error)
		&& Reading.bHasConnection && Reading.Connection.Mode.Equals(TEXT("relay"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("its values keep the mode and their keys as sent"),
		Reading.Connection.Values.ToJsonString().Contains(TEXT("\"Port\""), ESearchCase::CaseSensitive)
		&& Reading.Connection.Values.ToJsonString().Contains(TEXT("\"mode\""), ESearchCase::CaseSensitive));
	TestFalse(TEXT("a seat with no player fails the read"), Parse(TEXT(R"JSON({"id":"s","participants":[{"status":"joined"}]})JSON"), Reading, Error));
	TestEqual(TEXT("no interval reads as none"), Parse(TEXT(R"JSON({"id":"s"})JSON"), Reading, Error) ? Reading.HeartbeatIntervalSeconds : -1, 0);
	return true;
}

// ---- Flock going away, and the game quitting ----

FLOCK_SESSION_TEST(FFlockSessionShutdownTest, "FlockShuttingDownEndsTheSessionWithoutRaisingEnded")
bool FFlockSessionShutdownTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Provider->Shutdown();
	TestTrue(TEXT("ended"), Session->HasEnded());
	TestEqualSensitive(TEXT("as signed out"), Session->GetEndReason(), FString(FlockMultiplayerSessionEndReasons::SignedOut));
	TestEqual(TEXT("not raised"), Listener->Ended.Num(), 0);
	const int32 Sent = F.Server->Requests.Num();
	TestEqual(TEXT("a call afterwards is refused"), F.Leave(Session)->FailureType(), EFlockErrorType::Validation);
	F.Advance(20.0);
	F.Advance(20.0);
	TestEqual(TEXT("nothing sent after, no leave and no heartbeat"), F.Server->Requests.Num(), Sent);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionAnswerAfterShutdownTest, "AnAnswerLandingAfterFlockShutDownHoldsNothing")
bool FFlockSessionAnswerAfterShutdownTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Host);
	const FSessionAnswerRef Hosted = F.Host();
	TestTrue(TEXT("the host is on its way"), Answer->bArrived);
	// The shutdown keeps the sign-in; only the owner's own stop can tell the answer is late.
	F.Provider->Shutdown();
	Answer->Release();
	TestEqual(TEXT("an answer for a Flock that has gone holds nothing"), Hosted->FailureType(), EFlockErrorType::Cancelled);
	TestNull(TEXT("nothing held"), F.Held());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionOwnerGoneTest, "ASessionsCallsAfterFlockIsGoneAreRefused")
bool FFlockSessionOwnerGoneTest::RunTest(const FString& Parameters)
{
	// A game keeps the session past a Flock shutdown, which destroys the session's owner with its provider.
	const TSharedRef<FFlockFakeSessionServer> Server = MakeShared<FFlockFakeSessionServer>();
	const TSharedRef<FFlockRecordingLogger> Log = MakeShared<FFlockRecordingLogger>();
	const TSharedRef<FFlockHttpClient> Client = MakeShared<FFlockHttpClient>(Server, Log);
	const TSharedRef<FFlockAuthSession> Session = MakeShared<FFlockAuthSession>(Client, MakeShared<FFlockMemoryTokenStore>(), Log,
		TEXT("http://x/v1"), TMap<FString, FString>{ { TEXT("X-Flock-API-Key"), TEXT("k") } });
	TSharedPtr<FFlockMultiplayerProvider> Provider = MakeShared<FFlockMultiplayerProvider>(Client, FSessionsFixture::Retries(0), Log,
		Session, TEXT("http://x/v1"), 0.0);
	FString Error;
	Session->SetTokens(SessionJwt(SessionPlayerA), TEXT("r-1"), Error);
	const FSessionAnswerRef Hosted = NewAnswer();
	Provider->HostSession(TOptional<int32>(), FFlockCommandData(), true, Into(Hosted));
	const TStrongObjectPtr<UFlockMultiplayerSession> Kept(Hosted->Result.Value);
	if (!TestTrue(TEXT("precondition: hosted"), Hosted->Succeeded() && Kept.IsValid()))
	{
		return false;
	}
	Provider->Shutdown();
	Provider.Reset();

	const int32 Sent = Server->Requests.Num();
	const FSessionAnswerRef Left = NewAnswer();
	Kept->Leave(Into(Left));
	const TSharedRef<FTokenAnswer> Token = MakeShared<FTokenAnswer>();
	Kept->RequestJoinToken(Into(Token));
	TestEqual(TEXT("leave refused"), Left->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("token refused"), Token->FailureType(), EFlockErrorType::Validation);
	TestTrue(TEXT("the session reads as ended"), Kept->HasEnded());
	TestEqual(TEXT("no request"), Server->Requests.Num(), Sent);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionQuitTest, "QuittingGivesTheSeatUpWithoutWaitingAndRaisesNothing")
bool FFlockSessionQuitTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	UFlockSessionTestListener* Listener = F.Listen(Session);
	const TSharedRef<FFlockFakePartyServer::FHeld> Answer = F.Server->HoldNext(ERoute::Leave);
	TestTrue(TEXT("a leave was sent"), F.Sessions().LeaveForQuit());
	TestTrue(TEXT("on its way, not waited for"), Answer->bArrived && !Answer->bDelivered);
	TestEqualSensitive(TEXT("the session ended as left"), Session->GetEndReason(), FString(FlockMultiplayerSessionEndReasons::Left));
	TestEqual(TEXT("raising nothing"), Listener->Ended.Num(), 0);
	TestNull(TEXT("nothing held"), F.Held());
	TestFalse(TEXT("a second quit sends nothing"), F.Sessions().LeaveForQuit());
	Answer->Release();
	TestEqual(TEXT("the answer raises nothing either"), Listener->Ended.Num(), 0);
	TestEqual(TEXT("one leave"), F.Server->Count(ERoute::Leave), 1);
	TestEqualSensitive(TEXT("sent as the player"), F.Server->PlayersOf(ERoute::Leave)[0], SessionPlayerA);
	TestTrue(TEXT("the server passed hosting on"), F.Server->Sessions[0]->HostId == SessionPlayerB);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionQuitSignedOutTest, "QuittingAfterTheSignInEndedSendsNothing")
bool FFlockSessionQuitSignedOutTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.SignOut();
	TestFalse(TEXT("nothing to give up for a sign-in that ended"), F.Sessions().LeaveForQuit());
	TestEqual(TEXT("no leave"), F.Server->Count(ERoute::Leave), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionGameEndingTest, "TheGameInstanceEndingGivesTheSeatUpAndShutdownSdkKeepsIt")
bool FFlockSessionGameEndingTest::RunTest(const FString& Parameters)
{
	UFlockConfig* Settings = GetMutableDefault<UFlockConfig>();
	const bool bAnalyticsWas = Settings->bAnalyticsEnabled;
	// Analytics off: then nothing else waits for the requests on their way, so the leave must have that wait of its own.
	Settings->bAnalyticsEnabled = false;
	ON_SCOPE_EXIT
	{
		Settings->bAnalyticsEnabled = bAnalyticsWas;
	};
	for (const bool bGameEnding : { false, true })
	{
		const FString Case = bGameEnding ? TEXT("the game instance ending") : TEXT("ShutdownSdk");
		const TSharedRef<FFlockFakeSessionServer> Server = MakeShared<FFlockFakeSessionServer>();
		const TSharedRef<FFlockMemoryTokenStore> Store = MakeShared<FFlockMemoryTokenStore>();
		Store->Stored.AccessToken = SessionJwt(SessionPlayerA);
		Store->Stored.RefreshToken = TEXT("r-1");
		Store->bHasTokens = true;
		FFlockTestSdk Test;
		Test->SetHttpAdapterForTesting(Server);
		Test->SetTokenStoreForTesting(Store);
		FFlockInitConfig Config;
		Config.ApiUrl = TEXT("https://api-flock.qwacks.com");
		Config.ApiKey = TEXT("secret");
		Config.GameId = TEXT("my-game");
		Config.GameVersion = TEXT("1.2.3");
		Config.GameVersionId = FFlockFakeSessionServer::GameBuild;
		Test->InitializeWithConfig(Config);
		FFlockMultiplayerProvider* Provider = Test->GetMultiplayerProvider();
		if (!TestNotNull(FString::Printf(TEXT("%s: multiplayer is up"), *Case), Provider) || !TestTrue(TEXT("signed in"), Test->IsAuthenticated()))
		{
			continue;
		}
		const FSessionAnswerRef Hosted = NewAnswer();
		Provider->HostSession(TOptional<int32>(), FFlockCommandData(), true, Into(Hosted));
		if (!TestTrue(FString::Printf(TEXT("%s: hosted"), *Case), Hosted->Succeeded()))
		{
			continue;
		}
		const TStrongObjectPtr<UFlockMultiplayerSession> Kept(Hosted->Result.Value);
		if (bGameEnding)
		{
			Test->Deinitialize();
		}
		else
		{
			Test->ShutdownSdk();
		}
		TestEqual(FString::Printf(TEXT("%s: leaves sent"), *Case), Server->Count(ERoute::Leave), bGameEnding ? 1 : 0);
		TestEqual(FString::Printf(TEXT("%s: the seat on the server"), *Case), Server->Sessions[0]->IsSeated(SessionPlayerA), !bGameEnding);
		TestTrue(FString::Printf(TEXT("%s: the session ended here"), *Case), Kept->HasEnded());
	}
	return true;
}

// ---- heartbeats ----

FLOCK_SESSION_TEST(FFlockSessionHeartbeatIntervalTest, "AHeldSessionHeartbeatsAtTheIntervalItsAnswersGive")
bool FFlockSessionHeartbeatIntervalTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.Server->HeartbeatSeconds = 15;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Advance(14.0);
	TestEqual(TEXT("none before the interval"), F.Server->Count(ERoute::Heartbeat), 0);
	F.Advance(1.0);
	TestEqual(TEXT("one at the interval"), F.Server->Count(ERoute::Heartbeat), 1);
	F.Advance(15.0);
	TestEqual(TEXT("and another one interval on"), F.Server->Count(ERoute::Heartbeat), 2);
	TestEqualSensitive(TEXT("each sent as the player"), FString::Join(F.Server->PlayersOf(ERoute::Heartbeat), TEXT(",")),
		FString(TEXT("player-a,player-a")));
	TestTrue(TEXT("each to the held session"), F.Server->RequestsTo(ERoute::Heartbeat)[0].Url.Contains(Session->GetId(), ESearchCase::CaseSensitive));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHeartbeatDefaultTest, "AnAnswerGivingNoIntervalHeartbeatsEveryTwentySecondsUntilOneGivesIt")
bool FFlockSessionHeartbeatDefaultTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.Server->HeartbeatSeconds.Reset();
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Advance(19.0);
	TestEqual(TEXT("none before twenty seconds"), F.Server->Count(ERoute::Heartbeat), 0);
	F.Server->HeartbeatSeconds = 6;
	F.Advance(1.0);
	TestEqual(TEXT("one at twenty seconds"), F.Server->Count(ERoute::Heartbeat), 1);
	F.Advance(6.0);
	TestEqual(TEXT("then at the interval its answer gave"), F.Server->Count(ERoute::Heartbeat), 2);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHeartbeatNewIntervalTest, "TheHeartbeatsFollowANewIntervalTheSessionGives")
bool FFlockSessionHeartbeatNewIntervalTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->HeartbeatSeconds = 8;
	F.Get(Session->GetId());
	TestEqual(TEXT("the heartbeat follows the reading's interval"),
		F.Sessions().GetHeartbeatForTesting().IsValid() ? F.Sessions().GetHeartbeatForTesting()->GetIntervalSeconds() : 0.0, 8.0);
	F.Advance(8.0);
	TestEqual(TEXT("sent at the new interval"), F.Server->Count(ERoute::Heartbeat), 1);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHeartbeatRefreshesTest, "AHeartbeatsAnswerRefreshesTheSessionWithoutTheGameReadingIt")
bool FFlockSessionHeartbeatRefreshesTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Advance(20.0);
	TestEqualSensitive(TEXT("B is seen"), PlayersOf(Session), FString(TEXT("player-a,player-b")));
	TestEqual(TEXT("players changed"), Listener->PlayersChanged, 1);
	TestEqual(TEXT("with no read"), F.Server->Count(ERoute::Read) + F.Server->Count(ERoute::Current), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHeartbeatRefusedTest, "AHeartbeatRefusedForAnotherReasonEndsNothingWarnsOnceAndAReadingStartsThemAgain")
bool FFlockSessionHeartbeatRefusedTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->AnswerNext(ERoute::Heartbeat, FFlockFakeSessionServer::Refused(400, TEXT("request.validation_failed")));
	F.Advance(20.0);
	F.Advance(20.0);
	F.Advance(20.0);
	TestEqual(TEXT("the refused heartbeat was the last"), F.Server->Count(ERoute::Heartbeat), 1);
	TestFalse(TEXT("nothing ended"), Session->HasEnded());
	TestEqual(TEXT("not read to learn why: the refusal does not say the seat is gone"), F.Server->Count(ERoute::Read), 0);
	TestEqual(TEXT("one warning"), F.Log->Warnings.FilterByPredicate([](const FString& Line) { return Line.Contains(TEXT("no longer kept seated")); }).Num(), 1);
	F.Get(Session->GetId());
	F.Advance(20.0);
	TestEqual(TEXT("a reading started them again"), F.Server->Count(ERoute::Heartbeat), 2);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionNoHeartbeatAfterLeaveTest, "NoHeartbeatAfterLeaving")
bool FFlockSessionNoHeartbeatAfterLeaveTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Advance(20.0);
	TestEqual(TEXT("precondition: heartbeating"), F.Server->Count(ERoute::Heartbeat), 1);
	F.Leave(Session);
	F.Advance(20.0);
	F.Advance(20.0);
	TestEqual(TEXT("none after the leave"), F.Server->Count(ERoute::Heartbeat), 1);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHeartbeatFollowsTest, "HeartbeatsFollowTheHeldSessionToTheNextOne")
bool FFlockSessionHeartbeatFollowsTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* First = F.Hosted(*this);
	UFlockMultiplayerSession* Second = F.Hosted(*this);
	if (First == nullptr || Second == nullptr)
	{
		return false;
	}
	F.Advance(20.0);
	const TArray<FFlockHttpRequest> Beats = F.Server->RequestsTo(ERoute::Heartbeat);
	if (TestEqual(TEXT("one heartbeat"), Beats.Num(), 1))
	{
		TestTrue(TEXT("for the second session"), Beats[0].Url.Contains(Second->GetId(), ESearchCase::CaseSensitive));
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionNoHeartbeatAfterSignOutTest, "NoHeartbeatAfterTheSignInEnds")
bool FFlockSessionNoHeartbeatAfterSignOutTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.SignIn(SessionPlayerB);
	F.Advance(20.0);
	F.Advance(20.0);
	TestEqual(TEXT("no heartbeat for A's session as B"), F.Server->Count(ERoute::Heartbeat), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHeartbeatSeatGoneTest, "AHeartbeatThatFindsTheSeatGoneEndsTheSessionAsDropped")
bool FFlockSessionHeartbeatSeatGoneTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Server->Drops(F.Server->Sessions[0], SessionPlayerA);
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Advance(20.0);
	TestEqualSensitive(TEXT("ended as dropped"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::Dropped));
	TestEqual(TEXT("read once to learn why"), F.Server->Count(ERoute::Read), 1);
	TestEqual(TEXT("a seat the server gave up is an outcome the game hears of, not a failed call"), F.Log->Errors.Num(), 0);
	F.Advance(20.0);
	TestEqual(TEXT("no heartbeat after"), F.Server->Count(ERoute::Heartbeat), 1);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionUnreadableWhileLeavingTest, "ASessionNoLongerReadableWhileThisGamesLeaveIsOnItsWayEndsAsLeft")
bool FFlockSessionUnreadableWhileLeavingTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	UFlockSessionTestListener* Listener = F.Listen(Session);
	const TSharedRef<FFlockFakePartyServer::FHeld> LeaveAnswer = F.Server->HoldNext(ERoute::Leave);
	F.Leave(Session);
	TestTrue(TEXT("precondition: the leave is on its way"), LeaveAnswer->bArrived && !LeaveAnswer->bDelivered);
	// The next heartbeat finds the seat gone, and the read that would say why is refused.
	F.Server->AnswerNext(ERoute::Read, FFlockFakeSessionServer::Refused(404, TEXT("multiplayer.session_not_found")));
	F.Advance(20.0);
	TestEqual(TEXT("precondition: a heartbeat was refused and the read that followed it too"), F.Server->Count(ERoute::Read), 1);
	TestEqualSensitive(TEXT("gone because this game left it"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::Left));
	LeaveAnswer->Release();
	TestEqualSensitive(TEXT("ended once"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::Left));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionOlderHeartbeatTest, "AnOlderHeartbeatAnswerChangesNothing")
bool FFlockSessionOlderHeartbeatTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	const TSharedRef<FFlockFakePartyServer::FHeld> Beat = F.Server->HoldNext(ERoute::Heartbeat);
	F.Advance(20.0);
	TestTrue(TEXT("a heartbeat is on its way"), Beat->bArrived);
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Get(Session->GetId());
	TestEqualSensitive(TEXT("the newer read showed B"), PlayersOf(Session), FString(TEXT("player-a,player-b")));
	Beat->Release();
	TestEqualSensitive(TEXT("the older heartbeat did not take B away"), PlayersOf(Session), FString(TEXT("player-a,player-b")));
	TestEqual(TEXT("players changed once"), Listener->PlayersChanged, 1);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHeartbeatRetryAfterSwitchTest, "ARetriedHeartbeatAfterAPlayerSwitchIsNotSentAsTheNewPlayer")
bool FFlockSessionHeartbeatRetryAfterSwitchTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F(/*MaxRetries*/ 1);
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->AnswerNext(ERoute::Heartbeat, FFlockFakeSessionServer::Refused(503, TEXT("server.unavailable")));
	const TSharedRef<FFlockFakePartyServer::FHeld> FirstTry = F.Server->HoldNext(ERoute::Heartbeat);
	F.Advance(20.0);
	TestTrue(TEXT("the heartbeat's first try is on its way"), FirstTry->bArrived);
	F.SignIn(SessionPlayerB);
	FirstTry->Release();
	// Only the retry's own wait runs: no provider frame, which would end A's session and stop the heartbeat for another reason.
	FlockTestRetries::Pump();
	TestEqual(TEXT("the retry did not go out as B"), F.Server->Count(ERoute::Heartbeat), 1);
	TestEqualSensitive(TEXT("every heartbeat went out as A"), FString::Join(F.Server->PlayersOf(ERoute::Heartbeat), TEXT(",")), SessionPlayerA);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHeartbeatRetryControlTest, "ARetriedHeartbeatIsSentAgainForTheSameSignIn")
bool FFlockSessionHeartbeatRetryControlTest::RunTest(const FString& Parameters)
{
	// The control for the switch test above: with no switch the same 503 is tried again.
	FSessionsFixture F(/*MaxRetries*/ 1);
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->AnswerNext(ERoute::Heartbeat, FFlockFakeSessionServer::Refused(503, TEXT("server.unavailable")));
	F.Advance(20.0);
	FlockTestRetries::Pump();
	TestEqual(TEXT("tried again"), F.Server->Count(ERoute::Heartbeat), 2);
	return true;
}

// ---- my session ----

FLOCK_SESSION_TEST(FFlockSessionMineTest, "GetMySessionIsNullSeatedNowhereReturnsTheHeldObjectAndHoldsTheSessionTheServerSeatsThePlayerIn")
bool FFlockSessionMineTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	const FSessionAnswerRef None = F.GetMine();
	TestTrue(TEXT("seated nowhere is null, not a failure"), None->Succeeded() && None->Result.Value == nullptr);
	TestEqual(TEXT("not logged as a failed call (the HTTP trace notes every 4xx as a warning)"), F.Log->Errors.Num(), 0);

	UFlockMultiplayerSession* Session = F.Hosted(*this);
	const FSessionAnswerRef Held = F.GetMine();
	TestTrue(TEXT("the held object"), Held->Succeeded() && Held->Result.Value == Session);

	// After a restart, or a seat taken on another device: the server's seat is found and held.
	FSessionsFixture Again;
	Again.SignIn(SessionPlayerC);
	Again.Server->HostedBy(SessionPlayerC);
	const FSessionAnswerRef Found = Again.GetMine();
	TestTrue(TEXT("a seat taken elsewhere is found and held"), Found->Succeeded() && Found->Result.Value != nullptr && Again.Held() == Found->Result.Value);
	TestTrue(TEXT("as the host"), Found->Result.Value != nullptr && Found->Result.Value->IsHost());
	Again.Advance(20.0);
	TestEqual(TEXT("and kept seated"), Again.Server->Count(ERoute::Heartbeat), 1);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionMineSeatGoneTest, "GetMySessionWhenTheSeatIsGoneEndsTheHeldSessionWithTheReasonAReadingGives")
bool FFlockSessionMineSeatGoneTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Server->Ends(F.Server->Sessions[0], TEXT("expired"));
	const FSessionAnswerRef Mine = F.GetMine();
	TestTrue(TEXT("seated nowhere"), Mine->Succeeded() && Mine->Result.Value == nullptr);
	TestEqualSensitive(TEXT("the held session ended with the server's reason"), Listener->EndedAs(), FString(TEXT("expired")));
	TestEqual(TEXT("read once to learn why"), F.Server->Count(ERoute::Read), 1);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionMineElsewhereTest, "GetMySessionSeatedElsewhereEndsTheHeldOneAsMovedToAnotherSession")
bool FFlockSessionMineElsewhereTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	// The player joined another session from another device.
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.Server->Joins(Theirs, SessionPlayerA);
	const FSessionAnswerRef Mine = F.GetMine();
	TestTrue(TEXT("the other session"), Mine->Succeeded() && Mine->Result.Value != nullptr && Mine->Result.Value->GetId() == Theirs->Id);
	TestEqualSensitive(TEXT("the held one ended as moved"), Listener->EndedAs(), FString(FlockMultiplayerSessionEndReasons::MovedToAnotherSession));
	TestTrue(TEXT("the other is held"), F.Held() == Mine->Result.Value);
	return true;
}

// ---- same version only ----

FLOCK_SESSION_TEST(FFlockSessionSameVersionSentTest, "HostSendsSameVersionOnlyOnlyWhenFalse")
bool FFlockSessionSameVersionSentTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	F.Host(TOptional<int32>(), FFlockCommandData(), /*bSameVersionOnly*/ true);
	F.Host(TOptional<int32>(), FFlockCommandData(), /*bSameVersionOnly*/ false);
	const TArray<FFlockHttpRequest> Hosts = F.Server->RequestsTo(ERoute::Host);
	if (!TestEqual(TEXT("two hosts"), Hosts.Num(), 2))
	{
		return false;
	}
	TestFalse(TEXT("true is the server's default, not sent"), SessionBodyOf(Hosts[0])->HasField(TEXT("same_version_only")));
	bool bSent = true;
	TestTrue(TEXT("false is sent"), SessionBodyOf(Hosts[1])->TryGetBoolField(TEXT("same_version_only"), bSent) && !bSent);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionOtherBuildTest, "JoiningASessionOfAnotherBuildIsRefusedOnItsCodeUnlessItsHostOpenedItToAnyBuild")
bool FFlockSessionOtherBuildTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Kept = F.Server->HostedBy(SessionPlayerB);
	Kept->GameVersion = TEXT("ver-old");
	const FFlockFakeSessionServer::FSessionRef Open = F.Server->HostedBy(SessionPlayerC);
	Open->GameVersion = TEXT("ver-old");
	Open->bSameVersionOnly = false;
	F.SignIn(SessionPlayerA);
	TestTrue(TEXT("another build is refused on its code"), F.Join(Kept->Code)->FailedWith(EFlockErrorCode::MultiplayerVersionMismatch));
	TestNull(TEXT("nothing held"), F.Held());
	TestTrue(TEXT("a session open to any build is joined"), F.Join(Open->Code)->Succeeded());
	return true;
}

// ---- the wire ----

FLOCK_SESSION_TEST(FFlockSessionEveryRouteTest, "EveryRouteIsSentAsItsSignIn")
bool FFlockSessionEveryRouteTest::RunTest(const FString& Parameters)
{
	// Every session route goes through SendAs, which binds it to its sign-in (pinned by the sign-in rules' list).
	const FString File = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::GetPath(FString(ANSI_TO_TCHAR(__FILE__))),
		TEXT(".."), TEXT("Multiplayer"), TEXT("FlockMultiplayerSessionRequests.cpp")));
	FString Text;
	if (!TestTrue(TEXT("the requests can be read"), FFileHelper::LoadFileToString(Text, *File)))
	{
		return false;
	}
	const TCHAR* Routes[] = { TEXT("Host"), TEXT("Join"), TEXT("Read"), TEXT("ReadCurrent"), TEXT("Heartbeat"), TEXT("Leave"), TEXT("End"),
		TEXT("MakeHost"), TEXT("PublishConnection"), TEXT("PublishSeatConnection"), TEXT("RequestJoinToken"), TEXT("VerifyJoinToken"),
		TEXT("ReadStunServers"), TEXT("RelayLogins"), TEXT("QuickJoin"), TEXT("JoinById"), TEXT("Browse"), TEXT("Update"), TEXT("Kick"), TEXT("NewJoinCode"),
		TEXT("FindReplacementPlayers"), TEXT("StopFindingReplacementPlayers"), TEXT("WaitForUpdates") };
	// Every route the file defines is one of these, so a route added without its line here fails.
	const FString Definition = TEXT("FFlockRequestHandle FFlockMultiplayerSessionRequests::");
	for (int32 At = Text.Find(Definition, ESearchCase::CaseSensitive); At != INDEX_NONE;
		At = Text.Find(Definition, ESearchCase::CaseSensitive, ESearchDir::FromStart, At + Definition.Len()))
	{
		const int32 NameStart = At + Definition.Len();
		const FString Name = Text.Mid(NameStart, Text.Find(TEXT("("), ESearchCase::CaseSensitive, ESearchDir::FromStart, NameStart) - NameStart);
		const bool bListed = Name == TEXT("SendAs") || Name == TEXT("PostAs") || Algo::AnyOf(Routes, [&Name](const TCHAR* Route) { return Name == Route; });
		TestTrue(FString::Printf(TEXT("the route %s is checked here"), *Name), bListed);
	}
	for (const TCHAR* Route : Routes)
	{
		const FString Start = FString::Printf(TEXT("FFlockRequestHandle FFlockMultiplayerSessionRequests::%s("), Route);
		const int32 At = Text.Find(Start, ESearchCase::CaseSensitive);
		if (!TestTrue(FString::Printf(TEXT("%s is defined"), Route), At != INDEX_NONE))
		{
			continue;
		}
		const int32 End = Text.Find(TEXT("\n}"), ESearchCase::CaseSensitive, ESearchDir::FromStart, At);
		const FString Body = Text.Mid(At, End - At);
		TestTrue(FString::Printf(TEXT("%s is sent through SendAs"), Route),
			Body.Contains(TEXT("return SendAs<"), ESearchCase::CaseSensitive) || Body.Contains(TEXT("return PostAs<"), ESearchCase::CaseSensitive));
	}
	// And in behaviour: every route a game drives went out as the player who was signed in.
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Get(Session->GetId());
	F.GetMine();
	F.Advance(20.0);
	F.Publish(Session, TEXT("direct"));
	Session->RequestJoinToken([](TFlockResult<FFlockMultiplayerSessionJoinToken>) {});
	Session->VerifyJoinToken(TEXT("token-x"), [](TFlockResult<FString>) {});
	F.Update(Session, FFlockMultiplayerSessionSettings().SetMap(TEXT("dust")));
	F.NewJoinCode(Session);
	F.FindReplacements(Session);
	F.StopReplacements(Session);
	F.Kick(Session, SessionPlayerC);
	F.Browse();
	F.JoinById(Session->GetId());
	F.MakeHost(Session, SessionPlayerB);
	F.Leave(Session);
	F.QuickJoin(FFlockMultiplayerSessionSettings());
	for (const FFlockHttpRequest& Request : F.Server->Requests)
	{
		TestEqualSensitive(FString::Printf(TEXT("%s went out as A"), *Request.Url), FFlockFakePartyServer::PlayerOf(Request), SessionPlayerA);
	}
	TestEqual(TEXT("eighteen routes were driven, and a read of the session a stop found no search in"), F.Server->Requests.Num(), 19);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHintsTest, "TheSessionHintsNameCallsTheSdkHas")
bool FFlockSessionHintsTest::RunTest(const FString& Parameters)
{
	struct FNamed
	{
		EFlockErrorCode Code;
		const TCHAR* Call;
	};
	const FNamed Hints[] = {
		{ EFlockErrorCode::MultiplayerSessionNotFound, TEXT("JoinSession") },
		{ EFlockErrorCode::MultiplayerSessionNotFound, TEXT("BrowseSessions") },
		{ EFlockErrorCode::MultiplayerSessionNotFound, TEXT("QuickJoin") },
		{ EFlockErrorCode::MultiplayerSessionClosed, TEXT("Update") },
		{ EFlockErrorCode::MultiplayerSessionClosed, TEXT("FindReplacementPlayers") },
		{ EFlockErrorCode::MultiplayerBackfillUnavailable, TEXT("QuickJoin") },
		{ EFlockErrorCode::MultiplayerBackfillUnavailable, TEXT("BrowseSessions") },
		{ EFlockErrorCode::MultiplayerNoOpenSeats, TEXT("FindReplacementPlayers") },
		{ EFlockErrorCode::MultiplayerBackfillNotFound, TEXT("GetReplacementSearch") },
		{ EFlockErrorCode::MultiplayerBackfillNotFound, TEXT("StopFindingReplacementPlayers") },
		{ EFlockErrorCode::MultiplayerMaxPlayersBelowSeated, TEXT("Kick") },
		{ EFlockErrorCode::MultiplayerNotHost, TEXT("GetSession") },
		{ EFlockErrorCode::MultiplayerInvalidJoinToken, TEXT("RequestJoinToken") },
		{ EFlockErrorCode::MultiplayerInvalidJoinToken, TEXT("JoinSession") },
		{ EFlockErrorCode::MultiplayerJoinCodeUnavailable, TEXT("HostSession") },
		{ EFlockErrorCode::MultiplayerVersionMismatch, TEXT("HostSession") },
	};
	FString Declared;
	const FString Root = FPaths::Combine(FPaths::GetPath(FString(ANSI_TO_TCHAR(__FILE__))), TEXT(".."), TEXT(".."), TEXT("Public"));
	for (const TCHAR* Header : { TEXT("Providers/FlockMultiplayerProvider.h"), TEXT("Multiplayer/FlockMultiplayerSession.h") })
	{
		FString Text;
		if (TestTrue(FString::Printf(TEXT("%s can be read"), Header), FFileHelper::LoadFileToString(Text, *FPaths::Combine(Root, Header))))
		{
			Declared += Text;
		}
	}
	auto NamedAsAWord = [](const FString& Text, const FString& Word)
	{
		for (int32 At = Text.Find(Word, ESearchCase::CaseSensitive); At != INDEX_NONE;
			At = Text.Find(Word, ESearchCase::CaseSensitive, ESearchDir::FromStart, At + 1))
		{
			const int32 After = At + Word.Len();
			const bool bStarts = At == 0 || !FChar::IsAlnum(Text[At - 1]);
			const bool bEnds = After >= Text.Len() || !FChar::IsAlnum(Text[After]);
			if (bStarts && bEnds)
			{
				return true;
			}
		}
		return false;
	};
	for (const FNamed& Named : Hints)
	{
		const FString Hint = FFlockErrorHints::For(Named.Code);
		TestTrue(FString::Printf(TEXT("the hint for %d names %s"), static_cast<int32>(Named.Code), Named.Call), NamedAsAWord(Hint, Named.Call));
		TestTrue(FString::Printf(TEXT("%s is a call the SDK declares"), Named.Call),
			Declared.Contains(FString::Printf(TEXT("FFlockRequestHandle %s("), Named.Call), ESearchCase::CaseSensitive)
			|| Declared.Contains(FString::Printf(TEXT("FFlockReplacementSearch %s("), Named.Call), ESearchCase::CaseSensitive));
	}
	return true;
}

// ---- a player the host removed ----

FLOCK_SESSION_TEST(FFlockSessionKickedTest, "AHeartbeatOfAPlayerTheHostRemovedEndsTheSessionAsKicked")
bool FFlockSessionKickedTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Server->MakesHost(F.Server->Sessions[0], SessionPlayerB);
	F.Server->Kicks(F.Server->Sessions[0], SessionPlayerA);
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Advance(20.0);
	TestEqualSensitive(TEXT("ended as kicked"), Listener->EndedAs(), FString(TEXT("kicked")));
	TestNull(TEXT("no longer held"), F.Held());
	F.Advance(20.0);
	TestEqual(TEXT("no heartbeat after"), F.Server->Count(ERoute::Heartbeat), 1);
	TestEqual(TEXT("an outcome the game hears of, not a failed call"), F.Log->Errors.Num(), 0);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionKickedUnreadableTest, "ACallRefusedAsKickedWhoseSessionCannotBeReadEndsAsKicked")
bool FFlockSessionKickedUnreadableTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Server->MakesHost(F.Server->Sessions[0], SessionPlayerB);
	F.Server->Kicks(F.Server->Sessions[0], SessionPlayerA);
	UFlockSessionTestListener* Listener = F.Listen(Session);
	F.Server->AnswerNext(ERoute::Read, FFlockFakeSessionServer::Refused(404, TEXT("multiplayer.session_not_found")));
	const TSharedRef<FTokenAnswer> Token = MakeShared<FTokenAnswer>();
	Session->RequestJoinToken(Into(Token));
	TestTrue(TEXT("the call failed"), Token->FailureType() == EFlockErrorType::Auth);
	TestEqualSensitive(TEXT("ended as kicked"), Listener->EndedAs(), FString(TEXT("kicked")));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionSeatGoneThenEndedTest, "ASeatRemovedOrDroppedBeforeTheSessionEndedTellsHowThatSeatWent")
bool FFlockSessionSeatGoneThenEndedTest::RunTest(const FString& Parameters)
{
	const auto EndsAs = [this](TFunctionRef<void(FSessionsFixture&)> Happens)
	{
		FSessionsFixture F;
		F.SignIn(SessionPlayerA);
		UFlockMultiplayerSession* Session = F.Hosted(*this);
		if (Session == nullptr)
		{
			return FString();
		}
		F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
		F.Server->MakesHost(F.Server->Sessions[0], SessionPlayerB);
		UFlockSessionTestListener* Listener = F.Listen(Session);
		Happens(F);
		F.Advance(20.0);
		return Listener->EndedAs();
	};
	TestEqualSensitive(TEXT("dropped, then the session ended"), EndsAs([](FSessionsFixture& F)
	{
		F.Server->Drops(F.Server->Sessions[0], SessionPlayerA);
		F.Server->Ends(F.Server->Sessions[0]);
	}), FString(FlockMultiplayerSessionEndReasons::Dropped));
	TestEqualSensitive(TEXT("removed, then the session ended"), EndsAs([](FSessionsFixture& F)
	{
		F.Server->Kicks(F.Server->Sessions[0], SessionPlayerA);
		F.Server->Ends(F.Server->Sessions[0]);
	}), FString(TEXT("kicked")));
	TestEqualSensitive(TEXT("control: seated until the end, the session's own reason"), EndsAs([](FSessionsFixture& F)
	{
		F.Server->Ends(F.Server->Sessions[0]);
	}), FString(FlockMultiplayerSessionEndReasons::EndedByHost));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionNoSeatsReadTest, "AReadingWithNoSeatsAtAllEndsNothing")
bool FFlockSessionNoSeatsReadTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	UFlockSessionTestListener* Listener = F.Listen(Session);
	const TArray<FFlockFakeSessionServer::FSeat> Seats = F.Server->Sessions[0]->Seats;
	const TSharedRef<FFlockFakePartyServer::FHeld> Beat = F.Server->HoldNext(ERoute::Heartbeat);
	F.Advance(20.0);
	TSharedPtr<FJsonObject> Body;
	FJsonSerializer::Deserialize(TJsonReaderFactory<TCHAR>::Create(Beat->Response.Body), Body);
	if (!TestTrue(TEXT("precondition: the heartbeat's answer"), Body.IsValid() && Body->HasField(TEXT("result"))))
	{
		return false;
	}
	Body->GetObjectField(TEXT("result"))->SetArrayField(TEXT("participants"), TArray<TSharedPtr<FJsonValue>>());
	Beat->Response = FFlockFakePartyServer::Answer(200, Body.ToSharedRef());
	Beat->Release();
	TestTrue(TEXT("still held"), F.Held() == Session && !Session->HasEnded());
	TestEqual(TEXT("its players stay as they were"), Session->GetPlayers().Num(), 1);
	TestEqualSensitive(TEXT("nothing raised"), Listener->EndedAs(), FString());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionRefusedBeatNoSeatsTest, "AHeartbeatRefusedWithAReadingOfNoSeatsAfterItStillEndsTheSession")
bool FFlockSessionRefusedBeatNoSeatsTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Server->MakesHost(F.Server->Sessions[0], SessionPlayerB);
	F.Server->Kicks(F.Server->Sessions[0], SessionPlayerA);
	UFlockSessionTestListener* Listener = F.Listen(Session);
	const TSharedRef<FFlockFakePartyServer::FHeld> Read = F.Server->HoldNext(ERoute::Read);
	F.Advance(20.0);
	TSharedPtr<FJsonObject> Body;
	FJsonSerializer::Deserialize(TJsonReaderFactory<TCHAR>::Create(Read->Response.Body), Body);
	if (!TestTrue(TEXT("precondition: the reading after the refusal"), Body.IsValid() && Body->HasField(TEXT("result"))))
	{
		return false;
	}
	Body->GetObjectField(TEXT("result"))->SetArrayField(TEXT("participants"), TArray<TSharedPtr<FJsonValue>>());
	Read->Response = FFlockFakePartyServer::Answer(200, Body.ToSharedRef());
	Read->Release();
	TestEqualSensitive(TEXT("ended as the refusal said, not held with nothing keeping it"), Listener->EndedAs(), FString(TEXT("kicked")));
	return true;
}

// ---- a host or join given up on its way ----

FLOCK_SESSION_TEST(FFlockSessionHostGivenUpTest, "AHostGivenUpOnItsWayLeavesNoSessionBehind")
bool FFlockSessionHostGivenUpTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
	const FSessionAnswerRef GivenUp = NewAnswer();
	FFlockRequestHandle Handle = F.Provider->HostSession(TOptional<int32>(), FFlockCommandData(), true, Into(GivenUp));
	Handle.Cancel();
	TestTrue(TEXT("the call is answered at once"), GivenUp->bAnswered && GivenUp->FailureType() == EFlockErrorType::Cancelled);
	Hosting->Release();
	TestFalse(TEXT("the session the server had made by then is over"), F.Server->Sessions[0]->IsLive());
	TestNull(TEXT("and the game holds none"), F.Held());

	// Control: a host nobody gives up stays.
	TestTrue(TEXT("control: a host left alone is held"), F.Host()->Succeeded() && F.Held() != nullptr && F.Server->Sessions[1]->IsLive());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionJoinGivenUpTest, "AJoinGivenUpOnItsWayLeavesThePlayerSeatedNowhere")
bool FFlockSessionJoinGivenUpTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.SignIn(SessionPlayerA);
	const TSharedRef<FFlockFakePartyServer::FHeld> Joining = F.Server->HoldNext(ERoute::Join);
	const FSessionAnswerRef GivenUp = NewAnswer();
	FFlockRequestHandle Handle = F.Provider->JoinSession(Theirs->Code, Into(GivenUp));
	Handle.Cancel();
	Joining->Release();
	TestTrue(TEXT("answered as cancelled"), GivenUp->bAnswered && GivenUp->FailureType() == EFlockErrorType::Cancelled);
	TestFalse(TEXT("the seat the server had given by then is given up"), Theirs->IsSeated(SessionPlayerA));
	TestTrue(TEXT("the other player's session goes on"), Theirs->IsLive() && Theirs->IsSeated(SessionPlayerB));
	TestNull(TEXT("and the game holds none"), F.Held());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionOvertakenChangeTest, "AChangeAnsweredAfterANewerReadingDoesNotBringTheOlderSessionBack")
bool FFlockSessionOvertakenChangeTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> Publishing = F.Server->HoldNext(ERoute::Publish);
	const FSessionAnswerRef Published = F.Publish(Session, TEXT("custom"));
	F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
	F.Advance(20.0);
	TestEqualSensitive(TEXT("precondition: the heartbeat after it shows the player who joined"), PlayersOf(Session), FString(TEXT("player-a,player-b")));
	Publishing->Release();
	TestTrue(TEXT("the change succeeds"), Published->Succeeded());
	TestEqualSensitive(TEXT("the player who joined since is still there"), PlayersOf(Session), FString(TEXT("player-a,player-b")));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionGivenUpElsewhereTest, "AHostGivenUpWhileInAnotherSession_EndsBoth_AndOneThatFailedEndsNeither")
bool FFlockSessionGivenUpElsewhereTest::RunTest(const FString& Parameters)
{
	{
		FSessionsFixture F;
		F.SignIn(SessionPlayerA);
		UFlockMultiplayerSession* First = F.Hosted(*this);
		if (First == nullptr)
		{
			return false;
		}
		UFlockSessionTestListener* Heard = F.Listen(First);
		const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
		FFlockRequestHandle Handle = F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer()));
		Handle.Cancel();
		Hosting->Release();
		TestEqualSensitive(TEXT("the session held is over, as the server gave its seat up"), Heard->EndedAs(), FString(TEXT("moved_to_another_session")));
		TestFalse(TEXT("and so is the one given up"), F.Server->Sessions[1]->IsLive());
	}
	{
		FSessionsFixture F;
		F.SignIn(SessionPlayerA);
		UFlockMultiplayerSession* First = F.Hosted(*this);
		if (First == nullptr)
		{
			return false;
		}
		const TSharedRef<FFlockFakePartyServer::FHeld> Joining = F.Server->HoldNext(ERoute::Join);
		FFlockRequestHandle Handle = F.Provider->JoinSession(TEXT("NOCODE"), Into(NewAnswer()));
		Handle.Cancel();
		Joining->Release();
		TestTrue(TEXT("a join refused after it was given up leaves the held session alone"), F.Held() == First && !First->HasEnded());
		TestEqual(TEXT("and leaves nothing"), F.Server->Count(ERoute::Leave), 0);

		const TSharedRef<FFlockFakePartyServer::FHeld> Again = F.Server->HoldNext(ERoute::Join);
		FFlockRequestHandle SameOne = F.Provider->JoinSession(First->GetJoinCode(), Into(NewAnswer()));
		SameOne.Cancel();
		Again->Release();
		TestTrue(TEXT("a join of the session already held, given up, keeps it"), F.Held() == First && F.Server->Sessions[0]->IsSeated(SessionPlayerA));
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionGivenUpWaitTest, "CallsAskedWhileOneIsGivenUp_AreSentOnceItIsUndone")
bool FFlockSessionGivenUpWaitTest::RunTest(const FString& Parameters)
{
	for (const bool bShutDown : { false, true })
	{
		FSessionsFixture F;
		const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
		Theirs->bPublic = true;
		F.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> Joining = F.Server->HoldNext(ERoute::JoinById);
		const TSharedRef<FFlockFakePartyServer::FHeld> Leaving = F.Server->HoldNext(ERoute::Leave);
		FFlockRequestHandle Handle = F.Provider->JoinSessionById(Theirs->Id, Into(NewAnswer()));
		Handle.Cancel();
		const FSessionAnswerRef Mine = F.GetMine();
		const FSessionAnswerRef Next = F.Host();
		TestEqual(TEXT("the player's session is not read yet"), F.Server->Count(ERoute::Current), 0);
		Joining->Release();
		TestEqual(TEXT("nor hosted while the leave is on its way"), F.Server->Count(ERoute::Host), 0);
		if (bShutDown)
		{
			F.Provider->Shutdown();
			TestTrue(TEXT("shut down: both are answered"), Mine->bAnswered && !Mine->Result.bSuccess && Next->bAnswered && !Next->Result.bSuccess);
			TestEqual(TEXT("sending nothing"), F.Server->Count(ERoute::Current) + F.Server->Count(ERoute::Host), 0);
			continue;
		}
		Leaving->Release();
		TestTrue(TEXT("the read then finds the player seated nowhere"), Mine->Succeeded() && Mine->Result.Value == nullptr);
		TestTrue(TEXT("and the host goes ahead"), Next->Succeeded() && F.Held() == Next->Result.Value);
		TestFalse(TEXT("the seat given up is gone"), Theirs->IsSeated(SessionPlayerA));
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionGivenUpLostTest, "ACallGivenUpWhoseAnswerIsLost_IsUndoneAllTheSame")
bool FFlockSessionGivenUpLostTest::RunTest(const FString& Parameters)
{
	FFlockHttpResponse Lost;
	Lost.Result = EFlockHttpResult::Timeout;
	{
		FSessionsFixture F;
		F.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
		FFlockRequestHandle Handle = F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer()));
		Handle.Cancel();
		Hosting->Response = Lost;
		Hosting->Release();
		TestFalse(TEXT("the session the server made is over"), F.Server->Sessions[0]->IsLive());
		TestNull(TEXT("and the game holds none"), F.Held());
	}
	{
		FSessionsFixture F;
		const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
		F.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> Joining = F.Server->HoldNext(ERoute::Join);
		FFlockRequestHandle Handle = F.Provider->JoinSession(Theirs->Code, Into(NewAnswer()));
		Handle.Cancel();
		Joining->Response = Lost;
		Joining->Release();
		TestTrue(TEXT("the seat the server gave is given up, the session goes on"), !Theirs->IsSeated(SessionPlayerA) && Theirs->IsLive());
	}
	{
		// Control: the server never got it, so the session held is still the player's.
		FSessionsFixture F;
		F.SignIn(SessionPlayerA);
		UFlockMultiplayerSession* First = F.Hosted(*this);
		F.Server->AnswerNext(ERoute::Host, Lost);
		const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
		FFlockRequestHandle Handle = F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer()));
		Handle.Cancel();
		Hosting->Release();
		TestTrue(TEXT("control: the session held is kept"), First != nullptr && F.Held() == First && F.Server->Sessions[0]->IsLive());
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionGivenUpBesideAnotherTest, "ACallGivenUp_LeavesTheSeatAnotherCallOnItsWayWon")
bool FFlockSessionGivenUpBesideAnotherTest::RunTest(const FString& Parameters)
{
	{
		// The same join asked twice, the first one given up.
		FSessionsFixture F;
		const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
		Theirs->bPublic = true;
		F.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> First = F.Server->HoldNext(ERoute::JoinById);
		const TSharedRef<FFlockFakePartyServer::FHeld> Second = F.Server->HoldNext(ERoute::JoinById);
		FFlockRequestHandle Handle = F.Provider->JoinSessionById(Theirs->Id, Into(NewAnswer()));
		const FSessionAnswerRef Kept = F.JoinById(Theirs->Id);
		Handle.Cancel();
		First->Release();
		Second->Release();
		TestTrue(TEXT("the player keeps the seat the other join asked for"), Theirs->IsSeated(SessionPlayerA));
		TestTrue(TEXT("and the game holds it"), Kept->Succeeded() && F.Held() != nullptr && F.Held() == Kept->Result.Value);
	}
	{
		// A host whose answer is lost, given up beside a join the server handled after it.
		FSessionsFixture F;
		const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
		F.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
		const TSharedRef<FFlockFakePartyServer::FHeld> Joining = F.Server->HoldNext(ERoute::Join);
		FFlockRequestHandle Handle = F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer()));
		const FSessionAnswerRef Kept = F.Join(Theirs->Code);
		Handle.Cancel();
		Hosting->Response = FFlockHttpResponse();
		Hosting->Response.Result = EFlockHttpResult::Timeout;
		Hosting->Release();
		Joining->Release();
		TestTrue(TEXT("the join's seat is kept"), Theirs->IsSeated(SessionPlayerA));
		TestTrue(TEXT("and held"), Kept->Succeeded() && F.Held() != nullptr && F.Held() == Kept->Result.Value);
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionLostAnswerGuessTest, "ALostAnswer_GivesUpOnlyASessionTheCallCouldHaveBrought")
bool FFlockSessionLostAnswerGuessTest::RunTest(const FString& Parameters)
{
	FFlockHttpResponse NeverArrived;
	NeverArrived.Result = EFlockHttpResult::ConnectionError;
	const auto GiveUp = [&NeverArrived](FSessionsFixture& F, ERoute Route, TFunction<FFlockRequestHandle()> Send)
	{
		F.Server->AnswerNext(Route, NeverArrived);
		const TSharedRef<FFlockFakePartyServer::FHeld> Held = F.Server->HoldNext(Route);
		FFlockRequestHandle Handle = Send();
		Handle.Cancel();
		Held->Release();
	};
	{
		// Seated meanwhile by the leader of the party: no host brings a session someone else hosts.
		FSessionsFixture F;
		const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
		F.Server->Joins(Theirs, SessionPlayerA);
		F.SignIn(SessionPlayerA);
		GiveUp(F, ERoute::Host, [&F]() { return F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer())); });
		TestTrue(TEXT("a host never leaves another player's session"), Theirs->IsSeated(SessionPlayerA));
		GiveUp(F, ERoute::JoinById, [&F]() { return F.Provider->JoinSessionById(TEXT("01SESSIONANOTHER"), Into(NewAnswer())); });
		TestTrue(TEXT("a join by id leaves no other session"), Theirs->IsSeated(SessionPlayerA));
		Theirs->bPublic = true;
		GiveUp(F, ERoute::Join, [&F]() { return F.Provider->JoinSession(TEXT("OTHER1"), Into(NewAnswer())); });
		TestTrue(TEXT("nor does a join by another code"), Theirs->IsSeated(SessionPlayerA));
	}
	{
		FSessionsFixture F;
		const FFlockFakeSessionServer::FSessionRef Match = F.Server->SeatedByMatch({ SessionPlayerA, SessionPlayerB });
		F.SignIn(SessionPlayerA);
		GiveUp(F, ERoute::Host, [&F]() { return F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer())); });
		GiveUp(F, ERoute::QuickJoin, [&F]() { return F.Provider->QuickJoin(FFlockMultiplayerSessionSettings(), Into(NewAnswer())); });
		TestTrue(TEXT("a match's session is no host's or quick join's"), Match->IsLive() && Match->IsSeated(SessionPlayerA));
	}
	{
		// Hosted before the game crashed, with a friend still in it: at worst the friend hosts on.
		FSessionsFixture F;
		const FFlockFakeSessionServer::FSessionRef Before = F.Server->HostedBy(SessionPlayerA);
		F.Server->Joins(Before, SessionPlayerB);
		F.SignIn(SessionPlayerA);
		GiveUp(F, ERoute::Host, [&F]() { return F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer())); });
		TestTrue(TEXT("a session with others in it is never ended for them on a guess"), Before->IsLive() && Before->IsSeated(SessionPlayerB));
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionLostJoinOfAMatchTest, "AJoinByCodeOfAMatchsSession_WhoseAnswerIsLost_IsLeft")
bool FFlockSessionLostJoinOfAMatchTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Match = F.Server->SeatedByMatch({ SessionPlayerB });
	Match->bPublic = true;
	F.SignIn(SessionPlayerA);
	const TSharedRef<FFlockFakePartyServer::FHeld> Joining = F.Server->HoldNext(ERoute::Join);
	FFlockRequestHandle Handle = F.Provider->JoinSession(Match->Code, Into(NewAnswer()));
	TestTrue(TEXT("precondition: seated by its code"), Match->IsSeated(SessionPlayerA));
	Handle.Cancel();
	Joining->Response = FFlockHttpResponse();
	Joining->Response.Result = EFlockHttpResult::Timeout;
	Joining->Release();
	TestFalse(TEXT("left: its code is the one asked for"), Match->IsSeated(SessionPlayerA));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionJoinReadsAGivenUpHostTest, "AJoinReadAgainWhileAHostIsGivenUp_IsNotAnsweredWithThatHostsSession")
bool FFlockSessionJoinReadsAGivenUpHostTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.SignIn(SessionPlayerA);
	const TSharedRef<FFlockFakePartyServer::FHeld> Joining = F.Server->HoldNext(ERoute::Join);
	const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
	const FSessionAnswerRef Joined = F.Join(Theirs->Code);
	FFlockRequestHandle Handle = F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer()));
	F.Server->AnswerNext(ERoute::Current, FFlockFakeSessionServer::Refused(404, TEXT("multiplayer.session_not_found")));
	F.GetMine();
	Handle.Cancel();
	Joining->Release();
	TestTrue(TEXT("answered with the session it joined, over since"),
		Joined->Succeeded() && Joined->Result.Value != nullptr && Joined->Result.Value->GetId() == Theirs->Id && Joined->Result.Value->HasEnded());
	Hosting->Release();
	TestFalse(TEXT("the host given up is over"), F.Server->Sessions[1]->IsLive());
	TestNull(TEXT("and none is held"), F.Held());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionJoinedAgainAfterLeaveTest, "ASessionJoinedAgainWhileItIsBeingLeft_StaysHeldWhenTheLeaveIsAnswered")
bool FFlockSessionJoinedAgainAfterLeaveTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	Theirs->bPublic = true;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Joined(*this, Theirs->Code);
	if (Session == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> Leaving = F.Server->HoldNext(ERoute::Leave);
	Session->Leave(Into(NewAnswer()));
	const FSessionAnswerRef Again = F.JoinById(Theirs->Id);
	Leaving->Release();
	TestTrue(TEXT("joined again"), Again->Succeeded() && Theirs->IsSeated(SessionPlayerA));
	TestTrue(TEXT("and held"), F.Held() != nullptr && !F.Held()->HasEnded());
	if (F.Held() != nullptr)
	{
		F.Held()->Leave(Into(NewAnswer()));
	}
	TestTrue(TEXT("control: left once more, it is over"), F.Held() == nullptr && !Theirs->IsSeated(SessionPlayerA));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionReadFromShutdownTest, "MySessionAskedFromTheAnswerAShutdownGives_IsNotSent")
bool FFlockSessionReadFromShutdownTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
	F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer())).Cancel();
	const FSessionAnswerRef Mine = NewAnswer();
	FFlockMultiplayerProvider* Provider = &F.Provider.Get();
	F.Provider->HostSession(FFlockMultiplayerSessionSettings(), [Provider, Mine](TFlockResult<UFlockMultiplayerSession*>)
	{
		Provider->GetMySession(Into(Mine));
	});
	F.Provider->Shutdown();
	TestTrue(TEXT("answered as failed"), Mine->bAnswered && !Mine->Result.bSuccess);
	TestEqual(TEXT("sending nothing"), F.Server->Count(ERoute::Current), 0);
	{
		FSessionsFixture NothingGivenUp;
		NothingGivenUp.SignIn(SessionPlayerA);
		NothingGivenUp.Provider->Shutdown();
		const FSessionAnswerRef After = NothingGivenUp.GetMine();
		TestTrue(TEXT("nor is one asked after the shutdown"), After->bAnswered && !After->Result.bSuccess && NothingGivenUp.Server->Count(ERoute::Current) == 0);
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionGivenUpWhileReadAgainTest, "AHostGivenUpWhileItIsReadAgain_IsEnded")
bool FFlockSessionGivenUpWhileReadAgainTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
	const FSessionAnswerRef Hosted = NewAnswer();
	FFlockRequestHandle Handle = F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(Hosted));
	F.Server->AnswerNext(ERoute::Current, FFlockFakeSessionServer::Refused(404, TEXT("multiplayer.session_not_found")));
	F.GetMine();
	const TSharedRef<FFlockFakePartyServer::FHeld> ReadingAgain = F.Server->HoldNext(ERoute::Current);
	Hosting->Release();
	TestTrue(TEXT("precondition: overtaken, so read again"), ReadingAgain->bArrived && !Hosted->bAnswered);
	Handle.Cancel();
	TestTrue(TEXT("answered as cancelled at once"), Hosted->bAnswered && Hosted->FailureType() == EFlockErrorType::Cancelled);
	ReadingAgain->Release();
	TestNull(TEXT("none held"), F.Held());
	TestFalse(TEXT("and the session is over"), F.Server->Sessions[0]->IsLive());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionUndoneForAnotherPlayerTest, "AGivenUpHostEndedAfterThePlayerChanged_LeavesTheNextPlayersSession")
bool FFlockSessionUndoneForAnotherPlayerTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
	const TSharedRef<FFlockFakePartyServer::FHeld> Ending = F.Server->HoldNext(ERoute::End);
	FFlockRequestHandle Handle = F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer()));
	Handle.Cancel();
	Hosting->Release();
	TestTrue(TEXT("precondition: being ended"), Ending->bArrived);
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.SignIn(SessionPlayerB);
	const FSessionAnswerRef Mine = F.Get(Theirs->Id);
	TestTrue(TEXT("precondition: the next player's session is held"), F.Held() != nullptr && F.Held() == Mine->Result.Value);
	Ending->Release();
	TestTrue(TEXT("and stays held"), F.Held() != nullptr && !F.Held()->HasEnded());
	{
		// Both players of this device joined the same session.
		FSessionsFixture Same;
		const FFlockFakeSessionServer::FSessionRef Shared = Same.Server->HostedBy(TEXT("player-c"));
		Same.Server->Joins(Shared, SessionPlayerB);
		Same.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> Joining = Same.Server->HoldNext(ERoute::Join);
		const TSharedRef<FFlockFakePartyServer::FHeld> Leaving = Same.Server->HoldNext(ERoute::Leave);
		FFlockRequestHandle Joined = Same.Provider->JoinSession(Shared->Code, Into(NewAnswer()));
		Joined.Cancel();
		Joining->Release();
		TestTrue(TEXT("precondition: being left"), Leaving->bArrived);
		Same.SignIn(SessionPlayerB);
		Same.Get(Shared->Id);
		TestTrue(TEXT("precondition: the next player holds that session"), Same.Held() != nullptr && Same.Held()->GetId() == Shared->Id);
		Leaving->Release();
		TestTrue(TEXT("the first player leaving it does not end it for the next"), Same.Held() != nullptr && !Same.Held()->HasEnded());
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionUndoAnswerLostTest, "TheSessionHeldEnds_WhenTheAnswerToEndingAGivenUpHostIsLost")
bool FFlockSessionUndoAnswerLostTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockSessionTestListener* Heard = F.Listen(F.Hosted(*this));
	const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
	const TSharedRef<FFlockFakePartyServer::FHeld> Ending = F.Server->HoldNext(ERoute::End);
	FFlockRequestHandle Handle = F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer()));
	Handle.Cancel();
	Hosting->Release();
	Ending->Response = FFlockHttpResponse();
	Ending->Response.Result = EFlockHttpResult::Timeout;
	Ending->Release();
	TestEqual(TEXT("the session the server gave up is over, before its next heartbeat"), Heard->Ended.Num(), 1);
	TestNull(TEXT("and not held"), F.Held());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionHostNotHandedOverTest, "AHostThatCannotBeHandedOver_IsEnded")
bool FFlockSessionHostNotHandedOverTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockSessionTestListener* Heard = F.Listen(F.Hosted(*this));
	const TSharedRef<FFlockFakePartyServer::FHeld> Before = F.Server->HoldNext(ERoute::Heartbeat);
	F.Advance(20.0);
	const FFlockHttpResponse StillSeated = Before->Response;
	Before->Release();
	const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
	const FSessionAnswerRef Hosted = F.Host();
	// A heartbeat sent after the host that the server answered before it.
	F.Server->AnswerNext(ERoute::Heartbeat, StillSeated);
	F.Advance(20.0);
	F.Server->AnswerNext(ERoute::Current, FFlockFakeSessionServer::Refused(500, TEXT("server.error")));
	Hosting->Release();
	TestTrue(TEXT("answered as failed"), Hosted->bAnswered && !Hosted->Result.bSuccess);
	TestFalse(TEXT("the session the game was not given is over"), F.Server->Sessions[1]->IsLive());
	TestEqualSensitive(TEXT("and so is the one it held"), Heard->EndedAs(), FString(TEXT("moved_to_another_session")));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionReadAgainWaitsTest, "MySessionReadAgain_WaitsForAJoinGivenUpMeanwhile")
bool FFlockSessionReadAgainWaitsTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.SignIn(SessionPlayerA);
	F.Hosted(*this);
	const TSharedRef<FFlockFakePartyServer::FHeld> Before = F.Server->HoldNext(ERoute::Heartbeat);
	F.Advance(20.0);
	const FFlockHttpResponse StillSeated = Before->Response;
	Before->Release();
	const TSharedRef<FFlockFakePartyServer::FHeld> Reading = F.Server->HoldNext(ERoute::Current);
	const FSessionAnswerRef Mine = F.GetMine();
	const TSharedRef<FFlockFakePartyServer::FHeld> Joining = F.Server->HoldNext(ERoute::Join);
	FFlockRequestHandle Handle = F.Provider->JoinSession(Theirs->Code, Into(NewAnswer()));
	Handle.Cancel();
	F.Server->AnswerNext(ERoute::Heartbeat, StillSeated);
	F.Advance(20.0);
	Reading->Release();
	TestEqual(TEXT("overtaken, but not read again yet"), F.Server->Count(ERoute::Current), 1);
	Joining->Release();
	TestTrue(TEXT("read once the seat is given up"), Mine->Succeeded() && Mine->Result.Value == nullptr);
	TestTrue(TEXT("the cancelled join left no seat"), !Theirs->IsSeated(SessionPlayerA) && F.Held() == nullptr);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionSignedOutInHandlerTest, "AHandlerThatSignsOut_HearsNoMoreOfThatReading")
bool FFlockSessionSignedOutInHandlerTest::RunTest(const FString& Parameters)
{
	for (const bool bSignsOut : { false, true })
	{
		FSessionsFixture F;
		F.SignIn(SessionPlayerA);
		UFlockSessionTestListener* Heard = F.Listen(F.Hosted(*this));
		F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
		F.Server->MakesHost(F.Server->Sessions[0], SessionPlayerB);
		if (bSignsOut)
		{
			Heard->AlsoInHandler = [&F]() { F.SignOut(); };
		}
		F.Advance(20.0);
		TestEqual(TEXT("precondition: heard of the players"), Heard->PlayersChanged, 1);
		TestEqual(bSignsOut ? TEXT("signed out: not told of the host") : TEXT("control: told of the host"), Heard->HostChanged, bSignsOut ? 0 : 1);
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionGivenUpEndTriedAgainTest, "AHostGivenUp_IsEndedAgainWhenTheFirstEndFails")
bool FFlockSessionGivenUpEndTriedAgainTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F(1);
	F.SignIn(SessionPlayerA);
	const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
	F.Server->AnswerNext(ERoute::End, FFlockFakeSessionServer::Refused(503, TEXT("server.unavailable")));
	FFlockRequestHandle Handle = F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(NewAnswer()));
	Handle.Cancel();
	Hosting->Release();
	FlockTestRetries::Pump();
	TestFalse(TEXT("the session is over"), F.Server->Sessions[0]->IsLive());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionOlderHostLandsLateTest, "AnOlderHostOrJoinAnsweredLate_LeavesTheNewerSessionHeld")
bool FFlockSessionOlderHostLandsLateTest::RunTest(const FString& Parameters)
{
	for (const bool bGivenUp : { false, true })
	{
		FSessionsFixture F;
		const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
		F.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
		const FSessionAnswerRef Older = NewAnswer();
		FFlockRequestHandle Handle = F.Provider->HostSession(FFlockMultiplayerSessionSettings(), Into(Older));
		UFlockMultiplayerSession* Newer = F.Joined(*this, Theirs->Code);
		if (bGivenUp)
		{
			Handle.Cancel();
		}
		Hosting->Release();
		const FString Which = bGivenUp ? TEXT(", the older one given up") : FString();
		TestTrue(TEXT("the server has the player in the newer one") + Which, Theirs->IsSeated(SessionPlayerA));
		TestTrue(TEXT("and so has the game") + Which, Newer != nullptr && F.Held() == Newer && !Newer->HasEnded());
		if (!bGivenUp)
		{
			TestTrue(TEXT("the older call is answered with where the player is"), Older->Succeeded() && Older->Result.Value == Newer);
		}
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionSeatOvertakenTest, "AHostOrJoinOvertakenByAReading_AnswersTheSessionAsItIsNow")
bool FFlockSessionSeatOvertakenTest::RunTest(const FString& Parameters)
{
	{
		FSessionsFixture F;
		F.SignIn(SessionPlayerA);
		UFlockMultiplayerSession* Session = F.Hosted(*this);
		F.Server->Sessions[0]->bPublic = true;
		const TSharedRef<FFlockFakePartyServer::FHeld> Joining = F.Server->HoldNext(ERoute::JoinById);
		const FSessionAnswerRef Again = F.JoinById(F.Server->Sessions[0]->Id);
		F.Server->Joins(F.Server->Sessions[0], SessionPlayerB);
		F.Advance(20.0);
		UFlockSessionTestListener* Heard = F.Listen(Session);
		Joining->Release();
		TestTrue(TEXT("joining the session held again answers it"), Again->Succeeded() && Again->Result.Value == Session);
		TestEqualSensitive(TEXT("the player who joined since is still there"), PlayersOf(Session), FString(TEXT("player-a,player-b")));
		TestEqual(TEXT("and nobody is told they went and came"), Heard->PlayersChanged, 0);
	}
	{
		// The session was over by the time the answer landed, and the read since says so.
		FSessionsFixture F;
		F.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
		const FSessionAnswerRef Hosted = F.Host();
		F.Server->Ends(F.Server->Sessions[0]);
		TestTrue(TEXT("precondition: seated nowhere"), F.GetMine()->Succeeded());
		Hosting->Release();
		TestTrue(TEXT("the host is answered with a session that is over, never with none"),
			Hosted->Succeeded() && Hosted->Result.Value != nullptr && Hosted->Result.Value->HasEnded());
		TestNull(TEXT("and it is not held"), F.Held());
	}
	{
		// Neither the reading before nor the one after can say: the host's own answer counts.
		FSessionsFixture F;
		F.SignIn(SessionPlayerA);
		const TSharedRef<FFlockFakePartyServer::FHeld> Hosting = F.Server->HoldNext(ERoute::Host);
		const FSessionAnswerRef Hosted = F.Host();
		F.Server->AnswerNext(ERoute::Current, FFlockFakeSessionServer::Refused(404, TEXT("multiplayer.session_not_found")));
		F.GetMine();
		F.Server->AnswerNext(ERoute::Current, FFlockFakeSessionServer::Refused(500, TEXT("server.error")));
		Hosting->Release();
		TestTrue(TEXT("a read that fails leaves the session hosted held"), Hosted->Succeeded() && F.Held() != nullptr && F.Held() == Hosted->Result.Value);
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionPublishOvertakenTest, "APublishOvertakenByAnOlderReading_StillShowsTheAddress_WhenReadingAfterwardsFails")
bool FFlockSessionPublishOvertakenTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> Before = F.Server->HoldNext(ERoute::Heartbeat);
	F.Advance(20.0);
	const FFlockHttpResponse WithNoAddress = Before->Response;
	Before->Release();
	const TSharedRef<FFlockFakePartyServer::FHeld> Publishing = F.Server->HoldNext(ERoute::Publish);
	const FSessionAnswerRef Published = F.Publish(Session, TEXT("custom"));
	// A heartbeat sent after the publish that the server answered before it.
	F.Server->AnswerNext(ERoute::Heartbeat, WithNoAddress);
	F.Advance(20.0);
	TestFalse(TEXT("precondition: no address yet"), Session->HasConnection());
	F.Server->AnswerNext(ERoute::Read, FFlockFakeSessionServer::Refused(500, TEXT("server.error")));
	Publishing->Release();
	TestTrue(TEXT("published"), Published->Succeeded());
	TestTrue(TEXT("and the session says how to reach the host"), Session->HasConnection());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionShutDownInEndedTest, "AHandlerThatShutsFlockDownWhileTheSessionMoves_LeavesNoneHeld")
bool FFlockSessionShutDownInEndedTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockSessionTestListener* Heard = F.Listen(F.Hosted(*this));
	Heard->AlsoInHandler = [&F]() { F.Provider->Shutdown(); };
	F.Host();
	TestEqual(TEXT("precondition: heard"), Heard->Ended.Num(), 1);
	TestNull(TEXT("none held after Flock shut down"), F.Held());
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionReadWhileGivenUpTest, "ASessionReadWhileItsSeatIsGivenUp_EndsAsLeft")
bool FFlockSessionReadWhileGivenUpTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	F.SignIn(SessionPlayerA);
	const TSharedRef<FFlockFakePartyServer::FHeld> Joining = F.Server->HoldNext(ERoute::Join);
	const TSharedRef<FFlockFakePartyServer::FHeld> Reading = F.Server->HoldNext(ERoute::Current);
	const TSharedRef<FFlockFakePartyServer::FHeld> Leaving = F.Server->HoldNext(ERoute::Leave);
	FFlockRequestHandle Handle = F.Provider->JoinSession(Theirs->Code, Into(NewAnswer()));
	// Asked before the join is given up, so it is on its way already and finds the player seated.
	const FSessionAnswerRef Mine = F.GetMine();
	Handle.Cancel();
	Joining->Release();
	Reading->Release();
	Leaving->Release();
	TestFalse(TEXT("the seat is given up"), Theirs->IsSeated(SessionPlayerA));
	TestNull(TEXT("the game holds no session the player is out of"), F.Held());
	if (TestTrue(TEXT("the read was answered"), Mine->bAnswered) && Mine->Result.bSuccess && Mine->Result.Value != nullptr)
	{
		TestEqualSensitive(TEXT("what it handed over ended as left"), Mine->Result.Value->GetEndReason(), FString(TEXT("left")));
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionQuickJoinGivenUpTest, "AQuickJoinGivenUp_LeavesTheSessionItFound")
bool FFlockSessionQuickJoinGivenUpTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Theirs = F.Server->HostedBy(SessionPlayerB);
	Theirs->bPublic = true;
	F.SignIn(SessionPlayerA);
	const TSharedRef<FFlockFakePartyServer::FHeld> Joining = F.Server->HoldNext(ERoute::QuickJoin);
	FFlockRequestHandle Handle = F.Provider->QuickJoin(FFlockMultiplayerSessionSettings(), Into(NewAnswer()));
	Handle.Cancel();
	Joining->Release();
	TestTrue(TEXT("the other player's session goes on"), Theirs->IsLive());
	TestFalse(TEXT("without this player"), Theirs->IsSeated(SessionPlayerA));
	return true;
}

// ---- hosting, finding and changing a session ----

FLOCK_SESSION_TEST(FFlockSessionSettingsWireTest, "HostSendsEachSettingGiven_AndTheSessionShowsThem")
bool FFlockSessionSettingsWireTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	const FSessionAnswerRef Made = F.HostWith(FFlockMultiplayerSessionSettings().SetPublic(true).SetOpenToNewPlayers(false).SetMode(TEXT("Duel"))
		.SetMap(TEXT("Dust")).SetMaxPlayers(4).SetData(FFlockCommandData().Set(TEXT("Level"), 3)).SetSameVersionOnly(false));
	if (!TestTrue(TEXT("hosted"), Made->Succeeded()))
	{
		return false;
	}
	const UFlockMultiplayerSession* Session = Made->Result.Value;
	TestTrue(TEXT("public"), Session->IsPublic());
	TestFalse(TEXT("closed to new players"), Session->IsOpenToNewPlayers());
	TestEqualSensitive(TEXT("its mode"), Session->GetMode(), FString(TEXT("Duel")));
	TestEqualSensitive(TEXT("its map"), Session->GetMap(), FString(TEXT("Dust")));
	TestEqualSensitive(TEXT("the body"), FlockTestAt(F.Server->Requests, 0).JsonBody,
		FString(TEXT("{\"visibility\":\"public\",\"joinable\":false,\"mode\":\"Duel\",\"map\":\"Dust\",\"max_players\":4,\"data\":{\"Level\":3},\"same_version_only\":false}")));

	const FSessionAnswerRef Plain = F.HostWith(FFlockMultiplayerSessionSettings());
	TestTrue(TEXT("none given: private, open, no mode or map"), Plain->Succeeded() && !Plain->Result.Value->IsPublic()
		&& Plain->Result.Value->IsOpenToNewPlayers() && Plain->Result.Value->GetMode().IsEmpty() && Plain->Result.Value->GetMap().IsEmpty());
	TestEqualSensitive(TEXT("and nothing sent"), FlockTestAt(F.Server->Requests, 1).JsonBody, FString(TEXT("{}")));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionBrowseTest, "BrowseListsTheSessionsAPlayerCanJoin_ByModeAndMap_InPages")
bool FFlockSessionBrowseTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.Server->HostedBy(SessionPlayerB);
	const FFlockFakeSessionServer::FSessionRef Older = F.Server->HostedBy(SessionPlayerC, 4);
	Older->bPublic = true;
	Older->Mode = TEXT("2v2 & more");
	Older->Map = TEXT("Dust");
	Older->Data->SetStringField(TEXT("Host"), TEXT("Ann"));
	const FFlockFakeSessionServer::FSessionRef Newer = F.Server->HostedBy(SessionPlayerD);
	Newer->bPublic = true;
	F.SignIn(SessionPlayerA);

	const auto All = F.Browse();
	if (!TestTrue(TEXT("read"), All->Succeeded()) || !TestEqual(TEXT("the two public ones"), All->Result.Value.Items.Num(), 2))
	{
		return false;
	}
	TestEqualSensitive(TEXT("newest first"), All->Result.Value.Items[0].Id, Newer->Id);
	TestFalse(TEXT("one page holds them"), All->Result.Value.bHasMore);
	TestNull(TEXT("browsing holds nothing"), F.Held());
	TestEqualSensitive(TEXT("asked"), FlockTestAt(F.Server->Requests, 0).Url, FString(TEXT("http://x/v1/multiplayer/sessions?page=1&limit=20")));

	const auto ByMode = F.Browse(TEXT("2v2 & more"), TEXT("Dust"));
	if (TestTrue(TEXT("a mode with a space and an ampersand reaches the server whole"), ByMode->Succeeded() && ByMode->Result.Value.Items.Num() == 1))
	{
		const FFlockMultiplayerSessionListing& Found = ByMode->Result.Value.Items[0];
		TestEqualSensitive(TEXT("its id"), Found.Id, Older->Id);
		TestEqualSensitive(TEXT("its host"), Found.HostPlayerId, SessionPlayerC);
		TestTrue(TEXT("its seats"), Found.MaxPlayers == 4 && Found.PlayersSeated == 1 && Found.FreeSeats == 3);
		TestEqualSensitive(TEXT("its mode"), Found.Mode, FString(TEXT("2v2 & more")));
		TestEqualSensitive(TEXT("its map"), Found.Map, FString(TEXT("Dust")));
		TestTrue(TEXT("its version"), Found.bSameVersionOnly && Found.GameVersionId == FFlockFakeSessionServer::GameBuild);
		FString Host;
		TestTrue(TEXT("its data"), Found.Data.TryGetString(TEXT("Host"), Host) && Host == TEXT("Ann"));
	}
	TestTrue(TEXT("another letter case is another map"), F.Browse(FString(), TEXT("dust"))->Result.Value.Items.Num() == 0);

	const auto First = F.Browse(FString(), FString(), 1, 1);
	TestTrue(TEXT("page 1 of 2"), First->Succeeded() && First->Result.Value.Items.Num() == 1 && First->Result.Value.Total == 2 && First->Result.Value.bHasMore);
	const auto Second = F.Browse(FString(), FString(), 2, 1);
	TestTrue(TEXT("page 2 of 2"), Second->Succeeded() && Second->Result.Value.Items.Num() == 1 && !Second->Result.Value.bHasMore);
	TestTrue(TEXT("a limit the server refuses is a failure"), F.Browse(FString(), FString(), 1, 51)->bAnswered && !F.Browse(FString(), FString(), 1, 51)->Result.bSuccess);
	F.SignOut();
	TestEqual(TEXT("signed out: refused"), F.Browse()->FailureType(), EFlockErrorType::Auth);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionJoinByIdTest, "JoinByIdTakesASeatInAPublicSession_AndIsToldWhyNot")
bool FFlockSessionJoinByIdTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Hidden = F.Server->HostedBy(SessionPlayerB);
	const FFlockFakeSessionServer::FSessionRef Shown = F.Server->HostedBy(SessionPlayerC);
	Shown->bPublic = true;
	F.SignIn(SessionPlayerA);
	TestTrue(TEXT("a private one is not found"), F.JoinById(Hidden->Id)->FailedWith(EFlockErrorCode::MultiplayerSessionNotFound));
	Shown->bJoinable = false;
	TestTrue(TEXT("a closed one says so"), F.JoinById(Shown->Id)->FailedWith(EFlockErrorCode::MultiplayerSessionClosed));
	Shown->bJoinable = true;
	const FSessionAnswerRef Joined = F.JoinById(Shown->Id);
	TestTrue(TEXT("a public one is joined and held"), Joined->Succeeded() && F.Held() == Joined->Result.Value && Shown->IsSeated(SessionPlayerA));
	const int32 Sent = F.Server->Requests.Num();
	TestEqual(TEXT("no id is refused here"), F.JoinById(FString())->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("sending nothing"), F.Server->Requests.Num(), Sent);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionQuickJoinTest, "QuickJoinSeatsThePlayerInTheFullestThatFits_OrHostsAPublicOne")
bool FFlockSessionQuickJoinTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Fuller = F.Server->HostedBy(SessionPlayerB);
	Fuller->bPublic = true;
	F.Server->Joins(Fuller, SessionPlayerC);
	F.Server->HostedBy(SessionPlayerD)->bPublic = true;
	F.SignIn(SessionPlayerA);
	const FSessionAnswerRef Found = F.QuickJoin(FFlockMultiplayerSessionSettings());
	TestTrue(TEXT("joined the fuller one"), Found->Succeeded() && Found->Result.Value->GetId() == Fuller->Id && !Found->Result.Value->IsHost());
	const FSessionAnswerRef Made = F.QuickJoin(FFlockMultiplayerSessionSettings().SetPublic(true).SetMap(TEXT("Dust")));
	TestTrue(TEXT("none on that map: hosts a public one"), Made->Succeeded() && Made->Result.Value->IsHost() && Made->Result.Value->IsPublic()
		&& Made->Result.Value->GetMap() == TEXT("Dust"));
	TestEqualSensitive(TEXT("what the server decides is not sent"), F.Server->RequestsTo(ERoute::QuickJoin).Last().JsonBody, FString(TEXT("{\"map\":\"Dust\"}")));
	const int32 Sent = F.Server->Requests.Num();
	for (const FFlockMultiplayerSessionSettings& Cannot : { FFlockMultiplayerSessionSettings().SetPublic(false), FFlockMultiplayerSessionSettings().SetOpenToNewPlayers(false) })
	{
		const FSessionAnswerRef Refused = F.QuickJoin(Cannot);
		TestTrue(TEXT("a private or closed one is refused, with the fix"), Refused->FailureType() == EFlockErrorType::Validation && Refused->Result.Error.Hint.Contains(TEXT("HostSession")));
	}
	TestEqual(TEXT("sending nothing"), F.Server->Requests.Num(), Sent);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionUpdateTest, "UpdateChangesWhatIsGivenOnly_AndEveryPlayerHearsIt")
bool FFlockSessionUpdateTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	const FSessionAnswerRef Made = F.HostWith(FFlockMultiplayerSessionSettings().SetMode(TEXT("Duel")).SetMap(TEXT("Dust")));
	UFlockMultiplayerSession* Session = Made->Result.Value;
	if (!TestNotNull(TEXT("precondition: hosted"), Session))
	{
		return false;
	}
	UFlockSessionTestListener* Heard = F.Listen(Session);
	TestTrue(TEXT("changed"), F.Update(Session, FFlockMultiplayerSessionSettings().SetMap(TEXT("dust")).SetPublic(true))->Succeeded());
	TestEqualSensitive(TEXT("only what was given is sent"), F.Server->RequestsTo(ERoute::Update).Last().JsonBody, FString(TEXT("{\"visibility\":\"public\",\"map\":\"dust\"}")));
	TestTrue(TEXT("the session shows it"), Session->IsPublic() && Session->GetMode() == TEXT("Duel"));
	TestTrue(TEXT("heard once, the session already up to date, a change of letter case alone counted"),
		Heard->SettingsChanged == 1 && Heard->SettingsSeen[0].Equals(TEXT("dust/S10001"), ESearchCase::CaseSensitive));

	F.Update(Session, FFlockMultiplayerSessionSettings().SetMap(FString()));
	TestTrue(TEXT("an empty map clears it"), Session->GetMap().IsEmpty() && F.Server->Sessions[0]->Map.IsEmpty());
	F.Update(Session, FFlockMultiplayerSessionSettings().SetData(FFlockCommandData().Set(TEXT("key"), 1)));
	const int32 Before = Heard->SettingsChanged;
	F.Update(Session, FFlockMultiplayerSessionSettings().SetData(FFlockCommandData().Set(TEXT("Key"), 1)));
	TestEqual(TEXT("data whose key changes letter case alone is a change"), Heard->SettingsChanged, Before + 1);
	F.Advance(20.0);
	TestEqual(TEXT("a reading that says the same raises nothing"), Heard->SettingsChanged, Before + 1);
	F.Server->Sessions[0]->bJoinable = false;
	F.Advance(20.0);
	TestTrue(TEXT("what another device changed is heard from the next reading"), Heard->SettingsChanged == Before + 2 && !Session->IsOpenToNewPlayers());
	TestEqual(TEXT("no player came or went"), Heard->PlayersChanged, 0);

	const int32 Sent = F.Server->Requests.Num();
	TestEqual(TEXT("nothing given is refused"), F.Update(Session, FFlockMultiplayerSessionSettings())->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("Same Version Only is refused"), F.Update(Session, FFlockMultiplayerSessionSettings().SetMap(TEXT("x")).SetSameVersionOnly(false))->FailureType(), EFlockErrorType::Validation);
	TestEqual(TEXT("sending nothing"), F.Server->Requests.Num(), Sent);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionTwoUpdatesTest, "OfTwoChangesAtOnce_TheSessionShowsTheServersLast_WhicheverIsAnsweredFirst")
bool FFlockSessionTwoUpdatesTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const TSharedRef<FFlockFakePartyServer::FHeld> Older = F.Server->HoldNext(ERoute::Update);
	const TSharedRef<FFlockFakePartyServer::FHeld> Newer = F.Server->HoldNext(ERoute::NewJoinCode);
	const FString OldCode = Session->GetJoinCode();
	const FSessionAnswerRef First = F.Update(Session, FFlockMultiplayerSessionSettings().SetMap(TEXT("dust")));
	const FSessionAnswerRef Second = F.NewJoinCode(Session);
	UFlockSessionTestListener* Heard = F.Listen(Session);
	Newer->Release();
	Older->Release();
	TestTrue(TEXT("both succeed"), First->Succeeded() && Second->Succeeded());
	TestTrue(TEXT("both changes show"), Session->GetMap() == TEXT("dust") && Session->GetJoinCode() != OldCode);
	TestEqual(TEXT("and the older never showed alone"), Heard->SettingsChanged, 1);

	// A change overtaken whose reading afterwards fails still succeeded: the server made it.
	const TSharedRef<FFlockFakePartyServer::FHeld> Overtaken = F.Server->HoldNext(ERoute::Update);
	const FSessionAnswerRef Third = F.Update(Session, FFlockMultiplayerSessionSettings().SetMap(TEXT("sand")));
	F.Advance(20.0);
	F.Server->AnswerNext(ERoute::Read, FFlockFakeSessionServer::Refused(500, TEXT("server.error")));
	Overtaken->Release();
	TestTrue(TEXT("succeeded, and said that the reading failed"), Third->Succeeded() && FFlockRecordingLogger::AnyContains(F.Log->Warnings, TEXT("reading it afterwards failed")));
	return true;
}

// Two requests on their way at once reach the server in either order, and the last to arrive is the one it keeps.
FLOCK_SESSION_TEST(FFlockSessionUpdatesInOrderTest, "UpdatesAreSentOneAtATime_InTheOrderTheyWereMade")
bool FFlockSessionUpdatesInOrderTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const auto MapOf = [](const TCHAR* Map) { return FFlockMultiplayerSessionSettings().SetMap(Map); };
	const TSharedRef<FFlockFakePartyServer::FHeld> Held = F.Server->HoldNext(ERoute::Update);
	const FSessionAnswerRef First = F.Update(Session, MapOf(TEXT("dust")));
	const FSessionAnswerRef GivenUp = MakeShared<FSessionAnswer>();
	FFlockRequestHandle Handle = Session->Update(MapOf(TEXT("sand")), Into(GivenUp));
	const FSessionAnswerRef Last = F.Update(Session, MapOf(TEXT("ice")));
	TestEqual(TEXT("only the first is on its way"), F.Server->Count(ERoute::Update), 1);
	Handle.Cancel();
	TestTrue(TEXT("one waiting its turn is given up at once"), GivenUp->bAnswered && GivenUp->FailureType() == EFlockErrorType::Cancelled);
	Held->Release();
	TestTrue(TEXT("both succeed"), First->Succeeded() && Last->Succeeded());
	TestEqual(TEXT("the one given up was never sent"), F.Server->Count(ERoute::Update), 2);
	TestTrue(TEXT("the server keeps the last"), F.Server->Sessions[0]->Map == TEXT("ice") && Session->GetMap() == TEXT("ice"));

	F.Server->AnswerNext(ERoute::Update, FFlockFakeSessionServer::Refused(500, TEXT("server.error")));
	const TSharedRef<FFlockFakePartyServer::FHeld> Failing = F.Server->HoldNext(ERoute::Update);
	const FSessionAnswerRef Failed = F.Update(Session, MapOf(TEXT("fire")));
	const FSessionAnswerRef After = F.Update(Session, MapOf(TEXT("fog")));
	Failing->Release();
	TestTrue(TEXT("one that fails holds up none after it"), Failed->bAnswered && !Failed->Result.bSuccess && After->Succeeded());

	// A completion that lets go of its own handle, as one that makes another update into the same variable does.
	const TSharedRef<FFlockFakePartyServer::FHeld> Slow = F.Server->HoldNext(ERoute::Update);
	F.Update(Session, MapOf(TEXT("snow")));
	const TSharedRef<FString> Note = MakeShared<FString>(TEXT("kept"));
	FString NoteAfterwards;
	FFlockRequestHandle Replaced;
	Replaced = Session->Update(MapOf(TEXT("rain")), [&Replaced, &NoteAfterwards, Note](TFlockResult<UFlockMultiplayerSession*>)
	{
		Replaced = FFlockRequestHandle();
		NoteAfterwards = *Note;
	});
	TestEqual(TEXT("precondition: held by the test, the call and nothing else"), Note.GetSharedReferenceCount() >= 2, true);
	Replaced.Cancel();
	TestEqual(TEXT("it runs to its end"), NoteAfterwards, FString(TEXT("kept")));
	Slow->Release();
	TestEqual(TEXT("and is let go once answered"), Note.GetSharedReferenceCount(), 1);

	// Another session's update waits for none of this one's.
	const TSharedRef<FFlockFakePartyServer::FHeld> Stuck = F.Server->HoldNext(ERoute::Update);
	F.Update(Session, MapOf(TEXT("mud")));
	const FSessionAnswerRef Orphan = F.Update(Session, MapOf(TEXT("clay")));
	UFlockMultiplayerSession* Next = F.Host()->Result.Value;
	if (!TestTrue(TEXT("precondition: another session is held"), Next != nullptr && Next != Session && Session->HasEnded()))
	{
		return false;
	}
	TestTrue(TEXT("the new session's update goes at once"), F.Update(Next, MapOf(TEXT("sea")))->Succeeded() && Next->GetMap() == TEXT("sea"));
	TestEqual(TEXT("one of a session that ended is refused at once"), F.Update(Session, MapOf(TEXT("x")))->FailureType(), EFlockErrorType::Validation);
	Stuck->Release();
	TestTrue(TEXT("the one left waiting is refused as ended"), Orphan->bAnswered && Orphan->Result.Error.Message.Contains(TEXT("ended")));
	Session = Next;

	const TSharedRef<FFlockFakePartyServer::FHeld> Ending = F.Server->HoldNext(ERoute::Update);
	F.Update(Session, MapOf(TEXT("lava")));
	const FSessionAnswerRef TooLate = F.Update(Session, MapOf(TEXT("moon")));
	const int32 Sent = F.Server->Count(ERoute::Update);
	F.SignOut();
	F.Frame();
	Ending->Release();
	TestTrue(TEXT("one waiting when the sign-in ended fails"), TooLate->bAnswered && !TooLate->Result.bSuccess);
	TestEqual(TEXT("and is never sent"), F.Server->Count(ERoute::Update), Sent);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionKickTest, "KickRemovesAPlayer_WhoseSessionEndsAsKicked_AndNewJoinCodeReplacesTheOld")
bool FFlockSessionKickTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	const FFlockFakeSessionServer::FSessionRef Served = F.Server->Sessions[0];
	F.Server->Joins(Served, SessionPlayerB);
	F.Advance(20.0);
	UFlockSessionTestListener* Heard = F.Listen(Session);
	TestTrue(TEXT("removed"), F.Kick(Session, SessionPlayerB)->Succeeded());
	TestTrue(TEXT("gone from the players, heard once"), PlayersOf(Session) == SessionPlayerA && Heard->PlayersChanged == 1);
	TestTrue(TEXT("a player not in it"), F.Kick(Session, SessionPlayerD)->FailedWith(EFlockErrorCode::MultiplayerTargetNotAParticipant));
	TestTrue(TEXT("the host themselves"), F.Kick(Session, SessionPlayerA)->FailedWith(EFlockErrorCode::MultiplayerCannotKickHost));
	TestEqual(TEXT("nobody named: refused here"), F.Kick(Session, FString())->FailureType(), EFlockErrorType::Validation);

	const FString Old = Session->GetJoinCode();
	TestTrue(TEXT("a new code"), F.NewJoinCode(Session)->Succeeded() && Session->GetJoinCode() == Served->Code && Session->GetJoinCode() != Old);
	TestEqual(TEXT("heard as a change of settings"), Heard->SettingsChanged, 1);

	FSessionsFixture Theirs;
	Theirs.SignIn(SessionPlayerB);
	const FFlockFakeSessionServer::FSessionRef Hosted = Theirs.Server->HostedBy(SessionPlayerC);
	UFlockMultiplayerSession* Seat = Theirs.Joined(*this, Hosted->Code);
	if (Seat != nullptr)
	{
		UFlockSessionTestListener* Removed = Theirs.Listen(Seat);
		Theirs.Server->Kicks(Hosted, SessionPlayerB);
		Theirs.Advance(20.0);
		TestEqualSensitive(TEXT("the removed player's session"), Removed->EndedAs(), FString(TEXT("kicked")));
		TestTrue(TEXT("and they cannot come back"), Theirs.Join(Hosted->Code)->FailedWith(EFlockErrorCode::MultiplayerKicked));
	}
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionReplacementsTest, "ReplacementPlayersFillAMatchsFreeSeats_OnTheTeamWithRoom")
bool FFlockSessionReplacementsTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Match = F.Server->SeatedByMatch({ SessionPlayerA, SessionPlayerB });
	Match->Seats[0].Team = 1;
	Match->Seats[1].Team = 2;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.GetMine()->Result.Value;
	if (!TestNotNull(TEXT("precondition: the match's session"), Session))
	{
		return false;
	}
	const auto TeamOf = [Session](const FString& PlayerId)
	{
		const TArray<FFlockMultiplayerSessionPlayer> Players = Session->GetPlayers();
		const FFlockMultiplayerSessionPlayer* Found = Players.FindByPredicate([&](const FFlockMultiplayerSessionPlayer& Each) { return Each.PlayerId == PlayerId; });
		return Found != nullptr ? Found->Team : -1;
	};
	TestTrue(TEXT("each on their team"), TeamOf(SessionPlayerA) == 1 && TeamOf(SessionPlayerB) == 2);
	TestFalse(TEXT("no search yet"), Session->HasReplacementSearch());
	UFlockSessionTestListener* Heard = F.Listen(Session);
	TestTrue(TEXT("no seat is free"), F.FindReplacements(Session)->FailedWith(EFlockErrorCode::MultiplayerNoOpenSeats));
	TestFalse(TEXT("so none started"), Session->HasReplacementSearch());

	F.Server->Leaves(Match, SessionPlayerB);
	TestTrue(TEXT("searching"), F.FindReplacements(Session, 90)->Succeeded());
	TestEqualSensitive(TEXT("the time limit sent"), F.Server->RequestsTo(ERoute::FindReplacements).Last().JsonBody, FString(TEXT("{\"time_limit_seconds\":90}")));
	FFlockReplacementSearch Search = Session->GetReplacementSearch();
	TestEqualSensitive(TEXT("open"), Search.Status, FString(FlockReplacementSearchStatuses::Open));
	TestEqual(TEXT("one seat to fill"), Search.SeatsOpen, 1);
	TestTrue(TEXT("until its time limit"), Search.ExpiresAt >= FDateTime(2026, 10, 7, 17, 40, 34) && Search.ExpiresAt < FDateTime(2026, 10, 7, 17, 40, 35));
	TestEqual(TEXT("heard once"), Heard->ReplacementSearchChanged, 1);
	F.Advance(20.0);
	TestEqual(TEXT("nothing changed since"), Heard->ReplacementSearchChanged, 1);

	const int32 PlayersBefore = Heard->PlayersChanged;
	F.Server->SeatsReplacement(Match, SessionPlayerC, 2);
	F.Advance(20.0);
	Search = Session->GetReplacementSearch();
	TestTrue(TEXT("filled, one seated"), Search.Status == FlockReplacementSearchStatuses::Filled && Search.SeatsFilled == 1 && Search.SeatsOpen == 0);
	TestEqual(TEXT("on the team with room"), TeamOf(SessionPlayerC), 2);
	TestTrue(TEXT("both heard"), Heard->ReplacementSearchChanged == 2 && Heard->PlayersChanged == PlayersBefore + 1);
	TestEqual(TEXT("not told as a change of settings"), Heard->SettingsChanged, 0);
	Match->Seats.Last().Team = 1;
	F.Advance(20.0);
	TestEqual(TEXT("a player moved to another team is heard"), Heard->PlayersChanged, PlayersBefore + 2);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionStopReplacementsTest, "StoppingASearchForReplacementsThatIsAlreadyOver_CountsAsStopped")
bool FFlockSessionStopReplacementsTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	const FFlockFakeSessionServer::FSessionRef Match = F.Server->SeatedByMatch({ SessionPlayerA, SessionPlayerB });
	F.Server->Leaves(Match, SessionPlayerB);
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.GetMine()->Result.Value;
	if (!TestNotNull(TEXT("precondition: the match's session"), Session))
	{
		return false;
	}
	F.FindReplacements(Session);
	TestEqualSensitive(TEXT("the queue's own search time"), F.Server->RequestsTo(ERoute::FindReplacements).Last().JsonBody, FString(TEXT("{}")));
	Match->Replacements = TEXT("expired");
	TestTrue(TEXT("counts as stopped"), F.StopReplacements(Session)->Succeeded());
	TestEqualSensitive(TEXT("read once to say what became of it"), Session->GetReplacementSearch().Status, FString(FlockReplacementSearchStatuses::Expired));
	TestFalse(TEXT("logged as no failed call"), FFlockRecordingLogger::AnyContains(F.Log->Errors, TEXT("Stop finding replacement players"))
		|| FFlockRecordingLogger::AnyContains(F.Log->Warnings, TEXT("Stop finding replacement players")));
	TestFalse(TEXT("the session goes on"), Session->HasEnded());

	F.Server->AnswerNext(ERoute::Read, FFlockFakeSessionServer::Refused(500, TEXT("server.error")));
	TestTrue(TEXT("stopped though the reading failed"), F.StopReplacements(Session)->Succeeded());

	TestTrue(TEXT("searching again"), F.FindReplacements(Session)->Succeeded() && Session->GetReplacementSearch().Status == FlockReplacementSearchStatuses::Open);
	TestTrue(TEXT("stopped"), F.StopReplacements(Session)->Succeeded());
	TestEqualSensitive(TEXT("by the host"), Session->GetReplacementSearch().Status, FString(FlockReplacementSearchStatuses::Cancelled));

	F.Server->MakesHost(Match, SessionPlayerB);
	TestTrue(TEXT("control: another refusal is a failure, and logged"), F.StopReplacements(Session)->FailedWith(EFlockErrorCode::MultiplayerNotHost)
		&& (FFlockRecordingLogger::AnyContains(F.Log->Errors, TEXT("Stop finding replacement players"))
			|| FFlockRecordingLogger::AnyContains(F.Log->Warnings, TEXT("Stop finding replacement players"))));
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionStopWhileFindingTest, "StoppingWhileAFindWaitsToBeTriedAgain_StartsNoSearchAfterwards")
bool FFlockSessionStopWhileFindingTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F(3);
	const FFlockFakeSessionServer::FSessionRef Match = F.Server->SeatedByMatch({ SessionPlayerA, SessionPlayerB });
	F.Server->Leaves(Match, SessionPlayerB);
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.GetMine()->Result.Value;
	if (!TestNotNull(TEXT("precondition: the match's session"), Session))
	{
		return false;
	}
	F.Server->AnswerNext(ERoute::FindReplacements, FFlockFakeSessionServer::Refused(503, TEXT("server.unavailable")));
	const FSessionAnswerRef Finding = F.FindReplacements(Session);
	TestFalse(TEXT("precondition: waiting to be tried again"), Finding->bAnswered);
	TestTrue(TEXT("stopped"), F.StopReplacements(Session)->Succeeded());
	FlockTestRetries::Pump();
	TestTrue(TEXT("the find is given up"), Finding->bAnswered && Finding->FailureType() == EFlockErrorType::Cancelled);
	TestEqual(TEXT("and never tried again"), F.Server->Count(ERoute::FindReplacements), 1);
	TestTrue(TEXT("so no search runs"), Match->Replacements.IsEmpty());

	// Asked twice, the first still waiting: the stop gives up both.
	const int32 Sent = F.Server->Count(ERoute::FindReplacements);
	F.Server->AnswerNext(ERoute::FindReplacements, FFlockFakeSessionServer::Refused(503, TEXT("server.unavailable")));
	F.FindReplacements(Session);
	TestTrue(TEXT("the second is answered at once"), F.FindReplacements(Session)->Succeeded());
	TestTrue(TEXT("stopped again"), F.StopReplacements(Session)->Succeeded());
	FlockTestRetries::Pump();
	TestEqual(TEXT("neither is sent again"), F.Server->Count(ERoute::FindReplacements), Sent + 2);
	TestFalse(TEXT("so none runs"), Match->Replacements == TEXT("open"));

	F.Server->AnswerNext(ERoute::FindReplacements, FFlockFakeSessionServer::Refused(503, TEXT("server.unavailable")));
	const FSessionAnswerRef Again = F.FindReplacements(Session);
	FlockTestRetries::Pump();
	TestTrue(TEXT("control: one not stopped is tried again"), Again->Succeeded() && Match->Replacements == TEXT("open"));

	const TSharedRef<FFlockFakePartyServer::FHeld> Reading = F.Server->HoldNext(ERoute::Read);
	Match->Replacements = TEXT("expired");
	const FSessionAnswerRef Stopping = F.StopReplacements(Session);
	TestFalse(TEXT("precondition: reading what became of it"), Stopping->bAnswered);
	F.SignOut();
	Reading->Release();
	TestTrue(TEXT("a sign-out meanwhile: answered once"), Stopping->bAnswered);
	return true;
}

FLOCK_SESSION_TEST(FFlockSessionNoReplacementsTest, "ReplacementPlayersAreRefusedForAHostedSession_AndForATimeLimitTheServerDoesNotTake")
bool FFlockSessionNoReplacementsTest::RunTest(const FString& Parameters)
{
	FSessionsFixture F;
	F.SignIn(SessionPlayerA);
	UFlockMultiplayerSession* Session = F.Hosted(*this);
	if (Session == nullptr)
	{
		return false;
	}
	for (const int32 Seconds : { -1, 14, 3601 })
	{
		const FSessionAnswerRef Refused = F.FindReplacements(Session, Seconds);
		TestEqual(FString::Printf(TEXT("%d seconds: refused here"), Seconds), Refused->FailureType(), EFlockErrorType::Validation);
		TestFalse(TEXT("with the fix"), Refused->Result.Error.Hint.IsEmpty());
	}
	TestEqual(TEXT("sending nothing"), F.Server->Count(ERoute::FindReplacements), 0);
	for (const int32 Seconds : { 15, 3600 })
	{
		TestTrue(TEXT("a session no queue made"), F.FindReplacements(Session, Seconds)->FailedWith(EFlockErrorCode::MultiplayerBackfillUnavailable));
	}
	F.Server->Sessions[0]->bJoinable = false;
	TestTrue(TEXT("a closed one"), F.FindReplacements(Session)->FailedWith(EFlockErrorCode::MultiplayerSessionClosed));
	return true;
}

#undef FLOCK_SESSION_TEST

#endif // WITH_AUTOMATION_TESTS
