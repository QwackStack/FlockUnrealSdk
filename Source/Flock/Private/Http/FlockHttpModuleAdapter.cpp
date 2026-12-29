// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Http/FlockHttpModuleAdapter.h"
#include "HttpManager.h"
#include "HttpModule.h"
#include "Http/FlockHttpShutdown.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"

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
	FHttpModule::Get().GetHttpManager().Flush(EHttpFlushReason::Default);
}

bool FlockShouldFinishRequestsBeforeShutdown(bool bGameEnding, bool bSessionEndSent)
{
	return bGameEnding || bSessionEndSent;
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

	HttpRequest->OnProcessRequestComplete().BindLambda(
		[OnComplete, Token](FHttpRequestPtr HttpRequestPtr, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
		{
			if (!OnComplete || !Token->TryClaimAnswer())
			{
				return;
			}

			FFlockHttpResponse Out;

			if (Token->bCancelled)
			{
				Out.Result = EFlockHttpResult::Cancelled;
				OnComplete(Out);
				return;
			}

			if (bConnectedSuccessfully && HttpResponse.IsValid())
			{
				Out.Result = EFlockHttpResult::Success;
				Out.StatusCode = HttpResponse->GetResponseCode();
				Out.Body = HttpResponse->GetContentAsString();
				Out.RetryAfterHeader = HttpResponse->GetHeader(TEXT("Retry-After"));
				OnComplete(Out);
				return;
			}

			// No HTTP response — classify the transport failure. GetFailureReason() is UE 5.4+.
			const EHttpFailureReason Reason = HttpRequestPtr.IsValid()
				? HttpRequestPtr->GetFailureReason()
				: EHttpFailureReason::Other;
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
			OnComplete(Out);
		});

	// A request the engine refuses to start may already have been answered through the completion above (UE 5.5 answers
	// it before ProcessRequest returns), so this answers only when that did not.
	if (!HttpRequest->ProcessRequest() && Token->TryClaimAnswer())
	{
		FFlockHttpResponse Out;
		Out.Result = EFlockHttpResult::ConnectionError;
		Out.Body = TEXT("Failed to start HTTP request");
		OnComplete(Out);
	}

	return FFlockRequestHandle(Token);
}
