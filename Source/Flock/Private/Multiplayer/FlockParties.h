// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Auth/FlockAuthSession.h"
#include "FlockLogger.h"
#include "Http/FlockRequestsInTurn.h"
#include "Models/FlockMultiplayerModels.h"
#include "Multiplayer/FlockCallsInOrder.h"
#include "Multiplayer/FlockGivenUpCalls.h"
#include "Multiplayer/FlockMatchmaking.h"
#include "Multiplayer/FlockMultiplayerSessions.h"
#include "Multiplayer/FlockParty.h"
#include "Multiplayer/FlockPartyRequests.h"
#include "Multiplayer/FlockRepeatingCalls.h"
#include "UObject/StrongObjectPtr.h"

/** One reading of the player's party, numbered when it was sent; bInParty false means the player is in none. */
struct FFlockPartyRead
{
	int32 Number = 0;
	int32 SignInNumber = 0;
	bool bInParty = false;
	FFlockPartyReading Party;
};

/** What one party refresh read: the party, then the player's own search ticket, which is how a member's game learns of the leader's search, then the player's own session. */
struct FFlockPartyRefresh
{
	FFlockPartyRead Party;
	FFlockMatchmakingTicketRead Ticket;
	/** The session the player is seated in, which is how a member's game learns of one the leader hosted; bFound false when it was not read. */
	FFlockNumberedSessionReading Session;
	/** Asked for by a live update, which may be about any of the three. */
	bool bAskedFor = false;
	bool bSessionReadFailed = false;
	double SessionRetryAfterSeconds = 0.0;
};

/**
 * The one owner of the player's party: at most one held per sign-in, changed only by the newest reading. Reads are
 * numbered when sent; one older than the newest applied reading, or than a change this game finished, changes nothing.
 * Game-thread only.
 */
class FFlockParties : public TSharedFromThis<FFlockParties>
{
public:
	static constexpr const TCHAR* RefreshCallName = TEXT("Party refresh");
	/** A read overtaken this many times in a row means the party is changing faster than it can be read. */
	static constexpr int32 MostReadsWhileThePartyChanges = 5;

	FFlockParties(const TSharedRef<FFlockPartyRequests>& InRequests, const TSharedRef<FFlockRepeatingCalls>& InRepeatingCalls,
		const TSharedRef<FFlockMatchmaking>& InMatchmaking, const TSharedRef<FFlockMultiplayerSessions>& InSessions,
		const TSharedRef<FFlockAuthSession>& InSession,
		const TSharedRef<IFlockLogger>& InLogger, double InRefreshIntervalSeconds);

	FFlockRequestHandle Create(TOptional<int32> MaxSize, const FFlockCommandData& Settings, FFlockOnParty OnComplete);
	FFlockRequestHandle Join(const FString& InviteCode, FFlockOnParty OnComplete);
	/** The player's party, read now, or null when the player is in none. */
	FFlockRequestHandle GetMine(FFlockOnParty OnComplete);

	FFlockRequestHandle Leave(UFlockParty* Party, FFlockOnParty OnComplete);
	FFlockRequestHandle Kick(UFlockParty* Party, const FString& PlayerId, FFlockOnParty OnComplete);
	FFlockRequestHandle MakeLeader(UFlockParty* Party, const FString& PlayerId, FFlockOnParty OnComplete);
	FFlockRequestHandle Update(UFlockParty* Party, TOptional<int32> MaxSize, const TOptional<FFlockCommandData>& Settings,
		FFlockOnParty OnComplete);
	FFlockRequestHandle Disband(UFlockParty* Party, FFlockOnParty OnComplete);

	/** The party's search for a match: started by the leader's game, waited for by a member's. */
	FFlockRequestHandle FindMatch(UFlockParty* Party, const FString& QueueName, const FFlockMatchmakingOptions& Options,
		FFlockOnMatchmakingResult OnComplete);
	bool IsSearching(const UFlockParty* Party) const;

	/** A session for the whole party, hosted by its leader's game. */
	FFlockRequestHandle HostSession(UFlockParty* Party, const FFlockMultiplayerSessionSettings& Settings, FFlockOnMultiplayerSession OnComplete);

	/** Ends the party of a sign-in that has ended; run once a frame. */
	void EndIfSignInEnded();

	/** Flock is shutting down: the party ends without a word to the game, and an answer still on its way holds nothing. */
	void StopForShutdown();

	int32 CurrentSignInNumber() const { return Session->GetSignInNumber(); }
	UFlockParty* GetHeld() const { return Held.Get(); }
	double GetRefreshIntervalSeconds() const { return RefreshIntervalSeconds; }
	const TSharedPtr<FFlockRepeatingCall>& GetRefreshForTesting() const { return Refresh; }

private:
	using FJoiningCalls = TFlockGivenUpCalls<FFlockPartyReading>;
	/** Leaves the party a create or join given up put the player in, unless the game holds it. */
	/** CouldHaveBrought says, for a call whose answer was lost, whether it could have put the player in the party they are in now. */
	FJoiningCalls::FUndo LeaveWhatItJoined(int32 SignInNumber, TFunction<bool(const FFlockPartyReading& Mine)> CouldHaveBrought);
	void LeaveUnlessHeld(const FString& PartyId, int32 SignInNumber, const TFunction<void()>& Done);
	bool HoldsParty(const FString& PartyId);

	/** A change keeps the party: once the server has it, the party is read again, so its events come from one place. */
	FFlockRequestHandle Change(UFlockParty* Party, TFunction<FFlockRequestHandle(FFlockPartyRequests::FOnParty)> Send,
		FFlockOnParty OnComplete);

	/** A failed change to a party the server no longer has for this player ends it; a finished one settles the reads before it. */
	bool TakeChangeAnswer(UFlockParty* Party, int32 SignInNumber, const TFlockResult<FFlockPartyReading>& Answer,
		const FFlockOnParty& OnComplete);

	/** A reading taken over by a newer one, or by a change finishing, is read again so the caller gets the server's latest. */
	void ReadUntilNewest(int32 SignInNumber, const FString& PartyId, const TSharedRef<FFlockRequestsInTurn>& Requests,
		int32 Attempt, TFunction<void(TFlockResult<FFlockPartyRead>)> OnRead);

	/** Numbered as it is sent: the number, not the order answers arrive in, says which reading is newer. */
	FFlockRequestHandle ReadNumbered(int32 SignInNumber, const FString& PartyId, TFunction<void(TFlockResult<FFlockPartyRead>)> OnRead);

	/** The one place a reading changes the party; holds the party when a call asked for it (PlayerId given), else returns the held one or null. */
	UFlockParty* Apply(const FFlockPartyRead& Read, const FString& PlayerId);

	/** The one place a reading changes the party, saying what changed without raising it. */
	UFlockParty* Take(const FFlockPartyRead& Read, const FString& PlayerId, FFlockPartyChanges& OutChanges);

	/** A party the game just got hold of is watched for its searches before it is handed over; the read goes through InTurn. */
	void Watched(UFlockParty* Party, const TSharedRef<FFlockRequestsInTurn>& InTurn, const FFlockOnParty& OnComplete);

	/** A refresh reads the party, then the player's own search ticket, then the player's own session unless this leader's game holds one. */
	FFlockRequestHandle ReadForRefresh(int32 SignInNumber, TFunction<void(TFlockResult<FFlockPartyRefresh>)> OnRead);

	/** The refresh's ticket is taken before the party's own events, so a handler of either finds both readings in place. */
	void TakeRefresh(const FFlockPartyRefresh& Refreshed);

	UFlockParty* Hold(int32 SignInNumber, const FString& PlayerId, const FFlockPartyReading& Reading, const TArray<FString>& MemberIds);

	/** A finished write is newer than every read sent before it; one answered for a sign-in that ended settles nothing. */
	void SettleReadsSentSoFar(int32 SignInNumber);

	/** Settles everything before raising the end, so a handler that calls back in finds the party over. */
	void End(UFlockParty* Party, EFlockPartyEndReason Reason, bool bRaise = true);

	/** The leave or disband of this party has its answer; one of another party started since stays remembered. */
	void ForgetEndingOf(const FString& PartyId);

	/** Why a party the player is found out of ended: this game's own leave or disband of that party, else a removal. */
	EFlockPartyEndReason EndingOf(const UFlockParty* Party) const;

	/** Also restarts a refresh a failure stopped, whenever the game asks for its party again. */
	void KeepRefreshing();
	void StopRefreshing();

	static void Answer(const FFlockOnParty& OnComplete, const TFlockResult<UFlockParty*>& Result);
	static FFlockError ShutDownError();
	static FString EndReasonName(EFlockPartyEndReason Reason);

	bool RequireSignedIn(int32& OutSignInNumber, FString& OutPlayerId, const FFlockOnParty& OnComplete) const;
	/** The sign-in a call was asked under ended, or Flock shut down, while its answer was on its way. */
	bool StillCurrent(int32 SignInNumber, const FFlockOnParty& OnComplete) const;
	static bool RequireRunning(const UFlockParty* Party, const FFlockOnParty& OnComplete);

	TSharedRef<FFlockPartyRequests> Requests;
	TSharedRef<FFlockRepeatingCalls> RepeatingCalls;
	/** The held party's updates, so the last one made is the one the server keeps; another party's wait for none of them. */
	TSharedRef<FFlockCallsInOrder> Updates = MakeShared<FFlockCallsInOrder>();
	TSharedRef<FFlockMatchmaking> Matchmaking;
	TSharedRef<FFlockMultiplayerSessions> Sessions;
	TSharedRef<FFlockAuthSession> Session;
	TSharedRef<IFlockLogger> Logger;
	double RefreshIntervalSeconds = 0.0;
	/** Kept alive by this while it is the player's. */
	TStrongObjectPtr<UFlockParty> Held;
	TSharedPtr<FFlockRepeatingCall> Refresh;
	/** The refresh on its way repeats one that could not read what changed. */
	bool bRefreshingOnceMore = false;
	int32 ReadsSent = 0;
	/** Reads numbered at or below this change nothing when they land. */
	int32 ReadsSettledThrough = 0;
	/** A leave or disband on its way, and the party it is for: a reading that finds the player out of that party is its doing, not a removal. */
	EFlockPartyEndReason EndingByThisGame = EFlockPartyEndReason::None;
	FString EndingPartyId;
	/** The party being left, once a join has put the player in it again. */
	FString JoinedAgainId;
	/** Creates and joins on their way: one sent after another was given up waits until that one's party is left, or it would be refused as already in a party. */
	TSharedRef<FJoiningCalls> JoiningCalls = MakeShared<FJoiningCalls>(ShutDownError());
	/** Flock shut down: an answer still on its way holds nothing. */
	bool bStopped = false;
};
