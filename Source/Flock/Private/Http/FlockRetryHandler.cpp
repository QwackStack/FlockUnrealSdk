// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Http/FlockRetryHandler.h"
#include "Containers/Ticker.h"
#include "Http/FlockJsonUtils.h"

namespace
{
	/** Applies ±25% jitter to a backoff delay (no-op when jitter is disabled), never past MaxDelay. */
	float CalculateDelay(float BaseDelaySeconds, const FFlockRetryPolicy& Policy)
	{
		if (!Policy.bUseJitter)
		{
			return FMath::Min(BaseDelaySeconds, Policy.MaxDelaySeconds);
		}
		const float JitterFactor = 0.75f + FMath::FRand() * 0.5f;
		return FMath::Min(BaseDelaySeconds * JitterFactor, Policy.MaxDelaySeconds);
	}

	/** A 2xx with nothing in it, as a proxy or a network's sign-in page may send: no answer, rather than one that cannot be read. */
	bool IsEmptyAnswer(const FFlockError& Error)
	{
		if (Error.StatusCode < 200 || Error.StatusCode > 299)
		{
			return false;
		}
		if (Error.Body.TrimStartAndEnd().IsEmpty())
		{
			return true;
		}
		TSharedPtr<FJsonObject> Root;
		if (!FFlockJsonUtils::TryParseObject(Error.Body, Root) || !Root.IsValid())
		{
			return false;
		}
		const auto IsNothing = [](const TSharedPtr<FJsonValue>& Value) { return !Value.IsValid() || Value->IsNull(); };
		if (Root->HasField(TEXT("result")) || Root->HasField(TEXT("error")) || Root->HasField(TEXT("response")))
		{
			return IsNothing(Root->TryGetField(TEXT("result")));
		}
		for (const auto& Field : Root->Values)
		{
			if (!IsNothing(Field.Value))
			{
				return false;
			}
		}
		return true;
	}
}

FFlockRetryHandler::FFlockRetryHandler(const FFlockRetryPolicy& InPolicy, const TSharedRef<IFlockLogger>& InLogger)
	: Policy(InPolicy)
	, Logger(InLogger)
{
	// Default scheduler: fire once after DelaySeconds on the core ticker (game thread, editor-safe).
	Scheduler = [](float DelaySeconds, TFunction<void()> Work)
	{
		FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateLambda([WorkCopy = MoveTemp(Work)](float) { WorkCopy(); return false; }),
			DelaySeconds);
	};
}

bool FFlockRetryHandler::ShouldRetry(const FFlockError& Error, bool bIdempotent)
{
	switch (Error.Type)
	{
	case EFlockErrorType::None:
	case EFlockErrorType::Cancelled:
	case EFlockErrorType::Auth:
	case EFlockErrorType::Validation:
	case EFlockErrorType::Store:
		return false;
	case EFlockErrorType::Serialization:
		return bIdempotent && IsEmptyAnswer(Error);
	default:
		break; // Network / Timeout / Connection — potentially retryable
	}

	// Permanent 4xx is an authoritative answer; the server won't change its mind.
	if (FFlockError::IsPermanentStatus(Error.StatusCode))
	{
		return false;
	}

	// A 5xx that names a setting stays the same until someone fixes it: the game's payment keys the server cannot read
	// (503, fixed by the studio), and no address for a payment provider to confirm a payment (503) or no key to sign the
	// player's token with (500), both fixed by whoever runs the Flock server.
	if (Error.ErrorCode == EFlockErrorCode::PaymentProviderCredentialsUnreadable
		|| Error.ErrorCode == EFlockErrorCode::ShopRealCurrencySettlementUnavailable
		|| Error.ErrorCode == EFlockErrorCode::PlayerGameJwkNotConfigured)
	{
		return false;
	}

	// Non-idempotent callers only retry failures the server provably didn't process (408/429);
	// ambiguous ones (client timeout, dropped connection, 5xx) might have committed, so surface them.
	if (!bIdempotent && !FFlockError::IsNotProcessed(Error.StatusCode))
	{
		return false;
	}

	return true;
}

float FFlockRetryHandler::ResolveDelaySeconds(const FFlockError& Error, float BaseDelaySeconds, const FFlockRetryPolicy& Policy)
{
	// Honor a server Retry-After hint when present (bounded by MaxDelay), else jittered backoff.
	if (Error.bHasRetryAfter)
	{
		return FMath::Min(Error.RetryAfterSeconds, Policy.MaxDelaySeconds);
	}
	return CalculateDelay(BaseDelaySeconds, Policy);
}

float FFlockRetryHandler::GrowDelay(float CurrentDelaySeconds, const FFlockRetryPolicy& Policy)
{
	const float Grown = CurrentDelaySeconds * static_cast<float>(Policy.BackoffMultiplier);
	return FMath::Min(Grown, Policy.MaxDelaySeconds);
}
