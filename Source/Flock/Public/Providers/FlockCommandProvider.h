// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "Analytics/FlockLifecyclePump.h"
#include "Auth/FlockAuthSession.h"
#include "CoreMinimal.h"
#include "Http/FlockProviderBase.h"
#include "Models/FlockCommandModels.h"
#include "Models/FlockPlayerModels.h"

class FFlockPlayerProvider;

/**
 * Game commands: the authoritative, server-validated mutations of a player's data.
 *
 * Every command posts to a route under `game_command/` and answers with the whole updated player-data row, which
 * is written straight back through the player provider's cache — so a read right after a mutation sees the
 * new values rather than the pre-write ones.
 *
 * **Money is never queued and never retried blind.** AddGameFunds fails outright when the server can't be
 * reached instead of joining the offline queue, and posts non-idempotently so an ambiguous failure (the
 * request may have committed before the connection dropped) surfaces to the caller rather than being
 * re-sent into a double credit. The queueable commands — generic data updates, single-field updates,
 * achievement unlocks — are the ones a replay can repeat harmlessly.
 *
 * Offline queue: a queueable command issued with no connectivity is persisted under a **player-scoped**
 * snapshot key, overlaid optimistically onto the cached row, and replayed in order on the next flush. The
 * player scoping is the point — one player's queued writes must never replay under another's auth, so the
 * queue reloads whenever the signed-in player changes. Flushes are single-flight (a manual flush and an
 * automatic one can't both drain the queue and double-post) and stop at the first transient failure,
 * keeping the rest queued. A permanent 4xx will never succeed (FFlockError::IsPermanentFailure), so that entry is dropped — and the
 * optimistic row it wrote is evicted, since the server never accepted it.
 *
 * Auto-flush triggers mirror the queue's own lifecycle: returning to the foreground, connectivity coming
 * back mid-session (only observable when a reachability probe is set — UE has no dependable cross-platform
 * one, so the default probe always reports reachable), and signing in. The subsystem drives the last of
 * those; the provider owns its own lifecycle pump for the first two, because it must keep working with
 * analytics switched off.
 *
 * Completion-lambda rule: capture shared refs / weak self / values only — never `this`. Continuations that
 * re-enter the provider pin a TWeakPtr to itself, so teardown with requests in flight stays safe.
 */
class FLOCK_API FFlockCommandProvider
	: public FFlockProviderBase
	, public TSharedFromThis<FFlockCommandProvider>
{
public:
	/**
	 * The scope segment the offline write queue lives under.
	 *
	 * Public because the subsystem names it when migrating a queue written by a build before 1.9.0 — see
	 * FFlockSnapshotStore::MigrateLegacyState. One source of truth, so the migration cannot drift from the
	 * location it migrates to.
	 */
	static const TCHAR* const SnapshotCategory;

	FFlockCommandProvider(const TSharedRef<FFlockHttpClient>& InClient, const FFlockRetryPolicy& InPolicy,
		const TSharedRef<IFlockLogger>& InLogger, const TSharedRef<FFlockAuthSession>& InSession,
		const FString& InVersionedApiUrl, const TSharedPtr<FFlockSnapshotStore>& InSnapshotStore,
		const FString& InGameVersionId);

	virtual ~FFlockCommandProvider() override;

	/**
	 * Wires the player provider used for the cache write-through, the offline overlay, and eviction. Weak,
	 * and may go null on teardown — every use pins it and skips when it can't. Set once at construction.
	 */
	void SetPlayerProvider(const TWeakPtr<FFlockPlayerProvider>& InPlayerProvider) { PlayerProvider = InPlayerProvider; }

	/** Starts the lifecycle pump that auto-flushes on foreground/reconnect. Idempotent. */
	void Initialize();

	/** Stops the pump. Anything still queued stays on disk and replays next run. Idempotent. */
	void Shutdown();

	// ── Commands ──

	/**
	 * Replaces a player-data row with Data. The server replaces the whole row and needs every field the template
	 * declares, nullable ones included: one left out is refused with game_command.template_validation_failed naming
	 * it. To change one field, use UpdatePlayerDataField. Queued when offline (the cached row is overlaid so a
	 * read-after-write is consistent), posted immediately otherwise.
	 */
	void UpdatePlayerData(const FString& PlayerDataId, const FFlockCommandData& Data,
		TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete);

	/** Writes a single field onto a player-data row. Same offline behavior as UpdatePlayerData. */
	void UpdatePlayerDataField(const FString& PlayerDataId, const FString& Key, const FFlockCommandValue& Value,
		TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete);

	/**
	 * Unlocks an achievement on the signed-in player's achievements row — the row for the player template
	 * tagged "achievement", which the SDK resolves, so there is no id to pass. Queued when offline.
	 */
	void UnlockAchievement(const FString& AchievementName,
		TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete);

	/**
	 * Adds funds to the signed-in player's wallet, resolving the "currency"-tagged player template at
	 * runtime. Prefer the template-id overload where the id is known — it skips the lookup.
	 *
	 * Money-safe: fails with a Connection error when the server is unreachable (never queued) and does not
	 * retry an ambiguous failure (never double-credits).
	 */
	void AddGameFunds(const FString& Currency, int32 Amount,
		TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete);

	/**
	 * AddGameFunds against a known "currency"-tagged template id; the player's wallet row is resolved from
	 * it, so there is still no player-data id to pass. Same money-safety rules.
	 */
	void AddGameFunds(const FString& Currency, int32 Amount, const FString& CurrencyTemplateId,
		TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete);

	// ── Offline queue ──

	/**
	 * Replay attempts a single queued write gets before it is dropped as undeliverable.
	 *
	 * **Only a completed exchange counts**, and not one refused for the API key or the game version, which are
	 * checked before the write is read. A failure that never reached the server — Connection, Timeout,
	 * Cancelled, all of which carry `StatusCode` 0 — does not spend budget, and that gate is what makes this
	 * number safe. Without it a real outage burns the budget on its own: a flush fires on the rising edge of
	 * reachability, the HTTP client's offline latch self-expires every 30 seconds, so a game left open with
	 * no network manufactures an attempt every half-minute and would discard the player's change in about
	 * half an hour. A real outage must keep the player's writes; this exists only so that a verdict the
	 * classifier may have got wrong cannot block the queue forever — and a verdict needs a server to have
	 * answered.
	 */
	static constexpr int32 MaxReplayAttempts = 50;

	/**
	 * Replays queued commands oldest-first, reporting how many were delivered. Stops at the first transient
	 * failure (the rest stay queued); drops an entry the server permanently rejected. Single-flight: a
	 * second call while one is running completes immediately with the count so far, which is zero. So does one made
	 * while an older save is still being sent: the queue then goes out by itself once that save is done.
	 */
	void FlushPendingWrites(TFunction<void(TFlockResult<int32>)> OnComplete = nullptr);

	/** How many commands are waiting for the signed-in player. Loads the queue from disk on first ask. */
	int32 GetPendingWriteCount();

	/** Lays the writes still queued for a row over its cached and last-read copies, oldest first: a server answer older than they are lacks them. */
	void OverlayQueuedWrites(const FString& PlayerDataId);

	/** Drops the signed-in player's queued commands without sending them, on disk and in memory. */
	void ClearPendingWrites();

	/** The pump driving foreground/reconnect auto-flush; exposed so tests can raise those without the engine. */
	FFlockLifecyclePump& GetPumpForTesting() { return Pump; }

	int32 GetMostWritesKeptForTesting() const { return MostWritesKept; }
	void SetMostWritesKeptForTesting(int32 Most) { MostWritesKept = Most; }

private:
	FString MakeUrl(const FString& Path) const { return FString::Printf(TEXT("%s/%s"), *VersionedApiUrl, *Path); }

	/**
	 * Posts a command body and writes the returned row through the player cache. bMovesMoney (the fund grant) ends a call
	 * with no answer saying whether it was done as bOutcomeUnknown, and drops the cached player data then.
	 */
	void PostCommand(const FString& Path, const FString& PayloadJson, const FString& Context, bool bIdempotent,
		TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete, bool bMovesMoney = false);

	/**
	 * The shared offline/online fork for a queueable command: offline, or while older writes of this player are still
	 * queued, it persists, overlays the cached row and answers Ok with that row (online, a flush is started); otherwise it
	 * posts. A write sent past a queued one would reach the server first, and the queued one's replay would then undo it.
	 * Never used by AddGameFunds.
	 *
	 * One live write of a player at a time: each waits until the one before it has nothing more to send, retries included, or
	 * an older one sent again would land after a newer one and undo it. Offline nothing waits: it is saved in the queue at once.
	 */
	void SendQueueable(const FString& Path, const FString& PayloadJson, const FString& Context,
		const FString& PlayerDataId, const FFlockCommandData& OptimisticFields,
		TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete);

	/** The live writes of one player. */
	struct FLiveWrites
	{
		FString PlayerId;
		/** One is being sent, or waits to be sent again. */
		bool bSending = false;
		bool bStarting = false;
		/** Oldest first; each sends or queues one write. */
		TArray<TFunction<void()>> Waiting;
	};

	/** The sending or queueing half of SendQueueable, run at the write's turn. */
	void SendQueueableInTurn(const TSharedRef<FLiveWrites>& Writes, const FString& Path, const FString& PayloadJson, const FString& Context,
		const FString& PlayerDataId, const FFlockCommandData& OptimisticFields,
		TFunction<void(TFlockResult<FFlockPlayerData>)> OnComplete);

	/** Runs the waiting writes whose turn it is: the next one once nothing is being sent, and any that goes into the queue. */
	static void StartLiveWrites(const TWeakPtr<FFlockCommandProvider>& Provider, const TSharedRef<FLiveWrites>& Writes);

	/** Whether a write made now goes into the queue: offline, or behind older ones queued already. */
	bool GoesIntoTheQueue();

	/** Whether a live write of the signed-in player is still being sent, so the queue, which is newer, waits for it. */
	bool IsALiveWriteBeingSent() const;

	bool HasQueuedWriteTo(const FString& PlayerDataId) const;

	/** Fails a call whose sign-in ended while it read the row it writes to, so it never goes out as the next player. */
	bool FailIfSignInEnded(int32 SignInNumber, const TFunction<void(TFlockResult<FFlockPlayerData>)>& OnComplete) const;

	/** Persists the write and returns the optimistically-updated cached row (an empty row when uncached). */
	FFlockPlayerData EnqueueWrite(const FString& Path, const FString& PayloadJson, const FString& Context,
		const FString& PlayerDataId, const FFlockCommandData& OptimisticFields, bool bReachable);

	/** Drains the head of the queue, then recurses; ends the flush on an empty queue or a transient failure. */
	void FlushNext(const TSharedRef<int32>& Delivered, TFunction<void(TFlockResult<int32>)> OnComplete);

	/** FlushNext, or the end of the flush once the queue's player is no longer the one signed in. */
	void FlushNextWhileSignedIn(const TSharedRef<int32>& Delivered, TFunction<void(TFlockResult<int32>)> OnComplete);

	/** Ends the in-flight flush: clears the guard and reports the count exactly once. */
	void FinishFlush(int32 Delivered, TFunction<void(TFlockResult<int32>)> OnComplete);

	/** Fire-and-forget flush used by the automatic triggers; skipped while signed out. */
	void TriggerFlush();

	void HandleTick(float DeltaSeconds);
	void HandleBackgroundChanged(bool bBackgrounded);

	/** Loads the queue for the signed-in player, reloading whenever that player changes (logout included). */
	void EnsureQueueLoaded();
	void PersistQueue();

	/** "_state/command/<player id>" — one queue per player, so a replay can't cross accounts, kept apart from any game version. */
	FString GetQueueScope() const;

	/** Folds a mutated row into the player cache. No-op without a player provider. */
	void ApplyToPlayerCache(const FFlockPlayerData& Row);

	/** The queue is saved whole with each write, so it holds so many and no more. */
	void DropTheOldestPastTheLimit();

	/** Once nothing waits to be sent, so the next read brings what the server holds rather than what a dropped or refused write left in the cache. */
	void ForgetRowsOfDroppedWrites();

	/**
	 * True when the head of the queue is still the entry a completion was sent for — i.e. ClearPendingWrites()
	 * did not empty it and nothing reloaded a different queue underneath.
	 *
	 * **Not sufficient on its own**, and the flush completion checks the player id too. A sign-out/sign-in
	 * during an in-flight replay does not reload the queue at all — nothing on that path calls
	 * EnsureQueueLoaded, and the sign-in flush trigger returns early while a flush is in flight — so the head
	 * still matches while the bearer has changed underneath it.
	 */
	bool HeadStillIs(const FFlockPendingCommand& Entry) const;

	/** Whether PlayerId is the queue's player, compared letter for letter: the one place that comparison is made. */
	bool IsTheQueuesPlayer(const FString& PlayerId) const;


	TSharedRef<FFlockAuthSession> Session;
	TWeakPtr<FFlockPlayerProvider> PlayerProvider;
	FString VersionedApiUrl;

	FFlockLifecyclePump Pump;

	/** Oldest-first; index 0 is the head. A TArray, not a queue type, because it is persisted as a list. */
	TArray<FFlockPendingCommand> PendingWrites;
	int32 MostWritesKept = 1000;
	bool bToldTheQueueIsFull = false;
	/** The cached rows show a write that was dropped or refused. They stay while others wait: those show there too, and offline nothing could be read in their place. */
	bool bRowsHoldDroppedWrites = false;
	bool bQueueLoaded = false;
	FString QueuePlayerId;

	bool bFlushInFlight = false;
	FString FlushPlayerId;

	/** Those of the player who wrote last; another player gets their own, so their writes never wait for the last one's. */
	TSharedPtr<FLiveWrites> LiveWrites;
	bool bWasReachable = true;

	static const TCHAR* const PendingWritesKey;
};
