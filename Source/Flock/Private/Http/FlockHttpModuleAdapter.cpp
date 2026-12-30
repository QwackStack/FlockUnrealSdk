// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Http/FlockHttpModuleAdapter.h"
#include "HttpManager.h"
#include "HttpModule.h"
#include "Http/FlockAnswersForTheGame.h"
#include "Http/FlockHttpShutdown.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Misc/FlockEngineCompat.h"
#include <atomic>

// Declared in a public header so the playtest plugin can call it too, and defined here because this is the one file
// that already knows the engine's HTTP module -- the transport seam exists to keep that knowledge in one place.
void FlockFinishRequestsBeforeShutdown()
{
	// Not loaded means nothing was ever sent through it, and asking for the module would load it only to flush nothing.
	if (!FModuleManager::Get().IsModuleLoaded(TEXT("HTTP")))
	{
		return;
	}
	// Default, never Shutdown. Shutdown is reserved for the module's own Shutdown(), which unbinds every completion
	// first -- the very thing being avoided here -- and FHttpManager::Flush asserts on that reason while any request
	// still has a completion bound (HttpManager.cpp:334), which is exactly the case this exists for. Default waits a
	// bounded 2 s, cancels whatever is left, and gives up after 4 s, with completions live throughout.
	//
	// An answer heard on the engine's HTTP thread may come after the flush saw its request done (UE 5.6 and newer let a request go
	// before its completion runs), and handing it over may send the next request: both are waited for, for the same two seconds.
#if FLOCK_ENGINE_FORBIDS_WAITING_IN_AN_HTTP_COMPLETION
	// A game that shuts Flock down from an answer goes on running, and its requests are still sent; only what the SDK would have
	// noted from their answers is not. shortcut: such an end or start may be sent again by the next launch, fix if the engine allows waiting.
	if (FHttpModule::Get().GetHttpManager().IsCurrentThreadCompletingRequest())
	{
		return;
	}
#endif
	const TSharedRef<FFlockAnswersForTheGame> Answers = FlockAnswersForTheGame();
	const double StopAt = FPlatformTime::Seconds() + 2.0;
	while (true)
	{
		FHttpModule::Get().GetHttpManager().Flush(EHttpFlushReason::Default);
		// After an answer, once more: it may have sent a request of any kind, such as a new sign-in token's.
		const bool bHandedOver = Answers->HandOver();
		if ((!bHandedOver && !Answers->IsExpecting()) || FPlatformTime::Seconds() >= StopAt)
		{
			return;
		}
		FPlatformProcess::Sleep(0.01f);
	}
}

bool FlockShouldFinishRequestsBeforeShutdown(bool bGameEnding, bool bSessionEndSent)
{
	return bGameEnding || bSessionEndSent;
}

namespace
{
	/** What the engine ended a request with, in the SDK's own terms. Any thread. */
	FFlockHttpResponse ReadAnswer(const FHttpRequestPtr& HttpRequest, const FHttpResponsePtr& HttpResponse, bool bConnectedSuccessfully)
	{
		FFlockHttpResponse Out;
		if (bConnectedSuccessfully && HttpResponse.IsValid())
		{
			Out.Result = EFlockHttpResult::Success;
			Out.StatusCode = HttpResponse->GetResponseCode();
			Out.Body = HttpResponse->GetContentAsString();
			Out.RetryAfterHeader = HttpResponse->GetHeader(TEXT("Retry-After"));
			return Out;
		}

		// No HTTP response: classify the transport failure. GetFailureReason() is UE 5.4+.
		const EHttpFailureReason Reason = HttpRequest.IsValid() ? HttpRequest->GetFailureReason() : EHttpFailureReason::Other;
		switch (Reason)
		{
		case EHttpFailureReason::TimedOut:
			Out.Result = EFlockHttpResult::Timeout;
			break;
		case EHttpFailureReason::Cancelled:
			Out.Result = EFlockHttpResult::Cancelled;
			break;
		default:
			Out.Result = EFlockHttpResult::ConnectionError;
			// The engine keeps ConnectionError for a connection never made; anything else may have reached the server.
			Out.bConnectionDropped = Reason != EHttpFailureReason::ConnectionError;
			Out.Body = FString::Printf(TEXT("The engine's request ended with no answer (failure reason %d)"), static_cast<int32>(Reason));
			break;
		}
		return Out;
	}
}

FFlockHttpModuleAdapter::FFlockHttpModuleAdapter(float InDefaultTimeoutSeconds)
	: DefaultTimeoutSeconds(InDefaultTimeoutSeconds)
{
}

FFlockRequestHandle FFlockHttpModuleAdapter::SendAsync(const FFlockHttpRequest& Request, TFunction<void(FFlockHttpResponse)> OnComplete)
{
	const FHttpRequestRef HttpRequest = FHttpModule::Get().CreateRequest();
	HttpRequest->SetURL(Request.Url);
	HttpRequest->SetVerb(Request.Method);

	for (const TPair<FString, FString>& Header : Request.Headers)
	{
		if (!Header.Value.IsEmpty())
		{
			HttpRequest->SetHeader(Header.Key, Header.Value);
		}
	}

	if (Request.bHasBody)
	{
		HttpRequest->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
		HttpRequest->SetContentAsString(Request.JsonBody);
	}

	const float Timeout = Request.TimeoutSeconds > 0.f ? Request.TimeoutSeconds : DefaultTimeoutSeconds;
	if (Timeout > 0.f)
	{
		HttpRequest->SetTimeout(Timeout);
	}

	// The completion handler checks bCancelled to suppress a late callback after CancelRequest().
	const TSharedPtr<FFlockCancelToken> Token = MakeShared<FFlockCancelToken>();
	const TWeakPtr<IHttpRequest, ESPMode::ThreadSafe> WeakRequest = HttpRequest;
	Token->Canceller = [WeakRequest]()
	{
		if (const TSharedPtr<IHttpRequest, ESPMode::ThreadSafe> Pinned = WeakRequest.Pin())
		{
			Pinned->CancelRequest();
		}
	};

	const TFunction<void(FFlockHttpResponse)> Deliver = [OnComplete, Token](FFlockHttpResponse Out)
	{
		if (!OnComplete || !Token->TryClaimAnswer())
		{
			return;
		}
		if (Token->bCancelled)
		{
			Out = FFlockHttpResponse();
			Out.Result = EFlockHttpResult::Cancelled;
		}
		OnComplete(Out);
	};

	// Heard on the engine's own thread, which goes on while a phone game in the background runs no frame. Both functions are moved
	// out of here on the game thread, so what they hold is always let go there.
	struct FHeard
	{
		TFunction<void(FFlockHttpResponse)> Deliver;
		TFunction<void(const FFlockHttpResponse&)> WhenAnswered;
		/** The engine can end a request twice (one cancelled as it finishes): only the first counts. */
		std::atomic<bool> bHeard{ false };
	};
	TSharedPtr<FHeard> Heard;
	const TSharedRef<FFlockAnswersForTheGame> Answers = FlockAnswersForTheGame();
	if (Request.WhenAnswered)
	{
		Heard = MakeShared<FHeard>();
		Heard->Deliver = Deliver;
		Heard->WhenAnswered = Request.WhenAnswered;
		Answers->Expect();
		HttpRequest->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnHttpThread);
		HttpRequest->OnProcessRequestComplete().BindLambda(
			[Heard, Answers](FHttpRequestPtr HttpRequestPtr, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
			{
				if (Heard->bHeard.exchange(true))
				{
					return;
				}
				const FFlockHttpResponse Out = ReadAnswer(HttpRequestPtr, HttpResponse, bConnectedSuccessfully);
				Heard->WhenAnswered(Out);
				Answers->Add([Heard, Out]()
				{
					const TFunction<void(const FFlockHttpResponse&)> LetGoHere = MoveTemp(Heard->WhenAnswered);
					const TFunction<void(FFlockHttpResponse)> MyDeliver = MoveTemp(Heard->Deliver);
					MyDeliver(Out);
				});
			});
	}
	else
	{
		HttpRequest->OnProcessRequestComplete().BindLambda(
			[Deliver](FHttpRequestPtr HttpRequestPtr, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
			{
				Deliver(ReadAnswer(HttpRequestPtr, HttpResponse, bConnectedSuccessfully));
			});
	}

	const bool bStarted = HttpRequest->ProcessRequest();
	if (!bStarted && Heard.IsValid() && !Heard->bHeard.exchange(true))
	{
		Answers->StopExpecting();
		// The engine may let the request go on its own thread; what these hold is let go here.
		Heard->Deliver = nullptr;
		Heard->WhenAnswered = nullptr;
	}
	// A request the engine refuses to start may already have been answered through the completion above (UE 5.5 answers
	// it before ProcessRequest returns), so this answers only when that did not.
	if (!bStarted && Token->TryClaimAnswer())
	{
		FFlockHttpResponse Out;
		Out.Result = EFlockHttpResult::ConnectionError;
		Out.Body = TEXT("Failed to start HTTP request");
		OnComplete(Out);
	}

	return FFlockRequestHandle(Token);
}
