// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Auth/FlockAuthSession.h"
#include "Http/FlockHttpClient.h"
#include "Http/FlockRetryHandler.h"
#include "Http/FlockRetryPolicy.h"
#include "Http/FlockResult.h"
#include "Http/FlockError.h"
#include "Http/FlockErrorHints.h"
#include "Http/FlockJsonUtils.h"
#include "Http/FlockSnapshotStore.h"
#include "FlockLogger.h"

/**
 * Base for SDK providers: it wraps a client call in the retry handler, offers small request guards,
 * and — when an auth session is attached — silently refreshes the access token and replays once when
 * an authenticated call fails with an Auth error.
 *
 * It also owns the read-side offline snapshot: FetchWithSnapshot(List)/FetchAtScope run an operation and,
 * with a store attached, cache the success and serve the last-known value when the network is down. The
 * store is optional — without one (auth/analytics never attach it, offline cache disabled) every fetch is
 * a plain Execute.
 *
 * A provider written outside Flock adds "Json" and "JsonUtilities" to its module's dependencies: these templates and
 * FFlockHttpClient's read JSON in the module that instantiates them.
 */
class FLOCK_API FFlockProviderBase
{
public:
	FFlockProviderBase(const TSharedRef<FFlockHttpClient>& InClient, const FFlockRetryPolicy& InPolicy,
		const TSharedRef<IFlockLogger>& InLogger)
		: Client(InClient)
		, Logger(InLogger)
		, RetryHandler(InPolicy, InLogger)
	{
	}

	virtual ~FFlockProviderBase() = default;

	/** The SDK's logger this provider writes to, for a Blueprint node that has something of its own to tell the developer. */
	IFlockLogger& GetLogger() const { return *Logger; }

	/**
	 * Attaches the offline snapshot store and the game version that scopes its entries. Without this,
	 * FetchWithSnapshot(List)/FetchAtScope degrade to a plain Execute. Set once at construction.
	 */
	void SetSnapshotStore(const TSharedPtr<FFlockSnapshotStore>& InStore, const FString& InGameVersionId)
	{
		SnapshotStore = InStore;
		GameVersionId = InGameVersionId;
	}

	/**
	 * Sets the "is the server reachable" probe. UFlockSubsystem wires this to FFlockHttpClient's offline
	 * latch for every snapshot-backed provider; tests use it to force the offline branch deterministically.
	 *
	 * Unset it degrades to always-reachable, which is correct-but-slow: the network is always attempted and
	 * cache is served from the failure path instead of before the call. A provider built outside the
	 * subsystem (the editor's version lookup) runs that way on purpose.
	 */
	void SetReachabilityProbe(TFunction<bool()> InProbe) { ReachabilityProbe = MoveTemp(InProbe); }

	/**
	 * The probe currently installed, so a caller that overrides it temporarily can put back what was
	 * there. Resetting to null is *not* the way to restore it — null means always-reachable, which stopped
	 * being the production default once the subsystem started supplying the HTTP client's latch.
	 */
	const TFunction<bool()>& GetReachabilityProbe() const { return ReachabilityProbe; }

protected:
	/** Enables silent refresh-on-auth-failure for this provider's calls. Unset = pass-through. */
	void SetAuthSession(const TSharedPtr<FFlockAuthSession>& InSession) { AuthSession = InSession; }

	/**
	 * "Email login" -> "Email login [Blueprint 'bpTest']": the caller making the calls dispatched now (FFlockCallOrigin), "C++"
	 * unless a Blueprint node's FFlockCallOriginScope is open. Evaluate at dispatch, not in a completion.
	 */
	FString DecorateContext(const FString& Context) const
	{
		return FString::Printf(TEXT("%s [%s]"), *Context, *FFlockCallOrigin::Get());
	}

	/**
	 * Runs Operation under the retry handler, logging a failure with Context. Pass bIdempotent=false for
	 * non-idempotent mutations (e.g. currency grants) so ambiguous failures surface instead of re-sending.
	 *
	 * With an auth session set and bAllowAuthRetry, an Auth failure while signed in triggers one silent
	 * token refresh and a single replay of Operation (no fresh retry budget — the pre-refresh attempts
	 * consumed it). Operations must fetch their auth headers inside the operation lambda so the replay
	 * carries the refreshed bearer. Auth calls themselves pass bAllowAuthRetry=false.
	 *
	 * A 403 is never answered with a refresh: every sign-in failure the backend sends is a 401, and a 403 means
	 * "not allowed" (not the host, not the party leader), which a new token would not change. The refresh is for the
	 * sign-in the call went out under, so a 401 that lands after a sign-out or another sign-in refreshes nothing.
	 */
	template <typename T>
	FFlockRequestHandle Execute(FFlockRetryHandler::FOperation<T> Operation, TFunction<void(TFlockResult<T>)> OnComplete,
		const FString& Context, bool bIdempotent = true, int32 MaxRetriesOverride = -1, bool bAllowAuthRetry = true,
		TFunction<bool(const FFlockError&)> IsExpectedFailure = nullptr)
	{
		return ExecuteSettling<T>(MoveTemp(Operation), MoveTemp(OnComplete), Context, bIdempotent, MaxRetriesOverride,
			bAllowAuthRetry, MoveTemp(IsExpectedFailure), nullptr);
	}

	/** What a call that moves money or items needs beyond Execute: what to forget when its outcome is unsure, and its fix then. */
	struct FMoneyCall
	{
		/** Drops the cached player data, so the next wallet read asks the server. May be null. */
		TFunction<void()> ForgetPlayersData;
		/** The fix a failure gets once it is unknown whether the call was done: what to read before doing it again. */
		FString FixWhenUnknown;
		/**
		 * A refusal the server makes only once it found no earlier attempt had done it (the wallet purchase, whose key the
		 * server looks up before refusing for funds or sale), so an attempt in doubt before it does not make it unknown.
		 */
		TFunction<bool(const FFlockError&)> ProvesNoAttemptDidIt;
	};

	/**
	 * Execute for a call that moves money or items: a purchase, a redemption, a consume, a fund grant. Once any attempt fails
	 * leaving it unknown whether it was done (FFlockError::LeavesTheOutcomeUnknown), retries and the replay after a token
	 * renewal included, the failure the call ends with has bOutcomeUnknown set and the call's FixWhenUnknown, and the cached
	 * player data is dropped: a 429, a refused renewal or a later refusal does not make "maybe done" read as "not done". A
	 * cancel after such an attempt, the game's own included, ends with that attempt's failure, marked unknown; a cancel with
	 * none in doubt stays Cancelled and still drops the cached player data, since the request may have gone out. Settled
	 * before the failure is logged, so the log carries the fix.
	 */
	template <typename T>
	FFlockRequestHandle ExecuteMoneyCall(FFlockRetryHandler::FOperation<T> Operation, TFunction<void(TFlockResult<T>)> OnComplete,
		const FString& Context, bool bIdempotent, FMoneyCall Rules, TFunction<bool(const FFlockError&)> IsExpectedFailure = nullptr)
	{
		// The first attempt that failed with its outcome unknown, for the whole call.
		const TSharedRef<TOptional<FFlockError>> InDoubt = MakeShared<TOptional<FFlockError>>();
		FFlockRetryHandler::FOperation<T> Watched =
			[InDoubt, Operation = MoveTemp(Operation)](TFunction<void(TFlockResult<T>)> OnAttempt) -> FFlockRequestHandle
			{
				return Operation([InDoubt, OnAttempt = MoveTemp(OnAttempt)](TFlockResult<T> Result)
				{
					if (!Result.bSuccess && !InDoubt->IsSet() && FFlockError::LeavesTheOutcomeUnknown(Result.Error))
					{
						*InDoubt = Result.Error;
					}
					OnAttempt(MoveTemp(Result));
				});
			};
		TFunction<void(FFlockError&)> Settle = [InDoubt, Rules = MoveTemp(Rules)](FFlockError& Error)
		{
			if (Error.Type == EFlockErrorType::Cancelled)
			{
				if (!InDoubt->IsSet())
				{
					// It may have gone out before the cancel, so the cached wallet is no longer known to be the server's.
					if (Rules.ForgetPlayersData)
					{
						Rules.ForgetPlayersData();
					}
					return;
				}
				// "Cancelled" must never read as "nothing bought" once an attempt may have done it.
				Error = InDoubt->GetValue();
			}
			const bool bProvedNotDone = Rules.ProvesNoAttemptDidIt && Rules.ProvesNoAttemptDidIt(Error);
			if (!FFlockError::LeavesTheOutcomeUnknown(Error) && (!InDoubt->IsSet() || bProvedNotDone))
			{
				return;
			}
			Error.bOutcomeUnknown = true;
			if (!Rules.FixWhenUnknown.IsEmpty())
			{
				// A refusal that named its cause keeps that fix after the call's own: both are true.
				const FString CodeFix = FFlockErrorHints::For(Error.ErrorCode);
				Error.Hint = CodeFix.IsEmpty() ? Rules.FixWhenUnknown : Rules.FixWhenUnknown + TEXT(" ") + CodeFix;
			}
			if (Rules.ForgetPlayersData)
			{
				Rules.ForgetPlayersData();
			}
		};
		return ExecuteSettling<T>(MoveTemp(Watched), MoveTemp(OnComplete), Context, bIdempotent, -1, true, MoveTemp(IsExpectedFailure),
			MoveTemp(Settle));
	}

private:
	/** Execute, with SettleFailure run on the failure the call ends with before it is logged and handed over. */
	template <typename T>
	FFlockRequestHandle ExecuteSettling(FFlockRetryHandler::FOperation<T> Operation, TFunction<void(TFlockResult<T>)> OnComplete,
		const FString& Context, bool bIdempotent, int32 MaxRetriesOverride, bool bAllowAuthRetry,
		TFunction<bool(const FFlockError&)> IsExpectedFailure, TFunction<void(FFlockError&)> SettleFailure)
	{
		const TSharedRef<IFlockLogger> Log = Logger;
		// Resolved now, at dispatch, so the completion still reports the origin that made the call.
		const FString LoggedContext = DecorateContext(Context);
		// Read at dispatch too: the refusal the caller asked for on purpose (the setup check's made-up receipt) is no failure.
		const FString ExpectedCode = FFlockExpectedAnswer::Get();
		const TSharedPtr<FFlockAuthSession> SessionForFix = AuthSession;
		TFunction<void(TFlockResult<T>)> Finish =
			[Log, Context, LoggedContext, OnComplete, IsExpectedFailure, SettleFailure, ExpectedCode, SessionForFix](TFlockResult<T> Result)
		{
			if (!Result.bSuccess)
			{
				if (SettleFailure)
				{
					SettleFailure(Result.Error);
				}
				// A call refused for want of a sign-in (the server's player.missing_token, or the SDK's own) made with nobody
				// signed in: a session with a sign-in of its own to name (a local player's) gives that fix, not the general one.
				if (SessionForFix.IsValid() && !SessionForFix->IsAuthenticated() && Result.Error.Type == EFlockErrorType::Auth
					&& (Result.Error.ErrorCode == EFlockErrorCode::PlayerMissingToken
						|| Result.Error.Hint.Equals(FFlockErrorHints::SignInFirst(), ESearchCase::CaseSensitive)))
				{
					const FString OwnFix = SessionForFix->GetNotSignedInFix();
					if (!OwnFix.Equals(FFlockErrorHints::SignInFirst(), ESearchCase::CaseSensitive))
					{
						Result.Error.Hint = OwnFix;
					}
				}
				// The label each call site already declares, so a failure names the call that produced
				// it. Stamped here rather than per provider: every call funnels through this one place.
				Result.Error.Operation = Context;
				// Some failures are a normal outcome the caller converts into a success (registering
				// an identity that already exists). Logging those as errors is noise that devalues
				// the real ones, so the caller can declare them and they drop to debug.
				// A cancel is the game's or the SDK's own choice (a handle cancelled, a sign-in ended), so it is no failure either.
				// What went wrong and how to fix it, as the developer reads it everywhere else.
				const FString Line = FString::Printf(TEXT("%s failed: %s"), *LoggedContext, *Result.Error.ReasonAndFix());
				if (Result.Error.Type == EFlockErrorType::Cancelled || (IsExpectedFailure && IsExpectedFailure(Result.Error))
					|| (!ExpectedCode.IsEmpty() && Result.Error.Code.Equals(ExpectedCode, ESearchCase::CaseSensitive)))
				{
					Log->LogDebug(Line);
				}
				else
				{
					Log->LogError(Line);
				}
			}
			if (OnComplete)
			{
				OnComplete(Result);
			}
		};

		FFlockRetryHandler::FOperation<T> ReplayOperation = Operation; // copy held for the post-refresh replay
		const TSharedPtr<FFlockAuthSession> Session = AuthSession;
		const int32 SentUnderSignIn = Session.IsValid() ? Session->GetSignInNumber() : 0;
		// The call's own handle covers the attempts, the refresh and the replay after it: the retry handler's handle ends
		// when its attempts do, so cancelling through it alone left the replay running.
		const TSharedRef<FFlockCancelToken> CallToken = MakeShared<FFlockCancelToken>();
		const TSharedRef<FFlockRequestHandle> ReplayHandle = MakeShared<FFlockRequestHandle>();
		const TWeakPtr<FFlockCancelToken> WeakCallToken = CallToken;
		const FFlockRequestHandle RetryHandle = RetryHandler.Execute<T>(MoveTemp(Operation),
			[Log, Finish, ReplayOperation, Session, SentUnderSignIn, bAllowAuthRetry, WeakCallToken, ReplayHandle](TFlockResult<T> Result)
			{
				const bool bTryRefresh = !Result.bSuccess && FFlockAuthSession::IsAboutThePlayersSignIn(Result.Error)
					&& bAllowAuthRetry && Session.IsValid() && Session->IsAuthenticated();
				if (!bTryRefresh)
				{
					Finish(Result);
					return;
				}

				Log->LogDebug(TEXT("Access token rejected; attempting silent refresh"));
				Session->RefreshAccessToken(SentUnderSignIn, [Finish, ReplayOperation, Result, WeakCallToken, ReplayHandle](bool bRefreshed)
				{
					const TSharedPtr<FFlockCancelToken> Call = WeakCallToken.Pin();
					if (Call.IsValid() && Call->bCancelled)
					{
						Finish(TFlockResult<T>::Fail(FFlockError::Make(EFlockErrorType::Cancelled, TEXT("Request cancelled"))));
						return;
					}
					if (!bRefreshed)
					{
						// Surface the original error; the session already raised OnAuthExpired if terminal.
						Finish(Result);
						return;
					}
					*ReplayHandle = ReplayOperation([Finish](TFlockResult<T> ReplayResult)
					{
						Finish(ReplayResult);
					});
				});
			},
			bIdempotent, MaxRetriesOverride, IsExpectedFailure);
		CallToken->Canceller = [RetryHandle, ReplayHandle]()
		{
			FFlockRequestHandle Attempts = RetryHandle;
			Attempts.Cancel();
			ReplayHandle->Cancel();
		};
		return FFlockRequestHandle(CallToken);
	}

protected:
	/**
	 * For a call that acts as the signed-in player through their token: every attempt, retries and the replay after a
	 * token refresh included, goes out only while the sign-in current now lasts, and fails Cancelled once it has ended,
	 * so a retry never carries the next player's token. A call made signed out stops the same way once someone signs in.
	 */
	template <typename T>
	FFlockRetryHandler::FOperation<T> ForTheCurrentSignInOnly(FFlockRetryHandler::FOperation<T> Operation) const
	{
		if (!AuthSession.IsValid())
		{
			return Operation;
		}
		return ForSignInOnly<T>(AuthSession.ToSharedRef(), AuthSession->GetSignInNumber(), MoveTemp(Operation));
	}

	/**
	 * The same for a sign-in taken earlier, by a call that does other work first (a purchase reads its item, a schedule
	 * looks up its template): a sign-in change meanwhile must not send it as the next player.
	 */
	template <typename T>
	static FFlockRetryHandler::FOperation<T> ForSignInOnly(const TSharedRef<FFlockAuthSession>& Session, int32 SignInNumber,
		FFlockRetryHandler::FOperation<T> Operation)
	{
		return [Session, SignInNumber, Operation = MoveTemp(Operation)](TFunction<void(TFlockResult<T>)> OnResult) -> FFlockRequestHandle
		{
			if (Session->GetSignInNumber() != SignInNumber)
			{
				OnResult(TFlockResult<T>::Fail(SignInEndedError()));
				return FFlockRequestHandle();
			}
			return Operation(MoveTemp(OnResult));
		};
	}

	/** The failure of a call whose sign-in ended before it was sent. */
	static FFlockError SignInEndedError()
	{
		return FFlockError::Make(EFlockErrorType::Cancelled,
			TEXT("The player's sign-in changed or ended after this request was made (a sign-out, a new sign-in, an expired sign-in or Flock shutting down), so it was not sent, or not sent again"));
	}

	// ── Snapshot-backed fetches ──

	/** Scope for a category's snapshots: "<GameVersionId>/<category>", so a version switch parks stale trees. */
	FString GetSnapshotScope(const FString& Category) const
	{
		return FString::Printf(TEXT("%s/%s"), *GameVersionId, *Category);
	}

	/**
	 * The snapshot store itself, for the one provider that needs to write something other than a fetch
	 * result: the command provider persists its offline queue through it. May be null (cache disabled) —
	 * callers must handle that, which for the queue means "offline writes are not durable this run".
	 */
	const TSharedPtr<FFlockSnapshotStore>& GetSnapshotStore() const { return SnapshotStore; }

	/** Drops a whole category's snapshots (on a provider's ClearCache): an answer already on its way is then kept nowhere. */
	void DeleteSnapshotCategory(const FString& Category)
	{
		KeptAnswers->bHoldsOfflineAnswer = false;
		DeleteSnapshotScope(GetSnapshotScope(Category));
	}

	/** The same for one scope within a category, as a player's own; what is in memory is left alone. */
	void DeleteSnapshotScope(const FString& Scope)
	{
		++KeptAnswers->Clears;
		if (SnapshotStore.IsValid())
		{
			SnapshotStore->DeleteScope(Scope);
		}
	}

	/** Counts the clears. A read whose answer is kept without FetchWithSnapshot keeps it only when this has not moved since it was sent. */
	int32 GetClears() const { return KeptAnswers->Clears; }

	/**
	 * Called at the top of every read that looks in memory: what the device's copy answered while the server could not be
	 * reached is forgotten once the server answers again, so it is asked. Until it does memory goes on answering, and the
	 * request that found no server is sent again now and then to find out.
	 */
	void ForgetAnswersReadOffline()
	{
		if (!KeptAnswers->bHoldsOfflineAnswer || !IsServerReachable())
		{
			return;
		}
		if (Client->IsWaitingToReachServer() && KeptAnswers->AskAgain && !KeptAnswers->bAskingAgain)
		{
			KeptAnswers->bAskingAgain = true;
			KeptAnswers->AskAgain([Weak = TWeakPtr<FKeptAnswers>(KeptAnswers)]()
			{
				if (const TSharedPtr<FKeptAnswers> Kept = Weak.Pin())
				{
					Kept->bAskingAgain = false;
				}
			});
		}
		if (!Client->IsWaitingToReachServer())
		{
			KeptAnswers->bHoldsOfflineAnswer = false;
			KeptAnswers->AskAgain = nullptr;
			ForgetWhatIsInMemory();
		}
	}

	/** Forgets the answers a fetch's Keep put in memory, never the device's copies. A provider that passes a Keep overrides it. */
	virtual void ForgetWhatIsInMemory() {}

	/**
	 * Runs Operation and snapshots its success under "<version>/<Category>"/Key, serving the cached value
	 * when the network is down. Three branches: cache + unreachable -> serve cache, no call; cache present
	 * -> one attempt then cache on a non-permanent failure; no cache -> full retry budget, failure
	 * propagates. A permanent failure (a 4xx that is an authoritative answer, e.g. a deleted config)
	 * propagates even with a cache. Without a store this is a plain Execute.
	 *
	 * Keep, called before OnComplete, puts an answer in the provider's memory: the server's, unless the cache was cleared while
	 * it was on its way (it is then not snapshotted either), and the device's copy only while the server cannot be reached.
	 */
	template <typename T>
	FFlockRequestHandle FetchWithSnapshot(const FString& Category, const FString& Key,
		FFlockRetryHandler::FOperation<T> Operation, const FString& Context, TFunction<void(TFlockResult<T>)> OnComplete,
		TFunction<void(const T&)> Keep = nullptr)
	{
		return FetchAtScope<T>(GetSnapshotScope(Category), Key, MoveTemp(Operation), Context, MoveTemp(OnComplete), MoveTemp(Keep));
	}

	/** FetchWithSnapshot for a list result (TArray<T>). Same policy; array (de)serialization for the cache. */
	template <typename T>
	FFlockRequestHandle FetchListWithSnapshot(const FString& Category, const FString& Key,
		FFlockRetryHandler::FOperation<TArray<T>> Operation, const FString& Context, TFunction<void(TFlockResult<TArray<T>>)> OnComplete,
		TFunction<void(const TArray<T>&)> Keep = nullptr)
	{
		return FetchSnapshotCore<TArray<T>>(GetSnapshotScope(Category), Key, MoveTemp(Operation), Context,
			[](const TArray<T>& Value, FString& Out) { return FFlockJsonUtils::ArrayToPlainJson(Value, Out); },
			[](const FString& In, TArray<T>& Out) { return FFlockJsonUtils::ArrayFromPlainJson(In, Out); },
			MoveTemp(OnComplete), MoveTemp(Keep));
	}

	/**
	 * FetchWithSnapshot at an explicit scope rather than a category — the escape hatch for a lookup that
	 * runs before the version id is known (a by-name version resolve, kept on BootstrapScope).
	 */
	template <typename T>
	FFlockRequestHandle FetchAtScope(const FString& Scope, const FString& Key,
		FFlockRetryHandler::FOperation<T> Operation, const FString& Context, TFunction<void(TFlockResult<T>)> OnComplete,
		TFunction<void(const T&)> Keep = nullptr)
	{
		return FetchSnapshotCore<T>(Scope, Key, MoveTemp(Operation), Context,
			[](const T& Value, FString& Out) { return FFlockJsonUtils::StructToPlainJson(Value, Out); },
			[](const FString& In, T& Out) { return FFlockJsonUtils::PlainJsonToStruct(In, Out); },
			MoveTemp(OnComplete), MoveTemp(Keep));
	}

	/** True when the server is considered reachable (default: always). */
	bool IsServerReachable() const { return !ReachabilityProbe || ReachabilityProbe(); }

	/**
	 * Reports a Validation failure and returns false when a required argument is empty. Fix says what to do about it;
	 * without one, the failure asks for the argument by Name.
	 */
	template <typename T>
	bool RequireNotEmpty(const FString& Value, const FString& Name, const TFunction<void(TFlockResult<T>)>& OnComplete,
		const FString& Fix = FString()) const
	{
		if (Value.IsEmpty())
		{
			if (OnComplete)
			{
				OnComplete(TFlockResult<T>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
					FString::Printf(TEXT("%s is empty"), *Name),
					Fix.IsEmpty() ? FString::Printf(TEXT("Pass a %s; this call cannot run without one."), *Name) : Fix)));
			}
			return false;
		}
		return true;
	}

	TSharedRef<FFlockHttpClient> Client;
	TSharedRef<IFlockLogger> Logger;
	FFlockRetryHandler RetryHandler;

private:
	/** What the answers in this provider's memory rest on, shared so an answer landing after the provider is gone is safe. */
	struct FKeptAnswers
	{
		int32 Clears = 0;
		/** Memory holds an answer the device's copy gave while the server could not be reached. */
		bool bHoldsOfflineAnswer = false;
		/** Sends once more the request whose answer came from the device's copy, and calls back when it is over. */
		TFunction<void(TFunction<void()>)> AskAgain;
		bool bAskingAgain = false;
	};

	/**
	 * The one place the three-branch snapshot policy lives; the public fetches are thin type wrappers that
	 * supply the (de)serialization for a single struct or a list. Serialize/Deserialize round-trip the
	 * value through the snapshot's plain (PascalCase, no-transform) format.
	 */
	template <typename TValue>
	FFlockRequestHandle FetchSnapshotCore(const FString& Scope, const FString& Key,
		FFlockRetryHandler::FOperation<TValue> Operation, const FString& Context,
		TFunction<bool(const TValue&, FString&)> Serialize, TFunction<bool(const FString&, TValue&)> Deserialize,
		TFunction<void(TFlockResult<TValue>)> OnComplete, TFunction<void(const TValue&)> Keep)
	{
		const TSharedPtr<FFlockSnapshotStore> Store = SnapshotStore;
		const TSharedRef<FKeptAnswers> Kept = KeptAnswers;
		const int32 ClearsWhenSent = Kept->Clears;
		// An empty scope is treated as "no cache", never as a location. SanitizeScope culls empty segments and
		// falls back to Sanitize(""), which is "_", so an empty scope would otherwise resolve to <Root>/_/ —
		// outside any game-version directory, shared by every caller that got there, and unreachable by the
		// scope delete that is supposed to clean it up. Providers that build a player-scoped scope return
		// empty when no player is signed in, and this is what makes that safe rather than merely intended.
		if (!Store.IsValid() || Scope.IsEmpty())
		{
			return Execute<TValue>(MoveTemp(Operation),
				[OnComplete, Keep, Kept, ClearsWhenSent](TFlockResult<TValue> Result)
				{
					if (Result.bSuccess && Keep && Kept->Clears == ClearsWhenSent)
					{
						Keep(Result.Value);
					}
					if (OnComplete)
					{
						OnComplete(Result);
					}
				},
				Context);
		}

		// The device's copy is kept only while the server cannot be reached, and marked, so it is forgotten once it can be.
		const TFunction<bool()> Reachable = ReachabilityProbe;
		const TFunction<void(const TValue&)> KeepOffline = [Keep, Kept, ClearsWhenSent, Reachable, Operation](const TValue& Value)
		{
			if (Keep && Kept->Clears == ClearsWhenSent && Reachable && !Reachable())
			{
				Keep(Value);
				Kept->bHoldsOfflineAnswer = true;
				Kept->AskAgain = [Operation](TFunction<void()> Done) { Operation([Done](TFlockResult<TValue>) { Done(); }); };
			}
		};

		FString Cached;
		const bool bHasCache = Store->TryRead(Scope, Key, Cached);

		// Branch 1: a cache in hand and no connectivity — skip the network entirely.
		if (bHasCache && !IsServerReachable())
		{
			TValue Value;
			if (Deserialize(Cached, Value))
			{
				Logger->LogWarning(FString::Printf(TEXT("%s: serving cached snapshot (no connectivity)"), *Context));
				KeepOffline(Value);
				if (OnComplete)
				{
					OnComplete(TFlockResult<TValue>::Ok(Value));
				}
				return FFlockRequestHandle();
			}
			// Unreadable cache: fall through and try the network after all.
		}

		// Branch 2/3: one attempt when a cache can catch a failure, full budget otherwise.
		const int32 RetryBudget = bHasCache ? 0 : -1;
		const TSharedRef<IFlockLogger> Log = Logger;
		return Execute<TValue>(MoveTemp(Operation),
			[OnComplete, Keep, KeepOffline, Kept, ClearsWhenSent, Store, Scope, Key, Serialize, Deserialize, Cached, bHasCache, Context, Log](
				TFlockResult<TValue> Result)
			{
				if (Result.bSuccess)
				{
					// Answered across a clear: it may be older than what made the clear, so its caller hears it and nothing keeps it.
					if (Kept->Clears == ClearsWhenSent)
					{
						FString Payload;
						if (Serialize(Result.Value, Payload))
						{
							Store->Write(Scope, Key, Payload);
						}
						if (Keep)
						{
							Keep(Result.Value);
						}
					}
					if (OnComplete)
					{
						OnComplete(Result);
					}
					return;
				}

				// A non-permanent failure with a cache to fall back on serves the cache; a permanent 4xx
				// (an authoritative answer, e.g. the config was deleted) propagates regardless, and so does a
				// cancelled call, whose caller gave up or whose sign-in ended, and so does a sign-in refusal (a client whose
				// owner ended, as a removed local player's, refuses every call without sending it).
				if (bHasCache && Result.Error.Type != EFlockErrorType::Cancelled && Result.Error.Type != EFlockErrorType::Auth
					&& !FFlockError::IsPermanentStatus(Result.Error.StatusCode))
				{
					TValue Value;
					if (Deserialize(Cached, Value))
					{
						Log->LogWarning(FString::Printf(TEXT("%s: serving cached snapshot (couldn't reach server)"), *Context));
						KeepOffline(Value);
						if (OnComplete)
						{
							OnComplete(TFlockResult<TValue>::Ok(Value));
						}
						return;
					}
				}
				if (OnComplete)
				{
					OnComplete(Result);
				}
			},
			Context, /*bIdempotent*/ true, RetryBudget);
	}

	TSharedPtr<FFlockAuthSession> AuthSession;
	TSharedPtr<FFlockSnapshotStore> SnapshotStore;
	FString GameVersionId;
	TFunction<bool()> ReachabilityProbe;
	const TSharedRef<FKeptAnswers> KeptAnswers = MakeShared<FKeptAnswers>();
};

/**
 * Tags the calls dispatched while it is open with their caller, then restores the previous origin. The Blueprint async nodes
 * wrap their call in one of these so the log names the graph that made the request: every provider's line and the HTTP lines
 * beneath it, whichever provider's requests the call goes through. Anything dispatched outside a scope logs as "C++". Safe
 * because dispatch is synchronous and game-thread only: the origin is folded into the log strings before the call returns.
 */
struct FLOCK_API FFlockCallOriginScope
{
	explicit FFlockCallOriginScope(const FString& Origin)
		: Previous(FFlockCallOrigin::Get())
	{
		FFlockCallOrigin::Set(Origin);
	}

	~FFlockCallOriginScope()
	{
		FFlockCallOrigin::Set(Previous);
	}

	FFlockCallOriginScope(const FFlockCallOriginScope&) = delete;
	FFlockCallOriginScope& operator=(const FFlockCallOriginScope&) = delete;

	FString Previous;
};

/**
 * Marks the calls dispatched while it is open as asking for a refusal with this server code (FFlockExpectedAnswer), then
 * restores the previous one. The store setup check opens one around its made-up receipt, and the playtest plugin around its lookup by name.
 */
struct FLOCK_API FFlockExpectedAnswerScope
{
	explicit FFlockExpectedAnswerScope(const FString& Code)
		: Previous(FFlockExpectedAnswer::Get())
	{
		FFlockExpectedAnswer::Set(Code);
	}

	~FFlockExpectedAnswerScope()
	{
		FFlockExpectedAnswer::Set(Previous);
	}

	FFlockExpectedAnswerScope(const FFlockExpectedAnswerScope&) = delete;
	FFlockExpectedAnswerScope& operator=(const FFlockExpectedAnswerScope&) = delete;

	FString Previous;
};
