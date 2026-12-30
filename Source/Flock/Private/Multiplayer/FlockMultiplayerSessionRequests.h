// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Auth/FlockAuthSession.h"
#include "Http/FlockProviderBase.h"
#include "Models/FlockCommandModels.h"
#include "Models/FlockMultiplayerModels.h"
#include "Multiplayer/FlockLiveUpdates.h"
#include "Multiplayer/Relay/FlockRelayLogin.h"

/**
 * The multiplayer session routes on the wire, each sent as the sign-in it was asked for or not at all: every attempt, retries
 * included, fails Cancelled without sending once that sign-in has ended. Every route is enveloped.
 */
class FFlockMultiplayerSessionRequests : public FFlockProviderBase
{
public:
	using FOnSession = TFunction<void(TFlockResult<FFlockMultiplayerSessionReading>)>;

	FFlockMultiplayerSessionRequests(const TSharedRef<FFlockHttpClient>& InClient, const FFlockRetryPolicy& InPolicy,
		const TSharedRef<IFlockLogger>& InLogger, const TSharedRef<FFlockAuthSession>& InSession, const FString& InVersionedApiUrl);

	/**
	 * Not retried: a lost answer may mean the session was made, and a second try would make another. PartyId seats that party's
	 * players with their leader; empty hosts alone. same_version_only is sent only as false.
	 */
	FFlockRequestHandle Host(int32 SignInNumber, const FFlockMultiplayerSessionSettings& Settings, const FString& PartyId, FOnSession OnComplete);

	/** Not retried: a lost answer may mean a session was made, as for Host. */
	FFlockRequestHandle QuickJoin(int32 SignInNumber, const FFlockMultiplayerSessionSettings& Settings, FOnSession OnComplete);

	/** Retried: joining a session the player is already seated in answers 200. */
	FFlockRequestHandle JoinById(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete);

	/** Mode and Map empty ask for any. */
	FFlockRequestHandle Browse(int32 SignInNumber, const FString& Mode, const FString& Map, int32 Page, int32 Limit,
		TFunction<void(TFlockResult<TFlockPage<FFlockMultiplayerSessionListing>>)> OnComplete);

	/**
	 * What changed for the player after Cursor (empty for the first request), held by the server for up to WaitSeconds. Never sent
	 * again by itself: one that ends without news is normal, and the next asks from the same place.
	 */
	FFlockRequestHandle WaitForUpdates(int32 SignInNumber, const FString& Cursor, int32 WaitSeconds,
		TFunction<void(TFlockResult<FFlockLiveUpdatesReading>)> OnComplete);

	/** Retried: the same settings given again change nothing. */
	FFlockRequestHandle Update(int32 SignInNumber, const FString& SessionId, const FFlockMultiplayerSessionSettings& Settings, FOnSession OnComplete);

	/** Not retried: after a lost answer the player is out, and a second try would say they hold no seat. */
	FFlockRequestHandle Kick(int32 SignInNumber, const FString& SessionId, const FString& PlayerId, FOnSession OnComplete);

	/** Retried: a second new code replaces the first. */
	FFlockRequestHandle NewJoinCode(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete);

	/**
	 * Retried: asking while a search is open changes nothing. One whose lost first try found the last player already is refused
	 * with "no open seats" on its retry. TimeLimitSeconds 0 leaves it out, for the queue's own.
	 */
	FFlockRequestHandle FindReplacementPlayers(int32 SignInNumber, const FString& SessionId, int32 TimeLimitSeconds, FOnSession OnComplete);

	/** Retried: "no search is open" after a lost answer is what stopping asks for (IsNoSearchOpen). */
	FFlockRequestHandle StopFindingReplacementPlayers(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete);
	static bool IsNoSearchOpen(const FFlockError& Failure) { return Failure.ErrorCode == EFlockErrorCode::MultiplayerBackfillNotFound; }

	/** Retried: joining a session the player is already seated in answers 200. */
	FFlockRequestHandle Join(int32 SignInNumber, const FString& JoinCode, FOnSession OnComplete);

	/** The session as it is now; readable by anyone who ever held a seat in it, session_not_found for anyone else. */
	FFlockRequestHandle Read(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete);

	/** The live session the player is seated in, found without its id; refused with session_not_found when seated nowhere. bTryOnce for a read repeated anyway. */
	FFlockRequestHandle ReadCurrent(int32 SignInNumber, FOnSession OnComplete, bool bTryOnce = false);

	/** The refusal says the player holds no seat in the session: it is over, the seat was given up, or the host removed them. */
	static bool IsOutOfTheSession(const FFlockError& Failure);

	/** Keeps the seat and answers the session as it is now; a second beat after a lost answer only keeps it again. */
	FFlockRequestHandle Heartbeat(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete);

	/** Retried: the caller reads "not a participant" after a lost answer as the leave having gone through. */
	FFlockRequestHandle Leave(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete);

	/**
	 * Not retried: after a lost answer the session is over, and a second try would say it was not found. bSendAgain is for a
	 * caller that only needs it over, whatever the answer.
	 */
	FFlockRequestHandle End(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete, bool bSendAgain = false);

	/** Not retried: after a lost answer the player no longer hosts, and a second try would be refused. */
	FFlockRequestHandle MakeHost(int32 SignInNumber, const FString& SessionId, const FString& PlayerId, FOnSession OnComplete);

	/** Retried: publishing the same connection again only moves its epoch. */
	FFlockRequestHandle PublishConnection(int32 SignInNumber, const FString& SessionId, const FFlockCommandData& Connection,
		FOnSession OnComplete);

	/**
	 * How to reach the signed-in player for its own seat, as {"mode": ..., ...}; only the host and the player read it, and it
	 * survives a host change. Sent once, never retried: the player connects whatever the answer.
	 */
	FFlockRequestHandle PublishSeatConnection(int32 SignInNumber, const FString& SessionId, const FFlockCommandData& Connection,
		FOnSession OnComplete);

	/** A failure IsExpectedFailure accepts is logged at Debug, not as an error. */
	FFlockRequestHandle RequestJoinToken(int32 SignInNumber, const FString& SessionId,
		TFunction<void(TFlockResult<FFlockMultiplayerSessionJoinToken>)> OnComplete, TFunction<bool(const FFlockError&)> IsExpectedFailure = nullptr);

	FFlockRequestHandle VerifyJoinToken(int32 SignInNumber, const FString& SessionId, const FString& Token,
		TFunction<void(TFlockResult<FFlockVerifiedJoinToken>)> OnComplete);

	/**
	 * The STUN servers Flock lists, asked with no session so a direct connection is not counted as relay use of the player's
	 * seat. Retried: a read. Each ask takes one of the player's relay requests a minute, so ask once a launch.
	 */
	FFlockRequestHandle ReadStunServers(int32 SignInNumber, TFunction<void(TFlockResult<FFlockStunServerList>)> OnComplete);

	/**
	 * Relay logins named with the session, counted against the player's seat (measured 2026-10-17): 429 seat_mint_limit past the
	 * seat's allowance, 429 mint_rate_limited past 12 asks a minute (every ask counts, refused ones too), 404 session_not_found
	 * when the player is not seated in it. Retried by the shared policy, as a read.
	 */
	FFlockRequestHandle RelayLogins(int32 SignInNumber, const FString& SessionId, TFunction<void(TFlockResult<FFlockRelayLoginList>)> OnComplete);

private:
	FString Url(const FString& Path) const { return FString::Printf(TEXT("%s/%s"), *VersionedApiUrl, *Path); }

	/** Only what Settings gives, so the server's defaults apply to the rest when hosting, and an update leaves it as it is. */
	static FFlockCommandData BodyOf(const FFlockMultiplayerSessionSettings& Settings);

	/**
	 * Sends one enveloped request as the given sign-in, under the retry policy (MaxRetriesOverride 0 sends it once), with the
	 * token read at each attempt.
	 */
	template <typename T>
	FFlockRequestHandle SendAs(int32 SignInNumber, const FString& Context, bool bIdempotent,
		TFunction<FFlockRequestHandle(const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<T>)> OnResult)> Send,
		TFunction<void(TFlockResult<T>)> OnComplete, TFunction<bool(const FFlockError&)> IsExpectedFailure = nullptr, int32 MaxRetriesOverride = -1);

	/** A POST of Json to RequestUrl, answered with the enveloped T. */
	template <typename T>
	FFlockRequestHandle PostAs(int32 SignInNumber, const FString& Context, bool bIdempotent, const FString& RequestUrl, const FString& Json,
		TFunction<void(TFlockResult<T>)> OnComplete, TFunction<bool(const FFlockError&)> IsExpectedFailure = nullptr, int32 MaxRetriesOverride = -1);

	TSharedRef<FFlockAuthSession> Session;
	FString VersionedApiUrl;
};
