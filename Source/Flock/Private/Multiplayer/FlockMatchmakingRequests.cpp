// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Multiplayer/FlockMatchmakingRequests.h"
#include "Http/FlockEndpoints.h"
#include "Multiplayer/FlockMatchmakingQueueNames.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

FFlockMatchmakingRequests::FFlockMatchmakingRequests(const TSharedRef<FFlockHttpClient>& InClient, const FFlockRetryPolicy& InPolicy,
	const TSharedRef<IFlockLogger>& InLogger, const TSharedRef<FFlockAuthSession>& InSession, const FString& InVersionedApiUrl)
	: FFlockProviderBase(InClient, InPolicy, InLogger)
	, Session(InSession)
	, VersionedApiUrl(InVersionedApiUrl)
{
	SetAuthSession(InSession);
}

template <typename T>
FFlockRequestHandle FFlockMatchmakingRequests::SendAs(int32 SignInNumber, const FString& Context,
	TFunction<FFlockRequestHandle(const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<T>)> OnResult)> Send,
	TFunction<void(TFlockResult<T>)> OnComplete, TFunction<bool(const FFlockError&)> IsExpectedFailure, int32 MaxRetriesOverride)
{
	const TSharedRef<FFlockAuthSession> SessionRef = Session;
	const TSharedRef<TArray<FSentAs>> Sent = SentAs;
	// The token is read at each attempt, so a refresh's replay carries the new one; the sign-in rule stops every attempt
	// once the sign-in asked for has ended.
	return Execute<T>(
		ForSignInOnly<T>(SessionRef, SignInNumber,
			[SessionRef, Sent, SignInNumber, Send](TFunction<void(TFlockResult<T>)> OnResult)
			{
				if (Sent->Num() == 0 || Sent->Last().SignInNumber != SignInNumber)
				{
					if (Sent->Num() > 1)
					{
						Sent->RemoveAt(0);
					}
					Sent->AddDefaulted_GetRef().SignInNumber = SignInNumber;
				}
				Sent->Last().Headers = SessionRef->GetAuthHeaders();
				// A copy: an answer that comes at once may send the next request.
				const TMap<FString, FString> Headers = Sent->Last().Headers;
				return Send(Headers, MoveTemp(OnResult));
			}),
		MoveTemp(OnComplete), Context, /*bIdempotent*/ true, MaxRetriesOverride, /*bAllowAuthRetry*/ true, MoveTemp(IsExpectedFailure));
}

FFlockRequestHandle FFlockMatchmakingRequests::Create(int32 SignInNumber, const TSharedRef<FJsonObject>& Body, FOnTicketsMade OnComplete)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const FString RequestUrl = Url(FlockEndpoints::MatchmakingTicket);
	const FString Json = ToJson(Body);
	return SendAs<FFlockMatchmakingTicketsMade>(SignInNumber, TEXT("Find match"),
		[ClientRef, RequestUrl, Json](const TMap<FString, FString>& Headers, FOnTicketsMade OnResult)
		{
			// Raw, because the result is a list of tickets, which the reading reads from the envelope itself.
			return ClientRef->PostJsonRaw<FFlockMatchmakingTicketsMade>(RequestUrl, Headers, Json, MoveTemp(OnResult));
		},
		MoveTemp(OnComplete),
		[](const FFlockError& Failure) { return Failure.ErrorCode == EFlockErrorCode::MatchmakingAlreadyQueued; });
}

FFlockRequestHandle FFlockMatchmakingRequests::Read(int32 SignInNumber, const FString& TicketId, FOnTicket OnComplete, bool bTryOnce)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const FString RequestUrl = Url(FlockEndpoints::MatchmakingTicketById(TicketId));
	return SendAs<FFlockMatchmakingTicketReading>(SignInNumber, TEXT("Read matchmaking search"),
		[ClientRef, RequestUrl](const TMap<FString, FString>& Headers, FOnTicket OnResult)
		{
			return ClientRef->Get<FFlockMatchmakingTicketReading>(RequestUrl, Headers, MoveTemp(OnResult));
		},
		MoveTemp(OnComplete), nullptr, bTryOnce ? 0 : -1);
}

FFlockRequestHandle FFlockMatchmakingRequests::ReadCurrent(int32 SignInNumber, FOnTicket OnComplete, bool bTryOnce)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const FString RequestUrl = Url(FlockEndpoints::MatchmakingTicketCurrent);
	return SendAs<FFlockMatchmakingTicketReading>(SignInNumber, TEXT("Read my matchmaking search"),
		[ClientRef, RequestUrl](const TMap<FString, FString>& Headers, FOnTicket OnResult)
		{
			return ClientRef->Get<FFlockMatchmakingTicketReading>(RequestUrl, Headers, MoveTemp(OnResult));
		},
		MoveTemp(OnComplete),
		[](const FFlockError& Failure) { return Failure.ErrorCode == EFlockErrorCode::MatchmakingTicketNotFound; },
		bTryOnce ? 0 : -1);
}

FFlockRequestHandle FFlockMatchmakingRequests::ReadQueues(TFunction<void(TFlockResult<TArray<FFlockMatchmakingQueue>>)> OnComplete)
{
	const TSharedRef<FFlockRequestsInTurn> InTurn = FFlockRequestsInTurn::Make();
	const TWeakPtr<FFlockMatchmakingRequests> WeakSelf = AsShared();
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const FString RequestUrl = FString::Printf(TEXT("%s?limit=%d"), *Url(FlockEndpoints::MatchmakingQueues),
		FFlockMatchmakingQueueNames::MostQueuesListed);
	// The API key alone: the list is the game's, so no player's token goes with it and a 401 is never a lapsed sign-in.
	const TMap<FString, FString> Headers = Session->GetBaseHeaders();
	InTurn->Send([&]()
	{
		return Execute<TArray<FFlockMatchmakingQueue>>(
			[ClientRef, RequestUrl, Headers](TFunction<void(TFlockResult<TArray<FFlockMatchmakingQueue>>)> OnResult)
			{
				return ClientRef->GetList<FFlockMatchmakingQueue>(RequestUrl, Headers, MoveTemp(OnResult));
			},
			[WeakSelf, InTurn, OnComplete](TFlockResult<TArray<FFlockMatchmakingQueue>> First)
			{
				const TSharedPtr<FFlockMatchmakingRequests> Self = WeakSelf.Pin();
				if (Self.IsValid() && First.bSuccess && First.Value.Num() == FFlockMatchmakingQueueNames::MostQueuesListed && !InTurn->IsCancelled())
				{
					Self->ReadMoreQueues(First.Value, InTurn, OnComplete);
				}
				else if (OnComplete)
				{
					OnComplete(First);
				}
			},
			TEXT("Read matchmaking queues"), /*bIdempotent*/ true, /*MaxRetriesOverride*/ -1, /*bAllowAuthRetry*/ false);
	});
	return InTurn->GetHandle();
}

void FFlockMatchmakingRequests::ReadMoreQueues(const TArray<FFlockMatchmakingQueue>& Read, const TSharedRef<FFlockRequestsInTurn>& InTurn,
	TFunction<void(TFlockResult<TArray<FFlockMatchmakingQueue>>)> OnComplete)
{
	const TWeakPtr<FFlockMatchmakingRequests> WeakSelf = AsShared();
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	constexpr int32 PageSize = FFlockMatchmakingQueueNames::MostQueuesListed;
	const FString RequestUrl = FString::Printf(TEXT("%s?page=%d&limit=%d"), *Url(FlockEndpoints::MatchmakingQueuesPage), Read.Num() / PageSize + 1, PageSize);
	const TMap<FString, FString> Headers = Session->GetBaseHeaders();
	InTurn->Send([&]()
	{
		return Execute<TFlockPage<FFlockMatchmakingQueue>>(
			[ClientRef, RequestUrl, Headers](TFunction<void(TFlockResult<TFlockPage<FFlockMatchmakingQueue>>)> OnResult)
			{
				return ClientRef->GetPaged<FFlockMatchmakingQueue>(RequestUrl, Headers, MoveTemp(OnResult));
			},
			[WeakSelf, InTurn, Read, OnComplete](TFlockResult<TFlockPage<FFlockMatchmakingQueue>> Next)
			{
				TArray<FFlockMatchmakingQueue> All = Read;
				All.Append(Next.Value.Items);
				const TSharedPtr<FFlockMatchmakingRequests> Self = WeakSelf.Pin();
				if (Self.IsValid() && Next.bSuccess && Next.Value.Items.Num() == PageSize && !InTurn->IsCancelled())
				{
					Self->ReadMoreQueues(All, InTurn, OnComplete);
				}
				else if (OnComplete)
				{
					OnComplete(Next.bSuccess ? TFlockResult<TArray<FFlockMatchmakingQueue>>::Ok(All) : TFlockResult<TArray<FFlockMatchmakingQueue>>::Fail(Next.Error));
				}
			},
			TEXT("Read matchmaking queues"), /*bIdempotent*/ true, /*MaxRetriesOverride*/ -1, /*bAllowAuthRetry*/ false);
	});
}

FFlockRequestHandle FFlockMatchmakingRequests::Cancel(int32 SignInNumber, const FString& TicketId, FOnTicket OnComplete)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const FString RequestUrl = Url(FlockEndpoints::MatchmakingTicketById(TicketId));
	return SendAs<FFlockMatchmakingTicketReading>(SignInNumber, TEXT("Cancel matchmaking search"),
		[ClientRef, RequestUrl](const TMap<FString, FString>& Headers, FOnTicket OnResult)
		{
			return ClientRef->Delete<FFlockMatchmakingTicketReading>(RequestUrl, Headers, MoveTemp(OnResult));
		},
		MoveTemp(OnComplete),
		[](const FFlockError& Failure) { return Failure.ErrorCode == EFlockErrorCode::MatchmakingTicketNotCancelable; });
}

void FFlockMatchmakingRequests::CancelForEndedSignIn(int32 SignInNumber, const FString& TicketId)
{
	const FSentAs* AsThePlayer = SentAs->FindByPredicate([SignInNumber](const FSentAs& Sent) { return Sent.SignInNumber == SignInNumber; });
	if (AsThePlayer != nullptr)
	{
		Client->Delete<FFlockMatchmakingTicketReading>(Url(FlockEndpoints::MatchmakingTicketById(TicketId)), AsThePlayer->Headers,
			[](TFlockResult<FFlockMatchmakingTicketReading>) {});
	}
}

FString FFlockMatchmakingRequests::ToJson(const TSharedRef<FJsonObject>& Object)
{
	FString Json;
	const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
		TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json);
	FJsonSerializer::Serialize(Object, Writer);
	return Json;
}
