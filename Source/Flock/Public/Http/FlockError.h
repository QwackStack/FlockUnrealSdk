// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Http/FlockErrorCode.h"
#include "FlockError.generated.h"

/**
 * Failure classification for an SDK HTTP operation. A value type rather than a thrown exception, since
 * UE disables C++ exceptions. Timeout/Connection are split out of Network so consumers and the retry
 * handler can distinguish them.
 */
UENUM(BlueprintType)
enum class EFlockErrorType : uint8
{
	/** No error — the default on a value-initialized FFlockError inside a successful result. */
	None,
	/** Server returned a non-success status (or an unclassified transport issue). */
	Network,
	/** 401/403 — authentication/authorization failed. */
	Auth,
	/** 400/422 — request validation failed. */
	Validation,
	/** Response could not be turned into the expected type (empty/malformed body). Permanent. */
	Serialization,
	/** The request timed out before a response arrived. */
	Timeout,
	/** A transport-level failure (DNS, refused, offline) — no HTTP response. */
	Connection,
	/** The game cancelled the call, or the SDK stopped it (for example the sign-in ended or Flock shut down); Message says why. Never retried. */
	Cancelled,
	/** A store (Google Play, the App Store) did not take the payment; StoreFailureReason says why. Nothing was charged; a web checkout's page may still be paid (bOutcomeUnknown). */
	Store,
};

/**
 * A failed SDK HTTP operation, carried by TFlockResult<T> on failure. Carries the response body, HTTP
 * status, and the server's error code (raw and typed) as a BlueprintType struct so future Blueprint
 * async nodes can surface typed errors without reshaping this layer.
 */
USTRUCT(BlueprintType)
struct FLOCK_API FFlockError
{
	GENERATED_BODY()

	/** Failure classification. */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	EFlockErrorType Type = EFlockErrorType::None;

	/**
	 * What is wrong, in one sentence: the server's own reason when it sent one, otherwise the SDK's. Never the fix
	 * (Hint) and never the status (ToDisplayText tags it). ToDisplayText is the text to show or log.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	FString Message;

	/** HTTP status when the error came from a server response; 0 for client-side/transport failures. */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	int32 StatusCode = 0;

	/** Raw server response body, kept off Message so error trackers bucket by type not payload. */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	FString Body;

	/** Server's machine-readable error code from the coded-error body; empty when the body had none. */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	FString Code;

	/** Typed form of Code; Unknown when there was no code or this SDK version doesn't recognize it. */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	EFlockErrorCode ErrorCode = EFlockErrorCode::Unknown;

	/** Human-readable message from the server's coded-error body (`detail.message`); empty when the body had none. */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	FString ServerMessage;

	/**
	 * How to fix this failure, written by the SDK: its code's advice, or the advice for its kind of failure when the
	 * code has none (FFlockErrorHints::ForFailure). Never empty on an error built by Make or MakeWithFix.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	FString Hint;

	/** Short label of the SDK call that failed (e.g. "Device login"), stamped by the provider that issued it. */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	FString Operation;

	/** True when the server sent a Retry-After hint (429/503) parsed into RetryAfterSeconds. */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	bool bHasRetryAfter = false;

	/** Server Retry-After hint in seconds; honored by the retry handler when bHasRetryAfter. */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	float RetryAfterSeconds = 0.f;

	/**
	 * True when a call that moves money or items (a purchase, a store redemption, a consume, a fund grant) failed after an
	 * attempt that got no answer saying whether it was done: it may have been. Read the player's wallet and inventory before
	 * doing it again; Hint says what to read. Always false on a call that moves nothing. A money call cancelled with no attempt
	 * in doubt (the SDK shutting down, the player signing out) fails Cancelled instead: its request may have gone out, so its
	 * cached player data is dropped too.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	bool bOutcomeUnknown = false;

	/** C++ only, with Type Connection: the connection was made and then lost, so the server may have handled the request. */
	bool bConnectionDropped = false;

	/**
	 * On an error of type Store, why the store did not take the payment: one of FlockStoreFailureReasons (Cancelled when the
	 * player closed the store's dialog). Empty on every other error.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Flock")
	FString StoreFailureReason;

	/** Builds an error, parses ErrorCode from the coded string, and stamps the fix for it (FFlockErrorHints::ForFailure). */
	static FFlockError Make(EFlockErrorType InType, const FString& InMessage, int32 InStatusCode = 0,
		const FString& InBody = FString(), const FString& InCode = FString(),
		const FString& InServerMessage = FString());

	/**
	 * Builds a failure the SDK classifies itself: what is wrong, and how to fix it. InStatusCode is the status of an answer
	 * from something other than Flock's game API (asset storage), or 0 for a failure found before or without a request.
	 */
	static FFlockError MakeWithFix(EFlockErrorType InType, const FString& InMessage, const FString& InFix, int32 InStatusCode = 0);

	/** Standard text plus the server body, for a log that needs the raw answer as well. */
	FString ToString() const;

	/**
	 * The text to show a developer or log: "<Operation> failed: <Message> [<code>, HTTP <status>]", then a
	 * "Fix: <Hint>" line. A segment whose source is empty is left out. Body stays out: that is unbounded payload,
	 * and it is what ToString() is for.
	 */
	FString ToDisplayText() const;

	/** ToDisplayText without the operation, for a line that names the call itself: "<Message> [tag]", then the fix. */
	FString ReasonAndFix() const;

	/**
	 * True when a register/login route reports this identity (email/device/OAuth) already belongs to an
	 * account. Excludes a taken display name — that's a different fix.
	 */
	bool IsAlreadyRegistered() const;

	/**
	 * True for a 401 about the game's API key (a `game.` code). The server checks the key before it reads the player's token
	 * or the request, so it says nothing about either.
	 */
	bool IsAboutTheGamesApiKey() const;

	/**
	 * True for a refusal about the build's API key or Game Version (a `game.` or `game_version.` code, whatever the status). The
	 * server checks both before it reads the request, so it says nothing about what was sent.
	 */
	bool IsAboutTheGamesKeyOrVersion() const;

	/**
	 * True when no route answered: a 405, or a 404 that carries no code or the server's bare "Not Found". A wrong API URL, a proxy
	 * or a server without the route, so it says nothing about what was sent.
	 */
	bool IsAboutTheAddress() const;

	/** Permanent 4xx is an authoritative server answer; 408/429 are 4xx but transient by spec. */
	static bool IsPermanentStatus(int32 InStatusCode);

	/** 408/429 mean the server rejected the request before processing it (safe to retry non-idempotents). */
	static bool IsNotProcessed(int32 InStatusCode);

	/**
	 * True when this failure says nothing about whether the request was carried out: no answer (a timeout, no connection, no
	 * status), a server failure whose code has no fix of its own, or an answer that could not be read (a 2xx naming nothing
	 * included). A coded 5xx naming a setting to fix is certain: the server refused before doing anything.
	 */
	static bool LeavesTheOutcomeUnknown(const FFlockError& Error);

	/**
	 * True when a queued write should be dropped because the server refused it — sending it again would only be
	 * refused again. The one verdict every spool and queue in the SDK asks, so it has one owner:
	 *
	 *  - **Serialization is not permanent.** Its status is whatever the exchange carried: a captive portal
	 *    answering with an HTML 200 arrives as Serialization/200. It says nothing about whether the server
	 *    applied the write, so it stays queued and an attempt cap bounds the stall.
	 *  - **Only a backend-coded 403 is authoritative.** A 401 clears on the next sign-in; a bare 403 is a proxy
	 *    or WAF, not this backend refusing the write.
	 *  - **A refusal about the API key or the Game Version is not permanent** (IsAboutTheGamesKeyOrVersion). The server
	 *    refuses it before it reads the write, which goes through once the build has the right ones.
	 *  - **An answer no route gave is not permanent** (IsAboutTheAddress): a proxy, or a wrong API URL.
	 *  - **Everything else is decided by status**, where a permanent 4xx really is the server's answer.
	 */
	static bool IsPermanentFailure(const FFlockError& Error);
};

/** What a queue does with a queued write the server did not accept. */
enum class EFlockFailedSendAction : uint8
{
	/** The server refused it, so sending it again would be refused again: it goes. */
	Discard,
	/** The server answered without accepting or refusing it: it stays, and spends one attempt of its budget. */
	RetryCountingAttempt,
	/** Nothing answered (offline, a timeout, a cancellation), no route did, or the API key or game version was refused: it stays, and nothing about the write was learned. */
	RetryWithoutCountingAttempt,
};

/**
 * The verdict every SDK queue acts on after a failed send, so no queue restates it. Only an answered failure is
 * counted: counting unanswered ones would discard a player's writes for having been offline, which is exactly
 * what the queues exist to survive.
 */
inline EFlockFailedSendAction DecideFailedSendAction(const FFlockError& Error)
{
	if (FFlockError::IsPermanentFailure(Error))
	{
		return EFlockFailedSendAction::Discard;
	}
	return Error.StatusCode != 0 && !Error.IsAboutTheGamesKeyOrVersion() && !Error.IsAboutTheAddress() ? EFlockFailedSendAction::RetryCountingAttempt : EFlockFailedSendAction::RetryWithoutCountingAttempt;
}
