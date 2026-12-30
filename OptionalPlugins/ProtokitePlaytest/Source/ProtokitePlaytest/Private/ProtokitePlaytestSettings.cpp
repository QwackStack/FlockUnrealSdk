// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "ProtokitePlaytestSettings.h"

#include "ProtokitePlaytestText.h"

bool UProtokitePlaytestSettings::IsAPlaytestVersionName(const FString& GameVersion)
{
	return GameVersion.StartsWith(PlaytestVersionPrefix, ESearchCase::CaseSensitive) && GameVersion.Len() > FCString::Strlen(PlaytestVersionPrefix);
}

FString UProtokitePlaytestSettings::GetPlaytestVersionId() const
{
	// As long as every ID Flock gives out.
	constexpr int32 FlockIdLength = 26;
	// Compared letter for letter, spaces around it apart: an ID typed since has not been resolved.
	const bool bResolved = ChoosesAPlaytest()
		&& PlaytestId.TrimStartAndEnd().Equals(ResolvedFromPlaytestId.TrimStartAndEnd(), ESearchCase::CaseSensitive)
		&& ResolvedPlaytestVersionId.Len() == FlockIdLength && !ProtokitePlaytestText::ContainsWhitespace(ResolvedPlaytestVersionId);
	return bResolved ? ResolvedPlaytestVersionId : FString();
}
