// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Auth/FlockAuthSession.h"
#include "FlockLogger.h"
#include "Http/FlockRequestsInTurn.h"
#include "Models/FlockMultiplayerModels.h"
#include "Multiplayer/FlockCallsInOrder.h"
#include "Multiplayer/FlockDirectAddresses.h"
#include "Multiplayer/FlockJoinChecksOnHost.h"
#include "Multiplayer/FlockGivenUpCalls.h"
#include "Multiplayer/FlockMultiplayerSession.h"
#include "Multiplayer/FlockMultiplayerSessionRequests.h"
#include "Multiplayer/FlockRepeatingCalls.h"
#include "Multiplayer/FlockTravelToSession.h"
#include "Multiplayer/Relay/FlockRelayConnection.h"
#include "Multiplayer/Relay/FlockRelayWays.h"
#include "UObject/StrongObjectPtr.h"

/** One reading of a session, numbered when it was sent; bFound false means "my session" found the player seated nowhere. */
struct FFlockNumberedSessionReading
{
	int32 Number = 0;
	int32 SignInNumber = 0;
	bool bFound = false;
	FFlockMultiplayerSessionReading Session;
};

/**
 * The one owner of the player's multiplayer session: at most one held per sign-in, changed only by the newest answer. Every
 * session route answers the whole session, so each answer is a reading; reads are numbered when sent, a finished change
 * settles the reads before it, and a reading with a lower host or connection epoch than the held one changes nothing (both
 * only grow). The held session is kept seated by heartbeats whose answers are readings too. Game-thread only.
 */
class FFlockMultiplayerSessions : public TSharedFromThis<FFlockMultiplayerSessions>
{
public:
	static constexpr const TCHAR* HeartbeatCallName = TEXT("Session heartbeat");
	/** The session read while a call waits for the host's address: heartbeats come every 20 s, too slow to wait on. */
	static constexpr const TCHAR* ConnectionWaitCallName = TEXT("Session connection wait");
	static constexpr double DefaultConnectionWaitSeconds = 2.0;
	/** The session read while its host takes players through its relay: a joining player's relay address is let in within seconds. */
	static constexpr const TCHAR* RelayedPlayersReadCallName = TEXT("Session read for relayed players");
	static constexpr double DefaultRelayedPlayersReadSeconds = 2.0;
	/** A read overtaken this many times in a row means the session is changing faster than it can be read. */
	static constexpr int32 MostReadsWhileTheSessionChanges = 5;

	FFlockMultiplayerSessions(const TSharedRef<FFlockMultiplayerSessionRequests>& InRequests,
		const TSharedRef<FFlockRepeatingCalls>& InRepeatingCalls, const TSharedRef<FFlockAuthSession>& InSession,
		const TSharedRef<IFlockLogger>& InLogger);

	/** PartyId hosts for that party, its leader the host and every member seated; empty hosts alone. */
	FFlockRequestHandle Host(const FFlockMultiplayerSessionSettings& Settings, const FString& PartyId, FFlockOnMultiplayerSession OnComplete,
		const TSharedPtr<FString>& HostedId = nullptr);
	FFlockRequestHandle Join(const FString& JoinCode, FFlockOnMultiplayerSession OnComplete);
	FFlockRequestHandle JoinById(const FString& SessionId, FFlockOnMultiplayerSession OnComplete);
	FFlockRequestHandle QuickJoin(const FFlockMultiplayerSessionSettings& Settings, FFlockOnMultiplayerSession OnComplete);
	FFlockRequestHandle Browse(const FString& Mode, const FString& Map, int32 Page, int32 Limit,
		TFunction<void(TFlockResult<FFlockMultiplayerSessionListPage>)> OnComplete);
	/** A session the player holds or once held a seat in, read now; one the player is no longer seated in comes back ended. */
	FFlockRequestHandle Get(const FString& SessionId, FFlockOnMultiplayerSession OnComplete);
	/** The session the player is seated in now, found without its id, or null when seated nowhere. */
	FFlockRequestHandle GetMine(FFlockOnMultiplayerSession OnComplete);

	FFlockRequestHandle Leave(UFlockMultiplayerSession* Session, FFlockOnMultiplayerSession OnComplete);
	FFlockRequestHandle End(UFlockMultiplayerSession* Session, FFlockOnMultiplayerSession OnComplete);
	FFlockRequestHandle MakeHost(UFlockMultiplayerSession* Session, const FString& PlayerId, FFlockOnMultiplayerSession OnComplete);
	FFlockRequestHandle Update(UFlockMultiplayerSession* Session, const FFlockMultiplayerSessionSettings& Settings, FFlockOnMultiplayerSession OnComplete);
	/** A player any reading shows removed is disconnected from this host's game at once (FFlockJoinChecksOnHost). */
	FFlockRequestHandle Kick(UFlockMultiplayerSession* Session, const FString& PlayerId, FFlockOnMultiplayerSession OnComplete);
	FFlockRequestHandle NewJoinCode(UFlockMultiplayerSession* Session, FFlockOnMultiplayerSession OnComplete);
	FFlockRequestHandle FindReplacementPlayers(UFlockMultiplayerSession* Session, int32 TimeLimitSeconds, FFlockOnMultiplayerSession OnComplete);
	FFlockRequestHandle StopFindingReplacementPlayers(UFlockMultiplayerSession* Session, FFlockOnMultiplayerSession OnComplete);

	/**
	 * The session the player is seated in, read for a party's refresh, which is how a member's game learns of a session its leader
	 * hosted for the party. Tried once: the next refresh asks again.
	 */
	FFlockRequestHandle ReadForParty(int32 SignInNumber, TFunction<void(TFlockResult<FFlockNumberedSessionReading>)> OnRead);
	/** Whether the reading found a session this game does not hold and TakeForParty leaves to a host, join or change still settling, so it is worth reading again. */
	bool LeavesToAnotherAnswer(const FFlockNumberedSessionReading& Read);
	/** Holds the session that reading brought when a member of the party hosts it and this game did not have it; null for any other. */
	UFlockMultiplayerSession* TakeForParty(const FFlockNumberedSessionReading& Read, const FString& PlayerId, const TArray<FFlockPartyMember>& Members);
	FFlockRequestHandle PublishConnection(UFlockMultiplayerSession* Session, const FString& Mode, const FFlockCommandData& Values,
		FFlockOnMultiplayerSession OnComplete);
	FFlockRequestHandle RequestJoinToken(UFlockMultiplayerSession* Session, TFunction<void(TFlockResult<FFlockMultiplayerSessionJoinToken>)> OnComplete);
	/**
	 * A join token the SDK keeps on hand for a player with its host, asked for in the background: the session ending on Flock before
	 * this game has heard (the host ended it a moment ago) is learned as the session's end, not logged as a failed call.
	 */
	FFlockRequestHandle RequestJoinTokenToKeepOnHand(UFlockMultiplayerSession* Session,
		TFunction<void(TFlockResult<FFlockMultiplayerSessionJoinToken>)> OnComplete);
	FFlockRequestHandle VerifyJoinToken(UFlockMultiplayerSession* Session, const FString& Token, TFunction<void(TFlockResult<FString>)> OnComplete);

	/** Publishes how to reach this device directly on Port: its public address or, unknown, its LAN address, and both as found. */
	FFlockRequestHandle PublishDirectConnection(UFlockMultiplayerSession* Session, int32 Port, FFlockOnMultiplayerSession OnComplete);

	/**
	 * Answers the session once the host has published how to reach it, once the session has ended, or with neither once
	 * TimeoutSeconds have passed; the session is read every 2 s meanwhile. A host change clears the address without ending it.
	 */
	FFlockRequestHandle WaitForConnection(UFlockMultiplayerSession* Session, double TimeoutSeconds, FFlockOnMultiplayerSession OnComplete);

	/** Where this device connects to reach the session's direct host: its LAN address when sharing its public address, the published one otherwise. */
	FFlockRequestHandle FindDirectAddress(UFlockMultiplayerSession* Session, TFunction<void(TFlockResult<FFlockDirectAddress>)> OnComplete);

	/**
	 * As FindDirectAddress, also saying whether this device shares the host's public address (both known and equal): the only
	 * sign that a player may be on the host's network, which a host that knew only its LAN address does not give.
	 */
	using FOnDirectAddressFound = TFunction<void(TFlockResult<FFlockDirectAddress> Found, bool bSharesTheHostsPublicAddress)>;
	FFlockRequestHandle FindDirectAddressForTravel(UFlockMultiplayerSession* Session, FOnDirectAddressFound OnComplete);

	/**
	 * Publishes this host's address on Relay and the relay server it is on (mode relay), and with bWithDirectAddresses also how
	 * players on its network reach it on Port, so they skip the relay. Host only.
	 */
	FFlockRequestHandle PublishRelayConnection(UFlockMultiplayerSession* Session, const TSharedRef<FFlockRelayConnection>& OnTheRelay, int32 Port,
		bool bWithDirectAddresses, FFlockOnMultiplayerSession OnComplete);

	/**
	 * Publishes this player's address on Relay for its own seat, so a host's relay that gives each address an IP of its own lets
	 * it in; answered at once when its seat already says it. Sent once, never retried.
	 */
	FFlockRequestHandle PublishSeatRelayAddress(UFlockMultiplayerSession* Session, const TSharedRef<FFlockRelayConnection>& OnTheRelay,
		FFlockOnMultiplayerSession OnComplete);

	/** The host opens its level listening and publishes; a player waits for that and travels to the host (FFlockTravels). */
	FFlockRequestHandle TravelToSession(UFlockMultiplayerSession* Session, UObject* WorldContextObject, const FFlockTravelToSessionOptions& Options,
		TFunction<void(TFlockResult<FFlockTravelToSessionResult>)> OnComplete);

	using FOnRelayOpened = TFunction<void(TFlockRelayResult<TSharedPtr<FFlockRelayConnection>>)>;

	/**
	 * The player's address on Flock's relay for this session, opened once and shared by every caller until it fails or the
	 * session ends, which closes it before Ended is raised. On Server ("name:port", the server the host uses, matched by its name
	 * over any way in) when one is named, else on the first way in to a relay Flock lists that opens (UDP, then TCP, then TLS:
	 * FFlockRelayWays). Cancelling a caller's handle stops only its own wait. Internal: for the engine plug-in and the harness's
	 * real-player probe (exported, its header private).
	 */
	FLOCK_API FFlockRequestHandle OpenRelay(UFlockMultiplayerSession* Session, const FString& Server, FOnRelayOpened OnOpened);

	void SetRelayTimingForTesting(const FFlockRelayTiming& Timing) { RelayTiming = Timing; }
	void SetRelayedPlayersReadSecondsForTesting(double Seconds) { RelayedPlayersReadSeconds = Seconds; }
	const TSharedPtr<FFlockRepeatingCall>& GetRelayedPlayersReadForTesting() const { return RelayedPlayersRead; }
	/** The relay of the session that opened one, open, opening or stopped; null when none. */
	TSharedPtr<FFlockRelayConnection> GetRelayForTesting() const { return Relay.IsValid() ? Relay->Connection : nullptr; }
	/** The ways in the session's relay tried, or is trying; null when none was started. */
	TSharedPtr<FFlockRelayWays> GetRelayWaysForTesting() const { return Relay.IsValid() ? Relay->Ways : nullptr; }
	/** True once On Relay Lost was raised for the relay held now. */
	bool WasRelayLostToldForTesting() const { return Relay.IsValid() && Relay->bToldLost; }
	/** The relay bridge in use: the hosting's, or the player's to its host; null when none. Exported for the real-player probe. */
	FLOCK_API FFlockRelayBridge::FPtr GetRelayBridgeForTesting() const;

	/** The one owner of travels, made on first use. */
	FFlockTravels& GetTravels();

	/** The one owner of the host's check of joining players, made on first use. */
	FFlockJoinChecksOnHost& GetJoinChecks();
	/** The host's check of joining players, or null before anything used it. */
	const FFlockJoinChecksOnHost* FindJoinChecks() const { return JoinChecks.Get(); }

	/** Ends the session of a sign-in that has ended; run once a frame. */
	void EndIfSignInEnded();

	/** Answers the waits whose time has run out and moves the address searches on; run once a frame. */
	void MoveConnectingOn();

	FFlockDirectAddresses& GetDirectAddressesForTesting() { return *DirectAddresses; }
	void SetConnectionWaitSecondsForTesting(double Seconds) { ConnectionWaitSeconds = Seconds; }
	const TSharedPtr<FFlockRepeatingCall>& GetConnectionWaitForTesting() const { return ConnectionWait; }
	int32 GetConnectionWaitCountForTesting() const { return ConnectionWaiters.Num(); }

	/**
	 * The game is ending: gives the seat up without waiting, so the others see it at once rather than when the server stops
	 * hearing from it. The session ends as left, raising nothing. True when a leave was sent.
	 */
	bool LeaveForQuit();

	/** Flock is shutting down: the session ends without a word to the game, and an answer still on its way holds nothing. */
	void StopForShutdown();

	int32 CurrentSignInNumber() const { return AuthSession->GetSignInNumber(); }
	UFlockMultiplayerSession* GetHeld() const { return Held.Get(); }
	const TSharedPtr<FFlockRepeatingCall>& GetHeartbeatForTesting() const { return Heartbeat; }

private:
	/**
	 * The host's relay lets in each seated player's relay address its seat names, so a relay that gives each address an IP of its
	 * own carries that player's packets: an IP open, being opened or refused is skipped, and a refusal is told once. Run after
	 * each reading of the held session, the 2 s readings while the host takes players through its relay among them.
	 */
	void OpenTheRelayToSeatedPlayers(UFlockMultiplayerSession* Session);

	using FSeatingCalls = TFlockGivenUpCalls<FFlockMultiplayerSessionReading>;

	/** Whether a call whose answer was lost could have seated PlayerId in the session the server says they are in now. */
	using FCouldHaveBrought = TFunction<bool(const FFlockMultiplayerSessionReading& Mine, const FString& PlayerId)>;

	/**
	 * Sends a call that seats the player (hosting, or any way of joining) and holds the session it answers, or the one the player is
	 * in now when something newer overtook the answer. One the game cancels on its way leaves the player seated nowhere: a session it
	 * hosted is ended, one it joined is left.
	 */
	FFlockRequestHandle TakeASeat(TFunction<void(int32 SignInNumber, FFlockMultiplayerSessionRequests::FOnSession OnSent)> Send, bool bHosts,
		FCouldHaveBrought CouldHaveBrought, FFlockOnMultiplayerSession OnComplete);
	void ReadTheSeatNow(int32 SignInNumber, int32 Attempt, TFunction<void(TFlockResult<FFlockNumberedSessionReading>)> OnRead);
	FSeatingCalls::FUndo GiveTheSeatUp(int32 SignInNumber, const FString& PlayerId, bool bHosts, FCouldHaveBrought CouldHaveBrought);
	void GiveUpTheSeatIn(const FString& SessionId, int32 SignInNumber, const FString& PlayerId, bool bEnds, const TFunction<void()>& Done);
	bool HoldsSession(const FString& SessionId);
	/** A finished change is newer than every read sent before it; one answered for a sign-in that ended settles nothing. */
	void SettleReadsSentSoFar(int32 SignInNumber);

	/**
	 * A change keeps the session or ends it (end, the host leaving alone): its answer is the session as it now is, unless another
	 * answer came first. Which of the two the server gave last cannot be told then, so the session is read again.
	 */
	FFlockRequestHandle Change(UFlockMultiplayerSession* Session,
		TFunction<FFlockRequestHandle(FFlockMultiplayerSessionRequests::FOnSession)> Send, FFlockOnMultiplayerSession OnComplete);

	/** Sends a call about a held session; one the server no longer has the player in is over here too, read once to learn why. */
	template <typename T>
	void Ask(UFlockMultiplayerSession* Session, const TSharedRef<FFlockRequestsInTurn>& InTurn,
		TFunction<FFlockRequestHandle(TFunction<void(TFlockResult<T>)>)> Send, TFunction<void(TFlockResult<T>)> OnAnswer);

	/**
	 * The reading says why the session is over, and Refusal (the answer that found the player out of it, if one did) when it cannot
	 * be read; one overtaken by a newer answer leaves it to that answer. Then runs either way.
	 */
	void LearnWhyItEnded(UFlockMultiplayerSession* Session, const FFlockError& Refusal, const TSharedPtr<FFlockRequestsInTurn>& InTurn,
		TFunction<void()> Then);

	/** Why a reading says the session is no longer the player's, or empty while they hold a seat in it. */
	static FString EndingIn(const FFlockMultiplayerSessionReading& Reading, const FString& PlayerId);

	/** A running session always has its host seated, so a reading that lists nobody left its seats out and changes nothing. */
	static bool SaysNothingOfSeats(const FFlockMultiplayerSessionReading& Reading);

	/** A reading taken over by a newer one, or by a change finishing, is read again so the caller gets the server's latest. */
	void ReadUntilNewest(int32 SignInNumber, const FString& PlayerId, const FString& SessionId, const TSharedRef<FFlockRequestsInTurn>& InTurn,
		int32 Attempt, FFlockOnMultiplayerSession OnComplete);

	/** Numbered as it is sent: the number, not the order answers arrive in, says which reading is newer. An empty id reads "my session". */
	FFlockRequestHandle ReadNumbered(int32 SignInNumber, const FString& SessionId, TFunction<void(TFlockResult<FFlockNumberedSessionReading>)> OnRead,
		bool bTryOnce = false);

	/** The answer to a change is the newest reading: reads this sign-in sent before the change finished change nothing. */
	UFlockMultiplayerSession* TakeAnswerOfChange(const FFlockMultiplayerSessionReading& Reading, int32 SignInNumber, const FString& PlayerId);

	/** The one place a reading changes the session; holds it when a call asked for it (PlayerId given) and the player is seated. */
	UFlockMultiplayerSession* Take(const FFlockMultiplayerSessionReading& Reading, int32 SignInNumber, const FString& PlayerId);

	/** Settles everything before raising the end, so a handler that calls back in finds the session over. */
	void MarkEnded(UFlockMultiplayerSession* Session, const FString& Reason, bool bRaise = true);

	/** Keeps the held session seated at the interval its answers give; a new interval, or a call a failure stopped, starts them again. */
	void KeepHeartbeating();
	void StopHeartbeating();
	/** A heartbeat's answer is a reading like any other: numbered when sent, so an older one changes nothing. */
	FFlockRequestHandle HeartbeatNumbered(int32 SignInNumber, const FString& SessionId, TFunction<void(TFlockResult<FFlockNumberedSessionReading>)> OnRead);
	/** A heartbeat's or a waiting read's answer: a reading like any other, numbered when sent, so an older one changes nothing. */
	void TakeRepeatedReading(const FFlockNumberedSessionReading& Read);
	/** A seat the server no longer has ends the session, read once to learn why; any other refusal leaves the seat to time out. */
	void HeartbeatStopped(const FString& SessionId, const FFlockError& Failure);

	/** One call waiting for the host's address; it keeps its session alive until it is answered. */
	struct FConnectionWaiter
	{
		TStrongObjectPtr<UFlockMultiplayerSession> Session;
		double Deadline = 0.0;
		/** A host may wait for its own address; a player who becomes the host waits for nobody. */
		bool bHasStayedHost = false;
		FFlockOnMultiplayerSession OnComplete;
	};
	using FConnectionWaiterRef = TSharedRef<FConnectionWaiter>;

	/** Answers every wait whose session has the host's address, has ended or is now its player's to host; run after each reading is taken and each end. */
	void SettleWaits();
	/** Takes the waiter out, stops the reads when none is left, then answers it. */
	void AnswerWait(const FConnectionWaiterRef& Waiter, const TFlockResult<UFlockMultiplayerSession*>& Result);
	/** Reads the held session every 2 s while any call waits for its address; its answers are readings like a heartbeat's. */
	void KeepReadingForConnection();
	void StopReadingForConnection();
	/** The running call whose answers bring the held session up to date soonest: a wait's read, else the relayed players', else the heartbeat. */
	const TSharedPtr<FFlockRepeatingCall>& SessionReader() const;
	/** Has Reader hear changes to the held session while it is the session's reader. */
	void LetHear(const TSharedPtr<FFlockRepeatingCall>& Reader);
	/** Stops it; the read an update asked of it is left to the reader after it. */
	void StopReader(TSharedPtr<FFlockRepeatingCall>& Reader);
	/** Has the reader after it make the read an update asked of Stopped and it did not make. */
	void HandOn(const TSharedPtr<FFlockRepeatingCall>& Stopped);
	/** A seat the server no longer has ends the session; any other refusal leaves the wait to the heartbeats' answers. */
	void ConnectionWaitStopped(const FString& SessionId, const FFlockError& Failure);

	/**
	 * While the held session's host takes players through its relay (a bridge hears what arrives), the session is read every 2 s,
	 * so a joining player's relay address is let in within seconds; heartbeats alone come every 20 s. Run once a frame.
	 */
	void KeepReadingForRelayedPlayers();
	void StopReadingForRelayedPlayers();
	/** Not started again for this relay whatever the refusal: a seat the server no longer has ends the session; any other leaves it to the heartbeats. */
	void RelayedPlayersReadStopped(const FString& SessionId, const TWeakPtr<FFlockRelayConnection>& ReadFor, const FFlockError& Failure);

	/** One caller waiting for the session's relay. */
	struct FRelayWaiter
	{
		FOnRelayOpened OnOpened;
	};
	using FRelayWaiterRef = TSharedRef<FRelayWaiter>;

	/** The session's relay: Flock's logins, then the first way in that opens to the relay servers Flock lists (or to the one named). */
	struct FRelayOpening
	{
		FString SessionId;
		int32 SignInNumber = 0;
		/** The server named by the caller who started it, or empty for any. */
		FString ServerAsked;
		bool bDone = false;
		TFlockRelayResult<TSharedPtr<FFlockRelayConnection>> Result;
		/** The ways in being tried, until one is kept. */
		TSharedPtr<FFlockRelayWays> Ways;
		/** The relay open, once a way in was kept. */
		TSharedPtr<FFlockRelayConnection> Connection;
		/** The session's game was told this relay stopped working (On Relay Lost), once. */
		bool bToldLost = false;
		/** The STUN servers Flock listed, looked up once for every way tried. */
		TArray<FFlockRelayStunLookUp> StunServers;
		FFlockRequestHandle LoginsRead;
		TArray<FRelayWaiterRef> Waiters;
	};
	using FRelayOpeningRef = TSharedRef<FRelayOpening>;

	/** Waits for Opening, answering OnOpened through its own waiter; the handle cancels this wait alone. */
	FFlockRequestHandle WaitForRelay(const FRelayOpeningRef& Opening, FOnRelayOpened OnOpened);
	void StartRelay(UFlockMultiplayerSession* Session, const FString& Server);
	void RelayLoginsAnswered(const FRelayOpeningRef& Opening, const TFlockResult<FFlockRelayLoginList>& Answered);
	void FinishRelay(const FRelayOpeningRef& Opening, const TFlockRelayResult<TSharedPtr<FFlockRelayConnection>>& Result);
	/** The session's end gives its relay back: the logins' request cancelled, the relay closed, every caller answered Cancelled. */
	void CloseRelayOf(const UFlockMultiplayerSession* Session);
	/** Raises On Relay Lost once for the held session's relay that stopped with a reason after it had opened; run once a frame. */
	void TellARelayLost();

public:
	/**
	 * The host of Session is on another relay address than the one this player's bridge reaches (it lost its relay and opened
	 * another): On Relay Lost, so the game travels again, as for a relay of its own lost.
	 */
	void TellTheHostMovedOnTheRelay(UFlockMultiplayerSession* Session);

private:
	/** An opening that failed, or one whose relay has since stopped, opens again on the next call. */
	static bool HasFailed(const FRelayOpening& Opening);
	/** Whether an opening serves a caller who needs the relay on Server (by any way in to it); any server does for one who named none. */
	static bool IsOn(const FRelayOpening& Opening, const FString& Server);
	/** Why Flock's refusal of relay logins keeps the relay closed, each cause with its own reason. */
	static FFlockRelayFailure RelayLoginsRefused(const FFlockError& Failure);

	/** The leave of this session has its answer; a leave of another session started since stays remembered. */
	void ForgetLeaveOf(const FString& SessionId);

	/** Why a session the player is found out of ended: this game's own leave of that session, else what was found. */
	FString EndingOf(const UFlockMultiplayerSession* Session, const FString& Found) const;

	FFlockRequestHandle AskForAJoinToken(UFlockMultiplayerSession* Session, TFunction<void(TFlockResult<FFlockMultiplayerSessionJoinToken>)> OnComplete,
		TFunction<bool(const FFlockError&)> IsExpectedFailure);
	static FFlockError ShutDownError();
	/** False, with a Validation error naming the input, when the value is empty. */
	static bool IsGiven(const FString& Value, const TCHAR* Name, FFlockError& OutError);

	bool RequireSignedIn(int32& OutSignInNumber, FString& OutPlayerId, FFlockError& OutError) const;
	/** The sign-in a call was asked under ended, or Flock shut down, while its answer was on its way. */
	bool IsStillCurrent(int32 SignInNumber) const { return !bStopped && SignInNumber == CurrentSignInNumber(); }
	static bool IsRunning(const UFlockMultiplayerSession* Session, FFlockError& OutError);

	TSharedRef<FFlockMultiplayerSessionRequests> Requests;
	TSharedRef<FFlockRepeatingCalls> RepeatingCalls;
	/** The held session's updates, so the last one made is the one the server keeps; another session's wait for none of them. */
	TSharedRef<FFlockCallsInOrder> Updates = MakeShared<FFlockCallsInOrder>();
	TSharedRef<FFlockAuthSession> AuthSession;
	TSharedRef<IFlockLogger> Logger;
	/** Kept alive by this while it is the player's. */
	TStrongObjectPtr<UFlockMultiplayerSession> Held;
	TSharedPtr<FFlockRepeatingCall> Heartbeat;
	TSharedRef<FFlockDirectAddresses> DirectAddresses;
	TArray<FConnectionWaiterRef> ConnectionWaiters;
	TSharedPtr<FFlockRepeatingCall> ConnectionWait;
	double ConnectionWaitSeconds = DefaultConnectionWaitSeconds;
	/** Every Find Replacement Players since the last stop, which cancels them: one waiting to be tried again would start the search after it. */
	TArray<FFlockRequestHandle> FindingReplacements;
	TSharedPtr<FFlockRepeatingCall> RelayedPlayersRead;
	/** The relay the often read runs for, and one whose often read was refused (it is not started again for that relay). */
	TWeakPtr<FFlockRelayConnection> RelayedPlayersReadFor;
	TWeakPtr<FFlockRelayConnection> RelayedPlayersReadRefusedFor;
	double RelayedPlayersReadSeconds = DefaultRelayedPlayersReadSeconds;
	TSharedPtr<FFlockTravels> Travels;
	TSharedPtr<FFlockJoinChecksOnHost> JoinChecks;
	/** The relay of the session that opened one; the session's end closes it. */
	TSharedPtr<FRelayOpening> Relay;
	FFlockRelayTiming RelayTiming;
	int32 ReadsSent = 0;
	/** Reads numbered at or below this change nothing when they land. */
	int32 ReadsSettledThrough = 0;
	/** The session this game's leave is on its way for, or empty: a reading that finds the player out of it is that leave's doing. */
	FString LeavingSessionId;
	/** The session being left, once a call has seated the player in it again. */
	FString JoinedAgainId;
	/** Calls that seat the player: one sent after another was given up waits until that one's seat is given up too, and so does a read of the player's own session. */
	TSharedRef<FSeatingCalls> SeatingCalls = MakeShared<FSeatingCalls>(ShutDownError());
	/** Flock shut down: an answer still on its way holds nothing. */
	bool bStopped = false;
};
