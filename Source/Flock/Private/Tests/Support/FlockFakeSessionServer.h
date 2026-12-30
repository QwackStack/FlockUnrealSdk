// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "GenericPlatform/GenericPlatformHttp.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Http/FlockHttpAdapter.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Tests/Support/FlockFakePartyServer.h"

/**
 * The multiplayer session routes as the backend answers them, measured against it
 * (Libraries/Unreal/multiplayer-sessions/probe_session_rules.py and probe_backend_fixes.py): every route answers the whole
 * session with the heartbeat interval and every seat in seniority order (a player seated again keeps one row, now the least
 * senior), each seat carrying its own connection fields; a player holds one seat a game, so hosting or joining gives the old
 * one up; the host leaving hands hosting to the longest seated or closes the session as host_left; a change of host clears
 * the address, reopens the session and moves host_epoch but not connection_epoch; a publish always moves connection_epoch; a
 * session keeps to its host's Game Version unless told otherwise; the address is blanked for a reader without a seat; a
 * player who never sat in a session reads 404 session_not_found, and so do the host-only and token routes for a player
 * without a seat; only leave answers not_a_participant. The requester is the JWT's subject. Include only from guarded test files.
 */
class FFlockFakeSessionServer : public IFlockHttpAdapter
{
public:
	enum class ERoute : uint8 { Host, Join, Current, Heartbeat, Read, Leave, End, MakeHost, Publish, PublishSeat, JoinToken, Verify, RelayCredentials,
		Browse, QuickJoin, JoinById, Update, Kick, NewJoinCode, FindReplacements, StopReplacements, Other };

	struct FSeat
	{
		FString PlayerId;
		FString Status = TEXT("joined");
		/** How the player said to reach it for its seat (participants/me/connection-info); the host and the player read it. */
		TSharedRef<FJsonObject> Connection = MakeShared<FJsonObject>();
		int32 ConnectionEpoch = 0;
		/** 0 for none, as the server's null. */
		int32 Team = 0;
	};

	struct FSession
	{
		FString Id;
		FString Code;
		FString Status = TEXT("open");
		FString EndedReason;
		FString HostId;
		int32 HostEpoch = 1;
		int32 MaxPlayers = 8;
		TSharedRef<FJsonObject> Connection = MakeShared<FJsonObject>();
		int32 ConnectionEpoch = 0;
		TSharedRef<FJsonObject> Data = MakeShared<FJsonObject>();
		FString GameVersion = GameBuild;
		bool bSameVersionOnly = true;
		bool bPublic = false;
		bool bJoinable = true;
		FString Mode;
		FString Map;
		/** Set for a session a match made. */
		FString MatchId;
		/** How many players its queue matches, and its newest search for replacements ("" for none). */
		int32 MatchPlayers = 0;
		FString Replacements;
		int32 ReplacementsSeated = 0;
		TArray<FSeat> Seats;

		bool IsLive() const { return Status != TEXT("ended"); }

		bool IsSeated(const FString& PlayerId) const
		{
			return Seats.ContainsByPredicate([&](const FSeat& Seat)
			{
				return Seat.PlayerId.Equals(PlayerId, ESearchCase::CaseSensitive) && Seat.Status == TEXT("joined");
			});
		}

		bool EverSeated(const FString& PlayerId) const
		{
			return Seats.ContainsByPredicate([&](const FSeat& Seat) { return Seat.PlayerId.Equals(PlayerId, ESearchCase::CaseSensitive); });
		}

		TArray<FString> Seated() const
		{
			TArray<FString> Players;
			for (const FSeat& Seat : Seats)
			{
				if (Seat.Status == TEXT("joined"))
				{
					Players.Add(Seat.PlayerId);
				}
			}
			return Players;
		}
	};
	using FSessionRef = TSharedRef<FSession>;

	/** The Game Version the test client sends; other players are on it unless a test says otherwise. */
	static constexpr const TCHAR* GameBuild = TEXT("ver-1");

	/** The members of the party PartyId when PlayerId leads it, none otherwise; the matchmaking fake sets it, which holds the parties. */
	TFunction<TArray<FString>(const FString& PartyId, const FString& PlayerId)> PartyLedBy;

	/** What every session answer says about heartbeats; unset leaves the interval out, as a server from before it did. */
	TOptional<int32> HeartbeatSeconds = 20;

	/**
	 * The STUN servers the relay route lists, answered as the backend does with no session (measured: one entry of "stun:" urls,
	 * no login, ttl 600, relay_paused false; Libraries/Unreal/multiplayer-connecting/wire/relay.no_session.json).
	 */
	TArray<FString> StunUrls;

	/**
	 * The relay servers a seat's logins list, as the backend answers a session_id the player is seated in (measured 2026-10-17:
	 * one entry holding the server's udp and tcp urls and a login "<expiry>:<game>:<player>", then the STUN entry;
	 * Libraries/Unreal/multiplayer-relay/results/relay-rules.txt). Empty lists STUN alone, as for a game with the relay off.
	 */
	TArray<FString> RelayUrls;
	/** The password every relay login carries; the fake relay checks the same one. */
	FString RelayPassword = TEXT("minted-for-the-test");
	/** The studio's relay is paused: STUN alone, relay_paused true. */
	bool bRelayPaused = false;

	TArray<FSessionRef> Sessions;
	TArray<FFlockHttpRequest> Requests;

	/** Holds the next request of Route; it is answered (as when it arrived) by Release, or as cancelled by a cancel. */
	TSharedRef<FFlockFakePartyServer::FHeld> HoldNext(ERoute Route)
	{
		const TSharedRef<FFlockFakePartyServer::FHeld> Held = MakeShared<FFlockFakePartyServer::FHeld>();
		HoldQueue.FindOrAdd(Route).Add(Held);
		return Held;
	}

	/** Answers the next request of Route with Response instead of serving it; the server's state does not change. */
	void AnswerNext(ERoute Route, const FFlockHttpResponse& Response) { AnswerQueue.FindOrAdd(Route).Add(Response); }

	int32 Count(ERoute Route) const
	{
		int32 Found = 0;
		for (const FFlockHttpRequest& Request : Requests)
		{
			Found += RouteOf(Request) == Route ? 1 : 0;
		}
		return Found;
	}

	/** The player each request of Route went out as, in order. */
	TArray<FString> PlayersOf(ERoute Route) const
	{
		TArray<FString> Players;
		for (const FFlockHttpRequest& Request : Requests)
		{
			if (RouteOf(Request) == Route)
			{
				Players.Add(FFlockFakePartyServer::PlayerOf(Request));
			}
		}
		return Players;
	}

	/** The requests of Route, in order. */
	TArray<FFlockHttpRequest> RequestsTo(ERoute Route) const
	{
		return Requests.FilterByPredicate([&](const FFlockHttpRequest& Request) { return RouteOf(Request) == Route; });
	}

	TSharedPtr<FSession> ById(const FString& SessionId) const
	{
		const FSessionRef* Found = Sessions.FindByPredicate([&](const FSessionRef& Session) { return Session->Id.Equals(SessionId, ESearchCase::CaseSensitive); });
		return Found != nullptr ? TSharedPtr<FSession>(*Found) : TSharedPtr<FSession>();
	}

	// ---- what other players (or this player on another device, or the server's own sweep) do ----

	FSessionRef HostedBy(const FString& PlayerId, int32 MaxPlayers = 8)
	{
		ReleaseSeatsOf(PlayerId);
		++SessionsMade;
		const FSessionRef Session = MakeShared<FSession>();
		Session->Id = FString::Printf(TEXT("01SESSION%017d"), SessionsMade);
		Session->Code = FString::Printf(TEXT("S%05d"), SessionsMade + 10000);
		Session->HostId = PlayerId;
		Session->MaxPlayers = MaxPlayers;
		Session->Seats.Add(FSeat{ PlayerId });
		Sessions.Add(Session);
		return Session;
	}

	/** The session a match makes: every matched player seated in order, the first hosting, and each one's other seat given up. */
	FSessionRef SeatedByMatch(const TArray<FString>& PlayerIds, const FString& GameVersion = GameBuild)
	{
		for (const FString& PlayerId : PlayerIds)
		{
			ReleaseSeatsOf(PlayerId);
		}
		++SessionsMade;
		const FSessionRef Session = MakeShared<FSession>();
		Session->Id = FString::Printf(TEXT("01SESSION%017d"), SessionsMade);
		Session->Code = FString::Printf(TEXT("S%05d"), SessionsMade + 10000);
		Session->HostId = PlayerIds.Num() > 0 ? PlayerIds[0] : FString();
		Session->MaxPlayers = FMath::Max(8, PlayerIds.Num());
		Session->MatchPlayers = PlayerIds.Num();
		Session->GameVersion = GameVersion;
		Session->MatchId = FString::Printf(TEXT("01MATCHOF%017d"), SessionsMade);
		for (const FString& PlayerId : PlayerIds)
		{
			Session->Seats.Add(FSeat{ PlayerId });
		}
		Sessions.Add(Session);
		return Session;
	}

	/** A player seated again keeps one row, now the least senior, as the backend resets the old row. */
	void Joins(const FSessionRef& Session, const FString& PlayerId)
	{
		ReleaseSeatsOf(PlayerId);
		Session->Seats.RemoveAll([&](const FSeat& Seat) { return Seat.PlayerId.Equals(PlayerId, ESearchCase::CaseSensitive); });
		Session->Seats.Add(FSeat{ PlayerId });
	}

	/** The matchmaking engine seats a searching player on a team; the search is filled with the last free seat. */
	void SeatsReplacement(const FSessionRef& Session, const FString& PlayerId, int32 Team)
	{
		Joins(Session, PlayerId);
		Session->Seats.Last().Team = Team;
		++Session->ReplacementsSeated;
		if (Session->Seated().Num() >= Session->MatchPlayers)
		{
			Session->Replacements = TEXT("filled");
		}
	}

	void Leaves(const FSessionRef& Session, const FString& PlayerId) { GivesUp(*Session, PlayerId, TEXT("left")); }

	/** The server's sweep after it stopped hearing from the player. */
	void Drops(const FSessionRef& Session, const FString& PlayerId) { GivesUp(*Session, PlayerId, TEXT("dropped")); }

	/** The host removes the player: every route of a seat refuses them from then on with multiplayer.kicked; the session is still theirs to read. */
	void Kicks(const FSessionRef& Session, const FString& PlayerId) { GivesUp(*Session, PlayerId, TEXT("kicked")); }

	void Ends(const FSessionRef& Session, const FString& Reason = TEXT("ended_by_host")) { Close(*Session, Reason); }

	void Publishes(const FSessionRef& Session, const TSharedRef<FJsonObject>& Connection)
	{
		Session->Connection = Connection;
		++Session->ConnectionEpoch;
		Session->Status = TEXT("active");
	}

	void MakesHost(const FSessionRef& Session, const FString& PlayerId) { HandOver(*Session, PlayerId); }

	/**
	 * PlayerId says for its seat that it is at RelayAddress on the relay, as a relayed player's game does before connecting, and with
	 * bReadsBridgeMessages that its bridge reads the bridges' messages, as this version's does.
	 */
	void SeatSaysRelayAddress(const FSessionRef& Session, const FString& PlayerId, const FString& RelayAddress, bool bReadsBridgeMessages = false)
	{
		for (FSeat& Seat : Session->Seats)
		{
			if (Seat.PlayerId.Equals(PlayerId, ESearchCase::CaseSensitive) && Seat.Status == TEXT("joined"))
			{
				Seat.Connection = MakeShared<FJsonObject>();
				Seat.Connection->SetStringField(TEXT("mode"), TEXT("relay"));
				Seat.Connection->SetStringField(TEXT("relay_address"), RelayAddress);
				if (bReadsBridgeMessages)
				{
					Seat.Connection->SetNumberField(TEXT("bridge_messages"), 1);
				}
				++Seat.ConnectionEpoch;
			}
		}
	}

	/**
	 * A join token for PlayerId in Session, as the server mints one for a seated player. Each is kept as minted, as the backend's
	 * signature binds it to its session and player, so another session's token and an expired one are told apart from a good one.
	 */
	FString MintsJoinToken(const FSessionRef& Session, const FString& PlayerId)
	{
		const FString Token = FString::Printf(TEXT("token-%s-%s-%d"), *Session->Id, *PlayerId, JoinTokens.Num() + 1);
		JoinTokens.Add(Token, FMintedJoinToken{ Session->Id, PlayerId, false });
		return Token;
	}

	/** Every token minted so far is past its 60 s. */
	void ExpireJoinTokens()
	{
		for (TPair<FString, FMintedJoinToken>& Minted : JoinTokens)
		{
			Minted.Value.bExpired = true;
		}
	}

	static FFlockHttpResponse Refused(int32 Status, const FString& Code) { return FFlockFakePartyServer::Refused(Status, Code); }

	static ERoute RouteOf(const FFlockHttpRequest& Request)
	{
		FString Path;
		if (!Request.Url.Split(TEXT("/v1/"), nullptr, &Path))
		{
			return ERoute::Other;
		}
		Path.Split(TEXT("?"), &Path, nullptr);
		if (Path == TEXT("multiplayer/relay-credentials"))
		{
			return Request.Method == TEXT("POST") ? ERoute::RelayCredentials : ERoute::Other;
		}
		const FString Prefix = TEXT("multiplayer/sessions");
		if (!Path.StartsWith(Prefix, ESearchCase::CaseSensitive))
		{
			return ERoute::Other;
		}
		if (Path == Prefix)
		{
			return Request.Method == TEXT("POST") ? ERoute::Host : Request.Method == TEXT("GET") ? ERoute::Browse : ERoute::Other;
		}
		if (Path == Prefix + TEXT("/join"))
		{
			return ERoute::Join;
		}
		if (Path == Prefix + TEXT("/quick-join"))
		{
			return ERoute::QuickJoin;
		}
		if (Path == Prefix + TEXT("/current"))
		{
			return ERoute::Current;
		}
		if (Path.EndsWith(TEXT("/participants/me/connection-info"), ESearchCase::CaseSensitive))
		{
			return ERoute::PublishSeat;
		}
		if (Path.EndsWith(TEXT("/backfill"), ESearchCase::CaseSensitive))
		{
			return Request.Method == TEXT("DELETE") ? ERoute::StopReplacements : ERoute::FindReplacements;
		}
		const TCHAR* Endings[] = { TEXT("/heartbeat"), TEXT("/leave"), TEXT("/end"), TEXT("/host"), TEXT("/connection-info"),
			TEXT("/join-token"), TEXT("/verify-join-token"), TEXT("/join"), TEXT("/kick"), TEXT("/join-code") };
		const ERoute Routes[] = { ERoute::Heartbeat, ERoute::Leave, ERoute::End, ERoute::MakeHost, ERoute::Publish, ERoute::JoinToken,
			ERoute::Verify, ERoute::JoinById, ERoute::Kick, ERoute::NewJoinCode };
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Endings); ++Index)
		{
			if (Path.EndsWith(Endings[Index], ESearchCase::CaseSensitive))
			{
				return Routes[Index];
			}
		}
		return Request.Method == TEXT("GET") ? ERoute::Read : Request.Method == TEXT("PATCH") ? ERoute::Update : ERoute::Other;
	}

	virtual FFlockRequestHandle SendAsync(const FFlockHttpRequest& Request, TFunction<void(FFlockHttpResponse)> OnComplete) override
	{
		Requests.Add(Request);
		const ERoute Route = RouteOf(Request);
		FFlockHttpResponse Response;
		TArray<FFlockHttpResponse>* Answers = AnswerQueue.Find(Route);
		if (Answers != nullptr && Answers->Num() > 0)
		{
			Response = (*Answers)[0];
			Answers->RemoveAt(0);
		}
		else
		{
			Response = Serve(Route, Request);
		}

		TArray<TSharedRef<FFlockFakePartyServer::FHeld>>* Holds = HoldQueue.Find(Route);
		if (Holds != nullptr && Holds->Num() > 0)
		{
			const TSharedRef<FFlockFakePartyServer::FHeld> Held = (*Holds)[0];
			Holds->RemoveAt(0);
			Held->bArrived = true;
			Held->OnComplete = OnComplete;
			Held->Response = Response;
			// A cancel answers a held request at once, as the engine's HTTP module does.
			const TSharedRef<FFlockCancelToken> Token = MakeShared<FFlockCancelToken>();
			const TWeakPtr<FFlockFakePartyServer::FHeld> WeakHeld = Held;
			Token->Canceller = [WeakHeld]()
			{
				const TSharedPtr<FFlockFakePartyServer::FHeld> Pinned = WeakHeld.Pin();
				if (Pinned.IsValid() && !Pinned->bDelivered)
				{
					Pinned->bDelivered = true;
					FFlockHttpResponse Cancelled;
					Cancelled.Result = EFlockHttpResult::Cancelled;
					Pinned->OnComplete(Cancelled);
				}
			};
			return FFlockRequestHandle(Token);
		}
		if (OnComplete)
		{
			OnComplete(Response);
		}
		return FFlockRequestHandle();
	}

private:
	TMap<ERoute, TArray<TSharedRef<FFlockFakePartyServer::FHeld>>> HoldQueue;
	TMap<ERoute, TArray<FFlockHttpResponse>> AnswerQueue;
	int32 SessionsMade = 0;
	int32 CodesMade = 0;

	struct FMintedJoinToken
	{
		FString SessionId;
		FString PlayerId;
		bool bExpired = false;
	};
	TMap<FString, FMintedJoinToken> JoinTokens;

	/** Every change of host: the old host's address is cleared and the session is open again until the new host publishes. */
	static void HandOver(FSession& Session, const FString& PlayerId)
	{
		Session.HostId = PlayerId;
		++Session.HostEpoch;
		Session.Connection = MakeShared<FJsonObject>();
		Session.Status = TEXT("open");
	}

	static void Close(FSession& Session, const FString& Reason)
	{
		Session.Status = TEXT("ended");
		Session.EndedReason = Reason;
		for (FSeat& Seat : Session.Seats)
		{
			if (Seat.Status == TEXT("joined"))
			{
				Seat.Status = TEXT("left");
				Seat.Connection = MakeShared<FJsonObject>();
			}
		}
	}

	/** A seat given up: the host's is handed to the longest seated of the others, and a session nobody is left in closes. */
	static void GivesUp(FSession& Session, const FString& PlayerId, const FString& How)
	{
		FSeat* Seat = Session.Seats.FindByPredicate([&](const FSeat& Each)
		{
			return Each.PlayerId.Equals(PlayerId, ESearchCase::CaseSensitive) && Each.Status == TEXT("joined");
		});
		if (Seat == nullptr)
		{
			return;
		}
		Seat->Status = How;
		// A seat's own descriptor is cleared when the seat ends (read in the backend's publish_seat_connection_info_).
		Seat->Connection = MakeShared<FJsonObject>();
		const TArray<FString> Left = Session.Seated();
		if (Session.HostId.Equals(PlayerId, ESearchCase::CaseSensitive))
		{
			if (Left.Num() == 0)
			{
				Close(Session, TEXT("host_left"));
				return;
			}
			HandOver(Session, Left[0]);
		}
		else if (Left.Num() == 0)
		{
			Close(Session, TEXT("empty"));
		}
	}

	void ReleaseSeatsOf(const FString& PlayerId)
	{
		for (const FSessionRef& Session : Sessions)
		{
			if (Session->IsLive() && Session->IsSeated(PlayerId))
			{
				GivesUp(*Session, PlayerId, TEXT("left"));
			}
		}
	}

	static FFlockHttpResponse Enveloped(const TSharedRef<FJsonObject>& Result)
	{
		const TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
		const TSharedRef<FJsonObject> Error = MakeShared<FJsonObject>();
		Error->SetField(TEXT("code"), MakeShared<FJsonValueNull>());
		const TSharedRef<FJsonObject> Response = MakeShared<FJsonObject>();
		Response->SetField(TEXT("message"), MakeShared<FJsonValueNull>());
		Response->SetField(TEXT("code"), MakeShared<FJsonValueNull>());
		Body->SetObjectField(TEXT("error"), Error);
		Body->SetObjectField(TEXT("response"), Response);
		Body->SetObjectField(TEXT("result"), Result);
		return FFlockFakePartyServer::Answer(200, Body);
	}

	static void SetTextOrNull(const TSharedRef<FJsonObject>& Object, const TCHAR* Key, const FString& Value)
	{
		if (Value.IsEmpty())
		{
			Object->SetField(Key, MakeShared<FJsonValueNull>());
		}
		else
		{
			Object->SetStringField(Key, Value);
		}
	}

	/** The settings a host, quick join or update body gives; a null or blank mode or map clears it. */
	static void TakeSettings(FSession& Session, const TSharedPtr<FJsonObject>& Body)
	{
		if (!Body.IsValid())
		{
			return;
		}
		FString Visibility;
		if (Body->TryGetStringField(TEXT("visibility"), Visibility))
		{
			Session.bPublic = Visibility == TEXT("public");
		}
		Body->TryGetBoolField(TEXT("joinable"), Session.bJoinable);
		if (Body->HasField(TEXT("mode")))
		{
			Session.Mode.Reset();
			Body->TryGetStringField(TEXT("mode"), Session.Mode);
		}
		if (Body->HasField(TEXT("map")))
		{
			Session.Map.Reset();
			Body->TryGetStringField(TEXT("map"), Session.Map);
		}
		Body->TryGetNumberField(TEXT("max_players"), Session.MaxPlayers);
		const TSharedPtr<FJsonObject>* Data = nullptr;
		if (Body->TryGetObjectField(TEXT("data"), Data) && Data != nullptr)
		{
			Session.Data = (*Data).ToSharedRef();
		}
	}

	/** A seat asked for in a session the player may find: the rules every way of joining shares. */
	FFlockHttpResponse TakesSeat(const FSessionRef& Target, const FString& Player, const FFlockHttpRequest& Request)
	{
		if (Target->IsSeated(Player))
		{
			return Enveloped(Describe(*Target, Player));
		}
		if (Target->Seats.ContainsByPredicate([&](const FSeat& Seat) { return Seat.PlayerId.Equals(Player, ESearchCase::CaseSensitive) && Seat.Status == TEXT("kicked"); }))
		{
			return Refused(403, TEXT("multiplayer.kicked"));
		}
		if (!Target->bJoinable)
		{
			return Refused(409, TEXT("multiplayer.session_closed"));
		}
		if (Target->bSameVersionOnly && !Target->GameVersion.Equals(VersionOf(Request), ESearchCase::CaseSensitive))
		{
			return Refused(409, TEXT("multiplayer.version_mismatch"));
		}
		if (Target->Seated().Num() >= Target->MaxPlayers)
		{
			return Refused(409, TEXT("multiplayer.session_full"));
		}
		Joins(Target, Player);
		return Enveloped(Describe(*Target, Player));
	}

	/** The public sessions a player on this build can join, newest first, whose mode and map are those given ("" any). */
	TArray<FSessionRef> Joinable(const FString& Mode, const FString& Map, const FString& GameVersion) const
	{
		TArray<FSessionRef> Found;
		for (int32 Index = Sessions.Num() - 1; Index >= 0; --Index)
		{
			const FSessionRef& Each = Sessions[Index];
			if (Each->IsLive() && Each->bPublic && Each->bJoinable && Each->Seated().Num() < Each->MaxPlayers
				&& (!Each->bSameVersionOnly || Each->GameVersion.Equals(GameVersion, ESearchCase::CaseSensitive))
				&& (Mode.IsEmpty() || Each->Mode.Equals(Mode, ESearchCase::CaseSensitive)) && (Map.IsEmpty() || Each->Map.Equals(Map, ESearchCase::CaseSensitive)))
			{
				Found.Add(Each);
			}
		}
		return Found;
	}

	static FString QueryValue(const FString& Url, const FString& Name)
	{
		FString Query;
		Url.Split(TEXT("?"), nullptr, &Query);
		TArray<FString> Pairs;
		Query.ParseIntoArray(Pairs, TEXT("&"));
		for (const FString& Pair : Pairs)
		{
			FString Key, Value;
			if (Pair.Split(TEXT("="), &Key, &Value) && Key == Name)
			{
				return FGenericPlatformHttp::UrlDecode(Value);
			}
		}
		return FString();
	}

	/** The page at the root, not enveloped, each row the short form of a session. */
	FFlockHttpResponse BrowseAnswer(const FFlockHttpRequest& Request) const
	{
		const int32 Page = FCString::Atoi(*QueryValue(Request.Url, TEXT("page")));
		const int32 Limit = FCString::Atoi(*QueryValue(Request.Url, TEXT("limit")));
		if (Page < 1 || Limit < 1 || Limit > 50)
		{
			return Refused(422, TEXT("request.validation_failed"));
		}
		const TArray<FSessionRef> Found = Joinable(QueryValue(Request.Url, TEXT("mode")), QueryValue(Request.Url, TEXT("map")), VersionOf(Request));
		TArray<TSharedPtr<FJsonValue>> Items;
		for (int32 Index = (Page - 1) * Limit; Index < FMath::Min(Page * Limit, Found.Num()); ++Index)
		{
			const FSession& Session = *Found[Index];
			const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("id"), Session.Id);
			Row->SetStringField(TEXT("status"), Session.Status);
			Row->SetStringField(TEXT("host_player_id"), Session.HostId);
			Row->SetNumberField(TEXT("max_players"), Session.MaxPlayers);
			Row->SetNumberField(TEXT("seated_count"), Session.Seated().Num());
			Row->SetNumberField(TEXT("free_seats"), Session.MaxPlayers - Session.Seated().Num());
			SetTextOrNull(Row, TEXT("mode"), Session.Mode);
			SetTextOrNull(Row, TEXT("map"), Session.Map);
			Row->SetObjectField(TEXT("data"), Session.Data);
			Row->SetStringField(TEXT("game_version_id"), Session.GameVersion);
			Row->SetBoolField(TEXT("same_version_only"), Session.bSameVersionOnly);
			Row->SetStringField(TEXT("visibility"), TEXT("public"));
			Row->SetBoolField(TEXT("joinable"), true);
			Items.Add(MakeShared<FJsonValueObject>(Row));
		}
		const TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
		Body->SetArrayField(TEXT("items"), Items);
		Body->SetNumberField(TEXT("total"), Found.Num());
		Body->SetNumberField(TEXT("page"), Page);
		Body->SetNumberField(TEXT("limit"), Limit);
		return FFlockFakePartyServer::Answer(200, Body);
	}

	/** Every route answers the whole session; the address is blanked for a reader without a seat, as the backend does. */
	TSharedRef<FJsonObject> Describe(const FSession& Session, const FString& Reader) const
	{
		const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TEXT("id"), Session.Id);
		Object->SetStringField(TEXT("game_id"), TEXT("01KVCSANMD9V0CRW85ADE1WJA1"));
		SetTextOrNull(Object, TEXT("match_id"), Session.MatchId);
		Object->SetStringField(TEXT("status"), Session.Status);
		if (Session.EndedReason.IsEmpty())
		{
			Object->SetField(TEXT("ended_reason"), MakeShared<FJsonValueNull>());
		}
		else
		{
			Object->SetStringField(TEXT("ended_reason"), Session.EndedReason);
		}
		Object->SetStringField(TEXT("host_player_id"), Session.HostId);
		Object->SetNumberField(TEXT("host_epoch"), Session.HostEpoch);
		// A private session's code is the host's to give out: everyone else reads null.
		SetTextOrNull(Object, TEXT("join_code"), Session.bPublic || Session.HostId.Equals(Reader, ESearchCase::CaseSensitive) ? Session.Code : FString());
		Object->SetStringField(TEXT("visibility"), Session.bPublic ? TEXT("public") : TEXT("private"));
		Object->SetBoolField(TEXT("joinable"), Session.bJoinable);
		SetTextOrNull(Object, TEXT("mode"), Session.Mode);
		SetTextOrNull(Object, TEXT("map"), Session.Map);
		Object->SetField(TEXT("backfill"), MakeShared<FJsonValueNull>());
		if (!Session.Replacements.IsEmpty())
		{
			const TSharedRef<FJsonObject> Search = MakeShared<FJsonObject>();
			Search->SetStringField(TEXT("status"), Session.Replacements);
			Search->SetNumberField(TEXT("seats_open"), Session.Replacements == TEXT("open") ? Session.MatchPlayers - Session.Seated().Num() : 0);
			Search->SetNumberField(TEXT("seats_filled"), Session.ReplacementsSeated);
			Search->SetStringField(TEXT("expires_at"), TEXT("2026-10-07T17:40:34.921920Z"));
			Object->SetObjectField(TEXT("backfill"), Search);
		}
		Object->SetNumberField(TEXT("max_players"), Session.MaxPlayers);
		Object->SetObjectField(TEXT("connection_info"), Session.IsSeated(Reader) ? Session.Connection : MakeShared<FJsonObject>());
		Object->SetNumberField(TEXT("connection_epoch"), Session.ConnectionEpoch);
		Object->SetObjectField(TEXT("data"), Session.Data);
		Object->SetStringField(TEXT("game_version_id"), Session.GameVersion);
		Object->SetBoolField(TEXT("same_version_only"), Session.bSameVersionOnly);
		Object->SetNumberField(TEXT("participant_timeout_seconds"), 90);
		Object->SetNumberField(TEXT("host_timeout_seconds"), 60);
		if (HeartbeatSeconds.IsSet())
		{
			Object->SetNumberField(TEXT("heartbeat_interval_seconds"), HeartbeatSeconds.GetValue());
		}
		Object->SetStringField(TEXT("last_host_seen_at"), TEXT("2026-10-13T16:02:43.754626Z"));
		Object->SetStringField(TEXT("expires_at"), TEXT("2026-10-13T20:02:43.754626Z"));
		Object->SetField(TEXT("ended_at"), MakeShared<FJsonValueNull>());
		Object->SetStringField(TEXT("created_at"), TEXT("2026-10-13T16:02:43.763750Z"));
		Object->SetStringField(TEXT("updated_at"), TEXT("2026-10-13T16:02:43.763750Z"));
		TArray<TSharedPtr<FJsonValue>> Participants;
		for (const FSeat& Seat : Session.Seats)
		{
			const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("player_id"), Seat.PlayerId);
			Row->SetStringField(TEXT("status"), Seat.Status);
			Row->SetField(TEXT("team"), Seat.Team == 0 ? TSharedRef<FJsonValue>(MakeShared<FJsonValueNull>()) : TSharedRef<FJsonValue>(MakeShared<FJsonValueNumber>(Seat.Team)));
			Row->SetStringField(TEXT("joined_at"), TEXT("2026-10-13T16:02:43.754626Z"));
			Row->SetField(TEXT("left_at"), MakeShared<FJsonValueNull>());
			Row->SetStringField(TEXT("last_seen_at"), TEXT("2026-10-13T16:02:43.754626Z"));
			Row->SetNumberField(TEXT("relay_credential_mints"), 0);
			// A seat's own descriptor is filled in only for the host (every seat's) and for the seat's own player; others get {}.
			const bool bMayRead = Session.HostId.Equals(Reader, ESearchCase::CaseSensitive) || Seat.PlayerId.Equals(Reader, ESearchCase::CaseSensitive);
			Row->SetObjectField(TEXT("connection_info"), bMayRead ? Seat.Connection : MakeShared<FJsonObject>());
			Row->SetNumberField(TEXT("connection_epoch"), Seat.ConnectionEpoch);
			Participants.Add(MakeShared<FJsonValueObject>(Row));
		}
		Object->SetArrayField(TEXT("participants"), Participants);
		return Object;
	}

	static FString VersionOf(const FFlockHttpRequest& Request)
	{
		const FString* Version = Request.Headers.Find(TEXT("X-Game-Version-ID"));
		return Version != nullptr ? Version->TrimStartAndEnd() : FString();
	}

	/** A session the player hosts with the settings its request's body gives. */
	FSessionRef Hosts(const FString& Player, int32 Size, const TSharedPtr<FJsonObject>& Body, const FFlockHttpRequest& Request)
	{
		const FSessionRef Made = HostedBy(Player, Size);
		TakeSettings(*Made, Body);
		Made->GameVersion = VersionOf(Request);
		if (Body.IsValid())
		{
			Body->TryGetBoolField(TEXT("same_version_only"), Made->bSameVersionOnly);
		}
		return Made;
	}

	FFlockHttpResponse Serve(ERoute Route, const FFlockHttpRequest& Request)
	{
		if (Route == ERoute::Other)
		{
			return Refused(404, TEXT("request.not_found"));
		}
		const FString Player = FFlockFakePartyServer::PlayerOf(Request);
		if (Player.IsEmpty())
		{
			return Refused(401, TEXT("player.missing_token"));
		}
		TSharedPtr<FJsonObject> Body;
		if (Request.bHasBody)
		{
			FJsonSerializer::Deserialize(TJsonReaderFactory<TCHAR>::Create(Request.JsonBody), Body);
		}
		if (Route == ERoute::RelayCredentials)
		{
			FString Named;
			bool bSeated = false;
			if (Body.IsValid() && Body->TryGetStringField(TEXT("session_id"), Named) && !Named.IsEmpty())
			{
				const TSharedPtr<FSession> Seat = ById(Named);
				if (!Seat.IsValid() || !Seat->IsLive() || !Seat->IsSeated(Player))
				{
					return Refused(404, TEXT("multiplayer.session_not_found"));
				}
				bSeated = true;
			}
			auto UrlsOf = [](const TArray<FString>& Listed)
			{
				TArray<TSharedPtr<FJsonValue>> Urls;
				for (const FString& Url : Listed)
				{
					Urls.Add(MakeShared<FJsonValueString>(Url));
				}
				return Urls;
			};
			TArray<TSharedPtr<FJsonValue>> Servers;
			// The relay is for players in a game: only a seat draws it, and a paused studio gets STUN alone.
			if (bSeated && !bRelayPaused && RelayUrls.Num() > 0)
			{
				const TSharedRef<FJsonObject> Relay = MakeShared<FJsonObject>();
				Relay->SetArrayField(TEXT("urls"), UrlsOf(RelayUrls));
				Relay->SetStringField(TEXT("username"), TEXT("1760000000:game:") + Player);
				Relay->SetStringField(TEXT("credential"), RelayPassword);
				Servers.Add(MakeShared<FJsonValueObject>(Relay));
			}
			const TSharedRef<FJsonObject> Stun = MakeShared<FJsonObject>();
			Stun->SetArrayField(TEXT("urls"), UrlsOf(StunUrls));
			Stun->SetField(TEXT("username"), MakeShared<FJsonValueNull>());
			Stun->SetField(TEXT("credential"), MakeShared<FJsonValueNull>());
			Servers.Add(MakeShared<FJsonValueObject>(Stun));
			const TSharedRef<FJsonObject> Credentials = MakeShared<FJsonObject>();
			Credentials->SetNumberField(TEXT("ttl"), 600);
			Credentials->SetArrayField(TEXT("ice_servers"), Servers);
			// Said with or without a session, as the backend's route does (a studio past due is paused for every call).
			Credentials->SetBoolField(TEXT("relay_paused"), bRelayPaused);
			return Enveloped(Credentials);
		}
		FString SessionId;
		{
			FString Path;
			Request.Url.Split(TEXT("/v1/multiplayer/sessions/"), nullptr, &Path);
			Path.Split(TEXT("/"), &SessionId, nullptr);
			if (SessionId.IsEmpty())
			{
				SessionId = Path;
			}
		}
		const TSharedPtr<FSession> Session = ById(SessionId);
		const bool bLive = Session.IsValid() && Session->IsLive();
		const bool bSeated = Session.IsValid() && Session->IsSeated(Player);
		const bool bKicked = bLive && Session->Seats.ContainsByPredicate([&](const FSeat& Seat)
		{
			return Seat.PlayerId.Equals(Player, ESearchCase::CaseSensitive) && Seat.Status == TEXT("kicked");
		});
		if (bKicked && (Route == ERoute::Heartbeat || Route == ERoute::JoinToken || Route == ERoute::Publish || Route == ERoute::PublishSeat))
		{
			return Refused(403, TEXT("multiplayer.kicked"));
		}

		switch (Route)
		{
		case ERoute::Host:
		{
			int32 Size = 8;
			if (Body.IsValid() && Body->HasField(TEXT("max_players")))
			{
				if (!Body->TryGetNumberField(TEXT("max_players"), Size) || Size < 2 || Size > 16)
				{
					return Refused(422, TEXT("request.validation_failed"));
				}
			}
			FString PartyId;
			TArray<FString> Members;
			if (Body.IsValid() && Body->TryGetStringField(TEXT("party_id"), PartyId))
			{
				Members = PartyLedBy ? PartyLedBy(PartyId, Player) : TArray<FString>();
				if (Members.Num() == 0)
				{
					return Refused(403, TEXT("party.not_party_leader"));
				}
			}
			const FSessionRef Made = Hosts(Player, Size, Body, Request);
			for (const FString& Member : Members)
			{
				if (!Member.Equals(Player, ESearchCase::CaseSensitive))
				{
					Joins(Made, Member);
				}
			}
			return Enveloped(Describe(*Made, Player));
		}
		case ERoute::Current:
		{
			const FSessionRef* Mine = Sessions.FindByPredicate([&](const FSessionRef& Each) { return Each->IsLive() && Each->IsSeated(Player); });
			return Mine == nullptr ? Refused(404, TEXT("multiplayer.session_not_found")) : Enveloped(Describe(**Mine, Player));
		}
		case ERoute::Heartbeat:
			if (!bLive || !bSeated)
			{
				return Refused(404, TEXT("multiplayer.session_not_found"));
			}
			return Enveloped(Describe(*Session, Player));
		case ERoute::Join:
		{
			FString Code;
			if (Body.IsValid())
			{
				Body->TryGetStringField(TEXT("join_code"), Code);
			}
			Code = Code.TrimStartAndEnd().ToUpper();
			const FSessionRef* Joining = Sessions.FindByPredicate([&](const FSessionRef& Each) { return Each->IsLive() && Each->Code == Code; });
			if (Joining == nullptr)
			{
				return Refused(404, TEXT("multiplayer.invalid_join_code"));
			}
			const FSessionRef Target = *Joining;
			return TakesSeat(Target, Player, Request);
		}
		case ERoute::Browse:
			return BrowseAnswer(Request);
		case ERoute::QuickJoin:
		{
			FString Mode, Map;
			if (Body.IsValid())
			{
				Body->TryGetStringField(TEXT("mode"), Mode);
				Body->TryGetStringField(TEXT("map"), Map);
			}
			TArray<FSessionRef> Found = Joinable(Mode, Map, VersionOf(Request));
			Found.StableSort([](const FSessionRef& A, const FSessionRef& B) { return A->Seated().Num() > B->Seated().Num(); });
			if (Found.Num() > 0)
			{
				return TakesSeat(Found[0], Player, Request);
			}
			const FSessionRef Made = Hosts(Player, 8, Body, Request);
			Made->bPublic = true;
			Made->bJoinable = true;
			return Enveloped(Describe(*Made, Player));
		}
		case ERoute::JoinById:
			if (!bLive || (!Session->bPublic && !Session->EverSeated(Player)))
			{
				return Refused(404, TEXT("multiplayer.session_not_found"));
			}
			return TakesSeat(Session.ToSharedRef(), Player, Request);
		case ERoute::Read:
			if (!Session.IsValid() || !Session->EverSeated(Player))
			{
				return Refused(404, TEXT("multiplayer.session_not_found"));
			}
			return Enveloped(Describe(*Session, Player));
		case ERoute::Leave:
			if (!bLive)
			{
				return Refused(404, TEXT("multiplayer.session_not_found"));
			}
			if (!bSeated)
			{
				return Refused(404, TEXT("multiplayer.not_a_participant"));
			}
			GivesUp(*Session, Player, TEXT("left"));
			return Enveloped(Describe(*Session, Player));
		default:
			break;
		}

		if (Route == ERoute::PublishSeat)
		{
			// Any seated player, the host included, replaces its own seat's descriptor wholesale.
			const TSharedPtr<FJsonObject>* Connection = nullptr;
			if (!bLive)
			{
				return Refused(404, TEXT("multiplayer.session_not_found"));
			}
			if (!bSeated)
			{
				return Refused(404, TEXT("multiplayer.not_a_participant"));
			}
			if (!Body.IsValid() || !Body->TryGetObjectField(TEXT("connection_info"), Connection) || Connection == nullptr)
			{
				return Refused(422, TEXT("request.validation_failed"));
			}
			for (FSeat& Seat : Session->Seats)
			{
				if (Seat.PlayerId.Equals(Player, ESearchCase::CaseSensitive) && Seat.Status == TEXT("joined"))
				{
					Seat.Connection = (*Connection).ToSharedRef();
					++Seat.ConnectionEpoch;
				}
			}
			return Enveloped(Describe(*Session, Player));
		}
		// The host-only and token routes: a player without a seat is told the session is not found.
		if (!bLive || !bSeated)
		{
			return Refused(404, TEXT("multiplayer.session_not_found"));
		}
		if (Route == ERoute::JoinToken)
		{
			const TSharedRef<FJsonObject> Token = MakeShared<FJsonObject>();
			Token->SetStringField(TEXT("token"), MintsJoinToken(Session.ToSharedRef(), Player));
			Token->SetNumberField(TEXT("expires_in"), 60);
			return Enveloped(Token);
		}
		if (!Session->HostId.Equals(Player, ESearchCase::CaseSensitive))
		{
			return Refused(403, TEXT("multiplayer.not_host"));
		}
		switch (Route)
		{
		case ERoute::End:
			Close(*Session, TEXT("ended_by_host"));
			return Enveloped(Describe(*Session, Player));
		case ERoute::MakeHost:
		{
			FString Target;
			if (Body.IsValid())
			{
				Body->TryGetStringField(TEXT("player_id"), Target);
			}
			if (Target.Equals(Player, ESearchCase::CaseSensitive))
			{
				return Enveloped(Describe(*Session, Player));
			}
			if (!Session->IsSeated(Target))
			{
				return Refused(404, TEXT("multiplayer.target_not_a_participant"));
			}
			HandOver(*Session, Target);
			return Enveloped(Describe(*Session, Player));
		}
		case ERoute::Update:
		{
			int32 Size = 0;
			if (Body.IsValid() && Body->TryGetNumberField(TEXT("max_players"), Size) && Size < Session->Seated().Num())
			{
				return Refused(409, TEXT("multiplayer.max_players_below_seated"));
			}
			TakeSettings(*Session, Body);
			return Enveloped(Describe(*Session, Player));
		}
		case ERoute::Kick:
		{
			FString Target;
			if (Body.IsValid())
			{
				Body->TryGetStringField(TEXT("player_id"), Target);
			}
			if (Target.Equals(Player, ESearchCase::CaseSensitive))
			{
				return Refused(400, TEXT("multiplayer.cannot_kick_host"));
			}
			if (!Session->IsSeated(Target))
			{
				return Refused(404, TEXT("multiplayer.target_not_a_participant"));
			}
			Kicks(Session.ToSharedRef(), Target);
			return Enveloped(Describe(*Session, Player));
		}
		case ERoute::FindReplacements:
			if (!Session->bJoinable)
			{
				return Refused(409, TEXT("multiplayer.session_closed"));
			}
			if (Session->MatchId.IsEmpty())
			{
				return Refused(409, TEXT("multiplayer.backfill_unavailable"));
			}
			if (Session->Replacements != TEXT("open"))
			{
				if (Session->Seated().Num() >= Session->MatchPlayers)
				{
					return Refused(409, TEXT("multiplayer.no_open_seats"));
				}
				Session->Replacements = TEXT("open");
				Session->ReplacementsSeated = 0;
			}
			return Enveloped(Describe(*Session, Player));
		case ERoute::StopReplacements:
			if (Session->Replacements != TEXT("open"))
			{
				return Refused(404, TEXT("multiplayer.backfill_not_found"));
			}
			Session->Replacements = TEXT("cancelled");
			return Enveloped(Describe(*Session, Player));
		case ERoute::NewJoinCode:
			Session->Code = FString::Printf(TEXT("N%05d"), ++CodesMade);
			return Enveloped(Describe(*Session, Player));
		case ERoute::Publish:
		{
			const TSharedPtr<FJsonObject>* Connection = nullptr;
			FString Mode;
			if (!Body.IsValid() || !Body->TryGetObjectField(TEXT("connection_info"), Connection) || Connection == nullptr
				|| !(*Connection)->TryGetStringField(TEXT("mode"), Mode) || Mode.TrimStartAndEnd().IsEmpty() || Mode.Len() > 32)
			{
				return Refused(422, TEXT("request.validation_failed"));
			}
			Publishes(Session.ToSharedRef(), (*Connection).ToSharedRef());
			return Enveloped(Describe(*Session, Player));
		}
		case ERoute::Verify:
		{
			FString Token;
			if (Body.IsValid())
			{
				Body->TryGetStringField(TEXT("token"), Token);
			}
			if (Token.IsEmpty())
			{
				return Refused(422, TEXT("request.validation_failed"));
			}
			// The backend's one answer for a made-up token, another session's, an expired one and one whose player gave up their seat.
			const FMintedJoinToken* Minted = JoinTokens.Find(Token);
			if (Minted == nullptr || !Minted->SessionId.Equals(Session->Id, ESearchCase::CaseSensitive) || Minted->bExpired
				|| !Session->IsSeated(Minted->PlayerId))
			{
				return Refused(400, TEXT("multiplayer.invalid_join_token"));
			}
			const TSharedRef<FJsonObject> Verified = MakeShared<FJsonObject>();
			Verified->SetStringField(TEXT("session_id"), Session->Id);
			Verified->SetStringField(TEXT("player_id"), Minted->PlayerId);
			return Enveloped(Verified);
		}
		default:
			return Refused(404, TEXT("request.not_found"));
		}
	}
};
