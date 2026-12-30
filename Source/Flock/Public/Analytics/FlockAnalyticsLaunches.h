// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"

class FFlockLaunchFolder;
class IFileHandle;

/** Where a launch that has ended kept its crash marker and its live-session record. */
struct FLOCK_API FFlockEndedLaunchRecords
{
	FString SessionStatePath;
	FString TerminationMarkerPath;
	/** A queued entry could not be moved out: once its records are reported the launch keeps its folder for a later launch. */
	bool bQueuedEntriesLeftBehind = false;
};

/**
 * The analytics files of each launch of the game, in a folder of that launch's own:
 * `<analytics folder>/games/<game key>/launches/<UTC time>-<8 hex>/` holds its crash marker, its live-session record and its three
 * queues. Each game's launches are kept apart (the game key names the backend and the API key), so a project whose game changes
 * never sends the old game's unsent analytics to the new game's backend. Builds before 1.33.0 kept every game's launches in
 * `<analytics folder>/launches/`: the first game to start takes those over with its own.
 *
 * Two processes of one game share every folder under the project (two game clients on one machine, Play In Editor beside a
 * standalone game), so no launch may read another's files as left over while that launch still runs. Each launch holds its
 * folder's lock (FFlockLaunchFolder) for as long as this object lives, which is as long as the analytics provider that owns
 * it. When a launch starts, it takes over every launch whose lock it can claim: their queued entries move into this launch's
 * queues at once, and their crash markers and live-session records wait for the analytics provider, which reports each once
 * and then deletes that launch's folder (DeleteEndedLaunch). Files a build before 1.16.0 kept straight in the analytics folder
 * are taken over the same way, once, under a lock of their own; a game of such a build still running at that moment is not
 * told apart from one that ended.
 *
 * The consent decision and the coverage notice stay in the analytics folder: they belong to the install, not to a launch.
 * Game thread only.
 */
class FLOCK_API FFlockAnalyticsLaunches
{
public:
	static constexpr const TCHAR* LaunchesFolderName = TEXT("launches");
	static constexpr const TCHAR* GamesFolderName = TEXT("games");
	static constexpr const TCHAR* SessionStateFileName = TEXT("session_state.json");
	static constexpr const TCHAR* TerminationMarkerFileName = TEXT("termination_marker.json");
	static constexpr const TCHAR* LogEventsQueueName = TEXT("log_events");
	static constexpr const TCHAR* SessionEndsQueueName = TEXT("session_ends");
	static constexpr const TCHAR* AnalyticsEventsQueueName = TEXT("analytics_events");
	/** Held while the files a build before 1.16.0 kept straight in the analytics folder are taken over. */
	static constexpr const TCHAR* EarlierBuildFilesLockName = TEXT("earlier-build-files.lock");

	/**
	 * Makes this launch's folder among its game's under AnalyticsFolder, holds its lock, and takes over every launch of the game
	 * that has ended, the launches an earlier build kept for every game, and the files of a still earlier build. When the lock
	 * cannot be taken, this launch has no folder (GetFolder is empty), keeps nothing on disk and takes over nothing: a folder with
	 * no lock would never be taken over or deleted by a later launch.
	 */
	static TSharedRef<FFlockAnalyticsLaunches> Start(const FString& AnalyticsFolder, const FString& GameKey);

	/** `<ProjectSavedDir>/Flock/analytics`, as a full path. */
	static FString DefaultFolder();

	/** Where one game's launches are kept, as a full path. */
	static FString LaunchesFolderOf(const FString& AnalyticsFolder, const FString& GameKey);

	/** Where builds before 1.33.0 kept the launches of every game, as a full path. */
	static FString EveryGamesLaunchesFolder(const FString& AnalyticsFolder);

	/** Every launch folder under AnalyticsFolder, of every game and of builds before 1.33.0, in name order. */
	static TArray<FString> FindLaunchFoldersOfEveryGame(const FString& AnalyticsFolder);

	~FFlockAnalyticsLaunches();

	/** False when this launch's lock could not be taken; nothing was taken over then, and nothing is kept on disk. */
	bool IsHoldingItsFolder() const;

	/** This launch's folder, empty when it holds none. The event queues are its subfolders. */
	FString GetFolder() const;
	FString GetSessionStatePath() const;
	FString GetTerminationMarkerPath() const;

	/**
	 * A function that deletes these entries' files from one of this launch's queues, for any thread: what the server has taken must
	 * leave the disk even when no frame comes, or the launch that takes this one over sends it again. The queue itself is not told.
	 */
	TFunction<void()> DeletesFilesOf(const TCHAR* QueueName, const TArray<FString>& Handles) const;

	/** The records of every launch Start took over, oldest first. */
	const TArray<FFlockEndedLaunchRecords>& GetEndedLaunchRecords() const { return EndedRecords; }

	/**
	 * Deletes the launch at Index in GetEndedLaunchRecords, once its records are reported. A launch with queued entries left
	 * behind keeps its folder, its lock file and those entries for a later launch, and loses only its reported records.
	 */
	void DeleteEndedLaunch(int32 Index);

	/** Lets go of every launch taken over and not deleted, so a later launch finds what it kept. Forgets the records. */
	void LetGoOfEndedLaunches();

	/**
	 * Deletes everything ended launches of this game still have on disk, without reporting it: those Start took over, those let go
	 * of since, and what earlier builds kept for every game. A launch still running keeps its files, and so does another game's.
	 */
	void DeleteWhatEndedLaunchesLeft();

	/** Lets go of this launch's lock while everything else stays, the way a launch that crashed looks to the next one. */
	void StopHoldingItsFolderForTesting();

	/** While set, a queued entry it answers true for (by file name) is left where it is, as a failed move leaves it. */
	static void SetEntryMoveFailsForTesting(TFunction<bool(const FString& EntryFileName)> InEntryMoveFails);

private:
	FFlockAnalyticsLaunches(const FString& InAnalyticsFolder, const FString& GameKey);

	/** Moves every queued entry in FromFolder's queues into this launch's queues. False when one could not be moved. */
	bool TakeOverQueues(const FString& FromFolder);

	/** Takes over every launch in LaunchesFolder whose lock can be claimed. */
	void TakeOverEndedLaunches(const FString& LaunchesFolder);

	void TakeOverEarlierBuildFiles();

	/** Holds the lock over the files a build before 1.16.0 left straight in the analytics folder. False when there are none, or another launch has it. */
	bool ClaimEarlierBuildFiles();
	void DeleteEarlierBuildFiles() const;

	FString AnalyticsFolder;
	/** Where this game's launches are kept. */
	FString GameLaunchesFolder;
	/** This launch's folder, held or not. */
	FString Folder;
	TSharedPtr<FFlockLaunchFolder> ThisLaunch;
	/** Parallel to EndedRecords. Empty at the earlier build's index, whose lock is EarlierBuildFilesLock. */
	TArray<TSharedPtr<FFlockLaunchFolder>> EndedLaunches;
	TArray<FFlockEndedLaunchRecords> EndedRecords;
	TUniquePtr<IFileHandle> EarlierBuildFilesLock;
	int32 EarlierBuildFilesIndex = INDEX_NONE;
};
