// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "ProtokitePlaytestSetupStatus.h"

#include "Config/FlockConfig.h"
#include "ProtokitePlaytestIdLookup.h"
#include "ProtokitePlaytestSettings.h"
#include "ProtokitePlaytestStatus.h"

#define LOCTEXT_NAMESPACE "ProtokitePlaytestSetupStatus"

FProtokitePlaytestSetupInput FProtokitePlaytestSetupInput::FromProjectSettings()
{
	const UProtokitePlaytestSettings* Playtest = GetDefault<UProtokitePlaytestSettings>();
	const UFlockConfig* Flock = GetDefault<UFlockConfig>();

	FProtokitePlaytestSetupInput Input;
	Input.bPlaytestingEnabled = Playtest->bPlaytestingEnabled;
	Input.ProtokiteApiUrl = Playtest->ProtokiteApiUrl;
	Input.bAskThePlayerForPlaytestConsent = Playtest->bAskThePlayerForPlaytestConsent;
	Input.PlaytestId = Playtest->PlaytestId;
	Input.PlaytestVersionId = Playtest->GetPlaytestVersionId();
	Input.bPlaytestIdResolvedWithTheseFlockSettings = !FProtokitePlaytestIdLookup::NeedsResolving(*Playtest, *Flock);
	Input.FlockGameVersion = Flock->GameVersion;
	Input.bFlockAnalyticsEnabled = Flock->bAnalyticsEnabled;
	Input.bFlockAnalyticsAutoStartSession = Flock->bAnalyticsAutoStartSession;
	Input.bFlockAnalyticsRequireExplicitConsent = Flock->bAnalyticsRequireExplicitConsent;
	return Input;
}

TOptional<FProtokitePlaytestSetupFinding> FProtokitePlaytestSetupStatus::FindWhatIsWrongWithPlaytestId(const FProtokitePlaytestSetupInput& Input)
{
	if (Input.PlaytestId.TrimStartAndEnd().IsEmpty() || (!Input.PlaytestVersionId.IsEmpty() && Input.bPlaytestIdResolvedWithTheseFlockSettings))
	{
		return TOptional<FProtokitePlaytestSetupFinding>();
	}
	FProtokitePlaytestSetupFinding Finding;
	Finding.Fix = EProtokitePlaytestSetupFix::OpenPlaytestSettings;
	if (Input.PlaytestVersionId.IsEmpty())
	{
		Finding.Id = TEXT("Playtest.PlaytestIdNotResolved");
		Finding.Severity = EProtokitePlaytestSetupSeverity::StopsPlaytesting;
		Finding.Title = LOCTEXT("PlaytestIdNotResolved", "Playtest ID is not resolved to a playtest");
		Finding.Detail = FText::Format(LOCTEXT("PlaytestIdNotResolvedDetail", "Playtest ID is '{0}', and the editor has not found that playtest through Flock, so a build joins no playtest, not even the game's newest. The log says what Flock answered. Copy the ID again from the playtest's page in Protokite, check the Flock SDK's API URL and API Key, and open the project while Flock can be reached; or empty Playtest ID, with an ordinary Game Version, to join the game's newest playtest."),
			FText::FromString(Input.PlaytestId));
	}
	else
	{
		Finding.Id = TEXT("Playtest.PlaytestIdResolvedForAnotherGame");
		Finding.Severity = EProtokitePlaytestSetupSeverity::Warning;
		Finding.Title = LOCTEXT("PlaytestIdForAnotherGame", "Playtest ID was resolved with other Flock SDK settings");
		Finding.Detail = FText::Format(LOCTEXT("PlaytestIdForAnotherGameDetail", "Playtest ID '{0}' was found with another API URL or API Key than the Flock SDK has now, and another game or server does not have that playtest. The editor looks for it again when it can reach Flock, and the log says what Flock answered."),
			FText::FromString(Input.PlaytestId));
	}
	return Finding;
}

TArray<FProtokitePlaytestSetupFinding> FProtokitePlaytestSetupStatus::Evaluate(const FProtokitePlaytestSetupInput& Input)
{
	TArray<FProtokitePlaytestSetupFinding> Findings;
	if (!Input.bPlaytestingEnabled)
	{
		return Findings;
	}

	// The URL, with the rule and the words the running game uses, so the editor and the log cannot disagree.
	if (Input.ProtokiteApiUrl.IsEmpty() || !IsUsableProtokiteApiUrl(Input.ProtokiteApiUrl))
	{
		const bool bMissing = Input.ProtokiteApiUrl.IsEmpty();
		FProtokitePlaytestSetupFinding Finding;
		Finding.Id = bMissing ? FName(TEXT("Playtest.ProtokiteApiUrlMissing")) : FName(TEXT("Playtest.ProtokiteApiUrlUnusable"));
		Finding.Severity = EProtokitePlaytestSetupSeverity::StopsPlaytesting;
		Finding.Title = bMissing ? LOCTEXT("UrlMissing", "Protokite API URL is empty") : LOCTEXT("UrlUnusable", "Protokite API URL cannot be used");
		Finding.Detail = bMissing
			? FText::FromString(DescribePlaytestStatus(EProtokitePlaytestStatus::ProtokiteApiUrlMissing))
			: FText::FromString(FString::Printf(TEXT("%s Current value: '%s'."),
				*DescribePlaytestStatus(EProtokitePlaytestStatus::ProtokiteApiUrlUnusable), *Input.ProtokiteApiUrl));
		Finding.Fix = EProtokitePlaytestSetupFix::OpenPlaytestSettings;
		Findings.Add(Finding);
	}

	if (!Input.bFlockAnalyticsEnabled)
	{
		FProtokitePlaytestSetupFinding Finding;
		Finding.Id = TEXT("Playtest.FlockAnalyticsOff");
		Finding.Severity = EProtokitePlaytestSetupSeverity::StopsPlaytesting;
		Finding.Title = LOCTEXT("AnalyticsOff", "The Flock SDK's analytics is off");
		Finding.Detail = LOCTEXT("AnalyticsOffDetail", "A playtest session starts from a Flock session, and the Flock SDK starts none while Analytics Enabled is off, so no playtest session, performance event or exception reaches Protokite. Turn on Analytics Enabled in Project Settings > Plugins > Flock SDK Settings.");
		Finding.Fix = EProtokitePlaytestSetupFix::OpenFlockSettings;
		Findings.Add(Finding);
	}

	// Which playtest a build joins: the one Playtest ID names, whatever Game Version says; then a Game Version that is a
	// playtest's own name; then the newest. An empty Game Version is the Flock SDK's own finding, so it is not repeated.
	if (const TOptional<FProtokitePlaytestSetupFinding> PlaytestId = FindWhatIsWrongWithPlaytestId(Input))
	{
		Findings.Add(PlaytestId.GetValue());
	}
	else if (Input.PlaytestId.TrimStartAndEnd().IsEmpty() && !Input.FlockGameVersion.IsEmpty()
		&& !UProtokitePlaytestSettings::IsAPlaytestVersionName(Input.FlockGameVersion))
	{
		// Meant as a playtest's name and not one letter for letter: the build joins the newest playtest instead of that one.
		const bool bMeantAsAPlaytests = Input.FlockGameVersion.TrimStart().StartsWith(PlaytestVersionPrefix, ESearchCase::IgnoreCase);
		FProtokitePlaytestSetupFinding Finding;
		Finding.Id = bMeantAsAPlaytests ? FName(TEXT("Playtest.NotAPlaytestVersion")) : FName(TEXT("Playtest.JoinsTheNewestPlaytest"));
		Finding.Severity = bMeantAsAPlaytests ? EProtokitePlaytestSetupSeverity::Warning : EProtokitePlaytestSetupSeverity::Info;
		Finding.Title = bMeantAsAPlaytests ? LOCTEXT("NotPlaytestVersion", "Game Version is not a playtest's name, letter for letter")
			: LOCTEXT("JoinsTheNewest", "Builds join the game's newest playtest");
		Finding.Detail = bMeantAsAPlaytests
			? FText::Format(LOCTEXT("NotPlaytestVersionDetail", "The Flock SDK's Game Version is '{0}'. Protokite names a playtest's version {1}<test id>, with {1} in small letters and nothing before it, so this one names no playtest and a build joins the game's newest instead. Paste the ID from the playtest's page in Protokite into Playtest ID, and set Game Version back to the game's own version."),
				FText::FromString(Input.FlockGameVersion), FText::FromString(PlaytestVersionPrefix))
			: LOCTEXT("JoinsTheNewestDetail", "Playtest ID is empty, so a build joins whichever of the game's playtests is newest when it starts. To keep a build on one playtest, paste the ID from its page in Protokite into Playtest ID. Game Version stays the game's own either way.");
		Finding.Fix = EProtokitePlaytestSetupFix::OpenPlaytestSettings;
		Findings.Add(Finding);
	}

	// Only worth saying while a Flock session can start at all; with analytics off the finding above already covers it.
	if (Input.bFlockAnalyticsEnabled && !Input.bFlockAnalyticsAutoStartSession)
	{
		FProtokitePlaytestSetupFinding Finding;
		Finding.Id = TEXT("Playtest.WaitsForStartSession");
		Finding.Severity = EProtokitePlaytestSetupSeverity::Info;
		Finding.Title = LOCTEXT("WaitsForStartSession", "Playtest sessions wait for a Start Session call");
		Finding.Detail = LOCTEXT("WaitsForStartSessionDetail", "Analytics Auto Start Session is off, so a Flock session, and the playtest session with it, starts only when the game calls Start Session after a player signs in.");
		Finding.Fix = EProtokitePlaytestSetupFix::OpenFlockSettings;
		Findings.Add(Finding);
	}
	if (Input.bFlockAnalyticsEnabled && Input.bFlockAnalyticsRequireExplicitConsent)
	{
		// Named for whose consent it is. This build can be waiting on two different answers from the same player, and
		// telling a developer that "consent" is missing without saying which one sends them to the wrong settings page.
		FProtokitePlaytestSetupFinding Finding;
		Finding.Id = TEXT("Playtest.WaitsForFlockAnalyticsConsent");
		Finding.Severity = EProtokitePlaytestSetupSeverity::Info;
		Finding.Title = LOCTEXT("WaitsForConsent", "Playtest sessions wait for the Flock SDK's analytics consent");
		Finding.Detail = LOCTEXT("WaitsForConsentDetail", "Analytics Require Explicit Consent is on, so no Flock session, and no playtest session, starts until the game grants the Flock SDK's analytics consent. That is the game's own consent and a separate question from the playtest's, which the playtest plugin asks itself.");
		Finding.Fix = EProtokitePlaytestSetupFix::OpenFlockSettings;
		Findings.Add(Finding);
	}
	if (Input.bAskThePlayerForPlaytestConsent)
	{
		FProtokitePlaytestSetupFinding Finding;
		Finding.Id = TEXT("Playtest.AsksThePlayerWhatToCollect");
		Finding.Severity = EProtokitePlaytestSetupSeverity::Info;
		Finding.Title = LOCTEXT("AsksThePlayer", "The playtest asks the player what it may collect");
		Finding.Detail = LOCTEXT("AsksThePlayerDetail", "Ask The Player For Playtest Consent is on, so this launch collects nothing until the player answers the playtest's own question, drawn over the game once the playtest loads: the screen and play data, either one on its own, or nothing at all. Answer it in a Development build's console with ProtokitePlaytest.AnswerConsent video_and_play_data, or turn the setting off for a build whose players are asked another way.");
		Finding.Fix = EProtokitePlaytestSetupFix::OpenPlaytestSettings;
		Findings.Add(Finding);
	}

	// Most serious first, and otherwise in the order above.
	Findings.StableSort([](const FProtokitePlaytestSetupFinding& A, const FProtokitePlaytestSetupFinding& B)
	{
		return static_cast<uint8>(A.Severity) > static_cast<uint8>(B.Severity);
	});
	return Findings;
}

#undef LOCTEXT_NAMESPACE
