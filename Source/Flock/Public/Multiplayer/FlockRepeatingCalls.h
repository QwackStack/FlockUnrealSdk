// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "FlockLogger.h"
#include "Http/FlockError.h"
#include "Http/FlockHttpAdapter.h"
#include "Http/FlockResult.h"
#include "Http/FlockRetryHandler.h"

struct FFlockLiveUpdate;

/** What every repeating call shares with its owner: the current sign-in, the clock, the jitter and the log. */
struct FFlockRepeatingCallsShared
{
	TFunction<int32()> CurrentSignInNumber;
	TFunction<double()> Now;
	TFunction<double()> NextRoll;
	TSharedPtr<IFlockLogger> Logger;
	/** When a call may be brought forward to, by what it reads and its sign-in: calls that read the same thing share it. */
	TMap<FString, double> NotBefore;
	/** Until when the server asked a call to wait, by its name and sign-in, so one started again under the name waits too. */
	TMap<FString, double> PausedUntil;
};

/** One call the SDK repeats. Stop() ends it, and nothing it was waiting for is used afterwards. */
class FLOCK_API FFlockRepeatingCall
{
public:
	FFlockRepeatingCall(const TSharedRef<FFlockRepeatingCallsShared>& InShared, const FString& InName, int32 InSignInNumber,
		double InIntervalSeconds)
		: Shared(InShared)
		, Name(InName)
		, Reads(InName)
		, SignInNumber(InSignInNumber)
		, IntervalSeconds(InIntervalSeconds)
	{
	}

	const FString& GetName() const { return Name; }
	int32 GetSignInNumber() const { return SignInNumber; }
	double GetIntervalSeconds() const { return IntervalSeconds; }
	bool IsWaitingForAnswer() const { return bWaitingForAnswer; }

	/** Repeats at another interval from now on: a shorter one brings the next request forward, a longer one starts after it. */
	void SetIntervalSeconds(double Seconds);

	/**
	 * Says which of the server's live updates this call's answer would show, so one goes out as soon as such an update comes. It gets
	 * null when any update may have been missed. A call never given one hears none. InReads names what it reads, the same for calls that
	 * read the same thing.
	 */
	void SetHears(const FString& InReads, TFunction<bool(const FFlockLiveUpdate*)> InHears)
	{
		Reads = InReads;
		Hears = MoveTemp(InHears);
	}

	/** Asked for by SendSoon and not answered since; whoever stops the call hands that on. */
	bool OwesARead() const { return bOwesARead; }

	/** False once stopped, or once the sign-in it started under has ended. */
	bool IsRunning() const { return !bStopped && SignInNumber == Shared->CurrentSignInNumber(); }

	/** Stops it and cancels the request on its way, if any. */
	void Stop()
	{
		if (bStopped)
		{
			return;
		}
		bStopped = true;
		InFlight.Cancel();
	}

private:
	friend class FFlockRepeatingCalls;
	friend class FFlockLiveUpdates;

	FString InThisSignIn(const FString& What) const { return FString::Printf(TEXT("%s %d"), *What, SignInNumber); }
	/** Asked for sooner than its interval, it goes no earlier than this: a moment after the last request for the same thing, or when the server said. */
	double GetNotBefore() const { return Shared->NotBefore.FindRef(InThisSignIn(Reads)); }
	double GetPausedUntil() const { return Shared->PausedUntil.FindRef(InThisSignIn(Name)); }
	void HoldUntil(double Time)
	{
		double& NotBefore = Shared->NotBefore.FindOrAdd(InThisSignIn(Reads));
		NotBefore = FMath::Max(NotBefore, Time);
	}

	TSharedRef<FFlockRepeatingCallsShared> Shared;
	FString Name;
	FString Reads;
	int32 SignInNumber = 0;
	double IntervalSeconds = 0.0;
	double DueAt = 0.0;
	bool bWaitingForAnswer = false;
	bool bStopped = false;
	/** Asked for while its answer was on its way, which may be older than what changed. */
	bool bAskedAgain = false;
	bool bOwesARead = false;
	TFunction<bool(const FFlockLiveUpdate*)> Hears;
	FFlockRequestHandle InFlight;
	TFunction<void()> SendOnce;
};

/**
 * Every multiplayer call the SDK repeats (search checks, heartbeats, party refreshes): one request at a time each, at a
 * jittered interval, for the sign-in it started under. SendThoseDue() runs once a frame from the core ticker, which keeps
 * ticking while a desktop game is minimized or covered. Game-thread only.
 */
class FLOCK_API FFlockRepeatingCalls
{
public:
	/**
	 * @param InCurrentSignInNumber The sign-in now current; a call stops being sent once it moves.
	 * @param InNextRoll A number from 0 to 1 for each wait's jitter; null draws a random one.
	 * @param InNow Seconds on a steady clock; null reads the platform's.
	 */
	FFlockRepeatingCalls(TFunction<int32()> InCurrentSignInNumber, const TSharedRef<IFlockLogger>& InLogger,
		TFunction<double()> InNextRoll = nullptr, TFunction<double()> InNow = nullptr);

	/**
	 * Starts repeating Send one jittered interval from now, under the current sign-in. Refused (null, with an error
	 * logged) while a call of that name runs, or with no name, no interval above zero or no Send.
	 * @param UseAnswer Gets each answer, never one that arrives after the call stopped or its sign-in ended.
	 * @param StoppedByFailure Gets the failure that ended the call: anything but no answer, a timeout, a 5xx, 408, 429 or an
	 * unreadable answer, which keep it going.
	 */
	template <typename T>
	TSharedPtr<FFlockRepeatingCall> Start(const FString& Name, double IntervalSeconds, FFlockRetryHandler::FOperation<T> Send,
		TFunction<void(const T&)> UseAnswer, TFunction<void(const FFlockError&)> StoppedByFailure)
	{
		if (!CanStart(Name, IntervalSeconds, static_cast<bool>(Send)))
		{
			return nullptr;
		}
		const TSharedRef<FFlockRepeatingCall> Call = MakeShared<FFlockRepeatingCall>(Shared, Name, Shared->CurrentSignInNumber(),
			IntervalSeconds);
		const TWeakPtr<FFlockRepeatingCall> WeakCall = Call;
		const TSharedRef<FFlockRepeatingCallsShared> SharedState = Shared;
		Call->SendOnce = [WeakCall, SharedState, Send, UseAnswer, StoppedByFailure]()
		{
			const TSharedPtr<FFlockRepeatingCall> Sending = WeakCall.Pin();
			if (!Sending.IsValid())
			{
				return;
			}
			Sending->bWaitingForAnswer = true;
			Sending->HoldUntil(SharedState->Now() + (Sending->Hears ? ShortestSecondsBetweenReads : ShortestSeconds));
			const double Roll = SharedState->NextRoll();
			const TSharedRef<FFlockRepeatingCall> Answering = Sending.ToSharedRef();
			Sending->InFlight = Send([Answering, SharedState, Roll, UseAnswer, StoppedByFailure](TFlockResult<T> Result)
			{
				double RetryAfter = 0.0;
				bool bAnswered = false;
				// Stopped, or its sign-in ended, while the answer was on its way: nothing is used.
				if (Answering->IsRunning())
				{
					if (Result.bSuccess)
					{
						bAnswered = true;
						Answering->bOwesARead = Answering->bAskedAgain;
						if (UseAnswer)
						{
							UseAnswer(Result.Value);
						}
					}
					else if (IsWorthAnotherTry(Result.Error))
					{
						RetryAfter = Result.Error.bHasRetryAfter ? Result.Error.RetryAfterSeconds : 0.0;
						if (RetryAfter > 0.0)
						{
							Answering->HoldUntil(SharedState->Now() + RetryAfter);
							SharedState->PausedUntil.Add(Answering->InThisSignIn(Answering->Name), SharedState->Now() + RetryAfter);
						}
						SharedState->Logger->LogDebug(FString::Printf(TEXT("%s failed, trying again in %.1f s: %s"),
							*Answering->Name, FMath::Max(JitteredWait(Answering->IntervalSeconds, Roll), RetryAfter), *Result.Error.Message));
					}
					else
					{
						Answering->Stop();
						if (StoppedByFailure)
						{
							StoppedByFailure(Result.Error);
						}
					}
				}
				Answering->bWaitingForAnswer = false;
				// The interval as the answer left it.
				Answering->DueAt = SharedState->Now() + FMath::Max(JitteredWait(Answering->IntervalSeconds, Roll), RetryAfter);
				const bool bGoesSoon = bAnswered && Answering->bAskedAgain;
				Answering->bAskedAgain = false;
				if (bGoesSoon)
				{
					BringForward(*Answering);
				}
			});
		};
		ForgetTimesPast();
		Call->DueAt = FMath::Max(Shared->Now() + JitteredWait(IntervalSeconds, Shared->NextRoll()), Call->GetPausedUntil());
		Calls.Add(Call);
		return Call;
	}

	/** Sends every call that is due and not waiting for an answer; run once a frame. */
	void SendThoseDue();

	/** Whether a call that hears the server's live updates runs. */
	bool AnyHearsUpdates() const;

	/** Sends every call this update concerns as soon as it may go; null concerns them all. */
	void SendThoseThatHear(const FFlockLiveUpdate* Update);

	/** Sends the call without waiting for its interval: once the answer on its way is in, when there is one, as that may be older than what changed. Never before NotBefore, on Now()'s clock. */
	void SendSoon(const TSharedPtr<FFlockRepeatingCall>& Call, double NotBefore = 0.0);

	/** Whether a call of that name runs. */
	bool IsRunning(const FString& Name) const;

	/** Stops every call and cancels the requests on their way: Flock shutting down. */
	void StopAll();

	/** The calls this holds, stopped ones included until their next due time; for tests. */
	int32 GetCallCountForTesting() const { return Calls.Num(); }

	/** Seconds on the clock every call keeps time by, so a wait beside them runs out by the same clock. */
	double Now() const { return Shared->Now(); }

	/** Replaces the clock and the jitter's roll, for every call and every wait from now on; for tests that move time by hand. */
	void SetClockForTesting(TFunction<double()> InNow, TFunction<double()> InNextRoll)
	{
		Shared->Now = MoveTemp(InNow);
		Shared->NextRoll = MoveTemp(InNextRoll);
	}

	/** The wait before a call's next request: its interval, from three quarters to one and a quarter of it. */
	static double JitteredWait(double IntervalSeconds, double Roll) { return IntervalSeconds * (0.75 + Roll * 0.5); }

	/** No answer, a timeout, a server error, a limit or an unreadable answer can pass; anything else is the server's word on this call. */
	static bool IsWorthAnotherTry(const FFlockError& Failure);

private:
	/** A call asked for before its interval waits this long after its last request, so one always asked for goes once a second at most. */
	static constexpr double ShortestSeconds = 1.0;
	/** The same for a call that hears updates: one party refresh is three requests, and the server allows a player 120 reads a minute. */
	static constexpr double ShortestSecondsBetweenReads = 2.0;

	/** Due as soon as it may go, never later than it was. */
	static void BringForward(FFlockRepeatingCall& Call) { Call.DueAt = FMath::Min(Call.DueAt, FMath::Max(Call.Shared->Now(), Call.GetNotBefore())); }

	/** Some names carry an id, so the times kept would otherwise grow with every one. */
	void ForgetTimesPast();

	bool CanStart(const FString& Name, double IntervalSeconds, bool bHasSend) const;

	TSharedRef<FFlockRepeatingCallsShared> Shared;
	TArray<TSharedRef<FFlockRepeatingCall>> Calls;
	/** Reused every frame, so sending what is due allocates nothing while nothing is. */
	TArray<TSharedRef<FFlockRepeatingCall>> Due;
};
