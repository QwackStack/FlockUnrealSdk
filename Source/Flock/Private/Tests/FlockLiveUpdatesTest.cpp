// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Http/FlockEndpoints.h"
#include "Multiplayer/FlockLiveUpdates.h"
#include "Tests/Support/FlockMatchmakingFixture.h"
#include "Tests/Support/FlockTestSpelling.h"

namespace FlockLiveUpdatesTestHelpers
{
	using namespace FlockMatchmakingTestHelpers;
	using FHeldRef = TSharedRef<FFlockFakePartyServer::FHeld>;

	/** The live updates route beside the matchmaking fake: a request with nothing new to tell is held until Tells, as the backend holds it. */
	struct FHoldingServer : public TSharedFromThis<FHoldingServer>
	{
		/** The query of each request for updates, and who sent it, in order. */
		TArray<FString> Asked;
		TArray<FString> Players;
		TOptional<FFlockHttpResponse> Refuses;
		bool bAnswersAtOnce = false;
		int32 CursorsForgotten = 0;
		/** Counts the renewals of a sign-in that reached no server; -1 lets them through. */
		int32 RenewalsNotReached = -1;

		bool IsHolding() const { return Held.IsValid(); }

		void Tells(const FString& Type, const FString& Id)
		{
			const FString IdName = Type.StartsWith(TEXT("session.")) ? TEXT("session_id") : Type.StartsWith(TEXT("ticket.")) ? TEXT("ticket_id") : TEXT("party_id");
			const int32 After = Updates.Num();
			Updates.Add(FString::Printf(TEXT("{\"type\":\"%s\",\"%s\":\"%s\"}"), *Type, *IdName, *Id));
			Answers(UpdatesAfter(After, false));
		}

		void Answers(const FFlockHttpResponse& Response)
		{
			if (const TSharedPtr<TFunction<void(FFlockHttpResponse)>> Answering = MoveTemp(Held))
			{
				Held.Reset();
				(*Answering)(Response);
			}
		}

		bool Takes(const FFlockHttpRequest& Request, const TFunction<void(FFlockHttpResponse)>& OnComplete, FFlockRequestHandle& OutHandle)
		{
			if (RenewalsNotReached >= 0 && Request.Url.EndsWith(FlockEndpoints::PlayerTokenRefresh))
			{
				++RenewalsNotReached;
				FFlockHttpResponse NotReached;
				NotReached.Result = EFlockHttpResult::ConnectionError;
				OnComplete(NotReached);
				return true;
			}
			FString Query;
			if (!Request.Url.Split(TEXT("/v1/live/updates?"), nullptr, &Query))
			{
				return false;
			}
			Asked.Add(Query);
			Players.Add(FFlockFakePartyServer::PlayerOf(Request));
			FString Cursor;
			const bool bHasCursor = Query.Split(TEXT("&after="), nullptr, &Cursor);
			const int32 After = FCString::Atoi(*Cursor);
			if (Refuses.IsSet())
			{
				OnComplete(Refuses.GetValue());
			}
			else if (!bHasCursor || CursorsForgotten > 0)
			{
				CursorsForgotten = bHasCursor ? CursorsForgotten - 1 : CursorsForgotten;
				OnComplete(UpdatesAfter(Updates.Num(), true));
			}
			else if (bAnswersAtOnce || After < Updates.Num())
			{
				OnComplete(UpdatesAfter(After, false));
			}
			else
			{
				const TSharedRef<TFunction<void(FFlockHttpResponse)>> Holding = MakeShared<TFunction<void(FFlockHttpResponse)>>(OnComplete);
				Held = Holding;
				const TWeakPtr<FHoldingServer> WeakSelf = AsShared();
				const TSharedRef<FFlockCancelToken> Token = MakeShared<FFlockCancelToken>();
				Token->Canceller = [WeakSelf, Holding]()
				{
					const TSharedPtr<FHoldingServer> Self = WeakSelf.Pin();
					if (Self.IsValid() && Self->Held == Holding)
					{
						Self->Held.Reset();
						FFlockHttpResponse Cancelled;
						Cancelled.Result = EFlockHttpResult::Cancelled;
						(*Holding)(Cancelled);
					}
				};
				OutHandle = FFlockRequestHandle(Token);
			}
			return true;
		}

	private:
		FFlockHttpResponse UpdatesAfter(int32 After, bool bResync) const
		{
			FFlockHttpResponse Response;
			Response.Result = EFlockHttpResult::Success;
			Response.StatusCode = 200;
			TArray<FString> New;
			for (int32 Index = After; Index < Updates.Num(); ++Index)
			{
				New.Add(Updates[Index]);
			}
			Response.Body = FString::Printf(TEXT("{\"result\":{\"cursor\":\"%d-0\",\"resync\":%s,\"events\":[%s]}}"), Updates.Num(),
				bResync ? TEXT("true") : TEXT("false"), *FString::Join(New, TEXT(",")));
			return Response;
		}

		TArray<FString> Updates;
		TSharedPtr<TFunction<void(FFlockHttpResponse)>> Held;
	};

	/** The multiplayer stack with live updates; parties and searches are read so rarely that only an update can bring a read. */
	struct FLiveFixture : public FMatchmakingFixture
	{
		static constexpr double Never = 6000.0;
		TSharedRef<FHoldingServer> Live = MakeShared<FHoldingServer>();

		explicit FLiveFixture(const FString& PlayerId, double PartyRefreshSeconds = Never)
			: FMatchmakingFixture(PartyRefreshSeconds)
		{
			const TSharedRef<FHoldingServer> LiveServer = Live;
			Server->TakesFirst = [LiveServer](const FFlockHttpRequest& Request, const TFunction<void(FFlockHttpResponse)>& OnComplete, FFlockRequestHandle& OutHandle)
			{
				return LiveServer->Takes(Request, OnComplete, OutHandle);
			};
			Matchmaking().SetCheckIntervalForTesting(Never);
			SignIn(PlayerId);
		}

		UFlockParty* MakeParty()
		{
			const FPartyCallRef Call = MakeShared<FPartyCall>();
			Provider->CreateParty(TOptional<int32>(), FFlockCommandData(), Into(Call));
			return Call->Party();
		}

		UFlockMultiplayerSession* HostSession()
		{
			Provider->HostSession(FFlockMultiplayerSessionSettings(), [](TFlockResult<UFlockMultiplayerSession*>) {});
			return HeldSession();
		}

		FFlockFakeSessionServer::FSessionRef OnServer(const FString& PlayerId) { return Server->Sessions->HostedBy(PlayerId); }

		/** Frames until a request is held, with everything the first answer had read again read. */
		bool Holding()
		{
			for (int32 Index = 0; Index < 10 && !(Live->IsHolding() && Index > 2); ++Index)
			{
				Advance(0.5);
			}
			return Live->IsHolding();
		}

		/** Time in small frames, as a game's. */
		void Pass(double Seconds)
		{
			for (double Passed = 0.0; Passed < Seconds; Passed += 0.1)
			{
				Advance(0.1);
			}
		}

		int32 PartyReads() const { return Server->Parties->Count(FFlockFakePartyServer::ERoute::Mine); }
	};
}

#define FLOCK_LIVE_UPDATES_TEST(Class, Name) IMPLEMENT_SIMPLE_AUTOMATION_TEST(Class, "Flock.Multiplayer.LiveUpdates." Name, \
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

using namespace FlockLiveUpdatesTestHelpers;
using ESessionRoute = FFlockFakeSessionServer::ERoute;

FLOCK_LIVE_UPDATES_TEST(FFlockLiveNothingHeldTest, "NothingIsAsked_WhileNothingIsHeld")
bool FFlockLiveNothingHeldTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	F.Pass(3.0);
	TestEqual(TEXT("nothing asked"), F.Live->Asked.Num(), 0);
	F.MakeParty();
	F.Pass(0.2);
	TestEqual(TEXT("control: asked once a party is held"), F.Live->Asked.Num(), 1);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveMemberTest, "AMemberWhoJoins_IsHeardAtOnce_AndTheNextRequestAsksFromThere")
bool FFlockLiveMemberTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	UFlockParty* Party = F.MakeParty();
	if (!TestNotNull(TEXT("made"), Party))
	{
		return false;
	}
	UFlockPartyTestListener* Heard = F.Listen(Party);
	if (!TestTrue(TEXT("held"), F.Holding()) || !TestTrue(TEXT("asked twice"), F.Live->Asked.Num() == 2))
	{
		return false;
	}
	TestEqualSensitive(TEXT("the first has no cursor"), F.Live->Asked[0], FString(TEXT("wait=20")));
	TestEqualSensitive(TEXT("the next has"), F.Live->Asked[1], FString(TEXT("wait=20&after=0-0")));

	F.Server->Parties->Joins(Party->GetId(), PlayerB);
	F.Live->Tells(TEXT("party.changed"), Party->GetId());
	F.Pass(2.1);
	TestEqual(TEXT("heard long before the refresh"), Heard->MembersChanged, 1);
	TestEqualSensitive(TEXT("asks from there"), F.Live->Asked.Last(), FString(TEXT("wait=20&after=1-0")));
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveMatchTest, "AMatch_IsHeardAtOnce_ByTheSearchAlone")
bool FFlockLiveMatchTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	F.MakeParty();
	F.Server->QueuedBy(FServer::DuelId, PlayerB);
	const FSearchAnswerRef Found = F.Find(FServer::Duel);
	const TSharedPtr<FServer::FTicket> Ticket = F.Server->QueuedTicketOf(PlayerA);
	if (!TestTrue(TEXT("held"), F.Holding()) || !TestTrue(TEXT("searching"), Ticket.IsValid() && !Found->bAnswered))
	{
		return false;
	}
	F.Pass(2.0);
	const int32 PartyReads = F.PartyReads();
	F.Server->FormMatches();
	F.Live->Tells(TEXT("ticket.changed"), Ticket->Id);
	F.Pass(2.1);
	TestTrue(TEXT("matched long before a check"), Found->Succeeded() && Found->Value().IsMatched());
	TestEqual(TEXT("the party leaves the search's ticket to its own check"), F.PartyReads(), PartyReads);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveLeadersSearchTest, "AMembersGame_HearsTheLeadersSearch_AndTheSeatItIsGiven")
bool FFlockLiveLeadersSearchTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerB);
	F.PartyOf(PlayerA, { PlayerB });
	UFlockParty* Party = F.MyParty(*this);
	if (Party == nullptr || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	UFlockPartyTestListener* Heard = F.Listen(Party);
	F.Pass(2.0);
	F.Server->QueuedBy(FServer::TrioId, PlayerA, F.Server->Parties->PartyOf(PlayerA));
	F.Live->Tells(TEXT("ticket.created"), F.Server->QueuedTicketOf(PlayerB)->Id);
	F.Pass(2.1);
	TestEqual(TEXT("the leader's search is heard"), Heard->SearchesStarted(), 1);
	const int32 Reads = F.PartyReads();
	F.Live->Tells(TEXT("session.changed"), TEXT("another"));
	F.Pass(2.1);
	TestEqual(TEXT("control: another session's change reads no party"), F.PartyReads(), Reads);
	F.Live->Tells(TEXT("session.seated"), TEXT("another"));
	F.Pass(2.1);
	TestEqual(TEXT("a seat given reads it"), F.PartyReads(), Reads + 1);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveSessionTest, "APlayerWhoJoinsTheSession_IsHeardAtOnce_AndAnotherSessionsChangeReadsNothing")
bool FFlockLiveSessionTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	UFlockMultiplayerSession* Session = F.HostSession();
	if (!TestNotNull(TEXT("hosted"), Session) || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.Pass(2.0);
	const int32 Before = F.Server->Sessions->Requests.Num();
	F.Live->Tells(TEXT("session.changed"), TEXT("another"));
	F.Pass(2.1);
	TestEqual(TEXT("another session's change reads nothing"), F.Server->Sessions->Requests.Num(), Before);

	F.Server->Sessions->Joins(F.Server->Sessions->Sessions.Last(), PlayerB);
	F.Live->Tells(TEXT("session.changed"), Session->GetId());
	F.Pass(2.1);
	TestEqual(TEXT("heard long before a heartbeat"), Session->GetPlayers().Num(), 2);
	return true;
}

// The read for a wait is the one that hears an update while it runs; the wait can end with the answer worked out before the change.
FLOCK_LIVE_UPDATES_TEST(FFlockLiveWaitEndsTest, "AnUpdateHeardAsAWaitForTheHostEnds_IsReadByTheHeartbeat")
bool FFlockLiveWaitEndsTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerB);
	const FFlockFakeSessionServer::FSessionRef OnServer = F.OnServer(PlayerA);
	F.Provider->JoinSession(OnServer->Code, [](TFlockResult<UFlockMultiplayerSession*>) {});
	UFlockMultiplayerSession* Session = F.HeldSession();
	if (!TestNotNull(TEXT("joined"), Session) || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.Pass(2.0);
	F.Provider->GetSessionsForTesting().SetConnectionWaitSecondsForTesting(0.2);
	bool bWaited = false;
	Session->WaitForConnection(30.f, [&bWaited](TFlockResult<UFlockMultiplayerSession*> Result) { bWaited = Result.bSuccess; });
	const FHeldRef Slow = F.Server->Sessions->HoldNext(ESessionRoute::Read);
	F.Server->Sessions->Publishes(OnServer, JsonOf(TEXT("{\"mode\":\"direct\",\"address\":\"203.0.113.9\",\"port\":7777}")).ToSharedRef());
	F.Pass(0.4);
	if (!TestTrue(TEXT("being read"), Slow->bArrived))
	{
		return false;
	}
	F.Server->Sessions->Joins(OnServer, PlayerC);
	F.Live->Tells(TEXT("session.changed"), Session->GetId());
	F.Pass(0.3);
	Slow->Release();
	TestTrue(TEXT("the wait ends"), bWaited);
	TestEqual(TEXT("control: that answer is from before C"), Session->GetPlayers().Num(), 2);
	F.Pass(1.0);
	TestEqual(TEXT("not within two seconds of the read before it, though another call makes it"), Session->GetPlayers().Num(), 2);
	F.Pass(1.1);
	TestEqual(TEXT("C is heard long before the next heartbeat"), Session->GetPlayers().Num(), 3);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveDuringChangeTest, "APlayerHeardWhileAChangeIsOnItsWay_IsReadAgain_AfterTheChangesOlderAnswer")
bool FFlockLiveDuringChangeTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	UFlockMultiplayerSession* Session = F.HostSession();
	if (!TestNotNull(TEXT("hosted"), Session) || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.Pass(2.1);
	const FHeldRef Change = F.Server->Sessions->HoldNext(ESessionRoute::Update);
	FFlockMultiplayerSessionSettings Settings;
	Settings.SetMap(TEXT("harbour"));
	bool bChanged = false;
	Session->Update(Settings, [&bChanged](TFlockResult<UFlockMultiplayerSession*> Result) { bChanged = Result.bSuccess; });
	const FHeldRef Heartbeat = F.Server->Sessions->HoldNext(ESessionRoute::Heartbeat);
	F.Server->Sessions->Joins(F.Server->Sessions->Sessions.Last(), PlayerB);
	F.Live->Tells(TEXT("session.changed"), Session->GetId());
	F.Pass(0.3);
	if (!TestTrue(TEXT("the change is made, and the session read for the update"), Change->bArrived && Heartbeat->bArrived))
	{
		return false;
	}
	Change->Release();
	TestTrue(TEXT("changed"), bChanged);
	Heartbeat->Release();
	F.Pass(2.1);
	TestEqual(TEXT("B is heard long before the next heartbeat"), Session->GetPlayers().Num(), 2);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveMemberDuringChangeTest, "AMemberHeardWhileAPartyChangeIsOnItsWay_IsReadAgain_AfterTheChangesOlderAnswer")
bool FFlockLiveMemberDuringChangeTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	UFlockParty* Party = F.MakeParty();
	if (!TestNotNull(TEXT("made"), Party) || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.Pass(2.1);
	const FHeldRef Change = F.Server->Parties->HoldNext(FFlockFakePartyServer::ERoute::Update);
	FFlockCommandData Settings;
	Settings.Set(TEXT("map"), TEXT("harbour"));
	Party->Update(TOptional<int32>(), Settings, [](TFlockResult<UFlockParty*>) {});
	const FHeldRef Refresh = F.Server->Parties->HoldNext(FFlockFakePartyServer::ERoute::Mine);
	F.Server->Parties->Joins(Party->GetId(), PlayerB);
	F.Live->Tells(TEXT("party.changed"), Party->GetId());
	F.Pass(0.3);
	if (!TestTrue(TEXT("the change is made, and the party read for the update"), Change->bArrived && Refresh->bArrived))
	{
		return false;
	}
	Change->Release();
	Refresh->Release();
	F.Pass(2.1);
	TestEqual(TEXT("B is heard long before the next refresh"), Party->GetMembers().Num(), 2);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveDroppedTest, "ARequestThatLostItsConnection_NeverReadsAsOffline")
bool FFlockLiveDroppedTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	F.MakeParty();
	if (!TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	FFlockHttpResponse Dropped;
	Dropped.Result = EFlockHttpResult::ConnectionError;
	F.Live->Answers(Dropped);
	TestFalse(TEXT("a request held for long is dropped by many a network that works"), F.Client->IsLikelyOffline());
	F.Pass(8.0);
	TestTrue(TEXT("asked again and held"), F.Live->IsHolding());
	F.Server->Parties->AnswerNext(FFlockFakePartyServer::ERoute::Mine, Dropped);
	F.GetMine();
	TestTrue(TEXT("control: any other request that lost it does"), F.Client->IsLikelyOffline());
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveHalfReadTest, "ARefreshThatCouldNotReadWhatChanged_GoesOnceMore_SoonAfter")
bool FFlockLiveHalfReadTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerB);
	F.PartyOf(PlayerA, { PlayerB });
	UFlockParty* Party = F.MyParty(*this);
	if (Party == nullptr || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	UFlockPartyTestListener* Heard = F.Listen(Party);
	F.Pass(2.1);
	F.Server->QueuedBy(FServer::TrioId, PlayerA, F.Server->Parties->PartyOf(PlayerA));
	F.Server->AnswerNext(FServer::ERoute::Current, FServer::Refused(500, TEXT("server.failed")));
	F.Live->Tells(TEXT("ticket.created"), F.Server->QueuedTicketOf(PlayerB)->Id);
	F.Pass(0.3);
	TestEqual(TEXT("precondition: the search could not be read"), Heard->SearchesStarted(), 0);
	F.Pass(2.1);
	TestEqual(TEXT("the leader's search is heard all the same"), Heard->SearchesStarted(), 1);

	F.Pass(2.1);
	const int32 Before = F.PartyReads();
	for (int32 Index = 0; Index < 5; ++Index)
	{
		F.Server->Sessions->AnswerNext(ESessionRoute::Current, FServer::Refused(500, TEXT("server.failed")));
	}
	F.Live->Tells(TEXT("session.seated"), TEXT("another"));
	F.Pass(9.0);
	TestEqual(TEXT("a server that keeps failing is asked once more, then at the interval"), F.PartyReads(), Before + 2);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveSeatWhileJoiningTest, "ASeatReadWhileAnotherJoinIsOnItsWay_IsReadAgain")
bool FFlockLiveSeatWhileJoiningTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerB);
	F.PartyOf(PlayerA, { PlayerB });
	UFlockParty* Party = F.MyParty(*this);
	if (Party == nullptr || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.Pass(2.1);
	const FHeldRef Joining = F.Server->Sessions->HoldNext(ESessionRoute::Join);
	F.Provider->JoinSession(TEXT("NOSUCH"), [](TFlockResult<UFlockMultiplayerSession*>) {});
	const FFlockFakeSessionServer::FSessionRef Leaders = F.OnServer(PlayerA);
	F.Server->Sessions->Joins(Leaders, PlayerB);
	F.Live->Tells(TEXT("session.seated"), Leaders->Id);
	F.Pass(0.3);
	TestNull(TEXT("precondition: left to the join on its way"), F.HeldSession());
	Joining->Release();
	F.Pass(2.1);
	TestTrue(TEXT("the join failed, and the leader's session is held soon after"), F.HeldSession() != nullptr && F.HeldSession()->GetId() == Leaders->Id);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveRefreshPauseTest, "APauseTheServerAskedARefreshFor_OutlivesTheParty")
bool FFlockLiveRefreshPauseTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	UFlockParty* Party = F.MakeParty();
	if (!TestNotNull(TEXT("made"), Party) || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.Pass(2.1);
	FFlockHttpResponse TooMany = FServer::Refused(429, TEXT("request.rate_limited"));
	TooMany.RetryAfterHeader = TEXT("40");
	F.Server->Parties->AnswerNext(FFlockFakePartyServer::ERoute::Mine, TooMany);
	F.Live->Tells(TEXT("party.changed"), Party->GetId());
	F.Pass(0.3);
	Party->Leave([](TFlockResult<UFlockParty*>) {});
	UFlockParty* Next = F.MakeParty();
	if (!TestNotNull(TEXT("another party"), Next))
	{
		return false;
	}
	const int32 Before = F.PartyReads();
	F.Server->Parties->Joins(Next->GetId(), PlayerB);
	F.Live->Tells(TEXT("party.changed"), Next->GetId());
	F.Pass(30.0);
	TestEqual(TEXT("not read before the server said"), F.PartyReads(), Before);
	F.Pass(11.0);
	TestEqual(TEXT("control: read once it is over"), Next->GetMembers().Num(), 2);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLivePauseAtStartTest, "APauseTheServerAskedARefreshFor_HoldsTheNextPartysOwnRefreshes")
bool FFlockLivePauseAtStartTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA, /*PartyRefreshSeconds*/ 10.0);
	UFlockParty* Party = F.MakeParty();
	if (!TestNotNull(TEXT("made"), Party) || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.Pass(2.1);
	FFlockHttpResponse TooMany = FServer::Refused(429, TEXT("request.rate_limited"));
	TooMany.RetryAfterHeader = TEXT("40");
	F.Server->Parties->AnswerNext(FFlockFakePartyServer::ERoute::Mine, TooMany);
	F.Live->Tells(TEXT("party.changed"), Party->GetId());
	F.Pass(0.3);
	Party->Leave([](TFlockResult<UFlockParty*>) {});
	F.MakeParty();
	const int32 Before = F.PartyReads();
	F.Pass(38.0);
	TestEqual(TEXT("not read before the server said, at the interval either"), F.PartyReads(), Before);
	F.Pass(3.0);
	TestEqual(TEXT("control: read once it is over"), F.PartyReads(), Before + 1);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLivePartPauseTest, "APauseTheServerAskedForWhileReadingTheSearch_HoldsTheSecondTry")
bool FFlockLivePartPauseTest::RunTest(const FString& Parameters)
{
	FFlockHttpResponse TooMany = FServer::Refused(429, TEXT("request.rate_limited"));
	TooMany.RetryAfterHeader = TEXT("40");
	for (const bool bTheSearch : { true, false })
	{
		const FString Label = bTheSearch ? TEXT("the search: ") : TEXT("the session: ");
		FLiveFixture F(PlayerB);
		F.PartyOf(PlayerA, { PlayerB });
		if (F.MyParty(*this) == nullptr || !TestTrue(Label + TEXT("held"), F.Holding()))
		{
			return false;
		}
		F.Pass(2.1);
		if (bTheSearch)
		{
			F.Server->AnswerNext(FServer::ERoute::Current, TooMany);
		}
		else
		{
			F.Server->Sessions->AnswerNext(ESessionRoute::Current, TooMany);
		}
		const int32 Before = F.PartyReads();
		F.Live->Tells(TEXT("session.seated"), TEXT("another"));
		F.Pass(38.0);
		TestEqual(Label + TEXT("read once, and not again before the server said"), F.PartyReads(), Before + 1);
		F.Pass(3.0);
		TestEqual(Label + TEXT("control: then once more"), F.PartyReads(), Before + 2);
	}
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveNextPartysSecondTryTest, "ASecondTryLeftOverFromOneParty_IsNotTakenFromTheNext")
bool FFlockLiveNextPartysSecondTryTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerB);
	F.PartyOf(PlayerA, { PlayerB });
	UFlockParty* Party = F.MyParty(*this);
	if (Party == nullptr || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.Pass(2.1);
	F.Server->AnswerNext(FServer::ERoute::Current, FServer::Refused(500, TEXT("server.failed")));
	F.Live->Tells(TEXT("session.seated"), TEXT("another"));
	F.Pass(0.3);
	Party->Leave([](TFlockResult<UFlockParty*>) {});
	F.MakeParty();
	F.Server->AnswerNext(FServer::ERoute::Current, FServer::Refused(500, TEXT("server.failed")));
	const int32 Before = F.PartyReads();
	F.Pass(8.0);
	TestEqual(TEXT("its first refresh could not read the search, and goes once more"), F.PartyReads(), Before + 2);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveReadersShareTest, "AnUpdateJustAfterAWaitForTheHostEnds_KeepsTwoSecondsFromTheWaitsRead")
bool FFlockLiveReadersShareTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerB);
	const FFlockFakeSessionServer::FSessionRef OnServer = F.OnServer(PlayerA);
	F.Provider->JoinSession(OnServer->Code, [](TFlockResult<UFlockMultiplayerSession*>) {});
	UFlockMultiplayerSession* Session = F.HeldSession();
	if (!TestNotNull(TEXT("joined"), Session) || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.Pass(2.1);
	F.Provider->GetSessionsForTesting().SetConnectionWaitSecondsForTesting(0.2);
	bool bWaited = false;
	Session->WaitForConnection(30.f, [&bWaited](TFlockResult<UFlockMultiplayerSession*> Result) { bWaited = Result.bSuccess; });
	F.Server->Sessions->Publishes(OnServer, JsonOf(TEXT("{\"mode\":\"direct\",\"address\":\"203.0.113.9\",\"port\":7777}")).ToSharedRef());
	F.Pass(0.4);
	if (!TestTrue(TEXT("the wait ended"), bWaited))
	{
		return false;
	}
	F.Server->Sessions->Joins(OnServer, PlayerC);
	F.Live->Tells(TEXT("session.changed"), Session->GetId());
	F.Pass(1.0);
	TestEqual(TEXT("not read again at once"), Session->GetPlayers().Num(), 2);
	F.Pass(1.1);
	TestEqual(TEXT("control: C is heard"), Session->GetPlayers().Num(), 3);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveBeforeJoinedTest, "APlayerHeardBeforeTheJoinIsAnswered_IsNotMissed")
bool FFlockLiveBeforeJoinedTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerB);
	F.MakeParty();
	if (!TestTrue(TEXT("held for the party"), F.Holding()))
	{
		return false;
	}
	const FFlockFakeSessionServer::FSessionRef OnServer = F.OnServer(PlayerA);
	const FHeldRef Joining = F.Server->Sessions->HoldNext(ESessionRoute::Join);
	F.Provider->JoinSession(OnServer->Code, [](TFlockResult<UFlockMultiplayerSession*>) {});
	F.Server->Sessions->Joins(OnServer, PlayerC);
	F.Live->Tells(TEXT("session.changed"), OnServer->Id);
	F.Pass(0.2);
	Joining->Release();
	UFlockMultiplayerSession* Session = F.HeldSession();
	if (!TestNotNull(TEXT("joined"), Session))
	{
		return false;
	}
	TestEqual(TEXT("precondition: the answer is from before C"), Session->GetPlayers().Num(), 2);
	F.Pass(2.1);
	TestEqual(TEXT("C is heard long before the first heartbeat"), Session->GetPlayers().Num(), 3);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLivePauseTest, "ThePauseTheServerAskedFor_OutlivesTheParty")
bool FFlockLivePauseTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	F.Live->Refuses = FServer::Refused(503, TEXT("live_updates.disabled"));
	F.Live->Refuses->RetryAfterHeader = TEXT("300");
	UFlockParty* Party = F.MakeParty();
	F.Pass(0.2);
	TestEqual(TEXT("asked"), F.Live->Asked.Num(), 1);
	Party->Leave([](TFlockResult<UFlockParty*>) {});
	F.Pass(0.2);
	TestNotNull(TEXT("another party"), F.MakeParty());
	F.Pass(20.0);
	TestEqual(TEXT("not asked again before the server said"), F.Live->Asked.Num(), 1);
	F.Live->Refuses.Reset();
	F.Advance(281.0);
	F.Pass(0.2);
	TestTrue(TEXT("control: asked again after it"), F.Live->Asked.Num() > 1);
	TestEqual(TEXT("a server with them switched off warns nobody: ") + FString::Join(F.Log->Warnings, TEXT(" | ")), F.Log->Warnings.Num(), 0);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveIntervalTest, "WhateverTheServerTells_ThePartyIsStillReadAtItsInterval")
bool FFlockLiveIntervalTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA, /*PartyRefreshSeconds*/ 5.0);
	F.MakeParty();
	if (!TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	int32 Before = F.PartyReads();
	F.Pass(15.2);
	TestEqual(TEXT("read at its interval while a request is held"), F.PartyReads(), Before + 3);
	TestTrue(TEXT("control: held all along, telling nothing"), F.Live->IsHolding());

	F.Live->Refuses = FServer::Refused(503, TEXT("live_updates.disabled"));
	F.Live->Refuses->RetryAfterHeader = TEXT("300");
	F.Live->Answers(F.Live->Refuses.GetValue());
	const int32 Asked = F.Live->Asked.Num();
	Before = F.PartyReads();
	F.Pass(15.2);
	TestEqual(TEXT("and while the server has them switched off"), F.PartyReads(), Before + 3);
	TestEqual(TEXT("not asked again before the server said"), F.Live->Asked.Num(), Asked);
	return true;
}

// A renewal that found no server ends the request with the 401 it began with.
FLOCK_LIVE_UPDATES_TEST(FFlockLiveNotRenewedTest, "ASignInThatCouldNotBeRenewed_IsAskedAgain_NotTakenForAServerWithoutLiveUpdates")
bool FFlockLiveNotRenewedTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	F.Live->Refuses = FServer::Refused(401, TEXT("auth.token_expired"));
	F.Live->RenewalsNotReached = 0;
	F.MakeParty();
	F.Pass(0.5);
	TestTrue(TEXT("a renewal was tried"), F.Live->RenewalsNotReached > 0);
	TestTrue(TEXT("control: still signed in"), F.HeldParty() != nullptr);
	F.Live->Refuses.Reset();
	F.Live->RenewalsNotReached = -1;
	F.Pass(8.0);
	TestTrue(TEXT("asked again and held"), F.Live->IsHolding());
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveWithoutTest, "AServerWithoutLiveUpdates_IsAskedOnce_AndThePartyIsStillRefreshed")
bool FFlockLiveWithoutTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA, /*PartyRefreshSeconds*/ 5.0);
	F.Live->Refuses = FServer::Refused(404, TEXT("request.not_found"));
	F.MakeParty();
	F.Pass(21.0);
	TestTrue(TEXT("refreshed at its interval"), F.PartyReads() >= 4);
	TestEqual(TEXT("asked once"), F.Live->Asked.Num(), 1);
	TestEqual(TEXT("and nobody is warned: ") + FString::Join(F.Log->Warnings, TEXT(" | ")), F.Log->Warnings.Num(), 0);
	F.SignOut();
	F.Frame();
	F.SignIn(PlayerB);
	F.MakeParty();
	F.Pass(0.3);
	TestEqual(TEXT("asked again for the next sign-in"), F.Live->Asked.Num(), 2);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveMissedTest, "UpdatesThatMayHaveBeenMissed_ReadEverythingAgain")
bool FFlockLiveMissedTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	UFlockParty* Party = F.MakeParty();
	if (!TestNotNull(TEXT("made"), Party) || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.Server->Parties->Joins(Party->GetId(), PlayerB);
	F.Live->CursorsForgotten = 1;
	// Nothing the party reads for, so only the answer after it can make it read.
	F.Live->Tells(TEXT("session.changed"), TEXT("nobody's"));
	F.Pass(3.2);
	TestEqual(TEXT("B is heard"), Party->GetMembers().Num(), 2);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveCrowdTest, "ChangesThatCrowd_AreReadEveryTwoSeconds_AndTheLastOneIsNeverMissed")
bool FFlockLiveCrowdTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	UFlockParty* Party = F.MakeParty();
	if (!TestNotNull(TEXT("made"), Party) || !TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.Pass(2.1);
	const int32 Before = F.PartyReads();
	// The read an update starts was worked out before C joined, so it is read again.
	const FHeldRef Slow = F.Server->Parties->HoldNext(FFlockFakePartyServer::ERoute::Mine);
	F.Server->Parties->Joins(Party->GetId(), PlayerB);
	F.Live->Tells(TEXT("party.changed"), Party->GetId());
	F.Advance(0.1);
	TestTrue(TEXT("being read"), Slow->bArrived);
	F.Server->Parties->Joins(Party->GetId(), PlayerC);
	F.Pass(1.1);
	F.Live->Tells(TEXT("party.changed"), Party->GetId());
	Slow->Release();
	F.Pass(0.6);
	TestEqual(TEXT("not within two seconds of the read before it"), F.PartyReads(), Before + 1);
	F.Pass(0.6);
	TestEqual(TEXT("then once"), F.PartyReads(), Before + 2);
	TestEqual(TEXT("C is heard"), Party->GetMembers().Num(), 3);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveHoldsNothingTest, "AServerThatHoldsNothing_IsAskedOnceASecondAtMost")
bool FFlockLiveHoldsNothingTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	F.Live->bAnswersAtOnce = true;
	F.MakeParty();
	F.Pass(3.5);
	TestTrue(TEXT("about once a second"), F.Live->Asked.Num() >= 3 && F.Live->Asked.Num() <= 4);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveLetsGoTest, "LeavingTheParty_OrQuitting_LetsGoOfTheRequest")
bool FFlockLiveLetsGoTest::RunTest(const FString& Parameters)
{
	{
		FLiveFixture F(PlayerA);
		UFlockParty* Party = F.MakeParty();
		if (!TestNotNull(TEXT("made"), Party) || !TestTrue(TEXT("held"), F.Holding()))
		{
			return false;
		}
		Party->Leave([](TFlockResult<UFlockParty*>) {});
		F.Frame();
		TestFalse(TEXT("let go"), F.Live->IsHolding());
		const int32 Asked = F.Live->Asked.Num();
		F.Pass(3.0);
		TestEqual(TEXT("and not asked again"), F.Live->Asked.Num(), Asked);
	}
	// Flock waits at the end of a game for requests on their way, which one held for 20 s would keep it from.
	FSubsystemFixture Real;
	const TSharedRef<FHoldingServer> Live = MakeShared<FHoldingServer>();
	Real.Server->TakesFirst = [Live](const FFlockHttpRequest& Request, const TFunction<void(FFlockHttpResponse)>& OnComplete, FFlockRequestHandle& OutHandle)
	{
		return Live->Takes(Request, OnComplete, OutHandle);
	};
	double Now = 1000.0;
	Real.Provider()->GetRepeatingCalls().SetClockForTesting([&Now]() { return Now; }, []() { return 0.5; });
	Real.Provider()->CreateParty(TOptional<int32>(), FFlockCommandData(), [](TFlockResult<UFlockParty*>) {});
	for (int32 Index = 0; Index < 5; ++Index)
	{
		Now += 0.5;
		Real.Provider()->TickForTesting();
	}
	TestTrue(TEXT("precondition: held"), Live->IsHolding());
	Real.Test->Deinitialize();
	TestFalse(TEXT("let go before the wait"), Live->IsHolding());
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveAnotherPlayerTest, "AnotherPlayer_AsksFromTheStart_AsThemselves")
bool FFlockLiveAnotherPlayerTest::RunTest(const FString& Parameters)
{
	FLiveFixture F(PlayerA);
	F.MakeParty();
	if (!TestTrue(TEXT("held"), F.Holding()))
	{
		return false;
	}
	F.SignIn(PlayerB);
	F.Pass(0.2);
	TestFalse(TEXT("let go"), F.Live->IsHolding());
	const int32 Asked = F.Live->Asked.Num();
	F.MakeParty();
	if (!TestTrue(TEXT("held for B"), F.Holding()) || !TestTrue(TEXT("asked"), F.Live->Asked.Num() > Asked))
	{
		return false;
	}
	TestEqualSensitive(TEXT("no cursor of the last player's"), F.Live->Asked[Asked], FString(TEXT("wait=20")));
	TestEqualSensitive(TEXT("as themselves"), F.Live->Players[Asked], PlayerB);
	return true;
}

FLOCK_LIVE_UPDATES_TEST(FFlockLiveWaitTest, "TheWaitEnds_WellBeforeTheGamesRequestTimeout")
bool FFlockLiveWaitTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("30 s"), FFlockLiveUpdates::WaitWithin(30.0), 20);
	TestEqual(TEXT("300 s"), FFlockLiveUpdates::WaitWithin(300.0), 20);
	TestEqual(TEXT("no timeout"), FFlockLiveUpdates::WaitWithin(0.0), 20);
	TestEqual(TEXT("10 s"), FFlockLiveUpdates::WaitWithin(10.0), 6);
	TestEqual(TEXT("1 s, in which nothing can be held"), FFlockLiveUpdates::WaitWithin(1.0), 0);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
