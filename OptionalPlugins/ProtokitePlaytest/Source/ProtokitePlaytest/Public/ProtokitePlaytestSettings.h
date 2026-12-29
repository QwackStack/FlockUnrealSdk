// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "InputCoreTypes.h"
#include "Engine/DeveloperSettings.h"
#include "ProtokitePlaytestSettings.generated.h"

class UTexture2D;

/** Where the session timer sits on the screen, a short way in from the edge. */
UENUM()
enum class EProtokitePlaytestSessionTimerPosition : uint8
{
	TopLeft UMETA(DisplayName = "Top Left"),
	TopCenter UMETA(DisplayName = "Top Center"),
	TopRight UMETA(DisplayName = "Top Right"),
	BottomLeft UMETA(DisplayName = "Bottom Left"),
	BottomCenter UMETA(DisplayName = "Bottom Center"),
	BottomRight UMETA(DisplayName = "Bottom Right"),
};

/** How big the session timer's digits are drawn. */
UENUM()
enum class EProtokitePlaytestSessionTimerSize : uint8
{
	Small,
	Medium,
	Large,
};

/** The languages the plugin's own texts are written in. */
UENUM(BlueprintType)
enum class EProtokitePlaytestTextLanguage : uint8
{
	English,
	Arabic,
};

/**
 * Protokite Playtest settings for this project.
 *
 * Playtesting does nothing until Enable Playtesting is turned on and Protokite API URL is set. Values are
 * saved to the project's DefaultGame.ini and read at runtime.
 */
UCLASS(Config = Game, DefaultConfig, BlueprintType, meta = (DisplayName = "Protokite Playtest Settings"))
class PROTOKITEPLAYTEST_API UProtokitePlaytestSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	/** Groups this panel under Project Settings > Plugins, next to the Flock SDK's own. */
	virtual FName GetCategoryName() const override { return FName(TEXT("Plugins")); }

	/**
	 * Collect playtest data in this build.
	 *
	 * Off by default, and it has to stay that way: playtest data can include screen recordings and what
	 * players write in a feedback form, so a build only collects it when someone turned this on.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting", meta = (DisplayName = "Enable Playtesting"))
	bool bPlaytestingEnabled = false;

	/** The Protokite API a project reports to until its settings say otherwise: production. */
	static constexpr const TCHAR* DefaultProtokiteApiUrl = TEXT("https://api-protokite.qwacks.com");

	/**
	 * Base URL of the Protokite API. Filled in with production, so a studio only changes it to point at a local stack
	 * such as http://localhost:8020. Must start with http:// or https:// and contain no spaces or line breaks.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting", meta = (DisplayName = "Protokite API URL"))
	FString ProtokiteApiUrl = DefaultProtokiteApiUrl;

	/**
	 * The playtest this build joins: paste the ID from the playtest's page in Protokite, the test's own ID or the version ID
	 * its SDK block shows. The editor finds the playtest's version through Flock when this, or the Flock SDK's API URL or API
	 * Key, changes. Only the playtest's requests to Protokite carry that version: the Flock SDK keeps its own Game Version,
	 * and everything set up under it.
	 *
	 * Empty, the default, a build joins the game's newest playtest, whichever is newest when it starts; or, when the Flock
	 * SDK's Game Version is a playtest's own name, pt-<test id>, that one.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting", meta = (DisplayName = "Playtest ID"))
	FString PlaytestId;

	/** The version Playtest ID was resolved to. The editor writes it when Flock finds the playtest, and a build sends it only while Playtest ID reads as it did then. */
	UPROPERTY(Config, VisibleAnywhere, Category = "Playtesting", meta = (DisplayName = "Playtest Version ID"))
	FString ResolvedPlaytestVersionId;

	/** The Playtest ID that version was resolved for: one typed since has not been resolved. */
	UPROPERTY(Config)
	FString ResolvedFromPlaytestId;

	/** A fingerprint of the Flock SDK's API URL and API Key it was resolved with: another game or server has other versions. */
	UPROPERTY(Config)
	FString ResolvedWithFlockSettings;

	/** How Protokite names a playtest's Flock game version: this, letter for letter, then the test's ID. */
	static constexpr const TCHAR* PlaytestVersionPrefix = TEXT("pt-");

	/** Whether a Game Version name is one Protokite gives a playtest. */
	static bool IsAPlaytestVersionName(const FString& GameVersion);

	/** Whether Playtest ID chooses the playtest. */
	bool ChoosesAPlaytest() const { return !PlaytestId.TrimStartAndEnd().IsEmpty(); }

	/** The version of the playtest Playtest ID chooses; empty when none is chosen, or it is not resolved. */
	FString GetPlaytestVersionId() const;

	/**
	 * Start the launch's Protokite session, and its screen recording when the playtest records video, by themselves.
	 *
	 * On by default. Off, nothing starts until the game calls Start Playtest Session and Start Video Recording, for a game
	 * that records only part of its play (one match, one level). Either way the game may end a session and start another.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting", meta = (DisplayName = "Start Session And Recording Automatically"))
	bool bStartSessionAndRecordingAutomatically = true;

	/**
	 * How many minutes a launch's session lasts, for an event or a booth where each player gets a turn. 0, the default, is
	 * no limit, and so is a value that is not a finite number.
	 *
	 * The time starts once this build's playtest is loaded and the player has answered the consent question, whatever the
	 * answer (with Start Session Timer Automatically off, not before the game calls StartSessionTimer), and runs in real
	 * time: a paused or slowed game and a change of level do not stop it. When it is up, once a launch, the feedback form opens if the playtest published one. When the form closes, sent or not, the session ends
	 * (its recording is uploaded first) and a screen saying so stays over the paused game until the game is closed.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting", meta = (DisplayName = "Session Length (Minutes)", ClampMin = "0"))
	float SessionLengthMinutes = 0.f;

	/** Off, Session Length is not counted until the game calls Start Session Timer, and never before the player has answered. */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting", meta = (DisplayName = "Start Session Timer Automatically"))
	bool bStartSessionTimerAutomatically = true;

	/** Show the player the time left of Session Length, as minutes and seconds, while it counts down. */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting", meta = (DisplayName = "Show Session Timer"))
	bool bShowSessionTimer = true;

	/** Where the session timer sits, a short way in from the edge of the screen. */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting", meta = (DisplayName = "Session Timer Position", EditCondition = "bShowSessionTimer"))
	EProtokitePlaytestSessionTimerPosition SessionTimerPosition = EProtokitePlaytestSessionTimerPosition::TopCenter;

	/** How big the session timer's digits are; Medium is about the size of the feedback form's title. */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting", meta = (DisplayName = "Session Timer Size", EditCondition = "bShowSessionTimer"))
	EProtokitePlaytestSessionTimerSize SessionTimerSize = EProtokitePlaytestSessionTimerSize::Medium;

	/** How solid the session timer is drawn, from 0.2 (faint, to show more of the game) to 1 (solid). */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting",
		meta = (DisplayName = "Session Timer Opacity", ClampMin = "0.2", ClampMax = "1", UIMin = "0.2", UIMax = "1", EditCondition = "bShowSessionTimer"))
	float SessionTimerOpacity = 1.f;

	/** A key the player presses to hide and show the session timer until the game is closed; none by default. */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting", meta = (DisplayName = "Session Timer Hide Key", EditCondition = "bShowSessionTimer"))
	FKey SessionTimerHideKey;

	/**
	 * The language the plugin's own texts start in at each launch: the consent question and its pop-up, the feedback
	 * form's own labels and the session-ended screen. English by default. It is yours to pick: it does not follow the
	 * language of the player's machine or of the game. The form has a switch to the other language; the player's choice
	 * holds for the form and the session-ended screen until the game is closed, and is never saved.
	 *
	 * With Arabic the panels are laid out right to left. A form's title, its questions and their options are drawn as
	 * they were written on Protokite, in whichever language that was.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Playtesting", meta = (DisplayName = "Text Language"))
	EProtokitePlaytestTextLanguage TextLanguage = EProtokitePlaytestTextLanguage::English;

	/**
	 * Ask the player what this playtest may collect, and collect nothing until they answer.
	 *
	 * On by default. The question is the playtest's own and says so: it is asked once this build's playtest is loaded,
	 * in wording that keeps it apart from any privacy or analytics choice the game asks about, and the answer -- yes (the
	 * screen and play data) or not now (nothing) -- is kept on the player's machine and used by every later
	 * launch, unless the next setting asks on every one. Choosing nothing leaves the build behaving exactly as one with Enable Playtesting off.
	 *
	 * Turn it off only where the players have already been asked another way, for an internal test the team is running
	 * on its own machines, or for an automated run with nobody there to answer; the build then collects everything the
	 * playtest turns on, and says so in what each session sends.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Player Consent", meta = (DisplayName = "Ask The Player For Playtest Consent"))
	bool bAskThePlayerForPlaytestConsent = true;

	/**
	 * Ask the consent question on every launch, for an event or a booth where each launch is another player's.
	 *
	 * Off by default. On, the answer kept on the machine is not read when the game starts, so every launch's player is
	 * asked, and their answer holds until the game is closed and is not saved. It changes nothing while Ask The Player For Playtest Consent
	 * is off.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Player Consent",
		meta = (DisplayName = "Ask For Playtest Consent On Every Launch", EditCondition = "bAskThePlayerForPlaytestConsent"))
	bool bAskForPlaytestConsentOnEveryLaunch = false;

	/**
	 * The widest the recorded video is, in pixels. The video keeps the shape of the game's screen and fits inside
	 * Video Width by Video Height; a smaller window is recorded at its own size.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Video Recording", meta = (DisplayName = "Video Width", ClampMin = "16", ClampMax = "3840"))
	int32 VideoWidth = 1280;

	/** The tallest the recorded video is, in pixels. See Video Width. */
	UPROPERTY(Config, EditAnywhere, Category = "Video Recording", meta = (DisplayName = "Video Height", ClampMin = "16", ClampMax = "2160"))
	int32 VideoHeight = 720;

	/** How many frames each second of video holds. A game running slower than this records every frame it draws. */
	UPROPERTY(Config, EditAnywhere, Category = "Video Recording", meta = (DisplayName = "Video Frames Per Second", ClampMin = "1", ClampMax = "60"))
	int32 VideoFramesPerSecond = 30;

	/** How many kilobits each second of video aims for. 2000 is about 0.9 GB an hour. */
	UPROPERTY(Config, EditAnywhere, Category = "Video Recording", meta = (DisplayName = "Video Bitrate (kbps)", ClampMin = "100", ClampMax = "50000"))
	int32 VideoBitrateKbps = 2000;

	/** A recording stops for good once it holds this many minutes of play. The playtest carries on without video. */
	UPROPERTY(Config, EditAnywhere, Category = "Video Recording", meta = (DisplayName = "Recording Length Limit (Minutes)", ClampMin = "0.1"))
	float MaxRecordingMinutes = 60.f;

	/**
	 * A recording stops for good before its file would grow past this many megabytes. The playtest carries on without
	 * video. Whichever limit is reached first ends the recording.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Video Recording", meta = (DisplayName = "Recording Size Limit (MB)", ClampMin = "1"))
	int32 MaxRecordingSizeMb = 1536;

	/**
	 * How many megabytes the recordings in Saved/ProtokitePlaytest/Recordings may take together. A playtest recording that has
	 * not been uploaded is kept there, and so is a test video. Before a recording starts, the oldest recordings of games
	 * that are no longer running are deleted until it fits. When even that leaves less room than Recording Size Limit, the
	 * recording is cut shorter; with less than 1 MB left, none starts.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Video Recording", meta = (DisplayName = "Recordings Disk Budget (MB)", ClampMin = "1"))
	int32 RecordingsDiskBudgetMb = 4096;

	/**
	 * The key that opens the playtest's feedback form. Set it to none to leave opening the form entirely to the game,
	 * which calls Open Feedback Form itself -- from a pause menu, say.
	 *
	 * The key does nothing when the playtest has published no form: there would be nothing to show.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Feedback Form", meta = (DisplayName = "Feedback Form Key"))
	FKey FeedbackFormKey = EKeys::F9;

	/**
	 * Whether the game pauses while the form is open.
	 *
	 * Off by default, because a paused game is the wrong thing for a playtest built around what a player was doing:
	 * pausing a multiplayer match does nothing, and pausing a single-player one loses whatever the player was about to
	 * describe. A game that wants it can turn it on.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Feedback Form", meta = (DisplayName = "Pause The Game While The Form Is Open"))
	bool bPauseWhileFeedbackFormIsOpen = false;

	/** The height a feedback form logo is drawn at when the settings say nothing else, and the range it is kept to. */
	static constexpr float DefaultFeedbackFormLogoHeight = 40.f;
	static constexpr float ShortestFeedbackFormLogoHeight = 16.f;
	static constexpr float TallestFeedbackFormLogoHeight = 96.f;

	/** The height the footer logo is drawn at when the settings say nothing else, and the range it is kept to. */
	static constexpr float DefaultFeedbackFormFooterLogoHeight = 22.f;
	static constexpr float ShortestFeedbackFormFooterLogoHeight = 12.f;
	static constexpr float TallestFeedbackFormFooterLogoHeight = 48.f;

	/**
	 * Empty by default. Your own images (a studio's, an event's or its sponsors'), drawn left to right in a row above the
	 * feedback form's title, on one row: when they do not all fit, all are drawn smaller together, each in its own shape.
	 * Import each with Padding and Resizing set to None, or it is stretched to a power of two and drawn soft, or padded
	 * and drawn squeezed above a band of padding; and with mipmaps, so it stays smooth drawn smaller: Mip Gen Settings
	 * anything but NoMipmaps, and not FromTextureGroup when the Texture Group is UI. Images with transparent backgrounds
	 * suit the form's dark panel. The images listed here are packaged with the game.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Feedback Form", meta = (DisplayName = "Feedback Form Logos"))
	TArray<TSoftObjectPtr<UTexture2D>> FeedbackFormLogos;

	/** How tall each logo on the form is drawn, at the same scale as the rest of the form; each keeps its image's shape. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Feedback Form",
		meta = (DisplayName = "Feedback Form Logo Height", ClampMin = "16", ClampMax = "96", UIMin = "16", UIMax = "96"))
	float FeedbackFormLogoHeight = DefaultFeedbackFormLogoHeight;

	/**
	 * Empty by default, when the form shows Powered by Qwacks there. One small image of your own, drawn instead at the
	 * feedback form's bottom left, on the row of Close and Send; on a narrow form it is drawn smaller, never the
	 * buttons. There is no setting to hide the mark: your own image replaces it. Import it like the logos above.
	 */
	UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Feedback Form", meta = (DisplayName = "Feedback Form Footer Logo"))
	TSoftObjectPtr<UTexture2D> FeedbackFormFooterLogo;

	/** How tall the footer logo is drawn, at the same scale as the rest of the form; it keeps its image's shape. */
	UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "Feedback Form",
		meta = (DisplayName = "Feedback Form Footer Logo Height", ClampMin = "12", ClampMax = "48", UIMin = "12", UIMax = "48"))
	float FeedbackFormFooterLogoHeight = DefaultFeedbackFormFooterLogoHeight;
};
