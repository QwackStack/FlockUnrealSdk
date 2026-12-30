// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Http/FlockHttpAdapter.h"
#include "Http/FlockProviderBase.h"
#include "Http/FlockResult.h"

/**
 * Makes calls one after another, each once the one before it is answered. Two requests on their way at once reach the server in
 * either order, so of two changes to the same thing it could keep the older. Game-thread only.
 */
class FFlockCallsInOrder : public TSharedFromThis<FFlockCallsInOrder>
{
public:
	/** Start makes the call and answers it once. Cancelling one still waiting its turn answers it at once, and Start never runs. */
	template <typename T>
	FFlockRequestHandle Add(TFunction<FFlockRequestHandle(TFunction<void(TFlockResult<T>)>)> Start, TFunction<void(TFlockResult<T>)> OnComplete)
	{
		struct FCall
		{
			bool bStarted = false;
			bool bGivenUp = false;
			FFlockRequestHandle Sent;
			TFunction<void(TFlockResult<T>)> OnComplete;

			/** Let go of as it runs: the handle keeps this call, and what the completion holds may hold the handle. */
			void Answer(const TFlockResult<T>& Result)
			{
				const TFunction<void(TFlockResult<T>)> Completing = MoveTemp(OnComplete);
				OnComplete = nullptr;
				if (Completing)
				{
					Completing(Result);
				}
			}
		};
		const TSharedRef<FCall> Call = MakeShared<FCall>();
		Call->OnComplete = MoveTemp(OnComplete);
		const TSharedRef<FFlockCallsInOrder> Self = AsShared();
		const TSharedRef<FFlockCancelToken> Token = MakeShared<FFlockCancelToken>();
		Token->Canceller = [Call]()
		{
			if (Call->bStarted)
			{
				Call->Sent.Cancel();
				return;
			}
			Call->bGivenUp = true;
			Call->Answer(TFlockResult<T>::Fail(FFlockError::Make(EFlockErrorType::Cancelled, TEXT("Request cancelled"))));
		};
		Waiting.Add([Self, Call, Start, Origin = FFlockCallOrigin::Get()]()
		{
			if (Call->bGivenUp)
			{
				Self->Finished();
				return;
			}
			Call->bStarted = true;
			// Logged as the caller that made it, not as whatever answered the call before it.
			const FFlockCallOriginScope Scope(Origin);
			Call->Sent = Start([Self, Call](TFlockResult<T> Result)
			{
				Call->Answer(Result);
				Self->Finished();
			});
		});
		StartNext();
		return FFlockRequestHandle(Token);
	}

private:
	void Finished()
	{
		bUnderWay = false;
		StartNext();
	}

	/** A loop, as calls answered at once would otherwise nest one inside another. */
	void StartNext()
	{
		if (bStarting)
		{
			return;
		}
		// The call it starts may let go of everything else that holds this.
		const TSharedRef<FFlockCallsInOrder> KeepWhileStarting = AsShared();
		TGuardValue<bool> Starting(bStarting, true);
		while (!bUnderWay && Waiting.Num() > 0)
		{
			bUnderWay = true;
			const TFunction<void()> Next = MoveTemp(Waiting[0]);
			Waiting.RemoveAt(0);
			Next();
		}
	}

	TArray<TFunction<void()>> Waiting;
	bool bUnderWay = false;
	bool bStarting = false;
};
