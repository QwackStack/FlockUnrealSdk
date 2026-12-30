// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Http/FlockError.h"
#include "Http/FlockHttpAdapter.h"
#include "Http/FlockResult.h"

/**
 * Sends the calls that seat the player somewhere (making or joining a party, hosting or joining a session), so that one the game
 * gives up on its way leaves the player nowhere: a cancel answers at once, the request goes on, and once its answer says what it
 * brought, that is undone. Calls asked meanwhile are sent after that, since the server would answer them about the one given up.
 * Game-thread only.
 */
template <typename TReading>
class TFlockGivenUpCalls : public TSharedFromThis<TFlockGivenUpCalls<TReading>>
{
public:
	using FOnAnswer = TFunction<void(TFlockResult<TReading>)>;
	/** Undoes what Landed brought, if anything, then runs Done, always and once. */
	using FUndo = TFunction<void(const TFlockResult<TReading>& Landed, TFunction<void()> Done)>;

	explicit TFlockGivenUpCalls(const FFlockError& InShutDownError)
		: ShutDownError(InShutDownError)
	{
	}

	FFlockRequestHandle Send(TFunction<void(FOnAnswer)> SendRequest, FUndo Undo, FOnAnswer OnAnswer)
	{
		const TSharedRef<FCall> Call = MakeShared<FCall>();
		Call->OnAnswer = MoveTemp(OnAnswer);
		const TWeakPtr<TFlockGivenUpCalls> WeakSelf = this->AsShared();
		TFunction<void()> SendNow = [WeakSelf, Call, SendRequest, Undo]()
		{
			if (Call->bAnswered)
			{
				return;
			}
			const TSharedPtr<TFlockGivenUpCalls> Self = WeakSelf.Pin();
			if (!Self.IsValid() || Self->bStopped)
			{
				Call->Answer(TFlockResult<TReading>::Fail(Self.IsValid() ? Self->ShutDownError : Cancelled()));
				return;
			}
			Call->bSent = true;
			++Self->OnTheirWay;
			SendRequest([WeakSelf, Call, Undo](TFlockResult<TReading> Landed)
			{
				const TSharedPtr<TFlockGivenUpCalls> Pinned = WeakSelf.Pin();
				if (Pinned.IsValid())
				{
					--Pinned->OnTheirWay;
				}
				if (!Call->bAnswered)
				{
					Call->Answer(Landed);
				}
				else if (Pinned.IsValid())
				{
					Pinned->ToUndo.Add([Undo, Landed, Done = Pinned->WhenUndone()]() { Undo(Landed, Done); });
				}
				if (Pinned.IsValid())
				{
					Pinned->UndoOnceNoneIsOnItsWay();
				}
			});
		};
		const TSharedRef<FFlockCancelToken> Token = MakeShared<FFlockCancelToken>();
		Token->Canceller = [WeakSelf, Call]()
		{
			if (Call->bAnswered)
			{
				return;
			}
			const TSharedPtr<TFlockGivenUpCalls> Self = WeakSelf.Pin();
			if (Call->bSent && Self.IsValid())
			{
				++Self->GivenUp;
			}
			Call->Answer(TFlockResult<TReading>::Fail(Cancelled()));
		};
		RunWhenNoneIsGivenUp(MoveTemp(SendNow));
		return FFlockRequestHandle(Token);
	}

	/** Undoes a call whose answer landed but which cannot be handed to the game after all. */
	void GiveUp(const TFlockResult<TReading>& Landed, const FUndo& Undo)
	{
		++GivenUp;
		ToUndo.Add([Undo, Landed, Done = WhenUndone()]() { Undo(Landed, Done); });
		UndoOnceNoneIsOnItsWay();
	}

	/** From inside a call's answer: it stays on its way, so nothing is undone, until what is returned is called, once. */
	TFunction<void()> StaysOnItsWay()
	{
		++OnTheirWay;
		const TWeakPtr<TFlockGivenUpCalls> WeakSelf = this->AsShared();
		return [WeakSelf]()
		{
			if (const TSharedPtr<TFlockGivenUpCalls> Self = WeakSelf.Pin())
			{
				--Self->OnTheirWay;
				Self->UndoOnceNoneIsOnItsWay();
			}
		};
	}

	bool IsAnyGivenUp() const { return GivenUp > 0; }

	/** Reads what the player is seated in once nothing given up is still to be undone; OnNotSent says it was cancelled, or Flock shut down, before then. */
	FFlockRequestHandle ReadAfterThem(TFunction<FFlockRequestHandle()> SendRead, TFunction<void(const FFlockError&)> OnNotSent)
	{
		if (GivenUp == 0 && !bStopped)
		{
			return SendRead();
		}
		const TSharedRef<FCall> Call = MakeShared<FCall>();
		Call->OnAnswer = [OnNotSent](TFlockResult<TReading> Failed) { OnNotSent(Failed.Error); };
		const TSharedRef<FFlockRequestHandle> Reading = MakeShared<FFlockRequestHandle>();
		const TWeakPtr<TFlockGivenUpCalls> WeakSelf = this->AsShared();
		RunWhenNoneIsGivenUp([WeakSelf, Call, SendRead, Reading]()
		{
			if (Call->bAnswered)
			{
				return;
			}
			const TSharedPtr<TFlockGivenUpCalls> Self = WeakSelf.Pin();
			if (!Self.IsValid() || Self->bStopped)
			{
				Call->Answer(TFlockResult<TReading>::Fail(Self.IsValid() ? Self->ShutDownError : Cancelled()));
				return;
			}
			Call->bSent = true;
			// Answered by the read from here on; let go of for the reason Answer gives.
			Call->OnAnswer = nullptr;
			*Reading = SendRead();
		});
		const TSharedRef<FFlockCancelToken> Token = MakeShared<FFlockCancelToken>();
		Token->Canceller = [Call, Reading]()
		{
			if (Call->bSent)
			{
				Reading->Cancel();
			}
			else if (!Call->bAnswered)
			{
				Call->Answer(TFlockResult<TReading>::Fail(Cancelled()));
			}
		};
		return FFlockRequestHandle(Token);
	}

	/** A call is on its way, or one given up is still to be undone: what the player is seated in is that call's to say. */
	bool IsAnyUnsettled() const { return OnTheirWay > 0 || GivenUp > 0; }

	/** Flock is shutting down: the calls still waiting are answered, sending nothing. */
	void Stop()
	{
		bStopped = true;
		RunThoseWaiting();
	}

private:
	struct FCall
	{
		FOnAnswer OnAnswer;
		bool bSent = false;
		bool bAnswered = false;

		/** Lets go of OnAnswer: it holds the handle whose cancel holds this call, which would keep the game's completion for good. */
		void Answer(const TFlockResult<TReading>& Result)
		{
			bAnswered = true;
			const FOnAnswer Then = MoveTemp(OnAnswer);
			OnAnswer = nullptr;
			Then(Result);
		}
	};

	static FFlockError Cancelled() { return FFlockError::Make(EFlockErrorType::Cancelled, TEXT("Request cancelled")); }

	void RunWhenNoneIsGivenUp(TFunction<void()> Run)
	{
		if (GivenUp > 0 && !bStopped)
		{
			Waiting.Add(MoveTemp(Run));
		}
		else
		{
			Run();
		}
	}

	TFunction<void()> WhenUndone()
	{
		const TWeakPtr<TFlockGivenUpCalls> WeakSelf = this->AsShared();
		return [WeakSelf]()
		{
			const TSharedPtr<TFlockGivenUpCalls> Self = WeakSelf.Pin();
			if (Self.IsValid() && --Self->GivenUp == 0)
			{
				Self->RunThoseWaiting();
			}
		};
	}

	/** A call still on its way may have been given the same seat, or the one a lost answer is read for: only its answer says so. */
	void UndoOnceNoneIsOnItsWay()
	{
		if (OnTheirWay > 0)
		{
			return;
		}
		const TArray<TFunction<void()>> Undoing = MoveTemp(ToUndo);
		ToUndo.Reset();
		for (const TFunction<void()>& Undo : Undoing)
		{
			Undo();
		}
	}

	void RunThoseWaiting()
	{
		const TArray<TFunction<void()>> Running = MoveTemp(Waiting);
		Waiting.Reset();
		for (const TFunction<void()>& Run : Running)
		{
			// Through the same door: one of them may have been given up from inside another's answer.
			RunWhenNoneIsGivenUp(Run);
		}
	}

	FFlockError ShutDownError;
	int32 OnTheirWay = 0;
	/** Calls the game gave up on their way, until each has failed or what it brought is undone. */
	int32 GivenUp = 0;
	TArray<TFunction<void()>> Waiting;
	/** The given up ones that landed, until nothing else is on its way. */
	TArray<TFunction<void()>> ToUndo;
	bool bStopped = false;
};
