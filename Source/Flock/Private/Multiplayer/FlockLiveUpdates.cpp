// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Multiplayer/FlockLiveUpdates.h"
#include "Dom/JsonObject.h"
#include "Multiplayer/FlockMultiplayerSessionRequests.h"

bool FFlockLiveUpdatesReading::FromWireObject(const TSharedRef<FJsonObject>& Object, FFlockLiveUpdatesReading& OutStruct, FString& OutError)
{
	OutStruct = FFlockLiveUpdatesReading();
	Object->TryGetStringField(TEXT("cursor"), OutStruct.Cursor);
	if (OutStruct.Cursor.IsEmpty())
	{
		OutError = TEXT("The server's answer about live updates has no cursor");
		return false;
	}
	Object->TryGetBoolField(TEXT("resync"), OutStruct.bReadEverything);
	const TArray<TSharedPtr<FJsonValue>>* Updates = nullptr;
	if (Object->TryGetArrayField(TEXT("events"), Updates) && Updates != nullptr)
	{
		for (const TSharedPtr<FJsonValue>& Value : *Updates)
		{
			const TSharedPtr<FJsonObject>* UpdateObject = nullptr;
			if (Value.IsValid() && Value->TryGetObject(UpdateObject) && UpdateObject != nullptr)
			{
				FFlockLiveUpdate Update;
				(*UpdateObject)->TryGetStringField(TEXT("type"), Update.Type);
				(*UpdateObject)->TryGetStringField(TEXT("ticket_id"), Update.TicketId);
				(*UpdateObject)->TryGetStringField(TEXT("session_id"), Update.SessionId);
				OutStruct.Updates.Add(Update);
			}
		}
	}
	return true;
}

FFlockLiveUpdates::FFlockLiveUpdates(const TSharedRef<FFlockMultiplayerSessionRequests>& InRequests,
	const TSharedRef<FFlockRepeatingCalls>& InRepeatingCalls, const TSharedRef<FFlockAuthSession>& InSession, const TSharedRef<IFlockLogger>& InLogger,
	double HttpTimeoutSeconds)
	: Requests(InRequests)
	, RepeatingCalls(InRepeatingCalls)
	, Session(InSession)
	, Logger(InLogger)
	, WaitSeconds(WaitWithin(HttpTimeoutSeconds))
{
}

int32 FFlockLiveUpdates::WaitWithin(double HttpTimeoutSeconds)
{
	return HttpTimeoutSeconds <= 0.0 ? LongestWaitSeconds : static_cast<int32>(FMath::Min<double>(LongestWaitSeconds, HttpTimeoutSeconds * 2.0 / 3.0));
}

void FFlockLiveUpdates::KeepListening()
{
	if (WaitSeconds == 0 || !RepeatingCalls->AnyHearsUpdates())
	{
		StopListening();
		return;
	}
	if (Call.IsValid() && Call->IsRunning())
	{
		return;
	}
	StopListening();
	if (SignInNumber != Session->GetSignInNumber())
	{
		SignInNumber = Session->GetSignInNumber();
		Cursor.Reset();
		bRefused = false;
	}
	if (bRefused)
	{
		return;
	}
	const TWeakPtr<FFlockLiveUpdates> WeakSelf = AsShared();
	Call = RepeatingCalls->Start<FFlockLiveUpdatesReading>(CallName, SecondsAfterAFailure,
		[WeakSelf](TFunction<void(TFlockResult<FFlockLiveUpdatesReading>)> OnResult) -> FFlockRequestHandle
		{
			const TSharedPtr<FFlockLiveUpdates> Self = WeakSelf.Pin();
			return Self.IsValid() ? Self->Ask(MoveTemp(OnResult)) : FFlockRequestHandle();
		},
		[WeakSelf](const FFlockLiveUpdatesReading& Answer)
		{
			if (const TSharedPtr<FFlockLiveUpdates> Self = WeakSelf.Pin())
			{
				Self->Take(Answer);
			}
		},
		[WeakSelf](const FFlockError& Failure)
		{
			if (const TSharedPtr<FFlockLiveUpdates> Self = WeakSelf.Pin())
			{
				Self->bRefused = true;
				Self->Logger->LogDebug(FString::Printf(TEXT("This server sends no live updates, so parties, searches and sessions are read at their intervals: %s"),
					*Failure.Message));
			}
		});
	if (Call.IsValid())
	{
		// At once, or when a pause the server asked for is over.
		Call->DueAt = FMath::Max(RepeatingCalls->Now(), Call->GetNotBefore());
	}
}

void FFlockLiveUpdates::StopListening()
{
	if (Call.IsValid())
	{
		Call->Stop();
		Call.Reset();
	}
}

FFlockRequestHandle FFlockLiveUpdates::Ask(TFunction<void(TFlockResult<FFlockLiveUpdatesReading>)> OnResult)
{
	return Requests->WaitForUpdates(SignInNumber, Cursor, WaitSeconds, [OnResult](TFlockResult<FFlockLiveUpdatesReading> Answered)
	{
		// The sign-in could not be renewed just now, which says nothing about whether this server has live updates.
		if (!Answered.bSuccess && Answered.Error.Type == EFlockErrorType::Auth && Answered.Error.StatusCode == 401)
		{
			Answered.Error.Type = EFlockErrorType::Connection;
		}
		OnResult(Answered);
	});
}

void FFlockLiveUpdates::Take(const FFlockLiveUpdatesReading& Answer)
{
	Cursor = Answer.Cursor;
	if (Answer.bReadEverything)
	{
		RepeatingCalls->SendThoseThatHear(nullptr);
	}
	for (const FFlockLiveUpdate& Update : Answer.Updates)
	{
		RepeatingCalls->SendThoseThatHear(&Update);
	}
	RepeatingCalls->SendSoon(Call);
}
