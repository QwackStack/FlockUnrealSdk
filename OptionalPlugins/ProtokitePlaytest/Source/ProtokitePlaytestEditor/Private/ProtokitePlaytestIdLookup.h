// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"

class FFlockHttpClient;
class UFlockConfig;
class UProtokitePlaytestSettings;

/** What Flock said about a Playtest ID. */
struct FProtokitePlaytestIdAnswer
{
	enum class EResult : uint8
	{
		/** VersionId is the playtest's version. */
		Found,
		/** Flock answered, and this game has no such playtest. */
		NoPlaytest,
		/** Flock could not be asked, so nothing is known about the ID. */
		CouldNotAsk,
	};

	EResult Result = EResult::CouldNotAsk;
	FString VersionId;
	/** Why it was not found, and how to fix it. */
	FString Why;
};

/** Finds the version of the playtest Playtest ID names, through the Flock API, and keeps it in the project's settings. */
class FProtokitePlaytestIdLookup
{
public:
	/**
	 * The ID in what was typed or pasted: the test's ID, its version's ID or its version's name, in any letter case, with
	 * spaces or a line break around it. Empty when it has not the shape of an ID.
	 */
	static FString FindIdIn(const FString& Typed);

	/** Asks Flock for the playtest: as the test's ID, then as its version's ID. OnAnswer runs once. */
	static void Find(const TSharedRef<FFlockHttpClient>& Client, const FString& ApiUrl, const FString& ApiKey, const FString& Typed,
		TFunction<void(const FProtokitePlaytestIdAnswer&)> OnAnswer);

	/** Which game on which server a Flock API URL and API Key reach. A fingerprint, so the key is not written a second time. */
	static FString MakeFlockSettingsFingerprint(const UFlockConfig& Flock);

	/** Whether Playtest ID is set and has no version found with these Flock SDK settings. */
	static bool NeedsResolving(const UProtokitePlaytestSettings& Playtest, const UFlockConfig& Flock);

	/**
	 * Keeps an answer about AskedFor. An answer about settings that have changed since is dropped; no playtest forgets what
	 * was found before; and an answer that says nothing about the ID leaves it as it was. True when the settings changed.
	 */
	static bool Apply(UProtokitePlaytestSettings& Playtest, const UFlockConfig& Flock, const FString& AskedFor,
		const FString& AskedWithFlockSettings, const FProtokitePlaytestIdAnswer& Answer);

	/** Finds the playtest this project's Playtest ID names, saves it in DefaultGame.ini and says what Flock found. */
	static void ResolveTheProjects();
};
