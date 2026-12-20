// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Framework/Text/TextLayout.h"
#include "Layout/FlowDirection.h"
#include "ProtokitePlaytestSettings.h"

/**
 * Every fixed text the plugin's own panels draw: the consent question, its "What's collected?" pop-up, the feedback
 * form's own labels and the session-ended screen. One list, so a text added here has to be given in every language
 * before the plugin builds.
 *
 * Texts a studio wrote on Protokite (a form's title and description, its questions, their help and their options) are
 * not here. They are drawn as written, in whichever language they were written.
 */
enum class EProtokitePlaytestPanelText : uint8
{
	ConsentHeading,
	ConsentExplanation,
	ConsentYes,
	ConsentNotNow,
	WhatIsCollectedLink,
	WhatIsCollectedTitle,
	ScreenTitle,
	ScreenExplanation,
	HowItRunsTitle,
	HowItRunsExplanation,
	WhoSeesItTitle,
	WhoSeesItExplanation,
	NotNowTitle,
	NotNowExplanation,
	OtherChoicesTitle,
	OtherChoicesExplanation,
	AnswerTitle,
	AnswerKept,
	AnswerAskedOnEveryLaunch,
	Back,
	FormTitle,
	Close,
	Send,
	ProblemNeeded,
	/** Names the rating's range: {0} is the lowest rating and {1} the highest, for FString::Format. */
	ProblemRating,
	ProblemOption,
	ProblemsNote,
	ChooseOne,
	UploadRecording,
	UploadRecordingExplanation,
	RecordingOnItsWay,
	SessionEndedTitle,
	SessionEndedText,
	/** The feedback form's language switch: the other language's name, in its own letters. */
	LanguageSwitch,
	Count,
};

namespace ProtokitePlaytestPanelTexts
{
	/** One of the plugin's own texts, in the given language. */
	const TCHAR* Get(EProtokitePlaytestPanelText Text, EProtokitePlaytestTextLanguage Language);

	/** The same, as the FText a Slate widget takes. */
	inline FText GetText(EProtokitePlaytestPanelText Text, EProtokitePlaytestTextLanguage Language)
	{
		return FText::FromString(Get(Text, Language));
	}

	/** The language this project's settings pick: Text Language. It never follows the machine's or the game's own. */
	EProtokitePlaytestTextLanguage GetLanguage();

	/**
	 * Which side a text that is not the plugin's own starts from: what a studio wrote on Protokite and what a player types.
	 * Slate aligns a line by the language it is written in, so in an Arabic panel an English question would sit on the
	 * left, away from everything else. There it is held to the right, in its own reading order. English is Slate's default.
	 */
	inline ETextJustify::Type GetJustification(EProtokitePlaytestTextLanguage Language)
	{
		return Language == EProtokitePlaytestTextLanguage::Arabic ? ETextJustify::InvariantRight : ETextJustify::Left;
	}

	/**
	 * How a panel in the given language is laid out. Arabic is read right to left, so its panel is laid out right to left
	 * too: Slate then mirrors every row, alignment and margin under it. English leaves the panel as the game lays it out,
	 * which is how it was drawn before there was a language to pick.
	 */
	inline EFlowDirectionPreference GetFlowDirection(EProtokitePlaytestTextLanguage Language)
	{
		return Language == EProtokitePlaytestTextLanguage::Arabic ? EFlowDirectionPreference::RightToLeft : EFlowDirectionPreference::Inherit;
	}
}
