// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "FlockSubsystem.h"

#include "Analytics/FlockGameplayEvents.h"
#include "Analytics/FlockAnalyticsLaunches.h"
#include "Analytics/FlockFileEventCache.h"
#include "Flock.h"
#include "FlockEvents.h"
#include "FlockPassOnLogger.h"
#include "Auth/FlockFileTokenStore.h"
#include "Auth/FlockGameTokenStore.h"
#include "Config/FlockGameKey.h"
#include "Config/FlockConfig.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Http/FlockHttpShutdown.h"
#include "Store/FlockStore.h"

namespace
{
	const TCHAR* const LocalPlayerNotSignedInFix = TEXT("Sign this local player in first, through their own auth provider (GetAuthProvider ")
		TEXT("on the local player, or the Flock auth nodes with it on their Local Player pin). A local player has no saved sign-in to restore.");
	const TCHAR* const LocalPlayerRemovedReason = TEXT("This local player was removed with RemoveLocalPlayer (Blueprint: Flock Remove Local Player).");
	const TCHAR* const LocalPlayerShutDownReason = TEXT("Flock was shut down, which ended this local player.");
	const TCHAR* const LocalPlayerEndedFix = TEXT("Add a new one with AddLocalPlayer (Blueprint: Add Local Player) and sign them in again.");
	const TCHAR* const LocalPlayerSignedInAsMainPlayerReason = TEXT("This local player was ended because the main player signed in as the same player.");
	const TCHAR* const LocalPlayerSignedInAsMainPlayerFix = TEXT("Sign each player in once on a machine: play them through the main player (the ")
		TEXT("subsystem's GetAuthProvider, or the Flock auth nodes with Local Player left empty), or add a new local player and sign them in ")
		TEXT("as someone else.");
	const TCHAR* const LocalPlayerAfterShutdownFix = TEXT("After initializing Flock again, add a new one with AddLocalPlayer (Blueprint: Add ")
		TEXT("Local Player) and sign them in again.");
}

const FString UFlockSubsystem::ApiVersion = TEXT("v1");
const FString UFlockSubsystem::SdkVersion = TEXT("1.59.0");

UFlockSubsystem* UFlockSubsystem::Get(const UObject* WorldContextObject)
{
	if (!GEngine)
	{
		return nullptr;
	}

	if (const UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull))
	{
		if (UGameInstance* GameInstance = World->GetGameInstance())
		{
			return GameInstance->GetSubsystem<UFlockSubsystem>();
		}
	}

	return nullptr;
}

TMap<FString, FString> UFlockSubsystem::GetRequestHeaders() const
{
	// Only what the SDK is actually using. Before initialization, or after shutdown, there is no active
	// config, and handing out the project settings instead would send a key the game may have overridden.
	return bInitialized ? ActiveConfig.GetBaseHeaders() : TMap<FString, FString>();
}

void UFlockSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	const UFlockConfig* Config = GetDefault<UFlockConfig>();
	if (!Config->bAutoInitializeOnLoad)
	{
		// The game initializes the SDK itself (e.g. after a splash screen or EULA).
		GetLogger().LogInfo(
			TEXT("Auto-Initialize On Load is off; the SDK stays uninitialized until you call InitializeFromSettings()/InitializeWithConfig()."));
		return;
	}

	InitializeFromSettings();
}

void UFlockSubsystem::Deinitialize()
{
	ShutdownSdkFor(/*bGameEnding*/ true);
	Super::Deinitialize();
}

void UFlockSubsystem::InitializeFromSettings()
{
	const UFlockConfig* Config = GetDefault<UFlockConfig>();

	FString ValidationError;
	if (!Config->IsValid(ValidationError))
	{
		InitializationError = FString::Printf(
			TEXT("Flock config is incomplete: %s Open Project Settings > Plugins > Flock SDK Settings to fix it, or turn off Auto-Initialize On Load."),
			*ValidationError);
		GetLogger().LogError(InitializationError);
		GetEvents()->InvokeInitializationFailed(InitializationError);
		return;
	}

	InitializeWithConfig(FFlockInitConfig::FromSettings(*Config));
}

void UFlockSubsystem::InitializeWithConfig(const FFlockInitConfig& Config)
{
	// Raise the log category so debug breadcrumbs actually reach the console.
	//
	// Without this, Enable Debug Logs appears to do nothing: LogDebug writes at Verbose, LogFlock is
	// declared at Log, and UE filters anything below a category's verbosity — so every breadcrumb was
	// built, formatted, and then dropped. Raised, never lowered, so a `Log LogFlock Verbose` typed at the
	// console still wins when the setting is off.
	// A Shipping build compiles logging out, and its log categories have no verbosity to raise.
#if !NO_LOGGING
	if (Config.bEnableDebugLogs && LogFlock.GetVerbosity() < ELogVerbosity::Verbose)
	{
		LogFlock.SetVerbosity(ELogVerbosity::Verbose);
	}
#endif

	// Misuse guard for an already-initialized SDK. Don't broadcast a
	// failure: the SDK is already initialized and working.
	if (bInitialized)
	{
		GetLogger().LogWarning(
			TEXT("SDK is already initialized. Call ShutdownSdk() first to re-initialize with a different config."));
		return;
	}

	// Honor this config's debug-logs flag for the default logger (unless a custom one was injected): made again here even when
	// something logged before initializing (Auto-Initialize On Load being off says so), which made it from the settings' flag.
	if (!bLoggerSetByGame)
	{
		PassOnLogger().PassOnTo(MakeShared<FFlockUnrealLogger>(Config.bEnableDebugLogs));
	}

	GetLogger().LogInfo(TEXT("Initializing Flock SDK."));

	FString Error;
	if (!TryInitialize(Config, Error))
	{
		InitializationError = Error;
		GetLogger().LogError(FString::Printf(TEXT("Initialize failed: %s"), *Error));
		GetEvents()->InvokeInitializationFailed(Error);
		return;
	}

	bInitialized = true;
	InitializationError.Empty();
	GetLogger().LogInfo(FString::Printf(TEXT("SDK initialized (GameId=%s, GameVersionId=%s)."),
		*ActiveConfig.GameId, *ActiveConfig.GameVersionId));
	if (AnalyticsProvider.IsValid())
	{
		AnalyticsProvider->NoteWhatEarlierLaunchesLeft();
	}
	GetEvents()->InvokeInitialized();

	// Before the restore below can raise OnAuthenticated and open a new session: this drains any
	// crash tombstone left by the previous run and starts one for this run.
	if (AnalyticsProvider.IsValid())
	{
		AnalyticsProvider->Initialize();
	}

	// Also before the restore: the restore raises OnAuthenticated, which is what replays a queue left by
	// the previous run, and that needs the pump's triggers already live.
	if (CommandProvider.IsValid())
	{
		CommandProvider->Initialize();
	}

	// Resume any persisted session in the background; the outcome surfaces via
	// OnSessionRestored / OnAuthenticated rather than a return value.
	AuthProvider->TryRestoreSession(nullptr);
}

bool UFlockSubsystem::TryInitialize(const FFlockInitConfig& Config, FString& OutError)
{
	// The Game Version ID is baked at edit time; runtime init never contacts the server.
	if (Config.GameVersionId.IsEmpty())
	{
		OutError = TEXT("Game Version not resolved. Open Tools > Flock > Resolve Game Version (or Project Settings > Plugins > Flock SDK Settings) ")
			TEXT("while online to resolve your Game Version, then rebuild. The Game Version ID is baked at edit time; ")
			TEXT("runtime init never contacts the server.");
		return false;
	}

	// Every request is built on the URL as trimmed; one that is nothing but spaces and slashes would send every request
	// to "/v1/..." and fail each one with no word about why.
	const FString ApiUrl = FFlockInitConfig::TrimApiUrl(Config.ApiUrl);
	if (ApiUrl.IsEmpty())
	{
		OutError = TEXT("API URL is empty. Set it in Project Settings > Plugins > Flock SDK Settings (or in the config handed to InitializeWithConfig) ")
			TEXT("to your Flock server's address, such as https://api.example.com.");
		return false;
	}
	// "http:" sends every request to "http:/v1/..." and fails each one as unreachable, with no word about the address. It
	// is what an unquoted address in a config file becomes, so the fix names the quotes.
	if (FFlockInitConfig::IsSchemeAlone(ApiUrl))
	{
		OutError = FString::Printf(TEXT("API URL \"%s\" has no server address after its scheme. Set it in Project Settings > Plugins > Flock SDK Settings ")
			TEXT("(or in the config handed to InitializeWithConfig) to your Flock server's address, such as https://api.example.com. ")
			TEXT("Written by hand in a config file, the address needs quotes, ApiUrl=\"https://api.example.com\": without them the ")
			TEXT("engine reads everything from // on as a comment."), *ApiUrl);
		return false;
	}

	ActiveConfig = Config;
	ActiveConfig.ApiUrl = ApiUrl;

	const UFlockConfig* Settings = GetDefault<UFlockConfig>();
	RetryPolicy = FFlockRetryPolicy();
	RetryPolicy.MaxRetries = Settings->RetryMaxRetries;
	RetryPolicy.bUseJitter = Settings->bRetryUseJitter;

	// Every part gets the logger that passes lines on, so one the game sets later reaches it too.
	const TSharedRef<IFlockLogger> LoggerRef = SharedLogger();

	HttpClient = MakeHttpClient(LoggerRef);

	// Only a test names a folder for every file this SDK saves, so that it is never one more launch of the game.
	const bool bSavesInTestFolder = !TestSavedFilesFolder.IsEmpty();

	// Each game's saved sign-in and analytics are kept apart, named by the backend and the API key, so a project whose game changes
	// never restores or sends the old one's.
	const FString GameKey = FFlockGameKey::Of(ActiveConfig.ApiUrl, Config.ApiKey);
	if (TestTokenStore.IsValid())
	{
		TokenStore = TestTokenStore;
	}
	else
	{
		// The Game Name still keys the file's encryption, as before, so the sign-in an earlier build kept reads back.
		const FString SignInFolder = bSavesInTestFolder ? TestSavedFilesFolder : FFlockFileTokenStore::DefaultFolder();
		TokenStore = MakeShared<FFlockGameTokenStore>(
			MakeShared<FFlockFileTokenStore>(FFlockFileTokenStore::PathOf(SignInFolder, GameKey), Config.GameId),
			MakeShared<FFlockFileTokenStore>(FFlockFileTokenStore::PathOf(SignInFolder, FString()), Config.GameId));
	}

	AuthSession = MakeShared<FFlockAuthSession>(HttpClient.ToSharedRef(), TokenStore, LoggerRef,
		GetVersionedApiUrl(), Config.GetBaseHeaders());
	AuthSession->BecomeTheRunningSession();
	AuthSession->SetEvents(GetEvents());
	// A sign-in the server will not refresh ends here as a sign-out does, or its analytics session runs on with no player.
	AuthSession->SetBeforeExpiredSignInEnds([WeakThis = TWeakObjectPtr<UFlockSubsystem>(this)]()
	{
		if (UFlockSubsystem* Self = WeakThis.Get())
		{
			Self->EndSessionAndDropPlayerCaches();
		}
	});
	// This install's device id is kept beside the saved sign-in, and read again by each start of the SDK.
	DeviceIdFile = MakeShared<FFlockDeviceIdFile>(bSavesInTestFolder ? TestSavedFilesFolder : FFlockFileTokenStore::DefaultFolder());
	AuthProvider = MakeUnique<FFlockAuthProvider>(HttpClient.ToSharedRef(), RetryPolicy, LoggerRef,
		AuthSession.ToSharedRef(), GetEvents(), GetVersionedApiUrl(), DeviceIdFile);

	// Read-side offline cache, shared by config and game. Built before them and pruned to the current game
	// version so switching versions doesn't accumulate stale trees. Null when disabled in settings, in
	// which case the providers degrade to plain fetches.
	if (Settings->bEnableOfflineCache)
	{
		SnapshotStore = MakeShared<FFlockSnapshotStore>(bSavesInTestFolder
			? FPaths::Combine(TestSavedFilesFolder, TEXT("snapshots")) : Settings->OfflineCacheDirectory, LoggerRef, SdkVersion);

		// Order matters and is the whole fix: rescue state out of the version-scoped tree BEFORE pruning it.
		// A queue left where builds before 1.9.0 put it would already be deleted by the time its provider
		// went looking, which is how a game-version change used to lose a player's unsent offline writes.
		SnapshotStore->MigrateLegacyState({ FFlockCommandProvider::SnapshotCategory, FFlockNotificationProvider::StateSnapshotCategory });
		SnapshotStore->PruneOtherVersions(Config.GameVersionId);
	}

	ConfigProvider = MakeShared<FFlockConfigProvider>(HttpClient.ToSharedRef(), RetryPolicy, LoggerRef,
		AuthSession.ToSharedRef(), GetVersionedApiUrl(), SnapshotStore, Config.GameVersionId);
	GameProvider = MakeShared<FFlockGameProvider>(HttpClient.ToSharedRef(), RetryPolicy, LoggerRef,
		AuthSession.ToSharedRef(), GetVersionedApiUrl(), SnapshotStore, Config.GameVersionId);
	// No analytics dependency, so it slots in with config/game rather than after the analytics block.
	PlayerProvider = MakeShared<FFlockPlayerProvider>(HttpClient.ToSharedRef(), RetryPolicy, LoggerRef,
		AuthSession.ToSharedRef(), GetVersionedApiUrl(), SnapshotStore, Config.GameVersionId);

	const FFlockAnalyticsConfig AnalyticsConfig = FFlockAnalyticsConfig::FromSettings(*Settings);
	if (AnalyticsConfig.bEnabled)
	{
		FFlockAnalyticsDependencies Deps;
		// Every launch keeps its queues, crash marker and live-session record in a folder of its own, locked while it runs, and
		// takes over the files of launches that have ended. Another game started from the same project folder is never
		// reported as crashed, has its session ended, or has its queued entries sent a second time.
		const FString AnalyticsFolder = bSavesInTestFolder
			? FPaths::Combine(TestSavedFilesFolder, TEXT("analytics")) : FFlockAnalyticsLaunches::DefaultFolder();
		const TSharedRef<FFlockAnalyticsLaunches> Launches = FFlockAnalyticsLaunches::Start(AnalyticsFolder, GameKey);
		// A launch that could not hold a folder keeps nothing on disk: entries go straight out, and no session record or crash
		// marker is written, since no later launch could ever tell them apart from a running game's.
		const bool bKeepsFiles = Launches->IsHoldingItsFolder();
		if (!bKeepsFiles)
		{
			LoggerRef->LogWarning(FString::Printf(TEXT("Could not lock a folder for this launch's analytics files under %s, so this ")
				TEXT("launch keeps none: what it cannot send now is lost, and launches that ended before it are not reported this time."),
				*AnalyticsFolder));
		}
		FFlockAnalyticsConfig SessionConfig = AnalyticsConfig;
		SessionConfig.bPersistSessionOnDisk = AnalyticsConfig.bPersistSessionOnDisk && bKeepsFiles;
		Deps.Launches = Launches;
		// A cap of zero is how "don't spool" is expressed, so the caching switch maps onto it.
		Deps.LogEventCache = MakeShared<FFlockFileEventCache>(FFlockAnalyticsLaunches::LogEventsQueueName,
			AnalyticsConfig.bCacheFailedEvents ? AnalyticsConfig.MaxCachedEvents : 0, Launches->GetFolder());
		// Its own queue, so ends drain ahead of events and erasing one leaves the other alone.
		Deps.SessionEndCache = MakeShared<FFlockFileEventCache>(FFlockAnalyticsLaunches::SessionEndsQueueName,
			AnalyticsConfig.bCacheFailedEvents ? AnalyticsConfig.MaxCachedSessionEnds : 0, Launches->GetFolder());
		// Gameplay events get a third, so a log storm can never evict one. No game version in the path: a build
		// shipping a new version must not delete the previous one's unsent events.
		Deps.AnalyticsEventCache = MakeShared<FFlockFileEventCache>(FFlockAnalyticsLaunches::AnalyticsEventsQueueName,
			AnalyticsConfig.bCacheFailedEvents ? AnalyticsConfig.MaxCachedEvents : 0, Launches->GetFolder());
		Deps.Session = MakeShared<FFlockSession>(SessionConfig, Launches->GetSessionStatePath());
		// Off in the editor: a PIE shutdown is not a real app death and would be reported as a crash.
		Deps.TerminationTracker = MakeShared<FFlockTerminationTracker>(
			SessionConfig.bPersistSessionOnDisk && !GIsEditor, Launches->GetTerminationMarkerPath());
		// The consent decision and the coverage notice belong to the install, so every launch shares them.
		Deps.ConsentStore = MakeShared<FFlockConsentStore>(FPaths::Combine(AnalyticsFolder, FFlockConsentStore::FileName));
		Deps.Pump = MakeShared<FFlockLifecyclePump>();
		Deps.bEnableLogSink = true;
		Deps.CoverageNoticeMarkerPath = FPaths::Combine(AnalyticsFolder, TEXT("coverage_notice.txt"));
		// One per game: first_launch and app_update are each game's own, like its sign-in.
		// Read before this launch asks for one.
		Deps.bDeviceIdWasKept = FPaths::FileExists(DeviceIdFile->GetPath());
		Deps.DefaultEventsRecordPath = FPaths::Combine(AnalyticsFolder, FFlockGameKey::Named(TEXT("default_events"), GameKey) + TEXT(".json"));

		// The provider's queues keep nothing, and no record is kept for a later launch, when this launch holds no folder: what
		// it promises (sent by the next launch) must be what happens.
		FFlockAnalyticsConfig ProviderConfig = AnalyticsConfig;
		ProviderConfig.bCacheFailedEvents = AnalyticsConfig.bCacheFailedEvents && bKeepsFiles;
		ProviderConfig.bPersistSessionOnDisk = SessionConfig.bPersistSessionOnDisk;
		AnalyticsProvider = MakeShared<FFlockAnalyticsProvider>(HttpClient.ToSharedRef(), RetryPolicy, LoggerRef,
			AuthSession.ToSharedRef(), GetEvents(), GetVersionedApiUrl(), ProviderConfig, Deps,
			Config.GameVersionId, SdkVersion);

		// The backend requires a player id on a session, so sessions follow sign-in rather than init.
		GetEvents()->OnAuthenticated.AddDynamic(this, &UFlockSubsystem::HandleAnalyticsAuthenticated);
		GetEvents()->OnLoggedOut.AddDynamic(this, &UFlockSubsystem::HandleAnalyticsLoggedOut);
		GetEvents()->OnAuthExpired.AddDynamic(this, &UFlockSubsystem::HandleAnalyticsLoggedOut);
	}

	// After the analytics block so the shop can record purchase transactions through it. The reference is
	// weak and may be null (analytics disabled) — the shop provider skips recording when it can't pin it.
	ShopProvider = MakeShared<FFlockShopProvider>(HttpClient.ToSharedRef(), RetryPolicy, LoggerRef,
		AuthSession.ToSharedRef(), GetVersionedApiUrl(), SnapshotStore, Config.GameVersionId);
	ShopProvider->SetAnalyticsProvider(AnalyticsProvider);
	// A purchase and a consume both return the wallet; feeding it back keeps the cached player row from
	// serving pre-purchase balances (and from being written back over the purchase by a read-modify-write).
	ShopProvider->SetPlayerProvider(PlayerProvider);

	// After the player provider, which it writes mutated rows back through. Signing in is one of its
	// auto-flush triggers; the other two come from its own lifecycle pump, started in Initialize() below.
	CommandProvider = MakeShared<FFlockCommandProvider>(HttpClient.ToSharedRef(), RetryPolicy, LoggerRef,
		AuthSession.ToSharedRef(), GetVersionedApiUrl(), SnapshotStore, Config.GameVersionId);
	CommandProvider->SetPlayerProvider(PlayerProvider);
	GetEvents()->OnAuthenticated.AddDynamic(this, &UFlockSubsystem::HandleCommandsAuthenticated);
	GetEvents()->OnAuthenticated.AddDynamic(this, &UFlockSubsystem::EndLocalPlayersSignedInAsMainPlayer);

	// Assets are game-version scoped rather than player scoped, so nothing here is cleared on logout — the
	// snapshot store's PruneOtherVersions above already parks a previous version's index. The binary cache
	// is its own directory under the persistent download path, deliberately not the snapshot store: that
	// one is JSON-payload only and unbudgeted, which is the wrong shape for a hundred megabytes of images.
	AssetProvider = MakeShared<FFlockAssetProvider>(HttpClient.ToSharedRef(), RetryPolicy, LoggerRef,
		AuthSession.ToSharedRef(), GetVersionedApiUrl(), SnapshotStore, Config.GameVersionId,
		FlockCreateHttpAssetDownloader(LoggerRef),
		MakeShared<FFlockAssetCache>(bSavesInTestFolder ? FPaths::Combine(TestSavedFilesFolder, TEXT("assets")) : Settings->AssetCacheDirectory,
			Settings->AssetCacheMaxSizeMB, LoggerRef));
	AssetProvider->Configure(Settings->bEnableAssetCache, static_cast<float>(Settings->AssetDownloadTimeoutSeconds),
		Settings->AssetDownloadRetryCount, Settings->AssetMaxConcurrentDownloads);

	// Read-only, so it depends on nothing above it and nothing depends on it. Snapshot-backed like the
	// catalog providers: a board UI offline should show the last-known standings, not an error screen.
	LeaderboardProvider = MakeShared<FFlockLeaderboardProvider>(HttpClient.ToSharedRef(), RetryPolicy, LoggerRef,
		AuthSession.ToSharedRef(), GetVersionedApiUrl(), SnapshotStore, Config.GameVersionId);

	// Read/write, but entirely player-scoped and dependent on nothing above it. Snapshot-backed so an inbox
	// UI offline shows the last-known messages rather than an empty list; every key carries the player id,
	// so a shared device cannot serve one account's mail to the next.
	// The events hub goes in because reads raise from here: an unread count the server reported, and any
	// notification the SDK has not surfaced before. Weak, like every other holder of the hub.
	NotificationProvider = MakeShared<FFlockNotificationProvider>(HttpClient.ToSharedRef(), RetryPolicy, LoggerRef,
		AuthSession.ToSharedRef(), GetEvents(), GetVersionedApiUrl(), SnapshotStore, Config.GameVersionId);

	// Its repeating calls run from the core ticker until ShutdownSdk stops them; nothing above depends on it.
	MultiplayerProvider = MakeShared<FFlockMultiplayerProvider>(HttpClient.ToSharedRef(), RetryPolicy, LoggerRef,
		AuthSession.ToSharedRef(), GetVersionedApiUrl(), static_cast<double>(Settings->PartyRefreshSeconds));
	MultiplayerProvider->Start();

	// Supply the reachability probe every snapshot-backed provider has always had a seam for and never a
	// production value for — left null, IsServerReachable() answered "reachable" unconditionally, so the
	// branch that serves cache *without* a call could only ever fire in a test. One shared latch on the
	// HTTP client, since a provider cannot classify a transport failure and every provider sends through it.
	//
	// Done here, after the last provider is built and before anything can fetch. The command provider is
	// included for AddGameFunds, which must refuse rather than queue when the server is unreachable.
	{
		const TSharedRef<FFlockHttpClient> ClientRef = HttpClient.ToSharedRef();
		auto Probe = [ClientRef]() { return !ClientRef->IsLikelyOffline(); };
		ConfigProvider->SetReachabilityProbe(Probe);
		GameProvider->SetReachabilityProbe(Probe);
		PlayerProvider->SetReachabilityProbe(Probe);
		ShopProvider->SetReachabilityProbe(Probe);
		CommandProvider->SetReachabilityProbe(Probe);
		AssetProvider->SetReachabilityProbe(Probe);
		LeaderboardProvider->SetReachabilityProbe(Probe);
		NotificationProvider->SetReachabilityProbe(Probe);
	}

	return true;
}

TSharedRef<FFlockHttpClient> UFlockSubsystem::MakeHttpClient(const TSharedRef<IFlockLogger>& InLogger) const
{
	const float TimeoutSeconds = GetDefault<UFlockConfig>()->HttpTimeoutSeconds;
	return TestHttpAdapter.IsValid()
		? MakeShared<FFlockHttpClient>(TestHttpAdapter.ToSharedRef(), InLogger, TimeoutSeconds)
		: FFlockHttpClient::CreateDefault(TimeoutSeconds, InLogger);
}

UFlockLocalPlayer* UFlockSubsystem::AddLocalPlayer()
{
	if (!bInitialized)
	{
		GetLogger().LogError(TEXT("AddLocalPlayer needs Flock initialized first, so no local player was added. Fix: add them from ")
			TEXT("Flock's events' CallOrRegister_OnInitialized, or once Is Initialized is true."));
		return nullptr;
	}
	const TSharedRef<IFlockLogger> LoggerRef = SharedLogger();
	// Not this subsystem as its outer: a game holding a local player after its game instance ended would keep both alive.
	UFlockLocalPlayer* Local = NewObject<UFlockLocalPlayer>(GetTransientPackage());
	Local->Events = NewObject<UFlockEvents>(Local);
	Local->Events->SetLogger(Logger);

	// Its own client: its own offline check, and closing it ends this player alone.
	const TSharedRef<FFlockHttpClient> Client = MakeHttpClient(LoggerRef);
	Local->HttpClient = Client;
	// No token store: kept in memory only.
	const TSharedRef<FFlockAuthSession> Session = MakeShared<FFlockAuthSession>(Client, nullptr, LoggerRef,
		GetVersionedApiUrl(), ActiveConfig.GetBaseHeaders());
	Session->SetEvents(Local->Events);
	Session->SetNotSignedInFix(LocalPlayerNotSignedInFix);
	Local->AuthSession = Session;

	Local->AuthProvider = MakeUnique<FFlockAuthProvider>(Client, RetryPolicy, LoggerRef, Session, Local->Events,
		GetVersionedApiUrl(), DeviceIdFile);
	// Weak both ways: the lookup lives in this player's provider, and must keep neither the subsystem nor the player alive.
	Local->AuthProvider->SetSessionSignedInAs(
		[WeakThis = TWeakObjectPtr<UFlockSubsystem>(this), WeakAsking = TWeakPtr<FFlockAuthSession>(Session)](const FString& PlayerId)
		{
			const UFlockSubsystem* Self = WeakThis.Get();
			const TSharedPtr<FFlockAuthSession> Asking = WeakAsking.Pin();
			return Self != nullptr && Asking.IsValid() ? Self->SessionSignedInAs(PlayerId, Asking.Get()) : TSharedPtr<FFlockAuthSession>();
		});

	// The same saved answers on disk as the main player's (each player's own keyed by their id), with the server's
	// reachability asked of this player's own client.
	Local->PlayerProvider = MakeShared<FFlockPlayerProvider>(Client, RetryPolicy, LoggerRef, Session, GetVersionedApiUrl(),
		SnapshotStore, ActiveConfig.GameVersionId);
	Local->CommandProvider = MakeShared<FFlockCommandProvider>(Client, RetryPolicy, LoggerRef, Session, GetVersionedApiUrl(),
		SnapshotStore, ActiveConfig.GameVersionId);
	Local->CommandProvider->SetPlayerProvider(Local->PlayerProvider);
	Local->LeaderboardProvider = MakeShared<FFlockLeaderboardProvider>(Client, RetryPolicy, LoggerRef, Session,
		GetVersionedApiUrl(), SnapshotStore, ActiveConfig.GameVersionId);
	auto Probe = [Client]() { return !Client->IsLikelyOffline(); };
	Local->PlayerProvider->SetReachabilityProbe(Probe);
	Local->CommandProvider->SetReachabilityProbe(Probe);
	Local->LeaderboardProvider->SetReachabilityProbe(Probe);
	Local->CommandProvider->Initialize();
	Local->Events->OnAuthenticated.AddDynamic(Local, &UFlockLocalPlayer::HandleAuthenticated);

	LocalPlayers.Add(Local);
	return Local;
}

void UFlockSubsystem::RemoveLocalPlayer(UFlockLocalPlayer* LocalPlayer, TFunction<void(TFlockResult<FFlockTokenRevokeResponse>)> OnComplete)
{
	if (LocalPlayer == nullptr)
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockTokenRevokeResponse>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
				TEXT("No local player was given to remove"),
				TEXT("Pass the local player AddLocalPlayer (Blueprint: Add Local Player) returned, kept in a variable."))));
		}
		return;
	}
	if (!LocalPlayers.Contains(LocalPlayer))
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockTokenRevokeResponse>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
				TEXT("That local player is not one of this game's: it was already removed, it was ended because the main player signed in as the same player, or Flock was shut down since it was added"),
				TEXT("Remove each local player once. After ShutdownSdk and initializing again, add and sign in the players again."))));
		}
		return;
	}
	LocalPlayers.Remove(LocalPlayer);
	LocalPlayersBeingRemoved.Add(LocalPlayer);
	// A sign-in of theirs answered while the sign-out is on its way would sign them in as someone the sign-out never ends.
	LocalPlayer->AuthSession->RefuseNewSignIns(LocalPlayerRemovedReason, LocalPlayerEndedFix);

	// Ended only once the sign-out has answered, then handed over: a caller carrying on from the answer finds them ended.
	TFunction<void(TFlockResult<FFlockTokenRevokeResponse>)> Finish =
		[WeakThis = TWeakObjectPtr<UFlockSubsystem>(this), WeakLocal = TWeakObjectPtr<UFlockLocalPlayer>(LocalPlayer), OnComplete]
		(TFlockResult<FFlockTokenRevokeResponse> Result)
		{
			UFlockLocalPlayer* Local = WeakLocal.Get();
			if (Local != nullptr && !Local->bReleased)
			{
				// Signed out here as well, which raises the player's own Logged Out.
				Local->AuthProvider->Logout();
				Local->Release(LocalPlayerRemovedReason, LocalPlayerEndedFix);
			}
			if (UFlockSubsystem* Self = WeakThis.Get())
			{
				Self->LocalPlayersBeingRemoved.Remove(Local);
			}
			if (OnComplete)
			{
				OnComplete(MoveTemp(Result));
			}
		};
	if (!LocalPlayer->IsAuthenticated())
	{
		Finish(TFlockResult<FFlockTokenRevokeResponse>::Ok(FFlockTokenRevokeResponse()));
		return;
	}
	LocalPlayer->AuthProvider->RevokeToken(MoveTemp(Finish));
}

TSharedPtr<FFlockAuthSession> UFlockSubsystem::SessionSignedInAs(const FString& PlayerId, const FFlockAuthSession* Asking) const
{
	auto IsSignedInAs = [&PlayerId, Asking](const TSharedPtr<FFlockAuthSession>& Session)
	{
		return Session.IsValid() && Session.Get() != Asking && Session->IsAuthenticated()
			&& Session->GetPlayerId().Equals(PlayerId, ESearchCase::CaseSensitive);
	};
	if (IsSignedInAs(AuthSession))
	{
		return AuthSession;
	}
	// One being removed still holds the player until its sign-out answers.
	for (const UFlockLocalPlayer* Local : EveryLocalPlayer())
	{
		if (IsSignedInAs(Local->AuthSession))
		{
			return Local->AuthSession;
		}
	}
	return nullptr;
}

TArray<UFlockLocalPlayer*> UFlockSubsystem::EveryLocalPlayer() const
{
	TArray<UFlockLocalPlayer*> Every;
	for (const TArray<TObjectPtr<UFlockLocalPlayer>>* Players : { &LocalPlayers, &LocalPlayersBeingRemoved })
	{
		for (UFlockLocalPlayer* Local : *Players)
		{
			if (Local != nullptr)
			{
				Every.Add(Local);
			}
		}
	}
	return Every;
}

void UFlockSubsystem::HandleAnalyticsAuthenticated(const FFlockAuthInfo& Info)
{
	if (!AnalyticsProvider.IsValid())
	{
		return;
	}
	// Whatever the auto-start setting: events recorded before sign-in belong to this player either way.
	AnalyticsProvider->HandleAuthenticated(Info.PlayerId);
	// Not for a sign-in that ended while it was announced (a listener before this one signed out): nobody would own the session.
	const bool bStillThisSignIn = AuthSession.IsValid() && AuthSession->IsAuthenticated()
		&& AuthSession->GetPlayerId().Equals(Info.PlayerId, ESearchCase::CaseSensitive);
	if (bStillThisSignIn && GetDefault<UFlockConfig>()->bAnalyticsAutoStartSession)
	{
		AnalyticsProvider->StartSession(Info.PlayerId);
	}
}

void UFlockSubsystem::EndLocalPlayersSignedInAsMainPlayer(const FFlockAuthInfo& Info)
{
	// Not signed out on the server: the server keeps one sign-in per player, and that sign-in is now the main player's.
	for (UFlockLocalPlayer* Local : EveryLocalPlayer())
	{
		if (Local->IsAuthenticated() && Local->GetPlayerId().Equals(Info.PlayerId, ESearchCase::CaseSensitive))
		{
			LocalPlayers.Remove(Local);
			LocalPlayersBeingRemoved.Remove(Local);
			Local->Release(LocalPlayerSignedInAsMainPlayerReason, LocalPlayerSignedInAsMainPlayerFix);
		}
	}
}

void UFlockSubsystem::HandleCommandsAuthenticated(const FFlockAuthInfo& Info)
{
	if (CommandProvider.IsValid())
	{
		CommandProvider->FlushPendingWrites();
	}
}

void UFlockSubsystem::HandleAnalyticsLoggedOut()
{
	if (AnalyticsProvider.IsValid())
	{
		AnalyticsProvider->HandleLoggedOut();
	}
}

void UFlockSubsystem::LogDiagnosticEvent(const FString& Message, const TMap<FString, FString>& ExtraData)
{
	if (AnalyticsProvider.IsValid())
	{
		AnalyticsProvider->LogEvent(Message, ExtraData);
	}
}

void UFlockSubsystem::LogDiagnosticError(const FString& Message, const FFlockLogDetails& Details)
{
	if (AnalyticsProvider.IsValid())
	{
		AnalyticsProvider->LogError(Message, Details);
	}
}

void UFlockSubsystem::LogDiagnosticException(const FString& Message, const FString& StackTrace,
	const FFlockLogDetails& Details)
{
	if (AnalyticsProvider.IsValid())
	{
		AnalyticsProvider->LogException(Message, StackTrace, Details);
	}
}

// The former names forward rather than repeat the work, so the two cannot answer differently while both exist.
void UFlockSubsystem::LogAnalyticsEvent(const FString& Message, const TMap<FString, FString>& ExtraData)
{
	LogDiagnosticEvent(Message, ExtraData);
}

void UFlockSubsystem::LogAnalyticsError(const FString& Message, const FFlockLogDetails& Details)
{
	LogDiagnosticError(Message, Details);
}

void UFlockSubsystem::LogAnalyticsException(const FString& Message, const FString& StackTrace,
	const FFlockLogDetails& Details)
{
	LogDiagnosticException(Message, StackTrace, Details);
}

void UFlockSubsystem::RecordAnalyticsScreenView(const FString& ScreenName)
{
	if (AnalyticsProvider.IsValid())
	{
		AnalyticsProvider->RecordScreenView(ScreenName);
	}
}

bool UFlockSubsystem::TrackAnalyticsEvent(const FString& EventName, const FFlockCommandData& Properties,
	const FString& EventCategory)
{
	return AnalyticsProvider.IsValid() && AnalyticsProvider->TrackEvent(EventName, Properties, EventCategory);
}

bool UFlockSubsystem::TrackLevelStart(TOptional<int32> Level, const FString& Difficulty, const FFlockCommandData& ExtraProperties)
{
	using namespace FlockGameplayEvents;
	const FNamedProperty Named[] = { Number(TEXT("level"), Level), Text(TEXT("difficulty"), Difficulty) };
	return TrackAnalyticsEvent(LevelStart, WithNamedProperties(ExtraProperties, Named), GameplayCategory);
}

bool UFlockSubsystem::TrackLevelComplete(TOptional<int32> Level, TOptional<int32> Score, TOptional<int32> DurationSeconds,
	TOptional<int32> Stars, const FFlockCommandData& ExtraProperties)
{
	using namespace FlockGameplayEvents;
	const FNamedProperty Named[] = { Number(TEXT("level"), Level), Number(TEXT("score"), Score),
		Number(TEXT("duration_seconds"), DurationSeconds), Number(TEXT("stars"), Stars) };
	return TrackAnalyticsEvent(LevelComplete, WithNamedProperties(ExtraProperties, Named), GameplayCategory);
}

bool UFlockSubsystem::TrackLevelFail(TOptional<int32> Level, const FString& Reason, TOptional<int32> DurationSeconds,
	const FFlockCommandData& ExtraProperties)
{
	using namespace FlockGameplayEvents;
	const FNamedProperty Named[] = { Number(TEXT("level"), Level), Text(TEXT("reason"), Reason),
		Number(TEXT("duration_seconds"), DurationSeconds) };
	return TrackAnalyticsEvent(LevelFail, WithNamedProperties(ExtraProperties, Named), GameplayCategory);
}

bool UFlockSubsystem::TrackCheckpoint(TOptional<int32> Level, const FString& Checkpoint, const FFlockCommandData& ExtraProperties)
{
	using namespace FlockGameplayEvents;
	const FNamedProperty Named[] = { Number(TEXT("level"), Level), Text(TEXT("checkpoint"), Checkpoint) };
	return TrackAnalyticsEvent(CheckpointStart, WithNamedProperties(ExtraProperties, Named), GameplayCategory);
}

bool UFlockSubsystem::TrackTutorialStep(TOptional<int32> Step, const FString& StepName, const FFlockCommandData& ExtraProperties)
{
	using namespace FlockGameplayEvents;
	const FNamedProperty Named[] = { Number(TEXT("step"), Step), Text(TEXT("step_name"), StepName) };
	return TrackAnalyticsEvent(TutorialStep, WithNamedProperties(ExtraProperties, Named), InterfaceCategory);
}

bool UFlockSubsystem::TrackSettingsChange(const FString& Setting, const FString& Value, const FFlockCommandData& ExtraProperties)
{
	using namespace FlockGameplayEvents;
	const FNamedProperty Named[] = { Text(TEXT("setting"), Setting), Text(TEXT("value"), Value) };
	return TrackAnalyticsEvent(SettingsChange, WithNamedProperties(ExtraProperties, Named), InterfaceCategory);
}

bool UFlockSubsystem::TrackMatchStart(const FString& Mode, const FString& Map, TOptional<int32> TeamSize,
	const FFlockCommandData& ExtraProperties)
{
	using namespace FlockGameplayEvents;
	const FNamedProperty Named[] = { Text(TEXT("mode"), Mode), Text(TEXT("map"), Map), Number(TEXT("team_size"), TeamSize) };
	return TrackAnalyticsEvent(MatchStart, WithNamedProperties(ExtraProperties, Named), GameplayCategory);
}

bool UFlockSubsystem::TrackMatchComplete(const FString& Mode, const FString& Result, TOptional<int32> Score,
	TOptional<int32> DurationSeconds, TOptional<int32> Kills, const FFlockCommandData& ExtraProperties)
{
	using namespace FlockGameplayEvents;
	const FNamedProperty Named[] = { Text(TEXT("mode"), Mode), Text(TEXT("result"), Result), Number(TEXT("score"), Score),
		Number(TEXT("duration_seconds"), DurationSeconds), Number(TEXT("kills"), Kills) };
	return TrackAnalyticsEvent(MatchComplete, WithNamedProperties(ExtraProperties, Named), GameplayCategory);
}

FFlockExceptionCaptureCoverage UFlockSubsystem::GetExceptionCaptureCoverage() const
{
	return AnalyticsProvider.IsValid() ? AnalyticsProvider->GetExceptionCaptureCoverage() : FFlockExceptionCaptureCoverage();
}

void UFlockSubsystem::SetAnalyticsConsent(bool bGranted)
{
	if (AnalyticsProvider.IsValid())
	{
		AnalyticsProvider->SetConsent(bGranted);
	}
}

bool UFlockSubsystem::HasAnalyticsConsent() const
{
	return AnalyticsProvider.IsValid() && AnalyticsProvider->HasConsent();
}

bool UFlockSubsystem::HasActiveAnalyticsSession() const
{
	return AnalyticsProvider.IsValid() && AnalyticsProvider->HasActiveSession();
}

FString UFlockSubsystem::GetAnalyticsSessionId() const
{
	return AnalyticsProvider.IsValid() ? AnalyticsProvider->GetCurrentSessionId() : FString();
}

FFlockSessionSnapshot UFlockSubsystem::GetAnalyticsSnapshot() const
{
	return AnalyticsProvider.IsValid() ? AnalyticsProvider->GetCurrentSnapshot() : FFlockSessionSnapshot();
}

void UFlockSubsystem::EraseLocalAnalyticsData()
{
	if (AnalyticsProvider.IsValid())
	{
		AnalyticsProvider->EraseLocalData();
	}
}

void UFlockSubsystem::ShutdownSdk()
{
	ShutdownSdkFor(/*bGameEnding*/ false);
}

void UFlockSubsystem::ShutdownSdkFor(bool bGameEnding)
{
	if (!bInitialized)
	{
		return;
	}

	// The game is ending (it quits, or Play In Editor stops): the player's multiplayer seat is given up on the way out, before
	// the wait below for requests on their way, which then covers the leave.
	if (bGameEnding && MultiplayerProvider.IsValid())
	{
		MultiplayerProvider->LeaveForQuit();
	}

	// Each local player was set up from this initialization, so it ends with it, with its own cause.
	for (UFlockLocalPlayer* Local : EveryLocalPlayer())
	{
		Local->Release(LocalPlayerShutDownReason, LocalPlayerAfterShutdownFix);
	}
	LocalPlayers.Reset();
	LocalPlayersBeingRemoved.Reset();

	// The store is disconnected first: a purchase it waits for ends Cancelled while the providers it calls still exist.
	if (ConnectedStore != nullptr)
	{
		ConnectedStore->Disconnect();
	}

	// Shut the provider down while it is still alive — its destructor deliberately will not end a
	// session, because that would dispatch HTTP from a destructor.
	const bool bSessionEndSent = AnalyticsProvider.IsValid();
	if (AnalyticsProvider.IsValid())
	{
		AnalyticsProvider->Shutdown();
	}
	// The session end just sent is saved to disk first (with Analytics Cache Failed Events on), so one abandoned here is
	// sent again by a later launch; with the setting off it has no second chance. It, and whatever else is on its way when
	// the game ends, is waited for while the providers are still alive, so it lands now and its completion runs and says
	// what became of it, before the HTTP client is let go below.
	if (FlockShouldFinishRequestsBeforeShutdown(bGameEnding, bSessionEndSent))
	{
		FlockFinishRequestsBeforeShutdown();
	}
	AnalyticsProvider.Reset();
	// Same reason: stop the pump while the provider is alive rather than leaving it to the destructor.
	// Anything still queued stays on disk and replays next run.
	if (CommandProvider.IsValid())
	{
		CommandProvider->Shutdown();
		CommandProvider.Reset();
	}
	// Every repeating call stops and its request on the way is cancelled, before the client it sends through goes.
	if (MultiplayerProvider.IsValid())
	{
		MultiplayerProvider->Shutdown();
		MultiplayerProvider.Reset();
	}
	if (Events != nullptr)
	{
		Events->OnAuthenticated.RemoveDynamic(this, &UFlockSubsystem::HandleAnalyticsAuthenticated);
		Events->OnLoggedOut.RemoveDynamic(this, &UFlockSubsystem::HandleAnalyticsLoggedOut);
		Events->OnAuthExpired.RemoveDynamic(this, &UFlockSubsystem::HandleAnalyticsLoggedOut);
		Events->OnAuthenticated.RemoveDynamic(this, &UFlockSubsystem::HandleCommandsAuthenticated);
		Events->OnAuthenticated.RemoveDynamic(this, &UFlockSubsystem::EndLocalPlayersSignedInAsMainPlayer);
	}

	ConfigProvider.Reset();
	GameProvider.Reset();
	ShopProvider.Reset();
	PlayerProvider.Reset();
	AssetProvider.Reset();
	LeaderboardProvider.Reset();
	NotificationProvider.Reset();
	SnapshotStore.Reset();
	AuthProvider.Reset();
	// A refresh still on its way lives on in its completion: its answer must not land on the next initialization's player.
	if (AuthSession.IsValid())
	{
		AuthSession->EndSignInForShutdown();
	}
	AuthSession.Reset();
	HttpClient.Reset();
	TokenStore.Reset();
	DeviceIdFile.Reset();
	ActiveConfig = FFlockInitConfig();
	bInitialized = false;
	GetLogger().LogInfo(TEXT("SDK shut down."));
	GetEvents()->InvokeShutdown();
}

FString UFlockSubsystem::GetVersionedApiUrl() const
{
	return FString::Printf(TEXT("%s/%s"), *ActiveConfig.ApiUrl, *ApiVersion);
}

UFlockEvents* UFlockSubsystem::GetEvents()
{
	if (!Events)
	{
		Events = NewObject<UFlockEvents>(this);
		Events->SetLogger(Logger);
	}
	return Events;
}

void UFlockSubsystem::SetLogger(const TSharedRef<IFlockLogger>& InLogger)
{
	PassOnLogger().PassOnTo(InLogger);
	bLoggerSetByGame = true;
}

IFlockLogger& UFlockSubsystem::GetLogger()
{
	return PassOnLogger();
}

TSharedRef<IFlockLogger> UFlockSubsystem::SharedLogger()
{
	PassOnLogger();
	return Logger.ToSharedRef();
}

FFlockPassOnLogger& UFlockSubsystem::PassOnLogger()
{
	if (!Logger.IsValid())
	{
		Logger = MakeShared<FFlockPassOnLogger>(MakeShared<FFlockUnrealLogger>(GetDefault<UFlockConfig>()->bEnableDebugLogs));
		if (Events)
		{
			Events->SetLogger(Logger);
		}
	}
	return *Logger;
}

bool UFlockSubsystem::IsAuthenticated() const
{
	return AuthSession.IsValid() && AuthSession->IsAuthenticated();
}

FString UFlockSubsystem::GetPlayerId() const
{
	return AuthSession.IsValid() ? AuthSession->GetPlayerId() : FString();
}

bool UFlockSubsystem::IsRestoringSession() const
{
	return AuthProvider.IsValid() && AuthProvider->IsRestoringSession();
}

int32 UFlockSubsystem::GetPendingCommandCount() const
{
	return CommandProvider.IsValid() ? CommandProvider->GetPendingWriteCount() : 0;
}

bool UFlockSubsystem::IsLikelyOffline() const
{
	return HttpClient.IsValid() && HttpClient->IsLikelyOffline();
}

void UFlockSubsystem::Logout()
{
	if (!AuthProvider.IsValid())
	{
		GetLogger().LogWarning(TEXT("Logout called before the SDK was initialized; nothing to do."));
		return;
	}
	EndSessionAndDropPlayerCaches();
	AuthProvider->Logout();
}

void UFlockSubsystem::EndSessionAndDropPlayerCaches()
{
	// Before the tokens go: closing the session needs a bearer, and OnLoggedOut — which is where the
	// analytics side would otherwise hear about this — only fires once they have been cleared. The
	// end is spooled either way, so a failure here costs delivery time, not the record.
	if (AnalyticsProvider.IsValid())
	{
		AnalyticsProvider->EndSession(EFlockSessionEndReason::Logout);
	}
	// Drop the signed-out player's cached data so a later sign-in never reads a stale row. Templates and
	// their snapshot are game-version-scoped, not player-scoped, so they are left intact.
	if (PlayerProvider.IsValid())
	{
		PlayerProvider->ClearPlayerDataCache();
	}
	// The my-rank and around-me snapshots are keyed to the player who fetched them, so they must not
	// outlive the sign-in. The board configs in the same category are game-scoped and would be safe to
	// keep, but the category is shared and a cheap refetch beats a leak.
	if (LeaderboardProvider.IsValid())
	{
		LeaderboardProvider->ClearCache();
	}
	// An inbox is the most personal thing the SDK caches. The player signing out loses their cached inbox; the
	// template catalog (the game's), their seen-watermark and pending list (state, not cache) and other players'
	// inboxes stay.
	if (NotificationProvider.IsValid())
	{
		NotificationProvider->ClearCache();
	}
}
