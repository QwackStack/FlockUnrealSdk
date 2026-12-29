// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Codegen/FlockCodegenManifest.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Codegen/FlockCodegenPaths.h"
#include "Codegen/FlockCppModuleEmitter.h"
#include "Codegen/FlockGeneratedAssets.h"
#include "Codegen/FlockGeneratedFiles.h"
#include "Codegen/FlockSchemaHasher.h"
#include "FlockSubsystem.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
	const TCHAR* const KeyGameVersionId = TEXT("game_version_id");
	const TCHAR* const KeyContentHash = TEXT("content_hash");
	const TCHAR* const KeyGeneratedAt = TEXT("generated_at_utc");
	const TCHAR* const KeySdkVersion = TEXT("sdk_version");
	const TCHAR* const KeyTemplateCount = TEXT("player_template_count");
	const TCHAR* const KeyConfigCount = TEXT("game_config_count");
	const TCHAR* const KeyShopCount = TEXT("shop_count");
	const TCHAR* const KeyTarget = TEXT("target");
	const TCHAR* const KeyOutputHash = TEXT("output_hash");
	const TCHAR* const KeyWarningCount = TEXT("warning_count");
}

FFlockCodegenManifest FFlockCodegenManifest::FromSnapshot(const FFlockSchemaSnapshot& Snapshot)
{
	FFlockCodegenManifest Manifest;
	Manifest.GameVersionId = Snapshot.GameVersionId;
	Manifest.ContentHash = FFlockSchemaHasher::ComputeContentHash(Snapshot);
	Manifest.GeneratedAtUtc = Snapshot.FetchedAtUtc.ToIso8601();
	Manifest.SdkVersion = UFlockSubsystem::SdkVersion;
	Manifest.PlayerTemplateCount = Snapshot.PlayerTemplates.Num();
	Manifest.GameConfigCount = Snapshot.GameConfigs.Num();
	Manifest.ShopCount = Snapshot.Shops.Num();
	return Manifest;
}

FString FFlockCodegenManifest::ToJson() const
{
	const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
	Object->SetStringField(KeyGameVersionId, GameVersionId);
	Object->SetStringField(KeyContentHash, ContentHash);
	Object->SetStringField(KeyGeneratedAt, GeneratedAtUtc);
	Object->SetStringField(KeySdkVersion, SdkVersion);
	Object->SetNumberField(KeyTemplateCount, PlayerTemplateCount);
	Object->SetNumberField(KeyConfigCount, GameConfigCount);
	Object->SetNumberField(KeyShopCount, ShopCount);
	Object->SetStringField(KeyTarget, Target);
	Object->SetStringField(KeyOutputHash, OutputHash);
	Object->SetNumberField(KeyWarningCount, WarningCount);

	// Pretty-printed on purpose: this file is committed alongside generated code, so a human reads it in
	// a diff. It is small enough that the formatting costs nothing.
	FString Json;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Json);
	FJsonSerializer::Serialize(Object, Writer);
	return Json;
}

bool FFlockCodegenManifest::TryParse(const FString& Json, FFlockCodegenManifest& OutManifest)
{
	TSharedPtr<FJsonObject> Object;
	const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Json);
	if (!FJsonSerializer::Deserialize(Reader, Object) || !Object.IsValid())
	{
		return false;
	}

	// A manifest with no version id is not a manifest — treating it as one would report "Current" against
	// a snapshot that also failed to resolve, which is the one wrong answer this must never give.
	FString GameVersionId;
	if (!Object->TryGetStringField(KeyGameVersionId, GameVersionId) || GameVersionId.IsEmpty())
	{
		return false;
	}

	OutManifest = FFlockCodegenManifest();
	OutManifest.GameVersionId = GameVersionId;
	Object->TryGetStringField(KeyContentHash, OutManifest.ContentHash);
	Object->TryGetStringField(KeyGeneratedAt, OutManifest.GeneratedAtUtc);
	Object->TryGetStringField(KeySdkVersion, OutManifest.SdkVersion);
	Object->TryGetNumberField(KeyTemplateCount, OutManifest.PlayerTemplateCount);
	Object->TryGetNumberField(KeyConfigCount, OutManifest.GameConfigCount);
	Object->TryGetNumberField(KeyShopCount, OutManifest.ShopCount);
	Object->TryGetStringField(KeyTarget, OutManifest.Target);
	Object->TryGetStringField(KeyOutputHash, OutManifest.OutputHash);
	Object->TryGetNumberField(KeyWarningCount, OutManifest.WarningCount);
	return true;
}

bool FFlockCodegenManifest::Write(const FString& GeneratedRoot, const FFlockCodegenManifest& Manifest, FString& OutError)
{
	if (GeneratedRoot.IsEmpty())
	{
		OutError = TEXT("No generated root to write the manifest into.");
		return false;
	}
	if (!IFileManager::Get().MakeDirectory(*GeneratedRoot, /*Tree*/ true))
	{
		// MakeDirectory returns false when the directory already exists, so only an actually-absent one
		// is a failure.
		if (!IFileManager::Get().DirectoryExists(*GeneratedRoot))
		{
			OutError = FString::Printf(TEXT("Could not create the generated folder '%s'."), *GeneratedRoot);
			return false;
		}
	}

	const FString Path = FFlockCodegenPaths::ManifestPath(GeneratedRoot);
	if (!FFileHelper::SaveStringToFile(Manifest.ToJson(), *Path))
	{
		OutError = FString::Printf(TEXT("Could not write the manifest to '%s'."), *Path);
		return false;
	}
	OutError.Reset();
	return true;
}

bool FFlockCodegenManifest::TryRead(const FString& GeneratedRoot, FFlockCodegenManifest& OutManifest)
{
	FString Json;
	if (!FFileHelper::LoadFileToString(Json, *FFlockCodegenPaths::ManifestPath(GeneratedRoot)))
	{
		return false;
	}
	return TryParse(Json, OutManifest);
}

EFlockCodegenDrift FFlockCodegenManifest::Compare(const FFlockCodegenManifest& Stored, const FFlockSchemaSnapshot& Fresh)
{
	if (Stored.GameVersionId.IsEmpty())
	{
		return EFlockCodegenDrift::NeverGenerated;
	}
	if (!Stored.GameVersionId.Equals(Fresh.GameVersionId, ESearchCase::CaseSensitive))
	{
		return EFlockCodegenDrift::VersionChanged;
	}
	// A manifest from before content hashing (or one hand-edited to drop the field) cannot be verified,
	// and "cannot verify" has to read as drift — the alternative is silently claiming Current.
	if (Stored.ContentHash.IsEmpty())
	{
		return EFlockCodegenDrift::ContentChanged;
	}
	if (!Stored.ContentHash.Equals(FFlockSchemaHasher::ComputeContentHash(Fresh), ESearchCase::CaseSensitive))
	{
		return EFlockCodegenDrift::ContentChanged;
	}
	if (!Stored.SdkVersion.Equals(UFlockSubsystem::SdkVersion, ESearchCase::CaseSensitive))
	{
		return EFlockCodegenDrift::SdkVersionChanged;
	}
	return EFlockCodegenDrift::Current;
}

EFlockCodegenDrift FFlockCodegenManifest::Compare(const FFlockCodegenManifest& Stored, const FFlockSchemaSnapshot& Fresh,
	EFlockCodegenTarget Target, const FString& GeneratedRoot, const FString& ContentPath)
{
	const EFlockCodegenDrift Drift = Compare(Stored, Fresh);
	if (Drift != EFlockCodegenDrift::Current)
	{
		return Drift;
	}
	if (!Stored.Target.Equals(NameOf(Target), ESearchCase::CaseSensitive))
	{
		return EFlockCodegenDrift::TargetChanged;
	}
	return Stored.OutputHash.Equals(HashOutput(GeneratedRoot, ContentPath), ESearchCase::CaseSensitive)
		? EFlockCodegenDrift::Current : EFlockCodegenDrift::OutputChanged;
}

FString FFlockCodegenManifest::HashOutput(const FString& GeneratedRoot, const FString& ContentPath)
{
	// Name, then content, of each: sorted, so the order the disk or the registry lists them in does not matter.
	TArray<FString> Lines;

	FString ContentRoot;
	FString PathError;
	if (FFlockCodegenPaths::TryResolveContentRoot(ContentPath, ContentRoot, PathError))
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.ScanPathsSynchronous({ ContentRoot }, /*bForceRescan*/ true);
		TArray<FAssetData> Assets;
		Registry.GetAssetsByPath(FName(*ContentRoot), Assets, /*bRecursive*/ true);
		for (const FAssetData& Asset : Assets)
		{
			if (FFlockGeneratedAssets::IsMarked(Asset))
			{
				const FString Path = FPackageName::LongPackageNameToFilename(Asset.PackageName.ToString(), FPackageName::GetAssetPackageExtension());
				Lines.AddUnique(Asset.PackageName.ToString() + TEXT(" ") + LexToString(FMD5Hash::HashFile(*Path)));
			}
		}
	}

	const FString ManifestHeader = FFlockCppModuleEmitter::ModuleNameFromRoot(GeneratedRoot) + TEXT("Manifest.h");
	TArray<FString> Files;
	IFileManager::Get().FindFilesRecursive(Files, *GeneratedRoot, TEXT("*"), /*Files*/ true, /*Directories*/ false);
	for (const FString& File : Files)
	{
		if (!FFlockGeneratedFiles::IsGenerated(File))
		{
			continue;
		}
		FString Text;
		FFileHelper::LoadFileToString(Text, *File);
		// Source control may check a file out with other line endings.
		Text.ReplaceInline(TEXT("\r"), TEXT(""), ESearchCase::CaseSensitive);
		if (FPaths::GetCleanFilename(File).Equals(ManifestHeader, ESearchCase::IgnoreCase))
		{
			// Its time of generation is no part of what was generated.
			TArray<FString> Rows;
			Text.ParseIntoArray(Rows, TEXT("\n"), /*InCullEmpty*/ false);
			Rows.RemoveAll([](const FString& Row) { return Row.Contains(TEXT(" GeneratedAtUtc = ")); });
			Text = FString::Join(Rows, TEXT("\n"));
		}
		const FTCHARToUTF8 Bytes(*Text);
		Lines.Add(File.RightChop(GeneratedRoot.Len()) + TEXT(" ") + FMD5::HashBytes(reinterpret_cast<const uint8*>(Bytes.Get()), Bytes.Length()));
	}

	Lines.Sort([](const FString& A, const FString& B) { return A.Compare(B, ESearchCase::CaseSensitive) < 0; });
	return FMD5::HashAnsiString(*FString::Join(Lines, TEXT("\n")));
}

FString FFlockCodegenManifest::NameOf(EFlockCodegenTarget Target)
{
	return StaticEnum<EFlockCodegenTarget>()->GetNameStringByValue(static_cast<int64>(Target));
}

FString FFlockCodegenManifest::Describe(EFlockCodegenDrift Drift, const FFlockCodegenManifest& Stored,
	const FFlockSchemaSnapshot& Fresh)
{
	switch (Drift)
	{
	case EFlockCodegenDrift::Current:
		return FString::Printf(
			TEXT("Generated code is up to date with game_version_id='%s'."), *Fresh.GameVersionId);
	case EFlockCodegenDrift::NeverGenerated:
		return TEXT("No generated schemas found. Run Flock > Sync Schemas.");
	case EFlockCodegenDrift::VersionChanged:
		return FString::Printf(
			TEXT("Generated code is for game_version_id='%s' but the backend now reports '%s'. Re-run Flock > Sync Schemas."),
			*Stored.GameVersionId, *Fresh.GameVersionId);
	case EFlockCodegenDrift::ContentChanged:
		return FString::Printf(
			TEXT("The schemas for game_version_id='%s' changed since the code was generated (fields, types, tags, shop items, or currencies). Re-run Flock > Sync Schemas."),
			*Fresh.GameVersionId);
	case EFlockCodegenDrift::SdkVersionChanged:
		return FString::Printf(
			TEXT("Generated code was made by Flock SDK %s and this is %s, which may generate it differently. Re-run Flock > Sync Schemas."),
			Stored.SdkVersion.IsEmpty() ? TEXT("of an unknown version") : *Stored.SdkVersion, *UFlockSubsystem::SdkVersion);
	case EFlockCodegenDrift::TargetChanged:
		return TEXT("Codegen Target was changed since the code was generated. Re-run Flock > Sync Schemas.");
	case EFlockCodegenDrift::OutputChanged:
		return TEXT("A generated file or asset is missing, or was changed since the last sync. Re-run Flock > Sync Schemas to write it again; "
			"keep changes of your own in files and assets outside the generated folders.");
	default:
		return FString();
	}
}
