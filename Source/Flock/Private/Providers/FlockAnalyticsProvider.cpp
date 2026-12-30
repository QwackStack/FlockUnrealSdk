// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Providers/FlockAnalyticsProvider.h"
#include "Http/FlockErrorHints.h"

#include "Analytics/FlockAnalyticsJson.h"
#include "Analytics/FlockAnalyticsLaunches.h"
#include "Analytics/FlockDefaultEvents.h"
#include "Analytics/FlockLogSink.h"
#include "Analytics/FlockStackTrace.h"
#include "Async/Async.h"
#include "HAL/PlatformTime.h"
#include "Http/FlockEndpoints.h"
#include "Http/FlockJsonUtils.h"
#include "Misc/App.h"
#include "Misc/CoreMisc.h"
#include "Misc/FileHelper.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"

namespace
{
	/** Keys of the app_termination payload — see the termination-detection contract. */
	const TCHAR* TerminationEventName = TEXT("app_termination");
	const TCHAR* KeyPreviousSessionId = TEXT("previous_session_id");
	const TCHAR* KeyClassification = TEXT("classification");
	const TCHAR* KeyLastAliveAt = TEXT("last_alive_at");
	const TCHAR* KeyExceptionCount = TEXT("unhandled_exception_count");
	const TCHAR* KeyAppVersion = TEXT("app_version");
	const TCHAR* KeySdkVersion = TEXT("sdk_version");

	/** The diagnostics entry a build sends when it cannot see every class of fault. */
	const TCHAR* CoverageNoticeName = TEXT("exception_capture_limited");

	const TCHAR* BoolWire(bool bValue)
	{
		return bValue ? TEXT("true") : TEXT("false");
	}

	/** What every automatically captured fault carries, on either path, so a dashboard can tell where it came from. */
	FFlockLogDetails DetailsOfCapturedFault(const FFlockCapturedLog& Captured)
	{
		FFlockLogDetails Details;
		Details.ExtraData.Add(TEXT("category"), Captured.Category.ToString());
		if (!Captured.Source.IsEmpty())
		{
			Details.ExtraData.Add(TEXT("exception_source"), Captured.Source);
		}
		if (!Captured.ScriptExceptionType.IsEmpty())
		{
			Details.ExtraData.Add(TEXT("blueprint_exception_type"), Captured.ScriptExceptionType);
		}
		return Details;
	}

	FString PlatformDeviceType()
	{
#if PLATFORM_ANDROID || PLATFORM_IOS
		return TEXT("Mobile");
#elif PLATFORM_DESKTOP
		return TEXT("Desktop");
#else
		return TEXT("Console");
#endif
	}

	/**
	 * Core-only device facts. Screen metrics and the graphics device name are deliberately left unset:
	 * reading them means depending on ApplicationCore/RHI, which is not worth a module dependency for
	 * fields nothing consumes yet, and which would not be available under -nullrhi anyway.
	 *
	 * None of it changes while the process lives and several reads are real OS queries, so it is
	 * gathered once. That used to be per session start; the heartbeat's registration retry and the
	 * spool drain both reach it now, which would otherwise mean an OS-version and locale lookup every
	 * minute for a run that cannot register.
	 */
	const FFlockDeviceInfo& CollectDeviceInfo(const FString& SdkVersion)
	{
		static const FFlockDeviceInfo Info = [&SdkVersion]()
		{
			FFlockDeviceInfo Collected;
			Collected.Platform = FString(FPlatformProperties::IniPlatformName());
			Collected.OperatingSystem = FPlatformMisc::GetOSVersion();
			Collected.DeviceModel = FPlatformMisc::GetDeviceMakeAndModel();
			Collected.DeviceType = PlatformDeviceType();
			Collected.AppVersion = FlockDefaultEvents::AppVersionOfThisGame();
			Collected.SystemLanguage = FPlatformMisc::GetDefaultLanguage();
			Collected.SystemMemoryMb = static_cast<int32>(FPlatformMemory::GetPhysicalGBRam()) * 1024;
			Collected.SdkVersion = SdkVersion;
			return Collected;
		}();
		return Info;
	}
}

FFlockAnalyticsProvider::FFlockAnalyticsProvider(const TSharedRef<FFlockHttpClient>& InClient,
	const FFlockRetryPolicy& InPolicy, const TSharedRef<IFlockLogger>& InLogger,
	const TSharedRef<FFlockAuthSession>& InSession, const TWeakObjectPtr<UFlockEvents>& InEvents,
	const FString& InVersionedApiUrl, const FFlockAnalyticsConfig& InConfig,
	const FFlockAnalyticsDependencies& InDependencies, const FString& InGameVersion, const FString& InSdkVersion)
	: FFlockProviderBase(InClient, InPolicy, InLogger)
	, Config(InConfig)
	, Deps(InDependencies)
	, AuthSessionRef(InSession)
	, Events(InEvents)
	, VersionedApiUrl(InVersionedApiUrl)
	, GameVersion(InGameVersion)
	, SdkVersion(InSdkVersion)
	, RepeatedExceptions(InConfig.ExceptionRepeatWindowSeconds)
{
	SetAuthSession(InSession);
	if (Deps.ConsentStore.IsValid())
	{
		bConsent = Deps.ConsentStore->ResolveEffective(Config.bRequireExplicitConsent);
	}

	// The device's facts are read once a process; this start's own versions are set on top, since the facts are shared by
	// every start of the SDK in the process (a game's, and a test's beside it).
	LaunchDevice = CollectDeviceInfo(SdkVersion);
	LaunchDevice.AppVersion = FlockDefaultEvents::AppVersionOfThisGame();
	LaunchDevice.SdkVersion = SdkVersion;
	if (Deps.Session.IsValid())
	{
		Deps.Session->SetDeviceInfo(LaunchDevice);
	}
}

FFlockAnalyticsProvider::~FFlockAnalyticsProvider()
{
	// Not Shutdown(): ending a session here would dispatch HTTP from a destructor. The subsystem
	// calls Shutdown() while the provider is still alive; this only releases the local hooks.
	if (LogSink.IsValid())
	{
		LogSink->Stop();
	}
	if (Deps.Pump.IsValid())
	{
		Deps.Pump->Stop();
	}
}

FString FFlockAnalyticsProvider::AnalyticsUrl(const FString& Endpoint) const
{
	return FString::Printf(TEXT("%s/%s"), *VersionedApiUrl, *Endpoint);
}

bool FFlockAnalyticsProvider::IsCollecting() const
{
	return Config.bEnabled && bConsent;
}

bool FFlockAnalyticsProvider::HasConsent() const
{
	return bConsent;
}

int32 FFlockAnalyticsProvider::GetPendingEventCount() const
{
	return Deps.LogEventCache.IsValid() ? Deps.LogEventCache->PendingCount() : 0;
}

int32 FFlockAnalyticsProvider::GetPendingAnalyticsEventCount() const
{
	return Deps.AnalyticsEventCache.IsValid() ? Deps.AnalyticsEventCache->PendingCount() : 0;
}

double FFlockAnalyticsProvider::NowSeconds() const
{
	return Clock ? Clock() : FPlatformTime::Seconds();
}

bool FFlockAnalyticsProvider::HasActiveSession() const
{
	return Deps.Session.IsValid() && Deps.Session->IsActive();
}

FString FFlockAnalyticsProvider::GetCurrentSessionId() const
{
	return Deps.Session.IsValid() ? Deps.Session->GetServerSessionId() : FString();
}

FFlockSessionSnapshot FFlockAnalyticsProvider::GetCurrentSnapshot() const
{
	return Deps.Session.IsValid() ? Deps.Session->TakeSnapshot() : FFlockSessionSnapshot();
}

int32 FFlockAnalyticsProvider::TimesSendingWasStopped = 0;

template <typename T>
FFlockRetryHandler::FOperation<T> FFlockAnalyticsProvider::UntilConsentIsWithdrawnOrDataErased(
	FFlockRetryHandler::FOperation<T> Operation, const FString& RunningSessionId) const
{
	const TWeakPtr<FFlockSession> WeakSession = Deps.Session;
	return [StopsBefore = TimesSendingWasStopped, WeakSession, RunningSessionId, Operation = MoveTemp(Operation)](
		TFunction<void(TFlockResult<T>)> OnResult) -> FFlockRequestHandle
	{
		if (TimesSendingWasStopped != StopsBefore)
		{
			const TSharedPtr<FFlockSession> Session = WeakSession.Pin();
			const bool bStillRunning = Session.IsValid() && Session->IsActive()
				&& Session->GetSessionId().Equals(RunningSessionId, ESearchCase::CaseSensitive);
			if (!bStillRunning)
			{
				OnResult(TFlockResult<T>::Fail(ConsentWithdrawnOrDataErasedError()));
				return FFlockRequestHandle();
			}
		}
		return Operation(MoveTemp(OnResult));
	};
}

FFlockError FFlockAnalyticsProvider::ConsentWithdrawnOrDataErasedError()
{
	return FFlockError::MakeWithFix(EFlockErrorType::Cancelled,
		TEXT("The analytics request was not sent, or not sent again: the player withdrew consent, or their local analytics data was erased"),
		TEXT("Nothing needs fixing."));
}

void FFlockAnalyticsProvider::NoteWhatEarlierLaunchesLeft()
{
	if (bNotedWhatEarlierLaunchesLeft || !Config.bEnabled)
	{
		return;
	}
	bNotedWhatEarlierLaunchesLeft = true;
	if (Deps.AnalyticsEventCache.IsValid())
	{
		EventsFromEarlierLaunches.Append(Deps.AnalyticsEventCache->AllHandles());
	}
	if (Deps.LogEventCache.IsValid())
	{
		LogEventsFromEarlierLaunches.Append(Deps.LogEventCache->AllHandles());
	}
	// Session numbers carry on from the launches before this one, and say that this game ran before.
	if (Deps.Launches.IsValid() && Deps.Session.IsValid())
	{
		for (const FFlockEndedLaunchRecords& EndedLaunch : Deps.Launches->GetEndedLaunchRecords())
		{
			Deps.Session->ContinueSessionNumbersFrom(FFlockSession(Config, EndedLaunch.SessionStatePath).GetSessionNumber());
		}
	}
	SettleWhetherThisGameRanBefore();
}

void FFlockAnalyticsProvider::Initialize()
{
	if (bInitialized || !Config.bEnabled)
	{
		return;
	}
	bInitialized = true;

	if (!Config.SessionPlatform.IsEmpty() && !Config.HasUsableSessionPlatform())
	{
		// Quoted, so the stray space shows.
		Logger->LogWarning(FString::Printf(TEXT("Session Platform '%s' starts or ends with a space or line break, so sessions and events send the engine's platform name instead. Fix it in Project Settings > Plugins > Flock SDK Settings."),
			*Config.SessionPlatform));
	}

	NoteWhatEarlierLaunchesLeft();

	// Before this launch writes a marker or a live-session record of its own: what launches that have ended left behind.
	ReportWhatEndedLaunchesLeft();
	if (Deps.SessionEndCache.IsValid())
	{
		SessionEndsFromEarlierLaunches.Append(Deps.SessionEndCache->AllHandles());
	}

	// From start-up, not sign-in: a crash before anyone signs in is a crash too.
	StartLaunchMarker();
	RecordLaunchEvents();

	// Two switches with two owners: Deps.bEnableLogSink says whether this process may tap GLog at all (off inside
	// the automation runner), Config.bCaptureExceptions is the project's own choice.
	if (Deps.bEnableLogSink && Config.bCaptureExceptions)
	{
		LogSink = MakeShared<FFlockLogSink>();
		for (const FString& Category : Config.ExcludedExceptionCategories)
		{
			if (!Category.IsEmpty())
			{
				LogSink->AddExcludedCategory(FName(*Category));
			}
		}
		const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
		LogSink->OnFatal.AddLambda([WeakSelf](const FFlockCapturedLog& Captured)
		{
			// Crash path, on the crashing thread: to disk only. There is no time for a round trip.
			const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
			if (Self.IsValid())
			{
				Self->KeepCrashReport(Captured.Message, Captured.StackTrace, DetailsOfCapturedFault(Captured));
			}
		});
		LogSink->Start();
	}

	ReportCaptureCoverage();

	if (Deps.Pump.IsValid())
	{
		const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
		Deps.Pump->OnTick.AddLambda([WeakSelf](float Delta)
		{
			const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
			if (Self.IsValid())
			{
				Self->HandleTick(Delta);
			}
		});
		Deps.Pump->OnBackgroundChanged.AddLambda([WeakSelf](bool bBackgrounded)
		{
			const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
			if (Self.IsValid())
			{
				Self->HandleBackgroundChanged(bBackgrounded);
			}
		});
		Deps.Pump->OnQuit.AddLambda([WeakSelf]()
		{
			const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
			if (Self.IsValid())
			{
				Self->HandleQuit();
			}
		});
		Deps.Pump->Start();
	}
}

void FFlockAnalyticsProvider::Shutdown()
{
	if (!bInitialized)
	{
		return;
	}
	bInitialized = false;
	bGameIsEnding = true;

	// Faults captured since the last tick, and repeats still inside an open window: no tick will come for either,
	// so they are spooled now or never.
	DrainLogSink();
	QueueRepeatReports(RepeatedExceptions.CollectAll());

	if (Config.bAutoEndSessionOnQuit && HasActiveSession())
	{
		EndSession(EFlockSessionEndReason::Quit);
	}
	DeliverEndsTheQueueCouldNotSave();

	if (LogSink.IsValid())
	{
		LogSink->Stop();
		LogSink.Reset();
	}
	if (Deps.Pump.IsValid())
	{
		Deps.Pump->Stop();
	}
	// A clean shutdown removes the tombstone, so the next launch reports no dirty exit.
	if (Deps.TerminationTracker.IsValid())
	{
		Deps.TerminationTracker->StopTracking();
	}
}

void FFlockAnalyticsProvider::ReportWhatEndedLaunchesLeft()
{
	if (!Deps.Launches.IsValid())
	{
		return;
	}
	const TArray<FFlockEndedLaunchRecords>& EndedLaunches = Deps.Launches->GetEndedLaunchRecords();
	for (int32 Index = 0; Index < EndedLaunches.Num(); ++Index)
	{
		ReportSurvivingTermination(EndedLaunches[Index].TerminationMarkerPath);
		// A launch whose session end could not be spooled keeps its record, so a later launch tries again.
		if (RecoverOrphanedSession(EndedLaunches[Index].SessionStatePath))
		{
			Deps.Launches->DeleteEndedLaunch(Index);
		}
	}
	Deps.Launches->LetGoOfEndedLaunches();
}

void FFlockAnalyticsProvider::ReportSurvivingTermination(const FString& MarkerPath)
{
	// Reading and deleting a marker an ended launch left is allowed whatever this launch's own tracking switch says.
	const FFlockTerminationTracker EndedLaunchTracker(/*bInEnabled*/ false, MarkerPath);
	FFlockTerminationMarker Survivor;
	if (!EndedLaunchTracker.ReadSurvivingMarker(Survivor))
	{
		return;
	}

	// The marker is dropped after its report is queued, so a game killed in between reports it twice rather than never; and
	// it is dropped even when it cannot be reported, or a dirty exit found while consent is off would be re-reported on every
	// launch from now on.
	if (!IsCollecting())
	{
		EndedLaunchTracker.ClearMarker();
		return;
	}

	// Reported as `debug`, not `exception`: it is a record *about* a previous crash, and counting it
	// as an exception would inflate the backend's exception statistics with non-exception entries.
	FFlockLogEventRequest Event = MakeLogEvent(EFlockLogEventType::Debug, TerminationEventName);
	// The server's id when the session registered, else the local one; left out when no session was running.
	const FString PreviousSessionId = Survivor.ServerSessionId.IsEmpty() ? Survivor.SessionId : Survivor.ServerSessionId;
	if (!PreviousSessionId.IsEmpty())
	{
		Event.Data.ExtraData.Add(KeyPreviousSessionId, PreviousSessionId);
	}
	Event.Data.ExtraData.Add(KeyClassification, FFlockTerminationTracker::Classify(Survivor));
	Event.Data.ExtraData.Add(KeyLastAliveAt, Survivor.LastAliveUtc.ToIso8601());
	Event.Data.ExtraData.Add(KeyExceptionCount, FString::FromInt(Survivor.ExceptionCount));
	Event.Data.ExtraData.Add(KeyAppVersion, Survivor.AppVersion);
	Event.Data.ExtraData.Add(KeySdkVersion, Survivor.SdkVersion);
	QueueLogEvent(MoveTemp(Event));
	EndedLaunchTracker.ClearMarker();
}

void FFlockAnalyticsProvider::SetConsent(bool bGranted)
{
	// Kept even when it changes nothing now: a later build may ask first, or collect by default, and goes by the player's answer.
	if (Deps.ConsentStore.IsValid())
	{
		Deps.ConsentStore->Save(bGranted);
	}
	const bool bChanged = bConsent != bGranted;
	bConsent = bGranted;

	// A no that turns nothing off still deletes: an earlier build may have collected without asking.
	if (!bGranted)
	{
		++TimesSendingWasStopped;
		// Opting out discards the session and drops what was queued: a player who withdraws consent
		// should not leave collected data sitting on disk waiting to be sent — and the session they
		// were in must not be reported either, which is why this is a discard and not an end.
		DiscardSession();
		// Its registration may still wait to be sent again and stops then; a session started meanwhile does not wait for that.
		bRegistrationInFlight = false;
		RegisteringSessionId.Reset();
		// With no session running there may still be a record kept for an end the queue could not save: it goes too.
		if (Deps.Session.IsValid())
		{
			Deps.Session->ClearPersistedSession();
		}
		if (Deps.LogEventCache.IsValid())
		{
			Deps.LogEventCache->Clear();
		}
		if (Deps.SessionEndCache.IsValid())
		{
			Deps.SessionEndCache->Clear();
		}
		if (Deps.AnalyticsEventCache.IsValid())
		{
			Deps.AnalyticsEventCache->Clear();
		}
		if (Deps.Launches.IsValid())
		{
			Deps.Launches->DeleteWhatEndedLaunchesLeft();
		}
		EventsWaitingForSignIn.Reset();
		EndsTheQueueCouldNotSave.Reset();
		if (Deps.TerminationTracker.IsValid())
		{
			Deps.TerminationTracker->StopTracking();
		}
	}
	else if (bChanged)
	{
		DiscardCapturedFaults();
		// Nothing was collected before consent: the crash marker starts now, and this launch's app_open and first_launch are
		// recorded now.
		StartLaunchMarker();
		RecordLaunchEvents();
	}

	if (bGranted && bChanged && Config.bAutoStartSession && !KnownPlayerId.IsEmpty() && !HasActiveSession())
	{
		// The opt-in flow: the player signed in while collection was gated, so no session could open
		// then. This is the moment it can.
		StartSession(KnownPlayerId);
	}

	if (UFlockEvents* EventsPtr = bChanged ? Events.Get() : nullptr)
	{
		EventsPtr->InvokeConsentChanged(bGranted);
	}
}

FFlockLogEventRequest FFlockAnalyticsProvider::MakeLogEvent(EFlockLogEventType Type, const FString& Message) const
{
	FFlockLogEventRequest Event;
	Event.Message = Message;
	Event.Timestamp = FDateTime::UtcNow().ToIso8601();
	Event.Data.Type = Type;
	Event.Data.GameVersion = GameVersion;
	return Event;
}

void FFlockAnalyticsProvider::QueueLogEvent(FFlockLogEventRequest&& Event)
{
	if (!IsCollecting())
	{
		return;
	}

	const FString Payload = FFlockAnalyticsJson::SerializeEvent(Event);

	// A spool that stores nothing answers with an empty handle — which is exactly what switching caching off
	// builds (a cap of 0). Treating that as spooled lost every entry with caching off, so an entry the spool did
	// not take is delivered straight away instead.
	if (Deps.LogEventCache.IsValid() && !Deps.LogEventCache->Enqueue(Payload).IsEmpty())
	{
		return;
	}

	// Not spooled: deliver straight away and accept that a failure loses the entry.
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = AuthSessionRef;
	const FString Url = AnalyticsUrl(FlockEndpoints::LogEventSingle);
	Execute<FFlockAnalyticsAck>(
		UntilConsentIsWithdrawnOrDataErased<FFlockAnalyticsAck>([ClientRef, SessionRef, Url, Payload](TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnAttempt)
		{
			return ClientRef->PostJsonAcceptingNoContent<FFlockAnalyticsAck>(Url, SessionRef->GetAuthHeaders(), Payload, MoveTemp(OnAttempt));
		}),
		nullptr, TEXT("Log event"));
}

void FFlockAnalyticsProvider::LogEvent(const FString& Message, const TMap<FString, FString>& ExtraData)
{
	if (!IsInGameThread())
	{
		const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
		AsyncTask(ENamedThreads::GameThread, [WeakSelf, Message, ExtraData]()
		{
			if (const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin())
			{
				Self->LogEvent(Message, ExtraData);
			}
		});
		return;
	}
	FFlockLogEventRequest Event = MakeLogEvent(EFlockLogEventType::Debug, Message);
	Event.Data.ExtraData = ExtraData;
	QueueLogEvent(MoveTemp(Event));
}

void FFlockAnalyticsProvider::LogError(const FString& Message, const FFlockLogDetails& Details)
{
	if (!IsInGameThread())
	{
		const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
		AsyncTask(ENamedThreads::GameThread, [WeakSelf, Message, Details]()
		{
			if (const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin())
			{
				Self->LogError(Message, Details);
			}
		});
		return;
	}
	FFlockLogEventRequest Event = MakeLogEvent(EFlockLogEventType::LogicError, Message);
	Event.Data.LogicalExpression = Details.LogicalExpression;
	Event.Data.ErrorCode = Details.ErrorCode;
	Event.Data.ErrorMessage = Message;
	Event.Data.ErrorData = Details.ErrorData;
	Event.Data.ExtraData = Details.ExtraData;
	QueueLogEvent(MoveTemp(Event));
}

void FFlockAnalyticsProvider::LogException(const FString& Message, const FString& StackTrace,
	const FFlockLogDetails& Details)
{
	// No trace supplied means walk one now. 3 frames drop the two inside the walker plus this
	// function, so the first frame is the caller — verified against a printed trace, because an
	// off-by-one here is invisible except by reading one. The walk stays in this function for that
	// reason: moved one call deeper, the first frame would be LogException itself. The automatic sink
	// path always supplies its own, captured where the error was logged, so it never re-walks here.
	const FString Trace = StackTrace.IsEmpty() ? FFlockStackTrace::Capture(/*FramesToSkip*/ 3) : StackTrace;
	// The stack is the calling thread's, so it is walked here; the queue is the game thread's, so the rest is done there.
	if (!IsInGameThread())
	{
		const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
		AsyncTask(ENamedThreads::GameThread, [WeakSelf, Message, Trace, Details]()
		{
			if (const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin())
			{
				Self->LogException(Message, Trace, Details);
			}
		});
		return;
	}
	SpoolException(Message, Trace, Details);

	// Exception pressure is context for the next launch's termination report.
	if (Deps.TerminationTracker.IsValid())
	{
		Deps.TerminationTracker->NoteException();
	}
}

void FFlockAnalyticsProvider::SpoolException(const FString& Message, const FString& StackTrace,
	const FFlockLogDetails& Details)
{
	QueueLogEvent(MakeExceptionEvent(Message, StackTrace, Details));
}

void FFlockAnalyticsProvider::KeepCrashReport(const FString& Message, const FString& StackTrace, const FFlockLogDetails& Details)
{
	if (!IsCollecting() || !Deps.LogEventCache.IsValid())
	{
		return;
	}
	Deps.LogEventCache->KeepForALaterLaunch(FFlockAnalyticsJson::SerializeEvent(MakeExceptionEvent(Message, StackTrace, Details)));
}

FFlockLogEventRequest FFlockAnalyticsProvider::MakeExceptionEvent(const FString& Message, const FString& StackTrace,
	const FFlockLogDetails& Details) const
{
	FFlockLogEventRequest Event = MakeLogEvent(EFlockLogEventType::Exception, Message);
	Event.Data.ErrorMessage = Message;
	Event.Data.ErrorTraceback = StackTrace;
	if (!Event.Data.ErrorTraceback.IsEmpty())
	{
		Event.Data.ErrorTraceback.ParseIntoArrayLines(Event.Data.ErrorTracebackLines);
	}
	Event.Data.ErrorData = Details.ErrorData;
	Event.Data.ExtraData = Details.ExtraData;
	return Event;
}

void FFlockAnalyticsProvider::RecordScreenView(const FString& ScreenName)
{
	// It writes the event queue, which belongs to the game thread, so a call from another thread is forwarded there.
	if (!IsInGameThread())
	{
		const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
		AsyncTask(ENamedThreads::GameThread, [WeakSelf, ScreenName]()
		{
			if (const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin())
			{
				Self->RecordScreenView(ScreenName);
			}
		});
		return;
	}
	if (!IsCollecting())
	{
		return;
	}
	// The session decides what counts; this only tells the developer why one did not.
	if (ScreenName.TrimStartAndEnd().IsEmpty())
	{
		Logger->LogWarning(TEXT("Screen view not counted: a screen view needs the screen's name."));
		return;
	}

	FFlockCommandData Properties;
	Properties.Set(FlockDefaultEvents::ScreenName, ScreenName);
	RecordDefaultEvent(FlockDefaultEvents::ScreenView, FlockDefaultEvents::ScreenCategory, Properties);

	if (Deps.Session.IsValid())
	{
		Deps.Session->RecordScreenView(ScreenName);
	}
}

bool FFlockAnalyticsProvider::IsEventTooLongToStore(const FString& EventName, const FString& EventCategory)
{
	return EventName.Len() > MaxEventNameLength || EventCategory.Len() > MaxEventCategoryLength;
}

bool FFlockAnalyticsProvider::TrackEvent(const FString& EventName, const FFlockCommandData& Properties,
	const FString& EventCategory)
{
	// The provider is game-thread only. A game recording an event from a worker has done nothing wrong, so the
	// call is forwarded rather than refused — which means it cannot be judged here, and answers true.
	if (!IsInGameThread())
	{
		const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
		AsyncTask(ENamedThreads::GameThread, [WeakSelf, EventName, Properties, EventCategory]()
		{
			if (const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin())
			{
				Self->TrackEvent(EventName, Properties, EventCategory);
			}
		});
		return true;
	}

	if (!IsCollecting())
	{
		return false;
	}
	// The server stores an empty name as a row of its own, so the refusal has to happen here.
	if (EventName.TrimStartAndEnd().IsEmpty())
	{
		Logger->LogWarning(TEXT("Track event refused: an event needs a name."));
		return false;
	}
	// The server cannot store a longer name or category, and fails the whole request for it: every event sent alongside
	// would be held back and sent again until its attempts ran out.
	if (IsEventTooLongToStore(EventName, EventCategory))
	{
		Logger->LogWarning(FString::Printf(
			TEXT("Track event refused: its name has %d characters and its category %d, and the server stores at most %d and %d. Name: '%s'."),
			EventName.Len(), EventCategory.Len(), MaxEventNameLength, MaxEventCategoryLength, *EventName.Left(MaxEventNameLength)));
		return false;
	}
	// The server writes session_started itself when a session starts, and accepts the name from a client without
	// complaint — so recording it here would count every session twice, silently.
	if (EventName.Equals(ReservedSessionStartedEvent, ESearchCase::CaseSensitive))
	{
		Logger->LogWarning(FString::Printf(
			TEXT("Track event refused: '%s' is reserved; the server records it when a session starts."),
			ReservedSessionStartedEvent));
		return false;
	}
	// The SDK records these itself; the game's own would count each one twice.
	if (FlockDefaultEvents::IsOneOfTheSdksOwnEvents(EventName))
	{
		Logger->LogWarning(FString::Printf(
			TEXT("Track event refused: '%s' is reserved for the SDK's own event of that name (Analytics Send Default Events in Project Settings > Plugins > Flock SDK Settings), whether that setting is on or off. Give the game's own event another name."),
			*EventName));
		return false;
	}

	FFlockSpooledAnalyticsEvent Entry = MakeEventEntry(EventName, EventCategory, Properties);
	return QueueOrSendOnce(Entry, CurrentSessionNumber());
}

FFlockSpooledAnalyticsEvent FFlockAnalyticsProvider::MakeEventEntry(const FString& EventName, const FString& EventCategory,
	const FFlockCommandData& Properties) const
{
	FFlockSpooledAnalyticsEvent Entry;
	Entry.Event.PlayerId = AuthSessionRef->IsAuthenticated() ? AuthSessionRef->GetPlayerId() : FString();
	Entry.Event.EventName = EventName;
	Entry.Event.EventCategory = EventCategory;
	Entry.Event.Timestamp = FDateTime::UtcNow().ToIso8601();
	// A copy: the flock_ parameters are added to it, never to the game's own.
	Entry.Event.Properties = Properties;

	// Only the session of this event's own player is attached. Its server id may not be known yet, so the local id
	// is kept alongside: the server id can still be attached when the event is sent.
	// A server id the server has already refused a batch for is not attached either: every event carrying it would
	// cost a refusal and a resend.
	if (HasActiveSession() && !Entry.Event.PlayerId.IsEmpty() && Deps.Session->GetPlayerId() == Entry.Event.PlayerId
		&& !RefusedSessionIds.Contains(Deps.Session->GetServerSessionId()))
	{
		Entry.LocalSessionId = Deps.Session->GetSessionId();
		Entry.Event.SessionId = Deps.Session->GetServerSessionId();
	}
	return Entry;
}

TOptional<int32> FFlockAnalyticsProvider::CurrentSessionNumber() const
{
	return HasActiveSession() ? TOptional<int32>(Deps.Session->GetSessionNumber()) : TOptional<int32>();
}

bool FFlockAnalyticsProvider::QueueOrSendOnce(FFlockSpooledAnalyticsEvent& Entry, const TOptional<int32>& SessionNumber,
	const FFlockDeviceInfo* Device, bool bWaitForSignIn)
{
	FFlockDeviceInfo Described = Device != nullptr ? *Device : LaunchDevice;
	Described.Platform = Config.GetSessionPlatform(FlockDefaultEvents::PlatformName(Described.Platform));
	Described.SystemLanguage = FlockDefaultEvents::LanguageTag(Described.SystemLanguage);
	FlockDefaultEvents::AddParameters(Entry.Event.Properties, Described, SessionNumber);
	if (QueueAsItIsOrSendOnce(Entry))
	{
		return true;
	}
	// Not spooled, and nobody signed in to send it for. The SDK's launch events and session ends wait in memory for the sign-in;
	// a game's event is dropped.
	if (bWaitForSignIn)
	{
		EventsWaitingForSignIn.Add(Entry);
		return false;
	}
	Logger->LogDebug(FString::Printf(
		TEXT("Event '%s' dropped: nobody is signed in and there is no spool to hold it."), *Entry.Event.EventName));
	return false;
}

bool FFlockAnalyticsProvider::QueueAsItIsOrSendOnce(FFlockSpooledAnalyticsEvent& Entry)
{
	if (Deps.AnalyticsEventCache.IsValid()
		&& !Deps.AnalyticsEventCache->Enqueue(FFlockAnalyticsJson::SerializeSpooledAnalyticsEvent(Entry)).IsEmpty())
	{
		return true;
	}

	// Not spooled — caching is off, or the disk refused it. With nobody signed in it cannot be sent: the route refuses a
	// request with no sign-in.
	if (!AuthSessionRef->IsAuthenticated())
	{
		return false;
	}

	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = AuthSessionRef;
	const FString Url = AnalyticsUrl(FlockEndpoints::AnalyticsEvents);
	const FString Body = FFlockAnalyticsJson::SerializeAnalyticsEvents({ Entry.Event });
	Execute<FFlockAnalyticsAck>(
		UntilConsentIsWithdrawnOrDataErased<FFlockAnalyticsAck>([ClientRef, SessionRef, Url, Body](TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnAttempt)
		{
			return ClientRef->PostJsonAcceptingNoContent<FFlockAnalyticsAck>(Url, SessionRef->GetAuthHeaders(), Body, MoveTemp(OnAttempt));
		}),
		nullptr, TEXT("Track event"), /*bIdempotent*/ false);
	return true;
}

void FFlockAnalyticsProvider::HandleAuthenticated(const FString& PlayerId)
{
	if (PlayerId.IsEmpty())
	{
		return;
	}
	SendEventsWaitingForSignIn(PlayerId);
	// Ends that could not be queued, a session an ended launch left open among them, go now that someone is signed in.
	DeliverEndsTheQueueCouldNotSave();
	if (!Deps.AnalyticsEventCache.IsValid())
	{
		return;
	}

	// Events recorded while nobody was signed in belong to whoever signs in next. An event that already carries a
	// player keeps it: reassigning it would credit one player's play to another.
	TArray<FString> Handles;
	TArray<FString> Payloads;
	Deps.AnalyticsEventCache->PeekBatch(Deps.AnalyticsEventCache->PendingCount(), Handles, Payloads);

	int32 Attributed = 0;
	for (int32 Index = 0; Index < Handles.Num(); ++Index)
	{
		FFlockSpooledAnalyticsEvent Entry;
		if (!FFlockAnalyticsJson::DeserializeSpooledAnalyticsEvent(Payloads[Index], Entry) || !Entry.Event.PlayerId.IsEmpty())
		{
			continue;
		}
		Entry.Event.PlayerId = PlayerId;
		Deps.AnalyticsEventCache->Replace(Handles[Index], FFlockAnalyticsJson::SerializeSpooledAnalyticsEvent(Entry));
		++Attributed;
	}

	if (Attributed > 0)
	{
		Logger->LogDebug(FString::Printf(TEXT("Attributed %d event(s) recorded before sign-in to %s"),
			Attributed, *PlayerId));
	}
	// Whether or not anything was attributed: nothing is delivered while nobody is signed in, so a previous player's
	// events have been waiting for this too.
	const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
	FlushAnalyticsEvents([WeakSelf, TakenBefore = DeliveriesTaken](TFlockResult<FFlockAnalyticsAck> Result)
	{
		const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
		if (Self.IsValid() && Result.bSuccess && Self->DeliveriesTaken != TakenBefore)
		{
			Self->FlushWaitSeconds = 0.f;
		}
	});
}

FFlockExceptionCaptureCoverage FFlockAnalyticsProvider::ComputeCoverage(bool bCaptureEnabled, bool bLoggingCompiledIn,
	bool bEnsuresCompiledIn, bool bBlueprintGuardCompiledIn, const FString& BuildConfiguration)
{
	FFlockExceptionCaptureCoverage Coverage;
	Coverage.bEnabled = bCaptureEnabled;
	Coverage.bLogErrors = bCaptureEnabled && bLoggingCompiledIn;
	// An ensure reaches the SDK only as an Error line, so it needs logging compiled in as well as ensures.
	Coverage.bEnsures = bCaptureEnabled && bLoggingCompiledIn && bEnsuresCompiledIn;
	// The engine broadcasts script exceptions in every configuration; only its loop and recursion detection is
	// compiled out of Shipping and Test.
	Coverage.bBlueprintExceptions = bCaptureEnabled;
	Coverage.bBlueprintInfiniteLoops = bCaptureEnabled && bBlueprintGuardCompiledIn;
	Coverage.bCrashes = bCaptureEnabled;
	Coverage.BuildConfiguration = BuildConfiguration;
	return Coverage;
}

FFlockExceptionCaptureCoverage FFlockAnalyticsProvider::GetExceptionCaptureCoverage() const
{
	if (CoverageOverride.IsSet())
	{
		return CoverageOverride.GetValue();
	}
	// A running sink, not the setting: capture is also off when analytics is, or when this process may not tap the log
	// at all, and coverage must not claim faults nothing is listening for.
	return ComputeCoverage(LogSink.IsValid(), !NO_LOGGING, DO_ENSURE != 0, DO_BLUEPRINT_GUARD != 0,
		LexToString(FApp::GetBuildConfiguration()));
}

void FFlockAnalyticsProvider::ReportCaptureCoverage()
{
	const FFlockExceptionCaptureCoverage Coverage = GetExceptionCaptureCoverage();
	// Nothing to say when capture is off — the project chose that — or when nothing is out of reach. Nor while nothing
	// is collected: the notice would be dropped, and then recorded as sent.
	if (!Coverage.bEnabled || Coverage.IsComplete() || !IsCollecting())
	{
		return;
	}

	// Once per build, not per launch: the answer cannot change until the build does, and a shipped game would
	// otherwise send the same notice every time a player starts it.
	const FString BuildKey = FString::Printf(TEXT("%s|%s|%s"), *Coverage.BuildConfiguration, *GameVersion, *SdkVersion);
	if (!Deps.CoverageNoticeMarkerPath.IsEmpty())
	{
		FString SentFor;
		if (FFileHelper::LoadFileToString(SentFor, *Deps.CoverageNoticeMarkerPath) && SentFor == BuildKey)
		{
			return;
		}
	}

	// A Shipping or Test build compiles its own log output away, so a warning in the log would never be read. The
	// notice goes to the diagnostics dashboard instead.
	FFlockLogEventRequest Event = MakeLogEvent(EFlockLogEventType::Debug, CoverageNoticeName);
	Event.Data.ExtraData.Add(TEXT("build_configuration"), Coverage.BuildConfiguration);
	Event.Data.ExtraData.Add(TEXT("log_errors"), BoolWire(Coverage.bLogErrors));
	Event.Data.ExtraData.Add(TEXT("ensures"), BoolWire(Coverage.bEnsures));
	Event.Data.ExtraData.Add(TEXT("blueprint_exceptions"), BoolWire(Coverage.bBlueprintExceptions));
	Event.Data.ExtraData.Add(TEXT("blueprint_infinite_loops"), BoolWire(Coverage.bBlueprintInfiniteLoops));
	Event.Data.ExtraData.Add(TEXT("crashes"), BoolWire(Coverage.bCrashes));
	QueueLogEvent(MoveTemp(Event));

	if (!Deps.CoverageNoticeMarkerPath.IsEmpty())
	{
		FFileHelper::SaveStringToFile(BuildKey, *Deps.CoverageNoticeMarkerPath);
	}
}

void FFlockAnalyticsProvider::QueueRepeatReports(const TArray<FFlockRepeatedExceptionCounter::FRepeatReport>& Summaries)
{
	for (const FFlockRepeatedExceptionCounter::FRepeatReport& Summary : Summaries)
	{
		// The category, source and kind the first report carried, so the repeats are counted where it was.
		FFlockLogDetails Details = Summary.Details;
		// The first occurrence was reported when its window opened; this entry carries only what came after it.
		Details.ExtraData.Add(TEXT("repeat_count"), FString::FromInt(Summary.Repeats));
		Details.ExtraData.Add(TEXT("repeat_window_seconds"), FString::SanitizeFloat(RepeatedExceptions.GetRepeatWindowSeconds()));
		// Already counted toward the termination report when each repeat arrived, so SpoolException, not LogException.
		SpoolException(Summary.Message, Summary.StackTrace, Details);
	}
}

void FFlockAnalyticsProvider::RecordTransaction(const FFlockAnalyticsTransactionRequest& InRequest,
	TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	SendTransaction(InRequest, /*bWaitsForConsent*/ false, MoveTemp(OnComplete));
}

void FFlockAnalyticsProvider::RecordTransactionWithConsent(const FFlockAnalyticsTransactionRequest& InRequest)
{
	if (IsCollecting())
	{
		SendTransaction(InRequest, /*bWaitsForConsent*/ true, nullptr);
	}
}

void FFlockAnalyticsProvider::SendTransaction(const FFlockAnalyticsTransactionRequest& InRequest, bool bWaitsForConsent,
	TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	// The backend requires a player id on the body, so this is gated on sign-in (a spec-driven gate,
	// not one inferred from a 401): a pre-auth call fails here rather than 401'ing on the wire.
	if (!AuthSessionRef->IsAuthenticated())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Auth,
				TEXT("RecordTransaction needs a signed-in player, and none is"), FFlockErrorHints::SignInFirst())));
		}
		return;
	}
	if (InRequest.Amount < 0.0)
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
				FString::Printf(TEXT("The transaction amount is below zero: %f"), InRequest.Amount), TEXT("Pass an amount of zero or more."))));
		}
		return;
	}

	FFlockAnalyticsTransactionRequest Request = InRequest;
	if (Request.PlayerId.IsEmpty())
	{
		Request.PlayerId = AuthSessionRef->GetPlayerId();
	}
	if (Request.SessionId.IsEmpty())
	{
		Request.SessionId = GetCurrentSessionId();
	}
	if (Request.CreatedAt.IsEmpty())
	{
		Request.CreatedAt = FDateTime::UtcNow().ToIso8601();
	}

	FString Body;
	if (!FFlockJsonUtils::StructToWireJson(Request, Body, /*bOmitEmptyStrings*/ true))
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Fail(FFlockError::Make(EFlockErrorType::Serialization,
				TEXT("The SDK could not write the transaction's body"))));
		}
		return;
	}

	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = AuthSessionRef;
	const FString Url = AnalyticsUrl(FlockEndpoints::AnalyticsTransactions);

	// Bare route: the response is a free-form object nobody reads, so success is the 2xx. Sent like a purchase: a transaction
	// the server may already hold is never sent again (only 408 and 429 are), or its revenue would count twice.
	FFlockRetryHandler::FOperation<FFlockAnalyticsAck> Send =
		[ClientRef, SessionRef, Url, Body](TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnAttempt)
		{
			return ClientRef->PostJsonAcceptingNoContent<FFlockAnalyticsAck>(Url, SessionRef->GetAuthHeaders(), Body, MoveTemp(OnAttempt));
		};
	if (bWaitsForConsent)
	{
		Send = UntilConsentIsWithdrawnOrDataErased<FFlockAnalyticsAck>(MoveTemp(Send));
	}
	Execute<FFlockAnalyticsAck>(MoveTemp(Send), MoveTemp(OnComplete), TEXT("Record transaction"), /*bIdempotent*/ false);
}

void FFlockAnalyticsProvider::StartSession(const FString& InPlayerIdOrEmpty,
	TFunction<void(TFlockResult<FString>)> OnComplete)
{
	// Empty means "whoever is signed in" — the SDK already knows, so callers should not have to.
	const FString InPlayerId = InPlayerIdOrEmpty.IsEmpty() ? AuthSessionRef->GetPlayerId() : InPlayerIdOrEmpty;

	// Remembered before the consent gate, so a sign-in that happens while gated still leaves us able
	// to open the session the moment consent arrives.
	if (!InPlayerId.IsEmpty())
	{
		KnownPlayerId = InPlayerId;
	}

	if (!IsCollecting() || !Deps.Session.IsValid())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FString>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
				TEXT("Analytics is not collecting: it is turned off, or the player has not given consent"), TEXT("Turn on Analytics Enabled under Project Settings > Plugins > Flock SDK Settings. With Analytics Require Explicit Consent on, also record the player's consent with SetConsent(true) before starting a session."))));
		}
		return;
	}
	if (!RequireNotEmpty<FString>(InPlayerId, TEXT("PlayerId"), OnComplete))
	{
		return;
	}
	// Replace rather than ignore: handing back the stale id and leaving the old session running was
	// silent data loss — that session's metrics never reached anyone.
	if (Deps.Session->IsActive())
	{
		const bool bAnotherPlayer = !Deps.Session->GetPlayerId().Equals(InPlayerId, ESearchCase::CaseSensitive);
		EndSessionFor(EFlockSessionEndReason::Restarted,
			bAnotherPlayer ? FlockDefaultEvents::PlayerChanged : FlockDefaultEvents::Restarted, nullptr);
	}

	// This session's record replaces the one an end the queue could not save was kept in, so that end goes out first.
	DeliverEndsTheQueueCouldNotSave();

	// The game may have withdrawn consent when it heard the earlier session had ended.
	if (!IsCollecting())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FString>::Fail(ConsentWithdrawnOrDataErasedError()));
		}
		return;
	}

	const FString LocalId = Deps.Session->Start(InPlayerId);

	// The marker runs from start-up; it names this session now, so a crash before the server replies still names it.
	StartLaunchMarker();
	if (Deps.TerminationTracker.IsValid())
	{
		Deps.TerminationTracker->NoteSessionStarted(LocalId, InPlayerId);
	}

	if (UFlockEvents* EventsPtr = Events.Get())
	{
		EventsPtr->InvokeSessionStarted(LocalId);
	}

	// Previous runs' ends go out before this session registers, at a moment a bearer is definitely
	// live. Anything still queued after this drains on the ordinary flush triggers.
	FlushSessionEnds(nullptr);

	RegisterActiveSession(MoveTemp(OnComplete));
}

FFlockSessionStartRequest FFlockAnalyticsProvider::MakeStartRequest(const FFlockSessionSnapshot& Snapshot) const
{
	FFlockSessionStartRequest Request;
	Request.PlayerId = Snapshot.PlayerId;
	const FFlockDeviceInfo Device = CollectDeviceInfo(SdkVersion);
	Request.Platform = Config.GetSessionPlatform(Device.Platform);
	Request.DeviceType = Device.DeviceType;
	Request.GameVersionId = GameVersion;
	// The snapshot's own start time, so a session registered late — from the spool, days after the
	// fact — is not backdated to the moment we got around to sending it.
	Request.StartedAt = Snapshot.StartTimeUtc.IsEmpty() ? FDateTime::UtcNow().ToIso8601() : Snapshot.StartTimeUtc;
	Request.SdkVersion = Snapshot.DeviceInfo.SdkVersion;
	return Request;
}

FString FFlockAnalyticsProvider::MakeStartBody(const FFlockSessionSnapshot& Snapshot, bool bSayWhatWaits) const
{
	const TSharedPtr<FJsonObject> Body = FFlockJsonUtils::StructToWireObject(MakeStartRequest(Snapshot), /*bOmitEmptyStrings*/ true);
	const TOptional<FFlockSessionPending> Pending = bSayWhatWaits ? WhatEarlierLaunchesLeft() : TOptional<FFlockSessionPending>();
	if (Body.IsValid() && Pending.IsSet())
	{
		Body->SetObjectField(TEXT("pending"), FFlockJsonUtils::StructToWireObject(Pending.GetValue(), /*bOmitEmptyStrings*/ true));
	}
	FString Json;
	if (Body.IsValid())
	{
		FJsonSerializer::Serialize(Body.ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json));
	}
	return Json;
}

TOptional<FFlockSessionPending> FFlockAnalyticsProvider::WhatEarlierLaunchesLeft() const
{
	FFlockSessionPending Pending;
	TOptional<FDateTime> Oldest;
	const auto NoteTime = [&Pending, &Oldest](const FString& Made)
	{
		FDateTime Time;
		if (FDateTime::ParseIso8601(*Made, Time) && (!Oldest.IsSet() || Time < Oldest.GetValue()))
		{
			Oldest = Time;
			Pending.OldestAt = Made;
		}
	};
	// Oldest first, so the first one's time is its queue's oldest.
	const auto Count = [&NoteTime](const TSharedPtr<IFlockEventCache>& Queue, const TSet<FString>& Earlier, TFunctionRef<FString(const FString&)> TimeOf)
	{
		int32 Found = 0;
		if (!Queue.IsValid() || Queue->PendingCount() == 0 || Earlier.Num() == 0)
		{
			return Found;
		}
		for (const FString& Handle : Queue->AllHandles())
		{
			if (!Earlier.Contains(Handle))
			{
				continue;
			}
			FString Payload;
			if (Found++ == 0 && Queue->Read(Handle, Payload))
			{
				NoteTime(TimeOf(Payload));
			}
		}
		return Found;
	};
	Pending.Events = Count(Deps.AnalyticsEventCache, EventsFromEarlierLaunches, [](const FString& Payload)
	{
		FFlockSpooledAnalyticsEvent Entry;
		return FFlockAnalyticsJson::DeserializeSpooledAnalyticsEvent(Payload, Entry) ? Entry.Event.Timestamp : FString();
	});
	Pending.LogEvents = Count(Deps.LogEventCache, LogEventsFromEarlierLaunches, [](const FString& Payload)
	{
		FFlockLogEventRequest Entry;
		return FFlockAnalyticsJson::DeserializeEvent(Payload, Entry) ? Entry.Timestamp : FString();
	});
	Pending.SessionEnds = Count(Deps.SessionEndCache, SessionEndsFromEarlierLaunches, [](const FString& Payload)
	{
		FFlockSessionSnapshot End;
		return FFlockAnalyticsJson::DeserializeSnapshot(Payload, End) ? End.EndTimeUtc : FString();
	});
	return Pending.Events + Pending.LogEvents + Pending.SessionEnds > 0 ? TOptional<FFlockSessionPending>(Pending) : TOptional<FFlockSessionPending>();
}

bool FFlockAnalyticsProvider::RegistrationMustWait(const FString& LocalSessionId) const
{
	const FRegistrationWait* Wait = RegistrationWaits.Find(LocalSessionId);
	return Wait != nullptr && NowSeconds() < Wait->OverAt;
}

void FFlockAnalyticsProvider::NoteRegistrationAnswer(const FString& LocalSessionId, const TFlockResult<FFlockSessionStartResponse>& Result)
{
	if (Result.bSuccess && !Result.Value.SessionId.IsEmpty())
	{
		RegistrationWaits.Remove(LocalSessionId);
		return;
	}
	// The server makes a session each time it is asked, so one it may have made is not asked for again soon. A request that never
	// reached it, or that it refused, made none.
	const bool bMayHaveMadeOne = Result.bSuccess || (FFlockError::LeavesTheOutcomeUnknown(Result.Error)
		&& (Result.Error.Type != EFlockErrorType::Connection || Result.Error.bConnectionDropped));
	if (bMayHaveMadeOne)
	{
		// Heartbeats may be turned off, with an interval of 0.
		const double Shortest = Config.HeartbeatIntervalSeconds > 0.f ? Config.HeartbeatIntervalSeconds : 30.0;
		FRegistrationWait& Wait = RegistrationWaits.FindOrAdd(LocalSessionId);
		Wait.Seconds = FMath::Min(FMath::Max(Wait.Seconds, Shortest) * 2.0, FMath::Max<double>(MaxFlushWaitSeconds, Shortest));
		Wait.OverAt = NowSeconds() + Wait.Seconds;
	}
}

void FFlockAnalyticsProvider::RegisterActiveSession(TFunction<void(TFlockResult<FString>)> OnComplete)
{
	if (!Deps.Session.IsValid() || !Deps.Session->IsActive())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FString>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
				TEXT("No analytics session is open to register"), TEXT("Start one with StartSession, or leave Analytics Auto Start Session on under Project Settings > Plugins > Flock SDK Settings."))));
		}
		return;
	}
	if (bRegistrationInFlight)
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FString>::Ok(Deps.Session->GetServerSessionId()));
		}
		return;
	}

	bRegistrationInFlight = true;
	const FString LocalId = Deps.Session->GetSessionId();
	// Its end is not registered again while this is on its way: the answer may still give the end its id.
	RegisteringSessionId = LocalId;

	const FString Body = MakeStartBody(Deps.Session->TakeSnapshot(), /*bSayWhatWaits*/ true);

	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = AuthSessionRef;
	const FString Url = AnalyticsUrl(FlockEndpoints::AnalyticsSessions);
	const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();

	Execute<FFlockSessionStartResponse>(
		UntilConsentIsWithdrawnOrDataErased<FFlockSessionStartResponse>([ClientRef, SessionRef, Url, Body](TFunction<void(TFlockResult<FFlockSessionStartResponse>)> OnAttempt)
		{
			return ClientRef->PostJsonRaw<FFlockSessionStartResponse>(Url, SessionRef->GetAuthHeaders(), Body, MoveTemp(OnAttempt));
		}, LocalId),
		[WeakSelf, LocalId, OnComplete](TFlockResult<FFlockSessionStartResponse> Result)
		{
			const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
			if (!Self.IsValid())
			{
				return;
			}
			Self->NoteRegistrationAnswer(LocalId, Result);
			// Not when consent was withdrawn meanwhile: another session's registration may be on its way by now.
			if (Self->RegisteringSessionId == LocalId)
			{
				Self->bRegistrationInFlight = false;
				Self->RegisteringSessionId.Reset();
			}

			// The local session keeps running either way; the server id only affects delivery, and a
			// failure here is healed by the heartbeat or, failing that, from the spool. A 2xx with no
			// id counts as a failure — adopting an empty id would look registered while being anything
			// but, and nothing would ever retry.
			const bool bRegistered = Result.bSuccess && !Result.Value.SessionId.IsEmpty();
			const bool bStillSameSession = bRegistered && Self->Deps.Session.IsValid()
				&& Self->Deps.Session->IsActive() && Self->Deps.Session->GetSessionId() == LocalId;
			if (bStillSameSession)
			{
				Self->Deps.Session->SetServerSessionId(Result.Value.SessionId);
				// Persist at once, so a crash cannot strand a registered session without its id and
				// leave recovery to register it a second time.
				Self->Deps.Session->PersistState();
				if (Self->Deps.TerminationTracker.IsValid())
				{
					Self->Deps.TerminationTracker->SetServerSessionId(Result.Value.SessionId);
				}
				// Only here, for the session still running. A session that ended first is registered from the spool,
				// possibly by a later launch, and announcing that one would hand listeners an id from another run.
				if (UFlockEvents* EventsPtr = Self->Events.Get())
				{
					EventsPtr->InvokeSessionRegistered(LocalId, Result.Value.SessionId);
				}
			}
			else if (bRegistered)
			{
				// The session ended while this was on its way: its end, queued or waiting, is closed under this id.
				Self->Logger->LogDebug(FString::Printf(
					TEXT("Session '%s' ended before its registration was answered; its end is closed under server session '%s'"),
					*LocalId, *Result.Value.SessionId));
				Self->GiveServerIdToEnd(LocalId, Result.Value.SessionId);
			}
			if (!bStillSameSession)
			{
				// Ends held back while this was on its way go now.
				Self->FlushSessionEnds(nullptr);
				Self->DeliverEndsTheQueueCouldNotSave();
				// And the session that began meanwhile, whose own start was not sent beside this one. Never this session's again at once.
				if (Self->Deps.Session.IsValid() && Self->Deps.Session->GetSessionId() != LocalId)
				{
					Self->TryHealRegistration();
				}
			}

			if (OnComplete)
			{
				if (bRegistered)
				{
					OnComplete(TFlockResult<FString>::Ok(Result.Value.SessionId));
				}
				else
				{
					OnComplete(TFlockResult<FString>::Fail(Result.bSuccess
						? FFlockError::MakeWithFix(EFlockErrorType::Network,
							TEXT("The server's answer to the session registration has no session id"), FFlockErrorHints::NotFlocksAnswer())
						: Result.Error));
				}
			}
		},
		TEXT("Start session"), /*bIdempotent*/ false);
}

TFunction<bool(const FFlockError&)> FFlockAnalyticsProvider::SignedOutFailurePredicate() const
{
	const TSharedRef<FFlockAuthSession> SessionRef = AuthSessionRef;
	return [SessionRef](const FFlockError& Error)
	{
		return Error.Type == EFlockErrorType::Auth && !SessionRef->IsAuthenticated();
	};
}

void FFlockAnalyticsProvider::TryHealRegistration()
{
	if (!Deps.Session.IsValid() || !Deps.Session->IsActive()
		|| !Deps.Session->GetServerSessionId().IsEmpty() || bRegistrationInFlight || RegistrationMustWait(Deps.Session->GetSessionId()))
	{
		return;
	}
	// Signed out, there is no point spending a request: the end is spooled and will register itself
	// once someone is signed in again.
	if (!AuthSessionRef->IsAuthenticated())
	{
		return;
	}
	RegisterActiveSession(nullptr);
}

void FFlockAnalyticsProvider::StopSessionLocally()
{
	Deps.Session->End();
	Deps.Session->ClearPersistedSession();
	// Every path that closes a session runs this, so the tombstone stops here too — otherwise an
	// explicit EndSession() followed by a clean exit makes the next launch report a crash.
	if (Deps.TerminationTracker.IsValid())
	{
		Deps.TerminationTracker->StopTracking();
	}
}

FFlockSessionSnapshot FFlockAnalyticsProvider::FinishSession(EFlockSessionEndReason Reason, const FString& EventReason,
	bool& bOutSpooled)
{
	Deps.Session->End();
	const FFlockSessionSnapshot Snapshot = Deps.Session->TakeSnapshot();

	// Recorded whatever happens to the end itself. The record is marked before it is dropped, so a record that outlives the
	// drop is ended by a later launch without a second session_end.
	const bool bEventRecorded = RecordSessionEndEvent(Snapshot, EventReason.IsEmpty() ? FlockDefaultEvents::ReasonName(Reason) : EventReason);

	// Spooled before the live record is dropped: at no instant does this end exist only in memory.
	bOutSpooled = false;
	if (Deps.SessionEndCache.IsValid())
	{
		bOutSpooled = !Deps.SessionEndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(Snapshot)).IsEmpty();
	}
	// Not queued (the queue is off, or its write failed): the end waits in memory until it is delivered, sent now when someone
	// is signed in, else at the next sign-in or session start. With the queue on the record is its copy on disk too, kept for
	// the next launch; with the queue off there is nothing to keep it for.
	const bool bKeepRecord = !bOutSpooled && Config.bCacheFailedEvents && Deps.SessionEndCache.IsValid();
	if (!bOutSpooled)
	{
		EndsTheQueueCouldNotSave.Add(Snapshot);
	}
	// Before the drop: a record that outlives it holds the end as it ended, marked when its event was recorded.
	if (bEventRecorded || bKeepRecord)
	{
		Deps.Session->KeepEndedRecord(Snapshot, bEventRecorded);
	}
	if (bKeepRecord)
	{
		Logger->LogError(FString::Printf(TEXT("Session end '%s' could not be written to the session-end queue in %s: the disk is full, or the game cannot write to that folder. Free some space or give the game write access to it. The end is sent at the next sign-in or session start%s."),
			*Snapshot.SessionId, Deps.Launches.IsValid() ? *Deps.Launches->GetFolder() : TEXT("the game's analytics folder"),
			Config.bPersistSessionOnDisk ? TEXT(", or by the next launch") : TEXT("")));
	}
	else
	{
		Deps.Session->ClearPersistedSession();
	}
	// The launch, and its crash marker, go on after a session ends; only a clean quit or shutdown clears the marker.
	if (Deps.TerminationTracker.IsValid())
	{
		Deps.TerminationTracker->NoteSessionEnded();
	}

	if (UFlockEvents* EventsPtr = Events.Get())
	{
		FFlockSessionEndedArgs Args;
		Args.Snapshot = Snapshot;
		Args.Reason = Reason;
		EventsPtr->InvokeSessionEnded(Args);
	}
	return Snapshot;
}

void FFlockAnalyticsProvider::EndSession(EFlockSessionEndReason Reason,
	TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	EndSessionFor(Reason, FString(), MoveTemp(OnComplete));
}

void FFlockAnalyticsProvider::EndSessionFor(EFlockSessionEndReason Reason, const FString& EventReason,
	TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	if (!Deps.Session.IsValid() || !Deps.Session->IsActive())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Ok(FFlockAnalyticsAck()));
		}
		return;
	}

	const int32 StopsBefore = TimesSendingWasStopped;
	bool bSpooled = false;
	const FFlockSessionSnapshot Snapshot = FinishSession(Reason, EventReason, bSpooled);

	if (bSpooled)
	{
		// Delivery is the drain's job from here; this end is simply the newest thing in the queue.
		FlushSessionEnds(MoveTemp(OnComplete));
		return;
	}

	// The game withdrew consent or erased the data when it heard that the session had ended.
	if (TimesSendingWasStopped != StopsBefore)
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Fail(ConsentWithdrawnOrDataErasedError()));
		}
		return;
	}

	// Not queued, so it is sent now when someone is signed in; otherwise it waits in EndsTheQueueCouldNotSave for the next sign-in.
	// It waits there too while its session's start is on its way, or may have been made with no answer.
	if (!AuthSessionRef->IsAuthenticated() || WaitsForItsSessionsStart(Snapshot))
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Ok(FFlockAnalyticsAck()));
		}
		return;
	}
	SendEndTheQueueCouldNotSave(Snapshot, MoveTemp(OnComplete));
}

bool FFlockAnalyticsProvider::WaitsForItsSessionsStart(const FFlockSessionSnapshot& End) const
{
	if (!End.ServerSessionId.IsEmpty())
	{
		return false;
	}
	if (End.SessionId.Equals(RegisteringSessionId, ESearchCase::CaseSensitive))
	{
		return true;
	}
	// With no queue to keep it for the next launch, one session too many is better than an end that is lost.
	const bool bLostIfItWaits = bGameIsEnding && !(Config.bCacheFailedEvents && Deps.SessionEndCache.IsValid());
	return !bLostIfItWaits && RegistrationMustWait(End.SessionId);
}

void FFlockAnalyticsProvider::DeliverEndsTheQueueCouldNotSave()
{
	const TArray<FFlockSessionSnapshot> Ends = EndsTheQueueCouldNotSave;
	for (const FFlockSessionSnapshot& End : Ends)
	{
		if (EndsBeingSent.Contains(End.SessionId))
		{
			continue;
		}
		// Queued again when the queue is on and takes it now; the next flush of the session-end queue sends it.
		if (Config.bCacheFailedEvents && Deps.SessionEndCache.IsValid()
			&& !Deps.SessionEndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(End)).IsEmpty())
		{
			ForgetEndTheQueueCouldNotSave(End.SessionId);
			continue;
		}
		// Nobody to send it for yet: it waits for the next sign-in or session start. One whose session's start waits goes with a later flush.
		if (AuthSessionRef->IsAuthenticated() && !WaitsForItsSessionsStart(End))
		{
			SendEndTheQueueCouldNotSave(End, nullptr);
		}
	}
}

void FFlockAnalyticsProvider::SendEndTheQueueCouldNotSave(const FFlockSessionSnapshot& Snapshot,
	TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	// One send at a time for each end: a sign-in and the session start right after it must not register it twice.
	const FString SessionId = Snapshot.SessionId;
	EndsBeingSent.Add(SessionId);
	const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
	SendEndWithoutSpool(Snapshot, [WeakSelf, SessionId, OnComplete](TFlockResult<FFlockAnalyticsAck> Result)
	{
		if (const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin())
		{
			Self->EndsBeingSent.Remove(SessionId);
			if (Result.bSuccess || IsFinalEndFailure(Result.Error))
			{
				if (!Result.bSuccess)
				{
					Self->Logger->LogWarning(FString::Printf(TEXT("Session end for '%s' rejected (%s); dropping it"), *SessionId, *Result.Error.Message));
				}
				Self->ForgetEndTheQueueCouldNotSave(SessionId);
			}
		}
		if (OnComplete)
		{
			OnComplete(Result);
		}
	});
}

void FFlockAnalyticsProvider::ForgetEndTheQueueCouldNotSave(const FString& SessionId)
{
	EndsTheQueueCouldNotSave.RemoveAll([&SessionId](const FFlockSessionSnapshot& Kept) { return Kept.SessionId == SessionId; });
	// Delivered or queued: a record kept for it on disk is no longer needed, unless a session runs (its record is the new one)
	// or another end still waits in it.
	if (EndsTheQueueCouldNotSave.Num() == 0 && !HasActiveSession() && Deps.Session.IsValid())
	{
		Deps.Session->ClearPersistedSession();
	}
}

void FFlockAnalyticsProvider::GiveServerIdToEnd(const FString& SessionId, const FString& ServerSessionId)
{
	for (FFlockSessionSnapshot& End : EndsTheQueueCouldNotSave)
	{
		if (End.SessionId.Equals(SessionId, ESearchCase::CaseSensitive) && End.ServerSessionId.IsEmpty())
		{
			End.ServerSessionId = ServerSessionId;
		}
	}
	if (Deps.SessionEndCache.IsValid())
	{
		for (const FString& Handle : Deps.SessionEndCache->AllHandles())
		{
			FString Payload;
			FFlockSessionSnapshot Queued;
			if (Deps.SessionEndCache->Read(Handle, Payload) && FFlockAnalyticsJson::DeserializeSnapshot(Payload, Queued)
				&& Queued.SessionId.Equals(SessionId, ESearchCase::CaseSensitive) && Queued.ServerSessionId.IsEmpty())
			{
				Queued.ServerSessionId = ServerSessionId;
				Deps.SessionEndCache->Replace(Handle, FFlockAnalyticsJson::SerializeSnapshot(Queued));
			}
		}
	}
	if (Deps.Session.IsValid())
	{
		Deps.Session->UpdateKeptRecord(SessionId, ServerSessionId, /*bEndEventRecorded*/ false);
	}
}

bool FFlockAnalyticsProvider::IsFinalEndFailure(const FFlockError& Error)
{
	// "The retry handler gave up" is the same question, so it is asked in one place rather than restated here — a permanence
	// table that exists twice drifts the moment an error type is added. Five carve-outs, all meaning "we learned nothing, so
	// keep the record": Auth is a wait for the next sign-in, Cancelled never reached the server at all, a 2xx that could
	// not be read was not the server's answer (a captive portal's page), a game version of another game than
	// the API key's is refused before the server reads the end, and a wrong address has no route that could.
	const bool bUnreadableSuccess = Error.Type == EFlockErrorType::Serialization
		&& Error.StatusCode >= 200 && Error.StatusCode < 300;
	return Error.Type != EFlockErrorType::Auth
		&& Error.Type != EFlockErrorType::Cancelled
		&& !bUnreadableSuccess
		&& Error.ErrorCode != EFlockErrorCode::GameVersionGameVersionNotFound
		&& !Error.IsAboutTheAddress()
		&& !FFlockRetryHandler::ShouldRetry(Error, /*bIdempotent*/ true);
}

void FFlockAnalyticsProvider::SendEndWithoutSpool(const FFlockSessionSnapshot& Snapshot,
	TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	if (!IsCollecting())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Fail(ConsentWithdrawnOrDataErasedError()));
		}
		return;
	}
	if (!Snapshot.ServerSessionId.IsEmpty())
	{
		PatchSessionEnd(Snapshot.ServerSessionId, Snapshot, MoveTemp(OnComplete));
		return;
	}

	const FString Body = MakeStartBody(Snapshot, /*bSayWhatWaits*/ false);
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = AuthSessionRef;
	const FString Url = AnalyticsUrl(FlockEndpoints::AnalyticsSessions);
	const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
	Execute<FFlockSessionStartResponse>(
		UntilConsentIsWithdrawnOrDataErased<FFlockSessionStartResponse>([ClientRef, SessionRef, Url, Body](TFunction<void(TFlockResult<FFlockSessionStartResponse>)> OnAttempt)
		{
			return ClientRef->PostJsonRaw<FFlockSessionStartResponse>(Url, SessionRef->GetAuthHeaders(), Body, MoveTemp(OnAttempt));
		}),
		[WeakSelf, Snapshot, OnComplete, StopsBefore = TimesSendingWasStopped](TFlockResult<FFlockSessionStartResponse> Result)
		{
			const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
			if (!Self.IsValid())
			{
				return;
			}
			Self->NoteRegistrationAnswer(Snapshot.SessionId, Result);
			if (!Result.bSuccess || Result.Value.SessionId.IsEmpty())
			{
				if (OnComplete)
				{
					OnComplete(TFlockResult<FFlockAnalyticsAck>::Fail(Result.bSuccess
						? FFlockError::MakeWithFix(EFlockErrorType::Network,
							TEXT("The server's answer to the session registration has no session id"), FFlockErrorHints::NotFlocksAnswer())
						: Result.Error));
				}
				return;
			}
			// Kept with the end before it is closed: a close that fails is tried again under this id, never registered twice.
			Self->GiveServerIdToEnd(Snapshot.SessionId, Result.Value.SessionId);
			if (TimesSendingWasStopped != StopsBefore)
			{
				if (OnComplete)
				{
					OnComplete(TFlockResult<FFlockAnalyticsAck>::Fail(ConsentWithdrawnOrDataErasedError()));
				}
				return;
			}
			FFlockSessionSnapshot Registered = Snapshot;
			Registered.ServerSessionId = Result.Value.SessionId;
			Self->PatchSessionEnd(Registered.ServerSessionId, Registered, OnComplete);
		},
		TEXT("Register an ended session"), /*bIdempotent*/ false);
}

void FFlockAnalyticsProvider::DiscardSession()
{
	if (!Deps.Session.IsValid() || !Deps.Session->IsActive())
	{
		return;
	}

	const FString DiscardedId = Deps.Session->GetSessionId();
	StopSessionLocally();

	// No spool, no send, and no OnSessionEnded: consent was withdrawn, so this session's record must
	// not leave the device, and a listener reacting to an "ended" session would be reacting to data
	// the player just asked us to forget.
	Logger->LogInfo(FString::Printf(TEXT("Analytics session discarded (consent revoked): %s"), *DiscardedId));
}

void FFlockAnalyticsProvider::HandleLoggedOut()
{
	// Ordinarily a no-op — UFlockSubsystem::Logout() already closed the session while the bearer was
	// still alive. This is the catch-all for every other way auth can end: expiry, revoke, or a
	// direct call on the auth provider.
	EndSession(EFlockSessionEndReason::Logout);
	KnownPlayerId.Reset();
}

bool FFlockAnalyticsProvider::RecoverOrphanedSession(const FString& SessionStatePath)
{
	if (!Deps.Session.IsValid())
	{
		return true;
	}

	const FFlockSession EndedLaunchSession(Config, SessionStatePath);
	FFlockSessionSnapshot Orphan;
	bool bEndEventRecorded = false;
	if (!EndedLaunchSession.RecoverOrphanedSession(Orphan, &bEndEventRecorded))
	{
		return true;
	}

	// Same rule as the termination marker: with collection off the record is dropped rather than
	// left to be re-read on every launch from now on.
	if (!IsCollecting() || !Deps.SessionEndCache.IsValid())
	{
		return true;
	}

	// With Analytics Cache Failed Events off the queue keeps nothing, so the end waits in memory for this launch's first
	// session start, when someone is signed in. Kept for a later launch instead, it was tried and kept again at every launch.
	if (!Config.bCacheFailedEvents)
	{
		if (!bEndEventRecorded)
		{
			RecordSessionEndEvent(Orphan, FlockDefaultEvents::UnexpectedExit);
		}
		EndsTheQueueCouldNotSave.Add(Orphan);
		return true;
	}

	// Spooled before the ended launch is deleted — deleting first loses the session if the write fails.
	if (Deps.SessionEndCache->Enqueue(FFlockAnalyticsJson::SerializeSnapshot(Orphan)).IsEmpty())
	{
		Logger->LogWarning(FString::Printf(
			TEXT("Could not spool the end of orphaned session '%s'; keeping it for the next launch"),
			*Orphan.SessionId));
		return false;
	}
	// Once per session: a record whose session_end was recorded when it ended gets none now.
	if (!bEndEventRecorded)
	{
		RecordSessionEndEvent(Orphan, FlockDefaultEvents::UnexpectedExit);
	}
	Logger->LogInfo(FString::Printf(
		TEXT("Recovered a session a launch that ended left open: %s (ended at %s)"),
		*Orphan.SessionId, *Orphan.EndTimeUtc));
	return true;
}

bool FFlockAnalyticsProvider::RecordSessionEndEvent(const FFlockSessionSnapshot& Snapshot, const FString& Reason)
{
	// Collecting is the callers' to check: a session runs only while collecting, and a recovered one is dropped when not.
	if (!Config.bSendDefaultEvents || Snapshot.SessionId.IsEmpty())
	{
		return false;
	}
	FFlockSpooledAnalyticsEvent Entry;
	// The session it ends, so the record kept for it can be marked when an event that waited for a sign-in goes out.
	Entry.LocalSessionId = Snapshot.SessionId;
	// The session's own player, so an end found while another player is signed in, or nobody is, is credited to whoever played.
	Entry.Event.PlayerId = !Snapshot.PlayerId.IsEmpty() ? Snapshot.PlayerId
		: (AuthSessionRef->IsAuthenticated() ? AuthSessionRef->GetPlayerId() : FString());
	Entry.Event.EventName = FlockDefaultEvents::SessionEnd;
	Entry.Event.EventCategory = FlockDefaultEvents::SessionCategory;
	// Empty while the session has not reached the server; the server keeps the event without one.
	if (!Snapshot.ServerSessionId.IsEmpty() && !RefusedSessionIds.Contains(Snapshot.ServerSessionId))
	{
		Entry.Event.SessionId = Snapshot.ServerSessionId;
	}
	Entry.Event.Timestamp = Snapshot.EndTimeUtc.IsEmpty() ? FDateTime::UtcNow().ToIso8601() : Snapshot.EndTimeUtc;
	Entry.Event.Properties = FlockDefaultEvents::SessionEndProperties(Snapshot, Reason);
	// The session's own device and build: a session recovered after an update ran on the older one. A record from a build
	// that kept no device has this launch's.
	const bool bKeptItsDevice = !Snapshot.DeviceInfo.Platform.IsEmpty() || !Snapshot.DeviceInfo.SdkVersion.IsEmpty();
	return QueueOrSendOnce(Entry, Snapshot.SessionNumber, bKeptItsDevice ? &Snapshot.DeviceInfo : nullptr, /*bWaitForSignIn*/ true);
}

bool FFlockAnalyticsProvider::RecordDefaultEvent(const FString& EventName, const FString& EventCategory, const FFlockCommandData& Properties)
{
	if (!IsCollecting() || !Config.bSendDefaultEvents)
	{
		return false;
	}
	FFlockSpooledAnalyticsEvent Entry = MakeEventEntry(EventName, EventCategory, Properties);
	return QueueOrSendOnce(Entry, CurrentSessionNumber());
}

void FFlockAnalyticsProvider::SettleWhetherThisGameRanBefore()
{
	if (!Config.bSendDefaultEvents || Deps.DefaultEventsRecordPath.IsEmpty())
	{
		return;
	}
	FlockDefaultEvents::FLaunchRecord Record = FlockDefaultEvents::FLaunchRecord::Load(Deps.DefaultEventsRecordPath);
	// A version remembered with no first_launch is a new install's too, waiting since an earlier build.
	if (Record.bFirstLaunchRecorded || Record.bFirstLaunchOwed || !Record.LastAppVersion.IsEmpty())
	{
		return;
	}
	// The device id and the consent decision are shared by every game of this project, so once another game kept a record or a
	// folder here they may be that game's.
	TArray<FString> Records;
	IFileManager::Get().FindFiles(Records, *FPaths::Combine(FPaths::GetPath(Deps.DefaultEventsRecordPath), TEXT("default_events*.json")), /*Files*/ true, /*Directories*/ false);
	Records.Remove(FPaths::GetCleanFilename(Deps.DefaultEventsRecordPath));
	TArray<FString> Games;
	if (Deps.Launches.IsValid() && !Deps.Launches->GetFolder().IsEmpty())
	{
		// <games>/<game key>/launches/<launch>
		const FString ThisGame = FPaths::GetPath(FPaths::GetPath(Deps.Launches->GetFolder()));
		IFileManager::Get().FindFiles(Games, *FPaths::Combine(FPaths::GetPath(ThisGame), TEXT("*")), /*Files*/ false, /*Directories*/ true);
		Games.Remove(FPaths::GetCleanFilename(ThisGame));
	}
	const bool bAnotherGameRanHere = Records.Num() > 0 || Games.Num() > 0;
	const bool bRanBefore = (!bAnotherGameRanHere && (Deps.bDeviceIdWasKept || (Deps.ConsentStore.IsValid() && Deps.ConsentStore->HasDecision())))
		|| (Deps.Session.IsValid() && Deps.Session->GetSessionNumber() > 0);
	(bRanBefore ? Record.bFirstLaunchRecorded : Record.bFirstLaunchOwed) = true;
	Record.Save(Deps.DefaultEventsRecordPath);
}

void FFlockAnalyticsProvider::RecordLaunchEvents()
{
	if (bLaunchEventsRecorded || !IsCollecting() || !Config.bSendDefaultEvents)
	{
		return;
	}
	bLaunchEventsRecorded = true;
	RecordLaunchEvent(FlockDefaultEvents::AppOpen);

	// Nowhere to remember them, so neither can be told apart from the launch before.
	if (Deps.DefaultEventsRecordPath.IsEmpty())
	{
		return;
	}
	const FlockDefaultEvents::FLaunchRecord Record = FlockDefaultEvents::FLaunchRecord::Load(Deps.DefaultEventsRecordPath);
	if (!Record.bFirstLaunchRecorded)
	{
		RecordLaunchEvent(FlockDefaultEvents::FirstLaunch);
	}
	// app_update when this game's version differs from the one it last started with here; the first start only remembers it.
	if (Record.LastAppVersion.IsEmpty())
	{
		NoteLaunchEventRecorded(FlockDefaultEvents::AppUpdate);
	}
	else if (!Record.LastAppVersion.Equals(LaunchDevice.AppVersion, ESearchCase::CaseSensitive))
	{
		FFlockCommandData Properties;
		Properties.Set(FlockDefaultEvents::PreviousAppVersion, Record.LastAppVersion);
		RecordLaunchEvent(FlockDefaultEvents::AppUpdate, Properties);
	}
}

void FFlockAnalyticsProvider::RecordLaunchEvent(const FString& EventName, const FFlockCommandData& Properties)
{
	FFlockSpooledAnalyticsEvent Entry = MakeEventEntry(EventName, FlockDefaultEvents::AppCategory, Properties);
	// With no queue to hold it and nobody to send it for, it waits in memory for the sign-in, and is remembered then.
	if (QueueOrSendOnce(Entry, CurrentSessionNumber(), nullptr, /*bWaitForSignIn*/ true))
	{
		NoteLaunchEventRecorded(EventName);
	}
}

void FFlockAnalyticsProvider::SendEventsWaitingForSignIn(const FString& PlayerId)
{
	if (EventsWaitingForSignIn.Num() == 0)
	{
		return;
	}
	TArray<FFlockSpooledAnalyticsEvent> Waiting = MoveTemp(EventsWaitingForSignIn);
	EventsWaitingForSignIn.Reset();
	if (!IsCollecting())
	{
		return;
	}
	for (FFlockSpooledAnalyticsEvent Entry : Waiting)
	{
		// A session_end keeps the player whose session it was; a launch event belongs to whoever signed in.
		const bool bHadNoPlayer = Entry.Event.PlayerId.IsEmpty();
		if (bHadNoPlayer)
		{
			Entry.Event.PlayerId = PlayerId;
		}
		if (bHadNoPlayer && !AuthSessionRef->IsAuthenticated())
		{
			Entry.Event.PlayerId.Reset();
		}
		// The flock_ parameters were added when it was recorded, so they are not added again.
		if (!QueueAsItIsOrSendOnce(Entry))
		{
			// The sign-in ended again before this ran: it waits for the next one, as it was.
			EventsWaitingForSignIn.Add(Entry);
			continue;
		}
		NoteLaunchEventRecorded(Entry.Event.EventName);
		if (Entry.Event.EventName.Equals(FlockDefaultEvents::SessionEnd, ESearchCase::CaseSensitive) && Deps.Session.IsValid())
		{
			Deps.Session->UpdateKeptRecord(Entry.LocalSessionId, FString(), /*bEndEventRecorded*/ true);
		}
	}
}

void FFlockAnalyticsProvider::NoteLaunchEventRecorded(const FString& EventName)
{
	const bool bFirstLaunch = EventName.Equals(FlockDefaultEvents::FirstLaunch, ESearchCase::CaseSensitive);
	const bool bAppUpdate = EventName.Equals(FlockDefaultEvents::AppUpdate, ESearchCase::CaseSensitive);
	if ((!bFirstLaunch && !bAppUpdate) || Deps.DefaultEventsRecordPath.IsEmpty())
	{
		return;
	}
	FlockDefaultEvents::FLaunchRecord Record = FlockDefaultEvents::FLaunchRecord::Load(Deps.DefaultEventsRecordPath);
	if (bFirstLaunch)
	{
		Record.bFirstLaunchRecorded = true;
	}
	else
	{
		Record.LastAppVersion = LaunchDevice.AppVersion;
	}
	Record.Save(Deps.DefaultEventsRecordPath);
}

void FFlockAnalyticsProvider::StartLaunchMarker()
{
	if (!IsCollecting() || !Deps.TerminationTracker.IsValid() || Deps.TerminationTracker->IsTracking())
	{
		return;
	}
	FFlockTerminationMarker Seed;
	Seed.AppVersion = LaunchDevice.AppVersion;
	Seed.SdkVersion = SdkVersion;
	Deps.TerminationTracker->BeginTracking(Seed);
}

void FFlockAnalyticsProvider::PatchSessionEnd(const FString& ServerSessionId,
	const FFlockSessionSnapshot& Snapshot, TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete,
	TFunction<bool(const FFlockError&)> IsExpectedFailure)
{
	FFlockSessionEndRequest Request;
	Request.DurationSeconds = FMath::RoundToInt(Snapshot.DurationSeconds);
	Request.ScreensViewed = Snapshot.ScreensViewed;
	Request.IsBounce = Snapshot.IsBounce;
	Request.EndedAt = Snapshot.EndTimeUtc;

	FString Body;
	FFlockJsonUtils::StructToWireJson(Request, Body, /*bOmitEmptyStrings*/ true);

	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = AuthSessionRef;
	const FString Url = AnalyticsUrl(FlockEndpoints::AnalyticsSessionById(ServerSessionId));

	Execute<FFlockAnalyticsAck>(
		UntilConsentIsWithdrawnOrDataErased<FFlockAnalyticsAck>([ClientRef, SessionRef, Url, Body](TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnAttempt)
		{
			return ClientRef->PatchJsonAcceptingNoContent<FFlockAnalyticsAck>(Url, SessionRef->GetAuthHeaders(), Body, MoveTemp(OnAttempt));
		}),
		MoveTemp(OnComplete), TEXT("End session"), /*bIdempotent*/ true, /*MaxRetriesOverride*/ -1,
		/*bAllowAuthRetry*/ true, MoveTemp(IsExpectedFailure));
}

void FFlockAnalyticsProvider::FlushSessionEnds(TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	// Without consent nothing goes: an earlier launch, or another copy of the game, may have queued before the player's no.
	if (!IsCollecting() || !Deps.SessionEndCache.IsValid() || Deps.SessionEndCache->PendingCount() == 0 || bEndFlushInFlight)
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Ok(FFlockAnalyticsAck()));
		}
		return;
	}

	// `POST analytics/sessions` requires `player_id`, so a pass that may have to register cannot
	// succeed with nobody signed in — left ungated it 401s on the flush interval for the whole run.
	// Gating the pass rather than just the register step costs little: an end that already has a
	// server id is normally delivered at FinishSession time, while the bearer is still live.
	// StartSession drains this the moment someone signs in, the first moment it could have worked.
	//
	// The log spool is deliberately NOT gated this way. Whether a route needs auth is read off the
	// OpenAPI spec and nothing else: `log_event` declares no security and its body carries no player,
	// so a log entry has no reason to wait for a sign-in.
	if (!AuthSessionRef->IsAuthenticated())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Ok(FFlockAnalyticsAck()));
		}
		return;
	}

	bEndFlushInFlight = true;
	SendNextEnd(MakeShared<TSet<FString>>(), MoveTemp(OnComplete));
}

void FFlockAnalyticsProvider::SendNextEnd(const TSharedRef<TSet<FString>>& Delivered,
	TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	TArray<FString> Handles;
	TArray<FString> Payloads;
	// One at a time: an end may need its own registration before it can be closed, so a batch would
	// buy nothing here.
	Deps.SessionEndCache->PeekBatch(1, Handles, Payloads);

	if (Handles.Num() == 0)
	{
		bEndFlushInFlight = false;
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Ok(FFlockAnalyticsAck()));
		}
		return;
	}

	const FString Handle = Handles[0];
	FFlockSessionSnapshot Snapshot;
	if (!FFlockAnalyticsJson::DeserializeSnapshot(Payloads[0], Snapshot) || Snapshot.SessionId.IsEmpty())
	{
		// A record we can no longer read will never become deliverable; drop it rather than wedge
		// every later end behind it.
		Deps.SessionEndCache->Remove(Handle);
		SendNextEnd(Delivered, MoveTemp(OnComplete));
		return;
	}

	if (Delivered->Contains(Snapshot.SessionId))
	{
		// A quit record and a crash-recovery record can describe the same session. Entries are
		// oldest-first and the older one is the accurate one, so this later copy goes.
		Logger->LogDebug(FString::Printf(TEXT("Skipping a duplicate spooled end: %s"), *Snapshot.SessionId));
		Deps.SessionEndCache->Remove(Handle);
		SendNextEnd(Delivered, MoveTemp(OnComplete));
		return;
	}

	SendSpooledEnd(Handle, Snapshot, Delivered, MoveTemp(OnComplete));
}

void FFlockAnalyticsProvider::SendSpooledEnd(const FString& Handle, const FFlockSessionSnapshot& Snapshot,
	const TSharedRef<TSet<FString>>& Delivered, TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = AuthSessionRef;
	const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();

	if (WaitsForItsSessionsStart(Snapshot))
	{
		// Its registration is on its way: the answer gives this end its id and starts the queue again. Or one the server may have
		// made got no answer: the next flush after the wait registers it.
		bEndFlushInFlight = false;
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Ok(FFlockAnalyticsAck()));
		}
		return;
	}
	if (Snapshot.ServerSessionId.IsEmpty())
	{
		// Never registered — signed out or offline when it started, or recovered from a run that died
		// before the POST landed. The route accepts a historical started_at, so it can be registered
		// now and closed in the same pass.
		const FString Body = MakeStartBody(Snapshot, /*bSayWhatWaits*/ false);
		const FString Url = AnalyticsUrl(FlockEndpoints::AnalyticsSessions);

		Execute<FFlockSessionStartResponse>(
			UntilConsentIsWithdrawnOrDataErased<FFlockSessionStartResponse>([ClientRef, SessionRef, Url, Body](TFunction<void(TFlockResult<FFlockSessionStartResponse>)> OnAttempt)
			{
				return ClientRef->PostJsonRaw<FFlockSessionStartResponse>(Url, SessionRef->GetAuthHeaders(), Body, MoveTemp(OnAttempt));
			}),
			[WeakSelf, Handle, Snapshot, Delivered, OnComplete, StopsBefore = TimesSendingWasStopped](TFlockResult<FFlockSessionStartResponse> Result)
			{
				const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
				if (!Self.IsValid())
				{
					return;
				}
				Self->NoteRegistrationAnswer(Snapshot.SessionId, Result);
				// A 2xx carrying no id is not a registration. It has to be treated as a failure rather
				// than retried in place: the empty id is what sent this record down the register
				// branch, so re-entering it would recurse until the stack gives out. Classified
				// transient, because the record is fine — it is the answer that was not.
				if (!Result.bSuccess || Result.Value.SessionId.IsEmpty())
				{
					const FFlockError Error = Result.bSuccess
						? FFlockError::MakeWithFix(EFlockErrorType::Network,
							TEXT("The server's answer to the session registration has no session id"), FFlockErrorHints::NotFlocksAnswer())
						: Result.Error;
					Self->HandleEndFailure(Handle, Snapshot.SessionId, Error, Delivered, OnComplete);
					return;
				}

				FFlockSessionSnapshot Registered = Snapshot;
				Registered.ServerSessionId = Result.Value.SessionId;
				// Rewritten in place before the close is attempted: if the PATCH fails, the retry must
				// pick up the id we already have rather than open a second server session for the
				// same play session.
				Self->Deps.SessionEndCache->Replace(Handle, FFlockAnalyticsJson::SerializeSnapshot(Registered));
				if (TimesSendingWasStopped != StopsBefore)
				{
					// Registered while the end was dropped: closing it would send what the player asked not to.
					Self->HandleEndFailure(Handle, Snapshot.SessionId, ConsentWithdrawnOrDataErasedError(), Delivered, OnComplete);
					return;
				}
				Self->SendSpooledEnd(Handle, Registered, Delivered, OnComplete);
			},
			TEXT("Register spooled session"), /*bIdempotent*/ false, /*MaxRetriesOverride*/ -1,
			/*bAllowAuthRetry*/ true, SignedOutFailurePredicate());
		return;
	}

	const FString SessionId = Snapshot.SessionId;
	PatchSessionEnd(Snapshot.ServerSessionId, Snapshot,
		[WeakSelf, Handle, SessionId, Delivered, OnComplete](TFlockResult<FFlockAnalyticsAck> Result)
		{
			const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
			if (!Self.IsValid())
			{
				return;
			}
			if (!Result.bSuccess)
			{
				Self->HandleEndFailure(Handle, SessionId, Result.Error, Delivered, OnComplete);
				return;
			}

			++Self->DeliveriesTaken;
			Delivered->Add(SessionId);
			Self->Deps.SessionEndCache->Remove(Handle);
			Self->SendNextEnd(Delivered, OnComplete);
		},
		SignedOutFailurePredicate());
}

void FFlockAnalyticsProvider::HandleEndFailure(const FString& Handle, const FString& SessionId,
	const FFlockError& Error, const TSharedRef<TSet<FString>>& Delivered,
	TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	const bool bFinal = IsFinalEndFailure(Error);

	if (bFinal)
	{
		Logger->LogWarning(FString::Printf(TEXT("Session end for '%s' rejected (%s); dropping it"),
			*SessionId, *Error.Message));
		Deps.SessionEndCache->Remove(Handle);
		SendNextEnd(Delivered, MoveTemp(OnComplete));
		return;
	}

	// Transient, or simply signed out: leave it spooled and stop the pass. The next trigger retries.
	bEndFlushInFlight = false;
	if (OnComplete)
	{
		OnComplete(TFlockResult<FFlockAnalyticsAck>::Fail(Error));
	}
}

void FFlockAnalyticsProvider::Flush(TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	// An end with no queue that waited for its session's start, or could not be delivered: nothing else tries it again.
	DeliverEndsTheQueueCouldNotSave();
	const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
	FlushSessionEnds([WeakSelf, TakenBefore = DeliveriesTaken, OnComplete](TFlockResult<FFlockAnalyticsAck> EndResult)
	{
		const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
		if (!Self.IsValid())
		{
			return;
		}
		// The log spool is drained whatever the ends did — one failing queue must not hold the other
		// hostage. The reported outcome is the first failure, so a caller is never told "delivered"
		// when something was left behind.
		Self->FlushLogEvents([WeakSelf, TakenBefore, EndResult, OnComplete](TFlockResult<FFlockAnalyticsAck> LogResult)
		{
			const TSharedPtr<FFlockAnalyticsProvider> Inner = WeakSelf.Pin();
			if (!Inner.IsValid())
			{
				return;
			}
			// Gameplay events last, on their own flag: no queue's failure holds another hostage.
			Inner->FlushAnalyticsEvents([WeakSelf, TakenBefore, EndResult, LogResult, OnComplete](TFlockResult<FFlockAnalyticsAck> EventResult)
			{
				// The server takes entries again, whoever asked for this flush, so the periodic one goes back to its interval.
				const TSharedPtr<FFlockAnalyticsProvider> Last = WeakSelf.Pin();
				if (Last.IsValid() && EndResult.bSuccess && LogResult.bSuccess && EventResult.bSuccess && Last->DeliveriesTaken != TakenBefore)
				{
					Last->FlushWaitSeconds = 0.f;
				}
				if (OnComplete)
				{
					OnComplete(!EndResult.bSuccess ? EndResult : (!LogResult.bSuccess ? LogResult : EventResult));
				}
			});
		});
	});
}

void FFlockAnalyticsProvider::FlushLogEvents(TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	if (!IsCollecting() || !Deps.LogEventCache.IsValid() || Deps.LogEventCache->PendingCount() == 0)
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Ok(FFlockAnalyticsAck()));
		}
		return;
	}
	if (bFlushInFlight)
	{
		// Overlapping flushes would send the same batch twice; the in-flight one will drain it.
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Ok(FFlockAnalyticsAck()));
		}
		return;
	}

	bFlushInFlight = true;
	SendNextBatch(MakeShared<FDeliveryPass>(), MoveTemp(OnComplete));
}

void FFlockAnalyticsProvider::SendNextBatch(const TSharedRef<FDeliveryPass>& Pass,
	TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	TArray<FString> Handles;
	TArray<FString> Payloads;
	Deps.LogEventCache->PeekBatch(Pass->NextBatchSize(Config.CacheFlushBatchSize), Handles, Payloads);

	if (Handles.Num() == 0)
	{
		bFlushInFlight = false;
		if (OnComplete)
		{
			OnComplete(Pass->ResultToReport());
		}
		return;
	}

	TArray<FFlockLogEventRequest> Batch;
	TArray<FString> SentHandles;
	TArray<FString> SentPayloads;
	for (int32 Index = 0; Index < Handles.Num(); ++Index)
	{
		FFlockLogEventRequest Event;
		if (FFlockAnalyticsJson::DeserializeEvent(Payloads[Index], Event))
		{
			Batch.Add(MoveTemp(Event));
			SentHandles.Add(Handles[Index]);
			SentPayloads.Add(Payloads[Index]);
		}
		else
		{
			// A spool entry we can no longer parse will never become deliverable; drop it rather
			// than wedging the queue behind it forever.
			Deps.LogEventCache->Remove(Handles[Index]);
			Pass->NoteEntryDone();
		}
	}
	if (Batch.Num() == 0)
	{
		SendNextBatch(Pass, MoveTemp(OnComplete));
		return;
	}

	const FString Body = FFlockAnalyticsJson::SerializeEvents(Batch);
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = AuthSessionRef;
	const TFunction<void()> DeleteTheirFiles = Deps.Launches.IsValid()
		? Deps.Launches->DeletesFilesOf(FFlockAnalyticsLaunches::LogEventsQueueName, SentHandles) : TFunction<void()>();
	const FString Url = AnalyticsUrl(FlockEndpoints::LogEvent);
	const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();

	Execute<FFlockAnalyticsAck>(
		UntilConsentIsWithdrawnOrDataErased<FFlockAnalyticsAck>([ClientRef, SessionRef, Url, Body, DeleteTheirFiles](TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnAttempt)
		{
			return ClientRef->PostJsonAcceptingNoContent<FFlockAnalyticsAck>(Url, SessionRef->GetAuthHeaders(), Body, MoveTemp(OnAttempt), DeleteTheirFiles);
		}),
		[WeakSelf, Pass, SentHandles, SentPayloads, OnComplete](TFlockResult<FFlockAnalyticsAck> Result)
		{
			const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
			if (!Self.IsValid())
			{
				return;
			}

			if (Result.bSuccess)
			{
				for (const FString& Handle : SentHandles)
				{
					Self->Deps.LogEventCache->Remove(Handle);
				}
				++Self->DeliveriesTaken;
				Pass->NoteEntryDone();
				Self->SendNextBatch(Pass, OnComplete);
				return;
			}

			switch (DecideFailedSendAction(Result.Error))
			{
			case EFlockFailedSendAction::Discard:
				if (SentHandles.Num() > 1 && IsRefusalOfContent(Result.Error))
				{
					// One entry can make the server refuse the whole body. Sent apart, only that entry goes.
					Pass->EntriesToSendOneAtATime = SentHandles.Num();
				}
				else
				{
					// Refused, and it would be refused on every flush forever, holding every later entry behind it.
					Self->Logger->LogWarning(FString::Printf(TEXT("Dropping %d log entr%s the server refused (%s)"),
						SentHandles.Num(), SentHandles.Num() == 1 ? TEXT("y") : TEXT("ies"), *Result.Error.Message));
					for (const FString& Handle : SentHandles)
					{
						Self->Deps.LogEventCache->Remove(Handle);
					}
					Pass->NoteEntryRefused(Result.Error);
				}
				Self->SendNextBatch(Pass, OnComplete);
				return;
			case EFlockFailedSendAction::RetryCountingAttempt:
				Self->CountFailedLogSends(SentHandles, SentPayloads);
				break;
			case EFlockFailedSendAction::RetryWithoutCountingAttempt:
				break;
			}

			// Kept for the next flush, and the pass stops here.
			Self->bFlushInFlight = false;
			if (OnComplete)
			{
				OnComplete(Result);
			}
		},
		TEXT("Flush log events"));
}

void FFlockAnalyticsProvider::CountFailedLogSends(const TArray<FString>& Handles, const TArray<FString>& Payloads)
{
	// The payloads the batch was built from, so charging costs no second read. Replace ignores a handle the spool no
	// longer holds, so an entry cleared while its batch was away is not written back.
	for (int32 Index = 0; Index < Handles.Num() && Index < Payloads.Num(); ++Index)
	{
		const int32 FailedSends = FFlockAnalyticsJson::ReadFailedSendCount(Payloads[Index]) + 1;
		if (FailedSends >= MaxFailedSends)
		{
			Logger->LogWarning(FString::Printf(TEXT("Dropping a log entry after %d failed sends"), FailedSends));
			Deps.LogEventCache->Remove(Handles[Index]);
			continue;
		}
		Deps.LogEventCache->Replace(Handles[Index], FFlockAnalyticsJson::WithFailedSendCount(Payloads[Index], FailedSends));
	}
}

void FFlockAnalyticsProvider::FlushAnalyticsEvents(TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	// Nothing goes while nobody is signed in. A held event has no player to send, and a previous player's events can
	// wait for the next sign-in, which flushes — scanning the spool every interval only to skip it would not.
	if (!IsCollecting() || !Deps.AnalyticsEventCache.IsValid() || Deps.AnalyticsEventCache->PendingCount() == 0 || bEventsFlushInFlight
		|| !AuthSessionRef->IsAuthenticated())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Ok(FFlockAnalyticsAck()));
		}
		return;
	}

	bEventsFlushInFlight = true;
	SendNextEventBatch(MakeShared<FDeliveryPass>(), MoveTemp(OnComplete));
}

void FFlockAnalyticsProvider::SendNextEventBatch(const TSharedRef<FDeliveryPass>& Pass,
	TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	// No consent check per batch: withdrawing consent clears this spool, so a pass that outlives it finds nothing.
	if (!Deps.AnalyticsEventCache.IsValid())
	{
		bEventsFlushInFlight = false;
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockAnalyticsAck>::Ok(FFlockAnalyticsAck()));
		}
		return;
	}

	// One player per batch. The route checks every event's player and refuses the whole batch for one it does not
	// know — measured: the good events in that batch are not stored — so mixing players would let one deleted
	// account take everyone else's events down with it.
	//
	// Held events (nobody was signed in) are skipped, not sent: an empty player is the same refusal. The scan is
	// bounded, so a long signed-out stretch does not cost a disk read per held event on every flush; held events
	// become sendable the moment someone signs in anyway.
	const int32 BatchSize = Pass->NextBatchSize(Config.CacheFlushBatchSize);
	TArray<FString> ScanHandles;
	TArray<FString> ScanPayloads;
	Deps.AnalyticsEventCache->PeekBatch(FMath::Max(BatchSize * 4, 200), ScanHandles, ScanPayloads);

	TArray<FString> Handles;
	TArray<FFlockSpooledAnalyticsEvent> Entries;
	FString BatchPlayer;
	for (int32 Index = 0; Index < ScanHandles.Num() && Handles.Num() < BatchSize; ++Index)
	{
		FFlockSpooledAnalyticsEvent Entry;
		if (!FFlockAnalyticsJson::DeserializeSpooledAnalyticsEvent(ScanPayloads[Index], Entry))
		{
			// Unreadable, or not an event: it can never become deliverable.
			Deps.AnalyticsEventCache->Remove(ScanHandles[Index]);
			continue;
		}
		if (IsEventTooLongToStore(Entry.Event.EventName, Entry.Event.EventCategory))
		{
			// Recorded by a build that did not check. The server would fail every batch carrying it, on every flush.
			Logger->LogWarning(FString::Printf(
				TEXT("Dropping analytics event '%s': its name or category is longer than the server can store."),
				*Entry.Event.EventName.Left(MaxEventNameLength)));
			Deps.AnalyticsEventCache->Remove(ScanHandles[Index]);
			continue;
		}
		if (Entry.Event.PlayerId.IsEmpty())
		{
			continue;
		}
		if (BatchPlayer.IsEmpty())
		{
			BatchPlayer = Entry.Event.PlayerId;
		}
		else if (!Entry.Event.PlayerId.Equals(BatchPlayer, ESearchCase::CaseSensitive))
		{
			continue;
		}

		if (!Entry.Event.SessionId.IsEmpty() && RefusedSessionIds.Contains(Entry.Event.SessionId))
		{
			Entry.Event.SessionId.Reset();
			Deps.AnalyticsEventCache->Replace(ScanHandles[Index], FFlockAnalyticsJson::SerializeSpooledAnalyticsEvent(Entry));
		}
		// Recorded before its session registered: attach the id the server knows that session by now.
		if (Entry.Event.SessionId.IsEmpty() && !Entry.LocalSessionId.IsEmpty() && Deps.Session.IsValid()
			&& Entry.LocalSessionId == Deps.Session->GetSessionId() && !Deps.Session->GetServerSessionId().IsEmpty()
			&& !RefusedSessionIds.Contains(Deps.Session->GetServerSessionId()))
		{
			Entry.Event.SessionId = Deps.Session->GetServerSessionId();
			Deps.AnalyticsEventCache->Replace(ScanHandles[Index], FFlockAnalyticsJson::SerializeSpooledAnalyticsEvent(Entry));
		}

		Handles.Add(ScanHandles[Index]);
		Entries.Add(MoveTemp(Entry));
	}

	if (Handles.Num() == 0)
	{
		bEventsFlushInFlight = false;
		if (OnComplete)
		{
			OnComplete(Pass->ResultToReport());
		}
		return;
	}

	TArray<FFlockAnalyticsEventRequest> Batch;
	Batch.Reserve(Entries.Num());
	for (const FFlockSpooledAnalyticsEvent& Entry : Entries)
	{
		Batch.Add(Entry.Event);
	}

	const FString Body = FFlockAnalyticsJson::SerializeAnalyticsEvents(Batch);
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = AuthSessionRef;
	const TFunction<void()> DeleteTheirFiles = Deps.Launches.IsValid()
		? Deps.Launches->DeletesFilesOf(FFlockAnalyticsLaunches::AnalyticsEventsQueueName, Handles) : TFunction<void()>();
	const FString Url = AnalyticsUrl(FlockEndpoints::AnalyticsEvents);
	const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();

	// Not idempotent: the server stores every event it is sent, so an ambiguous failure is not retried in place.
	// The batch stays spooled and the next flush sends it once more.
	Execute<FFlockAnalyticsAck>(
		UntilConsentIsWithdrawnOrDataErased<FFlockAnalyticsAck>([ClientRef, SessionRef, Url, Body, DeleteTheirFiles](TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnAttempt)
		{
			return ClientRef->PostJsonAcceptingNoContent<FFlockAnalyticsAck>(Url, SessionRef->GetAuthHeaders(), Body, MoveTemp(OnAttempt), DeleteTheirFiles);
		}),
		[WeakSelf, Pass, Handles, Entries, BatchPlayer, OnComplete](TFlockResult<FFlockAnalyticsAck> Result)
		{
			const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin();
			if (!Self.IsValid())
			{
				return;
			}
			if (Result.bSuccess)
			{
				for (const FString& Handle : Handles)
				{
					Self->Deps.AnalyticsEventCache->Remove(Handle);
				}
				++Self->DeliveriesTaken;
				Pass->NoteEntryDone();
				Self->SendNextEventBatch(Pass, OnComplete);
				return;
			}
			Self->HandleEventBatchFailure(Pass, Handles, Entries, BatchPlayer, Result.Error, OnComplete);
		},
		TEXT("Flush analytics events"), /*bIdempotent*/ false);
}

void FFlockAnalyticsProvider::HandleEventBatchFailure(const TSharedRef<FDeliveryPass>& Pass, const TArray<FString>& Handles,
	const TArray<FFlockSpooledAnalyticsEvent>& Entries, const FString& BatchPlayer, const FFlockError& Error,
	TFunction<void(TFlockResult<FFlockAnalyticsAck>)> OnComplete)
{
	// 409 can be a session id the server does not know. The events themselves are fine, so when they name one session between them
	// they go out once more without it before anything is dropped. A batch of several is split below, so only the events of the
	// session that was refused lose it.
	TSet<FString> SessionIds;
	for (const FFlockSpooledAnalyticsEvent& Entry : Entries)
	{
		if (!Entry.Event.SessionId.IsEmpty())
		{
			SessionIds.Add(Entry.Event.SessionId);
		}
	}
	if (Error.StatusCode == 409 && SessionIds.Num() == 1)
	{
		// Remembered, so no event carries it again: the next batch leaves it out, and so does every event recorded later.
		RefusedSessionIds.Append(SessionIds);
		SendNextEventBatch(Pass, MoveTemp(OnComplete));
		return;
	}

	switch (DecideFailedSendAction(Error))
	{
	case EFlockFailedSendAction::Discard:
		if (Handles.Num() > 1 && IsRefusalOfContent(Error))
		{
			// One event can make the server refuse the whole body. Sent apart, only that event goes.
			Pass->EntriesToSendOneAtATime = Handles.Num();
		}
		else
		{
			Logger->LogWarning(FString::Printf(TEXT("Dropping %d analytics event(s) for player '%s' the server refused (%s)"),
				Handles.Num(), *BatchPlayer, *Error.Message));
			for (const FString& Handle : Handles)
			{
				Deps.AnalyticsEventCache->Remove(Handle);
			}
			Pass->NoteEntryRefused(Error);
		}
		SendNextEventBatch(Pass, MoveTemp(OnComplete));
		return;
	case EFlockFailedSendAction::RetryCountingAttempt:
		for (int32 Index = 0; Index < Handles.Num(); ++Index)
		{
			FFlockSpooledAnalyticsEvent Counted = Entries[Index];
			if (++Counted.FailedSends >= MaxFailedSends)
			{
				Logger->LogWarning(FString::Printf(TEXT("Dropping analytics event '%s' after %d failed sends"),
					*Counted.Event.EventName, Counted.FailedSends));
				Deps.AnalyticsEventCache->Remove(Handles[Index]);
				continue;
			}
			Deps.AnalyticsEventCache->Replace(Handles[Index], FFlockAnalyticsJson::SerializeSpooledAnalyticsEvent(Counted));
		}
		break;
	case EFlockFailedSendAction::RetryWithoutCountingAttempt:
		break;
	}

	// Kept for the next flush, and the pass stops here.
	bEventsFlushInFlight = false;
	if (OnComplete)
	{
		OnComplete(TFlockResult<FFlockAnalyticsAck>::Fail(Error));
	}
}

void FFlockAnalyticsProvider::EraseLocalData()
{
	++TimesSendingWasStopped;
	DiscardCapturedFaults();
	EventsWaitingForSignIn.Reset();
	EndsTheQueueCouldNotSave.Reset();
	if (Deps.LogEventCache.IsValid())
	{
		Deps.LogEventCache->Clear();
	}
	if (Deps.SessionEndCache.IsValid())
	{
		Deps.SessionEndCache->Clear();
	}
	if (Deps.AnalyticsEventCache.IsValid())
	{
		Deps.AnalyticsEventCache->Clear();
	}
	if (Deps.Launches.IsValid())
	{
		Deps.Launches->DeleteWhatEndedLaunchesLeft();
	}
	if (Deps.Session.IsValid())
	{
		Deps.Session->ClearPersistedSession();
	}
	if (Deps.TerminationTracker.IsValid())
	{
		Deps.TerminationTracker->StopTracking();
	}
	if (Deps.ConsentStore.IsValid())
	{
		Deps.ConsentStore->Clear();
	}
}

void FFlockAnalyticsProvider::DiscardCapturedFaults()
{
	FFlockCapturedLog Captured;
	while (LogSink.IsValid() && LogSink->Dequeue(Captured))
	{
	}
	RepeatedExceptions.CollectAll();
}

void FFlockAnalyticsProvider::DrainLogSink()
{
	if (!LogSink.IsValid())
	{
		return;
	}
	const double Now = NowSeconds();
	// Windows that closed since the last drain go out first, so a storm's summary is not overtaken by the next one.
	QueueRepeatReports(RepeatedExceptions.CollectFinished(Now));

	FFlockCapturedLog Captured;
	while (LogSink->Dequeue(Captured))
	{
		const FFlockLogDetails Details = DetailsOfCapturedFault(Captured);
		const FString SameFaultKey = FFlockRepeatedExceptionCounter::MakeSameFaultKey(Captured.Category, Captured.Message, Captured.StackTrace);
		if (!RepeatedExceptions.ShouldReportNow(SameFaultKey, Captured.Message, Captured.StackTrace, Details, Now))
		{
			// A repeat inside an open window: counted into its summary, and still pressure for the termination report.
			if (Deps.TerminationTracker.IsValid())
			{
				Deps.TerminationTracker->NoteException();
			}
			continue;
		}

		// The sink already walked the stack where the error happened; passing it here stops
		// LogException walking a second, useless one rooted in the drain loop.
		LogException(Captured.Message, Captured.StackTrace, Details);
	}
}

void FFlockAnalyticsProvider::HandleTick(float DeltaSeconds)
{
	if (!IsCollecting())
	{
		return;
	}

	if (Deps.Session.IsValid())
	{
		Deps.Session->Tick(DeltaSeconds);
	}

	DrainLogSink();

	// Heartbeat is local: it refreshes the death-time estimate on disk. No round trip.
	if (Config.HeartbeatIntervalSeconds > 0.f)
	{
		HeartbeatAccumulator += DeltaSeconds;
		if (HeartbeatAccumulator >= Config.HeartbeatIntervalSeconds)
		{
			HeartbeatAccumulator = 0.f;
			if (Deps.Session.IsValid())
			{
				Deps.Session->MarkHeartbeat();
				// Refreshes the recoverable record too, so a crash costs at most one heartbeat of
				// duration rather than the whole session.
				Deps.Session->PersistState();
			}
			if (Deps.TerminationTracker.IsValid())
			{
				Deps.TerminationTracker->HandleHeartbeat();
			}
			// A session whose registration failed at start can never be closed on the server; heal it
			// here rather than leave the end to re-register itself from the spool.
			TryHealRegistration();
		}
	}

	if (Config.EventBufferFlushIntervalSeconds > 0.f)
	{
		FlushAccumulator += DeltaSeconds;
		if (FlushAccumulator >= FMath::Max(Config.EventBufferFlushIntervalSeconds, FlushWaitSeconds))
		{
			FlushAccumulator = 0.f;
			// With heartbeats off, nothing else registers a session whose start failed.
			if (Config.HeartbeatIntervalSeconds <= 0.f)
			{
				TryHealRegistration();
			}
			const TWeakPtr<FFlockAnalyticsProvider> WeakSelf = AsShared();
			Flush([WeakSelf](TFlockResult<FFlockAnalyticsAck> Result)
			{
				if (const TSharedPtr<FFlockAnalyticsProvider> Self = WeakSelf.Pin())
				{
					Self->UpdateFlushWait(Result);
				}
			});
		}
	}
}

void FFlockAnalyticsProvider::UpdateFlushWait(const TFlockResult<FFlockAnalyticsAck>& Result)
{
	const bool bStillQueued = GetPendingEventCount() > 0 || GetPendingAnalyticsEventCount() > 0
		|| (Deps.SessionEndCache.IsValid() && Deps.SessionEndCache->PendingCount() > 0);
	if (!bStillQueued)
	{
		FlushWaitSeconds = 0.f;
		return;
	}
	// One that delivered has ended the wait itself; one that sent nothing (signed out, another on its way) learned nothing.
	if (Result.bSuccess)
	{
		return;
	}
	// An unanswered failure spends no attempt, so there is nothing to stretch the wait for.
	if (Result.Error.StatusCode == 0)
	{
		return;
	}
	const float Ceiling = FMath::Max(MaxFlushWaitSeconds, Config.EventBufferFlushIntervalSeconds);
	FlushWaitSeconds = FMath::Min(FMath::Max(FlushWaitSeconds, Config.EventBufferFlushIntervalSeconds) * 2.f, Ceiling);
}

bool FFlockAnalyticsProvider::IsRefusalOfContent(const FFlockError& Error)
{
	// Malformed, too large, a field the server will not take, or a conflict with what it holds: each can come from one entry in the batch. A refusal
	// about who is asking or what is addressed cannot, and taking the batch apart for one would only repeat it.
	return Error.StatusCode == 400 || Error.StatusCode == 409 || Error.StatusCode == 413 || Error.StatusCode == 422;
}

void FFlockAnalyticsProvider::TrackEventAsPlayerForTesting(const FString& PlayerId, const FString& EventName)
{
	if (!Deps.AnalyticsEventCache.IsValid())
	{
		return;
	}
	FFlockSpooledAnalyticsEvent Entry;
	Entry.Event.PlayerId = PlayerId;
	Entry.Event.EventName = EventName;
	Entry.Event.Timestamp = FDateTime::UtcNow().ToIso8601();
	Deps.AnalyticsEventCache->Enqueue(FFlockAnalyticsJson::SerializeSpooledAnalyticsEvent(Entry));
}

void FFlockAnalyticsProvider::HandleBackgroundChanged(bool bBackgrounded)
{
	if (!IsCollecting())
	{
		return;
	}

	if (Deps.TerminationTracker.IsValid())
	{
		Deps.TerminationTracker->SetBackgrounded(bBackgrounded);
	}

	if (bBackgrounded)
	{
		if (Deps.Session.IsValid())
		{
			Deps.Session->Pause();
			// Backgrounded is where an OS eviction happens, so the recoverable record is refreshed
			// before we risk not running again.
			Deps.Session->PersistState();
		}
		if (UFlockEvents* EventsPtr = Events.Get())
		{
			EventsPtr->InvokeSessionPaused();
		}
		// Last chance to get anything queued off the device before the OS may evict us.
		Flush();
		return;
	}

	if (!Deps.Session.IsValid())
	{
		return;
	}

	const FString PlayerId = Deps.Session->GetPlayerId();
	if (Deps.Session->Resume())
	{
		// Away past the timeout: this is a new play session, not a continuation.
		EndSession(EFlockSessionEndReason::Timeout);
		StartSession(PlayerId);
		return;
	}

	if (UFlockEvents* EventsPtr = Events.Get())
	{
		EventsPtr->InvokeSessionResumed();
	}
}

void FFlockAnalyticsProvider::HandleQuit()
{
	bGameIsEnding = true;
	// Same as Shutdown: faults and repeat counts with no later tick to spool them.
	DrainLogSink();
	QueueRepeatReports(RepeatedExceptions.CollectAll());

	if (Config.bAutoEndSessionOnQuit && HasActiveSession())
	{
		EndSession(EFlockSessionEndReason::Quit);
	}
	// The end is already durable, so this is only a last-chance delivery attempt — whatever does not
	// finish before the process dies stays on disk and goes out on the next launch.
	Flush();
	if (Deps.TerminationTracker.IsValid())
	{
		Deps.TerminationTracker->StopTracking();
	}
}

void FFlockAnalyticsProvider::TickForTesting(float DeltaSeconds)
{
	HandleTick(DeltaSeconds);
}
