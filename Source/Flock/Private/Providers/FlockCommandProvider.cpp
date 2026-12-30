// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Providers/FlockCommandProvider.h"
#include "Http/FlockErrorHints.h"

#include "Http/FlockEndpoints.h"
#include "Http/FlockSnapshotStore.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Providers/FlockPlayerProvider.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

const TCHAR* const FFlockCommandProvider::SnapshotCategory = TEXT("command");
const TCHAR* const FFlockCommandProvider::PendingWritesKey = TEXT("pending_writes");

namespace
{
	FString SerializeObject(const TSharedRef<FJsonObject>& Object)
	{
		FString Out;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
		FJsonSerializer::Serialize(Object, Writer);
		return Out;
	}

	/** Command bodies all lead with the row they target, so every builder starts here. */
	TSharedRef<FJsonObject> MakeCommandBody(const FString& PlayerDataId)
	{
		TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
		Body->SetStringField(TEXT("player_data_id"), PlayerDataId);
		return Body;
	}
}

FFlockCommandProvider::FFlockCommandProvider(const TSharedRef<FFlockHttpClient>& InClient, const FFlockRetryPolicy& InPolicy,
	const TSharedRef<IFlockLogger>& InLogger, const TSharedRef<FFlockAuthSession>& InSession,
	const FString& InVersionedApiUrl, const TSharedPtr<FFlockSnapshotStore>& InSnapshotStore,
	const FString& InGameVersionId)
	: FFlockProviderBase(InClient, InPolicy, InLogger)
	, Session(InSession)
	, VersionedApiUrl(InVersionedApiUrl)
{
	SetSnapshotStore(InSnapshotStore, InGameVersionId);
	SetAuthSession(InSession);
}

FFlockCommandProvider::~FFlockCommandProvider()
{
	Shutdown();
}

void FFlockCommandProvider::Initialize()
{
	if (Pump.IsRunning())
	{
		return;
	}

	bWasReachable = IsServerReachable();

	const TWeakPtr<FFlockCommandProvider> WeakSelf = AsShared();
	Pump.OnTick.AddLambda([WeakSelf](float Delta)
	{
		if (const TSharedPtr<FFlockCommandProvider> Self = WeakSelf.Pin())
		{
			Self->HandleTick(Delta);
		}
	});
	Pump.OnBackgroundChanged.AddLambda([WeakSelf](bool bBackgrounded)
	{
		if (const TSharedPtr<FFlockCommandProvider> Self = WeakSelf.Pin())
		{
			Self->HandleBackgroundChanged(bBackgrounded);
		}
	});
	Pump.Start();
}

void FFlockCommandProvider::Shutdown()
{
	// No AsShared() here — this also runs from the destructor, where pinning a weak self is invalid.
	Pump.Stop();
	Pump.OnTick.Clear();
	Pump.OnBackgroundChanged.Clear();
}

// ───────────────────────────────────  Commands  ────────────────────────────────

void FFlockCommandProvider::UpdatePlayerData(const FString& PlayerDataId, const FFlockCommandData& Data,
	TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete)
{
	if (!RequireNotEmpty(PlayerDataId, TEXT("Player Data ID"), OnComplete))
	{
		return;
	}

	// Flat {field: value} object — the backend 422s on the DataField array form.
	TSharedRef<FJsonObject> Body = MakeCommandBody(PlayerDataId);
	Body->SetObjectField(TEXT("data"), Data.ToJsonObject());

	SendQueueable(FlockEndpoints::CommandUpdatePlayerData, SerializeObject(Body), TEXT("Update player data"),
		PlayerDataId, Data, MoveTemp(OnComplete));
}

void FFlockCommandProvider::UpdatePlayerDataField(const FString& PlayerDataId, const FString& Key,
	const FFlockCommandValue& Value, TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete)
{
	if (!RequireNotEmpty(PlayerDataId, TEXT("Player Data ID"), OnComplete)
		|| !RequireNotEmpty(Key, TEXT("Key"), OnComplete))
	{
		return;
	}

	TSharedRef<FJsonObject> Body = MakeCommandBody(PlayerDataId);
	Body->SetStringField(TEXT("key"), Key);
	Body->SetField(TEXT("value"), Value.ToJsonValue());

	// The optimistic overlay is the same single field, expressed as a one-entry bag.
	const FFlockCommandData Optimistic = FFlockCommandData().Set(Key, Value);

	SendQueueable(FlockEndpoints::CommandUpdatePlayerDataKey, SerializeObject(Body), TEXT("Update player data field"),
		PlayerDataId, Optimistic, MoveTemp(OnComplete));
}

void FFlockCommandProvider::UnlockAchievement(const FString& AchievementName,
	TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete)
{
	if (!RequireNotEmpty(AchievementName, TEXT("Achievement Name"), OnComplete))
	{
		return;
	}

	const TSharedPtr<FFlockPlayerProvider> Players = PlayerProvider.Pin();
	if (!Players.IsValid())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockPlayerData>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
				TEXT("Flock player data is not available, so the player's achievements record cannot be found"), FFlockErrorHints::InitializeFlockFirst())));
		}
		return;
	}

	const FString Name = AchievementName;
	const int32 SignInNumber = Session->GetSignInNumber();
	const TWeakPtr<FFlockCommandProvider> WeakSelf = AsShared();
	Players->GetMyDataByTag(TEXT("achievement"),
		[WeakSelf, Name, SignInNumber, OnComplete](TFlockResult<FFlockPlayerData> RowResult)
		{
			const TSharedPtr<FFlockCommandProvider> Self = WeakSelf.Pin();
			if (!Self.IsValid() || Self->FailIfSignInEnded(SignInNumber, OnComplete))
			{
				return;
			}
			if (!RowResult.bSuccess)
			{
				if (OnComplete)
				{
					OnComplete(RowResult);
				}
				return;
			}
			if (RowResult.Value.Id.IsEmpty())
			{
				if (OnComplete)
				{
					OnComplete(TFlockResult<FFlockPlayerData>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
						TEXT("The signed-in player has no achievements record"), TEXT("The server makes it when a player registers, from the Game Version's achievement template (a player-data template tagged achievement), so a player who registered before that template existed, or under another Game Version, has none. Create the template in the Flock dashboard, then register the player under this build's Game Version."))));
				}
				return;
			}

			TSharedRef<FJsonObject> Body = MakeCommandBody(RowResult.Value.Id);
			Body->SetStringField(TEXT("achievement_name"), Name);

			// The server decides what an unlock writes into the row, so there is nothing to overlay
			// optimistically — the queued entry replays and the authoritative row lands then.
			Self->SendQueueable(FlockEndpoints::CommandUnlockAchievement, SerializeObject(Body),
				TEXT("Unlock achievement"), RowResult.Value.Id, FFlockCommandData(), OnComplete);
		});
}

void FFlockCommandProvider::AddGameFunds(const FString& Currency, int32 Amount,
	TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete)
{
	if (!RequireNotEmpty(Currency, TEXT("Currency"), OnComplete))
	{
		return;
	}

	const TSharedPtr<FFlockPlayerProvider> Players = PlayerProvider.Pin();
	if (!Players.IsValid())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockPlayerData>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
				TEXT("Flock player data is not available, so the currency template cannot be found"), FFlockErrorHints::InitializeFlockFirst())));
		}
		return;
	}

	const FString CurrencyCopy = Currency;
	const int32 SignInNumber = Session->GetSignInNumber();
	const TWeakPtr<FFlockCommandProvider> WeakSelf = AsShared();
	Players->GetTemplateByTag(TEXT("currency"),
		[WeakSelf, CurrencyCopy, Amount, SignInNumber, OnComplete](TFlockResult<FFlockPlayerTemplateSchema> TemplateResult)
		{
			const TSharedPtr<FFlockCommandProvider> Self = WeakSelf.Pin();
			if (!Self.IsValid() || Self->FailIfSignInEnded(SignInNumber, OnComplete))
			{
				return;
			}
			if (!TemplateResult.bSuccess)
			{
				if (OnComplete)
				{
					OnComplete(TFlockResult<FFlockPlayerData>::Fail(TemplateResult.Error));
				}
				return;
			}
			Self->AddGameFunds(CurrencyCopy, Amount, TemplateResult.Value.Id, OnComplete);
		});
}

void FFlockCommandProvider::AddGameFunds(const FString& Currency, int32 Amount, const FString& CurrencyTemplateId,
	TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete)
{
	if (!RequireNotEmpty(Currency, TEXT("Currency"), OnComplete)
		|| !RequireNotEmpty(CurrencyTemplateId, TEXT("Currency Template ID"), OnComplete))
	{
		return;
	}

	const TSharedPtr<FFlockPlayerProvider> Players = PlayerProvider.Pin();
	if (!Players.IsValid())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockPlayerData>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
				TEXT("Flock player data is not available, so the player's wallet cannot be found"), FFlockErrorHints::InitializeFlockFirst())));
		}
		return;
	}

	const FString CurrencyCopy = Currency;
	const int32 SignInNumber = Session->GetSignInNumber();
	const TWeakPtr<FFlockCommandProvider> WeakSelf = AsShared();
	Players->GetMyDataByTemplate(CurrencyTemplateId,
		[WeakSelf, CurrencyCopy, Amount, SignInNumber, OnComplete](TFlockResult<FFlockPlayerData> WalletResult)
		{
			const TSharedPtr<FFlockCommandProvider> Self = WeakSelf.Pin();
			if (!Self.IsValid() || Self->FailIfSignInEnded(SignInNumber, OnComplete))
			{
				return;
			}
			if (!WalletResult.bSuccess)
			{
				if (OnComplete)
				{
					OnComplete(WalletResult);
				}
				return;
			}
			if (WalletResult.Value.Id.IsEmpty())
			{
				if (OnComplete)
				{
					OnComplete(TFlockResult<FFlockPlayerData>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
						TEXT("The signed-in player has no wallet record for that currency template"), TEXT("Check the Currency Template ID is the id of the Game Version's currency template in the Flock dashboard. ") + FFlockErrorHints::NoWalletInThisVersion())));
				}
				return;
			}

			// Money is never queued: a grant that replays later is a grant the player may have already been
			// given, and the SDK has no way to tell. Fail loudly instead.
			if (!Self->IsServerReachable())
			{
				if (OnComplete)
				{
					OnComplete(TFlockResult<FFlockPlayerData>::Fail(FFlockError::Make(EFlockErrorType::Connection,
						TEXT("Add game funds requires a network connection; money grants are not queued offline."))));
				}
				return;
			}

			TSharedRef<FJsonObject> Body = MakeCommandBody(WalletResult.Value.Id);
			Body->SetStringField(TEXT("currency"), CurrencyCopy);
			Body->SetNumberField(TEXT("amount"), Amount);

			// bIdempotent=false: an ambiguous failure may mean the credit already landed, so the retry
			// handler must surface it rather than re-post and double-credit.
			Self->PostCommand(FlockEndpoints::CommandAddGameFunds, SerializeObject(Body), TEXT("Add game funds"),
				/*bIdempotent*/ false, OnComplete, /*bMovesMoney*/ true);
		});
}

// ────────────────────────────────  Offline queue  ──────────────────────────────

void FFlockCommandProvider::FlushPendingWrites(TFunction<void(TFlockResult<int32>)> OnComplete)
{
	// The guard lives here rather than only in the auto-flush trigger, so a manual flush and an automatic
	// one can't run the queue at once and post the same command twice. Game-thread only, so a plain bool
	// is enough.
	if (bFlushInFlight)
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<int32>::Ok(0));
		}
		return;
	}

	EnsureQueueLoaded();
	// While a live write is still being sent the queue waits for it: it is older, and its end starts the flush.
	if (PendingWrites.Num() == 0 || !IsServerReachable() || IsALiveWriteBeingSent())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<int32>::Ok(0));
		}
		return;
	}

	bFlushInFlight = true;
	FlushPlayerId = QueuePlayerId;
	FlushNext(MakeShared<int32>(0), MoveTemp(OnComplete));
}

void FFlockCommandProvider::FlushNextWhileSignedIn(const TSharedRef<int32>& Delivered, TFunction<void(TFlockResult<int32>)> OnComplete)
{
	// The answer just handled belonged to the queue's player whatever happened since. The next write is that player's too,
	// and the command routes take no token, so nothing on the server would stop it going out after they signed out: the
	// queue waits for their next sign-in instead.
	if (!IsTheQueuesPlayer(Session->GetPlayerId()))
	{
		FinishFlush(*Delivered, MoveTemp(OnComplete));
		return;
	}
	FlushNext(Delivered, MoveTemp(OnComplete));
}

void FFlockCommandProvider::FlushNext(const TSharedRef<int32>& Delivered, TFunction<void(TFlockResult<int32>)> OnComplete)
{
	if (PendingWrites.Num() == 0)
	{
		FinishFlush(*Delivered, MoveTemp(OnComplete));
		return;
	}

	const FFlockPendingCommand Head = PendingWrites[0];
	const int32 SignInNumber = Session->GetSignInNumber();
	const TWeakPtr<FFlockCommandProvider> WeakSelf = AsShared();

	PostCommand(Head.Path, Head.PayloadJson, Head.Context, /*bIdempotent*/ true,
		[WeakSelf, Head, SignInNumber, Delivered, OnComplete](TFlockResult<FFlockPlayerData> Result)
		{
			const TSharedPtr<FFlockCommandProvider> Self = WeakSelf.Pin();
			if (!Self.IsValid())
			{
				return;
			}

			// The queue can be replaced under an in-flight replay, and the player can change under it without
			// the queue being reloaded at all — nothing on the logout/sign-in path calls EnsureQueueLoaded,
			// and the sign-in flush trigger returns early while a flush is in flight. So the head's bytes are
			// not enough: a replay that continued here would post the *next* entry with the new player's
			// bearer, and the server rejecting A's row under B's token would drop A's write for good.
			// Compare the identity of the queue, not just its head.
			// A *different signed-in player*, specifically: this answer is still handled after a sign-out (it is the queue's
			// player's), so a rejected write is dropped; FlushNextWhileSignedIn then stops before the next one goes out.
			const FString LivePlayerId = Self->Session->GetPlayerId();
			const bool bPlayerSwitched = !LivePlayerId.IsEmpty() && !Self->IsTheQueuesPlayer(LivePlayerId);
			if (bPlayerSwitched || !Self->HeadStillIs(Head))
			{
				Self->FinishFlush(*Delivered, OnComplete);
				// What is queued now waited behind this flush: its own trigger found this one running.
				Self->TriggerFlush();
				return;
			}

			if (Result.bSuccess)
			{
				Self->PendingWrites.RemoveAt(0);
				Self->PersistQueue();
				// The server's row has only this write: the ones still queued behind it stay laid over it.
				Self->OverlayQueuedWrites(Result.Value.Id);
				Self->ForgetRowsOfDroppedWrites();
				*Delivered += 1;
				Self->FlushNextWhileSignedIn(Delivered, OnComplete);
				return;
			}

			// **Only a completed exchange counts against the budget.** Connection, Timeout and Cancelled are
			// the no-HTTP-response set and all carry StatusCode 0; counting them would point the backstop at
			// exactly the case it exists to protect. A flush fires on the rising edge of reachability, and
			// the offline latch self-expires every 30 seconds — so a player who simply keeps the game open on
			// a plane generates an attempt every half-minute, and a budget that counted those would discard
			// their change after about half an hour of no network at all. The backstop is for verdicts the
			// classifier may have got wrong, and a verdict requires a server to have answered. A refused API key
			// or game version is no verdict either: the server checks both before it reads the write.
			const EFlockFailedSendAction Action = DecideFailedSendAction(Result.Error);
			const bool bServerAnswered = Action != EFlockFailedSendAction::RetryWithoutCountingAttempt;
			const int32 Attempts = bServerAnswered ? ++Self->PendingWrites[0].Attempts : Self->PendingWrites[0].Attempts;
			const bool bRejected = Action == EFlockFailedSendAction::Discard;
			const bool bExhausted = bServerAnswered && Attempts >= MaxReplayAttempts;

			if (!bRejected && !bExhausted)
			{
				// Not the backend's answer, and there is budget left: keep it queued and stop here, so
				// ordering survives to the next flush.
				if (bServerAnswered)
				{
					// Only persist when the count actually moved; an offline halt stays a read-only halt.
					Self->PersistQueue();
				}
				Self->Logger->LogWarning(FString::Printf(
					TEXT("Pending-write flush halted at '%s' (attempt %d of %d), will retry next flush: %s"),
					*Head.Context, Attempts, MaxReplayAttempts, *Result.Error.Message));
				Self->FinishFlush(*Delivered, OnComplete);
				if (Self->Session->GetSignInNumber() != SignInNumber)
				{
					// Stopped because the same player signed in again, and that sign-in's trigger found this flush running.
					Self->TriggerFlush();
				}
				return;
			}

			if (bRejected)
			{
				// The backend said no. It will never succeed, so drop it rather than let it block the queue.
				Self->Logger->LogError(FString::Printf(TEXT("Dropping rejected queued write '%s' (HTTP %d): %s"),
					*Head.Context, Result.Error.StatusCode, *Result.Error.Message));
			}
			else
			{
				// Nobody ever authoritatively rejected this one — it simply never became deliverable. Said
				// plainly, because this is the case where a change the player made is being discarded.
				Self->Logger->LogError(FString::Printf(
					TEXT("Dropping queued write '%s' after %d failed replays — it never became deliverable: %s"),
					*Head.Context, Attempts, *Result.Error.Message));
			}

			// Either way the server never accepted it, so the optimistic row it wrote has to go too.
			Self->PendingWrites.RemoveAt(0);
			Self->PersistQueue();
			Self->bRowsHoldDroppedWrites = true;
			Self->ForgetRowsOfDroppedWrites();
			Self->FlushNextWhileSignedIn(Delivered, OnComplete);
		});
}

void FFlockCommandProvider::FinishFlush(int32 Delivered, TFunction<void(TFlockResult<int32>)> OnComplete)
{
	bFlushInFlight = false;
	if (OnComplete)
	{
		OnComplete(TFlockResult<int32>::Ok(Delivered));
	}
}

int32 FFlockCommandProvider::GetPendingWriteCount()
{
	EnsureQueueLoaded();
	return PendingWrites.Num();
}

void FFlockCommandProvider::ClearPendingWrites()
{
	EnsureQueueLoaded();
	bRowsHoldDroppedWrites |= PendingWrites.Num() > 0;
	PendingWrites.Reset();
	PersistQueue();
	ForgetRowsOfDroppedWrites();
}

void FFlockCommandProvider::TriggerFlush()
{
	// Replays are player-scoped, so there is nothing safe to send while signed out.
	if (!Session->IsAuthenticated())
	{
		return;
	}
	const TSharedRef<IFlockLogger> Log = Logger;
	FlushPendingWrites([Log](TFlockResult<int32> Result)
	{
		if (Result.bSuccess && Result.Value > 0)
		{
			Log->LogInfo(FString::Printf(TEXT("Replayed %d queued command(s)."), Result.Value));
		}
	});
}

void FFlockCommandProvider::HandleTick(float DeltaSeconds)
{
	// Flush the instant connectivity returns, so queued writes don't wait for a focus change. Only ever
	// observable with a reachability probe set — the default probe always reports reachable, so this edge
	// never fires on its own.
	const bool bReachable = IsServerReachable();
	if (bReachable && !bWasReachable)
	{
		TriggerFlush();
	}
	else if (!bReachable && LiveWrites.IsValid())
	{
		// The writes waiting their turn go into the queue, so none is lost if the game closes before then.
		StartLiveWrites(AsShared(), LiveWrites.ToSharedRef());
	}
	bWasReachable = bReachable;
}

void FFlockCommandProvider::HandleBackgroundChanged(bool bBackgrounded)
{
	if (!bBackgrounded)
	{
		TriggerFlush();
	}
}

// ───────────────────────────────────  Internals  ───────────────────────────────

void FFlockCommandProvider::PostCommand(const FString& Path, const FString& PayloadJson, const FString& Context,
	bool bIdempotent, TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete, bool bMovesMoney)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const FString Url = MakeUrl(Path);
	const TWeakPtr<FFlockCommandProvider> WeakSelf = AsShared();

	// Bare response: the command routes answer with the player-data row at the root, not under `result`.
	// Headers are fetched inside the operation so a post-refresh replay carries the new bearer.
	FFlockRetryHandler::FOperation<FFlockPlayerData> Send =
		[ClientRef, Url, PayloadJson, WeakSelf](TFunction<void(TFlockResult<FFlockPlayerData>)> OnAttempt)
		{
			TMap<FString, FString> Headers;
			if (const TSharedPtr<FFlockCommandProvider> Self = WeakSelf.Pin())
			{
				Headers = Self->Session->GetAuthHeaders();
			}
			return ClientRef->PostJsonRaw<FFlockPlayerData>(Url, Headers, PayloadJson, MoveTemp(OnAttempt));
		};
	TFunction<void(TFlockResult<FFlockPlayerData>)> Done =
		[WeakSelf, OnComplete](TFlockResult<FFlockPlayerData> Result)
		{
			if (const TSharedPtr<FFlockCommandProvider> Self = WeakSelf.Pin())
			{
				if (Result.bSuccess)
				{
					Self->ApplyToPlayerCache(Result.Value);
					if (!Self->bFlushInFlight)
					{
						Self->OverlayQueuedWrites(Result.Value.Id);
					}
				}
			}
			if (OnComplete)
			{
				OnComplete(Result);
			}
		};
	// Never sent again as whoever signed in next: the server would refuse it, or take it for the wrong player.
	if (!bMovesMoney)
	{
		Execute<FFlockPlayerData>(ForTheCurrentSignInOnly<FFlockPlayerData>(MoveTemp(Send)), MoveTemp(Done), Context, bIdempotent);
		return;
	}
	// A fund grant that got no answer may have landed: the call ends unknown and the cached wallet is dropped.
	FMoneyCall Rules;
	Rules.ForgetPlayersData = FFlockPlayerProvider::ClearsPlayerDataCacheOf(PlayerProvider);
	Rules.FixWhenUnknown = TEXT("The funds may have been added: no answer said whether they were. Read the player's wallet before adding them again; a new AddGameFunds call adds them again.");
	ExecuteMoneyCall<FFlockPlayerData>(ForTheCurrentSignInOnly<FFlockPlayerData>(MoveTemp(Send)), MoveTemp(Done), Context, bIdempotent, MoveTemp(Rules));
}

void FFlockCommandProvider::SendQueueable(const FString& Path, const FString& PayloadJson, const FString& Context,
	const FString& PlayerDataId, const FFlockCommandData& OptimisticFields,
	TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete)
{
	const int32 SignInNumber = Session->GetSignInNumber();
	const FString PlayerId = Session->GetPlayerId();
	if (!LiveWrites.IsValid() || !LiveWrites->PlayerId.Equals(PlayerId, ESearchCase::CaseSensitive))
	{
		LiveWrites = MakeShared<FLiveWrites>();
		LiveWrites->PlayerId = PlayerId;
	}
	const TSharedRef<FLiveWrites> Writes = LiveWrites.ToSharedRef();
	const TWeakPtr<FFlockCommandProvider> WeakSelf = AsShared();
	Writes->Waiting.Add([WeakSelf, Writes, SignInNumber, Path, PayloadJson, Context, PlayerDataId, OptimisticFields, OnComplete = MoveTemp(OnComplete)]()
	{
		const TSharedPtr<FFlockCommandProvider> Self = WeakSelf.Pin();
		if (Self.IsValid() && Self->Session->GetSignInNumber() == SignInNumber)
		{
			Self->SendQueueableInTurn(Writes, Path, PayloadJson, Context, PlayerDataId, OptimisticFields, OnComplete);
		}
		else if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockPlayerData>::Fail(SignInEndedError()));
		}
	});
	StartLiveWrites(WeakSelf, Writes);
}

void FFlockCommandProvider::StartLiveWrites(const TWeakPtr<FFlockCommandProvider>& Provider, const TSharedRef<FLiveWrites>& Writes)
{
	// A loop, not each write starting the next: many that end at once, at a sign-out, would each end inside the last one.
	if (Writes->bStarting)
	{
		return;
	}
	Writes->bStarting = true;
	while (Writes->Waiting.Num() > 0)
	{
		if (Writes->bSending)
		{
			const TSharedPtr<FFlockCommandProvider> Self = Provider.Pin();
			if (!Self.IsValid() || !Self->Session->GetPlayerId().Equals(Writes->PlayerId, ESearchCase::CaseSensitive) || !Self->GoesIntoTheQueue())
			{
				break;
			}
		}
		const TFunction<void()> Next = Writes->Waiting[0];
		Writes->Waiting.RemoveAt(0);
		Next();
	}
	Writes->bStarting = false;
}

bool FFlockCommandProvider::GoesIntoTheQueue()
{
	EnsureQueueLoaded();
	// A write being replayed counts although the game cleared the queue under it: it may still be sent again.
	return !IsServerReachable() || PendingWrites.Num() > 0 || (bFlushInFlight && IsTheQueuesPlayer(FlushPlayerId));
}

bool FFlockCommandProvider::IsALiveWriteBeingSent() const
{
	return LiveWrites.IsValid() && LiveWrites->bSending && LiveWrites->PlayerId.Equals(Session->GetPlayerId(), ESearchCase::CaseSensitive);
}

void FFlockCommandProvider::SendQueueableInTurn(const TSharedRef<FLiveWrites>& Writes, const FString& Path, const FString& PayloadJson,
	const FString& Context, const FString& PlayerDataId, const FFlockCommandData& OptimisticFields,
	TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete)
{
	EnsureQueueLoaded();
	const bool bReachable = IsServerReachable();
	if (GoesIntoTheQueue())
	{
		// With nobody signed in it would be queued for no player, answered as done and never sent: refused instead, as the
		// server refuses it online.
		if (!Session->IsAuthenticated())
		{
			if (OnComplete)
			{
				OnComplete(TFlockResult<FFlockPlayerData>::Fail(
					FFlockError::MakeWithFix(EFlockErrorType::Auth, TEXT("No player is signed in, so the write was not queued"),
						Session->GetNotSignedInFix())));
			}
			return;
		}
		const FFlockPlayerData Optimistic = EnqueueWrite(Path, PayloadJson, Context, PlayerDataId, OptimisticFields, bReachable);
		if (bReachable)
		{
			FlushPendingWrites();
		}
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockPlayerData>::Ok(Optimistic));
		}
		return;
	}

	Writes->bSending = true;
	const TWeakPtr<FFlockCommandProvider> WeakSelf = AsShared();
	PostCommand(Path, PayloadJson, Context, /*bIdempotent*/ true, [WeakSelf, Writes, OnComplete](TFlockResult<FFlockPlayerData> Result)
	{
		if (OnComplete)
		{
			OnComplete(MoveTemp(Result));
		}
		Writes->bSending = false;
		StartLiveWrites(WeakSelf, Writes);
		// What went into the queue meanwhile waited for this one.
		const TSharedPtr<FFlockCommandProvider> Self = WeakSelf.Pin();
		if (Self.IsValid() && !Writes->bSending)
		{
			Self->TriggerFlush();
		}
	});
}

FFlockPlayerData FFlockCommandProvider::EnqueueWrite(const FString& Path, const FString& PayloadJson,
	const FString& Context, const FString& PlayerDataId, const FFlockCommandData& OptimisticFields, bool bReachable)
{
	EnsureQueueLoaded();
	const int32 WaitingBefore = PendingWrites.Num();

	FFlockPendingCommand Pending;
	Pending.Path = Path;
	Pending.PayloadJson = PayloadJson;
	Pending.Context = Context;
	Pending.PlayerDataId = PlayerDataId;
	PendingWrites.Add(Pending);
	DropTheOldestPastTheLimit();
	PersistQueue();

	if (bReachable)
	{
		Logger->LogInfo(FString::Printf(TEXT("%s: queued behind %d earlier write(s) still being sent, so it cannot overtake them"),
			*Context, WaitingBefore));
	}
	else
	{
		Logger->LogWarning(FString::Printf(TEXT("%s: offline — queued for sync on reconnect"), *Context));
	}

	// Overlay the change onto the cached row so a read-after-write is consistent. An uncached row yields an
	// empty record; the authoritative values land when the queue replays.
	FFlockPlayerData Row;
	const TSharedPtr<FFlockPlayerProvider> Players = PlayerProvider.Pin();
	if (!Players.IsValid())
	{
		return FFlockPlayerData();
	}
	const bool bCached = Players->TryGetCachedRow(PlayerDataId, Row);
	if (bCached && !OptimisticFields.IsEmpty())
	{
		Row.Data.OverlayFields(OptimisticFields.ToJsonObject());
		Players->ApplyServerPlayerData(Row);
	}
	Players->RememberWhatWasWritten(PlayerDataId, OptimisticFields.ToJsonObject());
	return bCached ? Row : FFlockPlayerData();
}

void FFlockCommandProvider::DropTheOldestPastTheLimit()
{
	const int32 Dropped = PendingWrites.Num() - MostWritesKept;
	if (Dropped <= 0)
	{
		return;
	}
	// The one a flush is sending may be on the server already, and its answer takes it off the queue: the next oldest goes instead.
	const int32 BeingSent = bFlushInFlight && IsTheQueuesPlayer(FlushPlayerId) ? 1 : 0;
	bRowsHoldDroppedWrites = true;
	PendingWrites.RemoveAt(BeingSent, Dropped);
	if (!bToldTheQueueIsFull)
	{
		bToldTheQueueIsFull = true;
		Logger->LogWarning(FString::Printf(TEXT("%d of the player's saves wait to be sent, the most the queue holds, so the oldest is dropped for each new one until some are sent. Saving less often while offline keeps them all."),
			MostWritesKept));
	}
}

void FFlockCommandProvider::ForgetRowsOfDroppedWrites()
{
	// The writes still waiting show in the same rows, so this waits for the last of them.
	const TSharedPtr<FFlockPlayerProvider> Players = PlayerProvider.Pin();
	if (PendingWrites.Num() > 0)
	{
		return;
	}
	bToldTheQueueIsFull = false;
	if (bRowsHoldDroppedWrites && Players.IsValid())
	{
		bRowsHoldDroppedWrites = false;
		Players->ClearPlayerDataCache();
	}
}

void FFlockCommandProvider::EnsureQueueLoaded()
{
	// Reload whenever the signed-in player changes (logout included, which loads the empty queue for no
	// player). The previous player's in-memory writes are dropped so they can't replay under a new login;
	// their persisted copy stays under their own scope and replays when they sign back in.
	const FString PlayerId = Session->GetPlayerId();
	if (bQueueLoaded && IsTheQueuesPlayer(PlayerId))
	{
		return;
	}
	bQueueLoaded = true;
	QueuePlayerId = PlayerId;
	PendingWrites.Reset();
	ForgetRowsOfDroppedWrites();

	const TSharedPtr<FFlockSnapshotStore> Store = GetSnapshotStore();
	FString Payload;
	if (Store.IsValid() && Store->TryRead(GetQueueScope(), PendingWritesKey, Payload))
	{
		TArray<FFlockPendingCommand> Saved;
		if (FFlockJsonUtils::ArrayFromPlainJson(Payload, Saved))
		{
			PendingWrites = MoveTemp(Saved);
		}
	}
}

void FFlockCommandProvider::PersistQueue()
{
	const TSharedPtr<FFlockSnapshotStore> Store = GetSnapshotStore();
	if (!Store.IsValid())
	{
		return;
	}
	FString Payload;
	if (FFlockJsonUtils::ArrayToPlainJson(PendingWrites, Payload))
	{
		Store->Write(GetQueueScope(), PendingWritesKey, Payload);
	}
}

FString FFlockCommandProvider::GetQueueScope() const
{
	// QueuePlayerId, not the live player id, so a persist always writes back to the scope it loaded from.
	//
	// NOT version-scoped, and that is the point. Every other scope in this SDK starts with the game version
	// so a new build drops the previous one's cached answers. A queued write is not a cached answer — it
	// exists nowhere else and the server has never seen it. This scope used to start with the version, so
	// shipping a build with a new GameVersionId had PruneOtherVersions delete the player's unsent writes: no
	// error, no log, and the player simply lost what they did offline.
	//
	// A write queued against an older version still routes (the entry stores the operation, not a URL) and
	// still addresses the right row (PlayerDataId is version-independent). If the template changed underneath
	// it the server refuses the replay — an ANSWERED failure, which the queue drops and reports. Far better
	// than deleting the write unasked.
	return FString::Printf(TEXT("%s/%s/%s"),
		FFlockSnapshotStore::StateScope, SnapshotCategory, *QueuePlayerId);
}

void FFlockCommandProvider::ApplyToPlayerCache(const FFlockPlayerData& Row)
{
	if (const TSharedPtr<FFlockPlayerProvider> Players = PlayerProvider.Pin())
	{
		Players->ApplyServerPlayerData(Row);
	}
}

bool FFlockCommandProvider::HasQueuedWriteTo(const FString& PlayerDataId) const
{
	return PendingWrites.ContainsByPredicate([&PlayerDataId](const FFlockPendingCommand& Pending) { return Pending.PlayerDataId == PlayerDataId; });
}

void FFlockCommandProvider::OverlayQueuedWrites(const FString& PlayerDataId)
{
	const TSharedPtr<FFlockPlayerProvider> Players = PlayerProvider.Pin();
	FFlockPlayerData Row;
	EnsureQueueLoaded();
	if (!Players.IsValid() || !HasQueuedWriteTo(PlayerDataId))
	{
		return;
	}
	// Gathered first and laid over once: a long queue to one row is laid over it again after every answer.
	const TSharedRef<FJsonObject> Fields = MakeShared<FJsonObject>();
	for (const FFlockPendingCommand& Pending : PendingWrites)
	{
		TSharedPtr<FJsonObject> Body;
		if (Pending.PlayerDataId != PlayerDataId || !FFlockJsonUtils::TryParseObject(Pending.PayloadJson, Body) || !Body.IsValid())
		{
			continue;
		}
		// An unlock has neither: the server decides what it writes.
		const TSharedPtr<FJsonObject>* Data = nullptr;
		FString Key;
		if (Body->TryGetObjectField(TEXT("data"), Data))
		{
			for (const auto& Pair : (*Data)->Values)
			{
				Fields->SetField(FString(*Pair.Key), Pair.Value);
			}
		}
		else if (Body->TryGetStringField(TEXT("key"), Key))
		{
			Fields->SetField(Key, Body->TryGetField(TEXT("value")));
		}
	}
	if (Players->TryGetCachedRow(PlayerDataId, Row))
	{
		Row.Data.OverlayFields(Fields);
		Players->ApplyServerPlayerData(Row);
	}
	Players->RememberWhatWasWritten(PlayerDataId, Fields);
}

bool FFlockCommandProvider::FailIfSignInEnded(int32 SignInNumber, const TFunction<void(TFlockResult<FFlockPlayerData>)>& OnComplete) const
{
	if (Session->GetSignInNumber() == SignInNumber)
	{
		return false;
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<FFlockPlayerData>::Fail(SignInEndedError()));
	}
	return true;
}

bool FFlockCommandProvider::HeadStillIs(const FFlockPendingCommand& Entry) const
{
	return PendingWrites.Num() > 0
		&& PendingWrites[0].Path == Entry.Path
		&& PendingWrites[0].PayloadJson == Entry.PayloadJson;
}

bool FFlockCommandProvider::IsTheQueuesPlayer(const FString& PlayerId) const
{
	// Letter for letter: ids differing only in case are two players.
	return PlayerId.Equals(QueuePlayerId, ESearchCase::CaseSensitive);
}
