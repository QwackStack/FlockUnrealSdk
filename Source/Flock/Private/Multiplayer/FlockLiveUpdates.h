// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Auth/FlockAuthSession.h"
#include "FlockLogger.h"
#include "Multiplayer/FlockRepeatingCalls.h"

class FFlockMultiplayerSessionRequests;

/** One change the server tells of: which party, search or session changed, never what it now looks like. */
struct FFlockLiveUpdate
{
	FString Type;
	FString TicketId;
	FString SessionId;

	bool IsAboutAParty() const { return Type.StartsWith(TEXT("party."), ESearchCase::CaseSensitive); }
	bool IsAboutASearch() const { return Type.StartsWith(TEXT("ticket."), ESearchCase::CaseSensitive); }
	bool IsAboutASession() const { return Type.StartsWith(TEXT("session."), ESearchCase::CaseSensitive); }
	/** The player was given a seat they did not ask for: by a match, or by their party's leader. */
	bool SaysTheyWereSeated() const { return Type.Equals(TEXT("session.seated"), ESearchCase::CaseSensitive); }
};

/** What the server answers a request for live updates with. */
struct FFlockLiveUpdatesReading
{
	/** Oldest first. */
	TArray<FFlockLiveUpdate> Updates;
	/** Where the next request carries on from. */
	FString Cursor;
	/** Updates may have been missed, so everything is read again. */
	bool bReadEverything = false;

	static bool FromWireObject(const TSharedRef<FJsonObject>& Object, FFlockLiveUpdatesReading& OutStruct, FString& OutError);
};

/**
 * Hears within a moment that the player's party, search or session changed: one request the server holds until something does,
 * sent again after each answer while a repeating call hears updates. It only makes those calls go sooner. Each still goes at its
 * own interval, so a server without live updates, or one that has them switched off, changes nothing. Game-thread only.
 */
class FFlockLiveUpdates : public TSharedFromThis<FFlockLiveUpdates>
{
public:
	static constexpr const TCHAR* CallName = TEXT("Live updates");
	static constexpr int32 LongestWaitSeconds = 20;

	FFlockLiveUpdates(const TSharedRef<FFlockMultiplayerSessionRequests>& InRequests, const TSharedRef<FFlockRepeatingCalls>& InRepeatingCalls,
		const TSharedRef<FFlockAuthSession>& InSession, const TSharedRef<IFlockLogger>& InLogger, double HttpTimeoutSeconds);

	/**
	 * Two thirds of the game's request timeout, so a request held to its end is never taken for a lost one; 0, asking for none, when
	 * that leaves less than a second.
	 */
	static int32 WaitWithin(double HttpTimeoutSeconds);

	/** Holds a request while any call hears updates, and none otherwise; run once a frame. */
	void KeepListening();

private:
	/** After a failure; an answer is followed by the next request at once. */
	static constexpr double SecondsAfterAFailure = 5.0;

	void StopListening();
	FFlockRequestHandle Ask(TFunction<void(TFlockResult<FFlockLiveUpdatesReading>)> OnResult);
	void Take(const FFlockLiveUpdatesReading& Answer);

	TSharedRef<FFlockMultiplayerSessionRequests> Requests;
	TSharedRef<FFlockRepeatingCalls> RepeatingCalls;
	TSharedRef<FFlockAuthSession> Session;
	TSharedRef<IFlockLogger> Logger;
	int32 WaitSeconds = 0;
	TSharedPtr<FFlockRepeatingCall> Call;

	/** The sign-in the rest belongs to; -1 before the first. */
	int32 SignInNumber = -1;
	FString Cursor;
	/** The server refused for good: it has no live updates. */
	bool bRefused = false;
};
