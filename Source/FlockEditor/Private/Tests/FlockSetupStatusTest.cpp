// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Setup/FlockSetupStatus.h"
#include "Setup/FlockSetupContext.h"
#include "Setup/SFlockPanel.h"
#include "Misc/ScopeExit.h"
#include "Setup/FlockConfigDetails.h"
#include "Setup/FlockEnginePurchaseNodes.h"
#include "EdGraph/EdGraph.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "K2Node_AsyncAction.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Modules/ModuleManager.h"
#include "UObject/Package.h"

namespace
{
	/** A fully set-up project: every check passes, nothing to report. */
	FFlockSetupInput Healthy()
	{
		FFlockSetupInput Input;
		Input.ApiUrl = TEXT("https://api-flock.qwacks.com");
		Input.ApiKey = TEXT("key-abc");
		Input.GameId = TEXT("Duck Odyssey");
		Input.GameVersion = TEXT("1.0.0");
		Input.GameVersionId = TEXT("ver-abc");
		Input.bCodegenManifestPresent = true;
		Input.CodegenManifestVersionId = TEXT("ver-abc");
		Input.Probe = EFlockProbeState::Ok;
		Input.ProbeServerGameName = TEXT("Duck Odyssey");
		Input.CurrentSdkVersion = TEXT("0.16.0");
		Input.LastSeenSdkVersion = TEXT("0.16.0");
		return Input;
	}

	bool Has(const TArray<FFlockSetupFinding>& Findings, const TCHAR* Id)
	{
		const FName Wanted(Id);
		return Findings.ContainsByPredicate(
			[Wanted](const FFlockSetupFinding& Finding) { return Finding.Id == Wanted; });
	}

	const FFlockSetupFinding* Find(const TArray<FFlockSetupFinding>& Findings, const TCHAR* Id)
	{
		const FName Wanted(Id);
		return Findings.FindByPredicate(
			[Wanted](const FFlockSetupFinding& Finding) { return Finding.Id == Wanted; });
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupStatusHealthyTest, "Flock.Editor.Setup.Status.HealthyProjectIsSilent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupStatusHealthyTest::RunTest(const FString& Parameters)
{
	// The acceptance test for the whole feature: a configured project on a fresh clone reports nothing.
	const TArray<FFlockSetupFinding> Findings = FFlockSetupStatus::Evaluate(Healthy());
	TestEqual(TEXT("A healthy project produces no findings"), Findings.Num(), 0);
	TestFalse(TEXT("...and therefore no errors"), FFlockSetupStatus::HasErrors(Findings));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupStatusRequiredFieldsTest, "Flock.Editor.Setup.Status.RequiredFields",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupStatusRequiredFieldsTest::RunTest(const FString& Parameters)
{
	{
		FFlockSetupInput Input = Healthy();
		Input.ApiUrl.Empty();
		const TArray<FFlockSetupFinding> Findings = FFlockSetupStatus::Evaluate(Input);
		TestTrue(TEXT("Empty API URL reports"), Has(Findings, TEXT("Flock.Config.ApiUrl")));
		TestTrue(TEXT("...as an error"), FFlockSetupStatus::HasErrors(Findings));
	}

	{
		// A scheme-less URL fails at the first request as an opaque transport error, so it is caught here.
		FFlockSetupInput Input = Healthy();
		Input.ApiUrl = TEXT("api-flock.qwacks.com");
		TestTrue(TEXT("Scheme-less API URL reports"),
			Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Config.ApiUrl")));
	}

	{
		FFlockSetupInput Input = Healthy();
		Input.ApiKey.Empty();
		TestTrue(TEXT("Empty API key reports"),
			Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Config.ApiKey")));
	}

	{
		FFlockSetupInput Input = Healthy();
		Input.GameId.Empty();
		TestTrue(TEXT("Empty game name reports"),
			Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Config.GameId")));
	}

	{
		FFlockSetupInput Input = Healthy();
		Input.GameVersion.Empty();
		TestTrue(TEXT("Empty game version reports"),
			Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Config.GameVersion")));
	}

	{
		// Whitespace is not configuration.
		FFlockSetupInput Input = Healthy();
		Input.ApiKey = TEXT("   ");
		TestTrue(TEXT("Whitespace-only API key reports"),
			Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Config.ApiKey")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupStatusBlockedFindingTest, "Flock.Editor.Setup.Status.HidesBlockedFindings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupStatusBlockedFindingTest::RunTest(const FString& Parameters)
{
	{
		FFlockSetupInput Input = Healthy();
		Input.GameVersionId.Empty();
		TestTrue(TEXT("A complete config with no baked ID reports unresolved"),
			Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Version.Unresolved")));
	}

	{
		// Resolving needs all four required fields, so "unresolved" alongside "no API key" is noise:
		// the developer cannot act on it until the key is set.
		FFlockSetupInput Input = Healthy();
		Input.GameVersionId.Empty();
		Input.ApiKey.Empty();
		const TArray<FFlockSetupFinding> Findings = FFlockSetupStatus::Evaluate(Input);
		TestTrue(TEXT("The blocking finding is reported"), Has(Findings, TEXT("Flock.Config.ApiKey")));
		TestFalse(TEXT("The blocked finding is withheld"), Has(Findings, TEXT("Flock.Version.Unresolved")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupStatusProbeTest, "Flock.Editor.Setup.Status.ProbeStates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupStatusProbeTest::RunTest(const FString& Parameters)
{
	// Silence until someone asks. A probe never runs on editor startup, so NotRun must say nothing.
	{
		FFlockSetupInput Input = Healthy();
		Input.Probe = EFlockProbeState::NotRun;
		TestEqual(TEXT("An unrun probe reports nothing"), FFlockSetupStatus::Evaluate(Input).Num(), 0);
	}

	struct FCase
	{
		EFlockProbeState State;
		const TCHAR* Id;
	};

	const FCase Cases[] = {
		{ EFlockProbeState::Unreachable,     TEXT("Flock.Connection.Unreachable") },
		{ EFlockProbeState::KeyRejected,     TEXT("Flock.Connection.KeyRejected") },
		{ EFlockProbeState::VersionNotFound, TEXT("Flock.Connection.VersionNotFound") },
		{ EFlockProbeState::Failed,          TEXT("Flock.Connection.Failed") },
	};

	for (const FCase& Case : Cases)
	{
		FFlockSetupInput Input = Healthy();
		Input.Probe = Case.State;
		Input.ProbeMessage = TEXT("server said no");
		const TArray<FFlockSetupFinding> Findings = FFlockSetupStatus::Evaluate(Input);
		TestTrue(FString::Printf(TEXT("Probe state reports %s"), Case.Id), Has(Findings, Case.Id));
		TestTrue(TEXT("...as an error"), FFlockSetupStatus::HasErrors(Findings));
	}

	// An undiagnosable failure surfaces the server's own wording rather than a guess.
	{
		FFlockSetupInput Input = Healthy();
		Input.Probe = EFlockProbeState::Failed;
		Input.ProbeMessage = TEXT("gateway timeout");
		// Named local: Find returns a pointer into this array, so it must outlive the lookup.
		const TArray<FFlockSetupFinding> Findings = FFlockSetupStatus::Evaluate(Input);
		const FFlockSetupFinding* Finding = Find(Findings, TEXT("Flock.Connection.Failed"));
		if (Finding)
		{
			TestEqual(TEXT("Carries the server message verbatim"), Finding->Detail.ToString(), FString(TEXT("gateway timeout")));
		}
		else
		{
			AddError(TEXT("Expected a Flock.Connection.Failed finding"));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupStatusGameNameTest, "Flock.Editor.Setup.Status.GameNameMismatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupStatusGameNameTest::RunTest(const FString& Parameters)
{
	{
		FFlockSetupInput Input = Healthy();
		Input.ProbeServerGameName = TEXT("Some Other Game");
		const TArray<FFlockSetupFinding> Findings = FFlockSetupStatus::Evaluate(Input);
		TestTrue(TEXT("A mismatched game name reports"), Has(Findings, TEXT("Flock.Connection.GameNameMismatch")));

		// The name is never sent to the server, so the SDK initializes fine — it cannot be an Error under
		// the severity policy, or auto-summon would fire for something that is not blocking anything.
		TestFalse(TEXT("...as a warning, not an error"), FFlockSetupStatus::HasErrors(Findings));
	}

	{
		// Nothing to compare against until a probe has read the game record.
		FFlockSetupInput Input = Healthy();
		Input.ProbeServerGameName.Empty();
		TestFalse(TEXT("No server name means no mismatch finding"),
			Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Connection.GameNameMismatch")));
	}

	{
		// Surrounding whitespace in settings is not a mismatch.
		FFlockSetupInput Input = Healthy();
		Input.GameId = TEXT("  Duck Odyssey  ");
		Input.ProbeServerGameName = TEXT("Duck Odyssey");
		TestFalse(TEXT("Whitespace does not count as a mismatch"),
			Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Connection.GameNameMismatch")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupStatusDriftTest, "Flock.Editor.Setup.Status.CodegenDrift",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupStatusDriftTest::RunTest(const FString& Parameters)
{
	{
		FFlockSetupInput Input = Healthy();
		Input.CodegenManifestVersionId = TEXT("ver-old");
		const TArray<FFlockSetupFinding> Findings = FFlockSetupStatus::Evaluate(Input);
		TestTrue(TEXT("A stale manifest reports drift"), Has(Findings, TEXT("Flock.Codegen.Drift")));
		TestFalse(TEXT("Drift is not an error — the SDK still runs"), FFlockSetupStatus::HasErrors(Findings));
	}

	{
		// A project that never ran codegen must hear nothing about it.
		FFlockSetupInput Input = Healthy();
		Input.bCodegenManifestPresent = false;
		Input.CodegenManifestVersionId.Empty();
		TestFalse(TEXT("No manifest means no drift finding"),
			Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Codegen.Drift")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupStatusSdkVersionTest, "Flock.Editor.Setup.Status.SdkUpgrade",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupStatusSdkVersionTest::RunTest(const FString& Parameters)
{
	{
		FFlockSetupInput Input = Healthy();
		Input.LastSeenSdkVersion = TEXT("0.15.0");
		TestTrue(TEXT("A changed SDK version reports"),
			Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Sdk.Upgraded")));
	}

	{
		// A first add has no last-seen record and is not an upgrade — it must not read as one.
		FFlockSetupInput Input = Healthy();
		Input.LastSeenSdkVersion.Empty();
		TestFalse(TEXT("A first add is not an upgrade"),
			Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Sdk.Upgraded")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupStatusOrderingTest, "Flock.Editor.Setup.Status.OrdersBySeverity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupStatusOrderingTest::RunTest(const FString& Parameters)
{
	// One of each severity at once: Info (upgrade), Warning (drift), Error (missing key).
	FFlockSetupInput Input = Healthy();
	Input.ApiKey.Empty();
	Input.CodegenManifestVersionId = TEXT("ver-old");
	Input.LastSeenSdkVersion = TEXT("0.15.0");

	const TArray<FFlockSetupFinding> Findings = FFlockSetupStatus::Evaluate(Input);
	if (Findings.Num() < 3)
	{
		AddError(FString::Printf(TEXT("Expected at least 3 findings, got %d"), Findings.Num()));
		return false;
	}

	for (int32 Index = 1; Index < Findings.Num(); ++Index)
	{
		TestTrue(TEXT("Findings are ordered most severe first"),
			Findings[Index - 1].Severity >= Findings[Index].Severity);
	}

	// AtLeast is how the PIE guard and the packaging validator narrow to what blocks them.
	const TArray<FFlockSetupFinding> Errors = FFlockSetupStatus::AtLeast(Findings, EFlockSetupSeverity::Error);
	TestTrue(TEXT("AtLeast(Error) keeps the error"), Has(Errors, TEXT("Flock.Config.ApiKey")));
	TestFalse(TEXT("AtLeast(Error) drops the warning"), Has(Errors, TEXT("Flock.Codegen.Drift")));
	TestFalse(TEXT("AtLeast(Error) drops the info"), Has(Errors, TEXT("Flock.Sdk.Upgraded")));

	const TArray<FFlockSetupFinding> WarnUp = FFlockSetupStatus::AtLeast(Findings, EFlockSetupSeverity::Warning);
	TestTrue(TEXT("AtLeast(Warning) keeps the warning"), Has(WarnUp, TEXT("Flock.Codegen.Drift")));
	TestFalse(TEXT("AtLeast(Warning) drops the info"), Has(WarnUp, TEXT("Flock.Sdk.Upgraded")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupStatusOpensThePanelTest, "Flock.Editor.Setup.Status.OnlyAnErrorOpensThePanelByItself",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupStatusOpensThePanelTest::RunTest(const FString& Parameters)
{
	FFlockSetupFinding Finding;
	Finding.Severity = EFlockSetupSeverity::Error;
	TestTrue(TEXT("An error opens it, so it offers to stop doing so"), FFlockSetupStatus::OpensThePanelByItself(Finding));
	Finding.Severity = EFlockSetupSeverity::Warning;
	TestFalse(TEXT("A warning never opens it"), FFlockSetupStatus::OpensThePanelByItself(Finding));
	Finding.Severity = EFlockSetupSeverity::Info;
	TestFalse(TEXT("Nor a note"), FFlockSetupStatus::OpensThePanelByItself(Finding));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupBannerHeadlineTest, "Flock.Editor.Setup.Status.TheBannerCountsWhatItNames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupBannerHeadlineTest::RunTest(const FString& Parameters)
{
	FFlockSetupInput Updated = Healthy();
	Updated.LastSeenSdkVersion = TEXT("0.15.0");
	const TArray<FFlockSetupFinding> NotesOnly = FFlockSetupStatus::Evaluate(Updated);
	if (!TestTrue(TEXT("Precondition: the upgrade notice is the only finding"), NotesOnly.Num() == 1 && Has(NotesOnly, TEXT("Flock.Sdk.Upgraded"))))
	{
		return false;
	}
	const FString Notes = FFlockConfigDetails::MakeHeadline(NotesOnly).ToString();
	TestTrue(TEXT("Only notes: the banner says so"), Notes.Contains(TEXT("1 note"), ESearchCase::CaseSensitive));
	TestFalse(TEXT("...and never counts zero items needing attention"), Notes.Contains(TEXT("attention"), ESearchCase::CaseSensitive));

	FFlockSetupFinding Warning;
	Warning.Severity = EFlockSetupSeverity::Warning;
	const FString OneWarning = FFlockConfigDetails::MakeHeadline({ Warning, NotesOnly[0] }).ToString();
	TestTrue(TEXT("One warning reads in the singular"), OneWarning.Contains(TEXT("1 item needs attention"), ESearchCase::CaseSensitive));

	FFlockSetupFinding Error;
	Error.Severity = EFlockSetupSeverity::Error;
	TestTrue(TEXT("An error says Flock is not ready"),
		FFlockConfigDetails::MakeHeadline({ Error, Warning }).ToString().Contains(TEXT("not ready — 1 error"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("No findings, no headline"), FFlockConfigDetails::MakeHeadline({}).IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupStatusEnginePurchaseNodesTest, "Flock.Editor.Setup.Status.WarnsOfTheEnginesPurchaseNodesOnlyInAGameSellingRealMoney",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupStatusEnginePurchaseNodesTest::RunTest(const FString& Parameters)
{
	FFlockSetupInput Input = Healthy();
	Input.BlueprintsUsingEnginePurchaseNodes = { TEXT("/Game/Shop/BP_Shop.BP_Shop") };
	TestFalse(TEXT("Without Flock's store, the engine's purchase nodes are the game's own business"),
		Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Store.EnginePurchaseNodes")));

	Input.bStoreLibraryRegistered = true;
	TestFalse(TEXT("A game selling nothing for real money (or not checked yet): silent"),
		Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Store.EnginePurchaseNodes")));

	Input.bGameSellsRealMoney = true;
	const TArray<FFlockSetupFinding> Findings = FFlockSetupStatus::Evaluate(Input);
	const FFlockSetupFinding* Finding = Find(Findings, TEXT("Flock.Store.EnginePurchaseNodes"));
	if (!TestNotNull(TEXT("With Flock's store and real-money items, a warning"), Finding))
	{
		return false;
	}
	TestTrue(TEXT("A warning, not an error: the game still runs"), Finding->Severity == EFlockSetupSeverity::Warning);
	TestTrue(TEXT("Naming the Blueprint"), Finding->Detail.ToString().Contains(TEXT("BP_Shop")));
	TestFalse(TEXT("Never blocks the game"), FFlockSetupStatus::HasErrors(Findings));

	Input.BlueprintsUsingEnginePurchaseNodes.Reset();
	TestFalse(TEXT("No such Blueprint: silent"), Has(FFlockSetupStatus::Evaluate(Input), TEXT("Flock.Store.EnginePurchaseNodes")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockEnginePurchaseNodesFoundTest, "Flock.Editor.Setup.EnginePurchaseNodes.AnAsyncNodeOverTheEnginesPurchaseProxyIsFound",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockEnginePurchaseNodesFoundTest::RunTest(const FString& Parameters)
{
	FModuleManager::Get().LoadModule(TEXT("OnlineSubsystemUtils"));
	UClass* EngineProxy = FindObject<UClass>(nullptr, TEXT("/Script/OnlineSubsystemUtils.InAppPurchaseCallbackProxy2"));
	if (!TestNotNull(TEXT("The engine's purchase node class"), EngineProxy))
	{
		return false;
	}
	UPackage* Outer = CreatePackage(*FString::Printf(TEXT("/Temp/FlockEnginePurchaseNodesTest_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	UBlueprint* Blueprint = FKismetEditorUtilities::CreateBlueprint(UObject::StaticClass(), Outer, TEXT("BP_FlockEnginePurchaseProbe"),
		BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
	if (!TestTrue(TEXT("Blueprint with an event graph"), Blueprint != nullptr && Blueprint->UbergraphPages.Num() > 0))
	{
		return false;
	}
	UEdGraph* Graph = Blueprint->UbergraphPages[0];
	auto AddAsyncNode = [Graph](UClass* Factory)
	{
		// Added as a saved graph holds it; its pins are never built, since that needs the factory's function as well.
		UK2Node_AsyncAction* Node = NewObject<UK2Node_AsyncAction>(Graph);
		FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(Node->GetClass(), TEXT("ProxyFactoryClass"));
		if (Property != nullptr)
		{
			Property->SetObjectPropertyValue_InContainer(Node, Factory);
		}
		Graph->AddNode(Node, /*bFromUI*/ false, /*bSelectNewNode*/ false);
		return Property != nullptr;
	};
	// The control: an async node over another class is not one of the engine's purchase nodes.
	TestTrue(TEXT("An async node over another class"), AddAsyncNode(UObject::StaticClass()));
	TestFalse(TEXT("is not counted"), FFlockEnginePurchaseNodes::UsesThem(*Blueprint));
	TestTrue(TEXT("An async node over the engine's purchase proxy"), AddAsyncNode(EngineProxy));
	TestTrue(TEXT("is found"), FFlockEnginePurchaseNodes::UsesThem(*Blueprint));
	TestFalse(TEXT("Flock's own classes are never the engine's"), FFlockEnginePurchaseNodes::IsAnEnginePurchaseClass(UBlueprint::StaticClass()));
	return true;
}

/**
 * A credential changed on the settings page, or in the panel, reaches the editor module, which forgets what the last connection
 * test said and looks the version up again. A settings page tells of a change only through the settings object's own event.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockSetupSettingsChangeTest, "Flock.Editor.Setup.AChangedCredentialReachesTheEditor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockSetupSettingsChangeTest::RunTest(const FString& Parameters)
{
	UFlockConfig* Config = GetMutableDefault<UFlockConfig>();
	const FString SavedApiUrl = Config->ApiUrl;
	const FFlockProbeResult SavedProbe = FFlockSetupContext::LastProbe();
	// Incomplete settings are not looked up, so this asks no server.
	Config->ApiUrl.Empty();
	ON_SCOPE_EXIT
	{
		Config->ApiUrl = SavedApiUrl;
		FFlockSetupContext::SetLastProbe(SavedProbe);
	};
	FFlockProbeResult Tested;
	Tested.Message = TEXT("what the last test said");

	FFlockSetupContext::SetLastProbe(Tested);
	SFlockPanel::TellTheEditorOfChange(*Config, &UFlockConfig::GameId);
	TestEqual(TEXT("Counter-case: Game Name is no credential"), FFlockSetupContext::LastProbe().Message, Tested.Message);
	SFlockPanel::TellTheEditorOfChange(*Config, &UFlockConfig::ApiKey);
	TestEqual(TEXT("A changed API Key reached the editor"), FFlockSetupContext::LastProbe().Message, FString());
	return true;
}

#endif // WITH_AUTOMATION_TESTS
