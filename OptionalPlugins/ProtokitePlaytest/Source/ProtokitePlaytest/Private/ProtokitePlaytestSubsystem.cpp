// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "ProtokitePlaytestSubsystem.h"

#include "Async/Async.h"
#include "Config/FlockConfig.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "FlockEvents.h"
#include "ProtokitePlaytestLocalSettings.h"
#include "ProtokitePlaytestKeyWatcher.h"
#include "ProtokitePlaytestLog.h"
#include "ProtokitePlaytestLogger.h"
#include "ProtokitePlaytestSettings.h"
#include "Async/Async.h"
#include "ProtokitePlaytestRecordingsFolder.h"
#include "ProtokitePlaytestVideoFrameSource.h"
#include "ProtokitePlaytestVideoRecording.h"
#include "ProtokitePlaytestRecordingUploads.h"
#include "ProtokitePlaytestSampleAnswers.h"
#include "ProtokitePlaytestFormSpool.h"
#include "SProtokitePlaytestConsentWidget.h"
#include "ProtokitePlaytestFormLogos.h"
#include "SProtokitePlaytestFormWidget.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "ProtokiteClient.h"
#include "Http/FlockFileUploader.h"
#include "FlockSubsystem.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Http/FlockHttpClient.h"
#include "Http/FlockHttpShutdown.h"
#include "Misc/Paths.h"
#include "Providers/FlockAnalyticsProvider.h"
#include "UObject/UObjectGlobals.h"

namespace
{
	/** Sends the end for one Protokite session and logs what became of it. The one place an end is sent. */
	void SendPlaytestSessionEnd(const TSharedRef<FProtokiteClient>& Client, const FString& ProtokiteApiUrl,
		const TMap<FString, FString>& RequestHeaders, const FString& PlaytestSessionId,
		TFunction<void(bool bEnded, const FString& WhyNot)> OnEnded = nullptr)
	{
		Client->EndPlaytestSession(ProtokiteApiUrl, RequestHeaders, PlaytestSessionId,
			[PlaytestSessionId, OnEnded](TFlockResult<FProtokitePlaytestSessionEndResult> Result)
			{
				if (Result.bSuccess)
				{
					UE_LOG(LogProtokitePlaytest, Log, TEXT("Protokite session %s ended."), *PlaytestSessionId);
				}
				else
				{
					UE_LOG(LogProtokitePlaytest, Warning, TEXT("Protokite session %s could not be ended, so Protokite shows it as still in progress. %s"),
						*PlaytestSessionId, *Result.Error.ToDisplayText());
				}
				if (OnEnded)
				{
					OnEnded(Result.bSuccess, Result.bSuccess ? FString() : Result.Error.ToDisplayText());
				}
			});
	}

	double RoundToHundredths(double Value)
	{
		return FMath::RoundToDouble(Value * 100.0) / 100.0;
	}

	/** A world's map name, without the prefix the editor adds while playing in the editor; empty without a world. */
	FString MapNameOf(const UWorld* World)
	{
		return World != nullptr ? UWorld::RemovePIEPrefix(World->GetMapName()) : FString();
	}
}

void UProtokitePlaytestSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	// The Flock subsystem initializes first, so with Auto-Initialize On Load it is already up by the time
	// this starts following it.
	FollowFlockLifecycle(Collection.InitializeDependency<UFlockSubsystem>());
}

void UProtokitePlaytestSubsystem::Deinitialize()
{
	// Set before anything else: the requests finished below answer while this runs, and from here on nothing starts,
	// nothing is raised into the closing game, and a finished recording is a later launch's to push.
	bDeinitializing = true;

	// The player is leaving, so the launch's session ends while the network is still there. A start still on its way
	// is ended when its answer arrives.
	if (SessionState == EProtokitePlaytestSessionState::Started)
	{
		// Not EndPlaytestSession: an upload cannot finish inside a shutdown, so the end does not wait for one, and a game's
		// end already waiting for one goes now, with its callback.
		SendTheEndNow();
		// Sending the end is not the same as it arriving. The game tears down around the request, and the engine's
		// HTTP module then unbinds it part-way -- measured 2026-09-16, which left sessions showing in Protokite as
		// still in progress with no duration and nothing logged, because the completion that would have logged it was
		// the thing being unbound. Protokite takes no end time after the fact (BN-9), so this is the only chance it gets.
		FlockFinishRequestsBeforeShutdown();
	}

	// The Flock subsystem can outlive this one during teardown, and its shut-down event would otherwise
	// still reach a subsystem that has finished.
	if (UFlockSubsystem* Followed = Flock.Get())
	{
		UFlockEvents* Events = Followed->GetEvents();
		Events->OnInitialized.RemoveDynamic(this, &UProtokitePlaytestSubsystem::HandleFlockLifecycleChanged);
		Events->OnShutdown.RemoveDynamic(this, &UProtokitePlaytestSubsystem::HandleFlockLifecycleChanged);
		Events->OnSessionStarted.RemoveDynamic(this, &UProtokitePlaytestSubsystem::HandleFlockSessionStarted);
		Events->OnSessionRegistered.RemoveDynamic(this, &UProtokitePlaytestSubsystem::HandleFlockSessionRegistered);
	}
	Flock.Reset();

	// Nothing this subsystem put on screen, or had listening to the keyboard, outlives it.
	CloseFeedbackForm();
	StopWaitingForAViewportToAskIn();
	CloseConsentQuestion();
	FCoreUObjectDelegates::PostLoadMapWithWorld.Remove(LevelLoadedAfterTheEndHandle);
	if (SessionEndedScreen.IsValid())
	{
		HidePanelOverTheGame(SessionEndedScreen.ToSharedRef());
		SessionEndedScreen.Reset();
	}
	if (SessionTimer.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(SessionTimer);
		SessionTimer.Reset();
	}
	UpdateSessionTimerOnScreen();
	if (WaitingToUploadEarlierRecordings.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(WaitingToUploadEarlierRecordings);
		WaitingToUploadEarlierRecordings.Reset();
	}

	// A reply still on its way must not reach a subsystem that has finished.
	ForgetPlaytestConfig();

	// Whatever the last status was, no playtest work may run on a subsystem that has shut down.
	ApplyStatus(EProtokitePlaytestStatus::Stopped, FString());
	UpdatePerformanceTimeline();

	// The file is finished before the subsystem goes, so what was recorded is kept.
	FinishVideoRecordingNow(EProtokitePlaytestVideoStopReason::GameInstanceShutDown);

	// The folders are let go of only now, not when each recording finished: until the game instance shuts down, a finished
	// recording is still this launch's. From here on they belong to a later launch.
	VideoRecordingRun.Reset();
	FinishedRecordingRuns.Reset();
	RecordingRunsWaitingForASession.Reset();
	RecordingRunsBeingUploaded.Reset();

	// Nothing this subsystem started outlives it, going through earlier launches' recordings included. It holds up shutting
	// down only when the game quits while that is still going.
	if (RecordingsFolderFinished.IsValid())
	{
		RecordingsFolderFinished.Wait();
	}

	Super::Deinitialize();
}

bool UProtokitePlaytestSubsystem::IsPlaytestFeatureEnabled(const FString& FeatureName) const
{
	// Three answers, all of which have to be yes: the build is in a state to do playtest work, the player allowed this
	// half of it, and the playtest asked for it.
	return Status == EProtokitePlaytestStatus::Ready
		&& ProtokitePlaytestConsent::AllowsFeature(GetPlaytestConsent(), FeatureName)
		&& PlaytestConfig.IsFeatureEnabled(FeatureName);
}

EProtokitePlaytestConsentChoice UProtokitePlaytestSubsystem::GetPlaytestConsent() const
{
	const EProtokitePlaytestConsentChoice Answer = GetPlayersConsentAnswer();
	if (ProtokitePlaytestConsent::IsAnswered(Answer))
	{
		return Answer;
	}
	// Nobody has answered. A build that asks collects nothing until someone does; one that does not ask collects what
	// the playtest turns on, and its sessions say that nobody was asked.
	return DoesThisBuildAskForPlaytestConsent()
		? EProtokitePlaytestConsentChoice::NotAnswered
		: EProtokitePlaytestConsentChoice::VideoAndPlayData;
}

EProtokitePlaytestConsentChoice UProtokitePlaytestSubsystem::GetPlayersConsentAnswer() const
{
	// Read once and kept: every feature check asks for it, and a file read per frame would be silly.
	if (!SavedConsentChoice.IsSet())
	{
		// A build that asks on every launch leaves the file unread: at a booth the answer in it was another player's.
		SavedConsentChoice = IsConsentAskedOnEveryLaunch()
			? EProtokitePlaytestConsentChoice::NotAnswered
			: FProtokitePlaytestConsentFile(GetConsentFilePath()).Read();
	}
	return SavedConsentChoice.GetValue();
}

bool UProtokitePlaytestSubsystem::IsConsentAskedOnEveryLaunch() const
{
	const UProtokitePlaytestSettings* Settings = GetDefault<UProtokitePlaytestSettings>();
	return Settings->bAskThePlayerForPlaytestConsent && Settings->bAskForPlaytestConsentOnEveryLaunch;
}

bool UProtokitePlaytestSubsystem::DoesThisBuildAskForPlaytestConsent() const
{
	return GetDefault<UProtokitePlaytestSettings>()->bAskThePlayerForPlaytestConsent;
}

FString UProtokitePlaytestSubsystem::GetConsentFilePath() const
{
	return TestConsentFilePath.IsEmpty() ? FProtokitePlaytestConsentFile::GetDefaultPath() : TestConsentFilePath;
}

bool UProtokitePlaytestSubsystem::SetPlaytestConsent(EProtokitePlaytestConsentChoice Choice)
{
	// Whether or not the answer can be saved.
	if (ProtokitePlaytestConsent::IsAnswered(Choice) && !ProtokitePlaytestConsent::AllowsVideoRecording(Choice))
	{
		TakeBackThisPlayersRecordings();
	}

	// An answer asked for on every launch is this player's, for this launch: no later launch would read it.
	const bool bForThisLaunchOnly = IsConsentAskedOnEveryLaunch();
	const FProtokitePlaytestConsentFile File(GetConsentFilePath());
	if (bForThisLaunchOnly)
	{
		// One saved before is no longer the last answer given here, so a later build that reads it must not find it.
		IFileManager::Get().Delete(*File.GetPath(), /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
	}
	else if (!File.Save(Choice))
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The player's answer about what this playtest may collect could not be saved to %s, so they are asked again next launch. Nothing is collected until it can be saved."),
			*File.GetPath());
		// A build that does not ask collects everything from a player who has not answered, so a refusal is held as Nothing there.
		const bool bRefusedSomething = ProtokitePlaytestConsent::IsAnswered(Choice) && Choice != EProtokitePlaytestConsentChoice::VideoAndPlayData;
		SavedConsentChoice = bRefusedSomething && !DoesThisBuildAskForPlaytestConsent()
			? EProtokitePlaytestConsentChoice::Nothing : EProtokitePlaytestConsentChoice::NotAnswered;
		RefreshStatus();
		return false;
	}

	SavedConsentChoice = Choice;
	// The question has been answered however it was put, so nothing is waiting for it any more.
	bAskedToChangeConsent = false;
	UE_LOG(LogProtokitePlaytest, Log, TEXT("%s %s"), *ProtokitePlaytestConsent::Describe(Choice), bForThisLaunchOnly
		? TEXT("The answer holds until the game is closed, as Ask For Playtest Consent On Every Launch is on.")
		: *FString::Printf(TEXT("The answer is kept in %s."), *File.GetPath()));

	// Applies it at once: the status is decided again, which starts or stops the recording, the performance windows and
	// the launch's session.
	RefreshStatus();
	return true;
}

bool UProtokitePlaytestSubsystem::AskForPlaytestConsent()
{
	if (!IsThePlaytestLoaded())
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("There is nothing to ask the player about: no playtest is loaded. %s"),
			*DescribePlaytestStatus(Status));
		return false;
	}
	if (FormWidget.IsValid())
	{
		// One panel at a time, and nothing is remembered to be done afterwards: a game that means to ask asks again
		// once its player has finished with the form.
		UE_LOG(LogProtokitePlaytest, Log, TEXT("The playtest's consent question cannot be put while the feedback form is open."));
		return false;
	}
	bAskedToChangeConsent = true;
	UpdateConsentQuestion();
	return IsConsentQuestionOpen();
}

bool UProtokitePlaytestSubsystem::StartPlaytestSession()
{
	FString WhyNot;
	if (bDeinitializing)
	{
		WhyNot = TEXT("the game is closing");
	}
	else if (bEndingPlaytestSession)
	{
		WhyNot = TEXT("the last one is still ending: its recording is being uploaded and the end follows. Start the next one once On Playtest Session Changed says it ended");
	}
	else if (SessionState == EProtokitePlaytestSessionState::Started)
	{
		WhyNot = TEXT("one is open. EndPlaytestSession ends it");
	}
	else if (Status != EProtokitePlaytestStatus::Ready)
	{
		WhyNot = DescribePlaytestStatus(Status);
	}
	else if (bPlaytestSessionAskedFor || SessionState == EProtokitePlaytestSessionState::Starting)
	{
		WhyNot = TEXT("one is already starting. It is sent once a player's Flock session reaches the server, and On Playtest Session Changed says when it has started");
	}
	if (!WhyNot.IsEmpty())
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("No Protokite session is started: %s"), *WhyNot);
		return false;
	}

	bPlaytestSessionAskedFor = true;
	SessionState = EProtokitePlaytestSessionState::NotStarted;
	bLoggedWaitingForFlockSession = false;
	// A new session may renew a sign-in an earlier one already renewed: its token has run on since.
	PlayerTokenRenewedFor.Reset();
	bLoggedWaitingForPlayerTokenRenewal = false;
	// A session started by the game is recorded like the launch's first one while the setting is on. A recording still
	// capturing goes to it instead; one still being saved does not, so a new one is asked for once it is.
	if (GetDefault<UProtokitePlaytestSettings>()->bStartSessionAndRecordingAutomatically && !IsRecordingVideo())
	{
		bPlaytestRecordingAskedFor = true;
		UpdateVideoRecording();
	}
	StartPlaytestSessionWhenAllowed();
	return true;
}

bool UProtokitePlaytestSubsystem::EndPlaytestSession(TFunction<void(bool bEnded, const FString& WhyNot)> OnEnded)
{
	if (!IsPlaytestSessionOpen())
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("No Protokite session is ended: %s"), bEndingPlaytestSession
			? TEXT("this one is already ending, once its recording's upload has an answer.")
			: (bPlaytestSessionAskedFor || SessionState == EProtokitePlaytestSessionState::Starting)
				? TEXT("one is still starting. End it once On Playtest Session Changed says it has started.")
				: TEXT("none is open. StartPlaytestSession starts one."));
		return false;
	}
	bEndingPlaytestSession = true;
	OnPlaytestSessionEnded = MoveTemp(OnEnded);
	// The session's recording goes to it before it ends: finished here and now, which starts its upload.
	if (VideoRecording.IsValid() && VideoRecordingRun.IsValid() && VideoRecordingRun->GetKind() == EProtokitePlaytestRecordingKind::Playtest)
	{
		FinishVideoRecordingNow(EProtokitePlaytestVideoStopReason::StoppedByGame);
	}
	SendTheEndOnceUploadsAnswer();
	return true;
}

void UProtokitePlaytestSubsystem::SendTheEndOnceUploadsAnswer()
{
	if (bEndingPlaytestSession && UploadsToTheSessionUnanswered == 0)
	{
		SendTheEndNow();
	}
}

void UProtokitePlaytestSubsystem::SendTheEndNow()
{
	bEndingPlaytestSession = false;
	SessionState = EProtokitePlaytestSessionState::Ended;
	const FString EndedSessionId = MoveTemp(PlaytestSessionId);
	PlaytestSessionId.Empty();
	SendPlaytestSessionEnd(GetOrCreateProtokiteClient(), PlaytestSessionApiUrl, PlaytestSessionHeaders, EndedSessionId,
		MoveTemp(OnPlaytestSessionEnded));
	if (!bDeinitializing)
	{
		OnPlaytestSessionChanged.Broadcast(EndedSessionId, false);
	}
}

bool UProtokitePlaytestSubsystem::IsPlaytestSessionOpen() const
{
	return SessionState == EProtokitePlaytestSessionState::Started && !bEndingPlaytestSession;
}

void UProtokitePlaytestSubsystem::RaiseUploadChanged(EProtokitePlaytestUploadState State, const FString& SessionId,
	bool bFromAnEarlierLaunch, int64 BytesSent, const FString& WhyNot)
{
	FProtokitePlaytestUploadUpdate Update;
	Update.State = State;
	Update.PlaytestSessionId = SessionId;
	Update.bFromAnEarlierLaunch = bFromAnEarlierLaunch;
	Update.BytesSent = BytesSent;
	Update.WhyNot = WhyNot;
	OnRecordingUploadChanged.Broadcast(Update);
}

void UProtokitePlaytestSubsystem::RaiseUploadAnswered(const FString& SessionId, bool bFromAnEarlierLaunch,
	const FProtokitePlaytestRecordingUploadOutcome& Outcome)
{
	RaiseUploadChanged(Outcome.bUploaded ? EProtokitePlaytestUploadState::Uploaded : EProtokitePlaytestUploadState::Kept,
		SessionId, bFromAnEarlierLaunch, Outcome.BytesSent, Outcome.bUploaded ? FString() : Outcome.Error);
}

UFlockSubsystem* UProtokitePlaytestSubsystem::GetFollowedFlockForTesting() const
{
	return Flock.Get();
}

void UProtokitePlaytestSubsystem::FollowFlockLifecycle(UFlockSubsystem* InFlock)
{
	// Before anything can record.
	FinishWhatEndedRunsLeftInRecordingsFolder();

	// The launch's own start, once: with the setting off, nothing starts until the game asks.
	if (!Flock.IsValid())
	{
		bPlaytestSessionAskedFor = bPlaytestRecordingAskedFor = bLaunchsAutomaticStartWaiting
			= GetDefault<UProtokitePlaytestSettings>()->bStartSessionAndRecordingAutomatically;
	}

	Flock = InFlock;
	if (InFlock)
	{
		UFlockEvents* Events = InFlock->GetEvents();
		Events->OnInitialized.AddUniqueDynamic(this, &UProtokitePlaytestSubsystem::HandleFlockLifecycleChanged);
		Events->OnShutdown.AddUniqueDynamic(this, &UProtokitePlaytestSubsystem::HandleFlockLifecycleChanged);
		Events->OnSessionStarted.AddUniqueDynamic(this, &UProtokitePlaytestSubsystem::HandleFlockSessionStarted);
		Events->OnSessionRegistered.AddUniqueDynamic(this, &UProtokitePlaytestSubsystem::HandleFlockSessionRegistered);
	}
	RefreshStatus();

	// Whether or not playtesting is on this launch: what an earlier launch could not send is still sent.
	StartUploadingWhatEarlierLaunchesLeft();
}

void UProtokitePlaytestSubsystem::HandleFlockLifecycleChanged()
{
	RefreshStatus();
}

void UProtokitePlaytestSubsystem::HandleFlockSessionStarted(const FString& SessionId)
{
	// The sign-in a Flock session belongs to is the one current when it starts; its registration can answer after a switch.
	const TSharedPtr<FFlockAuthSession> Auth = Flock.IsValid() ? Flock->AuthSession : nullptr;
	if (Auth.IsValid())
	{
		SignInsFlockSessionsStartedUnder.Add(SessionId, { Auth, Auth->GetSignInNumber() });
	}

	// Only a failure to reach Protokite is worth asking again: a session starting is when playtest work would
	// begin, and the game carries on whatever the answer is.
	if (ConfigState == EProtokitePlaytestConfigState::Unavailable)
	{
		ForgetPlaytestConfig();
		RefreshStatus();
	}
}

void UProtokitePlaytestSubsystem::HandleFlockSessionRegistered(const FString& SessionId, const FString& ServerSessionId)
{
	// The first one names the launch's automatic Protokite session. Any other start names the latest -- a new Flock session
	// after time away or after a sign-in (owner, 2026-11-19); the session already open keeps the one it has.
	if (NamedFlockServerSessionId.IsEmpty() || !bLaunchsAutomaticStartWaiting)
	{
		NamedFlockServerSessionId = ServerSessionId;
		if (const TPair<TWeakPtr<FFlockAuthSession>, int32>* StartedUnder = SignInsFlockSessionsStartedUnder.Find(SessionId))
		{
			NamedFlockSessionAuth = StartedUnder->Key;
			NamedFlockSessionSignIn = StartedUnder->Value;
		}
		else
		{
			// Not seen starting (the playtest followed Flock after it had): the sign-in current now is the best known.
			const TSharedPtr<FFlockAuthSession> Auth = Flock.IsValid() ? Flock->AuthSession : nullptr;
			NamedFlockSessionAuth = Auth;
			NamedFlockSessionSignIn = Auth.IsValid() ? Auth->GetSignInNumber() : 0;
		}
	}
	StartPlaytestSessionWhenAllowed();
}

void UProtokitePlaytestSubsystem::RefreshStatus()
{
	// A config belongs to the Flock initialization it was fetched under. Once the Flock SDK is down, the next
	// initialization may carry another key or version, so the config and any reply still on its way are stale. So is
	// its first session: a session start sends the next initialization's headers, and has to name one of its sessions.
	const bool bFlockInitialized = Flock.IsValid() && Flock->IsInitialized();
	if (!bFlockInitialized)
	{
		if (ConfigState != EProtokitePlaytestConfigState::NotFetched)
		{
			ForgetPlaytestConfig();
		}
		NamedFlockServerSessionId.Empty();
		NamedFlockSessionAuth.Reset();
		SignInsFlockSessionsStartedUnder.Reset();
	}

	// Decided again after starting the fetch: a transport that answers straight away finishes the fetch, and
	// applies its own status, inside StartPlaytestConfigFetch.
	if (DecideCurrentStatus() == EProtokitePlaytestStatus::FetchingPlaytestConfig
		&& ConfigState == EProtokitePlaytestConfigState::NotFetched)
	{
		StartPlaytestConfigFetch();
	}

	ApplyStatus(DecideCurrentStatus(), GetDefault<UProtokitePlaytestSettings>()->ProtokiteApiUrl);

	// After the status is applied, because all four read it. The question comes first: while it is unanswered the other
	// three have nothing to start, and the moment it is answered they are the ones that act on it.
	UpdateConsentQuestion();
	UpdatePerformanceTimeline();
	UpdateVideoRecording();
	StartPlaytestSessionWhenAllowed();
	StartSessionTimerWhenAllowed();
}

EProtokitePlaytestStatus UProtokitePlaytestSubsystem::DecideCurrentStatus() const
{
	const UProtokitePlaytestSettings* Settings = GetDefault<UProtokitePlaytestSettings>();

	FProtokitePlaytestStatusInputs Inputs;
	Inputs.bPlaytestingEnabled = Settings->bPlaytestingEnabled;
	Inputs.ProtokiteApiUrl = Settings->ProtokiteApiUrl;
	Inputs.bFlockInitialized = Flock.IsValid() && Flock->IsInitialized();
	Inputs.ConfigState = ConfigState;
	// A Playtest ID changed once this launch has asked for its playtest is for the next launch.
	Inputs.bPlaytestIdNotResolved = ConfigState == EProtokitePlaytestConfigState::NotFetched && Settings->ChoosesAPlaytest()
		&& GetPlaytestVersionToAskFor().IsEmpty();
	Inputs.bPlaytestNoLongerCollecting = bPlaytestNoLongerCollecting;
	Inputs.PlayerConsent = GetPlaytestConsent();
	return DecidePlaytestStatus(Inputs);
}

TSharedRef<FProtokiteClient> UProtokitePlaytestSubsystem::GetOrCreateProtokiteClient()
{
	if (!ProtokiteClient.IsValid())
	{
		// The same timeout and retry settings the Flock SDK uses for its own requests.
		const UFlockConfig* FlockSettings = GetDefault<UFlockConfig>();
		const TSharedRef<IFlockLogger> Logger = MakeShared<FProtokitePlaytestLogger>();
		const TSharedRef<FFlockHttpClient> HttpClient = TestHttpAdapter.IsValid()
			? MakeShared<FFlockHttpClient>(TestHttpAdapter.ToSharedRef(), Logger, FlockSettings->HttpTimeoutSeconds)
			: FFlockHttpClient::CreateDefault(FlockSettings->HttpTimeoutSeconds, Logger);

		FFlockRetryPolicy Policy;
		Policy.MaxRetries = FlockSettings->RetryMaxRetries;
		Policy.bUseJitter = FlockSettings->bRetryUseJitter;
		ProtokiteClient = MakeShared<FProtokiteClient>(HttpClient, TestRetryPolicy.Get(Policy), Logger);
	}
	return ProtokiteClient.ToSharedRef();
}

FString UProtokitePlaytestSubsystem::GetPlaytestVersionToAskFor() const
{
	const UProtokitePlaytestSettings* Settings = GetDefault<UProtokitePlaytestSettings>();
	if (!Settings->ChoosesAPlaytest() && Flock.IsValid() && UProtokitePlaytestSettings::IsAPlaytestVersionName(Flock->GetGameVersion()))
	{
		return Flock->GetGameVersionId();
	}
	// The one joined earlier in this launch stays the one when the game initializes the Flock SDK again: by then another may be
	// the newest, and the launch's session and forms belong to the first.
	const bool bJoinedOneBefore = !JoinedPlaytestVersionId.IsEmpty() && Flock.IsValid()
		&& Flock->GetRequestHeaders().FindRef(TEXT("X-Flock-API-Key")).Equals(JoinedPlaytestApiKey, ESearchCase::CaseSensitive);
	// A Playtest ID that was not found never gets here: the status stops at it before anything is fetched.
	return bJoinedOneBefore ? JoinedPlaytestVersionId : Settings->GetPlaytestVersionId();
}

void UProtokitePlaytestSubsystem::StartPlaytestConfigFetch()
{
	const TSharedRef<FProtokiteClient> Client = GetOrCreateProtokiteClient();

	// The key the Flock SDK initialized with, and the version of the playtest this build joins.
	const UProtokitePlaytestSettings* Settings = GetDefault<UProtokitePlaytestSettings>();
	const FString ApiKey = Flock->GetRequestHeaders().FindRef(TEXT("X-Flock-API-Key"));
	const FString SentGameVersionId = GetPlaytestVersionToAskFor();
	PlaytestGameVersionId = SentGameVersionId;

	ConfigState = EProtokitePlaytestConfigState::Fetching;
	const int32 TimesForgottenWhenSent = TimesConfigForgotten;
	const TWeakObjectPtr<UProtokitePlaytestSubsystem> WeakThis(this);
	ConfigFetchRequest = Client->FetchPlaytestConfig(Settings->ProtokiteApiUrl,
		FProtokiteClient::HeadersNamingTheVersion(Flock->GetRequestHeaders(), SentGameVersionId), [WeakThis, TimesForgottenWhenSent, SentGameVersionId, ApiKey](TFlockResult<FProtokitePlaytestConfig> Result)
		{
			UProtokitePlaytestSubsystem* Self = WeakThis.Get();
			// Stale: the Flock SDK shut down, or this subsystem finished, while the request was out.
			if (Self == nullptr || Self->TimesConfigForgotten != TimesForgottenWhenSent)
			{
				return;
			}

			Self->ConfigState = DecidePlaytestConfigState(Result, SentGameVersionId);
			const bool bLoaded = Self->ConfigState == EProtokitePlaytestConfigState::Loaded;
			Self->PlaytestConfig = bLoaded ? Result.Value : FProtokitePlaytestConfig();
			if (bLoaded)
			{
				Self->ConfigFailureMessage.Empty();
				Self->PlaytestGameVersionId = SentGameVersionId.IsEmpty() ? Result.Value.FlockGameVersionId : SentGameVersionId;
				Self->JoinedPlaytestVersionId = Self->PlaytestGameVersionId;
				Self->JoinedPlaytestApiKey = ApiKey;
				if (SentGameVersionId.IsEmpty())
				{
					UE_LOG(LogProtokitePlaytest, Log, TEXT("Playtest ID is empty, so this launch joined the game's newest playtest, %s. To stay on one playtest, paste its ID into Playtest ID in Project Settings > Plugins > Protokite Playtest Settings."),
						*Result.Value.TestId);
				}
				const FString QuestionsItCannotTellApart = FProtokitePlaytestFormAnswers::DescribeQuestionsItCannotTellApart(Self->PlaytestConfig.Form);
				if (!QuestionsItCannotTellApart.IsEmpty())
				{
					UE_LOG(LogProtokitePlaytest, Warning, TEXT("The playtest's feedback form has questions whose ids differ only in letter case (%s). This plugin cannot keep their answers apart, so one answer would be sent for both: rename one of them on the dashboard."),
						*QuestionsItCannotTellApart);
				}
			}
			else if (Result.bSuccess)
			{
				Self->ConfigFailureMessage = FString::Printf(TEXT("It named Game Version ID %s; this build sent %s."),
					*Result.Value.FlockGameVersionId, *SentGameVersionId);
			}
			else
			{
				Self->ConfigFailureMessage = Result.Error.ToDisplayText();
			}
			Self->RefreshStatus();
		});
}

void UProtokitePlaytestSubsystem::ForgetPlaytestConfig()
{
	++TimesConfigForgotten;
	ConfigState = EProtokitePlaytestConfigState::NotFetched;
	PlaytestConfig = FProtokitePlaytestConfig();
	PlaytestGameVersionId.Empty();
	ConfigFailureMessage.Empty();

	// Its retries would otherwise keep sending an ended initialization's key to Protokite. Stopped after the count
	// has moved, so whatever the stopped request still answers is already stale.
	ConfigFetchRequest.Cancel();
	ConfigFetchRequest = FFlockRequestHandle();
}

bool UProtokitePlaytestSubsystem::IsReadyToStartPlaytestSession()
{
	// One start each time a session is asked for, whatever became of it, and never while one is starting or open.
	if (!bPlaytestSessionAskedFor || bDeinitializing || SessionState == EProtokitePlaytestSessionState::Starting
		|| SessionState == EProtokitePlaytestSessionState::Started || Status != EProtokitePlaytestStatus::Ready)
	{
		return false;
	}
	if (NamedFlockServerSessionId.IsEmpty())
	{
		if (!bLoggedWaitingForFlockSession)
		{
			bLoggedWaitingForFlockSession = true;
			UE_LOG(LogProtokitePlaytest, Log, TEXT("The Protokite session starts once a Flock session reaches the server. A Flock session starts when a player signs in, with Analytics Enabled and Analytics Auto Start Session on (or a Start Session call), and consent granted when Analytics Require Explicit Consent is on: Project Settings > Plugins > Flock SDK Settings."));
		}
		return false;
	}
	return true;
}

void UProtokitePlaytestSubsystem::StartPlaytestSessionWhenAllowed()
{
	// Asked again after the renewal: one answered at once has already run its answer, so the start may have gone, or what
	// it needs may be gone (a refusal the game answers by shutting the Flock SDK down).
	if (!IsReadyToStartPlaytestSession() || RenewPlayerTokenOrWait() || !IsReadyToStartPlaytestSession())
	{
		return;
	}

	// Answered from here on, whatever becomes of this start: the next one is the game's to ask for.
	bPlaytestSessionAskedFor = false;
	bLaunchsAutomaticStartWaiting = false;
	PlaytestSessionId.Empty();

	FString WhyNoIdentity;
	PlaytestIdentity = ResolvePlaytestIdentity(WhyNoIdentity);
	if (PlaytestIdentity.IsEmpty())
	{
		SessionState = EProtokitePlaytestSessionState::NoPlayerIdentity;
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("No Protokite session is started, and nothing is sent: %s"), *WhyNoIdentity);
		return;
	}

	FProtokitePlaytestSessionStartRequest Request;
	Request.Identity = PlaytestIdentity;
	if (IsUsablePlaytestId(NamedFlockServerSessionId, ProtokitePlaytestSessionLimits::FlockSessionIdLength))
	{
		Request.FlockSessionId = NamedFlockServerSessionId;
	}
	else
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("Flock session id '%s' cannot be sent to Protokite (longer than %d characters, or containing whitespace), so the Protokite session starts without naming its Flock session."),
			*NamedFlockServerSessionId, ProtokitePlaytestSessionLimits::FlockSessionIdLength);
	}
	const UGameInstance* GameInstance = GetGameInstance();
	// What the player allowed rides along as extra parameters, so the session says what it was collected under: a
	// session with no recording is then a player who asked for none rather than a build that went wrong.
	Request.DebugInfo = MakePlaytestSessionDebugInfo(MapNameOf(GameInstance != nullptr ? GameInstance->GetWorld() : nullptr),
		GetPlaytestConsent(), DoesThisBuildAskForPlaytestConsent());

	WarnIfExceptionsAreNotCaptured();

	// Kept for the end, which goes to the same place with the same headers even after the Flock SDK has shut down.
	PlaytestSessionApiUrl = GetDefault<UProtokitePlaytestSettings>()->ProtokiteApiUrl;
	PlaytestSessionHeaders = FProtokiteClient::HeadersNamingTheVersion(Flock->GetRequestHeaders(), PlaytestGameVersionId);
	SessionState = EProtokitePlaytestSessionState::Starting;

	const TSharedRef<FProtokiteClient> Client = GetOrCreateProtokiteClient();
	const TWeakObjectPtr<UProtokitePlaytestSubsystem> WeakThis(this);
	const FString ApiUrl = PlaytestSessionApiUrl;
	const TMap<FString, FString> Headers = PlaytestSessionHeaders;
	const bool bSentSteamId = !PlaytestIdentity.SteamId.IsEmpty();
	const FString SentFlockSessionId = Request.FlockSessionId;
	// The token goes on the start alone: the end, uploads and forms keep the session's headers, sent after the sign-in may
	// be gone.
	Client->StartPlaytestSession(ApiUrl, WithPlayerToken(Headers), Request,
		[WeakThis, Client, ApiUrl, Headers, bSentSteamId, SentFlockSessionId](TFlockResult<FProtokitePlaytestSessionStartResult> Result)
		{
			UProtokitePlaytestSubsystem* Self = WeakThis.Get();
			if (Self == nullptr || Self->bDeinitializing || Self->Status == EProtokitePlaytestStatus::Stopped)
			{
				// The game instance shut down while the start was on its way. The launch is over, so a session that was
				// created is ended straight away rather than left in progress, and nothing is raised into the closing game.
				if (Self != nullptr)
				{
					Self->SessionState = Result.bSuccess ? EProtokitePlaytestSessionState::Ended : EProtokitePlaytestSessionState::StartFailed;
				}
				if (Result.bSuccess)
				{
					SendPlaytestSessionEnd(Client, ApiUrl, Headers, Result.Value.SessionId);
				}
				return;
			}

			if (Result.bSuccess)
			{
				Self->SessionState = EProtokitePlaytestSessionState::Started;
				Self->PlaytestSessionId = Result.Value.SessionId;
				UE_LOG(LogProtokitePlaytest, Log, TEXT("Protokite session %s started, with the player's %s and Flock session %s."),
					*Result.Value.SessionId, bSentSteamId ? TEXT("Steam id") : TEXT("device id"),
					SentFlockSessionId.IsEmpty() ? TEXT("(none)") : *SentFlockSessionId);
				Self->OnPlaytestSessionChanged.Broadcast(Self->PlaytestSessionId, true);
				// A handler may have ended it already, which leaves the recordings for the next session.
				Self->SaveVideoRecordingSession();
				// Session Length was up before this session opened: it ends at once, with what was recorded for it,
				// rather than staying open behind the session-ended screen.
				if (Self->bSessionLengthEndedTheSession && Self->IsPlaytestSessionOpen())
				{
					Self->EndPlaytestSession();
				}
				return;
			}

			Self->SessionState = EProtokitePlaytestSessionState::StartFailed;
			if (Result.Error.StatusCode == 400)
			{
				// The playtest has closed. The status reports it, and turns playtesting off for the rest of the launch.
				Self->bPlaytestNoLongerCollecting = true;
				Self->RefreshStatus();
				return;
			}
			UE_LOG(LogProtokitePlaytest, Warning, TEXT("No Protokite session was started, and it is not tried again by itself, because a start that reached Protokite may already have created one. StartPlaytestSession tries again. %s"),
				*Result.Error.ToDisplayText());
		});
}

bool UProtokitePlaytestSubsystem::RenewPlayerTokenOrWait()
{
	// Protokite treats an expired token as none. A sign-in about to run out is renewed first, with a margin for a slow
	// start or a device clock behind the server's, once per sign-in (a renewal keeps the sign-in number, so a sign-in
	// whose renewal failed is not tried again on every event).
	const TSharedPtr<FFlockAuthSession> Auth = Flock.IsValid() ? Flock->AuthSession : nullptr;
	// A token the start will not carry is not worth waiting for.
	if (!Auth.IsValid() || !IsTheNamedFlockSessionsSignIn(*Auth))
	{
		return false;
	}
	const bool bRenewedThisSignIn = PlayerTokenRenewedFor.HasSameObject(Auth.Get()) && PlayerTokenRenewedSignIn == Auth->GetSignInNumber();
	const TOptional<FFlockJwtClaims>& Claims = Auth->GetClaims();
	const bool bRunsOutSoon = Auth->IsAuthenticated() && Claims.IsSet() && Claims.GetValue().ExpirationTime.IsSet()
		&& Claims.GetValue().ExpirationTime.GetValue()
			<= FDateTime::UtcNow() + FTimespan::FromSeconds(ProtokitePlaytestSessionHeaders::PlayerTokenRenewalMarginSeconds);
	if (bRunsOutSoon && !bRenewedThisSignIn)
	{
		PlayerTokenRenewedFor = Auth;
		PlayerTokenRenewedSignIn = Auth->GetSignInNumber();
		const TSharedRef<bool> Unfinished = MakeShared<bool>(true);
		PlayerTokenRenewalUnfinished = Unfinished;
		const TWeakObjectPtr<UProtokitePlaytestSubsystem> WeakThis(this);
		// Answered on the game thread. Whatever the answer, the start goes: with the renewed token, or without one when
		// the renewal failed or Flock refused it (which signs the player out; the start still names the Flock session it
		// was ready under, kept in NamedFlockServerSessionId).
		Auth->RefreshAccessToken(PlayerTokenRenewedSignIn, [WeakThis, Unfinished](bool /*bRenewed*/)
		{
			*Unfinished = false;
			UProtokitePlaytestSubsystem* Self = WeakThis.Get();
			if (Self != nullptr && Self->PlayerTokenRenewalUnfinished == Unfinished)
			{
				Self->StartPlaytestSessionWhenAllowed();
			}
		});
	}
	// A renewal sent for a sign-in that has since ended holds nothing up.
	const bool bWaiting = PlayerTokenRenewedFor.HasSameObject(Auth.Get()) && PlayerTokenRenewedSignIn == Auth->GetSignInNumber()
		&& PlayerTokenRenewalUnfinished.IsValid() && *PlayerTokenRenewalUnfinished;
	if (bWaiting && !bLoggedWaitingForPlayerTokenRenewal)
	{
		bLoggedWaitingForPlayerTokenRenewal = true;
		UE_LOG(LogProtokitePlaytest, Log, TEXT("The Protokite session starts once the player's Flock sign-in, a minute or less from running out, has been renewed, so Protokite can link the session to the player. It starts unlinked if the renewal fails."));
	}
	return bWaiting;
}

TMap<FString, FString> UProtokitePlaytestSubsystem::WithPlayerToken(const TMap<FString, FString>& Headers) const
{
	TMap<FString, FString> StartHeaders = Headers;
	const TSharedPtr<FFlockAuthSession> Auth = Flock.IsValid() ? Flock->AuthSession : nullptr;
	if (Auth.IsValid() && Auth->IsAuthenticated() && !Auth->IsTokenExpired() && IsTheNamedFlockSessionsSignIn(*Auth))
	{
		// Never logged.
		StartHeaders.Add(ProtokitePlaytestSessionHeaders::PlayerToken, Auth->GetAccessToken());
	}
	return StartHeaders;
}

bool UProtokitePlaytestSubsystem::IsTheNamedFlockSessionsSignIn(const FFlockAuthSession& Auth) const
{
	// A renewal keeps the sign-in number; a sign-out, another player's sign-in or a new initialization moves on from it.
	return NamedFlockSessionAuth.HasSameObject(&Auth) && NamedFlockSessionSignIn == Auth.GetSignInNumber();
}

FProtokitePlaytestIdentity UProtokitePlaytestSubsystem::ResolvePlaytestIdentity(FString& OutWhyNone) const
{
	FProtokitePlaytestIdentity Identity;

	const FProtokitePlaytestRunningSteamAccount Steam = TestSteamAccountReader ? TestSteamAccountReader() : ReadRunningSteamAccount();
	if (IsUsablePlaytestId(Steam.Id, ProtokitePlaytestIdentityLimits::SteamIdLength))
	{
		Identity.SteamId = Steam.Id;
		// A name is shown to people, so spaces are fine. One too long for Protokite is left out rather than cut short.
		if (Steam.Nickname.Len() <= ProtokitePlaytestIdentityLimits::PlayerNameLength)
		{
			Identity.PlayerName = Steam.Nickname;
		}
		return Identity;
	}
	if (!Steam.Id.IsEmpty())
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The running Steam subsystem gave a Steam id Protokite cannot take (longer than %d characters, or containing whitespace): '%s'. This install's device id is sent instead."),
			ProtokitePlaytestIdentityLimits::SteamIdLength, *Steam.Id);
	}

	const FProtokitePlaytestDeviceIdFile File(TestDeviceIdFilePath.IsEmpty() ? FProtokitePlaytestDeviceIdFile::GetDefaultPath() : TestDeviceIdFilePath);
	switch (File.ReadOrCreate(Identity.DeviceId))
	{
	case EProtokitePlaytestDeviceIdFileResult::Read:
	case EProtokitePlaytestDeviceIdFileResult::Created:
		break;
	case EProtokitePlaytestDeviceIdFileResult::Replaced:
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The device id file %s did not hold a device id, so a new one replaced it. Protokite sees this install as a new player from now on."),
			*File.GetPath());
		break;
	case EProtokitePlaytestDeviceIdFileResult::Unreadable:
		OutWhyNone = FString::Printf(TEXT("no Steam subsystem gave a Steam id, and the device id file %s exists but could not be read, so it was left alone."),
			*File.GetPath());
		break;
	case EProtokitePlaytestDeviceIdFileResult::CouldNotSave:
		OutWhyNone = FString::Printf(TEXT("no Steam subsystem gave a Steam id, and no device id could be saved to %s. An id that changed on every launch would show one player as many."),
			*File.GetPath());
		break;
	}
	return Identity;
}

void UProtokitePlaytestSubsystem::ApplyStatus(EProtokitePlaytestStatus NewStatus, const FString& ProtokiteApiUrl)
{
	if (bStatusDecided && NewStatus == Status)
	{
		return;
	}
	Status = NewStatus;
	bStatusDecided = true;

	// Loud only when playtesting is turned on: a setting or a refusal that stops it is a warning, and waiting,
	// fetching or being ready is logged. Turned off is the chosen state of every build that is not a playtest
	// build, so it stays at Verbose, and so does shutting down with the game instance.
	// The key that opens the form only listens while there is a form to open.
	UpdateFeedbackFormKeyWatcher();

	const FString Description = DescribePlaytestStatus(Status);
	switch (Status)
	{
	case EProtokitePlaytestStatus::TurnedOff:
	case EProtokitePlaytestStatus::Stopped:
		UE_LOG(LogProtokitePlaytest, Verbose, TEXT("%s"), *Description);
		break;
	case EProtokitePlaytestStatus::ProtokiteApiUrlMissing:
	case EProtokitePlaytestStatus::PlaytestNoLongerCollecting:
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("%s"), *Description);
		break;
	case EProtokitePlaytestStatus::PlaytestIdNotResolved:
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("%s Playtest ID is '%s'."), *Description, *GetDefault<UProtokitePlaytestSettings>()->PlaytestId);
		break;
	case EProtokitePlaytestStatus::ProtokiteApiUrlUnusable:
		// Quoted, so a leading or trailing space is visible in the log.
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("%s Current value: '%s'."), *Description, *ProtokiteApiUrl);
		break;
	case EProtokitePlaytestStatus::FetchingPlaytestConfig:
	case EProtokitePlaytestStatus::WaitingForFlock:
	case EProtokitePlaytestStatus::WaitingForPlayerConsent:
		UE_LOG(LogProtokitePlaytest, Log, TEXT("%s"), *Description);
		break;
	case EProtokitePlaytestStatus::PlayerRefusedPlaytest:
		// Not a warning: nothing is wrong, and the answer is the player's to give.
		UE_LOG(LogProtokitePlaytest, Log, TEXT("%s"), *Description);
		break;
	case EProtokitePlaytestStatus::PlaytestNotLinked:
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("%s It was asked for %s."), *Description,
			PlaytestGameVersionId.IsEmpty() ? TEXT("the game's newest playtest") : *FString::Printf(TEXT("the playtest of Game Version ID %s"), *PlaytestGameVersionId));
		break;
	case EProtokitePlaytestStatus::ProtokiteRefusedApiKey:
	case EProtokitePlaytestStatus::PlaytestConfigUnavailable:
	case EProtokitePlaytestStatus::PlaytestConfigForAnotherVersion:
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("%s %s"), *Description, *ConfigFailureMessage);
		break;
	case EProtokitePlaytestStatus::Ready:
	{
		TArray<FString> FeaturesOn;
		for (const TPair<FString, bool>& Feature : PlaytestConfig.Features)
		{
			if (Feature.Value)
			{
				FeaturesOn.Add(Feature.Key);
			}
		}
		FeaturesOn.Sort();
		const FString FeatureList = FeaturesOn.Num() > 0 ? FString::Join(FeaturesOn, TEXT(", ")) : FString(TEXT("none"));
		// What the playtest asks for and what the player allowed are both named: a feature listed here still collects
		// nothing when their answer leaves it out, and that is the first thing to look at when it does not.
		UE_LOG(LogProtokitePlaytest, Log, TEXT("%s Playtest: %s. Features on: %s. Player consent: %s%s. Protokite API URL: %s. Game Version ID: %s."),
			*Description, *PlaytestConfig.TestId, *FeatureList, *ProtokitePlaytestConsent::ToWire(GetPlaytestConsent()),
			DoesThisBuildAskForPlaytestConsent() ? TEXT("") : TEXT(" (the player was not asked)"), *ProtokiteApiUrl, *PlaytestGameVersionId);
		break;
	}
	}
}

bool UProtokitePlaytestSubsystem::RecordPlaytestEvent(const FString& EventName, const FFlockCommandData& Properties)
{
	// The status and the Flock SDK are game-thread state. A game recording from a worker thread has done nothing wrong,
	// so the call is handed over rather than refused, which means it cannot be judged here.
	if (!IsInGameThread())
	{
		const TWeakObjectPtr<UProtokitePlaytestSubsystem> WeakThis(this);
		AsyncTask(ENamedThreads::GameThread, [WeakThis, EventName, Properties]()
		{
			if (UProtokitePlaytestSubsystem* Self = WeakThis.Get())
			{
				Self->RecordPlaytestEvent(EventName, Properties);
			}
		});
		return true;
	}

	// One sender per name, so a chart built on the plugin's own events never counts one of the game's.
	if (EventName.Equals(ProtokitePlaytestEvents::PerformanceWindow, ESearchCase::CaseSensitive)
		|| EventName.Equals(ProtokitePlaytestEvents::LevelLoaded, ESearchCase::CaseSensitive))
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("Playtest event '%s' refused: the plugin sends events with that name itself."), *EventName);
		return false;
	}
	return SendPlaytestEvent(EventName, Properties);
}

void UProtokitePlaytestSubsystem::WarnIfExceptionsAreNotCaptured() const
{
	if (IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::ExceptionCapturing) && Flock.IsValid()
		&& !Flock->GetExceptionCaptureCoverage().bEnabled)
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("This playtest turns exception capturing on, but the Flock SDK is not capturing exceptions, so no fault from this launch is reported. Turn on Analytics Capture Exceptions: Project Settings > Plugins > Flock SDK Settings."));
	}
}

void UProtokitePlaytestSubsystem::UpdatePerformanceTimeline()
{
	const bool bHeavyAnalyticsOn = IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::HeavyAnalytics);
	const bool bFlockAnalyticsOn = Flock.IsValid() && Flock->GetAnalyticsProvider() != nullptr;
	if (bHeavyAnalyticsOn && !bFlockAnalyticsOn && !bLoggedHeavyAnalyticsWithoutFlockAnalytics)
	{
		bLoggedHeavyAnalyticsWithoutFlockAnalytics = true;
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("This playtest turns heavy analytics on, but the Flock SDK's analytics is off, so no performance or playtest event is recorded. Turn on Analytics Enabled: Project Settings > Plugins > Flock SDK Settings."));
	}

	const bool bShouldMeasure = bHeavyAnalyticsOn && bFlockAnalyticsOn;
	if (bShouldMeasure == PerformancePump.IsRunning())
	{
		return;
	}

	if (bShouldMeasure)
	{
		// The timeline and the level-load start are already clear: every stop clears them, and nothing adds to them
		// while stopped.
		const UGameInstance* GameInstance = GetGameInstance();
		CurrentMapName = MapNameOf(GameInstance != nullptr ? GameInstance->GetWorld() : nullptr);

		PerformanceFrameHandle = PerformancePump.OnTick.AddUObject(this, &UProtokitePlaytestSubsystem::HandlePerformanceFrame);
		BackgroundChangedHandle = PerformancePump.OnBackgroundChanged.AddUObject(this, &UProtokitePlaytestSubsystem::HandleBackgroundChanged);
		PreLoadMapHandle = FCoreUObjectDelegates::PreLoadMapWithContext.AddUObject(this, &UProtokitePlaytestSubsystem::HandlePreLoadMap);
		PostLoadMapHandle = FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(this, &UProtokitePlaytestSubsystem::HandlePostLoadMap);
		PerformancePump.Start();

		UE_LOG(LogProtokitePlaytest, Log, TEXT("Heavy analytics is on: a performance window for every %.0f seconds of play, and every level load, go to the Flock SDK as '%s' events."),
			FProtokitePlaytestPerformanceTimeline::WindowSeconds, ProtokitePlaytestEvents::Category);
		return;
	}

	PerformancePump.Stop();
	PerformancePump.OnTick.Remove(PerformanceFrameHandle);
	PerformancePump.OnBackgroundChanged.Remove(BackgroundChangedHandle);
	FCoreUObjectDelegates::PreLoadMapWithContext.Remove(PreLoadMapHandle);
	FCoreUObjectDelegates::PostLoadMapWithWorld.Remove(PostLoadMapHandle);
	PerformanceFrameHandle.Reset();
	BackgroundChangedHandle.Reset();
	PreLoadMapHandle.Reset();
	PostLoadMapHandle.Reset();

	// A window cut short would read as a short stretch of play, so it is dropped rather than sent.
	PerformanceTimeline.Reset();
	LevelLoadStartSeconds = -1.0;
	UE_LOG(LogProtokitePlaytest, Verbose, TEXT("Heavy analytics stopped, and the unfinished performance window was dropped."));
}

void UProtokitePlaytestSubsystem::HandlePerformanceFrame(float FrameSeconds)
{
	FProtokitePlaytestPerformanceWindow Window;
	if (!PerformanceTimeline.AddFrame(FrameSeconds, GetEngineFrameNumber(), Window))
	{
		return;
	}

	// Frame times and memory only. The session's length, pauses and frame rate are the Flock SDK's, and are never sent twice.
	FFlockCommandData Properties;
	Properties.Set(TEXT("window_seconds"), RoundToHundredths(Window.Seconds))
		.Set(TEXT("frames"), Window.Frames)
		.Set(TEXT("median_frame_time_ms"), RoundToHundredths(Window.MedianFrameTimeMs))
		.Set(TEXT("frame_time_95th_percentile_ms"), RoundToHundredths(Window.FrameTime95thPercentileMs))
		.Set(TEXT("frame_time_99th_percentile_ms"), RoundToHundredths(Window.FrameTime99thPercentileMs))
		.Set(TEXT("hitches"), Window.Hitches)
		.Set(TEXT("hitch_threshold_ms"), RoundToHundredths(Window.HitchThresholdMs))
		.Set(TEXT("memory_used_mb"), Window.MemoryUsedMb)
		.Set(TEXT("memory_peak_mb"), Window.MemoryPeakMb);
	if (!CurrentMapName.IsEmpty())
	{
		Properties.Set(TEXT("map"), CurrentMapName);
	}
	SendPlaytestEvent(ProtokitePlaytestEvents::PerformanceWindow, Properties);
}

void UProtokitePlaytestSubsystem::HandleBackgroundChanged(bool /*bBackgrounded*/)
{
	// The ticker passes on no frames while the game is in the background, so the first frame time after the return is the
	// one that can carry the time away. Marking it when the game leaves or when it comes back leaves out that same frame.
	PerformanceTimeline.LeaveOutNextFrame();
}

void UProtokitePlaytestSubsystem::HandlePreLoadMap(const FWorldContext& WorldContext, const FString& MapName)
{
	NoteLevelLoadStarted(WorldContext.OwningGameInstance);
}

void UProtokitePlaytestSubsystem::HandlePostLoadMap(UWorld* LoadedWorld)
{
	if (LoadedWorld == nullptr)
	{
		// A load that failed names no world. The frame time it stretched is still not play.
		if (LevelLoadStartSeconds >= 0.0)
		{
			LevelLoadStartSeconds = -1.0;
			PerformanceTimeline.LeaveOutFirstFrameAfter(GetEngineFrameNumber());
		}
		return;
	}
	NoteLevelLoaded(LoadedWorld->GetGameInstance(), MapNameOf(LoadedWorld));
}

void UProtokitePlaytestSubsystem::NoteLevelLoadStarted(const UGameInstance* LoadingGameInstance)
{
	// The engine announces every game instance's loads; while playing in the editor, several run side by side.
	if (LoadingGameInstance == nullptr || LoadingGameInstance != GetGameInstance())
	{
		return;
	}
	LevelLoadStartSeconds = FPlatformTime::Seconds();
}

void UProtokitePlaytestSubsystem::NoteLevelLoaded(const UGameInstance* LoadingGameInstance, const FString& MapName)
{
	if (LoadingGameInstance == nullptr || LoadingGameInstance != GetGameInstance())
	{
		return;
	}

	FFlockCommandData Properties;
	Properties.Set(TEXT("map"), MapName);
	if (!CurrentMapName.IsEmpty())
	{
		Properties.Set(TEXT("previous_map"), CurrentMapName);
	}
	// A load that held the game up reports how long it took, and the frame time that carries it is left out. The load
	// runs inside the engine's update, before this engine frame hands over a frame time measured before the load began,
	// so the next engine frame's time is the stretched one. A seamless travel keeps frames coming while it loads, so it
	// has neither.
	if (LevelLoadStartSeconds >= 0.0)
	{
		Properties.Set(TEXT("load_seconds"), RoundToHundredths(FPlatformTime::Seconds() - LevelLoadStartSeconds));
		LevelLoadStartSeconds = -1.0;
		PerformanceTimeline.LeaveOutFirstFrameAfter(GetEngineFrameNumber());
	}
	CurrentMapName = MapName;
	SendPlaytestEvent(ProtokitePlaytestEvents::LevelLoaded, Properties);
}

bool UProtokitePlaytestSubsystem::SendPlaytestEvent(const FString& EventName, const FFlockCommandData& Properties)
{
	if (!IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::HeavyAnalytics))
	{
		return false;
	}
	FFlockAnalyticsProvider* Analytics = Flock.IsValid() ? Flock->GetAnalyticsProvider() : nullptr;
	return Analytics != nullptr && Analytics->TrackEvent(EventName, Properties, ProtokitePlaytestEvents::Category);
}

uint64 UProtokitePlaytestSubsystem::GetEngineFrameNumber() const
{
	return TestEngineFrameNumberReader ? TestEngineFrameNumberReader() : GFrameCounter;
}

bool UProtokitePlaytestSubsystem::IsRecordingVideo() const
{
	return VideoRecording.IsValid() && VideoRecording->IsCapturing();
}

bool UProtokitePlaytestSubsystem::StartVideoRecording()
{
	FString WhyNot;
	if (bDeinitializing)
	{
		WhyNot = TEXT("the game is closing");
	}
	else if (VideoRecording.IsValid())
	{
		WhyNot = IsRecordingVideo() ? TEXT("one is already recording. StopVideoRecording stops it")
			: TEXT("the last one is still being saved. Try again on a later frame");
	}
	else if (Status != EProtokitePlaytestStatus::Ready)
	{
		WhyNot = DescribePlaytestStatus(Status);
	}
	else if (!ProtokitePlaytestConsent::AllowsVideoRecording(GetPlaytestConsent()))
	{
		WhyNot = TEXT("the player's answer does not allow recording the screen");
	}
	else if (!PlaytestConfig.IsFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording))
	{
		WhyNot = TEXT("this playtest does not record video. Turn video recording on for it on the Protokite dashboard");
	}
	else if (!VideoRecordingUnavailableReason.IsEmpty())
	{
		WhyNot = VideoRecordingUnavailableReason;
	}
	if (!WhyNot.IsEmpty())
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("No video recording is started: %s."), *WhyNot);
		return false;
	}

	bPlaytestRecordingAskedFor = true;
	UpdateVideoRecording();
	if (VideoRecording.IsValid())
	{
		return true;
	}
	if (IsWaitingToStartVideoRecording())
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("The video recording starts once this game instance has a viewport to record and no other copy of the game is making room for its own."));
		return true;
	}
	// The attempt logged why it did not start: no room in Recordings Disk Budget, or the recording could not be opened.
	return false;
}

bool UProtokitePlaytestSubsystem::StopVideoRecording()
{
	if (!IsRecordingVideo())
	{
		return false;
	}
	VideoRecording->StopCapturing(EProtokitePlaytestVideoStopReason::StoppedByGame);
	return true;
}

bool UProtokitePlaytestSubsystem::CanSendTheRecording() const
{
	// The same conditions SaveVideoRecordingSession writes a session.json under, because that file is the only thing
	// that gives a finished recording somewhere to go. Asking anything weaker offers a player a button that stops
	// their recording and sends nothing.
	return IsRecordingVideo()
		&& VideoRecordingRun.IsValid()
		&& VideoRecordingRun->GetKind() == EProtokitePlaytestRecordingKind::Playtest
		&& IsPlaytestSessionOpen();
}

bool UProtokitePlaytestSubsystem::StopVideoRecordingAndUploadIt()
{
	if (!IsRecordingVideo())
	{
		return false;
	}
	// Finished here and now rather than left to the writer thread, because the upload needs the whole file: a link is
	// asked for only once there is a finished recording to send.
	FinishVideoRecordingNow(EProtokitePlaytestVideoStopReason::StoppedByGame);
	return true;
}

bool UProtokitePlaytestSubsystem::StartTestVideoRecording(double Seconds)
{
#if UE_BUILD_SHIPPING
	return false;
#else
	if (Seconds <= 0.0)
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("No test video is recorded: it needs a length above 0 seconds, and %.2f was asked for."), Seconds);
		return false;
	}
	// The launch's one recording belongs to the playtest; a test video would take its place and cut it short.
	if (IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording))
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("No test video is recorded: this launch records video for its playtest."));
		return false;
	}
	if (VideoRecording.IsValid() || bTestVideoStartedThisLaunch)
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("No test video is recorded: %s, and a launch records one video."),
			IsRecordingVideo() ? TEXT("a video is already being recorded") : TEXT("this launch has already recorded one"));
		return false;
	}
	if (!VideoRecordingUnavailableReason.IsEmpty())
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("No test video is recorded: %s."), *VideoRecordingUnavailableReason);
		return false;
	}

	bTestVideoRequested = true;
	TestVideoSeconds = Seconds;
	UpdateVideoRecording();
	if (VideoRecording.IsValid())
	{
		return true;
	}
	if (IsWaitingToStartVideoRecording())
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("The test video starts once this game instance has a viewport to record and no other copy of the game is making room for its own."));
		return true;
	}
	return false;
#endif
}

void UProtokitePlaytestSubsystem::WaitUntilVideoWrittenForTesting()
{
	if (VideoRecording.IsValid())
	{
		VideoRecording->WaitUntilWritten();
	}
}

bool UProtokitePlaytestSubsystem::IsVideoRecordingInProgressStillWanted() const
{
	// A subsystem that has shut down records nothing, whatever asked for it.
	if (Status == EProtokitePlaytestStatus::Stopped)
	{
		return false;
	}
	return VideoRecordingRun.IsValid() && VideoRecordingRun->GetKind() == EProtokitePlaytestRecordingKind::Playtest
		? IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording)
		: bTestVideoRequested || IsRecordVideoInPlayInEditorOn();
}

bool UProtokitePlaytestSubsystem::IsRecordVideoInPlayInEditorOn() const
{
#if WITH_EDITOR
	const UGameInstance* GameInstance = GetGameInstance();
	if (!GIsEditor || GEngine == nullptr || GameInstance == nullptr || !GetDefault<UProtokitePlaytestLocalSettings>()->bRecordVideoInPlayInEditor)
	{
		return false;
	}
	// Only this game instance's own world counts: a game run from the editor binary with -game is not playing in the editor.
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		if (Context.OwningGameInstance == GameInstance)
		{
			return Context.WorldType == EWorldType::PIE;
		}
	}
#endif
	return false;
}

bool UProtokitePlaytestSubsystem::IsWaitingToStartVideoRecording() const
{
	// One recording at a time, a saving one included.
	if (VideoRecording.IsValid() || !VideoRecordingUnavailableReason.IsEmpty() || Status == EProtokitePlaytestStatus::Stopped)
	{
		return false;
	}
	// A playtest that records video has the screen to itself: a test video or Record Video In Play In Editor never takes its place.
	if (IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording))
	{
		return bPlaytestRecordingAskedFor;
	}
	return !bTestVideoStartedThisLaunch && (bTestVideoRequested || IsRecordVideoInPlayInEditorOn());
}

void UProtokitePlaytestSubsystem::UpdateVideoRecording()
{
	if (VideoRecording.IsValid())
	{
		// A recording that has already stopped ignores this.
		if (!IsVideoRecordingInProgressStillWanted())
		{
			VideoRecording->StopCapturing(EProtokitePlaytestVideoStopReason::PlaytestStopped);
		}
	}
	else if (IsWaitingToStartVideoRecording())
	{
		StartVideoRecordingWhenPossible();
	}
	UpdateVideoPump();
}

void UProtokitePlaytestSubsystem::StartVideoRecordingWhenPossible()
{
	const bool bForThePlaytest = IsPlaytestFeatureEnabled(ProtokitePlaytestFeatures::VideoRecording);
	FProtokitePlaytestVideoSettings Settings = FProtokitePlaytestVideoSettings::FromProjectSettings(*GetDefault<UProtokitePlaytestSettings>());
	const int64 SizeLimitBytes = Settings.MaxBytes;
	if (bTestVideoRequested && !bForThePlaytest)
	{
		Settings.MaxSeconds = FMath::Min(Settings.MaxSeconds, TestVideoSeconds);
		// What it may grow to is counted as taken by every other copy of the game, so no more than it needs. The first picture
		// of a detailed screen is far bigger than the bitrate allows for, which only a video this short notices.
		constexpr int64 FirstPictureBytes = 2 * 1024 * 1024;
		Settings.MaxBytes = FMath::Min(SizeLimitBytes, Settings.BytesToMakeRoomFor() + FirstPictureBytes);
	}

	const FString RecordingsFolder = GetVideoRecordingsFolder();

	// Held until this recording's run exists, and asked for again next frame while another copy of the game has it. That
	// takes a moment, so a copy that hangs holds this recording up no longer than this.
	constexpr double LongestWaitForAnotherCopySeconds = 5.0;
	const TUniquePtr<IFileHandle> MakingRoom = FProtokitePlaytestRecordingsFolder::HoldWhileMakingRoom(RecordingsFolder);
	// With no lock there is no other copy: the folder cannot be written, which starting the recording below says.
	if (!MakingRoom.IsValid()
		&& IFileManager::Get().FileExists(*FPaths::Combine(RecordingsFolder, FProtokitePlaytestRecordingsFolder::MakingRoomLockFileName)))
	{
		const double Now = GetSessionClockSeconds();
		WaitingToMakeRoomSince = WaitingToMakeRoomSince.Get(Now);
		if (Now - WaitingToMakeRoomSince.GetValue() < LongestWaitForAnotherCopySeconds)
		{
			return;
		}
	}

	FString WhyNot;
	const TSharedPtr<IProtokitePlaytestVideoFrameSource> Source = TestVideoFrameSourceFactory
		? TestVideoFrameSourceFactory(Settings.MaxVideoSize, WhyNot)
		: FProtokitePlaytestGameViewportFrameSource::Create(GetGameInstance(), Settings.MaxVideoSize, WhyNot);
	if (!Source.IsValid())
	{
		// No reason means the game viewport is not there yet, and the next frame asks again. A reason does not change
		// during a launch, so it is logged once and never asked again.
		if (!WhyNot.IsEmpty())
		{
			VideoRecordingUnavailableReason = WhyNot;
			UE_LOG(LogProtokitePlaytest, Warning, TEXT("No video is recorded this launch: %s. Everything else in the playtest carries on."), *WhyNot);
		}
		return;
	}

	const FString WhyRecording = bForThePlaytest ? TEXT("for the playtest")
		: bTestVideoRequested ? TEXT("as a test video") : TEXT("because Record Video In Play In Editor is on");

	// One attempt each time a recording is asked for, whether or not it starts; a test video gets one a launch.
	if (bForThePlaytest)
	{
		bPlaytestRecordingAskedFor = false;
	}
	else
	{
		bTestVideoStartedThisLaunch = true;
	}

	const EProtokitePlaytestRecordingKind NewKind = bForThePlaytest ? EProtokitePlaytestRecordingKind::Playtest : EProtokitePlaytestRecordingKind::TestVideo;
	const FProtokitePlaytestRecordingsRoom Room = FProtokitePlaytestRecordingsFolder::MakeRoom(RecordingsFolder, Settings.DiskBudgetBytes,
		Settings.BytesToMakeRoomFor(), NewKind);
	const int64 BudgetMb = Settings.DiskBudgetBytes / (1024 * 1024);
	for (const FString& Deleted : Room.PlaytestRecordingsDeleted)
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("Deleted %s, the oldest playtest recording not yet uploaded, to make room for this launch's recording inside Recordings Disk Budget (MB), %lld MB."),
			*Deleted, BudgetMb);
	}
	for (const FString& Deleted : Room.TestVideosDeleted)
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("Deleted the test video %s, the oldest kept, to make room for this launch's recording inside Recordings Disk Budget (MB), %lld MB."),
			*Deleted, BudgetMb);
	}
	if (Room.BytesLeftInBudget < FProtokitePlaytestRecordingsFolder::SmallestRoomForARecording)
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("No video is recorded: the recordings in %s take %.1f MB of Recordings Disk Budget (MB), %lld MB, and none of them can be deleted now, because their games are still running, they are this launch's own not yet uploaded, or another program is using them. The budget is in Project Settings > Plugins > Protokite Playtest Settings."),
			*RecordingsFolder, Room.BytesUsed / (1024.0 * 1024.0), BudgetMb);
		return;
	}

	// The recording may grow as far as the budget has left, up to its size limit, and its folder says how far, so a launch
	// making room meanwhile counts it at that size.
	const bool bBudgetCutsItShorter = Room.BytesLeftInBudget < Settings.MaxBytes;
	Settings.MaxBytes = FMath::Min(Settings.MaxBytes, Room.BytesLeftInBudget);
	FString StartError;
	VideoRecordingRun = FProtokitePlaytestRecordingRun::Create(RecordingsFolder, NewKind, Settings.MaxBytes, StartError);
	if (VideoRecordingRun.IsValid())
	{
		VideoRecording = FProtokitePlaytestVideoRecording::Start(Source.ToSharedRef(), Settings, VideoRecordingRun->GetVideoFilePath(), StartError,
			TestBeforeEachVideoEncode, TestBeforeEachVideoWrite);
	}
	if (!VideoRecording.IsValid())
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("No video is recorded: the recording could not start, because %s."), *StartError);
		return;
	}

	const FIntPoint FrameSize = Source->GetFrameSize();
	const FString CutShorter = bBudgetCutsItShorter
		? FString::Printf(TEXT(" (Recording Size Limit (MB) is %lld MB, but Recordings Disk Budget (MB) has only this much left)"), SizeLimitBytes / (1024 * 1024))
		: FString();
	UE_LOG(LogProtokitePlaytest, Log, TEXT("Recording video %s to %s, at %dx%d and %d frames a second. It stops after %.0f seconds of play, before the file passes %.1f MB%s, or when the game stops it."),
		*WhyRecording, *VideoRecordingRun->GetVideoFilePath(), FrameSize.X, FrameSize.Y, Settings.FramesPerSecond, Settings.MaxSeconds,
		Settings.MaxBytes / (1024.0 * 1024.0), *CutShorter);

	// The Protokite session may have started while the recording waited for the game viewport.
	SaveVideoRecordingSession();
}

FString UProtokitePlaytestSubsystem::GetVideoRecordingsFolder() const
{
	return TestVideoRecordingFolder.IsEmpty() ? FProtokitePlaytestRecordingsFolder::GetDefaultPath() : TestVideoRecordingFolder;
}

void UProtokitePlaytestSubsystem::FinishWhatEndedRunsLeftInRecordingsFolder()
{
	// Finishing a recording a crash cut off reads every frame's header: measured, 0.4 to 2.1 s for an hour's recording. So
	// it runs on a thread of its own and never holds up the game's start. A run it works on is held by it meanwhile, so a
	// recording that starts before it is done counts that run and never deletes it.
	const FString RecordingsFolder = GetVideoRecordingsFolder();
	RecordingsFolderFinished = Async(EAsyncExecution::Thread, [RecordingsFolder, BeforeFinishing = TestBeforeFinishingWhatEndedRunsLeft]()
	{
		if (BeforeFinishing)
		{
			BeforeFinishing();
		}
		const FProtokitePlaytestWhatEndedRunsLeft Result = FProtokitePlaytestRecordingsFolder::FinishWhatEndedRunsLeft(RecordingsFolder);
		if (Result.RecordingsWaitingToUpload > 0 || Result.InterruptedRecordingsFinished > 0 || Result.RecordingsWithoutASessionDeleted > 0)
		{
			UE_LOG(LogProtokitePlaytest, Log, TEXT("Earlier launches left recordings in %s: %d playtest recordings not yet uploaded are kept, waiting to be uploaded; %d recordings cut off when their game ended were finished with every whole frame they held; and %d playtest recordings were deleted, because no Protokite session started for them to be uploaded to."),
				*RecordingsFolder, Result.RecordingsWaitingToUpload, Result.InterruptedRecordingsFinished, Result.RecordingsWithoutASessionDeleted);
		}
		if (Result.FilesLeftForTheNextLaunch.Num() > 0)
		{
			UE_LOG(LogProtokitePlaytest, Warning, TEXT("%d recording files that earlier launches left could not be finished or deleted, and the next launch tries again (is another program using them?): %s."),
				Result.FilesLeftForTheNextLaunch.Num(), *FString::Join(Result.FilesLeftForTheNextLaunch, TEXT(", ")));
		}
	});
}

void UProtokitePlaytestSubsystem::WaitUntilRecordingsFolderFinishedForTesting()
{
	if (RecordingsFolderFinished.IsValid())
	{
		RecordingsFolderFinished.Wait();
	}
}

void UProtokitePlaytestSubsystem::SaveVideoRecordingSession()
{
	// Only a playtest recording is uploaded, and only to a session open while it records: one recorded after an end goes
	// to the next session.
	if (!IsPlaytestSessionOpen() || PlaytestSessionId.IsEmpty())
	{
		return;
	}

	// The address and Game Version ID the session started with, whatever the Flock SDK was initialized with since: Protokite
	// finds the session's playtest from that version. The API key is never saved; a later launch sends its own.
	FProtokitePlaytestRecordingSession Session;
	Session.ProtokiteSessionId = PlaytestSessionId;
	Session.ProtokiteApiUrl = PlaytestSessionApiUrl;
	Session.FlockGameVersionId = PlaytestSessionHeaders.FindRef(TEXT("X-Game-Version-ID"));
	const auto SaveSessionBeside = [&Session](FProtokitePlaytestRecordingRun& Run)
	{
		FString Error;
		if (!Run.SaveSession(Session, Error))
		{
			UE_LOG(LogProtokitePlaytest, Warning, TEXT("The Protokite session a recording belongs to could not be saved beside it, so it cannot be uploaded: %s."),
				*Error);
			return false;
		}
		return true;
	};
	if (VideoRecordingRun.IsValid() && VideoRecordingRun->GetKind() == EProtokitePlaytestRecordingKind::Playtest)
	{
		SaveSessionBeside(*VideoRecordingRun);
	}

	// Recordings that finished while no session was open go to this one (owner, 2026-11-19).
	const TArray<TSharedRef<FProtokitePlaytestRecordingRun>> Waiting = MoveTemp(RecordingRunsWaitingForASession);
	for (const TSharedRef<FProtokitePlaytestRecordingRun>& Run : Waiting)
	{
		if (SaveSessionBeside(*Run))
		{
			UploadThisLaunchsRecording(Run);
		}
		else
		{
			RecordingRunsWaitingForASession.Add(Run);
		}
	}
}

void UProtokitePlaytestSubsystem::UpdateVideoPump()
{
	// Ticks while a recording captures or its file is being written, and while one waits for the game viewport.
	const bool bShouldTick = VideoRecording.IsValid() || IsWaitingToStartVideoRecording();
	if (!IsWaitingToStartVideoRecording())
	{
		// The next recording asked for waits its own time for another copy of the game.
		WaitingToMakeRoomSince.Reset();
	}
	if (bShouldTick == VideoPump.IsRunning())
	{
		return;
	}
	if (bShouldTick)
	{
		VideoFrameHandle = VideoPump.OnTick.AddUObject(this, &UProtokitePlaytestSubsystem::HandleVideoFrame);
		VideoBackgroundChangedHandle = VideoPump.OnBackgroundChanged.AddUObject(this, &UProtokitePlaytestSubsystem::HandleVideoBackgroundChanged);
		VideoPump.Start();
		return;
	}
	VideoPump.Stop();
	VideoPump.OnTick.Remove(VideoFrameHandle);
	VideoPump.OnBackgroundChanged.Remove(VideoBackgroundChangedHandle);
	VideoFrameHandle.Reset();
	VideoBackgroundChangedHandle.Reset();
}

void UProtokitePlaytestSubsystem::HandleVideoFrame(float FrameSeconds)
{
	if (!VideoRecording.IsValid())
	{
		UpdateVideoRecording();
		return;
	}
	// A recording that has stopped capturing takes no frame; it is only waited on.
	const TOptional<EProtokitePlaytestVideoStopReason> StopReason = VideoRecording->AddFrame(FrameSeconds);
	if (StopReason.IsSet())
	{
		VideoRecording->StopCapturing(StopReason.GetValue());
	}
	if (VideoRecording.IsValid() && VideoRecording->HasFinishedWriting())
	{
		ApplyFinishedVideoRecording();
	}
}

void UProtokitePlaytestSubsystem::HandleVideoBackgroundChanged(bool /*bBackgrounded*/)
{
	// The ticker passes on no frames while the game is away, so the first frame time after the return carries that time.
	if (VideoRecording.IsValid())
	{
		VideoRecording->LeaveOutNextFrame();
	}
}

void UProtokitePlaytestSubsystem::ApplyFinishedVideoRecording()
{
	const FProtokitePlaytestVideoRecordingSummary Summary = VideoRecording->GetSummary();
	VideoRecording.Reset();

	if (!Summary.Error.IsEmpty() && Summary.FilePath.IsEmpty())
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The video recording could not be written, so no finished file was kept: %s. It had stopped because %s."),
			*Summary.Error, *DescribeVideoStopReason(Summary.StopReason));
	}
	else if (!Summary.Error.IsEmpty())
	{
		FinishedVideoRecordingPath = Summary.FilePath;
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The video recording could not be written to the end: %s. The %d frames written before, %.1f seconds, are kept in %s."),
			*Summary.Error, Summary.FramesWritten, Summary.VideoSeconds, *Summary.FilePath);
	}
	else if (Summary.FilePath.IsEmpty())
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("The video recording stopped because %s before any frame was captured, so no file was kept."),
			*DescribeVideoStopReason(Summary.StopReason));
	}
	else
	{
		FinishedVideoRecordingPath = Summary.FilePath;
		UE_LOG(LogProtokitePlaytest, Log, TEXT("Video saved to %s: %.1f seconds, %d frames, %.1f MB. It stopped because %s. Encoding took %.2f ms a frame on average and %.2f ms at most; a frame waited at most %.0f ms to be encoded, and one write took at most %.2f ms; %d frames were dropped because encoding fell behind, %d because writing the file fell behind, and %d capture times passed while earlier frames were still on their way. The file is VP9 video in a WebM file, which a browser plays with nothing installed."),
			*Summary.FilePath, Summary.VideoSeconds, Summary.FramesWritten, Summary.BytesWritten / (1024.0 * 1024.0),
			*DescribeVideoStopReason(Summary.StopReason), Summary.AverageEncodeMs, Summary.LongestEncodeMs,
			Summary.LongestWaitToEncodeMs, Summary.LongestWriteMs, Summary.FramesDroppedBecauseEncodingFellBehind,
			Summary.FramesDroppedBecauseWritingFellBehind, Summary.FramesNotReadyInTime);
	}
	// Finished, it counts at the size it is: this launch may hold several finished recordings until it ends.
	if (VideoRecordingRun.IsValid())
	{
		VideoRecordingRun->ReleaseReservation();
	}
	// The ticker is settled first, so whoever hears how the upload went finds the recording fully put away.
	UpdateVideoPump();
	if (!VideoRecordingRun.IsValid() || VideoRecordingRun->GetKind() != EProtokitePlaytestRecordingKind::Playtest)
	{
		// Not raised: there was no playtest recording, so nobody is waiting to hear about one.
		UE_LOG(LogProtokitePlaytest, Verbose, TEXT("There is no playtest recording to upload; a test video is never uploaded."));
		return;
	}
	// Held until shutdown, but no longer the recording in progress: the next one gets a run of its own.
	const TSharedRef<FProtokitePlaytestRecordingRun> Run = VideoRecordingRun.ToSharedRef();
	FinishedRecordingRuns.Add(Run);
	VideoRecordingRun.Reset();
	if (bRecordingInProgressTakenBack)
	{
		bRecordingInProgressTakenBack = false;
		DeleteRecordingTakenBack(Run);
		return;
	}
	UploadThisLaunchsRecording(Run);
}

TSharedRef<FProtokitePlaytestRecordingUploads> UProtokitePlaytestSubsystem::GetOrCreateRecordingUploads()
{
	if (!RecordingUploads.IsValid())
	{
		const TSharedRef<IFlockLogger> Logger = MakeShared<FProtokitePlaytestLogger>();
		const TSharedRef<IFlockFileUploader> Uploader = TestFileUploader.IsValid()
			? TestFileUploader.ToSharedRef()
			: FlockCreateHttpFileUploader(Logger);
		RecordingUploads = MakeShared<FProtokitePlaytestRecordingUploads>(GetOrCreateProtokiteClient(), Uploader, Logger);
		// A whole recording is up to a gigabyte and a half, so it gets no request timeout: the ordinary thirty seconds
		// would end every upload that matters.
		RecordingUploads->UploadTimeoutSeconds = 0.f;
	}
	return RecordingUploads.ToSharedRef();
}

void UProtokitePlaytestSubsystem::TakeBackThisPlayersRecordings()
{
	if (VideoRecordingRun.IsValid() && VideoRecordingRun->GetKind() == EProtokitePlaytestRecordingKind::Playtest)
	{
		// Its file is still being written, so it is deleted once finished, whatever the player has answered by then.
		bRecordingInProgressTakenBack = true;
		VideoRecordingRun->ForgetSession();
	}
	for (const TSharedRef<FProtokitePlaytestRecordingRun>& Run : TArray<TSharedRef<FProtokitePlaytestRecordingRun>>(FinishedRecordingRuns))
	{
		const bool bWaitingForASession = RecordingRunsWaitingForASession.Remove(Run) > 0;
		if (!bWaitingForASession && !(IsPlaytestSessionOpen()
			&& Run->LoadSession().ProtokiteSessionId.Equals(PlaytestSessionId, ESearchCase::CaseSensitive)))
		{
			continue;
		}
		if (RecordingRunsBeingUploaded.Remove(Run) > 0)
		{
			// Its file is being read, so it is deleted once that attempt answers. Its session goes now: a game that closes first
			// leaves nothing a later launch would send.
			Run->ForgetSession();
			continue;
		}
		DeleteRecordingTakenBack(Run);
	}
}

void UProtokitePlaytestSubsystem::DeleteRecordingTakenBack(const TSharedRef<FProtokitePlaytestRecordingRun>& Run)
{
	// First, so a file that cannot be deleted now is deleted by a later launch rather than sent by it.
	const bool bNeverSent = Run->ForgetSession();
	TArray<FString> FilesLeft;
	const bool bDeleted = Run->DeleteEverything(FilesLeft);
	if (FinishedVideoRecordingPath == Run->GetVideoFilePath())
	{
		FinishedVideoRecordingPath.Empty();
	}
	if (bDeleted)
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("The player asked for the screen not to be recorded, so what had been recorded this launch was deleted instead of uploaded."));
	}
	else
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The player asked for the screen not to be recorded, and what had been recorded this launch could not all be deleted: %s. %s"),
			*FString::Join(FilesLeft, TEXT(", ")), bNeverSent ? TEXT("It is not uploaded.")
				: TEXT("A later launch would upload it: close whatever has these files open and delete them."));
	}
}

void UProtokitePlaytestSubsystem::UploadThisLaunchsRecording(const TSharedRef<FProtokitePlaytestRecordingRun>& Run)
{
	// Every way out of here says why, in the log and, where an upload was waited for, on OnRecordingUploadChanged. They were
	// all silent once, and a player who had asked for their recording was told it was on its way while nothing happened and
	// the log held no reason -- which is worse than either.

	// Checked before the game is closing, not after: a recording kept through a shutdown is one a later launch sends,
	// and the session saved beside it is what tells that launch where. Only deleting it now honours the answer. Not
	// raised (owner, 2026-11-19): no upload began, and the answer is the player's or the game's own doing.
	if (!ProtokitePlaytestConsent::AllowsVideoRecording(GetPlaytestConsent()))
	{
		DeleteRecordingTakenBack(Run);
		return;
	}

	if (bDeinitializing)
	{
		// A whole recording cannot be sent inside a shutdown, and the run is about to be let go of. It stays on disk
		// and a later launch pushes it, which is what D10 is for.
		// Not raised: the game is closing, so nothing it would tell could act on the answer, and its handlers would run
		// against objects being torn down.
		UE_LOG(LogProtokitePlaytest, Log, TEXT("The recording is not being uploaded now, because the game is closing. A later launch sends it."));
		return;
	}
	// Nothing is on disk to keep or send, so nothing is raised: no upload began.
	if (!IFileManager::Get().FileExists(*Run->GetVideoFilePath()))
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The recording cannot be uploaded: no finished file was kept."));
		return;
	}

	const FProtokitePlaytestRecordingSession Session = Run->LoadSession();
	if (Session.IsEmpty())
	{
		RecordingRunsWaitingForASession.AddUnique(Run);
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The recording cannot be uploaded yet: no Protokite session is open for it, "
			"so it has nowhere to go. A Protokite session starts once a player signs in and their Flock session reaches the "
			"server, and StartPlaytestSession starts one when Start Session And Recording Automatically is off or the last one "
			"was ended. The recording is kept: it is uploaded to the next session started this launch, and if none is, the "
			"next launch deletes it."));
		RaiseUploadChanged(EProtokitePlaytestUploadState::Kept, FString(), false, 0,
			TEXT("No Protokite session is open for the recording yet, so it waits for the next one started."));
		return;
	}
	if (!Flock.IsValid() || !Flock->IsInitialized())
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The recording cannot be uploaded while the Flock SDK is not running. It is kept "
			"for a later launch."));
		RaiseUploadChanged(EProtokitePlaytestUploadState::Kept, Session.ProtokiteSessionId, false, 0,
			TEXT("The Flock SDK is not running; the recording is kept for a later launch."));
		return;
	}

	// An upload to the open session holds back the game's end of it until it has an answer.
	const bool bToTheOpenSession = SessionState == EProtokitePlaytestSessionState::Started && Session.ProtokiteSessionId == PlaytestSessionId;
	if (bToTheOpenSession)
	{
		++UploadsToTheSessionUnanswered;
	}
	UE_LOG(LogProtokitePlaytest, Log, TEXT("Uploading this launch's recording to Protokite session %s."), *Session.ProtokiteSessionId);
	// Before the game hears of it: a handler may set the player's no.
	RecordingRunsBeingUploaded.Add(Run);
	RaiseUploadChanged(EProtokitePlaytestUploadState::Started, Session.ProtokiteSessionId, false);
	const TWeakObjectPtr<UProtokitePlaytestSubsystem> WeakThis(this);
	GetOrCreateRecordingUploads()->UploadOne(Run, Session, Flock->GetRequestHeaders(),
		[WeakThis, bToTheOpenSession, Run, SessionId = Session.ProtokiteSessionId](FProtokitePlaytestRecordingUploadOutcome Outcome)
		{
			UProtokitePlaytestSubsystem* Self = WeakThis.Get();
			const bool bTakenBack = Self != nullptr && !Self->bDeinitializing && Self->RecordingRunsBeingUploaded.Remove(Run) == 0;
			if (Outcome.bUploaded)
			{
				UE_LOG(LogProtokitePlaytest, Log, TEXT("The recording was uploaded and is no longer kept on disk."));
			}
			else if (bTakenBack)
			{
				Self->DeleteRecordingTakenBack(Run);
				Outcome.Error = TEXT("The player asked for the screen not to be recorded, so the recording is deleted instead of uploaded.");
			}
			else
			{
				UE_LOG(LogProtokitePlaytest, Warning, TEXT("The recording was not uploaded, so it is kept for a later launch to push: %s"),
					*Outcome.Error);
			}
			// Nothing is raised into a game that is closing; its end has already gone.
			if (Self == nullptr || Self->bDeinitializing)
			{
				return;
			}
			if (bToTheOpenSession)
			{
				--Self->UploadsToTheSessionUnanswered;
			}
			// The end goes first, so a handler that starts the next session on this answer is not refused as still ending.
			Self->SendTheEndOnceUploadsAnswer();
			Self->RaiseUploadAnswered(SessionId, false, Outcome);
		},
		[WeakThis, Run]()
		{
			const UProtokitePlaytestSubsystem* Self = WeakThis.Get();
			return Self != nullptr && Self->RecordingRunsBeingUploaded.Contains(Run)
				&& ProtokitePlaytestConsent::AllowsVideoRecording(Self->GetPlaytestConsent());
		});
}

void UProtokitePlaytestSubsystem::StartUploadingWhatEarlierLaunchesLeft()
{
	if (bStartedUploadingWhatEarlierLaunchesLeft || WaitingToUploadEarlierRecordings.IsValid())
	{
		return;
	}

	// Two things have to be true first, and they finish in no fixed order: Flock has to have initialized, because the
	// API key comes from this launch and never from the saved session, and the launch pass has to have finished with
	// the folder, because it is what turns a cut-off recording into one worth sending.
	TWeakObjectPtr<UProtokitePlaytestSubsystem> WeakThis(this);
	WaitingToUploadEarlierRecordings = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
		[WeakThis](float) -> bool
		{
			UProtokitePlaytestSubsystem* Self = WeakThis.Get();
			if (Self == nullptr || Self->bDeinitializing)
			{
				return false;
			}
			if (!Self->Flock.IsValid() || !Self->Flock->IsInitialized())
			{
				return true;
			}
			if (Self->RecordingsFolderFinished.IsValid() && !Self->RecordingsFolderFinished.IsReady())
			{
				return true;
			}

			// Forms kept from an earlier launch go out first, and go whatever the player's answer is: a form was typed
			// and sent by the player themselves, which is what they are told when they answer -- the consent question
			// covers what the playtest collects on its own, never what somebody chose to send.
			Self->SendFormsKeptFromEarlierLaunches();

			// **Nothing of an earlier launch's goes out while this launch's question is still on screen.** The answer is
			// seconds away, and sending first would mean a player who then asks for nothing had their last session's
			// video uploaded while they were reading the question. Only that one status waits: a build with playtesting
			// switched off, or one that asks nobody, never reaches it, and stranding those recordings is exactly what
			// pushing them exists to prevent.
			if (Self->Status == EProtokitePlaytestStatus::WaitingForPlayerConsent)
			{
				return true;
			}

			// A player who has asked for nothing to be collected is not sent what earlier launches left, although those
			// launches recorded it with their permission. It keeps waiting rather than giving up for the launch, so a
			// player who changes their mind from their own menu has them sent then instead of a launch later.
			if (Self->GetPlaytestConsent() == EProtokitePlaytestConsentChoice::Nothing)
			{
				if (!Self->bLoggedNotPushingWhatEarlierLaunchesLeft)
				{
					Self->bLoggedNotPushingWhatEarlierLaunchesLeft = true;
					UE_LOG(LogProtokitePlaytest, Log, TEXT("Nothing an earlier launch left is being sent: the player has asked this playtest to collect nothing. What is waiting stays on disk, and goes only if they change that answer."));
				}
				return true;
			}

			Self->bStartedUploadingWhatEarlierLaunchesLeft = true;
			Self->WaitingToUploadEarlierRecordings.Reset();

			const FString RecordingsFolder = Self->GetVideoRecordingsFolder();
			Self->GetOrCreateRecordingUploads()->UploadEveryOneWaiting(RecordingsFolder, Self->Flock->GetRequestHeaders(),
				[](int32 UploadedCount, int32 LeftCount)
				{
					if (UploadedCount > 0 || LeftCount > 0)
					{
						UE_LOG(LogProtokitePlaytest, Log, TEXT("Recordings earlier launches left: %d uploaded, %d kept for a later launch."),
							UploadedCount, LeftCount);
					}
				},
				[WeakThis](const FString& SessionId)
				{
					UProtokitePlaytestSubsystem* SelfNow = WeakThis.Get();
					if (SelfNow != nullptr && !SelfNow->bDeinitializing)
					{
						SelfNow->RaiseUploadChanged(EProtokitePlaytestUploadState::Started, SessionId, true);
					}
				},
				[WeakThis](const FString& SessionId, const FProtokitePlaytestRecordingUploadOutcome& Outcome)
				{
					UProtokitePlaytestSubsystem* SelfNow = WeakThis.Get();
					if (SelfNow != nullptr && !SelfNow->bDeinitializing)
					{
						SelfNow->RaiseUploadAnswered(SessionId, true, Outcome);
					}
				},
				[WeakThis]()
				{
					const UProtokitePlaytestSubsystem* SelfNow = WeakThis.Get();
					return SelfNow != nullptr && !SelfNow->bDeinitializing && ProtokitePlaytestConsent::IsAnswered(SelfNow->GetPlaytestConsent())
						&& SelfNow->GetPlaytestConsent() != EProtokitePlaytestConsentChoice::Nothing;
				});
			return false;
		}), 0.5f);
}

void UProtokitePlaytestSubsystem::FinishVideoRecordingNow(EProtokitePlaytestVideoStopReason Reason)
{
	if (VideoRecording.IsValid())
	{
		VideoRecording->StopCapturing(Reason);
		VideoRecording->WaitUntilWritten();
		ApplyFinishedVideoRecording();
	}
	UpdateVideoPump();
}

bool UProtokitePlaytestSubsystem::CanOpenFeedbackForm() const
{
	// Whatever the consent answer: a report is the player's own message, which is what the question says.
	return IsThePlaytestLoaded() && PlaytestConfig.HasForm();
}

bool UProtokitePlaytestSubsystem::OpenFeedbackForm()
{
	// Not once Session Length has ended the session either: the session-ended screen stays until the game is closed.
	if (!CanOpenFeedbackForm() || FormWidget.IsValid() || bSessionLengthEndedTheSession)
	{
		return false;
	}
	if (ConsentWidget.IsValid())
	{
		// One panel at a time. The player is being asked what the playtest may collect, which is the question the form
		// itself depends on the answer to.
		UE_LOG(LogProtokitePlaytest, Log, TEXT("The feedback form cannot be opened while the playtest's consent question is on screen."));
		return false;
	}

	UGameInstance* GameInstance = GetGameInstance();
	UGameViewportClient* Viewport = GameInstance != nullptr ? GameInstance->GetGameViewportClient() : nullptr;
	if (Viewport == nullptr)
	{
		// A run that draws nothing -- a dedicated server, or a headless test -- has nowhere to put a form.
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The feedback form cannot be opened: this game instance has no viewport."));
		return false;
	}

	const TSharedRef<SProtokitePlaytestFormWidget> Widget = MakeFeedbackFormWidget();
	FormWidget = Widget;
	ShowPanelOverTheGame(Widget);

	const UProtokitePlaytestSettings* Settings = GetDefault<UProtokitePlaytestSettings>();
	if (Settings->bPauseWhileFeedbackFormIsOpen && !UGameplayStatics::IsGamePaused(this))
	{
		bPausedForTheForm = UGameplayStatics::SetGamePaused(this, true);
	}

	UE_LOG(LogProtokitePlaytest, Log, TEXT("The playtest feedback form is open."));
	return true;
}

EProtokitePlaytestTextLanguage UProtokitePlaytestSubsystem::GetFormLanguageForTesting() const
{
	return GetFormLanguage();
}

EProtokitePlaytestTextLanguage UProtokitePlaytestSubsystem::GetFormLanguage() const
{
	return PlayersTextLanguage.Get(GetDefault<UProtokitePlaytestSettings>()->TextLanguage);
}

TSharedRef<SProtokitePlaytestFormWidget> UProtokitePlaytestSubsystem::MakeFeedbackFormWidget()
{
	return SNew(SProtokitePlaytestFormWidget)
		.Form(PlaytestConfig.Form)
		// Read as each form opens, so a game that changes them between two forms sees the second one follow.
		.Logos(FProtokitePlaytestFormLogos::FromSettings(*GetDefault<UProtokitePlaytestSettings>()))
		.Language(GetFormLanguage())
		.OnLanguageChosen_Lambda([this](EProtokitePlaytestTextLanguage Language)
		{
			// For the rest of the launch: a form opened again and the session-ended screen. The consent question keeps Text Language.
			PlayersTextLanguage = Language;
			UE_LOG(LogProtokitePlaytest, Log, TEXT("The player switched the feedback form to %s."),
				Language == EProtokitePlaytestTextLanguage::Arabic ? TEXT("Arabic") : TEXT("English"));
		})
		.OnSubmitted_Lambda([this](const FProtokitePlaytestFormAnswers& Answers)
		{
			SendFilledInForm(Answers);
			// Closed straight away rather than held open waiting: a form that does not get through is kept and sent by
			// a later launch, so there is nothing for the player to wait for or to do again.
			CloseFeedbackForm();
		})
		.OnClosed_Lambda([this]() { CloseFeedbackForm(); })
		// Offered only when the recording has somewhere to go, never merely because one is running.
		.CanSendRecording_Lambda([this]() { return CanSendTheRecording(); })
		.OnSendRecording_Lambda([this]()
		{
			// The player's own choice, which is the only thing that stops a recording early: opening the form does not.
			UE_LOG(LogProtokitePlaytest, Log, TEXT("The player asked for their recording to be sent."));
			return StopVideoRecordingAndUploadIt();
		});
}

bool UProtokitePlaytestSubsystem::CloseFeedbackForm()
{
	if (!FormWidget.IsValid())
	{
		return false;
	}

	const TSharedRef<SProtokitePlaytestFormWidget> Widget = FormWidget.ToSharedRef();
	FormWidget.Reset();
	HidePanelOverTheGame(Widget);

	if (bPausedForTheForm)
	{
		// Only a pause of this subsystem's own is undone: a game paused for its own reasons stays paused.
		UGameplayStatics::SetGamePaused(this, false);
		bPausedForTheForm = false;
	}

	UE_LOG(LogProtokitePlaytest, Log, TEXT("The playtest feedback form is closed."));

	// Once Session Length is up, the form closing, sent or not, is what ends the session. Not while the game closes:
	// teardown ends the session itself.
	if (bSessionTimeIsUp && !bDeinitializing)
	{
		EndTheSessionForItsLength();
	}
	return true;
}

bool UProtokitePlaytestSubsystem::SendFilledInForm(const FProtokitePlaytestFormAnswers& Answers)
{
	if (!PlaytestConfig.HasForm())
	{
		// Said out loud: a game drawing its own form calls this, and a silent return would read as sent.
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The feedback form cannot be sent: this playtest has no published feedback form loaded."));
		return false;
	}

	FProtokitePlaytestFormSubmission Submission;
	Submission.PlaytestSessionId = PlaytestSessionId;
	Submission.ProtokiteApiUrl = GetDefault<UProtokitePlaytestSettings>()->ProtokiteApiUrl;
	// Protokite takes a form only with the version of the playtest its session belongs to.
	Submission.FlockGameVersionId = PlaytestSessionId.IsEmpty() ? PlaytestGameVersionId : PlaytestSessionHeaders.FindRef(TEXT("X-Game-Version-ID"));

	// The same identity the session was started with, or one resolved now for a form filled in before any session.
	Submission.Identity = PlaytestIdentity;
	if (Submission.Identity.IsEmpty())
	{
		FString WhyNone;
		Submission.Identity = ResolvePlaytestIdentity(WhyNone);
		if (Submission.Identity.IsEmpty())
		{
			// The server refuses a form with nobody to attribute it to, so keeping it would only fail forever.
			UE_LOG(LogProtokitePlaytest, Warning, TEXT("The feedback form cannot be sent: %s"), *WhyNone);
			return false;
		}
	}

	FString AnswersJson;
	const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
		TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&AnswersJson);
	FJsonSerializer::Serialize(Answers.ToWireObject(PlaytestConfig.Form), Writer);
	Submission.AnswersJson = AnswersJson;

	const FProtokitePlaytestFormSpool Spool(FormSpoolFolderForTesting.Get(FProtokitePlaytestFormSpool::GetDefaultFolder()));

	// Written down before it is sent, not after a failure: the game may be closed between the two, and a player's
	// answers are the one thing here that cannot be collected again.
	FString KeepError;
	const FString KeptAt = Spool.Keep(Submission, KeepError);
	if (KeptAt.IsEmpty())
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The feedback form could not be kept while it is sent: %s"), *KeepError);
	}

	if (!Flock.IsValid() || !Flock->IsInitialized())
	{
		if (KeptAt.IsEmpty())
		{
			// Neither kept nor sent: the warning above already says why.
			return false;
		}
		UE_LOG(LogProtokitePlaytest, Log, TEXT("The feedback form is kept until the Flock SDK is running."));
		return true;
	}

	// Claimed while it is sent, so a launch sending what earlier launches kept leaves it alone.
	const TSharedRef<TUniquePtr<IFileHandle>> Claim = MakeShared<TUniquePtr<IFileHandle>>(KeptAt.IsEmpty() ? nullptr : Spool.Claim(KeptAt));
	if (!KeptAt.IsEmpty() && !Claim->IsValid())
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("The feedback form is kept, and another launch of the game is sending it."));
		return true;
	}

	UE_LOG(LogProtokitePlaytest, Log, TEXT("Sending the feedback form."));
	const FString SpoolFolder = Spool.GetDefaultFolder();
	GetOrCreateProtokiteClient()->SubmitFeedbackForm(
		FProtokiteClient::HeadersNamingTheVersion(Flock->GetRequestHeaders(), Submission.FlockGameVersionId), Submission,
		[KeptAt, Claim, SpoolFolderCopy = FormSpoolFolderForTesting.Get(SpoolFolder)]
		(TFlockResult<FProtokitePlaytestFormSubmitResult> Result)
		{
			const FProtokitePlaytestFormSpool Done(SpoolFolderCopy);
			if (Result.IsSuccess())
			{
				if (!KeptAt.IsEmpty())
				{
					Done.Forget(KeptAt);
				}
				FProtokitePlaytestFormSpool::Release(*Claim, KeptAt);
				UE_LOG(LogProtokitePlaytest, Log, TEXT("The feedback form was sent."));
				return;
			}

			// A refusal the server will repeat is not worth keeping: the answers would be sent again at every launch to
			// be turned away again. Anything else -- no network, a server having a moment -- is kept.
			const bool bServerRefusedIt = Result.Error.StatusCode == 422 || Result.Error.StatusCode == 404;
			if (bServerRefusedIt && !KeptAt.IsEmpty())
			{
				Done.Forget(KeptAt);
			}
			FProtokitePlaytestFormSpool::Release(*Claim, KeptAt);
			// Protokite names the question it refused only inside the message, so it is pulled out and said plainly. A
			// player cannot act on it -- the form has closed -- but whoever edited the form can.
			const FString RefusedQuestion = ProtokitePlaytestFindFieldIdInComplaint(Result.Error.ServerMessage);
			UE_LOG(LogProtokitePlaytest, Warning, TEXT("The feedback form was not sent%s%s: %s"),
				bServerRefusedIt ? TEXT("") : TEXT(", and is kept for a later launch"),
				RefusedQuestion.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" (the question '%s' was refused)"), *RefusedQuestion),
				*Result.Error.ToDisplayText());
		});
	return true;
}

void UProtokitePlaytestSubsystem::SendFormsKeptFromEarlierLaunches()
{
	if (bStartedSendingKeptForms || !Flock.IsValid() || !Flock->IsInitialized())
	{
		return;
	}
	bStartedSendingKeptForms = true;

	const FString Folder = FormSpoolFolderForTesting.Get(FProtokitePlaytestFormSpool::GetDefaultFolder());
	const FProtokitePlaytestFormSpool Spool(Folder);
	const TArray<TPair<FString, FProtokitePlaytestFormSubmission>> Waiting = Spool.FindWaiting();
	if (Waiting.Num() == 0)
	{
		return;
	}

	UE_LOG(LogProtokitePlaytest, Log, TEXT("Sending %d feedback form(s) kept from an earlier launch, one at a time."), Waiting.Num());
	SendKeptForm(MakeShared<TArray<TPair<FString, FProtokitePlaytestFormSubmission>>>(Waiting), 0, Flock->GetRequestHeaders(), Folder);
}

namespace
{
	/**
	 * Whether Protokite answered this form itself, so the forms behind it may still go. No answer, a gateway, a limit, a refused
	 * key or a refusal on the way (the route never sends a 403) says nothing about the form, and the rest wait.
	 */
	bool IsAboutThisFormAlone(const FFlockError& Error)
	{
		const int32 Status = Error.StatusCode;
		if (Status > 0)
		{
			return Status != 401 && Status != 403 && Status != 408 && Status != 429 && Status != 502 && Status != 503 && Status != 504;
		}
		return Error.Type == EFlockErrorType::Serialization && Error.Body.TrimStart().StartsWith(TEXT("{"));
	}
}

void UProtokitePlaytestSubsystem::SendKeptForm(TSharedRef<TArray<TPair<FString, FProtokitePlaytestFormSubmission>>> Waiting, int32 Index,
	TMap<FString, FString> LaunchHeaders, FString Folder)
{
	if (!Waiting->IsValidIndex(Index))
	{
		return;
	}
	const TPair<FString, FProtokitePlaytestFormSubmission> Kept = (*Waiting)[Index];
	const TSharedRef<TUniquePtr<IFileHandle>> Claim = MakeShared<TUniquePtr<IFileHandle>>(FProtokitePlaytestFormSpool(Folder).Claim(Kept.Key));
	if (!Claim->IsValid())
	{
		// Another launch is sending it, or has sent it since the folder was read.
		SendKeptForm(Waiting, Index + 1, MoveTemp(LaunchHeaders), MoveTemp(Folder));
		return;
	}

	// This launch's own key, with the Game Version ID the form's own session ran under -- the same swap a kept recording needs,
	// and for the same reason: Protokite finds the playtest from that version.
	const TMap<FString, FString> Headers = FProtokiteClient::HeadersNamingTheVersion(LaunchHeaders, Kept.Value.FlockGameVersionId);

	const TWeakObjectPtr<UProtokitePlaytestSubsystem> WeakThis(this);
	const FString Path = Kept.Key;
	GetOrCreateProtokiteClient()->SubmitFeedbackForm(Headers, Kept.Value,
		[WeakThis, Waiting, Index, LaunchHeaders, Folder, Path, Claim](TFlockResult<FProtokitePlaytestFormSubmitResult> Result)
		{
			const FProtokitePlaytestFormSpool Done(Folder);
			const bool bServerRefusedIt = Result.Error.StatusCode == 422 || Result.Error.StatusCode == 404;
			if (Result.IsSuccess() || bServerRefusedIt)
			{
				// Taken, or refused in a way that will not change. Either way it stops waiting, deleted while still claimed.
				Done.Forget(Path);
			}
			FProtokitePlaytestFormSpool::Release(*Claim, Path);
			if (Result.IsSuccess())
			{
				UE_LOG(LogProtokitePlaytest, Log, TEXT("A kept feedback form was sent."));
			}
			else
			{
				const FString RefusedQuestion = ProtokitePlaytestFindFieldIdInComplaint(Result.Error.ServerMessage);
				UE_LOG(LogProtokitePlaytest, Warning, TEXT("A kept feedback form was not sent%s: %s"),
					RefusedQuestion.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" (the question '%s' was refused)"), *RefusedQuestion),
					*Result.Error.ToDisplayText());
			}
			if (!Result.IsSuccess() && !bServerRefusedIt && !IsAboutThisFormAlone(Result.Error))
			{
				UE_LOG(LogProtokitePlaytest, Log, TEXT("The %d feedback form(s) behind it wait for a later launch."), Waiting->Num() - Index - 1);
				return;
			}
			if (UProtokitePlaytestSubsystem* Self = WeakThis.Get())
			{
				Self->SendKeptForm(Waiting, Index + 1, LaunchHeaders, Folder);
			}
		});
}

bool UProtokitePlaytestSubsystem::IsThePlaytestLoaded() const
{
	// The three statuses a loaded playtest can be in: waiting for the answer, refused, or running.
	return Status == EProtokitePlaytestStatus::WaitingForPlayerConsent
		|| Status == EProtokitePlaytestStatus::PlayerRefusedPlaytest
		|| Status == EProtokitePlaytestStatus::Ready;
}

void UProtokitePlaytestSubsystem::UpdateConsentQuestion()
{
	// Two reasons to have it up: the playtest is waiting for a first answer, or a game asked for it to be put again.
	const bool bWanted = !bDeinitializing && IsThePlaytestLoaded()
		&& (Status == EProtokitePlaytestStatus::WaitingForPlayerConsent || bAskedToChangeConsent);
	if (!bWanted)
	{
		StopWaitingForAViewportToAskIn();
		CloseConsentQuestion();
		return;
	}
	if (ConsentWidget.IsValid())
	{
		return;
	}
	if (OpenConsentQuestion())
	{
		StopWaitingForAViewportToAskIn();
		return;
	}
	// There is nowhere to draw it yet. A game instance gets its viewport when it gets one, so this keeps trying rather
	// than deciding once that the player cannot be asked.
	WaitForAViewportToAskIn();
}

bool UProtokitePlaytestSubsystem::OpenConsentQuestion()
{
	// One panel at a time, and the form is the player's own doing, so it is never taken away from under them. Nothing
	// is said here: whoever asked has already been told. The session-ended screen is never covered either.
	if (FormWidget.IsValid() || bSessionLengthEndedTheSession)
	{
		return false;
	}

	UGameInstance* GameInstance = GetGameInstance();
	UGameViewportClient* Viewport = GameInstance != nullptr ? GameInstance->GetGameViewportClient() : nullptr;
	if (Viewport == nullptr || !FSlateApplication::IsInitialized())
	{
		if (!bLoggedNowhereToAskForConsent)
		{
			bLoggedNowhereToAskForConsent = true;
			// Both reasons are named, because a run with a viewport and no Slate application would otherwise be sent
			// looking for a rendering fault that is not there.
			UE_LOG(LogProtokitePlaytest, Warning, TEXT("This build's playtest is loaded, but the consent question cannot be drawn yet: this game instance has %s. Nothing is collected until it is answered, and a run that draws nothing (a dedicated server, -nullrhi) never can answer it. Such a run can be given an answer with Protokite Set Playtest Consent or the console command ProtokitePlaytest.AnswerConsent, or can turn Ask The Player For Playtest Consent off."),
				Viewport == nullptr ? TEXT("no viewport") : TEXT("no Slate application to draw with"));
		}
		return false;
	}

	const TSharedRef<SProtokitePlaytestConsentWidget> Widget = SNew(SProtokitePlaytestConsentWidget)
		.AskedOnEveryLaunch(IsConsentAskedOnEveryLaunch())
		.Language(GetDefault<UProtokitePlaytestSettings>()->TextLanguage)
		.OnChosen_Lambda([this](EProtokitePlaytestConsentChoice Choice)
		{
			// Saving decides the status again, which is what takes the question away and starts or stops everything.
			SetPlaytestConsent(Choice);
		});

	ConsentWidget = Widget;
	ShowPanelOverTheGame(Widget);
	UE_LOG(LogProtokitePlaytest, Log, TEXT("The playtest's consent question is on screen. Nothing is collected until the player answers it."));
	return true;
}

void UProtokitePlaytestSubsystem::CloseConsentQuestion()
{
	if (!ConsentWidget.IsValid())
	{
		return;
	}
	const TSharedRef<SProtokitePlaytestConsentWidget> Widget = ConsentWidget.ToSharedRef();
	ConsentWidget.Reset();
	HidePanelOverTheGame(Widget);
	UE_LOG(LogProtokitePlaytest, Verbose, TEXT("The playtest's consent question is closed."));
}

void UProtokitePlaytestSubsystem::WaitForAViewportToAskIn()
{
	if (WaitingToAskForConsent.IsValid())
	{
		return;
	}
	const TWeakObjectPtr<UProtokitePlaytestSubsystem> WeakThis(this);
	WaitingToAskForConsent = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
		[WeakThis](float) -> bool
		{
			UProtokitePlaytestSubsystem* Self = WeakThis.Get();
			if (Self == nullptr || Self->bDeinitializing)
			{
				return false;
			}
			Self->UpdateConsentQuestion();
			// The question being up, or no longer wanted, clears the handle: this then stops with it.
			return Self->WaitingToAskForConsent.IsValid();
		}), 0.5f);
}

void UProtokitePlaytestSubsystem::StopWaitingForAViewportToAskIn()
{
	if (!WaitingToAskForConsent.IsValid())
	{
		return;
	}
	FTSTicker::GetCoreTicker().RemoveTicker(WaitingToAskForConsent);
	WaitingToAskForConsent.Reset();
}

void UProtokitePlaytestSubsystem::ShowPanelOverTheGame(const TSharedRef<SWidget>& Panel)
{
	UGameInstance* GameInstance = GetGameInstance();
	UGameViewportClient* Viewport = GameInstance != nullptr ? GameInstance->GetGameViewportClient() : nullptr;
	if (Viewport == nullptr)
	{
		return;
	}

	// High enough to sit over the game's own HUD widgets.
	Viewport->AddViewportWidgetContent(Panel, /*ZOrder*/ 1000);
	SendInputToThePanel(Panel);
}

void UProtokitePlaytestSubsystem::SendInputToThePanel(const TSharedRef<SWidget>& Panel)
{
	const UGameInstance* GameInstance = GetGameInstance();
	if (APlayerController* Controller = GameInstance->GetFirstLocalPlayerController())
	{
		// Remembered rather than assumed: a game that already showed a cursor must still have one afterwards.
		bCursorWasShownBeforeThePanel = Controller->bShowMouseCursor;
		Controller->bShowMouseCursor = true;
		FInputModeUIOnly Mode;
		Mode.SetWidgetToFocus(Panel);
		Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		Controller->SetInputMode(Mode);
	}

	if (FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().SetKeyboardFocus(Panel);
	}
}

void UProtokitePlaytestSubsystem::HidePanelOverTheGame(const TSharedRef<SWidget>& Panel)
{
	UGameInstance* GameInstance = GetGameInstance();
	if (UGameViewportClient* Viewport = GameInstance != nullptr ? GameInstance->GetGameViewportClient() : nullptr)
	{
		Viewport->RemoveViewportWidgetContent(Panel);
	}

	if (APlayerController* Controller = GameInstance != nullptr ? GameInstance->GetFirstLocalPlayerController() : nullptr)
	{
		// Put back exactly what was there, or a game that never had a cursor keeps one and its input stays on the UI.
		Controller->bShowMouseCursor = bCursorWasShownBeforeThePanel;
		Controller->SetInputMode(FInputModeGameOnly());
	}
}

void UProtokitePlaytestSubsystem::UpdateFeedbackFormKeyWatcher()
{
	const UProtokitePlaytestSettings* Settings = GetDefault<UProtokitePlaytestSettings>();
	const bool bWanted = CanOpenFeedbackForm() && Settings->FeedbackFormKey.IsValid() && FSlateApplication::IsInitialized();

	if (bWanted == FormKeyWatcher.IsValid())
	{
		return;
	}
	if (bWanted)
	{
		const TWeakObjectPtr<UProtokitePlaytestSubsystem> WeakThis(this);
		FormKeyWatcher = MakeShared<FProtokitePlaytestKeyWatcher>(Settings->FeedbackFormKey, [WeakThis]()
		{
			UProtokitePlaytestSubsystem* Self = WeakThis.Get();
			if (Self == nullptr)
			{
				return false;
			}
			// The same key closes it again, so a player who opened it by accident is not stuck in it.
			if (Self->IsFeedbackFormOpen())
			{
				Self->CloseFeedbackForm();
				return true;
			}
			return Self->OpenFeedbackForm();
		});
		FSlateApplication::Get().RegisterInputPreProcessor(FormKeyWatcher);
	}
	else
	{
		if (FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().UnregisterInputPreProcessor(FormKeyWatcher);
		}
		FormKeyWatcher.Reset();
	}
}

void UProtokitePlaytestSubsystem::StartSessionTimerWhenAllowed()
{
	// Counted once a launch, from the moment this build's playtest is loaded and the player has answered, whatever the
	// answer: the two statuses a loaded playtest has once the question is behind it. With the setting off, also not before
	// the game has asked.
	const UProtokitePlaytestSettings* Settings = GetDefault<UProtokitePlaytestSettings>();
	const float Minutes = Settings->SessionLengthMinutes;
	// IsFinite, not a comparison: the engine builds with fast floating-point math, where comparing a NaN is unreliable; an infinity never comes.
	if (bDeinitializing || SessionTimeIsUpAtSeconds > 0.0 || !FMath::IsFinite(Minutes) || Minutes <= 0.f
		|| (!Settings->bStartSessionTimerAutomatically && !bSessionTimerAskedFor)
		|| (Status != EProtokitePlaytestStatus::Ready && Status != EProtokitePlaytestStatus::PlayerRefusedPlaytest))
	{
		return;
	}

	SessionTimeIsUpAtSeconds = GetSessionClockSeconds() + 60.0 * Minutes;
	UE_LOG(LogProtokitePlaytest, Log, TEXT("Session Length is %g minutes, counted from now: when it is up the feedback form opens, and the session ends as the form closes."),
		Minutes);

	// A core ticker reading a clock, not a world timer: real time passes while the game is paused or slowed and across a
	// change of level, whatever the frames do.
	const TWeakObjectPtr<UProtokitePlaytestSubsystem> WeakThis(this);
	SessionTimer = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
		[WeakThis](float) -> bool
		{
			UProtokitePlaytestSubsystem* Self = WeakThis.Get();
			if (Self == nullptr || Self->bDeinitializing)
			{
				return false;
			}
			Self->UpdateSessionTimerOnScreen();
			// One panel at a time: a consent question a game put again is answered before the form opens.
			if (Self->GetSessionClockSeconds() < Self->SessionTimeIsUpAtSeconds || Self->ConsentWidget.IsValid())
			{
				return true;
			}
			Self->SessionTimer.Reset();
			Self->HandleSessionTimeUp();
			return false;
		}), 0.5f);
	UpdateSessionTimerOnScreen();
}

bool UProtokitePlaytestSubsystem::StartSessionTimer()
{
	FString WhyNot;
	const UProtokitePlaytestSettings* Settings = GetDefault<UProtokitePlaytestSettings>();
	const float Minutes = Settings->SessionLengthMinutes;
	if (!FMath::IsFinite(Minutes) || Minutes <= 0.f)
	{
		WhyNot = TEXT("Session Length (Minutes) is not a number above 0, which is no limit. Set it above 0 in Project Settings > Plugins > Protokite Playtest Settings");
	}
	else if (bSessionTimeIsUp)
	{
		WhyNot = TEXT("Session Length already ran out this launch, which ends the launch's session. The next launch counts again");
	}
	else if (SessionTimeIsUpAtSeconds > 0.0)
	{
		WhyNot = Settings->bStartSessionTimerAutomatically
			? TEXT("it is already counting, because Start Session Timer Automatically is on and starts it at the player's answer. To start it from the game, turn that setting off in Project Settings > Plugins > Protokite Playtest Settings")
			: TEXT("it is already counting. It counts once a launch: call this once, at the moment the session's time should start");
	}
	if (!WhyNot.IsEmpty())
	{
		UE_LOG(LogProtokitePlaytest, Warning, TEXT("The session timer is not started: %s."), *WhyNot);
		return false;
	}

	bSessionTimerAskedFor = true;
	StartSessionTimerWhenAllowed();
	return true;
}

void UProtokitePlaytestSubsystem::HandleSessionTimeUp()
{
	bSessionTimeIsUp = true;
	UE_LOG(LogProtokitePlaytest, Log, TEXT("Session Length is up."));
	// The timer goes as the form opens.
	UpdateSessionTimerOnScreen();

	// A form already open, or opened now, ends the session as it closes. With none to open, the session ends here.
	if (!FormWidget.IsValid() && !OpenFeedbackForm())
	{
		EndTheSessionForItsLength();
	}
}

void UProtokitePlaytestSubsystem::EndTheSessionForItsLength()
{
	bSessionLengthEndedTheSession = true;

	// The game's own end, so a running recording is stopped and uploaded to the session before its end is sent.
	if (IsPlaytestSessionOpen())
	{
		EndPlaytestSession();
	}

	UGameInstance* GameInstance = GetGameInstance();
	if (GameInstance == nullptr || GameInstance->GetGameViewportClient() == nullptr || !FSlateApplication::IsInitialized())
	{
		UE_LOG(LogProtokitePlaytest, Log, TEXT("Session Length ended this launch's session. This game instance has no viewport to draw the session-ended screen in."));
		return;
	}

	const TSharedRef<SWidget> Screen = SNew(SProtokitePlaytestSessionEndedWidget)
		.Language(GetFormLanguage());
	SessionEndedScreen = Screen;
	ShowPanelOverTheGame(Screen);
	// Paused whatever Pause The Game While The Form Is Open says, and never unpaused: the screen stays until the game is closed.
	UGameplayStatics::SetGamePaused(this, true);
	LevelLoadedAfterTheEndHandle = FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(this, &UProtokitePlaytestSubsystem::HandleLevelLoadedAfterTheEnd);
	UE_LOG(LogProtokitePlaytest, Log, TEXT("Session Length ended this launch's session. The session-ended screen stays over the game until the game is closed."));
}

void UProtokitePlaytestSubsystem::HandleLevelLoadedAfterTheEnd(UWorld* World)
{
	// Every game instance in the process hears of every level, as in the editor with two players.
	if (World == nullptr || World->GetGameInstance() != GetGameInstance() || !SessionEndedScreen.IsValid())
	{
		return;
	}
	// The screen outlives a level change; the pause and the input it was given went with the level before.
	SendInputToThePanel(SessionEndedScreen.ToSharedRef());
	UGameplayStatics::SetGamePaused(World, true);
}

double UProtokitePlaytestSubsystem::GetSessionClockSeconds() const
{
	return TestSessionClock ? TestSessionClock() : FPlatformTime::Seconds();
}

FString UProtokitePlaytestSubsystem::GetSessionTimerTextForTesting() const
{
	return IsSessionTimerWanted() && !bSessionTimerHiddenByThePlayer ? GetSessionTimerText() : FString();
}

void UProtokitePlaytestSubsystem::UpdateSessionTimerOnScreen()
{
	UGameInstance* GameInstance = GetGameInstance();
	UGameViewportClient* Viewport = GameInstance != nullptr ? GameInstance->GetGameViewportClient() : nullptr;
	if (IsSessionTimerWanted())
	{
		// Where nothing can be drawn (a dedicated server, batch mode, a headless test) nothing is.
		if (SessionTimerOnScreen.IsValid() || Viewport == nullptr || !FSlateApplication::IsInitialized())
		{
			return;
		}
		const UProtokitePlaytestSettings* Settings = GetDefault<UProtokitePlaytestSettings>();
		const TWeakObjectPtr<UProtokitePlaytestSubsystem> WeakThis(this);
		SessionTimerOnScreen = SNew(SProtokitePlaytestSessionTimerWidget)
			.Text_Lambda([WeakThis]()
			{
				const UProtokitePlaytestSubsystem* Self = WeakThis.Get();
				return FText::FromString(Self != nullptr ? Self->GetSessionTimerText() : FString());
			})
			.Position(Settings->SessionTimerPosition)
			.Size(Settings->SessionTimerSize)
			.Opacity(Settings->SessionTimerOpacity);
		if (bSessionTimerHiddenByThePlayer)
		{
			SessionTimerOnScreen->SetVisibility(EVisibility::Collapsed);
		}
		// Straight onto the viewport, under the playtest's own panels and over the game's HUD: the cursor, the input mode
		// and the pause stay as they are.
		Viewport->AddViewportWidgetContent(SessionTimerOnScreen.ToSharedRef(), /*ZOrder*/ 999);
		if (Settings->SessionTimerHideKey.IsValid())
		{
			SessionTimerHideKeyWatcher = MakeShared<FProtokitePlaytestKeyWatcher>(Settings->SessionTimerHideKey, [WeakThis]()
			{
				// Left to the form while it is open: the key may be a letter the player is typing there.
				UProtokitePlaytestSubsystem* Self = WeakThis.Get();
				if (Self != nullptr && !Self->IsFeedbackFormOpen())
				{
					Self->ToggleSessionTimer();
				}
				// The press goes on to the game: the timer takes no input of its own.
				return false;
			});
			FSlateApplication::Get().RegisterInputPreProcessor(SessionTimerHideKeyWatcher);
		}
		UE_LOG(LogProtokitePlaytest, Log, TEXT("The session timer is on screen."));
		return;
	}

	if (SessionTimerOnScreen.IsValid())
	{
		if (Viewport != nullptr)
		{
			Viewport->RemoveViewportWidgetContent(SessionTimerOnScreen.ToSharedRef());
		}
		SessionTimerOnScreen.Reset();
	}
	if (SessionTimerHideKeyWatcher.IsValid())
	{
		if (FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().UnregisterInputPreProcessor(SessionTimerHideKeyWatcher);
		}
		SessionTimerHideKeyWatcher.Reset();
	}
}

bool UProtokitePlaytestSubsystem::IsSessionTimerWanted() const
{
	return GetDefault<UProtokitePlaytestSettings>()->bShowSessionTimer && SessionTimeIsUpAtSeconds > 0.0 && !bSessionTimeIsUp
		&& !bDeinitializing;
}

FString UProtokitePlaytestSubsystem::GetSessionTimerText() const
{
	return SProtokitePlaytestSessionTimerWidget::FormatTimeLeft(SessionTimeIsUpAtSeconds - GetSessionClockSeconds());
}

void UProtokitePlaytestSubsystem::ToggleSessionTimer()
{
	bSessionTimerHiddenByThePlayer = !bSessionTimerHiddenByThePlayer;
	if (SessionTimerOnScreen.IsValid())
	{
		SessionTimerOnScreen->SetVisibility(bSessionTimerHiddenByThePlayer ? EVisibility::Collapsed : EVisibility::HitTestInvisible);
	}
}

#if !UE_BUILD_SHIPPING
namespace
{
	UProtokitePlaytestSubsystem* FindPlaytestSubsystemOfWorld(const UWorld* World)
	{
		const UGameInstance* GameInstance = World != nullptr ? World->GetGameInstance() : nullptr;
		return GameInstance != nullptr ? GameInstance->GetSubsystem<UProtokitePlaytestSubsystem>() : nullptr;
	}

	FAutoConsoleCommandWithWorldArgsAndOutputDevice RecordTestVideoCommand(
		TEXT("ProtokitePlaytest.RecordTestVideo"),
		TEXT("Records this game instance's screen for the given number of seconds, with no playtest needed: ProtokitePlaytest.RecordTestVideo 60. The file goes to Saved/ProtokitePlaytest/Recordings/TestVideos, is never uploaded, and is kept until Recordings Disk Budget (MB) needs its room. One video per launch. Not in Shipping builds."),
		FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Output)
		{
			double Seconds = 0.0;
			if (Args.Num() != 1 || !LexTryParseString(Seconds, *Args[0]) || Seconds <= 0.0)
			{
				Output.Log(TEXT("Usage: ProtokitePlaytest.RecordTestVideo <seconds>, with seconds above 0."));
				return;
			}
			UProtokitePlaytestSubsystem* Playtest = FindPlaytestSubsystemOfWorld(World);
			if (Playtest == nullptr)
			{
				Output.Log(TEXT("No Protokite Playtest subsystem runs in this world's game instance."));
				return;
			}
			Playtest->StartTestVideoRecording(Seconds);
		}));

	FAutoConsoleCommandWithWorldArgsAndOutputDevice AnswerConsentCommand(
		TEXT("ProtokitePlaytest.AnswerConsent"),
		TEXT("Answers the playtest's consent question as a player would, for a run with nobody at the keyboard: "
			"ProtokitePlaytest.AnswerConsent video_and_play_data | video_only | play_data_only | nothing | not_answered. "
			"The answer is kept for later launches (unless Ask For Playtest Consent On Every Launch is on), and not_answered forgets it so the question is put again. A build "
			"that should never ask turns off Ask The Player For Playtest Consent instead."),
		FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Output)
		{
			// Lower-cased first, so a console answer is not refused over letter case; the saved answer and what a
			// session sends are the spellings the table holds either way.
			const EProtokitePlaytestConsentChoice Choice = Args.Num() == 1
				? ProtokitePlaytestConsent::FromWire(Args[0].ToLower())
				: EProtokitePlaytestConsentChoice::NotAnswered;
			const bool bReadTheAnswer = Args.Num() == 1
				&& (ProtokitePlaytestConsent::IsAnswered(Choice) || Args[0].ToLower() == ProtokitePlaytestConsent::ToWire(EProtokitePlaytestConsentChoice::NotAnswered));
			if (!bReadTheAnswer)
			{
				Output.Log(TEXT("Usage: ProtokitePlaytest.AnswerConsent <video_and_play_data|video_only|play_data_only|nothing|not_answered>."));
				return;
			}
			UProtokitePlaytestSubsystem* Playtest = FindPlaytestSubsystemOfWorld(World);
			if (Playtest == nullptr)
			{
				Output.Log(TEXT("No Protokite Playtest subsystem runs in this world's game instance."));
				return;
			}
			Playtest->SetPlaytestConsent(Choice);
		}));

	FAutoConsoleCommandWithWorldArgsAndOutputDevice StopVideoRecordingCommand(
		TEXT("ProtokitePlaytest.StopVideoRecording"),
		TEXT("Stops this game instance's video recording and saves the file, which is then uploaded to its session."),
		FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Output)
		{
			UProtokitePlaytestSubsystem* Playtest = FindPlaytestSubsystemOfWorld(World);
			if (Playtest == nullptr || !Playtest->StopVideoRecording())
			{
				Output.Log(TEXT("No video is being recorded."));
			}
		}));

	FAutoConsoleCommandWithWorldArgsAndOutputDevice SendTestFeedbackCommand(
		TEXT("ProtokitePlaytest.SendTestFeedback"),
		TEXT("Fills the playtest's feedback form with a plausible answer to every question and sends it, for checking a "
			"form reaches the dashboard without typing it in by hand: ProtokitePlaytest.SendTestFeedback, or ... 10 to wait "
			"ten seconds first. Development builds only."),
		FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Output)
		{
			double Seconds = 0.0;
			if (Args.Num() > 0 && (!LexTryParseString(Seconds, *Args[0]) || Seconds < 0.0))
			{
				Output.Log(TEXT("Usage: ProtokitePlaytest.SendTestFeedback [seconds to wait first]."));
				return;
			}

			auto Send = [](UWorld* InWorld, FOutputDevice* Out)
			{
				UProtokitePlaytestSubsystem* Playtest = FindPlaytestSubsystemOfWorld(InWorld);
				if (Playtest == nullptr || !Playtest->CanOpenFeedbackForm())
				{
					if (Out != nullptr)
					{
						Out->Log(TEXT("There is no feedback form to send."));
					}
					return;
				}

				// An answer of the right shape for each question, so the server takes it exactly as a player's would be.
				Playtest->SendFilledInForm(ProtokitePlaytestAnswerEveryQuestion(Playtest->GetPlaytestConfig().Form,
					TEXT("Sent by ProtokitePlaytest.SendTestFeedback.")));
			};

			if (Seconds <= 0.0)
			{
				Send(World, &Output);
				return;
			}
			TWeakObjectPtr<UWorld> WeakWorld(World);
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakWorld, Send](float) -> bool
			{
				Send(WeakWorld.Get(), nullptr);
				return false;
			}), static_cast<float>(Seconds));
		}));

	FAutoConsoleCommandWithWorldArgsAndOutputDevice OpenFeedbackFormCommand(
		TEXT("ProtokitePlaytest.OpenFeedbackForm"),
		TEXT("Opens the playtest's feedback form, the way the form key does: ProtokitePlaytest.OpenFeedbackForm, or ... 10 to "
			"open it ten seconds from now, which is how a harness reaches it at all."),
		FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Output)
		{
			// The wait exists for the same reason the one on the recording command does: every -ExecCmds command runs on
			// the first frame, before the playtest is ready and before there is a viewport to put a form in.
			double Seconds = 0.0;
			if (Args.Num() > 0 && (!LexTryParseString(Seconds, *Args[0]) || Seconds < 0.0))
			{
				Output.Log(TEXT("Usage: ProtokitePlaytest.OpenFeedbackForm [seconds to wait first]."));
				return;
			}
			if (Seconds <= 0.0)
			{
				UProtokitePlaytestSubsystem* Playtest = FindPlaytestSubsystemOfWorld(World);
				if (Playtest == nullptr || !Playtest->OpenFeedbackForm())
				{
					Output.Log(TEXT("There is no feedback form to open."));
				}
				return;
			}
			TWeakObjectPtr<UWorld> WeakWorld(World);
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakWorld](float) -> bool
			{
				if (UProtokitePlaytestSubsystem* Playtest = FindPlaytestSubsystemOfWorld(WeakWorld.Get()))
				{
					Playtest->OpenFeedbackForm();
				}
				return false;
			}), static_cast<float>(Seconds));
		}));

	FAutoConsoleCommandWithWorldArgsAndOutputDevice StopVideoRecordingAndUploadItCommand(
		TEXT("ProtokitePlaytest.StopVideoRecordingAndUploadIt"),
		TEXT("Stops this game instance's video recording and uploads it to its playtest session, the way a feedback form's "
			"upload button does: ProtokitePlaytest.StopVideoRecordingAndUploadIt, or ... 20 to let it record for 20 seconds "
			"first. Uploading is not waited for; what does not make it is kept for a later launch to push."),
		FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Output)
		{
			// The wait is what makes this drivable from a harness at all: every -ExecCmds command runs on the first
			// frame, which is before anything has been recorded, so with no wait there would be nothing to upload.
			double Seconds = 0.0;
			if (Args.Num() > 0 && (!LexTryParseString(Seconds, *Args[0]) || Seconds < 0.0))
			{
				Output.Log(TEXT("Usage: ProtokitePlaytest.StopVideoRecordingAndUploadIt [seconds to record first]."));
				return;
			}

			if (Seconds <= 0.0)
			{
				UProtokitePlaytestSubsystem* Playtest = FindPlaytestSubsystemOfWorld(World);
				if (Playtest == nullptr || !Playtest->StopVideoRecordingAndUploadIt())
				{
					Output.Log(TEXT("No video is being recorded."));
				}
				return;
			}

			// The world is held weakly: the game may be gone by the time this comes round.
			TWeakObjectPtr<UWorld> WeakWorld(World);
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakWorld](float) -> bool
			{
				UProtokitePlaytestSubsystem* Playtest = FindPlaytestSubsystemOfWorld(WeakWorld.Get());
				if (Playtest != nullptr)
				{
					Playtest->StopVideoRecordingAndUploadIt();
				}
				return false;
			}), static_cast<float>(Seconds));
		}));
}
#endif
