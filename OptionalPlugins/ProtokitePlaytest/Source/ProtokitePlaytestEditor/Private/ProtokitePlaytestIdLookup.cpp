// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "ProtokitePlaytestIdLookup.h"

#include "Config/FlockConfig.h"
#include "FlockInitConfig.h"
#include "FlockLogger.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Http/FlockHttpClient.h"
#include "Http/FlockProviderBase.h"
#include "Http/FlockResult.h"
#include "Misc/SecureHash.h"
#include "Models/FlockGameModels.h"
#include "ProtokitePlaytestEditorLog.h"
#include "ProtokitePlaytestSettings.h"
#include "Version/FlockVersionResolver.h"
#include "Widgets/Notifications/SNotificationList.h"

#define LOCTEXT_NAMESPACE "ProtokitePlaytestIdLookup"

namespace
{
	/** As long as every ID Flock and Protokite give out. */
	constexpr int32 PlaytestIdLength = 26;

	using FVersionResult = TFlockResult<FFlockGameVersionSchema>;
	using FOnPlaytestIdAnswer = TFunction<void(const FProtokitePlaytestIdAnswer&)>;

	const TCHAR* const WhereTheIdIs = TEXT("Copy the ID again from the playtest's page in Protokite, and check that API Key in Project Settings > Plugins > Flock SDK Settings is this game's.");

	FProtokitePlaytestIdAnswer FoundPlaytest(const FString& VersionId)
	{
		FProtokitePlaytestIdAnswer Answer;
		Answer.Result = FProtokitePlaytestIdAnswer::EResult::Found;
		Answer.VersionId = VersionId;
		return Answer;
	}

	FProtokitePlaytestIdAnswer NoPlaytest(const FString& Why)
	{
		FProtokitePlaytestIdAnswer Answer;
		Answer.Result = FProtokitePlaytestIdAnswer::EResult::NoPlaytest;
		Answer.Why = FString::Printf(TEXT("%s %s"), *Why, WhereTheIdIs);
		return Answer;
	}

	FProtokitePlaytestIdAnswer CouldNotAsk(const FString& Why)
	{
		FProtokitePlaytestIdAnswer Answer;
		Answer.Why = Why;
		return Answer;
	}

	/** A version Flock answered with, whose ID can be sent. */
	bool HasAUsableId(const FFlockGameVersionSchema& Version)
	{
		return FProtokitePlaytestIdLookup::FindIdIn(Version.Id).Equals(Version.Id, ESearchCase::CaseSensitive) && !Version.Id.IsEmpty();
	}

	FProtokitePlaytestIdAnswer AnswerWithoutAVersion()
	{
		return CouldNotAsk(TEXT("Flock's answer named no version. Check that API URL in Project Settings > Plugins > Flock SDK Settings points at the Flock API, and nothing on the network answers for it."));
	}
}

FString FProtokitePlaytestIdLookup::FindIdIn(const FString& Typed)
{
	FString Id = Typed.TrimStartAndEnd();
	Id.RemoveFromStart(UProtokitePlaytestSettings::PlaytestVersionPrefix, ESearchCase::IgnoreCase);
	if (Id.Len() != PlaytestIdLength)
	{
		return FString();
	}
	for (const TCHAR Letter : Id)
	{
		const bool bLetterOrDigit = (Letter >= TEXT('0') && Letter <= TEXT('9')) || (Letter >= TEXT('A') && Letter <= TEXT('Z'))
			|| (Letter >= TEXT('a') && Letter <= TEXT('z'));
		if (!bLetterOrDigit)
		{
			return FString();
		}
	}
	return Id.ToUpper();
}

void FProtokitePlaytestIdLookup::Find(const TSharedRef<FFlockHttpClient>& Client, const FString& ApiUrl, const FString& ApiKey,
	const FString& Typed, FOnPlaytestIdAnswer OnAnswer)
{
	const FString Id = FindIdIn(Typed);
	if (Id.IsEmpty())
	{
		OnAnswer(NoPlaytest(FString::Printf(TEXT("'%s' is not an ID: one is %d letters and digits."), *Typed, PlaytestIdLength)));
		return;
	}

	TMap<FString, FString> KeyHeader;
	KeyHeader.Add(TEXT("X-Flock-API-Key"), ApiKey);

	// By the name Protokite gives the test's version first. A version's ID has none, which is no fault to log.
	const FFlockExpectedAnswerScope Expected(TEXT("game_version.game_version_by_name_not_found"));
	Client->Get<FFlockGameVersionSchema>(FFlockVersionResolver::ByNameUrl(ApiUrl, UProtokitePlaytestSettings::PlaytestVersionPrefix + Id), KeyHeader,
		[Client, ApiUrl, KeyHeader, Id, OnAnswer](FVersionResult ByTestId)
		{
			if (ByTestId.bSuccess)
			{
				OnAnswer(HasAUsableId(ByTestId.Value) ? FoundPlaytest(ByTestId.Value.Id) : AnswerWithoutAVersion());
				return;
			}
			// Only the route's own answer means there is none: a proxy's 404, a refused key or no answer says nothing about the ID.
			if (ByTestId.Error.ErrorCode != EFlockErrorCode::GameVersionGameVersionByNameNotFound)
			{
				OnAnswer(CouldNotAsk(ByTestId.Error.ToDisplayText()));
				return;
			}

			TMap<FString, FString> Headers = KeyHeader;
			Headers.Add(TEXT("X-Game-Version-ID"), Id);
			Client->Get<FFlockGameVersionSchema>(FFlockVersionResolver::VersionedUrl(ApiUrl, TEXT("game_version")), Headers,
				[Client, ApiUrl, KeyHeader, Id, OnAnswer](FVersionResult ByVersionId)
				{
					if (!ByVersionId.bSuccess)
					{
						OnAnswer(ByVersionId.Error.ErrorCode == EFlockErrorCode::GameVersionGameVersionNotFound
							? NoPlaytest(FString::Printf(TEXT("Flock has no playtest with the ID %s."), *Id))
							: CouldNotAsk(ByVersionId.Error.ToDisplayText()));
						return;
					}
					const FFlockGameVersionSchema Version = ByVersionId.Value;
					if (!HasAUsableId(Version))
					{
						OnAnswer(AnswerWithoutAVersion());
						return;
					}
					if (!UProtokitePlaytestSettings::IsAPlaytestVersionName(Version.Name))
					{
						OnAnswer(NoPlaytest(FString::Printf(TEXT("%s is the ID of the game version '%s', which is not a playtest's."), *Id, *Version.Name)));
						return;
					}
					// Only by name is every Flock server sure to look in the API Key's own game alone.
					Client->Get<FFlockGameVersionSchema>(FFlockVersionResolver::ByNameUrl(ApiUrl, Version.Name), KeyHeader,
						[Version, OnAnswer](FVersionResult InThisGame)
						{
							const bool bSame = InThisGame.bSuccess && InThisGame.Value.Id.Equals(Version.Id, ESearchCase::CaseSensitive);
							const bool bAnswered = InThisGame.bSuccess ? HasAUsableId(InThisGame.Value)
								: InThisGame.Error.ErrorCode == EFlockErrorCode::GameVersionGameVersionByNameNotFound;
							if (!bAnswered)
							{
								OnAnswer(InThisGame.bSuccess ? AnswerWithoutAVersion() : CouldNotAsk(InThisGame.Error.ToDisplayText()));
								return;
							}
							OnAnswer(bSame ? FoundPlaytest(Version.Id)
								: NoPlaytest(FString::Printf(TEXT("The playtest %s is another game's."), *Version.Name)));
						});
				});
		});
}

FString FProtokitePlaytestIdLookup::MakeFlockSettingsFingerprint(const UFlockConfig& Flock)
{
	const FTCHARToUTF8 Text(*(FFlockInitConfig::TrimApiUrl(Flock.ApiUrl) + TEXT("\n") + Flock.ApiKey.TrimStartAndEnd()));
	return FSHA1::HashBuffer(Text.Get(), Text.Length()).ToString();
}

bool FProtokitePlaytestIdLookup::NeedsResolving(const UProtokitePlaytestSettings& Playtest, const UFlockConfig& Flock)
{
	return Playtest.ChoosesAPlaytest() && (Playtest.GetPlaytestVersionId().IsEmpty()
		|| !Playtest.ResolvedWithFlockSettings.Equals(MakeFlockSettingsFingerprint(Flock), ESearchCase::IgnoreCase));
}

bool FProtokitePlaytestIdLookup::Apply(UProtokitePlaytestSettings& Playtest, const UFlockConfig& Flock, const FString& AskedFor,
	const FString& AskedWithFlockSettings, const FProtokitePlaytestIdAnswer& Answer)
{
	if (Answer.Result == FProtokitePlaytestIdAnswer::EResult::CouldNotAsk || !Playtest.PlaytestId.Equals(AskedFor, ESearchCase::CaseSensitive)
		|| !MakeFlockSettingsFingerprint(Flock).Equals(AskedWithFlockSettings, ESearchCase::IgnoreCase))
	{
		return false;
	}
	const bool bFound = Answer.Result == FProtokitePlaytestIdAnswer::EResult::Found;
	const FString From = bFound ? AskedFor : FString();
	const FString With = bFound ? AskedWithFlockSettings : FString();
	const bool bChanged = !Playtest.ResolvedPlaytestVersionId.Equals(Answer.VersionId, ESearchCase::CaseSensitive)
		|| !Playtest.ResolvedFromPlaytestId.Equals(From, ESearchCase::CaseSensitive)
		|| !Playtest.ResolvedWithFlockSettings.Equals(With, ESearchCase::IgnoreCase);
	Playtest.ResolvedPlaytestVersionId = Answer.VersionId;
	Playtest.ResolvedFromPlaytestId = From;
	Playtest.ResolvedWithFlockSettings = With;
	return bChanged;
}

void FProtokitePlaytestIdLookup::ResolveTheProjects()
{
	const UFlockConfig* Flock = GetDefault<UFlockConfig>();
	const FString AskedFor = GetDefault<UProtokitePlaytestSettings>()->PlaytestId;
	if (AskedFor.TrimStartAndEnd().IsEmpty() || Flock->ApiUrl.IsEmpty() || Flock->ApiKey.IsEmpty())
	{
		// Without a key there is no game to look in; the Flock SDK's own setup check says so.
		return;
	}

	const FString AskedWith = MakeFlockSettingsFingerprint(*Flock);
	const TSharedRef<FFlockHttpClient> Client = FFlockHttpClient::CreateDefault(Flock->HttpTimeoutSeconds,
		MakeShared<FFlockUnrealLogger>(Flock->bEnableDebugLogs));
	Find(Client, Flock->ApiUrl, Flock->ApiKey, AskedFor, [AskedFor, AskedWith](const FProtokitePlaytestIdAnswer& Answer)
	{
		UProtokitePlaytestSettings* Playtest = GetMutableDefault<UProtokitePlaytestSettings>();
		const UFlockConfig* FlockNow = GetDefault<UFlockConfig>();
		if (!Playtest->PlaytestId.Equals(AskedFor, ESearchCase::CaseSensitive)
			|| !MakeFlockSettingsFingerprint(*FlockNow).Equals(AskedWith, ESearchCase::IgnoreCase))
		{
			// Changed while Flock was asked, and asked about again then.
			return;
		}
		const bool bSaved = !Apply(*Playtest, *FlockNow, AskedFor, AskedWith, Answer) || Playtest->TryUpdateDefaultConfigFile();
		const bool bFound = Answer.Result == FProtokitePlaytestIdAnswer::EResult::Found;
		FText Said;
		if (!bSaved)
		{
			Said = LOCTEXT("NotSaved", "Protokite Playtest: what Playtest ID was resolved to could not be saved in Config/DefaultGame.ini, so a packaged build does not have it. Check the file out of source control or make it writable, then change Playtest ID again.");
			UE_LOG(LogProtokitePlaytestEditor, Warning, TEXT("%s"), *Said.ToString());
		}
		else if (bFound)
		{
			Said = FText::Format(LOCTEXT("Found", "Protokite Playtest: Playtest ID found. The next game to start joins the playtest of version {0}."), FText::FromString(Answer.VersionId));
			UE_LOG(LogProtokitePlaytestEditor, Log, TEXT("%s"), *Said.ToString());
		}
		else
		{
			Said = Playtest->GetPlaytestVersionId().IsEmpty()
				? FText::Format(LOCTEXT("NotFound", "Protokite Playtest: Playtest ID is not resolved, so a build joins no playtest. {0}"), FText::FromString(Answer.Why))
				: FText::Format(LOCTEXT("NotChecked", "Protokite Playtest: Playtest ID could not be checked, so what it was resolved to before is kept. {0}"), FText::FromString(Answer.Why));
			UE_LOG(LogProtokitePlaytestEditor, Warning, TEXT("%s"), *Said.ToString());
		}
		FNotificationInfo Info(Said);
		const bool bAllWell = bFound && bSaved;
		Info.ExpireDuration = bAllWell ? 5.f : 10.f;
		if (const TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info))
		{
			Item->SetCompletionState(bAllWell ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
		}
	});
}

#undef LOCTEXT_NAMESPACE
