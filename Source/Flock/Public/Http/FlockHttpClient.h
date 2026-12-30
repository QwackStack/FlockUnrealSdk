// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Http/FlockHttpAdapter.h"
#include "Http/FlockResult.h"
#include "Http/FlockError.h"
#include "Http/FlockJsonUtils.h"
#include "FlockLogger.h"

/**
 * Instance HTTP client: verbs + JSON (de)serialization + envelope unwrap + status→error mapping. One
 * attempt per call — retry is a separate concern (FFlockRetryHandler / FFlockProviderBase).
 *
 * This is an instance owned by whoever needs it, rather than a mutable process-global that would go
 * stale across PIE sessions: the subsystem owns one for runtime; the editor
 * version lookup builds a throwaway one. Must be heap-held via a shared pointer (Get<T> keeps the client
 * alive for the duration of the in-flight request via AsShared()).
 *
 * Enveloped verbs (Get/Post/...) unwrap {error, response, result} and return the bare model; *Raw verbs
 * deserialize the whole body for the endpoints that aren't enveloped.
 *
 * Its request templates read JSON in the caller's module: a module outside Flock that calls them adds "Json" and
 * "JsonUtilities" to its own dependencies, or its editor build fails to link.
 */
class FLOCK_API FFlockHttpClient : public TSharedFromThis<FFlockHttpClient>
{
public:
	FFlockHttpClient(const TSharedRef<IFlockHttpAdapter>& InAdapter, const TSharedRef<IFlockLogger>& InLogger,
		float InTimeoutSeconds = 30.f)
		: Adapter(InAdapter)
		, Logger(InLogger)
		, TimeoutSeconds(InTimeoutSeconds)
	{
	}

	/** Builds a client over the default engine-HTTP adapter, hiding the HTTP module from callers. */
	static TSharedRef<FFlockHttpClient> CreateDefault(float TimeoutSeconds, const TSharedRef<IFlockLogger>& Logger);

	/** How long a request may go unanswered. */
	float GetTimeoutSeconds() const { return TimeoutSeconds; }

	// ── Reachability latch ──
	//
	// The offline signal the snapshot layer runs on. It lives here because this is the one object every
	// provider shares and the only one that sees a transport failure at all: below it the adapter has no
	// notion of the SDK, above it a provider only ever receives an already-classified FFlockError.
	//
	// Deliberately not a platform query. FPlatformMisc's network APIs answer Unknown on too many targets
	// to build a policy on, so the SDK stops asking the platform and reads the signal it already produces.

	/**
	 * True when the last completed request could not reach the server *at all* and the latch has not yet
	 * lapsed. Wired into FFlockProviderBase::SetReachabilityProbe by the subsystem; a client nobody has
	 * sent a request through reads as online.
	 *
	 * "Likely" is honest: this is a latch over the last observed outcome, not a live probe. It is used to
	 * skip a call that cannot succeed, never to fail one — so a stale true costs a cache hit that was
	 * already the fallback, and a stale false costs one attempt.
	 */
	bool IsLikelyOffline() const;

	/** True from a request that could not reach the server until one is answered: also after IsLikelyOffline has run out. */
	bool IsWaitingToReachServer() const { return OfflineSinceSeconds >= 0.0; }

	/** Shortens the re-probe window so a test needn't wait it out. */
	void SetOfflineLatchSecondsForTesting(float InSeconds) { OfflineLatchSeconds = InSeconds; }

	// ── Closing ──

	/**
	 * Ends this client for good, for an owner that has ended (a removed local player): every later request, a retry
	 * included, fails at once with Reason and Fix and is not sent. Requests already sent finish normally.
	 */
	void Close(const FString& Reason, const FString& Fix)
	{
		ClosedReason = Reason;
		ClosedFix = Fix;
	}

	bool IsClosed() const { return !ClosedReason.IsEmpty(); }

	/** The failure every request gets once closed: Auth, as for a call made with nobody signed in, which is never retried. */
	FFlockError ClosedFailure() const { return FFlockError::MakeWithFix(EFlockErrorType::Auth, ClosedReason, ClosedFix); }

	// ── Enveloped verbs (unwrap `result` into T) ──

	template <typename T>
	FFlockRequestHandle Get(const FString& Url, const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<T>)> OnComplete)
	{
		return Send<T>(TEXT("GET"), Url, Headers, FString(), /*bHasBody*/ false, EBodyReading::Envelope, MoveTemp(OnComplete));
	}

	template <typename TResp, typename TBody>
	FFlockRequestHandle Post(const FString& Url, const TMap<FString, FString>& Headers, const TBody& Body, TFunction<void(TFlockResult<TResp>)> OnComplete)
	{
		return SendWithBody<TResp, TBody>(TEXT("POST"), Url, Headers, Body, EBodyReading::Envelope, MoveTemp(OnComplete));
	}

	/**
	 * Enveloped POST with a caller-serialized JSON body — for providers that shape the body beyond a
	 * direct struct export (e.g. omitting optional fields entirely).
	 */
	template <typename T>
	FFlockRequestHandle PostJson(const FString& Url, const TMap<FString, FString>& Headers, const FString& JsonBody,
		TFunction<void(TFlockResult<T>)> OnComplete)
	{
		return Send<T>(TEXT("POST"), Url, Headers, JsonBody, /*bHasBody*/ true, EBodyReading::Envelope, MoveTemp(OnComplete));
	}

	template <typename TResp, typename TBody>
	FFlockRequestHandle Put(const FString& Url, const TMap<FString, FString>& Headers, const TBody& Body, TFunction<void(TFlockResult<TResp>)> OnComplete)
	{
		return SendWithBody<TResp, TBody>(TEXT("PUT"), Url, Headers, Body, EBodyReading::Envelope, MoveTemp(OnComplete));
	}

	/** Enveloped PUT with a caller-serialized JSON body, as PostJson. */
	template <typename T>
	FFlockRequestHandle PutJson(const FString& Url, const TMap<FString, FString>& Headers, const FString& JsonBody,
		TFunction<void(TFlockResult<T>)> OnComplete)
	{
		return Send<T>(TEXT("PUT"), Url, Headers, JsonBody, /*bHasBody*/ true, EBodyReading::Envelope, MoveTemp(OnComplete));
	}

	template <typename TResp, typename TBody>
	FFlockRequestHandle Patch(const FString& Url, const TMap<FString, FString>& Headers, const TBody& Body, TFunction<void(TFlockResult<TResp>)> OnComplete)
	{
		return SendWithBody<TResp, TBody>(TEXT("PATCH"), Url, Headers, Body, EBodyReading::Envelope, MoveTemp(OnComplete));
	}

	/** Enveloped PATCH with a caller-serialized JSON body, as PostJson: for a body holding the game's own data, kept as sent. */
	template <typename T>
	FFlockRequestHandle PatchJson(const FString& Url, const TMap<FString, FString>& Headers, const FString& JsonBody,
		TFunction<void(TFlockResult<T>)> OnComplete)
	{
		return Send<T>(TEXT("PATCH"), Url, Headers, JsonBody, /*bHasBody*/ true, EBodyReading::Envelope, MoveTemp(OnComplete));
	}

	template <typename T>
	FFlockRequestHandle Delete(const FString& Url, const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<T>)> OnComplete)
	{
		return Send<T>(TEXT("DELETE"), Url, Headers, FString(), /*bHasBody*/ false, EBodyReading::Envelope, MoveTemp(OnComplete));
	}

	/**
	 * Enveloped GET whose `result` is a JSON array, returning TArray<T>. For the config/patch list routes,
	 * whose result is a bare array — not the {items,total,page,limit} paginated shape (see GetPaged).
	 */
	template <typename T>
	FFlockRequestHandle GetList(const FString& Url, const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<TArray<T>>)> OnComplete)
	{
		if (RefuseWhenClosed(OnComplete))
		{
			return FFlockRequestHandle();
		}
		FFlockHttpRequest Request = MakeRequest(TEXT("GET"), Url, Headers, FString(), /*bHasBody*/ false);
		const FString Origin = LogRequest(TEXT("GET"), Url);
		const FString ExpectedCode = FFlockExpectedAnswer::Get();

		const TSharedRef<FFlockHttpClient> Self = AsShared();
		const double StartedAt = FPlatformTime::Seconds();
		return Adapter->SendAsync(Request, [Self, OnComplete, Url, StartedAt, Origin, ExpectedCode](FFlockHttpResponse Response)
		{
			Self->NoteReachability(Response, Url);
			Self->LogResponse(TEXT("GET"), Url, Response, StartedAt, Origin, ExpectedCode);
			if (!OnComplete)
			{
				return;
			}
			FFlockError Error;
			FString SuccessBody;
			if (!Self->ClassifyResponse(Response, Error, SuccessBody))
			{
				OnComplete(TFlockResult<TArray<T>>::Fail(Error));
				return;
			}
			TArray<T> Items;
			FString ParseError;
			if (!FFlockJsonUtils::UnwrapResultToArray(SuccessBody, Items, ParseError))
			{
				OnComplete(TFlockResult<TArray<T>>::Fail(FFlockError::Make(EFlockErrorType::Serialization, ParseError, Response.StatusCode, SuccessBody)));
				return;
			}
			OnComplete(TFlockResult<TArray<T>>::Ok(Items));
		});
	}

	// ── Bare verbs (deserialize the whole body, for non-enveloped endpoints) ──

	template <typename T>
	FFlockRequestHandle GetRaw(const FString& Url, const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<T>)> OnComplete)
	{
		return Send<T>(TEXT("GET"), Url, Headers, FString(), /*bHasBody*/ false, EBodyReading::Whole, MoveTemp(OnComplete));
	}

	/**
	 * Bare POST with a caller-serialized JSON body — the non-enveloped counterpart of PostJson, for
	 * endpoints that return the model at the root (the player auth routes) rather than under `result`.
	 */
	template <typename T>
	FFlockRequestHandle PostJsonRaw(const FString& Url, const TMap<FString, FString>& Headers, const FString& JsonBody,
		TFunction<void(TFlockResult<T>)> OnComplete)
	{
		return Send<T>(TEXT("POST"), Url, Headers, JsonBody, /*bHasBody*/ true, EBodyReading::Whole, MoveTemp(OnComplete));
	}

	/** Bare PATCH with a caller-serialized JSON body. */
	template <typename T>
	FFlockRequestHandle PatchJsonRaw(const FString& Url, const TMap<FString, FString>& Headers, const FString& JsonBody,
		TFunction<void(TFlockResult<T>)> OnComplete)
	{
		return Send<T>(TEXT("PATCH"), Url, Headers, JsonBody, /*bHasBody*/ true, EBodyReading::Whole, MoveTemp(OnComplete));
	}

	// ── Verbs for routes with nothing to read ──
	//
	// For routes whose answer carries nothing the caller uses: a 2xx with no body (a 204) or with any JSON body
	// is a success, and the caller receives a default T. A body that is not JSON still fails, since a captive
	// portal's 200 page is not the server's answer. Every refusal is mapped as above.

	/** WhenTaken runs as a success arrives, before OnComplete, on whichever thread hears it: a game in the background runs no frame. */
	template <typename T>
	FFlockRequestHandle PostJsonAcceptingNoContent(const FString& Url, const TMap<FString, FString>& Headers, const FString& JsonBody,
		TFunction<void(TFlockResult<T>)> OnComplete, TFunction<void()> WhenTaken = nullptr)
	{
		return Send<T>(TEXT("POST"), Url, Headers, JsonBody, /*bHasBody*/ true, EBodyReading::OnlyCheckIsJson, MoveTemp(OnComplete), MoveTemp(WhenTaken));
	}

	template <typename T>
	FFlockRequestHandle PatchJsonAcceptingNoContent(const FString& Url, const TMap<FString, FString>& Headers, const FString& JsonBody,
		TFunction<void(TFlockResult<T>)> OnComplete)
	{
		return Send<T>(TEXT("PATCH"), Url, Headers, JsonBody, /*bHasBody*/ true, EBodyReading::OnlyCheckIsJson, MoveTemp(OnComplete));
	}

	// ── Paginated GET ({items, total, page, limit}) ──

	template <typename T>
	FFlockRequestHandle GetPaged(const FString& Url, const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<TFlockPage<T>>)> OnComplete)
	{
		if (RefuseWhenClosed(OnComplete))
		{
			return FFlockRequestHandle();
		}
		FFlockHttpRequest Request = MakeRequest(TEXT("GET"), Url, Headers, FString(), /*bHasBody*/ false);
		const FString Origin = LogRequest(TEXT("GET"), Url);
		const FString ExpectedCode = FFlockExpectedAnswer::Get();

		const TSharedRef<FFlockHttpClient> Self = AsShared();
		const double StartedAt = FPlatformTime::Seconds();
		return Adapter->SendAsync(Request, [Self, OnComplete, Url, StartedAt, Origin, ExpectedCode](FFlockHttpResponse Response)
		{
			Self->NoteReachability(Response, Url);
			Self->LogResponse(TEXT("GET"), Url, Response, StartedAt, Origin, ExpectedCode);
			if (!OnComplete)
			{
				return;
			}
			FFlockError Error;
			FString SuccessBody;
			if (!Self->ClassifyResponse(Response, Error, SuccessBody))
			{
				OnComplete(TFlockResult<TFlockPage<T>>::Fail(Error));
				return;
			}
			TFlockPage<T> Page;
			FString ParseError;
			if (!FFlockJsonUtils::UnwrapPaginated(SuccessBody, Page, ParseError))
			{
				OnComplete(TFlockResult<TFlockPage<T>>::Fail(FFlockError::Make(EFlockErrorType::Serialization, ParseError, Response.StatusCode, SuccessBody)));
				return;
			}
			OnComplete(TFlockResult<TFlockPage<T>>::Ok(Page));
		});
	}

private:
	/** Once closed, hands OnComplete the closed failure and returns true: the request is not sent. */
	template <typename TValue>
	bool RefuseWhenClosed(const TFunction<void(TFlockResult<TValue>)>& OnComplete) const
	{
		if (!IsClosed())
		{
			return false;
		}
		if (OnComplete)
		{
			OnComplete(TFlockResult<TValue>::Fail(ClosedFailure()));
		}
		return true;
	}

	FFlockHttpRequest MakeRequest(const FString& Method, const FString& Url, const TMap<FString, FString>& Headers,
		const FString& Body, bool bHasBody) const
	{
		FFlockHttpRequest Request;
		Request.Method = Method;
		Request.Url = Url;
		Request.Headers = Headers;
		Request.JsonBody = Body;
		Request.bHasBody = bHasBody;
		Request.TimeoutSeconds = TimeoutSeconds;
		return Request;
	}

	/** How a 2xx body is read: the `result` of an envelope, the whole body, or not at all beyond checking it is JSON. */
	enum class EBodyReading : uint8
	{
		Envelope,
		Whole,
		OnlyCheckIsJson,
	};

	/**
	 * Transport + status mapping + coded-error/Retry-After parse. Returns true on 2xx (OutSuccessBody set).
	 * With bBodyRequired, a 2xx with an empty body fails as a serialization error.
	 */
	static bool ClassifyResponse(const FFlockHttpResponse& Response, FFlockError& OutError, FString& OutSuccessBody,
		bool bBodyRequired = true);

	/**
	 * Folds one completion into the offline latch. Called from each of the three send sites, alongside the
	 * response trace, so it sees every call the SDK makes.
	 *
	 * Only EFlockHttpResult::Success and ConnectionError move it, and Success means *the exchange
	 * completed* — a 500 or a 401 clears the latch exactly as firmly as a 200, because either one took a
	 * round trip and so proves the network works.
	 *
	 * Timeout deliberately does nothing: a slow server is not a dead network, and the two mistakes are not
	 * symmetric. A false offline serves stale cache without ever attempting the network; a false online
	 * costs one attempt and then falls back correctly. So the latch under-reports offline on purpose.
	 * Cancelled says nothing about the network either — the caller stopped it. Nor does a live updates request that lost its
	 * connection: it is held open for long, and networks that work drop such a one.
	 */
	void NoteReachability(const FFlockHttpResponse& Response, const FString& Url);

	/** The request the server holds until something changes. No failure of it is one a game should hear of or act on. */
	static bool IsForLiveUpdates(const FString& Url);

	template <typename T>
	static TFlockResult<T> ParseInto(const FFlockHttpResponse& Response, EBodyReading Reading)
	{
		FFlockError Error;
		FString SuccessBody;
		if (!ClassifyResponse(Response, Error, SuccessBody, /*bBodyRequired*/ Reading != EBodyReading::OnlyCheckIsJson))
		{
			return TFlockResult<T>::Fail(Error);
		}
		if (Reading == EBodyReading::OnlyCheckIsJson)
		{
			if (SuccessBody.TrimStartAndEnd().IsEmpty() || FFlockJsonUtils::IsJson(SuccessBody))
			{
				return TFlockResult<T>::Ok(T());
			}
			return TFlockResult<T>::Fail(FFlockError::Make(EFlockErrorType::Serialization, TEXT("The server's answer could not be read as JSON"),
				Response.StatusCode, SuccessBody));
		}

		T Out;
		FString ParseError;
		const bool bOk = Reading == EBodyReading::Envelope
			? FFlockJsonUtils::UnwrapResultToStruct(SuccessBody, Out, ParseError)
			: FFlockJsonUtils::WireJsonToStruct(SuccessBody, Out, ParseError);
		if (!bOk)
		{
			return TFlockResult<T>::Fail(FFlockError::Make(EFlockErrorType::Serialization, ParseError, Response.StatusCode, SuccessBody));
		}
		return TFlockResult<T>::Ok(Out);
	}

	template <typename T>
	FFlockRequestHandle Send(const FString& Method, const FString& Url, const TMap<FString, FString>& Headers,
		const FString& Body, bool bHasBody, EBodyReading Reading, TFunction<void(TFlockResult<T>)> OnComplete, TFunction<void()> WhenTaken = nullptr)
	{
		if (RefuseWhenClosed(OnComplete))
		{
			return FFlockRequestHandle();
		}
		FFlockHttpRequest Request = MakeRequest(Method, Url, Headers, Body, bHasBody);
		if (WhenTaken)
		{
			Request.WhenAnswered = [Reading, WhenTaken](const FFlockHttpResponse& Response)
			{
				if (ParseInto<T>(Response, Reading).bSuccess)
				{
					WhenTaken();
				}
			};
		}
		const FString Origin = LogRequest(Method, Url);
		const FString ExpectedCode = FFlockExpectedAnswer::Get();

		const TSharedRef<FFlockHttpClient> Self = AsShared();
		const double StartedAt = FPlatformTime::Seconds();
		// Method, Url and Origin are captured by value: they are references into the caller's frame (and,
		// for the origin, ambient state that moves on), while this completion runs long after both.
		return Adapter->SendAsync(Request, [Self, Reading, OnComplete, Method, Url, StartedAt, Origin, ExpectedCode](FFlockHttpResponse Response)
		{
			Self->NoteReachability(Response, Url);
			Self->LogResponse(Method, Url, Response, StartedAt, Origin, ExpectedCode);
			if (!OnComplete)
			{
				return;
			}
			OnComplete(Self->ParseInto<T>(Response, Reading));
		});
	}

	template <typename TResp, typename TBody>
	FFlockRequestHandle SendWithBody(const FString& Method, const FString& Url, const TMap<FString, FString>& Headers,
		const TBody& Body, EBodyReading Reading, TFunction<void(TFlockResult<TResp>)> OnComplete)
	{
		FString Json;
		if (!FFlockJsonUtils::StructToWireJson(Body, Json))
		{
			if (OnComplete)
			{
				OnComplete(TFlockResult<TResp>::Fail(FFlockError::Make(EFlockErrorType::Serialization, TEXT("The SDK could not write this request's body"))));
			}
			return FFlockRequestHandle();
		}
		return Send<TResp>(Method, Url, Headers, Json, /*bHasBody*/ true, Reading, MoveTemp(OnComplete));
	}

	// ── Call tracing ──
	//
	// Every SDK network call funnels through the three send sites above, so logging here covers the whole
	// surface — no provider has to remember to. Method and URL only: a request body would put the
	// password from `player/login` and the bearer from every other route into a log file someone will
	// paste into a bug report.

	/**
	 * "-> GET /v1/game_config/... [Blueprint 'bpTest']" before the request goes out.
	 *
	 * **Returns the origin it stamped**, which the caller carries into the completion. Re-reading the
	 * ambient origin when the response lands would attribute it to whatever call started in the meantime;
	 * taking a copy here means the two halves of a trace always name the same caller.
	 */
	FString LogRequest(const FString& Method, const FString& Url) const;

	/**
	 * "<- 200 GET /v1/... (34 ms, 12 bytes) [Blueprint 'bpTest']" on the way back.
	 *
	 * Debug on success, **warning on failure** — a call that failed is worth seeing without having turned
	 * debug logs on first, which is the situation someone is in precisely when they need it. A refusal carrying ExpectedCode
	 * (FFlockExpectedAnswer, read at dispatch) is the answer the caller asked for, so it stays at debug.
	 */
	void LogResponse(const FString& Method, const FString& Url, const FFlockHttpResponse& Response,
		double StartedAtSeconds, const FString& Origin, const FString& ExpectedCode) const;

	TSharedRef<IFlockHttpAdapter> Adapter;
	TSharedRef<IFlockLogger> Logger;
	float TimeoutSeconds;

	/**
	 * FPlatformTime::Seconds() at which the latch was set; negative means "not latched". Monotonic rather
	 * than wall-clock, so a device clock jump can't strand the latch — the same reason session duration is
	 * accumulated from tick deltas.
	 */
	double OfflineSinceSeconds = -1.0;

	/**
	 * How long the latch holds before a read is allowed through to re-test the network for real. A constant
	 * with a test setter rather than a project setting, on the same reasoning as MaxCachedSessionEnds: a
	 * safety behaviour, not something a game tunes. Expiry is also what makes the latch self-healing — it
	 * lapses on its own, so it can never stick permanently even if nothing ever succeeds again.
	 */
	float OfflineLatchSeconds = 30.f;

	/** Set by Close: why this client ended and what to do instead. Empty while open. */
	FString ClosedReason;
	FString ClosedFix;
};
