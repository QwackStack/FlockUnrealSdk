// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"

/**
 * Every relative API path the SDK calls, rooted at UFlockSubsystem::GetVersionedApiUrl() — one place to
 * view/diff the wire surface against the backend spec; providers consume these as they land. By-name
 * builders percent-encode the dynamic segment.
 *
 * The encoder is local (Core-only) on purpose: this is a public header, and pulling in the HTTP module's
 * FGenericPlatformHttp::UrlEncode would force HTTP to be a public dependency and leak it to every consumer.
 */
namespace FlockEndpoints
{
	/** Percent-encodes a path segment (RFC 3986 unreserved kept). */
	inline FString Encode(const FString& In)
	{
		FString Result;
		const FTCHARToUTF8 Utf8(*In);
		const uint8* Bytes = reinterpret_cast<const uint8*>(Utf8.Get());
		const int32 Len = Utf8.Length();
		for (int32 Index = 0; Index < Len; ++Index)
		{
			const uint8 Byte = Bytes[Index];
			const bool bUnreserved =
				(Byte >= 'A' && Byte <= 'Z') || (Byte >= 'a' && Byte <= 'z') ||
				(Byte >= '0' && Byte <= '9') || Byte == '-' || Byte == '_' || Byte == '.' || Byte == '~';
			if (bUnreserved)
			{
				Result.AppendChar(static_cast<TCHAR>(Byte));
			}
			else
			{
				Result += FString::Printf(TEXT("%%%02X"), Byte);
			}
		}
		return Result;
	}

	// Auth — login/register
	inline constexpr const TCHAR* PlayerLogin = TEXT("player/login");
	inline constexpr const TCHAR* PlayerLoginDevice = TEXT("player/login/device");
	inline constexpr const TCHAR* PlayerLoginGoogle = TEXT("player/login/google");
	inline constexpr const TCHAR* PlayerLoginApple = TEXT("player/login/apple");
	inline constexpr const TCHAR* PlayerLoginSteam = TEXT("player/login/steam");
	inline constexpr const TCHAR* PlayerRegister = TEXT("player/register");
	inline constexpr const TCHAR* PlayerRegisterDevice = TEXT("player/register/device");
	inline constexpr const TCHAR* PlayerRegisterGoogle = TEXT("player/register/google");
	inline constexpr const TCHAR* PlayerRegisterApple = TEXT("player/register/apple");
	inline constexpr const TCHAR* PlayerRegisterSteam = TEXT("player/register/steam");

	// Auth — session & account
	inline constexpr const TCHAR* PlayerTokenRefresh = TEXT("player/token/refresh");
	inline constexpr const TCHAR* PlayerTokenRevoke = TEXT("player/token/revoke");
	inline constexpr const TCHAR* PlayerPasswordForgot = TEXT("player/password/forgot");
	inline constexpr const TCHAR* PlayerPasswordReset = TEXT("player/password/reset");
	inline constexpr const TCHAR* PlayerEmailSendVerification = TEXT("player/email/send-verification");
	inline constexpr const TCHAR* PlayerEmailVerify = TEXT("player/email/verify");
	inline FString PlayerNameAvailable(const FString& Name)
	{
		return FString::Printf(TEXT("player/name-available?name=%s"), *Encode(Name));
	}

	// Auth — account linking. Provider segment is the LoginType wire value, not a display name.
	inline constexpr const TCHAR* PlayerAccounts = TEXT("player/accounts");
	inline constexpr const TCHAR* PlayerLinkEmail = TEXT("player/link/email");
	inline constexpr const TCHAR* PlayerLinkDevice = TEXT("player/link/device");
	inline FString PlayerLinkOAuth(const FString& Provider)
	{
		return FString::Printf(TEXT("player/link/oauth/%s"), *Encode(Provider));
	}
	inline FString PlayerUnlink(const FString& Provider)
	{
		return FString::Printf(TEXT("player/unlink/%s"), *Encode(Provider));
	}

	// Player data / templates / bans
	inline constexpr const TCHAR* PlayerData = TEXT("player_data");
	inline FString PlayerDataById(const FString& PlayerDataId) { return FString::Printf(TEXT("player_data/%s"), *PlayerDataId); }
	inline constexpr const TCHAR* PlayerTemplate = TEXT("player_template");
	inline FString PlayerTemplateById(const FString& PlayerTemplateId) { return FString::Printf(TEXT("player_template/%s"), *PlayerTemplateId); }
	inline FString PlayerTemplateByName(const FString& Name) { return FString::Printf(TEXT("player_template/by-name/%s"), *Encode(Name)); }
	inline FString PlayerTemplateData(const FString& PlayerTemplateId) { return FString::Printf(TEXT("player_template/%s/player-data"), *PlayerTemplateId); }
	inline constexpr const TCHAR* PlayerBan = TEXT("player-ban");

	// Game / versions
	inline constexpr const TCHAR* Game = TEXT("game");
	inline constexpr const TCHAR* GameVersion = TEXT("game_version");
	inline FString GameVersionByName(const FString& Name) { return FString::Printf(TEXT("game_version/by-name/%s"), *Encode(Name)); }

	// Config / patches
	inline constexpr const TCHAR* GameConfig = TEXT("game_config");
	inline constexpr const TCHAR* GameConfigVersion = TEXT("game_config/version");
	inline FString GameConfigById(const FString& ConfigId) { return FString::Printf(TEXT("game_config/%s"), *ConfigId); }
	inline FString GameConfigByName(const FString& Name) { return FString::Printf(TEXT("game_config/by-name/%s"), *Encode(Name)); }
	/** A config by name as the signed-in player reads it (bearer and X-Game-Version-ID). */
	inline FString GameConfigForMeByName(const FString& Name) { return FString::Printf(TEXT("game_config/me/by-name/%s"), *Encode(Name)); }
	inline FString GameConfigPlayerFeatures(const FString& PlayerId) { return FString::Printf(TEXT("game_config/player/%s/features"), *PlayerId); }
	inline constexpr const TCHAR* GamePatch = TEXT("game_patch");
	// The path segment is a patch id, not a config id (a prior name here was misleading).
	inline FString GamePatchById(const FString& PatchId) { return FString::Printf(TEXT("game_patch/%s"), *PatchId); }
	inline FString GamePatchByConfig(const FString& ConfigId) { return FString::Printf(TEXT("game_patch/config/%s"), *ConfigId); }
	// game_config/{id}/patches is a deliberate duplicate of game_patch/config/{id} — the config provider
	// uses the latter, so this builder is intentionally absent. Don't "fill the gap" without a reason.

	// Shop / inventory
	inline constexpr const TCHAR* Shop = TEXT("shop");
	inline FString ShopById(const FString& ShopId) { return FString::Printf(TEXT("shop/%s"), *ShopId); }
	inline FString ShopByName(const FString& Name) { return FString::Printf(TEXT("shop/by-name/%s"), *Encode(Name)); }
	inline constexpr const TCHAR* ShopTransaction = TEXT("shop/transaction");
	inline constexpr const TCHAR* ShopValidateReceipt = TEXT("shop/validate-receipt");
	inline constexpr const TCHAR* ShopCheckout = TEXT("shop/checkout");
	inline constexpr const TCHAR* ShopPurchases = TEXT("shop/purchases");
	inline FString ShopPurchaseById(const FString& PurchaseId) { return FString::Printf(TEXT("shop/purchases/%s"), *Encode(PurchaseId)); }
	inline FString ShopItemById(const FString& ShopItemId) { return FString::Printf(TEXT("shop_item/%s"), *ShopItemId); }
	inline FString ShopItemsByShop(const FString& ShopId) { return FString::Printf(TEXT("shop_item/shop/%s"), *ShopId); }
	inline FString PlayerInventoryByPlayer(const FString& PlayerId) { return FString::Printf(TEXT("player_inventory/player/%s"), *PlayerId); }
	inline FString PlayerInventoryConsume(const FString& InventoryId) { return FString::Printf(TEXT("player_inventory/%s/consume"), *InventoryId); }

	// Assets
	inline constexpr const TCHAR* Asset = TEXT("asset");
	inline FString AssetById(const FString& AssetId) { return FString::Printf(TEXT("asset/%s"), *AssetId); }

	// Leaderboards — read-only. There is no submit path by design: a board projects over a player-data
	// field, so a score moves by writing that field through the commands surface.
	//
	// **Every read is addressed by name, and there is no id-addressed builder here on purpose.** The `/v1`
	// surface exposes exactly these four routes; `leaderboard/{id}`, `/{id}/me` and `/{id}/around-me` are
	// *not* among them — the id-addressed leaderboard paths in the spec are the unversioned dashboard ones,
	// which take OAuth2 and `X-Game-Id` and are not this SDK's to call. Builders for them existed here once
	// and every read 404'd against a live backend, so they are absent rather than unused: an unused builder
	// for a route that does not exist is a loaded gun, not documentation.
	inline FString LeaderboardByName(const FString& Name) { return FString::Printf(TEXT("leaderboard/by-name/%s"), *Encode(Name)); }
	inline FString LeaderboardStandings(const FString& Name) { return LeaderboardByName(Name) + TEXT("/standings"); }
	inline FString LeaderboardMe(const FString& Name) { return LeaderboardByName(Name) + TEXT("/me"); }
	inline FString LeaderboardAroundMe(const FString& Name) { return LeaderboardByName(Name) + TEXT("/around-me"); }

	// Notifications — the signed-in player's own inbox. No route declares `security`, but every one is
	// player-scoped by its own schema, so the provider gates them on sign-in rather than earning a
	// guaranteed 401 (same carve-out as leaderboard /me).
	// `notification` is the one **bare** route in the family: it answers {items,total,page,limit} at the
	// root, not under `result`. GetPaged handles both, so it needs no special verb — but a test fixture
	// must mirror the bare shape or it proves nothing.
	inline constexpr const TCHAR* Notification = TEXT("notification");
	inline constexpr const TCHAR* NotificationUnreadCount = TEXT("notification/unread_count");
	inline constexpr const TCHAR* NotificationSummary = TEXT("notification/summary");
	inline constexpr const TCHAR* NotificationReadAll = TEXT("notification/read_all");
	inline constexpr const TCHAR* NotificationPreferences = TEXT("notification/preferences");
	inline FString NotificationRead(const FString& NotificationId) { return FString::Printf(TEXT("notification/%s/read"), *NotificationId); }
	inline constexpr const TCHAR* NotificationSchedule = TEXT("notification/schedule");
	inline FString NotificationScheduleById(const FString& ScheduledId) { return FString::Printf(TEXT("notification/schedule/%s"), *ScheduledId); }

	// Template catalog. Unlike the rest of this family these two are **game-scoped, not player-scoped** —
	// they declare no Authorization header, only the API key and game version — so they are not gated on
	// sign-in and their cache is keyed by game version rather than player.
	// by-name takes the name as a **query parameter**, not a path segment.
	// Push device tokens. The SDK never *acquires* a token — the game gets it from its push plugin
	// (Firebase Cloud Messaging, OneSignal) and hands the string over. Stock UE cannot obtain an Android
	// token at all: the JNI hook has no Java implementation in the engine.
	inline constexpr const TCHAR* DeviceTokenRegister = TEXT("device_token/register");
	inline constexpr const TCHAR* DeviceTokenUnregister = TEXT("device_token/unregister");

	inline constexpr const TCHAR* NotificationTemplates = TEXT("notification_template");
	inline FString NotificationTemplateByName(const FString& Name, const FString& Locale = FString())
	{
		FString Url = FString::Printf(TEXT("notification_template/by-name?name=%s"), *Encode(Name));
		if (!Locale.IsEmpty())
		{
			Url += TEXT("&locale=") + Encode(Locale);
		}
		return Url;
	}

	// Analytics
	inline constexpr const TCHAR* AnalyticsSessions = TEXT("analytics/sessions");
	inline FString AnalyticsSessionById(const FString& SessionId) { return FString::Printf(TEXT("analytics/sessions/%s"), *SessionId); }
	inline constexpr const TCHAR* AnalyticsEvents = TEXT("analytics/events");
	inline constexpr const TCHAR* AnalyticsEventsSingle = TEXT("analytics/events/single");
	inline constexpr const TCHAR* AnalyticsTransactions = TEXT("analytics/transactions");
	inline constexpr const TCHAR* LogEvent = TEXT("log_event");
	inline constexpr const TCHAR* LogEventSingle = TEXT("log_event/single");

	// Commands — shared by the live call and the offline replay so the two can't drift.
	inline constexpr const TCHAR* CommandUpdatePlayerData = TEXT("game_command/update_player_data");
	inline constexpr const TCHAR* CommandUpdatePlayerDataKey = TEXT("game_command/update_player_data_key");
	inline constexpr const TCHAR* CommandUnlockAchievement = TEXT("game_command/unlock_achievement");
	inline constexpr const TCHAR* CommandAddGameFunds = TEXT("game_command/add_game_funds");

	// Matchmaking — the queue list needs only the API key; queues are found by name from it, so one read serves every name.
	/** Held by the server until something changes for the signed-in player, or the wait asked for is over. */
	inline constexpr const TCHAR* LiveUpdates = TEXT("live/updates");

	inline constexpr const TCHAR* MatchmakingQueues = TEXT("matchmaking/queues");
	/** The same list in the same order (oldest first) by page, for a game with more queues than one read returns. */
	inline constexpr const TCHAR* MatchmakingQueuesPage = TEXT("matchmaking/queues/page");
	// Matchmaking searches — every route acts as the signed-in player; a search is read and cancelled by its own player only.
	inline constexpr const TCHAR* MatchmakingTicket = TEXT("matchmaking/ticket");
	inline constexpr const TCHAR* MatchmakingTicketCurrent = TEXT("matchmaking/ticket/current");
	inline FString MatchmakingTicketById(const FString& TicketId) { return FString::Printf(TEXT("matchmaking/ticket/%s"), *Encode(TicketId)); }

	// Parties — every route acts as the signed-in player.
	inline constexpr const TCHAR* Party = TEXT("party");
	inline constexpr const TCHAR* PartyJoin = TEXT("party/join");
	inline constexpr const TCHAR* PartyMine = TEXT("party/me");
	inline FString PartyById(const FString& PartyId) { return FString::Printf(TEXT("party/%s"), *Encode(PartyId)); }
	inline FString PartyLeave(const FString& PartyId) { return PartyById(PartyId) + TEXT("/leave"); }
	inline FString PartyKick(const FString& PartyId) { return PartyById(PartyId) + TEXT("/kick"); }
	inline FString PartyTransfer(const FString& PartyId) { return PartyById(PartyId) + TEXT("/transfer"); }

	// Multiplayer sessions — every route acts as the signed-in player and answers the whole session, but for the two join-token routes.
	inline constexpr const TCHAR* Sessions = TEXT("multiplayer/sessions");
	inline constexpr const TCHAR* SessionJoin = TEXT("multiplayer/sessions/join");
	inline constexpr const TCHAR* SessionCurrent = TEXT("multiplayer/sessions/current");
	inline constexpr const TCHAR* SessionQuickJoin = TEXT("multiplayer/sessions/quick-join");
	inline FString SessionById(const FString& SessionId) { return FString::Printf(TEXT("multiplayer/sessions/%s"), *Encode(SessionId)); }
	inline FString SessionHeartbeat(const FString& SessionId) { return SessionById(SessionId) + TEXT("/heartbeat"); }
	inline FString SessionJoinById(const FString& SessionId) { return SessionById(SessionId) + TEXT("/join"); }
	inline FString SessionKick(const FString& SessionId) { return SessionById(SessionId) + TEXT("/kick"); }
	inline FString SessionNewJoinCode(const FString& SessionId) { return SessionById(SessionId) + TEXT("/join-code"); }
	inline FString SessionReplacementSearch(const FString& SessionId) { return SessionById(SessionId) + TEXT("/backfill"); }
	inline FString SessionLeave(const FString& SessionId) { return SessionById(SessionId) + TEXT("/leave"); }
	inline FString SessionEnd(const FString& SessionId) { return SessionById(SessionId) + TEXT("/end"); }
	inline FString SessionHost(const FString& SessionId) { return SessionById(SessionId) + TEXT("/host"); }
	inline FString SessionConnection(const FString& SessionId) { return SessionById(SessionId) + TEXT("/connection-info"); }
	/** How to reach the signed-in player for its own seat, which the host reads (a relay address it lets in). */
	inline FString SessionSeatConnection(const FString& SessionId) { return SessionById(SessionId) + TEXT("/participants/me/connection-info"); }
	inline FString SessionJoinToken(const FString& SessionId) { return SessionById(SessionId) + TEXT("/join-token"); }
	/** How the host's check of a join token ends its route, whatever the session. */
	inline constexpr const TCHAR* SessionVerifyJoinTokenEnding = TEXT("/verify-join-token");
	inline FString SessionVerifyJoinToken(const FString& SessionId) { return SessionById(SessionId) + SessionVerifyJoinTokenEnding; }
	/** The servers to connect through; asked with no session it lists the STUN servers alone. */
	inline constexpr const TCHAR* RelayCredentials = TEXT("multiplayer/relay-credentials");
}
