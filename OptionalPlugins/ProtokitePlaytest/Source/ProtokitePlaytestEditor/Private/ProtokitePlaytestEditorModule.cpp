// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Config/FlockConfig.h"
#include "Editor.h"
#include "ProtokitePlaytestEditorLog.h"
#include "ProtokitePlaytestFormLogos.h"
#include "ProtokitePlaytestIdLookup.h"
#include "ProtokitePlaytestSettings.h"
#include "ProtokitePlaytestSetupStatus.h"
#include "ISettingsModule.h"
#include "Logging/MessageLog.h"
#include "Logging/TokenizedMessage.h"
#include "Misc/App.h"
#include "Modules/ModuleManager.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

DEFINE_LOG_CATEGORY(LogProtokitePlaytestEditor);

#define LOCTEXT_NAMESPACE "ProtokitePlaytestEditor"

namespace
{
	/** Opens the settings page a finding is fixed on, found by the section each page registers under. */
	void OpenSettingsPageFor(EProtokitePlaytestSetupFix Fix)
	{
		ISettingsModule* Settings = FModuleManager::GetModulePtr<ISettingsModule>("Settings");
		if (Settings == nullptr)
		{
			return;
		}
		const UDeveloperSettings* Page = Fix == EProtokitePlaytestSetupFix::OpenFlockSettings
			? static_cast<const UDeveloperSettings*>(GetDefault<UFlockConfig>())
			: static_cast<const UDeveloperSettings*>(GetDefault<UProtokitePlaytestSettings>());
		Settings->ShowViewer(Page->GetContainerName(), Page->GetCategoryName(), Page->GetSectionName());
	}

	/**
	 * Says what stands in a playtest's way as Play starts, in the Play message log, each finding with a link to the page
	 * that fixes it. Nothing is said while Enable Playtesting is off, and nothing interrupts Play: a playtest problem
	 * never stops the game from running.
	 *
	 * Called once Play has started, not before: the engine opens this session's page of the Play message log in between,
	 * so anything written earlier lands on the previous session's page, and the log the engine opens when Play ends,
	 * because it holds warnings, never shows it.
	 */
	void SayWhatStandsInThePlaytestsWay(const bool /*bIsSimulating*/)
	{
		if (FApp::IsUnattended() || IsRunningCommandlet())
		{
			return;
		}

		const TArray<FProtokitePlaytestSetupFinding> Findings = FProtokitePlaytestSetupStatus::Evaluate(FProtokitePlaytestSetupInput::FromProjectSettings());
		if (Findings.Num() == 0)
		{
			return;
		}

		FMessageLog PlayLog(TEXT("PIE"));
		for (const FProtokitePlaytestSetupFinding& Finding : Findings)
		{
			const EMessageSeverity::Type Severity = Finding.Severity == EProtokitePlaytestSetupSeverity::Info
				? EMessageSeverity::Info
				: EMessageSeverity::Warning;
			const FText Line = FText::Format(LOCTEXT("FindingLine", "Protokite Playtest: {0}. {1}"), Finding.Title, Finding.Detail);
			const EProtokitePlaytestSetupFix Fix = Finding.Fix;
			PlayLog.Message(Severity, Line)->AddToken(FActionToken::Create(
				Fix == EProtokitePlaytestSetupFix::OpenFlockSettings
					? LOCTEXT("OpenFlockSettings", "Open Flock SDK Settings")
					: LOCTEXT("OpenPlaytestSettings", "Open Protokite Playtest Settings"),
				LOCTEXT("OpenSettingsTooltip", "Opens the settings page this is fixed on."),
				FOnActionTokenExecuted::CreateLambda([Fix]() { OpenSettingsPageFor(Fix); })));

			if (Finding.Severity == EProtokitePlaytestSetupSeverity::Info)
			{
				UE_LOG(LogProtokitePlaytestEditor, Log, TEXT("%s. %s"), *Finding.Title.ToString(), *Finding.Detail.ToString());
			}
			else
			{
				UE_LOG(LogProtokitePlaytestEditor, Warning, TEXT("%s. %s"), *Finding.Title.ToString(), *Finding.Detail.ToString());
			}
		}
	}
}

namespace
{
	/**
	 * Packages the feedback form's images with the game: Powered by Qwacks, which only this plugin's code names, and every
	 * image the settings name. Each is recorded as the engine records a project setting's references, which the cook
	 * packages as it starts.
	 *
	 * Never a list handed to the cook's modify-cook delegate: anything added there counts as the project asking for
	 * particular content, and a project that names no maps then loses the engine's packaging of its whole Content folder.
	 */
	void RecordTheFeedbackFormsImagesForPackaging()
	{
		for (const FSoftObjectPath& Image : FProtokitePlaytestFormLogos::ImagesToPackage(*GetDefault<UProtokitePlaytestSettings>()))
		{
			Image.PostLoadPath(nullptr);
		}
	}
}

namespace
{
	/** Finds the playtest Playtest ID names, when it is set and not found yet with these Flock SDK settings. */
	void ResolvePlaytestIdIfNeeded()
	{
		if (!FApp::IsUnattended() && !IsRunningCommandlet()
			&& FProtokitePlaytestIdLookup::NeedsResolving(*GetDefault<UProtokitePlaytestSettings>(), *GetDefault<UFlockConfig>()))
		{
			FProtokitePlaytestIdLookup::ResolveTheProjects();
		}
	}

	void HandleSettingChanged(UObject* Object, FPropertyChangedEvent& Change)
	{
		// Not while a value is still being dragged or typed: only once it is set.
		if (Object == nullptr || (Change.ChangeType & EPropertyChangeType::Interactive) != 0)
		{
			return;
		}
		const FName Changed = Change.GetMemberPropertyName();
		const bool bPlaytestId = Object->IsA<UProtokitePlaytestSettings>() && Changed == GET_MEMBER_NAME_CHECKED(UProtokitePlaytestSettings, PlaytestId);
		const bool bWhereItIsLookedUp = Object->IsA<UFlockConfig>()
			&& (Changed == GET_MEMBER_NAME_CHECKED(UFlockConfig, ApiUrl) || Changed == GET_MEMBER_NAME_CHECKED(UFlockConfig, ApiKey));
		if (bPlaytestId || bWhereItIsLookedUp)
		{
			ResolvePlaytestIdIfNeeded();
		}
	}

	/**
	 * Says in the packaging log that the build joins no playtest, or another game's. Never stops the build, and said whatever
	 * Enable Playtesting is: an ID that was typed was meant.
	 */
	void WarnWhilePackagingAboutPlaytestId()
	{
		if (!IsRunningCookCommandlet())
		{
			return;
		}
		if (const TOptional<FProtokitePlaytestSetupFinding> Finding = FProtokitePlaytestSetupStatus::FindWhatIsWrongWithPlaytestId(FProtokitePlaytestSetupInput::FromProjectSettings()))
		{
			UE_LOG(LogProtokitePlaytestEditor, Warning, TEXT("%s. %s"), *Finding->Title.ToString(), *Finding->Detail.ToString());
		}
	}
}

/**
 * The playtest plugin's editor half: it finds the playtest Playtest ID names, says what in the project's settings stands in
 * a playtest's way, and records the feedback form's images for packaging.
 */
class FProtokitePlaytestEditorModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		PlayStartedHandle = FEditorDelegates::PostPIEStarted.AddLambda([](const bool bIsSimulating)
		{
			SayWhatStandsInThePlaytestsWay(bIsSimulating);
			ResolvePlaytestIdIfNeeded();
		});
		EditorInitializedHandle = FEditorDelegates::OnEditorInitialized.AddLambda([](double) { ResolvePlaytestIdIfNeeded(); });
		// Each settings object's own event: a settings page raises no other.
		PlaytestSettingChangedHandle = GetMutableDefault<UProtokitePlaytestSettings>()->OnSettingChanged().AddStatic(&HandleSettingChanged);
		FlockSettingChangedHandle = GetMutableDefault<UFlockConfig>()->OnSettingChanged().AddStatic(&HandleSettingChanged);
		RecordTheFeedbackFormsImagesForPackaging();
		WarnWhilePackagingAboutPlaytestId();
	}

	virtual void ShutdownModule() override
	{
		FEditorDelegates::PostPIEStarted.Remove(PlayStartedHandle);
		PlayStartedHandle.Reset();
		FEditorDelegates::OnEditorInitialized.Remove(EditorInitializedHandle);
		if (UObjectInitialized())
		{
			GetMutableDefault<UProtokitePlaytestSettings>()->OnSettingChanged().Remove(PlaytestSettingChangedHandle);
			GetMutableDefault<UFlockConfig>()->OnSettingChanged().Remove(FlockSettingChangedHandle);
		}
	}

private:
	FDelegateHandle PlayStartedHandle;
	FDelegateHandle EditorInitializedHandle;
	FDelegateHandle PlaytestSettingChangedHandle;
	FDelegateHandle FlockSettingChangedHandle;
};

IMPLEMENT_MODULE(FProtokitePlaytestEditorModule, ProtokitePlaytestEditor)

#undef LOCTEXT_NAMESPACE
