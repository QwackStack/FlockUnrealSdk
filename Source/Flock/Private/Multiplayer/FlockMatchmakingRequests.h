// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Auth/FlockAuthSession.h"
#include "Http/FlockProviderBase.h"
#include "Http/FlockRequestsInTurn.h"
#include "Models/FlockCommandModels.h"
#include "Models/FlockMultiplayerModels.h"

/**
 * The matchmaking ticket routes on the wire, each sent as the sign-in it was asked for or not at all: every attempt, retries
 * included, fails Cancelled without sending once that sign-in has ended. Every route is enveloped; a search is read and
 * cancelled by its own player only.
 */
class FFlockMatchmakingRequests : public FFlockProviderBase, public TSharedFromThis<FFlockMatchmakingRequests>
{
public:
	using FOnTicket = TFunction<void(TFlockResult<FFlockMatchmakingTicketReading>)>;
	using FOnTicketsMade = TFunction<void(TFlockResult<FFlockMatchmakingTicketsMade>)>;

	FFlockMatchmakingRequests(const TSharedRef<FFlockHttpClient>& InClient, const FFlockRetryPolicy& InPolicy,
		const TSharedRef<IFlockLogger>& InLogger, const TSharedRef<FFlockAuthSession>& InSession, const FString& InVersionedApiUrl);

	/**
	 * Makes the search: one ticket per player in it (the party's members, or the player alone). Body is
	 * the request's, whole. Retried: a retry after a lost answer is refused as already queued, which the owner answers as
	 * a search left behind, so that refusal is not logged as a failure.
	 */
	FFlockRequestHandle Create(int32 SignInNumber, const TSharedRef<FJsonObject>& Body, FOnTicketsMade OnComplete);

	/** The ticket, with its match once there is one. With bTryOnce, a failure is not tried again. */
	FFlockRequestHandle Read(int32 SignInNumber, const FString& TicketId, FOnTicket OnComplete, bool bTryOnce = false);

	/**
	 * The player's search without its id: the one queued, else the latest, with its match once there is one. Refused
	 * ticket_not_found for a player who never searched, which the owner reads as an answer, so it is not logged as a failure.
	 * With bTryOnce, a failure is not tried again: a reading its caller repeats anyway, or one a party call waits for.
	 */
	FFlockRequestHandle ReadCurrent(int32 SignInNumber, FOnTicket OnComplete, bool bTryOnce = false);

	/** Every queue of the game, oldest first, read a page at a time when there are more than one read returns. They need only the API key: the list is the game's, so a 401 is a refused key, never a lapsed sign-in. */
	FFlockRequestHandle ReadQueues(TFunction<void(TFlockResult<TArray<FFlockMatchmakingQueue>>)> OnComplete);

	/**
	 * Cancels the search; any member's cancel stops the whole party's. Retried: a retry after a lost answer is refused as not
	 * cancelable, which the owner answers by reading how the search ended, so that refusal is not logged as a failure.
	 */
	FFlockRequestHandle Cancel(int32 SignInNumber, const FString& TicketId, FOnTicket OnComplete);

	/**
	 * Cancels the search of a sign-in that has ended, as the player it was, with the headers its last request here went out with.
	 * Sent once, with nobody waiting for the answer; one that fails leaves the search to end by itself.
	 */
	void CancelForEndedSignIn(int32 SignInNumber, const FString& TicketId);

private:
	/** Reads the next queues after those Read, one page of FFlockMatchmakingQueueNames::MostQueuesListed at a time. */
	void ReadMoreQueues(const TArray<FFlockMatchmakingQueue>& Read, const TSharedRef<FFlockRequestsInTurn>& InTurn,
		TFunction<void(TFlockResult<TArray<FFlockMatchmakingQueue>>)> OnComplete);

	FString Url(const FString& Path) const { return FString::Printf(TEXT("%s/%s"), *VersionedApiUrl, *Path); }

	/** Sends one enveloped matchmaking request as the given sign-in, under the retry policy. */
	template <typename T>
	FFlockRequestHandle SendAs(int32 SignInNumber, const FString& Context,
		TFunction<FFlockRequestHandle(const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<T>)> OnResult)> Send,
		TFunction<void(TFlockResult<T>)> OnComplete, TFunction<bool(const FFlockError&)> IsExpectedFailure = nullptr,
		int32 MaxRetriesOverride = -1);

	static FString ToJson(const TSharedRef<FJsonObject>& Object);

	/** What a sign-in's requests last went out with, a renewed token included. */
	struct FSentAs
	{
		int32 SignInNumber = 0;
		TMap<FString, FString> Headers;
	};

	/** The latest sign-in that sent a request, and the one before it, whose search may still be cancelled. */
	const TSharedRef<TArray<FSentAs>> SentAs = MakeShared<TArray<FSentAs>>();
	TSharedRef<FFlockAuthSession> Session;
	FString VersionedApiUrl;
};
