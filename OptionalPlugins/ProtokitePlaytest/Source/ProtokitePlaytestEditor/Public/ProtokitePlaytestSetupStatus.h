// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "ProtokitePlaytestSettings.h"

/** How much a setup finding matters to a playtest. */
enum class EProtokitePlaytestSetupSeverity : uint8
{
	/** Worth knowing: the playtest waits on something the game has to do. */
	Info,
	/** The playtest runs, but not the way it should, or not against the playtest meant. */
	Warning,
	/** No playtest session can start until this is fixed. */
	StopsPlaytesting,
};

/** Where a finding is fixed. */
enum class EProtokitePlaytestSetupFix : uint8
{
	OpenPlaytestSettings,
	OpenFlockSettings,
};

/** One thing in this project's settings that affects a playtest. */
struct PROTOKITEPLAYTESTEDITOR_API FProtokitePlaytestSetupFinding
{
	/** Stable, so tests and anything that filters findings can name one. */
	FName Id;
	EProtokitePlaytestSetupSeverity Severity = EProtokitePlaytestSetupSeverity::Info;
	FText Title;
	FText Detail;
	EProtokitePlaytestSetupFix Fix = EProtokitePlaytestSetupFix::OpenPlaytestSettings;
};

/** The settings a playtest depends on, read once so the findings can be decided without the editor. */
struct PROTOKITEPLAYTESTEDITOR_API FProtokitePlaytestSetupInput
{
	bool bPlaytestingEnabled = false;
	FString ProtokiteApiUrl;

	/** Whether this build puts the playtest's own consent question to its players before collecting anything. */
	bool bAskThePlayerForPlaytestConsent = true;

	/** The Flock SDK's Game Version: the version's name, which the Flock SDK resolves to the ID it sends. */
	FString FlockGameVersion;
	bool bFlockAnalyticsEnabled = true;
	bool bFlockAnalyticsAutoStartSession = true;
	bool bFlockAnalyticsRequireExplicitConsent = false;

	/** Playtest ID as it is set, and the version it was resolved to; empty when it is not resolved. */
	FString PlaytestId;
	FString PlaytestVersionId;

	/** Whether Playtest ID was resolved with the Flock SDK's API URL and API Key as they are now. */
	bool bPlaytestIdResolvedWithTheseFlockSettings = true;

	/** This project's saved settings, from the playtest plugin's and the Flock SDK's settings pages. */
	static FProtokitePlaytestSetupInput FromProjectSettings();
};

/**
 * Decides what in a project's settings would stop or change a playtest, before anyone presses Play. Pure: no editor,
 * no network. A project with Enable Playtesting off has nothing to hear, because off is the chosen state of every build
 * that is not a playtest build.
 */
class PROTOKITEPLAYTESTEDITOR_API FProtokitePlaytestSetupStatus
{
public:
	/** How Protokite names a playtest's Flock game version: this, then the test's id. */
	static constexpr const TCHAR* PlaytestVersionPrefix = UProtokitePlaytestSettings::PlaytestVersionPrefix;

	/** What is wrong with Playtest ID, whether or not Enable Playtesting is on; unset when it is empty or resolved. */
	static TOptional<FProtokitePlaytestSetupFinding> FindWhatIsWrongWithPlaytestId(const FProtokitePlaytestSetupInput& Input);

	/** Findings for these settings, most serious first. Empty means nothing stands in a playtest's way. */
	static TArray<FProtokitePlaytestSetupFinding> Evaluate(const FProtokitePlaytestSetupInput& Input);
};
