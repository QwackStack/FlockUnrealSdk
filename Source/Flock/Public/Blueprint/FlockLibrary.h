// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Models/FlockAnalyticsModels.h"
#include "FlockLibrary.generated.h"

class UFlockEvents;

/**
 * Blueprint convenience nodes that resolve the Flock subsystem from the calling graph's world context, so
 * a graph can log an event, read auth state, and so on without first getting the Flock Subsystem and wiring
 * it into a Target pin. Each is a plain (non-async) node — the calls are fire-and-forget or a simple state
 * read, so there is no outcome pin to wait on — the way UGameplayStatics exposes subsystem-backed helpers.
 *
 * These are a thin facade over UFlockSubsystem: every node is a safe no-op / default when the SDK cannot be
 * resolved or is not yet initialized, exactly like the subsystem methods they forward to. One-time setup
 * (Initialize / Shutdown) stays on the subsystem, where you already have it in hand.
 */
UCLASS()
class FLOCK_API UFlockLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	// ── Analytics (fire-and-forget + state) ──

	/**
	 * Records a diagnostic message (spooled, delivered on the next flush). Ignored without consent. Not for
	 * gameplay — use Flock Track Event.
	 *
	 * Build Extra Data with the Flock Metadata nodes, which turn a number or a flag into the string the
	 * diagnostics wire stores.
	 *
	 * Surface: log_event — read on Diagnostics → Events.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Diagnostics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "ExtraData", DisplayName = "Flock Log Diagnostic Event"))
	static void LogDiagnosticEvent(const UObject* WorldContextObject, const FString& Message,
		const TMap<FString, FString>& ExtraData);

	/**
	 * Records a recoverable logic fault. Leave Details at its default if you have nothing to add.
	 *
	 * Surface: log_event — read on Diagnostics → Errors.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Diagnostics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Details", DisplayName = "Flock Log Diagnostic Error"))
	static void LogDiagnosticError(const UObject* WorldContextObject, const FString& Message, const FFlockLogDetails& Details);

	/**
	 * Records an exception you report yourself. Leave Stack Trace empty to have the callstack captured for you.
	 *
	 * Surface: log_event — read on Diagnostics → Errors.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Diagnostics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Details", DisplayName = "Flock Log Diagnostic Exception"))
	static void LogDiagnosticException(const UObject* WorldContextObject, const FString& Message, const FString& StackTrace,
		const FFlockLogDetails& Details);

	/**
	 * The former name of Flock Log Diagnostic Event, kept so existing graphs keep working. It sat beside the
	 * analytics nodes under one category and read like the way to record gameplay, which it never was.
	 *
	 * Surface: log_event — read on Diagnostics → Events.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Diagnostics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "ExtraData", DisplayName = "Flock Log Event", DeprecatedFunction,
		DeprecationMessage = "Renamed to Flock Log Diagnostic Event, which is the surface it writes to. Flock Track Event is the one the Game Metrics dashboards read."))
	static void LogEvent(const UObject* WorldContextObject, const FString& Message, const TMap<FString, FString>& ExtraData);

	/**
	 * The former name of Flock Log Diagnostic Error, kept so existing graphs keep working.
	 *
	 * Surface: log_event — read on Diagnostics → Errors.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Diagnostics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Details", DisplayName = "Flock Log Error", DeprecatedFunction,
		DeprecationMessage = "Renamed to Flock Log Diagnostic Error, which is the surface it writes to."))
	static void LogError(const UObject* WorldContextObject, const FString& Message, const FFlockLogDetails& Details);

	/**
	 * The former name of Flock Log Diagnostic Exception, kept so existing graphs keep working.
	 *
	 * Surface: log_event — read on Diagnostics → Errors.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Diagnostics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Details", DisplayName = "Flock Log Exception", DeprecatedFunction,
		DeprecationMessage = "Renamed to Flock Log Diagnostic Exception, which is the surface it writes to."))
	static void LogException(const UObject* WorldContextObject, const FString& Message, const FString& StackTrace,
		const FFlockLogDetails& Details);

	/**
	 * Records a screen_view event (with Analytics Send Default Events on), also without a session, and counts the view in
	 * the running session. A name that is empty or only spaces is neither recorded nor counted, and a warning says so.
	 *
	 * Surface: analytics — read on Dashboards → Game Metrics.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Record Screen View"))
	static void RecordScreenView(const UObject* WorldContextObject, const FString& ScreenName);

	/**
	 * Records a gameplay event for the Game Metrics dashboards — not Flock Log Diagnostic Event, which writes an
	 * engineering entry. Build Properties with the Flock Event Property nodes, which keep a number a number.
	 * Returns false when refused (analytics off, no consent, an empty name, a name over 200 characters or a category
	 * over 100, the reserved session_started, or one of the SDK's own events: session_end, app_open, first_launch,
	 * app_update, store_purchase, screen_view). Every event carries the flock_ parameters (platform, device, versions,
	 * language, session number).
	 *
	 * Surface: analytics — read on Dashboards → Game Metrics.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Properties", DisplayName = "Flock Track Event"))
	static bool TrackEvent(const UObject* WorldContextObject, const FString& EventName, const FFlockCommandData& Properties,
		const FString& EventCategory);

	// ── The tracking plan's events ──
	// Each node is a Flock Track Event with the plan's event, category and property names, and returns the same; Analytics
	// Send Default Events does not turn them off. Every pin is optional: a number pin left at its default, the lowest
	// integer (-2147483648), is not sent, and neither is an empty text; zero is a value and is sent. Extra Properties adds
	// more; a pin wins over the same key in it, in any letter case.

	/**
	 * A player begins a level or chapter, after loading finishes: sends level_start (category gameplay) with level and
	 * difficulty. A number pin left at -2147483648 is not sent.
	 * Extra Properties adds more properties; a pin that is set wins over the same key there. Returns false when the
	 * event was refused or dropped (analytics off, no consent, nobody signed in with no queue).
	 *
	 * Surface: analytics — read on Dashboards → Game Metrics.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Difficulty, ExtraProperties", AdvancedDisplay = "ExtraProperties",
		CPP_Default_Level = "-2147483648", DisplayName = "Flock Track Level Start"))
	static bool TrackLevelStart(const UObject* WorldContextObject, int32 Level, const FString& Difficulty,
		const FFlockCommandData& ExtraProperties);

	/**
	 * A player finishes a level, before the results screen: sends level_complete (category gameplay) with level, score,
	 * duration_seconds and stars. A number pin left at -2147483648 is not sent; zero stars is sent.
	 * Extra Properties adds more properties; a pin that is set wins over the same key there. Returns false when the
	 * event was refused or dropped (analytics off, no consent, nobody signed in with no queue).
	 *
	 * Surface: analytics — read on Dashboards → Game Metrics.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "ExtraProperties", AdvancedDisplay = "ExtraProperties",
		CPP_Default_Level = "-2147483648", CPP_Default_Score = "-2147483648", CPP_Default_DurationSeconds = "-2147483648",
		CPP_Default_Stars = "-2147483648", DisplayName = "Flock Track Level Complete"))
	static bool TrackLevelComplete(const UObject* WorldContextObject, int32 Level, int32 Score, int32 DurationSeconds,
		int32 Stars, const FFlockCommandData& ExtraProperties);

	/**
	 * A player loses or leaves a level unfinished (death, timeout or quitting): sends level_fail (category gameplay) with
	 * level, reason and duration_seconds. A number pin left at -2147483648 is not sent.
	 * Extra Properties adds more properties; a pin that is set wins over the same key there. Returns false when the
	 * event was refused or dropped (analytics off, no consent, nobody signed in with no queue).
	 *
	 * Surface: analytics — read on Dashboards → Game Metrics.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Reason, ExtraProperties", AdvancedDisplay = "ExtraProperties",
		CPP_Default_Level = "-2147483648", CPP_Default_DurationSeconds = "-2147483648", DisplayName = "Flock Track Level Fail"))
	static bool TrackLevelFail(const UObject* WorldContextObject, int32 Level, const FString& Reason, int32 DurationSeconds,
		const FFlockCommandData& ExtraProperties);

	/**
	 * A checkpoint or save point inside a level activates: sends checkpoint_start (category gameplay) with level and
	 * checkpoint. A number pin left at -2147483648 is not sent.
	 * Extra Properties adds more properties; a pin that is set wins over the same key there. Returns false when the
	 * event was refused or dropped (analytics off, no consent, nobody signed in with no queue).
	 *
	 * Surface: analytics — read on Dashboards → Game Metrics.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Checkpoint, ExtraProperties", AdvancedDisplay = "ExtraProperties",
		CPP_Default_Level = "-2147483648", DisplayName = "Flock Track Checkpoint"))
	static bool TrackCheckpoint(const UObject* WorldContextObject, int32 Level, const FString& Checkpoint,
		const FFlockCommandData& ExtraProperties);

	/**
	 * The player completes a tutorial step: sends tutorial_step (category ui) with step and step_name. A number pin left at
	 * -2147483648 is not sent.
	 * Extra Properties adds more properties; a pin that is set wins over the same key there. Returns false when the
	 * event was refused or dropped (analytics off, no consent, nobody signed in with no queue).
	 *
	 * Surface: analytics — read on Dashboards → Game Metrics.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "StepName, ExtraProperties", AdvancedDisplay = "ExtraProperties",
		CPP_Default_Step = "-2147483648", DisplayName = "Flock Track Tutorial Step"))
	static bool TrackTutorialStep(const UObject* WorldContextObject, int32 Step, const FString& StepName,
		const FFlockCommandData& ExtraProperties);

	/**
	 * The player saves a setting, not every slider tick: sends settings_change (category ui) with setting and value.
	 * Extra Properties adds more properties; a pin that is set wins over the same key there. Returns false when the
	 * event was refused or dropped (analytics off, no consent, nobody signed in with no queue).
	 *
	 * Surface: analytics — read on Dashboards → Game Metrics.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Setting, Value, ExtraProperties", AdvancedDisplay = "ExtraProperties",
		DisplayName = "Flock Track Settings Change"))
	static bool TrackSettingsChange(const UObject* WorldContextObject, const FString& Setting, const FString& Value,
		const FFlockCommandData& ExtraProperties);

	/**
	 * A match goes live, when players can act: sends match_start (category gameplay) with mode, map and team_size. A
	 * number pin left at -2147483648 is not sent.
	 * Extra Properties adds more properties; a pin that is set wins over the same key there. Returns false when the
	 * event was refused or dropped (analytics off, no consent, nobody signed in with no queue).
	 *
	 * Surface: analytics — read on Dashboards → Game Metrics.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Mode, Map, ExtraProperties", AdvancedDisplay = "ExtraProperties",
		CPP_Default_TeamSize = "-2147483648", DisplayName = "Flock Track Match Start"))
	static bool TrackMatchStart(const UObject* WorldContextObject, const FString& Mode, const FString& Map, int32 TeamSize,
		const FFlockCommandData& ExtraProperties);

	/**
	 * A match ends with a final result, once per player: sends match_complete (category gameplay) with mode, result, score,
	 * duration_seconds and kills. Result is a Flock Match Result node (win, loss, draw) or the game's own word. A number
	 * pin left at -2147483648 is not sent.
	 * Extra Properties adds more properties; a pin that is set wins over the same key there. Returns false when the
	 * event was refused or dropped (analytics off, no consent, nobody signed in with no queue).
	 *
	 * Surface: analytics — read on Dashboards → Game Metrics.
	 */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Mode, Result, ExtraProperties", AdvancedDisplay = "ExtraProperties",
		CPP_Default_Score = "-2147483648", CPP_Default_DurationSeconds = "-2147483648", CPP_Default_Kills = "-2147483648",
		DisplayName = "Flock Track Match Complete"))
	static bool TrackMatchComplete(const UObject* WorldContextObject, const FString& Mode, const FString& Result, int32 Score,
		int32 DurationSeconds, int32 Kills, const FFlockCommandData& ExtraProperties);

	/** The tracking plan's word for a match won, for Flock Track Match Complete's Result: win. */
	UFUNCTION(BlueprintPure, Category = "Flock|Analytics", meta = (DisplayName = "Flock Match Result Win"))
	static FString MatchResultWin();

	/** The tracking plan's word for a match lost, for Flock Track Match Complete's Result: loss. */
	UFUNCTION(BlueprintPure, Category = "Flock|Analytics", meta = (DisplayName = "Flock Match Result Loss"))
	static FString MatchResultLoss();

	/** The tracking plan's word for a match drawn, for Flock Track Match Complete's Result: draw. */
	UFUNCTION(BlueprintPure, Category = "Flock|Analytics", meta = (DisplayName = "Flock Match Result Draw"))
	static FString MatchResultDraw();

	/** What automatic exception capture can see in this build (Shipping and Test lose error log lines and ensures). */
	UFUNCTION(BlueprintPure, Category = "Flock|Diagnostics", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Exception Capture Coverage"))
	static FFlockExceptionCaptureCoverage GetExceptionCaptureCoverage(const UObject* WorldContextObject);

	/** Grants or withdraws analytics consent, persisted across runs. */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Set Analytics Consent"))
	static void SetAnalyticsConsent(const UObject* WorldContextObject, bool bGranted);

	UFUNCTION(BlueprintPure, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Has Analytics Consent"))
	static bool HasAnalyticsConsent(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Has Active Analytics Session"))
	static bool HasActiveAnalyticsSession(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Analytics Session Id"))
	static FString GetAnalyticsSessionId(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Analytics Snapshot"))
	static FFlockSessionSnapshot GetAnalyticsSnapshot(const UObject* WorldContextObject);

	/** Drops the local spool, the consent decision, any crash tombstone, and what earlier launches left. */
	UFUNCTION(BlueprintCallable, Category = "Flock|Analytics", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Erase Local Analytics Data"))
	static void EraseLocalAnalyticsData(const UObject* WorldContextObject);

	// ── Auth state ──

	UFUNCTION(BlueprintPure, Category = "Flock|Auth", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Is Authenticated"))
	static bool IsAuthenticated(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Flock|Auth", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Player Id"))
	static FString GetPlayerId(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Flock|Auth", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Is Restoring Session"))
	static bool IsRestoringSession(const UObject* WorldContextObject);

	/**
	 * This install's device id, made once by the SDK and kept in its saved files, so the same player comes back on every launch.
	 * The device login, register and link nodes use it when their Device Id is left empty. Empty before initialization.
	 */
	UFUNCTION(BlueprintPure, Category = "Flock|Auth", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get This Device Id"))
	static FString GetThisDeviceId(const UObject* WorldContextObject);

	/** Logs the current player out locally; safe when signed out. */
	UFUNCTION(BlueprintCallable, Category = "Flock|Auth", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Logout"))
	static void Logout(const UObject* WorldContextObject);

	// ── Commands ──

	/**
	 * Offline commands waiting to be replayed for the signed-in player — for a "syncing…" indicator. Money
	 * commands are never queued, so this never counts one. Zero before initialization.
	 */
	UFUNCTION(BlueprintPure, Category = "Flock|Commands", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Pending Command Count"))
	static int32 GetPendingCommandCount(const UObject* WorldContextObject);

	// ── Lifecycle / info ──

	UFUNCTION(BlueprintPure, Category = "Flock", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Is Initialized"))
	static bool IsInitialized(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Flock", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Initialization Error"))
	static FString GetInitializationError(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Flock", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Game Id"))
	static FString GetGameId(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Flock", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Game Version Id"))
	static FString GetGameVersionId(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Flock", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Api Url"))
	static FString GetApiUrl(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Flock", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Versioned Api Url"))
	static FString GetVersionedApiUrl(const UObject* WorldContextObject);

	/** The SDK event hub (lifecycle/auth/session/consent); bind its events without grabbing the subsystem. */
	UFUNCTION(BlueprintPure, Category = "Flock", meta = (WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Events"))
	static UFlockEvents* GetEvents(const UObject* WorldContextObject);
};
