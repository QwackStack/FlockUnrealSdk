// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Auth/FlockJwt.h"
#include "Auth/FlockTokenStore.h"
#include "FlockEventModels.h"
#include "FlockLogger.h"
#include "UObject/WeakObjectPtrTemplates.h"

class FFlockHttpClient;
struct FFlockError;
class UFlockEvents;

/**
 * Owner of the player's auth state: access/refresh tokens, parsed claims, the login method, and
 * their persistence via IFlockTokenStore. Also owns access-token refresh, single-flight: concurrent
 * callers while a refresh is in flight are queued onto the one POST rather than issuing their own.
 *
 * Game-thread only (all SDK HTTP completions arrive there), which is what makes the lock-free
 * single-flight sound. Built per-initialization by the subsystem; the URL/headers are fixed for the
 * session's lifetime.
 */
class FLOCK_API FFlockAuthSession : public TSharedFromThis<FFlockAuthSession>
{
public:
	FFlockAuthSession(const TSharedRef<FFlockHttpClient>& InClient, const TSharedPtr<IFlockTokenStore>& InStore,
		const TSharedRef<IFlockLogger>& InLogger, const FString& InVersionedApiUrl,
		const TMap<FString, FString>& InBaseHeaders);

	/** Event hub for OnTokenRefreshed/OnAuthExpired raises; safe to leave unset (tests). */
	void SetEvents(const TWeakObjectPtr<UFlockEvents>& InEvents) { Events = InEvents; }

	/**
	 * Run when the server refuses to refresh the sign-in, just before its tokens are cleared, while the player is still
	 * known: whatever a sign-out ends (the analytics session, the player's cached data) ends there too.
	 */
	void SetBeforeExpiredSignInEnds(TFunction<void()> InWork) { BeforeExpiredSignInEnds = MoveTemp(InWork); }

	// ── State ──

	/**
	 * Adopts tokens from a sign-in (a login or a restore) and persists them, which starts a new sign-in. Returns false
	 * with OutError (state untouched) when the access token is non-empty but not a parseable JWT — the SDK cannot
	 * operate without claims, and a silent fallback would leave the player id empty with no obvious cause.
	 */
	bool SetTokens(const FString& InAccessToken, const FString& InRefreshToken, FString& OutError);

	/** Records how the session was established and re-persists it, so a restore reports how the player signed in. */
	void SetAuthMethod(EFlockAuthMethod Method);

	/** Wipes tokens, claims, and method from memory and the store, which ends the sign-in. */
	void ClearTokens();

	/**
	 * The Flock SDK shutting down: ends the sign-in in this initialization only, so a refresh answering later keeps, clears
	 * and raises nothing here, and a sign-in answered later is not kept. The saved sign-in stays for the next
	 * initialization to restore.
	 */
	void EndSignInForShutdown();

	/**
	 * Ends this session for good, as EndSignInForShutdown does, with the cause and fix a sign-in answered later is given (a
	 * removed local player). The saved sign-in, if any, is left alone.
	 */
	void EndSignIn(const FString& Reason, const FString& Fix);

	/**
	 * Refuses every sign-in answered from now on with Reason and Fix, while the current one carries on (it renews, and calls
	 * act as it) until EndSignIn: a local player being removed, whose sign-out is on its way.
	 */
	void RefuseNewSignIns(const FString& Reason, const FString& Fix);

	/** False once RefuseNewSignIns or EndSignIn was called, or Flock shut down under this session. */
	bool TakesNewSignIns() const { return !bNewSignInsRefused; }

	/** Whether Flock was shut down under this session, or it was ended: it then keeps no sign-in. */
	bool IsShutDown() const { return bShutDown; }

	/** The fix for a sign-in answered after new sign-ins were refused. */
	const FString& GetEndedFix() const { return EndedFix; }

	/** The fix a call needing a signed-in player gives when there is none: SetNotSignedInFix's, else the general advice. */
	FString GetNotSignedInFix() const;

	/** For a session that cannot be signed in the usual ways (a local player has no saved sign-in to restore). */
	void SetNotSignedInFix(const FString& InFix) { NotSignedInFix = InFix; }

	/**
	 * Carries the current sign-in on with a pair the server issued for the same player elsewhere on this machine: the server
	 * keeps one refresh token per player, so the one this session holds no longer renews. Its number stays, as for a renewal.
	 * False with OutError (state untouched) when the session has ended, the token cannot be read, or it was issued before the
	 * one this session holds (two answers landing out of order: the later one issued is the one the server keeps).
	 */
	bool KeepSignInWithNewTokens(const FString& InAccessToken, const FString& InRefreshToken, FString& OutError);

	/**
	 * Called by the subsystem for the session of each initialization. A renewal answered after Flock shut down saves its
	 * new pair through this session's store, the one that reads the saved file with the running Game Name.
	 */
	void BecomeTheRunningSession();

	/**
	 * Which sign-in is current: a login, a restore, a sign-out and a shut-down each move it, a token refresh does not. A request or a
	 * repeating call remembers the number it went out under, so nothing it does lands on a later one.
	 */
	int32 GetSignInNumber() const { return SignInNumber; }

	bool IsAuthenticated() const { return !AccessToken.IsEmpty(); }

	/** True when claims carry an expiry that has passed. No expiry claim = never expired. */
	bool IsTokenExpired() const;

	FString GetPlayerId() const { return Claims.IsSet() ? Claims.GetValue().PlayerId : FString(); }
	FString GetAccessToken() const { return AccessToken; }
	FString GetRefreshTokenValue() const { return RefreshToken; }
	const TOptional<FFlockJwtClaims>& GetClaims() const { return Claims; }
	TOptional<EFlockAuthMethod> GetAuthMethod() const { return AuthMethod; }

	/** Base headers plus Authorization: Bearer when signed in. Fetch per attempt, not per call site. */
	TMap<FString, FString> GetAuthHeaders() const;

	/** The API key and game version headers alone, for a route that never acts as the player. */
	const TMap<FString, FString>& GetBaseHeaders() const { return BaseHeaders; }

	/** Store passthrough; false when no usable stored session. Never throws. */
	bool LoadPersisted(FFlockStoredTokens& OutTokens) const;

	// ── Refresh ──

	/**
	 * True when a refusal is about the player's sign-in: not a 403 ("not allowed"), nor a 401 about the game's API key.
	 * No other failure is answered with a refresh, or ends a sign-in.
	 */
	static bool IsAboutThePlayersSignIn(const FFlockError& Error);

	/**
	 * Refreshes the access token with the stored refresh token (single POST, single-flight per sign-in).
	 * Completes false without network when there is no refresh token. When the server refuses
	 * the refresh token the session is cleared and OnAuthExpired raised; on any other failure (no network, a wrong API
	 * key) the tokens are kept.
	 */
	void RefreshAccessToken(TFunction<void(bool)> OnComplete) { RefreshAccessToken(SignInNumber, MoveTemp(OnComplete)); }

	/**
	 * Refreshes the token of sign-in ForSignInNumber only: completes false without a request once that sign-in has ended,
	 * and a reply landing after it ended changes nothing here (no tokens kept or cleared, no event), so a refresh can never
	 * sign a player back in after a sign-out or overwrite the next player. The server forgets the refresh token it renewed,
	 * so such a reply's new pair is saved where the saved sign-in still holds the token it replaced (a shut-down), and only
	 * there. A refusal while the saved sign-in holds a newer pair for the same player (another initialization or another
	 * run of the game renewed it) carries on with that pair instead of signing the player out. A refresh token an earlier
	 * initialization sent and has not heard back on is not sent again: this waits for that answer.
	 */
	void RefreshAccessToken(int32 ForSignInNumber, TFunction<void(bool)> OnComplete);

private:
	/** One refresh POST and everyone waiting on it, for the sign-in it was sent for. */
	struct FRefreshInFlight
	{
		int32 SignInNumber = 0;
		/** The player and refresh token sent; the server no longer takes that token once it answers with a new pair. */
		FString PlayerId;
		FString SentRefreshToken;
		TArray<TFunction<void(bool)>> Callbacks;
	};

	/** A refresh token sent and not yet answered, in any initialization of this game, and who waits on its answer. */
	struct FRefreshOnItsWay
	{
		TWeakPtr<FRefreshInFlight> Refresh;
		TWeakPtr<FFlockAuthSession> SentBy;
		TArray<TFunction<void()>> Waiters;
	};

	/** bSave false keeps them in memory alone. */
	bool AdoptTokens(const FString& InAccessToken, const FString& InRefreshToken, FString& OutError, bool bSave = true);
	/** The saved sign-in is another player's: another copy of the game on this machine signed them in. */
	bool IsAnotherPlayersSignInSaved(const FString& PlayerId) const;
	/** Whether a renewal's access token is PlayerId's; OutWhy says why not. */
	static bool IsRenewedTokenOf(const FString& PlayerId, const FString& NewAccessToken, FString& OutWhy);
	void Persist();
	/** Ends the sign-in in memory, for a sign-out and a shut-down alike. */
	void ForgetTokensInMemory();
	void SendRefresh(const TSharedRef<FRefreshInFlight>& Refresh);
	void CarryOnAfterTheRefreshOnItsWay(const TSharedRef<FRefreshInFlight>& Refresh);
	void SaveNewPairWhereTheSentOneIsStillSaved(const FRefreshInFlight& Refresh, const FString& NewAccessToken,
		const FString& NewRefreshToken) const;
	bool TakeANewerSavedSignIn(const TSharedRef<FRefreshInFlight>& Refresh);
	/** The sign-in saved in From, when there is one and its access token is PlayerId's. */
	static bool LoadSavedSignInOf(const TSharedPtr<IFlockTokenStore>& From, const FString& PlayerId, FFlockStoredTokens& OutSaved);
	/** Game thread only, like everything here. Keyed by the refresh token itself, which is never logged. */
	static TMap<FString, FRefreshOnItsWay>& RefreshesOnTheirWay();
	static void LetTheWaitersCarryOn(const FString& SentRefreshToken);
	static TWeakPtr<FFlockAuthSession>& RunningSession();
	void FinishRefresh(const TSharedRef<FRefreshInFlight>& Refresh, bool bSuccess);
	void FailRefreshAsExpired(const TSharedRef<FRefreshInFlight>& Refresh);

	TSharedRef<FFlockHttpClient> Client;
	TSharedPtr<IFlockTokenStore> Store;
	TSharedRef<IFlockLogger> Logger;
	FString VersionedApiUrl;
	TMap<FString, FString> BaseHeaders;
	TWeakObjectPtr<UFlockEvents> Events;
	TFunction<void()> BeforeExpiredSignInEnds;

	FString AccessToken;
	FString RefreshToken;
	TOptional<FFlockJwtClaims> Claims;
	TOptional<EFlockAuthMethod> AuthMethod;

	int32 SignInNumber = 0;
	bool bShutDown = false;
	bool bNewSignInsRefused = false;
	FString EndedReason;
	FString EndedFix;
	FString NotSignedInFix;
	/** The refresh on its way for the current sign-in; one sent for an earlier sign-in is let go when the number moves. */
	TSharedPtr<FRefreshInFlight> RefreshInFlight;
};
