// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Multiplayer/FlockMultiplayerSession.h"
#include "Auth/FlockAuthSession.h"
#include "Http/FlockJsonUtils.h"
#include "Multiplayer/FlockMultiplayerSessions.h"

namespace
{
	/** A third of the shorter of the server's default timeouts (60 s host, 90 s seat), for an answer that names no interval. */
	constexpr double SessionHeartbeatWhenNoneIsGiven = 20.0;
}

FString UFlockMultiplayerSession::GetEndReason() const
{
	if (!EndReasonSet.IsEmpty())
	{
		return EndReasonSet;
	}
	// A sign-in that ended reads as signed out at once; the session's end is raised on the next frame.
	const TSharedPtr<FFlockAuthSession> Pinned = AuthSession.Pin();
	if (!Pinned.IsValid() || Pinned->GetSignInNumber() != SignInNumber)
	{
		return FlockMultiplayerSessionEndReasons::SignedOut;
	}
	return FString();
}

FFlockRequestHandle UFlockMultiplayerSession::Leave(FFlockOnMultiplayerSession OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->Leave(this, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<UFlockMultiplayerSession*>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::End(FFlockOnMultiplayerSession OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->End(this, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<UFlockMultiplayerSession*>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::MakeHost(const FString& NewHostPlayerId, FFlockOnMultiplayerSession OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->MakeHost(this, NewHostPlayerId, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<UFlockMultiplayerSession*>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::Update(const FFlockMultiplayerSessionSettings& Settings, FFlockOnMultiplayerSession OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->Update(this, Settings, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<UFlockMultiplayerSession*>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::Kick(const FString& RemovedPlayerId, FFlockOnMultiplayerSession OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->Kick(this, RemovedPlayerId, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<UFlockMultiplayerSession*>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::NewJoinCode(FFlockOnMultiplayerSession OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->NewJoinCode(this, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<UFlockMultiplayerSession*>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::FindReplacementPlayers(int32 TimeLimitSeconds, FFlockOnMultiplayerSession OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->FindReplacementPlayers(this, TimeLimitSeconds, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<UFlockMultiplayerSession*>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::StopFindingReplacementPlayers(FFlockOnMultiplayerSession OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->StopFindingReplacementPlayers(this, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<UFlockMultiplayerSession*>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::PublishConnection(const FString& ConnectionMode, const FFlockCommandData& Values,
	FFlockOnMultiplayerSession OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->PublishConnection(this, ConnectionMode, Values, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<UFlockMultiplayerSession*>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::RequestJoinToken(TFunction<void(TFlockResult<FFlockMultiplayerSessionJoinToken>)> OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->RequestJoinToken(this, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<FFlockMultiplayerSessionJoinToken>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::VerifyJoinToken(const FString& Token, TFunction<void(TFlockResult<FString>)> OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->VerifyJoinToken(this, Token, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<FString>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::PublishDirectConnection(int32 Port, FFlockOnMultiplayerSession OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->PublishDirectConnection(this, Port, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<UFlockMultiplayerSession*>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::WaitForConnection(float TimeoutSeconds, FFlockOnMultiplayerSession OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->WaitForConnection(this, TimeoutSeconds, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<UFlockMultiplayerSession*>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::FindDirectAddress(TFunction<void(TFlockResult<FFlockDirectAddress>)> OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->FindDirectAddress(this, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<FFlockDirectAddress>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FFlockRequestHandle UFlockMultiplayerSession::TravelToSession(UObject* WorldContextObject, const FFlockTravelToSessionOptions& Options,
	TFunction<void(TFlockResult<FFlockTravelToSessionResult>)> OnComplete)
{
	if (const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin())
	{
		return Pinned->TravelToSession(this, WorldContextObject, Options, MoveTemp(OnComplete));
	}
	if (OnComplete)
	{
		OnComplete(TFlockResult<FFlockTravelToSessionResult>::Fail(RefusedWithoutOwner()));
	}
	return FFlockRequestHandle();
}

FString UFlockMultiplayerSession::PlayerForConnection(const APlayerController* PlayerController) const
{
	const TSharedPtr<FFlockMultiplayerSessions> Pinned = Owner.Pin();
	const FFlockJoinChecksOnHost* Checks = Pinned.IsValid() ? Pinned->FindJoinChecks() : nullptr;
	return Checks != nullptr ? Checks->PlayerFor(this, PlayerController) : FString();
}

void UFlockMultiplayerSession::Begin(const TWeakPtr<FFlockMultiplayerSessions>& InOwner, const TSharedRef<FFlockAuthSession>& InSession,
	int32 InSignInNumber, const FString& InPlayerId, const FFlockMultiplayerSessionReading& Reading)
{
	Owner = InOwner;
	AuthSession = InSession;
	SignInNumber = InSignInNumber;
	PlayerId = InPlayerId;
	Id = Reading.Id;
	CopyFrom(Reading);
}

FFlockMultiplayerSessionChanges UFlockMultiplayerSession::TakeReading(const FFlockMultiplayerSessionReading& Reading)
{
	const TArray<FFlockMultiplayerSessionPlayer> Seated = Reading.SeatedPlayers();
	bool bPlayersChanged = Players.Num() != Seated.Num();
	for (int32 Index = 0; !bPlayersChanged && Index < Seated.Num(); ++Index)
	{
		bPlayersChanged = !Players[Index].PlayerId.Equals(Seated[Index].PlayerId, ESearchCase::CaseSensitive) || Players[Index].Team != Seated[Index].Team;
	}
	const bool bHostChanged = Reading.HostEpoch != HostEpoch || !Reading.HostPlayerId.Equals(HostPlayerId, ESearchCase::CaseSensitive);
	const bool bConnectionEpochMoved = Reading.ConnectionEpoch != ConnectionEpoch;
	const bool bHadConnection = bHasConnection;
	const bool bSettingsChanged = Reading.bPublic != bPublic || Reading.bOpenToNewPlayers != bOpenToNewPlayers || Reading.MaxPlayers != MaxPlayers
		|| !Reading.Mode.Equals(Mode, ESearchCase::CaseSensitive) || !Reading.Map.Equals(Map, ESearchCase::CaseSensitive)
		|| !Reading.JoinCode.Equals(JoinCode, ESearchCase::CaseSensitive)
		|| !FFlockJsonUtils::HoldTheSame(Reading.Data.ToJsonString(), Data.ToJsonString());
	const bool bReplacementSearchChanged = Reading.bHasReplacementSearch != bHasReplacementSearch || !Reading.ReplacementSearch.IsTheSameAs(ReplacementSearch);
	CopyFrom(Reading);
	// A publish moves the epoch; hosting moving on clears the address without moving it.
	const bool bConnectionChanged = bConnectionEpochMoved || bHadConnection != bHasConnection;

	FFlockMultiplayerSessionChanges Changes;
	Changes.bPlayers = bPlayersChanged;
	Changes.bHost = bHostChanged;
	Changes.bConnection = bConnectionChanged;
	Changes.bSettings = bSettingsChanged;
	Changes.bReplacementSearch = bReplacementSearchChanged;
	return Changes;
}

void UFlockMultiplayerSession::RaiseChanges(const FFlockMultiplayerSessionChanges& Changes)
{
	if (Changes.bPlayers)
	{
		OnPlayersChanged.Broadcast();
	}
	// A handler may sign out or leave: nothing more is told of a session that is over.
	if (Changes.bHost && !HasEnded())
	{
		OnHostChanged.Broadcast();
	}
	if (Changes.bConnection && !HasEnded())
	{
		OnConnectionChanged.Broadcast();
	}
	if (Changes.bSettings && !HasEnded())
	{
		OnSettingsChanged.Broadcast();
	}
	if (Changes.bReplacementSearch && !HasEnded())
	{
		OnReplacementSearchChanged.Broadcast();
	}
}

void UFlockMultiplayerSession::MarkEnded(const FString& Reason, bool bRaise)
{
	EndReasonSet = Reason;
	if (bRaise)
	{
		OnEnded.Broadcast(Reason);
	}
}

void UFlockMultiplayerSession::CopyFrom(const FFlockMultiplayerSessionReading& Reading)
{
	JoinCode = Reading.JoinCode;
	HostPlayerId = Reading.HostPlayerId;
	HostEpoch = Reading.HostEpoch;
	MaxPlayers = Reading.MaxPlayers;
	bPublic = Reading.bPublic;
	bOpenToNewPlayers = Reading.bOpenToNewPlayers;
	Mode = Reading.Mode;
	Map = Reading.Map;
	Data = Reading.Data;
	Players = Reading.SeatedPlayers();
	bHasReplacementSearch = Reading.bHasReplacementSearch;
	ReplacementSearch = Reading.ReplacementSearch;
	ConnectionEpoch = Reading.ConnectionEpoch;
	HeartbeatIntervalSeconds = Reading.HeartbeatIntervalSeconds > 0 ? static_cast<double>(Reading.HeartbeatIntervalSeconds)
		: SessionHeartbeatWhenNoneIsGiven;
	// The server blanks the address for a player without a seat, and sends none before the host first publishes.
	bHasConnection = Reading.bHasConnection;
	Connection = Reading.bHasConnection ? Reading.Connection : FFlockMultiplayerSessionConnection();
	// The host reads every seated player's relay address, a player its own; a seat that ended names none.
	SeatsOnTheRelay = Reading.Seats.FilterByPredicate([](const FFlockMultiplayerSessionSeat& Seat)
	{
		return !Seat.RelayAddress.IsEmpty() && Seat.Status.Equals(FlockMultiplayerSessionWireValues::SeatJoined, ESearchCase::CaseSensitive);
	});
}

const FFlockMultiplayerSessionSeat* UFlockMultiplayerSession::SeatOf(const FString& Player) const
{
	return SeatsOnTheRelay.FindByPredicate([&Player](const FFlockMultiplayerSessionSeat& Seat)
	{
		return Seat.PlayerId.Equals(Player, ESearchCase::CaseSensitive);
	});
}

FFlockError UFlockMultiplayerSession::RefusedWithoutOwner()
{
	return FFlockError::MakeWithFix(EFlockErrorType::Validation, TEXT("This session has ended (signed_out): Flock has shut down"), TEXT("Initialize Flock again and sign the player in, then host or join a session."));
}
