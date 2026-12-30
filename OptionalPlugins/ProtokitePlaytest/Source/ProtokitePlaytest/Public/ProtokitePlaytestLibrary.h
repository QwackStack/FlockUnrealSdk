// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "ProtokitePlaytestConfig.h"
#include "ProtokitePlaytestConsent.h"
#include "ProtokitePlaytestFormAnswers.h"
#include "ProtokitePlaytestStatus.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Models/FlockCommandModels.h"
#include "ProtokitePlaytestSettings.h"
#include "ProtokitePlaytestLibrary.generated.h"

/**
 * Blueprint nodes for the playtest plugin. Each finds the playtest subsystem from the calling graph and does nothing
 * without one, so every node is safe in every build: with playtesting turned off they answer false, empty or Turned Off
 * and change nothing.
 *
 * The feature and question-kind names are nodes rather than text a graph types in, because the server owns those names
 * and a misspelt one reads as "off" rather than failing.
 */
UCLASS()
class PROTOKITEPLAYTEST_API UProtokitePlaytestLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	// ── Status ──

	/** Whether this build may do playtest work right now, and if not, why. Turned Off when there is no playtest subsystem. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Get Playtest Status"))
	static EProtokitePlaytestStatus GetPlaytestStatus(const UObject* WorldContextObject);

	/**
	 * True while playtesting is running: the settings are complete, the Flock SDK is initialized and this build's playtest
	 * is loaded. It does not mean a player is signed in or that the launch's session has started.
	 */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Is Playtest Ready"))
	static bool IsPlaytestReady(const UObject* WorldContextObject);

	/** One sentence saying what a status means, naming the setting to change when there is one. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Protokite Describe Playtest Status"))
	static FString DescribePlaytestStatus(EProtokitePlaytestStatus Status);

	/**
	 * True only while playtesting is ready and the playtest turns this feature on. Feed it one of the Protokite Playtest
	 * Feature nodes rather than typing the name: a feature the playtest does not mention, or a misspelt one, is off.
	 */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Is Playtest Feature Enabled"))
	static bool IsPlaytestFeatureEnabled(const UObject* WorldContextObject, const FString& FeatureName);

	/** The playtest feature that records the game's screen. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Protokite Playtest Feature Video Recording"))
	static FString PlaytestFeatureVideoRecording() { return ProtokitePlaytestFeatures::VideoRecording; }

	/** The playtest feature that asks for exceptions. The Flock SDK captures them, with its own settings. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Protokite Playtest Feature Exception Capturing"))
	static FString PlaytestFeatureExceptionCapturing() { return ProtokitePlaytestFeatures::ExceptionCapturing; }

	/** The playtest feature that sends performance windows, level loads and the game's own playtest events. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Protokite Playtest Feature Heavy Analytics"))
	static FString PlaytestFeatureHeavyAnalytics() { return ProtokitePlaytestFeatures::HeavyAnalytics; }

	// ── What the player let the playtest collect ──

	/**
	 * What this build collects under: the player's own answer when they have given one, everything in a build that does
	 * not ask, and nothing in one that does and has not been answered yet.
	 */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Get Playtest Consent"))
	static EProtokitePlaytestConsentChoice GetPlaytestConsent(const UObject* WorldContextObject);

	/** What the player answered, and Not Answered when they have not been asked or have not answered. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Get Players Consent Answer"))
	static EProtokitePlaytestConsentChoice GetPlayersConsentAnswer(const UObject* WorldContextObject);

	/** One sentence saying what an answer lets the playtest collect. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Protokite Describe Playtest Consent"))
	static FString DescribePlaytestConsent(EProtokitePlaytestConsentChoice Choice);

	/**
	 * Records the player's answer, for a game that asks in its own screens. It is kept on this machine, used by every
	 * later launch, and takes effect at once: an answer without the screen also deletes the open session's recordings not sent
	 * yet, and any still waiting for a session. Not Answered forgets it, so the question is put again. With Ask For Playtest
	 * Consent On Every Launch on it holds until the game is closed and is not saved. False when it could not be saved.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Set Playtest Consent"))
	static bool SetPlaytestConsent(const UObject* WorldContextObject, EProtokitePlaytestConsentChoice Choice);

	/**
	 * Puts the playtest's consent question to the player now -- what a "change what this playtest collects" entry in a
	 * game's menu calls. It is asked by itself once the playtest is loaded, so this is for changing an answer. False
	 * when no playtest is loaded, the feedback form is open, or there is no viewport to draw it in.
	 *
	 * While it is up the player's input goes to the question and the game keeps running: pause first if asking during
	 * play would leave them unable to act.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Ask For Playtest Consent"))
	static bool AskForPlaytestConsent(const UObject* WorldContextObject);

	/** True while the playtest's consent question is on screen. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Is Consent Question Open"))
	static bool IsConsentQuestionOpen(const UObject* WorldContextObject);

	// ── Session ──

	/** The id Protokite gave the current session. Empty until a session has started. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Get Playtest Session Id"))
	static FString GetPlaytestSessionId(const UObject* WorldContextObject);

	/**
	 * Starts a Protokite session, for a game that turned Start Session And Recording Automatically off or ended the last
	 * one. It goes once a player's Flock session reaches the server, so true means asked for. Returns false, with the
	 * reason in the log, when one is starting, open or still ending, the playtest is not ready, or the player's answer
	 * lets it collect nothing.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Start Playtest Session"))
	static bool StartPlaytestSession(const UObject* WorldContextObject);

	/**
	 * Ends the Protokite session now, for a game that ends a part of its play or quits on its own schedule. A recording
	 * running is stopped and uploaded to it first, and the end is sent once the upload has an answer; Start Playtest
	 * Session may then start another. It also ends by itself when the game shuts down. Returns false, and sends nothing,
	 * when no session is open or it is already ending.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite End Playtest Session"))
	static bool EndPlaytestSession(const UObject* WorldContextObject);

	/**
	 * Starts counting Session Length, for a game that turned Start Session Timer Automatically off: from now once the
	 * playtest is loaded and the player has answered the consent question, otherwise as soon as both are true. Returns
	 * false, with the reason in the log, when Session Length is not a number above 0, or the count has already started or run out this launch.
	 * True means the call is taken: the count starts once allowed, and never in a launch whose playtest does not load.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Start Session Timer"))
	static bool StartSessionTimer(const UObject* WorldContextObject);

	// ── Events ──

	/**
	 * Records one of the game's own events for this playtest, under the playtest category. Build Properties with Make Flock
	 * Event Properties and the Flock Event Property nodes. Recorded only while playtesting is ready and the playtest turns heavy analytics on. Returns false,
	 * and records nothing, otherwise; for a name the plugin sends itself (performance_window, level_loaded); and when the
	 * Flock SDK refuses the event (its analytics off, consent withheld, an empty name, or a name over 200 characters).
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject",
		AutoCreateRefTerm = "Properties", DisplayName = "Protokite Record Playtest Event"))
	static bool RecordPlaytestEvent(const UObject* WorldContextObject, const FString& EventName, const FFlockCommandData& Properties);

	// ── Video recording ──

	/**
	 * Starts recording the screen for the playtest, for a game that turned Start Session And Recording Automatically off
	 * or stopped the last recording. It goes to the open session, or to the next one started. Returns false, with the
	 * reason in the log, when one is recording or still being saved, the playtest is not ready, the player's answer or
	 * the playtest does not allow video, video cannot be recorded here, or Recordings Disk Budget has no room left.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Start Video Recording"))
	static bool StartVideoRecording(const UObject* WorldContextObject);

	/**
	 * Stops the video recording and saves the file, which is then uploaded to its session. No other recording starts
	 * until something asks for one. Returns false when no recording is capturing.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Stop Video Recording"))
	static bool StopVideoRecording(const UObject* WorldContextObject);

	/** True while a video recording is capturing the screen. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Is Recording Video"))
	static bool IsRecordingVideo(const UObject* WorldContextObject);

	/**
	 * Whether the running recording has somewhere to go now: one is running, it belongs to the playtest, and a session is
	 * open. Ask this before offering a player a way to send it: a recording with no session waits for one.
	 */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Can Send Playtest Recording"))
	static bool CanSendPlaytestRecording(const UObject* WorldContextObject);

	/**
	 * Stops the recording and uploads it straight away, while the player is still in the game. Returns false, and
	 * changes nothing, when no recording is capturing. The upload is not waited for: On Recording Upload Changed, on the
	 * playtest subsystem, says how it went, and a recording that does not make it is kept, unless the player says no first, and a later launch sends it.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Stop And Upload Playtest Recording"))
	static bool StopAndUploadPlaytestRecording(const UObject* WorldContextObject);

	// ── The feedback form ──

	/** Whether there is a feedback form to show: playtesting is ready and the playtest published one. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Can Open Feedback Form"))
	static bool CanOpenFeedbackForm(const UObject* WorldContextObject);

	/** Opens the playtest's feedback form over the game. Returns false when there is none to show or it is already open. */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Open Feedback Form"))
	static bool OpenFeedbackForm(const UObject* WorldContextObject);

	/** Closes the feedback form without sending it. Returns false when none is open. */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Close Feedback Form"))
	static bool CloseFeedbackForm(const UObject* WorldContextObject);

	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Is Feedback Form Open"))
	static bool IsFeedbackFormOpen(const UObject* WorldContextObject);

	/**
	 * The project's Protokite Playtest settings, for a game that changes the feedback form's logos while it runs: Feedback
	 * Form Logos, Feedback Form Logo Height, Feedback Form Footer Logo and Feedback Form Footer Logo Height are read each
	 * time the form opens. Needs no playtest. A change is not saved and lasts until the game quits; in Play In Editor it
	 * lasts until the editor closes, and saving Project Settings meanwhile keeps it.
	 */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Protokite Get Playtest Settings"))
	static UProtokitePlaytestSettings* GetPlaytestSettings() { return GetMutableDefault<UProtokitePlaytestSettings>(); }

	/**
	 * The playtest's published feedback form, for a game that draws its own: its title, and each question's id, kind,
	 * label, help text, options and whether it needs an answer. Returns false, with an empty form, when there is none.
	 */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Get Feedback Form"))
	static bool GetFeedbackForm(const UObject* WorldContextObject, FProtokitePlaytestForm& Form);

	/**
	 * Sends answers from a form the game drew itself, keeping them on disk when they cannot go now so a later launch
	 * sends them. Returns false, with a warning in the log, when the playtest has no form or there is nobody to attribute
	 * the answers to. Check them with Find Feedback Form Problems first.
	 */
	UFUNCTION(BlueprintCallable, Category = "Protokite|Playtest", meta = (WorldContext = "WorldContextObject", DisplayName = "Protokite Send Feedback Form Answers"))
	static bool SendFeedbackFormAnswers(const UObject* WorldContextObject, const FProtokitePlaytestFormAnswers& Answers);

	/**
	 * Every question the server would turn these answers away over, in the form's own order. Empty means they would be
	 * taken. A needed checkbox counts as answered once it has been set, ticked or not.
	 */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Find Feedback Form Problems"))
	static TArray<FProtokitePlaytestFormProblem> FindFeedbackFormProblems(const FProtokitePlaytestFormAnswers& Answers, const FProtokitePlaytestForm& Form);

	// The Set Feedback nodes take the answers so far and return them with one more; the first one's Answers pin is left
	// unwired and starts from no answers, so a chain needs no variable.

	/** Records a text or text-area answer, and any kind of question this plugin does not know, which the server reads as text. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (AutoCreateRefTerm = "Answers", DisplayName = "Set Feedback Text Answer"))
	static FProtokitePlaytestFormAnswers SetFeedbackTextAnswer(const FProtokitePlaytestFormAnswers& Answers, const FString& FieldId, const FString& Text);

	/** Records a rating, 1 to 5. 0 clears it, which reads as unanswered. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (AutoCreateRefTerm = "Answers", DisplayName = "Set Feedback Rating Answer"))
	static FProtokitePlaytestFormAnswers SetFeedbackRatingAnswer(const FProtokitePlaytestFormAnswers& Answers, const FString& FieldId, int32 Rating);

	/** Records a checkbox, ticked or not. An unticked box is an answer, not the absence of one. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (AutoCreateRefTerm = "Answers", DisplayName = "Set Feedback Checkbox Answer"))
	static FProtokitePlaytestFormAnswers SetFeedbackCheckboxAnswer(const FProtokitePlaytestFormAnswers& Answers, const FString& FieldId, bool bChecked);

	/** Records the option a player picked for a select question. It must be one of the question's options, letter for letter. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (AutoCreateRefTerm = "Answers", DisplayName = "Set Feedback Chosen Option"))
	static FProtokitePlaytestFormAnswers SetFeedbackChosenOption(const FProtokitePlaytestFormAnswers& Answers, const FString& FieldId, const FString& Option);

	/** The question kind for a one-line text answer. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Protokite Feedback Question Kind Text"))
	static FString FeedbackQuestionKindText() { return ProtokitePlaytestFormFieldTypes::Text; }

	/** The question kind for a longer text answer. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Protokite Feedback Question Kind Text Area"))
	static FString FeedbackQuestionKindTextArea() { return ProtokitePlaytestFormFieldTypes::TextArea; }

	/** The question kind for a 1-to-5 rating. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Protokite Feedback Question Kind Rating"))
	static FString FeedbackQuestionKindRating() { return ProtokitePlaytestFormFieldTypes::Rating; }

	/** The question kind for picking one of a list of options. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Protokite Feedback Question Kind Select"))
	static FString FeedbackQuestionKindSelect() { return ProtokitePlaytestFormFieldTypes::Select; }

	/** The question kind for a tickbox. */
	UFUNCTION(BlueprintPure, Category = "Protokite|Playtest", meta = (DisplayName = "Protokite Feedback Question Kind Checkbox"))
	static FString FeedbackQuestionKindCheckbox() { return ProtokitePlaytestFormFieldTypes::Checkbox; }
};
