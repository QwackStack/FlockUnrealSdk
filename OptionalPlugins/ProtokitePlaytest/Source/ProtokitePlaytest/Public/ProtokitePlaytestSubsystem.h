// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Analytics/FlockLifecyclePump.h"
#include "ProtokitePlaytestConfig.h"
#include "ProtokitePlaytestConsent.h"
#include "ProtokitePlaytestFormAnswers.h"
#include "ProtokitePlaytestFormSubmission.h"
#include "ProtokitePlaytestIdentity.h"
#include "ProtokitePlaytestPerformanceTimeline.h"
#include "ProtokitePlaytestRecordingUpload.h"
#include "ProtokitePlaytestSession.h"
#include "ProtokitePlaytestSettings.h"
#include "ProtokitePlaytestStatus.h"
#include "Http/FlockHttpAdapter.h"
#include "Http/FlockRetryPolicy.h"
#include "Models/FlockCommandModels.h"
#include "Async/Future.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "ProtokitePlaytestSubsystem.generated.h"

class FProtokitePlaytestRecordingRun;
class FProtokitePlaytestVideoRecording;
class IInputProcessor;
class FProtokitePlaytestRecordingUploads;
struct FProtokitePlaytestRecordingUploadOutcome;
class SProtokitePlaytestConsentWidget;
class SProtokitePlaytestFormWidget;
class FProtokiteClient;
class IFlockFileUploader;
class IProtokitePlaytestVideoFrameSource;
class UFlockSubsystem;
class FFlockAuthSession;
enum class EProtokitePlaytestVideoStopReason : uint8;
class UGameInstance;
class UWorld;
struct FWorldContext;

/** Raised each time a playtest recording's upload changes: it started, it was uploaded, or it is kept for later. */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FProtokitePlaytestRecordingUploadChanged, const FProtokitePlaytestUploadUpdate&, Update);

/** Raised when a Protokite session opens (bStarted true) or its end is sent (bStarted false). */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FProtokitePlaytestSessionChanged, const FString&, PlaytestSessionId, bool, bStarted);

/**
 * The playtest plugin's runtime home, one per game instance.
 *
 * Keeps one answer current: whether this build may do playtest work (GetStatus). It decides when it starts,
 * and again whenever the Flock SDK initializes or shuts down. Once the settings allow it and the Flock SDK is
 * initialized, it fetches this build's playtest config from Protokite, once per Flock initialization, and
 * forgets it when the Flock SDK shuts down. It moves to Stopped when its game instance shuts down.
 *
 * It also runs the Protokite session, one at a time. With Start Session And Recording Automatically on (the default) the
 * launch's first session starts once the playtest config is loaded and the current Flock initialization's first session
 * has reached the server, whichever of the two happens last, and it names that Flock session. With it off, or after the
 * game ends a session, a session starts only when the game calls StartPlaytestSession, and it names the latest Flock
 * session to reach the server. A Flock session only exists after a player signs in, with the Flock SDK's analytics on,
 * Analytics Auto Start Session on (or a Start Session call) and consent granted when Analytics Require Explicit
 * Consent is on. A later Flock session, a sign-out or the Flock SDK shutting down neither ends nor restarts it, and
 * neither does the Flock SDK initializing again with another API key or Game Version ID: the session keeps the
 * address and headers it started with. It ends when the game instance shuts down, or when EndPlaytestSession is
 * called, which uploads its recording first.
 *
 * Before any of that, it asks the player what this playtest may collect, and collects nothing until they answer: yes,
 * the screen and play data, or not now, nothing at all, which leaves the build behaving exactly like one with
 * Enable Playtesting off. The question is the playtest's own and is worded to stay apart from whatever the game asks
 * its players about privacy or analytics. Their answer is kept on the machine and used by every later launch
 * (unless Ask For Playtest Consent On Every Launch is on), a game
 * can ask it again or answer it itself, and the session start says which answer it was collected under. A build whose
 * Ask The Player For Playtest Consent is off never asks, and collects everything the playtest turns on.
 *
 * With Session Length set, the launch's session is given that long, for an event or a booth where each player gets a
 * turn. The time is counted in real time from the player's answer to the consent question. When it is up the feedback form
 * opens, and when the form closes the session is ended, its recording uploaded first, and a session-ended screen stays over
 * the paused game until the game is closed. Ask For Playtest Consent On Every Launch leaves the saved answer unread, so
 * each launch's player is asked.
 *
 * When the playtest turns heavy analytics on, it also sends the Flock SDK a performance window for every ten seconds
 * of play and an event for every level this game instance loads, under the playtest category, and takes the game's
 * own playtest events (RecordPlaytestEvent). None of it runs unless the status is Ready and the Flock SDK's analytics
 * is on, and it pauses while the game is in the background.
 *
 * When the playtest turns video recording on, it records the game's screen, to a VP9 file under
 * Saved/ProtokitePlaytest/Recordings/Playtest, with the Video Recording settings: from the moment the config is loaded,
 * and again with each session the game starts, while Start Session And Recording Automatically is on, and whenever the
 * game calls StartVideoRecording. One recording at a time: once it stops, at its length or size limit, when the game
 * calls StopVideoRecording or EndPlaytestSession, when playtesting stops or when the game instance shuts down, no other
 * starts until one of those asks again. Each recording is uploaded to the session open while it recorded, or to the
 * next one started when none was, and deleted once uploaded. Background time is not recorded. Only 64-bit Windows builds that
 * draw something record video; elsewhere one warning says so and the rest of the playtest carries on. The same recording
 * can be tried without a playtest, saved under Recordings/TestVideos: Record Video In Play In Editor (Protokite Playtest Local
 * Settings), or the console command ProtokitePlaytest.RecordTestVideo <seconds> in builds that are not Shipping.
 *
 * A recording belongs to its game instance until it shuts down, and nothing else touches it meanwhile. A playtest
 * recording is saved with the Protokite session it belongs to and is kept after its launch ends, waiting to be uploaded.
 * When a launch starts, a recording an earlier one was still writing (the game was closed or crashed) is finished with
 * every whole frame it holds, and a playtest recording that no Protokite session started for is deleted, since it can
 * never be uploaded. Before a recording starts, the oldest recordings of launches that have ended are deleted until it
 * fits inside Recordings Disk Budget.
 *
 * Each change is logged once: a setting or a refusal that stops playtesting is a warning, waiting, fetching
 * and being ready are logged, and playtesting turned off stays quiet, because that is the chosen state of
 * every build that is not a playtest build.
 */
UCLASS()
class PROTOKITEPLAYTEST_API UProtokitePlaytestSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	//~ Begin USubsystem interface
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	//~ End USubsystem interface

	/** Whether playtest work may run right now, and if not, why. Reading it changes nothing. */
	EProtokitePlaytestStatus GetStatus() const { return Status; }

	/** This build's playtest config. Empty unless it has been fetched for the current Flock initialization. */
	const FProtokitePlaytestConfig& GetPlaytestConfig() const { return PlaytestConfig; }

	/**
	 * True only while GetStatus() is Ready, the player's consent allows FeatureName, and the playtest's config turns it
	 * on (see ProtokitePlaytestFeatures). A feature the config does not mention is off.
	 *
	 * **This is where the player's answer is honoured feature by feature**, and it is the one place: everything the
	 * playtest collects -- the recording, the performance windows, the level loads, the game's own playtest events --
	 * asks this first, so an answer that allows only one of the two halves silences the other everywhere at once.
	 */
	bool IsPlaytestFeatureEnabled(const FString& FeatureName) const;

	/**
	 * What this build collects under: the player's own answer when they have given one, otherwise everything in a build
	 * that does not ask, and nothing in one that does and has not been answered yet.
	 *
	 * **An answer a player gave is honoured even in a build that no longer asks**, because it was a person's decision
	 * and the setting only decides whether the question is put.
	 */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest")
	EProtokitePlaytestConsentChoice GetPlaytestConsent() const;

	/** What the player answered, and NotAnswered when they have not. Unlike GetPlaytestConsent, it never stands in for them. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest")
	EProtokitePlaytestConsentChoice GetPlayersConsentAnswer() const;

	/** Whether this build puts the playtest's consent question to its players (Ask The Player For Playtest Consent). */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest")
	bool DoesThisBuildAskForPlaytestConsent() const;

	/**
	 * Records the player's answer, for a game that asks in its own screens rather than letting the plugin ask. It is
	 * kept on this machine and used by every later launch, and takes effect at once: choosing nothing stops a recording
	 * that is running and leaves the build collecting nothing at all. An answer without the screen also deletes the open
	 * session's recordings not sent yet, and any still waiting for a session.
	 *
	 * NotAnswered forgets the answer, which is how a game offers "ask me again". With Ask For Playtest Consent On Every
	 * Launch on, the answer holds until the game is closed and is not saved. Returns false when it could not be saved.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest")
	bool SetPlaytestConsent(EProtokitePlaytestConsentChoice Choice);

	/**
	 * Puts the playtest's consent question to the player now, over the game -- what a "change what this playtest
	 * collects" entry in a game's own menu calls.
	 *
	 * The question is asked by itself once this build's playtest is loaded, so this is for changing an answer rather
	 * than for getting the first one. Returns false, and changes nothing, when no playtest is loaded, when the feedback
	 * form is open, or when this game instance has no viewport to draw it in.
	 *
	 * **While it is up the player's input goes to the question and the game keeps running**, so a game asking during
	 * play pauses first if being unable to act would cost the player something. The plugin never pauses for it: the
	 * game knows when its player can be interrupted, and pausing does nothing in a multiplayer match anyway.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest")
	bool AskForPlaytestConsent();

	/** True while the playtest's consent question is on screen. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest")
	bool IsConsentQuestionOpen() const { return ConsentWidget.IsValid(); }

	/**
	 * True while the question is wanted and waiting for somewhere to draw it, which is what a run with no viewport --
	 * every headless test among them -- gets instead of the question itself. It is how a test sees that the question
	 * was asked for at all.
	 */
	bool IsWaitingToAskForConsentForTesting() const { return WaitingToAskForConsent.IsValid(); }

	/** Where the current, or last, Protokite session is. Reading it changes nothing. */
	EProtokitePlaytestSessionState GetPlaytestSessionState() const { return SessionState; }

	/** The id Protokite gave the open session. Empty until a session has started, and again once its end is sent. */
	const FString& GetPlaytestSessionId() const { return PlaytestSessionId; }

	/** The identity this launch's session start sent. Empty until a start has resolved it. */
	const FProtokitePlaytestIdentity& GetPlaytestIdentity() const { return PlaytestIdentity; }

	/**
	 * Starts a Protokite session, for a game that turned Start Session And Recording Automatically off or ended the last
	 * one. It is sent once a Flock session has reached the server, naming the latest one, so true means asked for rather
	 * than started: GetPlaytestSessionState says when it has. With Start Session And Recording Automatically on, a
	 * recording starts with it as well when the playtest records video.
	 *
	 * Returns false, logging why, when a session is starting, open or still ending, when the playtest is not ready (see
	 * GetStatus), or when the player's answer lets this playtest collect nothing.
	 */
	bool StartPlaytestSession();

	/**
	 * Ends the Protokite session now, for a game that ends a part of its play or quits on its own schedule. A recording
	 * running is stopped and uploaded to this session first, and the end is sent once every upload to it has an answer,
	 * so a session's recording is never cut off by its end. StartPlaytestSession may then start another. Returns false,
	 * and sends nothing, when no session is open, or this one is already ending. The session also ends by itself when
	 * the game instance shuts down.
	 *
	 * OnEnded, when given, hears whether Protokite took the end, and why not when it did not.
	 */
	bool EndPlaytestSession(TFunction<void(bool bEnded, const FString& WhyNot)> OnEnded = nullptr);

	/**
	 * Starts counting Session Length, for a game that turned Start Session Timer Automatically off. It counts from now when
	 * this build's playtest is loaded and the player has answered the consent question, otherwise as soon as both are true.
	 * Returns false, logging why, when Session Length is not a number above 0, or when the count has already started or run out this launch.
	 * True means the call is taken: the count starts once allowed, and never in a launch whose playtest does not load.
	 */
	bool StartSessionTimer();

	/**
	 * Raised on the game thread each time a playtest recording's upload changes: Started as it begins, then Uploaded (the
	 * file is deleted) or Kept (it did not go: it stays on disk for a later chance, or
	 * was deleted because the player said no; WhyNot says why). Also Kept, with no Started before
	 * it, when an upload cannot begin: no session to send it to yet, or the Flock SDK not running. Raised for this
	 * launch's recordings and for those an earlier launch left (bFromAnEarlierLaunch). Not raised while the game is
	 * closing, for a recording deleted before its upload began because the player's answer no longer allows it, or for a test video, which is
	 * never uploaded.
	 */
	UPROPERTY(BlueprintAssignable, Category = "Protokite|Playtest")
	FProtokitePlaytestRecordingUploadChanged OnRecordingUploadChanged;

	/**
	 * Raised on the game thread when a Protokite session opens, with bStarted true once Protokite has answered its start
	 * with an id (GetPlaytestSessionId is then set), and with bStarted false when its end is sent -- by EndPlaytestSession
	 * once the session's uploads have answered -- after which GetPlaytestSessionId is empty. Whether Protokite took the end
	 * is EndPlaytestSession's callback. Not raised for a start that failed, nor while the game is closing: a quit's own end
	 * raises nothing.
	 */
	UPROPERTY(BlueprintAssignable, Category = "Protokite|Playtest")
	FProtokitePlaytestSessionChanged OnPlaytestSessionChanged;

	/**
	 * Records one of the game's own events for this playtest, sent through the Flock SDK's analytics under the playtest
	 * category. Recorded only while GetStatus() is Ready and the playtest turns heavy analytics on; otherwise it returns
	 * false and records nothing, so the call is safe in every build. Also false for a name the plugin sends itself
	 * (ProtokitePlaytestEvents), and when the Flock SDK refuses the event: its analytics off (Analytics Enabled), consent
	 * withheld, an empty name, session_started, or a name longer than 200 characters. It never waits on the network. A
	 * call from another thread is handed to the game thread and answers true.
	 */
	bool RecordPlaytestEvent(const FString& EventName, const FFlockCommandData& Properties = FFlockCommandData());

	/**
	 * True while performance windows and level loads are being recorded: the status is Ready, the playtest turns heavy
	 * analytics on, and the Flock SDK's analytics is on. Reading it changes nothing.
	 */
	bool IsMeasuringPerformance() const { return PerformancePump.IsRunning(); }

	/** True while a video recording is capturing the screen. Reading it changes nothing. */
	bool IsRecordingVideo() const;

	/**
	 * Starts recording the screen for the playtest, for a game that turned Start Session And Recording Automatically off
	 * or stopped the last recording. It goes to the session open while it records, or to the next one started when none
	 * is. True when it started, or waits for this game instance's viewport.
	 *
	 * Returns false, logging why, when a recording is running or still being saved, when the playtest is not ready, when
	 * the player's answer or the playtest's config does not allow video, when video cannot be recorded here, or when there
	 * is no room left in Recordings Disk Budget.
	 */
	bool StartVideoRecording();

	/**
	 * Stops the video recording, for a game that ends a part of its play or quits on its own schedule. The file is
	 * finished on a worker thread, and no other recording starts until something asks for one. Like any finished playtest
	 * recording, it is then uploaded to its session. Returns false, and changes nothing, when no recording is capturing.
	 */
	bool StopVideoRecording();

	/**
	 * Whether the running recording has somewhere to go now: one is running, it belongs to the playtest rather than being
	 * a test video, and a Protokite session is open for it to be uploaded to.
	 *
	 * **A recording with no session cannot be uploaded until one starts** -- the next launch deletes it -- so anything offering
	 * the player a way to send it asks this first. Offering it on "a recording is running" alone puts a button in front
	 * of a player that stops their recording and sends nothing.
	 */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest")
	bool CanSendTheRecording() const;

	/**
	 * Stops this launch's recording and uploads it straight away, while the player is still in the game -- what the
	 * feedback form's "upload what I recorded" button calls.
	 *
	 * **Opening the form does not do this on its own** (owner, 2026-09-16): capture runs until the player asks for it to
	 * stop, or a length or size limit ends it. Returns false, and changes nothing, when no recording is capturing.
	 *
	 * Uploading is not waited for. A recording that does not make it stays on disk, unless the player says no first, and a later launch pushes it, so
	 * nothing is lost by the game closing meanwhile.
	 */
	bool StopVideoRecordingAndUploadIt();

	/**
	 * Whether there is a feedback form to show: the playtest is ready and published one.
	 *
	 * A playtest with no form offers nothing to open, and a game reads this to leave its "give feedback" entry out
	 * rather than offering something that does nothing.
	 */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest")
	bool CanOpenFeedbackForm() const;

	/**
	 * Opens the playtest's feedback form over the game. Returns false, and changes nothing, when there is no form to
	 * show or one is already open.
	 *
	 * While it is open the mouse is shown and input goes to the form; closing or sending it puts both back exactly as
	 * they were, so a game that never used a cursor does not end up with one.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest")
	bool OpenFeedbackForm();

	/** Closes the form without sending it. Returns false when none is open. */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest")
	bool CloseFeedbackForm();

	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest")
	bool IsFeedbackFormOpen() const { return FormWidget.IsValid(); }

	/**
	 * Sends a filled-in form, keeping it on disk when it cannot go now.
	 *
	 * The form calls this once its answers are ones the server would take, and **a game with a form of its own calls it
	 * too** -- the answers are the whole contract, so a studio that would rather draw its own questions still gets the
	 * checking, the keeping and the sending.
	 *
	 * The player is never made to wait: anything that does not get through is sent by a later launch.
	 *
	 * Returns true when the answers were sent, or kept to be sent later. False, with a warning saying why, when the
	 * playtest has no published form, when there is nobody to attribute the answers to, or when they could be neither
	 * kept nor sent. Check the answers with FindProblems first: a form the server would refuse is sent and refused.
	 */
	bool SendFilledInForm(const FProtokitePlaytestFormAnswers& Answers);

	/** The finished file of this launch's video recording. Empty until one has been saved. */
	const FString& GetFinishedVideoRecordingPath() const { return FinishedVideoRecordingPath; }

	/**
	 * Records the screen for Seconds with no playtest needed, to try video recording out. Saved like any recording, and
	 * never uploaded. Returns false, and logs why, when a video is already recording or was already recorded this launch,
	 * when the playtest records video itself, or when video cannot be recorded here. A Shipping build always returns false
	 * and logs nothing. It starts as soon as the game instance has a viewport to record.
	 */
	bool StartTestVideoRecording(double Seconds);

	/**
	 * Starts following a Flock subsystem exactly as Initialize does, for tests that build both subsystems by
	 * hand. Call it once per subsystem.
	 */
	void FollowFlockLifecycleForTesting(UFlockSubsystem* InFlock) { FollowFlockLifecycle(InFlock); }

	/** The Flock subsystem this one follows; null before it starts following one and after it shuts down. */
	UFlockSubsystem* GetFollowedFlockForTesting() const;

	/** Sends Protokite requests through the given transport instead of the engine's HTTP module. Call before following. */
	void SetHttpAdapterForTesting(const TSharedPtr<IFlockHttpAdapter>& InAdapter) { TestHttpAdapter = InAdapter; }

	/** Uses the given retry policy instead of the Flock SDK's HTTP settings. Call before following. */
	void SetRetryPolicyForTesting(const FFlockRetryPolicy& InPolicy) { TestRetryPolicy = InPolicy; }

	/** Reads the Steam account through Reader instead of the engine's Steam subsystem. Call before following. */
	void SetSteamAccountReaderForTesting(TFunction<FProtokitePlaytestRunningSteamAccount()> Reader) { TestSteamAccountReader = MoveTemp(Reader); }

	/** Keeps the device id in the given file instead of the default one under Saved. Call before following. */
	void SetDeviceIdFilePathForTesting(const FString& Path) { TestDeviceIdFilePath = Path; }

	/** Keeps the player's consent answer in the given file instead of the default one under Saved. Call before following. */
	void SetConsentFilePathForTesting(const FString& Path)
	{
		TestConsentFilePath = Path;
		SavedConsentChoice.Reset();
	}

	/** Hands the performance timeline one frame through the same ticker path the engine drives, background pause included. */
	void TickPerformanceTimelineForTesting(float FrameSeconds) { PerformancePump.TickForTesting(FrameSeconds); }

	/** Sends the game to the background, or brings it back, the way the engine announces it: to every ticker it follows. */
	void SetBackgroundedForTesting(bool bBackgrounded)
	{
		PerformancePump.SetBackgroundedForTesting(bBackgrounded);
		VideoPump.SetBackgroundedForTesting(bBackgrounded);
	}

	/** Hands over the engine's announcement that a map load started, as it passes it: the loading world's context. */
	void HandlePreLoadMapForTesting(const FWorldContext& WorldContext, const FString& MapName) { HandlePreLoadMap(WorldContext, MapName); }

	/** Hands over the engine's announcement that a map load finished: the loaded world, or none when the load failed. */
	void HandlePostLoadMapForTesting(UWorld* LoadedWorld) { HandlePostLoadMap(LoadedWorld); }

	/** Reads the engine frame number through Reader instead of the engine's frame counter. Call before following. */
	void SetEngineFrameNumberReaderForTesting(TFunction<uint64()> Reader) { TestEngineFrameNumberReader = MoveTemp(Reader); }

	/** The engine frame number the performance timeline is handed: the engine's frame counter, unless a test gave a reader. */
	uint64 GetEngineFrameNumberForTesting() const { return GetEngineFrameNumber(); }

	/**
	 * Takes video frames from Factory instead of the game viewport. Factory is handed the largest video size and returns
	 * a source, or none: with OutWhyNot empty to be asked again on the next frame, or saying why video can never be
	 * recorded. Call before following.
	 */
	void SetVideoFrameSourceFactoryForTesting(TFunction<TSharedPtr<IProtokitePlaytestVideoFrameSource>(FIntPoint MaxVideoSize, FString& OutWhyNot)> Factory)
	{
		TestVideoFrameSourceFactory = MoveTemp(Factory);
	}

	/**
	 * Keeps video recordings in Folder instead of Saved/ProtokitePlaytest/Recordings, and finishes what ended runs left there
	 * when following starts. Call before following.
	 */
	void SetVideoRecordingFolderForTesting(const FString& Folder) { TestVideoRecordingFolder = Folder; }

	/** Runs Hook on the worker thread before each video frame is encoded, so a test can hold the worker. Call before following. */
	void SetBeforeEachVideoEncodeForTesting(TFunction<void()> Hook) { TestBeforeEachVideoEncode = MoveTemp(Hook); }

	/**
	 * Runs Hook on the writing thread before each video frame is written. Returning false makes that write fail, the way a
	 * full disk does. Call before following.
	 */
	void SetBeforeEachVideoWriteForTesting(TFunction<bool()> Hook) { TestBeforeEachVideoWrite = MoveTemp(Hook); }

	/** Runs Hook on the worker thread before it goes through what earlier launches left in the recordings folder. Call before following. */
	void SetBeforeFinishingWhatEndedRunsLeftForTesting(TFunction<void()> Hook) { TestBeforeFinishingWhatEndedRunsLeft = MoveTemp(Hook); }

	/** Waits until what earlier launches left in the recordings folder has been gone through. */
	void WaitUntilRecordingsFolderFinishedForTesting();

	/** Keeps filled-in forms here instead of under Saved. Set before a form is sent. */
	void SetFormSpoolFolderForTesting(const FString& InFolder) { FormSpoolFolderForTesting = InFolder; }

	/** Sends recordings through this instead of the network. Set before a recording finishes. */
	void SetFileUploaderForTesting(const TSharedPtr<IFlockFileUploader>& InUploader) { TestFileUploader = InUploader; }

	/** Hands the video recording one frame through the same ticker path the engine drives, background pause included. */
	void TickVideoRecordingForTesting(float FrameSeconds) { VideoPump.TickForTesting(FrameSeconds); }

	/** Waits until the worker has finished what it was handed. The next video tick then applies a finished file. */
	void WaitUntilVideoWrittenForTesting();

	/** The form Open Feedback Form would show now, built from the settings as they are, without putting it on screen. */
	TSharedRef<SProtokitePlaytestFormWidget> MakeFeedbackFormWidgetForTesting() { return MakeFeedbackFormWidget(); }

	/** The language the feedback form and the session-ended screen are drawn in: the player's switch, or Text Language. */
	EProtokitePlaytestTextLanguage GetFormLanguageForTesting() const;

	/** Whether the video recording's ticker is running. */
	bool IsVideoTickerRunningForTesting() const { return VideoPump.IsRunning(); }

	/** Reads the clock Session Length is counted on through Clock instead of the platform's. Call before following. */
	void SetSessionClockForTesting(TFunction<double()> Clock) { TestSessionClock = MoveTemp(Clock); }

	/** Whether Session Length is being counted down. */
	bool IsSessionTimerRunningForTesting() const { return SessionTimer.IsValid(); }

	/** Whether Session Length ran out and ended the launch's session: the session-ended screen is up wherever there is a viewport to draw it in. */
	bool HasSessionLengthEndedTheSessionForTesting() const { return bSessionLengthEndedTheSession; }

	/** What the session timer shows now: the time left, or empty while it shows nothing. Read without a viewport, which no test has. */
	FString GetSessionTimerTextForTesting() const;

	/** Does what Session Timer Hide Key does when the player presses it. */
	void PressSessionTimerHideKeyForTesting() { ToggleSessionTimer(); }

private:
	/** The feedback form over this playtest's published form, with the logos the settings name as it opens. */
	TSharedRef<SProtokitePlaytestFormWidget> MakeFeedbackFormWidget();

	/**
	 * Starts following the Flock SDK's initialize, shut-down and session events, and decides the status straight
	 * away, so a Flock SDK that initialized before this was called is seen without waiting for an event that has
	 * already fired.
	 */
	void FollowFlockLifecycle(UFlockSubsystem* InFlock);

	UFUNCTION()
	void HandleFlockLifecycleChanged();

	/**
	 * Asks Protokite again when a Flock session starts, but only when the last attempt could not reach it. A
	 * refusal would get the same answer twice, and a config already loaded or on its way needs nothing.
	 */
	UFUNCTION()
	void HandleFlockSessionStarted(const FString& SessionId);

	/** Remembers the current Flock initialization's first session to reach the server, and starts the Protokite session when it can. */
	UFUNCTION()
	void HandleFlockSessionRegistered(const FString& SessionId, const FString& ServerSessionId);

	/**
	 * Starts recording performance windows and level loads when they should run, and stops when they should not,
	 * dropping the window in progress. The one place they start or stop.
	 */
	void UpdatePerformanceTimeline();

	/**
	 * Warns when the playtest turns exception capturing on and the Flock SDK is not capturing exceptions. Exceptions are
	 * the Flock SDK's to report and a playtest switch never controls that (decision D4), so all this plugin can do is
	 * say so. Called as each session start is sent, which is also the first moment the answer is settled:
	 * the Flock SDK announces it is initialized before it starts capturing.
	 */
	void WarnIfExceptionsAreNotCaptured() const;

	void HandlePerformanceFrame(float FrameSeconds);
	void HandleBackgroundChanged(bool bBackgrounded);
	void HandlePreLoadMap(const FWorldContext& WorldContext, const FString& MapName);
	void HandlePostLoadMap(UWorld* LoadedWorld);

	/** Notes when this game instance started loading a map, for the load time and to leave out the frame the load stretched. */
	void NoteLevelLoadStarted(const UGameInstance* LoadingGameInstance);

	/** Sends level_loaded for a map this game instance finished loading. Another game instance's load is ignored. */
	void NoteLevelLoaded(const UGameInstance* LoadingGameInstance, const FString& MapName);

	/**
	 * Sends one playtest event through the Flock SDK's analytics, under the playtest category, while heavy analytics is
	 * on. The one place playtest events are sent, and the one place heavy analytics is checked before sending.
	 */
	bool SendPlaytestEvent(const FString& EventName, const FFlockCommandData& Properties);

	/** The engine's frame counter, or the testing reader's answer. */
	uint64 GetEngineFrameNumber() const;

	/** Whether what asked for the recording in progress still wants it: the playtest for its own, a test video's asker for a test video. */
	bool IsVideoRecordingInProgressStillWanted() const;

	/**
	 * The player said no to the screen being recorded: this player's recordings are never sent again and are deleted, one
	 * being made once its file is finished, one being uploaded once that attempt has answered. This player's are the open session's and those waiting for a session. A
	 * recording of a session the game has ended is the last player's, who agreed to it, and stays.
	 */
	void TakeBackThisPlayersRecordings();
	void DeleteRecordingTakenBack(const TSharedRef<FProtokitePlaytestRecordingRun>& Run);

	/** Whether Record Video In Play In Editor is on and this game instance is playing in the editor. */
	bool IsRecordVideoInPlayInEditorOn() const;

	/** Whether a recording is wanted and may still start this launch: none has started, and nothing rules video out. */
	bool IsWaitingToStartVideoRecording() const;

	/**
	 * Starts the launch's video recording when it is wanted and none has started, and stops a capturing one that nothing
	 * wants any more. The one place a recording starts or stops, apart from its own limits and the calls that stop it.
	 */
	void UpdateVideoRecording();

	/** Starts the recording, or waits for the game viewport, or logs once why video cannot be recorded. */
	void StartVideoRecordingWhenPossible();

	/** The folder recordings are kept in: Saved/ProtokitePlaytest/Recordings, or the testing folder. */
	FString GetVideoRecordingsFolder() const;

	/**
	 * Starts finishing, keeping or deleting what the runs that ended before this one left in the recordings folder, on a
	 * worker thread, which logs what it did. Called when following starts.
	 */
	void FinishWhatEndedRunsLeftInRecordingsFolder();

	/** Sends every form kept from an earlier launch, once Flock has initialized. Runs whether or not a form is open. */
	void SendFormsKeptFromEarlierLaunches();

	/**
	 * Sends the kept forms one at a time from Index, each claimed while it is sent so no other launch sends it too. Goes on after
	 * a form taken, refused for good, or answered about itself; stops at a failure that says nothing about the form (no answer, a
	 * gateway, a limit, a refused key), which leaves the rest for a later launch.
	 */
	void SendKeptForm(TSharedRef<TArray<TPair<FString, FProtokitePlaytestFormSubmission>>> Waiting, int32 Index,
		TMap<FString, FString> LaunchHeaders, FString Folder);

	/** Starts or stops watching for the form key, following whether there is a form to open. */
	void UpdateFeedbackFormKeyWatcher();

	/**
	 * Starts counting Session Length down, once a launch: when it is set, this build's playtest is loaded and the player
	 * has answered the consent question, whatever the answer. Called from RefreshStatus.
	 */
	void StartSessionTimerWhenAllowed();

	/** Session Length is up: opens the feedback form, whose closing ends the session, or ends it now when no form opens. */
	void HandleSessionTimeUp();

	/**
	 * Ends the open session as EndPlaytestSession does, and puts the session-ended screen over the game, paused, where it
	 * stays until the game is closed.
	 */
	void EndTheSessionForItsLength();

	/** Keeps the session-ended screen's hold on the game in a level that loads under it: paused, with input to the screen. */
	void HandleLevelLoadedAfterTheEnd(UWorld* World);

	/** The clock Session Length is counted on, in seconds: the platform's, or the testing one. */
	double GetSessionClockSeconds() const;

	/**
	 * Puts the session timer over the game while it is wanted and takes it away when it is not, and watches for Session Timer
	 * Hide Key meanwhile. The one place it shows or goes. Called as the count starts, on each of its ticks (a viewport can
	 * come later than the count), at time up and at teardown.
	 */
	void UpdateSessionTimerOnScreen();

	/** Whether the session timer belongs on screen: Show Session Timer is on and Session Length is counting down. */
	bool IsSessionTimerWanted() const;

	/** Session Length's time left as the timer shows it. */
	FString GetSessionTimerText() const;

	/** Hides the session timer, or shows it again: what Session Timer Hide Key does. */
	void ToggleSessionTimer();

	/**
	 * Puts the consent question on screen when it is wanted and takes it away when it is not. The one place it opens or
	 * closes. Called from RefreshStatus, so the question follows the status: it appears as soon as this build's
	 * playtest is loaded, and goes when the playtest does.
	 */
	void UpdateConsentQuestion();

	/** Draws the question over the game. False when there is no viewport yet, which is what the waiting ticker is for. */
	bool OpenConsentQuestion();

	void CloseConsentQuestion();

	/** Ticks until this game instance has a viewport to ask in, or until the question is no longer wanted. */
	void WaitForAViewportToAskIn();
	void StopWaitingForAViewportToAskIn();

	/** Whether a playtest is loaded at all, so there is something to ask the player about. */
	bool IsThePlaytestLoaded() const;

	/** The file the player's answer is kept in: Saved/ProtokitePlaytest/playtest_consent.json, or the testing one. */
	FString GetConsentFilePath() const;

	/** Whether this build asks on every launch: Ask For Playtest Consent On Every Launch, in a build that asks at all. */
	bool IsConsentAskedOnEveryLaunch() const;

	/**
	 * Draws Panel over the game, shows the mouse and sends input to it, remembering what was there before. One panel at
	 * a time: the form and the consent question share this, so neither can put back a cursor state the other saved.
	 */
	void ShowPanelOverTheGame(const TSharedRef<SWidget>& Panel);

	/** Shows the mouse and sends the player's input to Panel, remembering whether the mouse was shown. */
	void SendInputToThePanel(const TSharedRef<SWidget>& Panel);

	/** Takes Panel away and puts the mouse and input back exactly as they were. */
	void HidePanelOverTheGame(const TSharedRef<SWidget>& Panel);

	/** The uploader, built on first use so a launch that never records never makes one. */
	TSharedRef<FProtokitePlaytestRecordingUploads> GetOrCreateRecordingUploads();

	/**
	 * Uploads one of this launch's finished playtest recordings, which this launch holds the run of, to the session saved
	 * beside it. One with no session yet waits for the next session started. Every way out but the player's answer, no
	 * finished file and the game closing raises OnRecordingUploadChanged.
	 */
	void UploadThisLaunchsRecording(const TSharedRef<FProtokitePlaytestRecordingRun>& Run);

	void RaiseUploadChanged(EProtokitePlaytestUploadState State, const FString& SessionId, bool bFromAnEarlierLaunch,
		int64 BytesSent = 0, const FString& WhyNot = FString());

	/** Raises an upload's answer: Uploaded with the bytes sent, or Kept with the reason. */
	void RaiseUploadAnswered(const FString& SessionId, bool bFromAnEarlierLaunch, const FProtokitePlaytestRecordingUploadOutcome& Outcome);

	/** Sends the end the game asked for once every upload to the session has an answer. */
	void SendTheEndOnceUploadsAnswer();

	/**
	 * Sends the open session's end now, with the game's callback, empties the session id and raises the session's end
	 * unless the game is closing. The one place a session's end goes out.
	 */
	void SendTheEndNow();

	/**
	 * Pushes recordings earlier launches left, once Flock has initialized and the launch pass has finished with them.
	 *
	 * **This runs whether or not playtesting is on** (owner, 2026-09-16): a launch with playtesting switched off still
	 * pushes what is waiting, and does nothing else -- it records nothing and starts no session. Otherwise turning
	 * playtesting off would strand every recording an earlier launch could not send.
	 */
	void StartUploadingWhatEarlierLaunchesLeft();

	/**
	 * Saves the open Protokite session beside the playtest recording once both exist, so it is uploaded there, and hands
	 * the session every finished recording that was waiting for one. Does nothing for a test video or while no session is
	 * open.
	 */
	void SaveVideoRecordingSession();

	bool IsPlaytestSessionOpen() const;

	/** Runs the video ticker while a recording captures or finishes, or waits for a viewport; stops it otherwise. */
	void UpdateVideoPump();

	void HandleVideoFrame(float FrameSeconds);
	void HandleVideoBackgroundChanged(bool bBackgrounded);

	/** Logs what became of the finished recording and forgets it. */
	void ApplyFinishedVideoRecording();

	/** Stops a recording and waits for its file, for a subsystem shutting down. */
	void FinishVideoRecordingNow(EProtokitePlaytestVideoStopReason Reason);

	/**
	 * Forgets a config that belongs to a Flock initialization which has ended, starts a fetch when the status
	 * calls for one, applies the status, and starts the Protokite session when it can.
	 */
	void RefreshStatus();

	/** The status the current settings, Flock SDK and config state add up to. Changes nothing. */
	EProtokitePlaytestStatus DecideCurrentStatus() const;

	/** The Protokite client, created on first use with the Flock SDK's timeout and retry settings. */
	TSharedRef<FProtokiteClient> GetOrCreateProtokiteClient();

	/** Sends the playtest-config request for the current Flock initialization. */
	void StartPlaytestConfigFetch();

	/** The version naming the playtest this launch joins; empty asks Protokite for the game's newest. */
	FString GetPlaytestVersionToAskFor() const;

	/**
	 * Drops the config, stops a request that is still being sent or retried, and makes any reply still on its
	 * way stale. The one place a config is forgotten.
	 */
	void ForgetPlaytestConfig();

	/**
	 * Sends a session start once one is asked for, the status is Ready and a Flock session has reached the server, and
	 * does nothing otherwise. The one place a start is sent, and it sends one per time a session is asked for.
	 */
	void StartPlaytestSessionWhenAllowed();

	/**
	 * True when a session is asked for, none is starting or open, the status is Ready and a Flock session has reached the
	 * server. Logs the wait for a Flock session once. The one owner of the start's precondition.
	 */
	bool IsReadyToStartPlaytestSession();

	/**
	 * Renews the signed-in player's token when it has a minute or less left, once per sign-in, and returns true while the
	 * start has to wait for that renewal. The renewal finishing tries the start again.
	 */
	bool RenewPlayerTokenOrWait();

	/**
	 * The start's headers: the session's, plus the player's raw access token while one is signed in and not expired, and
	 * is the sign-in the named Flock session belongs to.
	 */
	TMap<FString, FString> WithPlayerToken(const TMap<FString, FString>& Headers) const;

	/**
	 * Whether Auth's current sign-in is the one the Flock session the start names registered under. Protokite links the
	 * session the start names to the account whose token the start carries, so a player switch since then sends no token.
	 */
	bool IsTheNamedFlockSessionsSignIn(const FFlockAuthSession& Auth) const;

	/**
	 * The Steam id when a Steam subsystem is running, otherwise this install's device id. When neither can be had,
	 * the identity is empty and OutWhyNone says why.
	 */
	FProtokitePlaytestIdentity ResolvePlaytestIdentity(FString& OutWhyNone) const;

	/** The only writer of Status. Logs when the status changes. */
	void ApplyStatus(EProtokitePlaytestStatus NewStatus, const FString& ProtokiteApiUrl);

	TWeakObjectPtr<UFlockSubsystem> Flock;

	EProtokitePlaytestStatus Status = EProtokitePlaytestStatus::TurnedOff;

	/** False until the first decision, so that decision is logged even when it matches the initial value. */
	bool bStatusDecided = false;

	FProtokitePlaytestConfig PlaytestConfig;
	EProtokitePlaytestConfigState ConfigState = EProtokitePlaytestConfigState::NotFetched;

	/**
	 * The version naming the playtest this launch asked for, which its sessions, recordings and forms are sent with; once the
	 * newest playtest has answered, that playtest's. Never the Flock SDK's own unless that is a playtest's.
	 */
	FString PlaytestGameVersionId;

	/** The playtest this launch joined, and the API key it was joined with. Outlives a shut-down of the Flock SDK. */
	FString JoinedPlaytestVersionId;
	FString JoinedPlaytestApiKey;

	/** Why the last fetch did not load a config, for the warning that reports it; empty otherwise. */
	FString ConfigFailureMessage;

	/** How many times a config has been forgotten. A reply to a request sent before the latest time is ignored. */
	int32 TimesConfigForgotten = 0;

	/** The playtest-config request for the current Flock initialization, kept so forgetting the config can stop it. */
	FFlockRequestHandle ConfigFetchRequest;

	/** Set when Protokite refused the session because the playtest has closed. Keeps playtesting off for the launch. */
	bool bPlaytestNoLongerCollecting = false;

	/**
	 * The server id of the Flock session the next start names: the current Flock initialization's first session to reach
	 * the server for the launch's automatic start, and the latest for any other. Empty until one has.
	 */
	FString NamedFlockServerSessionId;

	/** The sign-in that session started under, by its auth session and sign-in number. */
	TWeakPtr<FFlockAuthSession> NamedFlockSessionAuth;
	int32 NamedFlockSessionSignIn = 0;

	/**
	 * Set while the launch's automatic start waits to be sent. Meanwhile the first Flock session to reach the server is the
	 * one it names; at any other time it is the latest.
	 */
	bool bLaunchsAutomaticStartWaiting = false;

	/** Set while a session start is asked for and not yet sent: by the setting at launch, and by StartPlaytestSession. */
	bool bPlaytestSessionAskedFor = false;

	/** Set while the game's end waits for uploads to the session; the end is sent, with its callback, once they answer. */
	bool bEndingPlaytestSession = false;
	TFunction<void(bool bEnded, const FString& WhyNot)> OnPlaytestSessionEnded;

	/** Uploads to the open session that have not answered yet. */
	int32 UploadsToTheSessionUnanswered = 0;

	/** The sign-in each of the current Flock initialization's sessions started under, by the session's local id. */
	TMap<FString, TPair<TWeakPtr<FFlockAuthSession>, int32>> SignInsFlockSessionsStartedUnder;

	EProtokitePlaytestSessionState SessionState = EProtokitePlaytestSessionState::NotStarted;
	FString PlaytestSessionId;
	FProtokitePlaytestIdentity PlaytestIdentity;

	/**
	 * The Protokite API URL and headers the session start used, without the player's token. The end is sent with the
	 * same ones.
	 */
	FString PlaytestSessionApiUrl;
	TMap<FString, FString> PlaytestSessionHeaders;

	/** The language the player switched the feedback form to; unset until they do. Held until the game is closed, never saved. */
	TOptional<EProtokitePlaytestTextLanguage> PlayersTextLanguage;

	/** The language the feedback form and the session-ended screen are drawn in: the player's switch, or Text Language. */
	EProtokitePlaytestTextLanguage GetFormLanguage() const;

	/** The sign-in whose token the start renewed, by its auth session and sign-in number; renewed once each. */
	TWeakPtr<FFlockAuthSession> PlayerTokenRenewedFor;
	int32 PlayerTokenRenewedSignIn = 0;

	/** True until the latest renewal answers. Each renewal has its own, so an earlier one answering late changes nothing. */
	TSharedPtr<bool> PlayerTokenRenewalUnfinished;

	/** Whether waiting for a Flock session has been logged this launch. */
	bool bLoggedWaitingForFlockSession = false;

	/** Whether waiting for the player's token to be renewed has been logged this launch. */
	bool bLoggedWaitingForPlayerTokenRenewal = false;

	/** Frames for the performance timeline. Its own ticker, which stops while the game is in the background. */
	FFlockLifecyclePump PerformancePump;
	FProtokitePlaytestPerformanceTimeline PerformanceTimeline;
	FDelegateHandle PerformanceFrameHandle;
	FDelegateHandle BackgroundChangedHandle;
	FDelegateHandle PreLoadMapHandle;
	FDelegateHandle PostLoadMapHandle;

	/** The map this game instance is on, as the last level load, or the start of recording, found it. */
	FString CurrentMapName;

	/** When this game instance's level load started, in platform seconds; negative when none is under way. */
	double LevelLoadStartSeconds = -1.0;

	/** Whether heavy analytics being on while the Flock SDK's analytics is off has been logged this launch. */
	bool bLoggedHeavyAnalyticsWithoutFlockAnalytics = false;

	TSharedPtr<FProtokiteClient> ProtokiteClient;
	TSharedPtr<IFlockHttpAdapter> TestHttpAdapter;
	TOptional<FFlockRetryPolicy> TestRetryPolicy;
	TFunction<FProtokitePlaytestRunningSteamAccount()> TestSteamAccountReader;
	FString TestDeviceIdFilePath;
	TFunction<uint64()> TestEngineFrameNumberReader;

	/** Frames for the video recording. Its own ticker, so video runs whether or not heavy analytics does. */
	FFlockLifecyclePump VideoPump;
	FDelegateHandle VideoFrameHandle;
	FDelegateHandle VideoBackgroundChangedHandle;

	/** The recording capturing, or finishing its file. Null otherwise. */
	TSharedPtr<FProtokitePlaytestVideoRecording> VideoRecording;

	/**
	 * This launch's hold on the folder its recording is in, from the moment the recording starts until the game instance
	 * shuts down: a finished recording stays this launch's until then, so no other launch touches it.
	 */
	TSharedPtr<FProtokitePlaytestRecordingRun> VideoRecordingRun;

	/** Going through what earlier launches left in the recordings folder, on its worker thread. */
	TFuture<void> RecordingsFolderFinished;

	/** Set once a test video, or a Record Video In Play In Editor recording, has been started this launch, whatever became of it. */
	bool bTestVideoStartedThisLaunch = false;

	/** Since when a recording has waited for another copy of the game to finish making room; unset while none does. */
	TOptional<double> WaitingToMakeRoomSince;

	/** Set while a playtest recording is asked for and not yet tried: by the setting, a session started with it, and StartVideoRecording. */
	bool bPlaytestRecordingAskedFor = false;

	/** This launch's finished playtest recordings, held until the game instance shuts down so no other launch touches them. */
	TArray<TSharedRef<FProtokitePlaytestRecordingRun>> FinishedRecordingRuns;

	/** Those of them that finished while no session was open, waiting for the next session started. */
	TArray<TSharedRef<FProtokitePlaytestRecordingRun>> RecordingRunsWaitingForASession;

	/** Those of them being uploaded. One the player takes back meanwhile leaves this list, which stops its next attempt. */
	TArray<TSharedRef<FProtokitePlaytestRecordingRun>> RecordingRunsBeingUploaded;

	/** The player said no while the playtest's recording was being made: it is deleted once its file is finished. */
	bool bRecordingInProgressTakenBack = false;

	/** Set once this launch has begun sending forms earlier launches kept, so it is begun exactly once. */
	bool bStartedSendingKeptForms = false;

	/** Where filled-in forms wait when they cannot be sent; a test may point this somewhere of its own. */
	TOptional<FString> FormSpoolFolderForTesting;

	/** The feedback form while it is open; null when it is not. */
	TSharedPtr<SProtokitePlaytestFormWidget> FormWidget;

	/** Watches for the key that opens the form. Only alive while there is a form to open. */
	TSharedPtr<IInputProcessor> FormKeyWatcher;

	/** Whether the mouse was already being shown before a panel opened, so closing it can put that back. */
	bool bCursorWasShownBeforeThePanel = false;

	/** The consent question while it is on screen; null when it is not. */
	TSharedPtr<SProtokitePlaytestConsentWidget> ConsentWidget;

	/** The player's answer: read from its file the first time it is asked for, or not answered yet while every launch asks. */
	mutable TOptional<EProtokitePlaytestConsentChoice> SavedConsentChoice;

	/** Set while a game has asked for the question to be put again, so it stays up although the status is settled. */
	bool bAskedToChangeConsent = false;

	/** Waits for a viewport to put the consent question in. */
	FTSTicker::FDelegateHandle WaitingToAskForConsent;

	/** Whether having nowhere to draw the consent question has been said this launch. */
	bool bLoggedNowhereToAskForConsent = false;

	/** Whether skipping what earlier launches left, because the player wants nothing collected, has been said this launch. */
	bool bLoggedNotPushingWhatEarlierLaunchesLeft = false;

	/** Keeps the player's answer here instead of under Saved; a test points this at a folder of its own. */
	FString TestConsentFilePath;

	/** Whether this subsystem is the one that paused the game, so it only unpauses a pause of its own. */
	bool bPausedForTheForm = false;

	/** Counts Session Length down. */
	FTSTicker::FDelegateHandle SessionTimer;

	/** When Session Length is up, on its clock; 0 until the count has started, which it does once a launch. */
	double SessionTimeIsUpAtSeconds = 0.0;

	/** Set once the game has called StartSessionTimer: with Start Session Timer Automatically off, the count waits for it. */
	bool bSessionTimerAskedFor = false;

	/** Set when Session Length is up. From then on the feedback form closing ends the session. */
	bool bSessionTimeIsUp = false;

	/** Set once Session Length has ended the launch's session. Nothing else is put over the game from then on. */
	bool bSessionLengthEndedTheSession = false;

	/** The session-ended screen, from then until the game instance shuts down; null with no viewport to draw it in. */
	TSharedPtr<SWidget> SessionEndedScreen;
	FDelegateHandle LevelLoadedAfterTheEndHandle;

	/** The session timer while it is on screen; null when it is not. */
	TSharedPtr<SWidget> SessionTimerOnScreen;

	/** Watches for Session Timer Hide Key while the timer is on screen. */
	TSharedPtr<IInputProcessor> SessionTimerHideKeyWatcher;

	/** Set while the player has hidden the timer with Session Timer Hide Key; it lasts until the game is closed and is never saved. */
	bool bSessionTimerHiddenByThePlayer = false;

	TFunction<double()> TestSessionClock;

	/** Sends finished recordings to Protokite. Built when the first one is ready to go. */
	TSharedPtr<FProtokitePlaytestRecordingUploads> RecordingUploads;

	/** Stands in for the network in tests. */
	TSharedPtr<IFlockFileUploader> TestFileUploader;

	/**
	 * Set as teardown starts, before anything is stopped. Uploading reads it: a whole recording cannot be sent inside a
	 * shutdown, so one finished by teardown is left for a later launch instead of started and abandoned.
	 */
	bool bDeinitializing = false;

	/** Set once this launch has begun pushing what earlier launches left, so it is begun exactly once. */
	bool bStartedUploadingWhatEarlierLaunchesLeft = false;

	/** Waits for Flock to initialize and the launch pass to finish before pushing what earlier launches left. */
	FTSTicker::FDelegateHandle WaitingToUploadEarlierRecordings;

	/** Why video can never be recorded in this process, once found; empty otherwise. */
	FString VideoRecordingUnavailableReason;

	FString FinishedVideoRecordingPath;

	/** Set once StartTestVideoRecording has asked for a test video this launch, and how long it may be. Only it writes these. */
	bool bTestVideoRequested = false;
	double TestVideoSeconds = 0.0;

	TFunction<TSharedPtr<IProtokitePlaytestVideoFrameSource>(FIntPoint, FString&)> TestVideoFrameSourceFactory;
	FString TestVideoRecordingFolder;
	TFunction<void()> TestBeforeEachVideoEncode;
	TFunction<bool()> TestBeforeEachVideoWrite;
	TFunction<void()> TestBeforeFinishingWhatEndedRunsLeft;
};
