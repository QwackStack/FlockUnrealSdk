// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Multiplayer/FlockMultiplayerSessionRequests.h"
#include "Http/FlockEndpoints.h"

FFlockMultiplayerSessionRequests::FFlockMultiplayerSessionRequests(const TSharedRef<FFlockHttpClient>& InClient,
	const FFlockRetryPolicy& InPolicy, const TSharedRef<IFlockLogger>& InLogger, const TSharedRef<FFlockAuthSession>& InSession,
	const FString& InVersionedApiUrl)
	: FFlockProviderBase(InClient, InPolicy, InLogger)
	, Session(InSession)
	, VersionedApiUrl(InVersionedApiUrl)
{
	SetAuthSession(InSession);
}

template <typename T>
FFlockRequestHandle FFlockMultiplayerSessionRequests::SendAs(int32 SignInNumber, const FString& Context, bool bIdempotent,
	TFunction<FFlockRequestHandle(const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<T>)> OnResult)> Send,
	TFunction<void(TFlockResult<T>)> OnComplete, TFunction<bool(const FFlockError&)> IsExpectedFailure, int32 MaxRetriesOverride)
{
	const TSharedRef<FFlockAuthSession> SessionRef = Session;
	// The token is read at each attempt, so a refresh's replay carries the new one; the sign-in rule stops every attempt
	// once the sign-in asked for has ended.
	return Execute<T>(
		ForSignInOnly<T>(SessionRef, SignInNumber,
			[SessionRef, Send](TFunction<void(TFlockResult<T>)> OnResult) { return Send(SessionRef->GetAuthHeaders(), MoveTemp(OnResult)); }),
		MoveTemp(OnComplete), Context, bIdempotent, MaxRetriesOverride, /*bAllowAuthRetry*/ true, MoveTemp(IsExpectedFailure));
}

template <typename T>
FFlockRequestHandle FFlockMultiplayerSessionRequests::PostAs(int32 SignInNumber, const FString& Context, bool bIdempotent,
	const FString& RequestUrl, const FString& Json, TFunction<void(TFlockResult<T>)> OnComplete, TFunction<bool(const FFlockError&)> IsExpectedFailure,
	int32 MaxRetriesOverride)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	return SendAs<T>(SignInNumber, Context, bIdempotent,
		[ClientRef, RequestUrl, Json](const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<T>)> OnResult)
		{
			return ClientRef->PostJson<T>(RequestUrl, Headers, Json, MoveTemp(OnResult));
		},
		MoveTemp(OnComplete), MoveTemp(IsExpectedFailure), MaxRetriesOverride);
}

FFlockCommandData FFlockMultiplayerSessionRequests::BodyOf(const FFlockMultiplayerSessionSettings& Settings)
{
	FFlockCommandData Body;
	if (Settings.bOverride_bPublic)
	{
		Body.Set(TEXT("visibility"), Settings.bPublic ? FlockMultiplayerSessionWireValues::Public : FlockMultiplayerSessionWireValues::Private);
	}
	if (Settings.bOverride_bOpenToNewPlayers)
	{
		Body.Set(TEXT("joinable"), Settings.bOpenToNewPlayers);
	}
	if (Settings.bOverride_Mode)
	{
		Body.Set(TEXT("mode"), Settings.Mode);
	}
	if (Settings.bOverride_Map)
	{
		Body.Set(TEXT("map"), Settings.Map);
	}
	if (Settings.bOverride_MaxPlayers)
	{
		Body.Set(TEXT("max_players"), Settings.MaxPlayers);
	}
	if (Settings.bOverride_Data)
	{
		Body.SetRawJson(TEXT("data"), Settings.Data.ToJsonString());
	}
	if (Settings.bOverride_bSameVersionOnly && !Settings.bSameVersionOnly)
	{
		Body.Set(TEXT("same_version_only"), false);
	}
	return Body;
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::Host(int32 SignInNumber, const FFlockMultiplayerSessionSettings& Settings,
	const FString& PartyId, FOnSession OnComplete)
{
	FFlockCommandData Body = BodyOf(Settings);
	if (!PartyId.IsEmpty())
	{
		Body.Set(TEXT("party_id"), PartyId);
	}
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Host session"), /*bIdempotent*/ false, Url(FlockEndpoints::Sessions),
		Body.ToJsonString(), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::QuickJoin(int32 SignInNumber, const FFlockMultiplayerSessionSettings& Settings,
	FOnSession OnComplete)
{
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Quick join session"), /*bIdempotent*/ false,
		Url(FlockEndpoints::SessionQuickJoin), BodyOf(Settings).ToJsonString(), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::JoinById(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete)
{
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Join session by id"), /*bIdempotent*/ true,
		Url(FlockEndpoints::SessionJoinById(SessionId)), TEXT("{}"), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::Browse(int32 SignInNumber, const FString& Mode, const FString& Map, int32 Page, int32 Limit,
	TFunction<void(TFlockResult<TFlockPage<FFlockMultiplayerSessionListing>>)> OnComplete)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	FString RequestUrl = FString::Printf(TEXT("%s?page=%d&limit=%d"), *Url(FlockEndpoints::Sessions), Page, Limit);
	if (!Mode.IsEmpty())
	{
		RequestUrl += TEXT("&mode=") + FlockEndpoints::Encode(Mode);
	}
	if (!Map.IsEmpty())
	{
		RequestUrl += TEXT("&map=") + FlockEndpoints::Encode(Map);
	}
	return SendAs<TFlockPage<FFlockMultiplayerSessionListing>>(SignInNumber, TEXT("Browse sessions"), /*bIdempotent*/ true,
		[ClientRef, RequestUrl](const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<TFlockPage<FFlockMultiplayerSessionListing>>)> OnResult)
		{
			return ClientRef->GetPaged<FFlockMultiplayerSessionListing>(RequestUrl, Headers, MoveTemp(OnResult));
		},
		MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::WaitForUpdates(int32 SignInNumber, const FString& Cursor, int32 WaitSeconds,
	TFunction<void(TFlockResult<FFlockLiveUpdatesReading>)> OnComplete)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	FString RequestUrl = FString::Printf(TEXT("%s?wait=%d"), *Url(FlockEndpoints::LiveUpdates), WaitSeconds);
	if (!Cursor.IsEmpty())
	{
		RequestUrl += TEXT("&after=") + FlockEndpoints::Encode(Cursor);
	}
	return SendAs<FFlockLiveUpdatesReading>(SignInNumber, TEXT("Wait for live updates"), /*bIdempotent*/ true,
		[ClientRef, RequestUrl](const TMap<FString, FString>& Headers, TFunction<void(TFlockResult<FFlockLiveUpdatesReading>)> OnResult)
		{
			return ClientRef->Get<FFlockLiveUpdatesReading>(RequestUrl, Headers, MoveTemp(OnResult));
		},
		MoveTemp(OnComplete),
		// The reads go on at their intervals whatever happens to this one, so no failure of it is logged as a failed call.
		[](const FFlockError&) { return true; }, /*MaxRetriesOverride*/ 0);
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::Update(int32 SignInNumber, const FString& SessionId,
	const FFlockMultiplayerSessionSettings& Settings, FOnSession OnComplete)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const FString RequestUrl = Url(FlockEndpoints::SessionById(SessionId));
	const FString Json = BodyOf(Settings).ToJsonString();
	return SendAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Update session"), /*bIdempotent*/ true,
		[ClientRef, RequestUrl, Json](const TMap<FString, FString>& Headers, FOnSession OnResult)
		{
			return ClientRef->PatchJson<FFlockMultiplayerSessionReading>(RequestUrl, Headers, Json, MoveTemp(OnResult));
		},
		MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::Kick(int32 SignInNumber, const FString& SessionId, const FString& PlayerId,
	FOnSession OnComplete)
{
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Remove player from session"), /*bIdempotent*/ false,
		Url(FlockEndpoints::SessionKick(SessionId)), FFlockCommandData().Set(TEXT("player_id"), PlayerId).ToJsonString(), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::NewJoinCode(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete)
{
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Make a new join code"), /*bIdempotent*/ true,
		Url(FlockEndpoints::SessionNewJoinCode(SessionId)), TEXT("{}"), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::FindReplacementPlayers(int32 SignInNumber, const FString& SessionId, int32 TimeLimitSeconds,
	FOnSession OnComplete)
{
	FFlockCommandData Body;
	if (TimeLimitSeconds != 0)
	{
		Body.Set(TEXT("time_limit_seconds"), TimeLimitSeconds);
	}
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Find replacement players"), /*bIdempotent*/ true,
		Url(FlockEndpoints::SessionReplacementSearch(SessionId)), Body.ToJsonString(), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::StopFindingReplacementPlayers(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const FString RequestUrl = Url(FlockEndpoints::SessionReplacementSearch(SessionId));
	return SendAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Stop finding replacement players"), /*bIdempotent*/ true,
		[ClientRef, RequestUrl](const TMap<FString, FString>& Headers, FOnSession OnResult)
		{
			return ClientRef->Delete<FFlockMultiplayerSessionReading>(RequestUrl, Headers, MoveTemp(OnResult));
		},
		MoveTemp(OnComplete), &FFlockMultiplayerSessionRequests::IsNoSearchOpen);
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::Join(int32 SignInNumber, const FString& JoinCode, FOnSession OnComplete)
{
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Join session"), /*bIdempotent*/ true, Url(FlockEndpoints::SessionJoin),
		FFlockCommandData().Set(TEXT("join_code"), JoinCode).ToJsonString(), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::Read(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const FString RequestUrl = Url(FlockEndpoints::SessionById(SessionId));
	return SendAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Read session"), /*bIdempotent*/ true,
		[ClientRef, RequestUrl](const TMap<FString, FString>& Headers, FOnSession OnResult)
		{
			return ClientRef->Get<FFlockMultiplayerSessionReading>(RequestUrl, Headers, MoveTemp(OnResult));
		},
		MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::ReadCurrent(int32 SignInNumber, FOnSession OnComplete, bool bTryOnce)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const FString RequestUrl = Url(FlockEndpoints::SessionCurrent);
	return SendAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Read my session"), /*bIdempotent*/ true,
		[ClientRef, RequestUrl](const TMap<FString, FString>& Headers, FOnSession OnResult)
		{
			return ClientRef->Get<FFlockMultiplayerSessionReading>(RequestUrl, Headers, MoveTemp(OnResult));
		},
		MoveTemp(OnComplete),
		// Seated nowhere is an answer here, which the caller turns into "no session", so it is not logged as a failure.
		[](const FFlockError& Failure) { return Failure.ErrorCode == EFlockErrorCode::MultiplayerSessionNotFound; },
		/*MaxRetriesOverride*/ bTryOnce ? 0 : -1);
}

bool FFlockMultiplayerSessionRequests::IsOutOfTheSession(const FFlockError& Failure)
{
	return Failure.ErrorCode == EFlockErrorCode::MultiplayerSessionNotFound || Failure.ErrorCode == EFlockErrorCode::MultiplayerNotAParticipant
		|| Failure.ErrorCode == EFlockErrorCode::MultiplayerKicked;
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::Heartbeat(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete)
{
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Session heartbeat"), /*bIdempotent*/ true,
		Url(FlockEndpoints::SessionHeartbeat(SessionId)), TEXT("{}"), MoveTemp(OnComplete),
		// It ends the session with its reason, an outcome the game hears of, so it is not logged as a failure.
		&FFlockMultiplayerSessionRequests::IsOutOfTheSession);
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::Leave(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete)
{
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Leave session"), /*bIdempotent*/ true,
		Url(FlockEndpoints::SessionLeave(SessionId)), TEXT("{}"), MoveTemp(OnComplete),
		// Out of the session already is what leaving asks for, so it is not logged as a failure.
		&FFlockMultiplayerSessionRequests::IsOutOfTheSession);
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::End(int32 SignInNumber, const FString& SessionId, FOnSession OnComplete, bool bSendAgain)
{
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("End session"), /*bIdempotent*/ bSendAgain,
		Url(FlockEndpoints::SessionEnd(SessionId)), TEXT("{}"), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::MakeHost(int32 SignInNumber, const FString& SessionId, const FString& PlayerId,
	FOnSession OnComplete)
{
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Make session host"), /*bIdempotent*/ false,
		Url(FlockEndpoints::SessionHost(SessionId)), FFlockCommandData().Set(TEXT("player_id"), PlayerId).ToJsonString(), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::PublishConnection(int32 SignInNumber, const FString& SessionId,
	const FFlockCommandData& Connection, FOnSession OnComplete)
{
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Publish session connection"), /*bIdempotent*/ true,
		Url(FlockEndpoints::SessionConnection(SessionId)),
		FFlockCommandData().SetRawJson(TEXT("connection_info"), Connection.ToJsonString()).ToJsonString(), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::PublishSeatConnection(int32 SignInNumber, const FString& SessionId,
	const FFlockCommandData& Connection, FOnSession OnComplete)
{
	return PostAs<FFlockMultiplayerSessionReading>(SignInNumber, TEXT("Publish seat connection"), /*bIdempotent*/ true,
		Url(FlockEndpoints::SessionSeatConnection(SessionId)),
		FFlockCommandData().SetRawJson(TEXT("connection_info"), Connection.ToJsonString()).ToJsonString(), MoveTemp(OnComplete),
		/*IsExpectedFailure*/ nullptr, /*MaxRetriesOverride*/ 0);
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::RequestJoinToken(int32 SignInNumber, const FString& SessionId,
	TFunction<void(TFlockResult<FFlockMultiplayerSessionJoinToken>)> OnComplete, TFunction<bool(const FFlockError&)> IsExpectedFailure)
{
	return PostAs<FFlockMultiplayerSessionJoinToken>(SignInNumber, TEXT("Request join token"), /*bIdempotent*/ true,
		Url(FlockEndpoints::SessionJoinToken(SessionId)), TEXT("{}"), MoveTemp(OnComplete), MoveTemp(IsExpectedFailure));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::VerifyJoinToken(int32 SignInNumber, const FString& SessionId, const FString& Token,
	TFunction<void(TFlockResult<FFlockVerifiedJoinToken>)> OnComplete)
{
	return PostAs<FFlockVerifiedJoinToken>(SignInNumber, TEXT("Verify join token"), /*bIdempotent*/ true,
		Url(FlockEndpoints::SessionVerifyJoinToken(SessionId)), FFlockCommandData().Set(TEXT("token"), Token).ToJsonString(),
		MoveTemp(OnComplete),
		// Flock's verdict on a token someone sent the host, which the host's check turns into that player's refusal: an answer,
		// not a failure of this device's (a stranger's made-up tokens would otherwise fill the host's log with errors).
		[](const FFlockError& Failure) { return Failure.ErrorCode == EFlockErrorCode::MultiplayerInvalidJoinToken; });
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::ReadStunServers(int32 SignInNumber,
	TFunction<void(TFlockResult<FFlockStunServerList>)> OnComplete)
{
	return PostAs<FFlockStunServerList>(SignInNumber, TEXT("Read the servers to connect through"), /*bIdempotent*/ true,
		Url(FlockEndpoints::RelayCredentials), TEXT("{}"), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockMultiplayerSessionRequests::RelayLogins(int32 SignInNumber, const FString& SessionId,
	TFunction<void(TFlockResult<FFlockRelayLoginList>)> OnComplete)
{
	return PostAs<FFlockRelayLoginList>(SignInNumber, TEXT("Request relay logins"), /*bIdempotent*/ true,
		Url(FlockEndpoints::RelayCredentials), FFlockCommandData().Set(TEXT("session_id"), SessionId).ToJsonString(), MoveTemp(OnComplete));
}
