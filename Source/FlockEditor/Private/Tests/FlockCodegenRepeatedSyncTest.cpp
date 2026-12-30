// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Codegen/FlockCodegenManifest.h"
#include "Codegen/FlockCodegenPaths.h"
#include "Codegen/FlockCodegenRunner.h"
#include "Codegen/FlockCppTypeEmitter.h"
#include "Codegen/FlockEnumEmitter.h"
#include "Codegen/FlockGeneratedFiles.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Tests/Support/FlockCodegenTestContent.h"
#include "Tests/Support/FlockTestSpelling.h"
#include "UObject/Package.h"

/** What a second sync does to what the first one wrote. */
namespace FlockCodegenRepeatedSyncTestHelpers
{
	using namespace FlockCodegenTestContent;

	/** A throwaway project on one target: its content folder and its generated code. */
	struct FProject
	{
		const FCodegenTargetForThisTest Target;
		const FScratchContentFolder Content;
		const FString Folder;
		const FString ProjectFile;
		const FString CodeRoot;

		explicit FProject(EFlockCodegenTarget InTarget)
			: Target(InTarget)
			, Content(TEXT("FlockRepeatedSync"))
			, Folder(FPaths::Combine(FPaths::ProjectSavedDir(), Content.MountRoot.RightChop(1) + TEXT("_Project")))
			, ProjectFile(MakeScratchCppProject(Folder))
			, CodeRoot(FPaths::Combine(Folder, TEXT("Source"), TEXT("FlockGenerated")))
		{
		}

		~FProject() { IFileManager::Get().DeleteDirectory(*Folder, /*RequireExists*/ false, /*Tree*/ true); }

		FFlockCodegenRunner::FRunResult Sync(const FFlockSchemaSnapshot& Snapshot) const
		{
			return FFlockCodegenRunner::EmitAll(Snapshot, Content.Root, CodeRoot, ProjectFile);
		}

		/** Every file a sync wrote, with when it was written and what is in it. */
		TMap<FString, FString> Files() const
		{
			TMap<FString, FString> Found;
			for (const FString& Root : { Content.DiskFolder, CodeRoot })
			{
				TArray<FString> Paths;
				IFileManager::Get().FindFilesRecursive(Paths, *Root, TEXT("*"), /*Files*/ true, /*Dirs*/ false);
				for (const FString& Path : Paths)
				{
					Found.Add(FPaths::ConvertRelativePathToFull(Path), LexToString(FMD5Hash::HashFile(*Path))
						+ TEXT(" ") + IFileManager::Get().GetTimeStamp(*Path).ToIso8601());
				}
			}
			return Found;
		}
	};

	inline FFlockSchemaSnapshot At(FFlockSchemaSnapshot Snapshot, int32 Hour)
	{
		Snapshot.FetchedAtUtc = FDateTime(2026, 12, 29, Hour);
		return Snapshot;
	}

	inline const TCHAR* Name(EFlockCodegenTarget Target) { return Target == EFlockCodegenTarget::Cpp ? TEXT("C++") : TEXT("Blueprint"); }
}

using namespace FlockCodegenRepeatedSyncTestHelpers;

// ── A game version with nothing in it is a wrong version, never a reason to delete what the last sync made ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSyncRefusesAnEmptyVersionTest, "Flock.Editor.CodegenRunner.AnEmptyGameVersionLeavesTheLastSyncAlone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSyncRefusesAnEmptyVersionTest::RunTest(const FString& Parameters)
{
	for (const EFlockCodegenTarget Target : { EFlockCodegenTarget::Cpp, EFlockCodegenTarget::Blueprint })
	{
		const FProject Project(Target);
		if (!TestTrue(FString::Printf(TEXT("%s: the first sync succeeds"), Name(Target)), Project.Sync(EverythingSnapshot()).bSucceeded))
		{
			continue;
		}
		const TMap<FString, FString> Before = Project.Files();
		TestTrue(FString::Printf(TEXT("%s: it wrote files"), Name(Target)), Before.Num() > 5);

		FFlockSchemaSnapshot Empty;
		Empty.GameVersionId = TEXT("ver-wrong");
		const FFlockCodegenRunner::FRunResult Refused = Project.Sync(Empty);
		TestFalse(FString::Printf(TEXT("%s: an empty version is refused"), Name(Target)), Refused.bSucceeded);
		TestTrue(FString::Printf(TEXT("%s: naming the version and what to check (%s)"), Name(Target), *Refused.Error),
			Refused.Error.Contains(TEXT("ver-wrong")) && Refused.Error.Contains(TEXT("Game Version")));
		TestTrue(FString::Printf(TEXT("%s: every file is as it was"), Name(Target)), Project.Files().OrderIndependentCompareEqual(Before));
	}
	return true;
}

// ── Nothing changed, nothing written: no asset re-saved, no header touched, nothing for source control or a rebuild ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSyncWritesNothingWhenCurrentTest, "Flock.Editor.CodegenRunner.ASecondSyncOfTheSameSchemasWritesNothing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSyncWritesNothingWhenCurrentTest::RunTest(const FString& Parameters)
{
	for (const EFlockCodegenTarget Target : { EFlockCodegenTarget::Cpp, EFlockCodegenTarget::Blueprint })
	{
		const FProject Project(Target);
		const FFlockCodegenRunner::FRunResult First = Project.Sync(At(EverythingSnapshot(), 9));
		TestTrue(FString::Printf(TEXT("%s: the first sync succeeds (%s)"), Name(Target), *First.Error), First.bSucceeded);
		TestEqual(FString::Printf(TEXT("%s: with no warning (%s)"), Name(Target), *FString::Join(First.Warnings, TEXT(" | "))), First.Warnings.Num(), 0);
		const TMap<FString, FString> Before = Project.Files();

		const FFlockCodegenRunner::FRunResult Again = Project.Sync(At(EverythingSnapshot(), 10));
		TestTrue(FString::Printf(TEXT("%s: the second succeeds too"), Name(Target)), Again.bSucceeded);
		TestTrue(FString::Printf(TEXT("%s: and says there was nothing to do (%s)"), Name(Target), *Again.Describe()), Again.Describe().Contains(TEXT("up to date")));
		const TMap<FString, FString> After = Project.Files();
		for (const TPair<FString, FString>& File : Before)
		{
			TestEqualSensitive(FString::Printf(TEXT("%s: %s is untouched"), Name(Target), *FPaths::GetCleanFilename(File.Key)), After.FindRef(File.Key), File.Value);
		}

		// Counter-cases: a changed schema is written, and so is a generated file someone deleted.
		FFlockSchemaSnapshot Changed = At(EverythingSnapshot(), 11);
		Changed.GameConfigs[0].SchemaJson = TEXT("[{\"type\":\"int\",\"field_name\":\"move_speed\"},{\"type\":\"int\",\"field_name\":\"jump_height\"}]");
		TestFalse(FString::Printf(TEXT("%s: a changed schema is generated"), Name(Target)), Project.Sync(Changed).Describe().Contains(TEXT("up to date")));
		const FString Deleted = Target == EFlockCodegenTarget::Cpp ? FPaths::Combine(Project.CodeRoot, TEXT("Public"), TEXT("FGameplayConfig.h"))
			: FPaths::Combine(Project.Content.DiskFolder, TEXT("Generated"), TEXT("GameplayConfig.uasset"));
		if (TestTrue(FString::Printf(TEXT("%s: the config's file is there to delete"), Name(Target)), IFileManager::Get().Delete(*Deleted)))
		{
			Project.Sync(Changed);
			TestTrue(FString::Printf(TEXT("%s: a deleted file comes back"), Name(Target)), IFileManager::Get().FileExists(*Deleted));
		}
		if (Target == EFlockCodegenTarget::Cpp)
		{
			const FString Header = FPaths::Combine(Project.CodeRoot, TEXT("Public"), TEXT("FlockGeneratedManifest.h"));
			if (TestTrue(TEXT("the manifest's header is there to delete"), IFileManager::Get().Delete(*Header)))
			{
				Project.Sync(Changed);
				TestTrue(TEXT("a deleted manifest header comes back"), IFileManager::Get().FileExists(*Header));
			}
			// One letter that is not Latin for another.
			const FString Edited = FPaths::Combine(Project.CodeRoot, TEXT("Public"), TEXT("FGameplayConfig.h"));
			FString Text;
			FFileHelper::LoadFileToString(Text, *Edited);
			const auto HashWith = [&](const TCHAR Letter)
			{
				FFileHelper::SaveStringToFile(Text + TEXT("// ") + FString::Chr(Letter) + TEXT("\n"), *Edited, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
				return FFlockCodegenManifest::HashOutput(Project.CodeRoot, Project.Content.Root);
			};
			TestNotEqual(TEXT("an edit of one Arabic letter is seen"), HashWith(TCHAR(0x0628)), HashWith(TCHAR(0x062A)));
		}
	}
	return true;
}

// ── A game's own struct under a name codegen wants stays the game's, of the same kind or not ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSyncLeavesAGamesStructAloneTest, "Flock.Editor.CodegenRunner.SyncLeavesAGamesAssetOfTheSameKindAlone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSyncLeavesAGamesStructAloneTest::RunTest(const FString& Parameters)
{
	const FProject Project(EFlockCodegenTarget::Blueprint);
	const FString TheGames = Project.Content.Root + TEXT("/GameplayConfig");
	if (!TestTrue(TEXT("the game's struct was made"), PlantGameStruct(TheGames)))
	{
		return false;
	}
	const TMap<FString, FString> Before = Project.Files();
	const FFlockCodegenRunner::FRunResult Synced = Project.Sync(EverythingSnapshot());
	const TMap<FString, FString> After = Project.Files();
	for (const TPair<FString, FString>& File : Before)
	{
		if (File.Key.EndsWith(TEXT(".uasset")))
		{
			TestEqualSensitive(TEXT("the game's file is untouched"), After.FindRef(File.Key), File.Value);
		}
	}
	TestTrue(FString::Printf(TEXT("a warning names it and the fix (%s)"), *FString::Join(Synced.Warnings, TEXT(" | "))), Synced.Warnings.ContainsByPredicate(
		[&TheGames](const FString& Warning) { return Warning.Contains(TheGames) && Warning.Contains(TEXT("folder of its own")); }));
	TestTrue(TEXT("the rest is generated"), Synced.bSucceeded && Synced.StructCount == 2);

	// Moved out of the way, it is generated, though neither the schemas nor the SDK changed.
	UPackage* Package = FindPackage(nullptr, *TheGames);
	UObject* Moved = Package ? FindObjectFast<UObject>(Package, TEXT("GameplayConfig")) : nullptr;
	if (!TestNotNull(TEXT("the game's struct is loaded"), Moved))
	{
		return false;
	}
	Moved->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
	IFileManager::Get().Delete(*FPaths::Combine(Project.Content.DiskFolder, TEXT("Generated"), TEXT("GameplayConfig.uasset")));
	const FFlockCodegenRunner::FRunResult Again = Project.Sync(EverythingSnapshot());
	TestEqual(FString::Printf(TEXT("then every struct is generated (%s)"), *FString::Join(Again.Warnings, TEXT(" | "))), Again.StructCount, 3);
	return true;
}

// ── The editor's undo history remembers what a sync edited; that must not stop Clean from deleting it ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCleanAfterTwoSyncsTest, "Flock.Editor.CodegenRunner.CleanAfterTwoSyncsDeletesEverything",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockCleanAfterTwoSyncsTest::RunTest(const FString& Parameters)
{
	const FProject Project(EFlockCodegenTarget::Blueprint);
	Project.Sync(EverythingSnapshot());
	FFlockSchemaSnapshot Changed = EverythingSnapshot();
	Changed.GameConfigs[0].SchemaJson = TEXT("[{\"type\":\"int\",\"field_name\":\"move_speed\"},{\"type\":\"int\",\"field_name\":\"jump_height\"}]");
	TestTrue(TEXT("the second sync succeeds"), Project.Sync(Changed).bSucceeded);
	const int32 Made = AssetsUnder(Project.Content.Root).Num();
	TestTrue(TEXT("there is something to clean"), Made > 5);
	TestEqual(TEXT("all of it is deleted"), FFlockCodegenRunner::CleanAt(Project.Content.Root, Project.CodeRoot, /*bShowConfirmation*/ false).AssetsDeleted, Made);
	TestEqual(TEXT("and nothing is left"), AssetsUnder(Project.Content.Root).Num(), 0);
	return true;
}

// ── Generated code from another SDK version may differ, so it reads as out of date ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockManifestSdkVersionDriftTest, "Flock.Editor.CodegenManifest.AnotherSdkVersionIsDrift",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockManifestSdkVersionDriftTest::RunTest(const FString& Parameters)
{
	const FFlockSchemaSnapshot Fresh = EverythingSnapshot();
	FFlockCodegenManifest Stored = FFlockCodegenManifest::FromSnapshot(Fresh);
	TestTrue(TEXT("this version's is current"), FFlockCodegenManifest::Compare(Stored, Fresh) == EFlockCodegenDrift::Current);
	Stored.SdkVersion = TEXT("1.40.0");
	const EFlockCodegenDrift Drift = FFlockCodegenManifest::Compare(Stored, Fresh);
	TestTrue(TEXT("an older version's is not"), Drift != EFlockCodegenDrift::Current);
	TestTrue(TEXT("and the message names it"), FFlockCodegenManifest::Describe(Drift, Stored, Fresh).Contains(TEXT("1.40.0")));
	return true;
}

// ── What one Codegen Target generated is not what the other needs ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockManifestTargetDriftTest, "Flock.Editor.CodegenManifest.AnotherCodegenTargetIsDrift",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockManifestTargetDriftTest::RunTest(const FString& Parameters)
{
	const FProject Project(EFlockCodegenTarget::Cpp);
	const FFlockSchemaSnapshot Fresh = EverythingSnapshot();
	Project.Sync(Fresh);
	FFlockCodegenManifest Stored;
	TestTrue(TEXT("the sync left a manifest"), FFlockCodegenManifest::TryRead(Project.CodeRoot, Stored));
	const auto DriftFor = [&](EFlockCodegenTarget Target)
	{
		return FFlockCodegenManifest::Compare(Stored, Fresh, Target, Project.CodeRoot, Project.Content.Root);
	};
	TestTrue(TEXT("its own target's is current"), DriftFor(EFlockCodegenTarget::Cpp) == EFlockCodegenDrift::Current);
	TestTrue(TEXT("the other target's is not"), DriftFor(EFlockCodegenTarget::Blueprint) == EFlockCodegenDrift::TargetChanged);
	return true;
}

// ── An SDK before 1.38.2 marked nothing it generated: the first sync after it replaces that, and no later one does ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSyncAfterAnUnmarkingSdkTest, "Flock.Editor.CodegenRunner.WhatAnSdkBeforeMarksGeneratedIsReplaced",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSyncAfterAnUnmarkingSdkTest::RunTest(const FString& Parameters)
{
	for (const TPair<FString, int32>& Case : { TPair<FString, int32>(TEXT("1.38.1"), 3), TPair<FString, int32>(TEXT("1.38.2"), 2) })
	{
		const FProject Project(EFlockCodegenTarget::Blueprint);
		FFlockCodegenManifest Stored = FFlockCodegenManifest::FromSnapshot(EverythingSnapshot());
		Stored.SdkVersion = Case.Key;
		FString Error;
		if (!TestTrue(TEXT("the earlier sync's manifest and struct are there"), FFlockCodegenManifest::Write(Project.CodeRoot, Stored, Error)
			&& PlantGameStruct(Project.Content.Root + TEXT("/GameplayConfig"))))
		{
			continue;
		}
		const FFlockCodegenRunner::FRunResult Synced = Project.Sync(EverythingSnapshot());
		TestEqual(FString::Printf(TEXT("after %s: structs generated (%s)"), *Case.Key, *FString::Join(Synced.Warnings, TEXT(" | "))), Synced.StructCount, Case.Value);
	}
	return true;
}

// ── A generated C++ struct never takes the name of a type the project or the engine already has ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCppTypeProjectNameTest, "Flock.Editor.CppTypes.ANameTheProjectAlreadyUsesTakesASuffix",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockCppTypeProjectNameTest::RunTest(const FString& Parameters)
{
	// A config named "Flock" would be FFlockConfig, and UFlockConfig is a type already: the header tool refuses two types
	// whose names differ in their first letter alone.
	FFlockSchemaSnapshot Snapshot = ConfigOnlySnapshot();
	FFlockGameConfigSchema Clashing = Snapshot.GameConfigs[0];
	Clashing.Id = TEXT("cfg-2");
	Clashing.Name = TEXT("Flock");
	Snapshot.GameConfigs.Add(Clashing);

	const FProject Project(EFlockCodegenTarget::Cpp);
	TestTrue(TEXT("the sync succeeds"), Project.Sync(Snapshot).bSucceeded);
	const auto Header = [&Project](const TCHAR* Name)
	{
		FString Text;
		FFileHelper::LoadFileToString(Text, *FPaths::Combine(Project.CodeRoot, TEXT("Public"), Name));
		return Text;
	};
	TestTrue(TEXT("the taken name gets a suffix"), Header(TEXT("FFlockConfig_2.h")).Contains(TEXT("FFlockConfig_2"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("and no header takes the name itself"), Header(TEXT("FFlockConfig.h")).IsEmpty());
	TestTrue(TEXT("a free name keeps it"), Header(TEXT("FGameplayConfig.h")).Contains(TEXT("FGameplayConfig"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("the accessors use the name the header has"), Header(TEXT("FlockGeneratedAccessors.h")).Contains(TEXT("FFlockConfig_2"), ESearchCase::CaseSensitive));
	return true;
}

// ── After Generated Code Path is changed the old generated module is still loaded, and its types are not the project's own ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockCppTypeOldModuleTest, "Flock.Editor.CppTypes.TheTypesOfAnEarlierGeneratedModuleTakeNoName",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockCppTypeOldModuleTest::RunTest(const FString& Parameters)
{
	const FString OldModule = TEXT("FlockOldGenerated") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Folder = FPaths::Combine(FPaths::GameSourceDir(), OldModule);
	UPackage* Package = CreatePackage(*(TEXT("/Script/") + OldModule));
	Package->SetPackageFlags(PKG_CompiledIn);
	UScriptStruct* Old = NewObject<UScriptStruct>(Package, TEXT("GameplayConfig"), RF_Public);
	const auto NameTaken = []()
	{
		return FFlockCppTypeEmitter::MakeStructNames(ConfigOnlySnapshot(), TEXT("FlockGenerated")).Taken.Contains(TEXT("FGameplayConfig_2"));
	};
	TestTrue(TEXT("a type of a module codegen did not make takes the name"), NameTaken());
	FFileHelper::SaveStringToFile(FString(FFlockGeneratedFiles::Banner) + TEXT("\n"), *FPaths::Combine(Folder, OldModule + TEXT(".Build.cs")));
	TestFalse(TEXT("one of a module it made does not"), NameTaken());

	IFileManager::Get().DeleteDirectory(*Folder, /*RequireExists*/ false, /*Tree*/ true);
	Package->ClearPackageFlags(PKG_CompiledIn);
	Old->MarkAsGarbage();
	return true;
}

// ── Every currency the wallet holds can be granted, sold in a shop or not ──
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockEnumWalletCurrenciesTest, "Flock.Editor.EnumEmitter.CurrenciesHoldTheWalletsOwnToo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockEnumWalletCurrenciesTest::RunTest(const FString& Parameters)
{
	FFlockSchemaSnapshot Snapshot = EverythingSnapshot();
	Snapshot.PlayerTemplates[0].SchemaJson =
		TEXT("[{\"type\":\"object?\",\"field_name\":\"game_currencies\",\"schema\":[{\"type\":\"int\",\"field_name\":\"Gold\"},")
		TEXT("{\"type\":\"int\",\"field_name\":\"Shard\"},{\"type\":\"int\",\"field_name\":\"shard\"}]},")
		TEXT("{\"type\":\"object\",\"field_name\":\"real_currencies\",\"schema\":[{\"type\":\"int\",\"field_name\":\"USD\"}]}]");
	TArray<FString> Names;
	for (const TPair<FString, FString>& Member : FFlockEnumEmitter::CollectCurrencies(Snapshot))
	{
		Names.Add(Member.Value);
	}
	// The server tells currencies apart letter for letter, and a real currency is never granted.
	TestEqualSensitive(TEXT("the shop's and the wallet's"), FString::Join(Names, TEXT(",")), FString(TEXT("Gold,Shard,shard")));
	const TArray<TPair<FString, FString>> NoWallet = FFlockEnumEmitter::CollectCurrencies(EverythingSnapshot());
	TestEqual(TEXT("a wallet with no game currencies leaves the shop's"), NoWallet.Num(), 1);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
