// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Codegen/FlockSchemaSnapshot.h"
#include "Config/FlockConfig.h"

/** How committed generated code stands against the backend right now. */
enum class EFlockCodegenDrift : uint8
{
	/** Same version, same content — the generated code matches the backend. */
	Current,
	/** No manifest on disk: codegen has never run here, or the generated folder was cleaned. */
	NeverGenerated,
	/** The backend cut a new game version since the last sync. */
	VersionChanged,
	/** Same version, but its schemas were edited — the case an id comparison cannot see. */
	ContentChanged,
	/** Another version of the Flock SDK generated it, and what a sync writes can differ between versions. */
	SdkVersionChanged,
	/** Codegen Target was switched since the last sync. */
	TargetChanged,
	/** A generated file or asset is missing, or is not as the last sync wrote it. */
	OutputChanged,
};

/**
 * What a sync recorded about itself: which version it generated for, and a fingerprint of the schema it
 * generated from. Compare says whether what was generated is still current.
 *
 * **Written as JSON on disk, not as a generated header.** Compiled constants cannot serve here: the editor
 * has to answer "is this stale?"
 * *before* the generated module has ever been compiled, and possibly when it does not exist at all. A
 * sidecar file removes that chicken-and-egg entirely. The C++ tier additionally emits a header carrying
 * the same values for code that wants them at runtime; this file stays the source of truth for tooling.
 */
struct FLOCKEDITOR_API FFlockCodegenManifest
{
	FString GameVersionId;
	FString ContentHash;
	FString GeneratedAtUtc;
	FString SdkVersion;

	int32 PlayerTemplateCount = 0;
	int32 GameConfigCount = 0;
	int32 ShopCount = 0;

	/** The Codegen Target it was generated for, by its setting's name. Empty in a manifest written before 1.59.0. */
	FString Target;

	/** Hash of every generated file and asset as the sync left them (HashOutput). Empty in a manifest written before 1.59.0. */
	FString OutputHash;

	/** Warnings the sync gave. One that gave any runs in full the next time, so what they name can be put right and is said again. */
	int32 WarningCount = 0;

	/** Records what a sync of this snapshot produced, stamping the time and the SDK version. */
	static FFlockCodegenManifest FromSnapshot(const FFlockSchemaSnapshot& Snapshot);

	FString ToJson() const;
	static bool TryParse(const FString& Json, FFlockCodegenManifest& OutManifest);

	/** Writes the manifest into a resolved generated root, creating the directory when absent. */
	static bool Write(const FString& GeneratedRoot, const FFlockCodegenManifest& Manifest, FString& OutError);

	/** False when there is no manifest, or it cannot be read — both mean "never generated". */
	static bool TryRead(const FString& GeneratedRoot, FFlockCodegenManifest& OutManifest);

	/** Drift of what was generated against what the backend now reports. */
	static EFlockCodegenDrift Compare(const FFlockCodegenManifest& Stored, const FFlockSchemaSnapshot& Fresh);

	/** Compare, then what was generated: that it is for this target, and still on disk as the sync wrote it. */
	static EFlockCodegenDrift Compare(const FFlockCodegenManifest& Stored, const FFlockSchemaSnapshot& Fresh, EFlockCodegenTarget Target,
		const FString& GeneratedRoot, const FString& ContentPath);

	/**
	 * Hash of what codegen has on disk: the marked assets under ContentPath and the generated files under GeneratedRoot, their
	 * line endings aside. Leaves out the manifest header, whose time of generation changes with every sync.
	 */
	static FString HashOutput(const FString& GeneratedRoot, const FString& ContentPath);

	/** The name Target is written under. */
	static FString NameOf(EFlockCodegenTarget Target);

	/** A sentence naming the drift and what to do about it, for a log line or a toast. */
	static FString Describe(EFlockCodegenDrift Drift, const FFlockCodegenManifest& Stored,
		const FFlockSchemaSnapshot& Fresh);
};
