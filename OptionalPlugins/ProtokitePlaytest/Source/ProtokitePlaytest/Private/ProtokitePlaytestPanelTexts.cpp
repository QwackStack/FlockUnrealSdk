// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "ProtokitePlaytestPanelTexts.h"

namespace
{
	// One text a line in each list, in the order of EProtokitePlaytestPanelText. The number before a text is its number in
	// the table of Documentation/playtesting.md ("Every text in both languages"), where the Arabic can be read; sw is the
	// form's language switch, given under that table.
	//
	// The Arabic is written as universal character names (a backslash, u and four hex digits for each letter) and never
	// as the letters themselves. This file then stays ASCII, so the text a player reads does not depend on a compiler's
	// source character set, on an editor's encoding or on anything that rewrites files on the way to a build: an escape
	// cannot arrive as a different letter. The engine's own fonts draw it: Roboto has no Arabic, so Slate falls back to
	// the Arabic font the engine ships, which has one weight.
	const TCHAR* const EnglishTexts[] = {
		/* 1   ConsentHeading */ TEXT("Help the developers improve this game?"),
		/* 2   ConsentExplanation */ TEXT("We may record your screen and how the game runs while you play. Only the game's developers see it."),
		/* 3   ConsentYes */ TEXT("Yes, help the developers"),
		/* 4   ConsentNotNow */ TEXT("Not now"),
		/* 5   WhatIsCollectedLink */ TEXT("What's collected?"),
		/* 6   WhatIsCollectedTitle */ TEXT("What's collected"),
		/* 7   ScreenTitle */ TEXT("Your screen"),
		/* 8   ScreenExplanation */ TEXT("A video of your screen while you play, if this game records one."),
		/* 9   HowItRunsTitle */ TEXT("How the game runs"),
		/* 10  HowItRunsExplanation */ TEXT("Frame rate, memory and the levels you load."),
		/* 11  WhoSeesItTitle */ TEXT("Who sees it"),
		/* 12  WhoSeesItExplanation */ TEXT("Only the game's developers, to find what to fix."),
		/* 13  NotNowTitle */ TEXT("Not now"),
		/* 14  NotNowExplanation */ TEXT("Nothing is recorded or sent. Feedback you choose to send still reaches the developers."),
		/* 15  OtherChoicesTitle */ TEXT("Your other choices"),
		/* 16  OtherChoicesExplanation */ TEXT("This does not change any privacy choice the game asks you about."),
		/* 17  AnswerTitle */ TEXT("Your answer"),
		/* 18  AnswerKept */ TEXT("Saved on this device for next time."),
		/* 18b AnswerAskedOnEveryLaunch */ TEXT("Asked again every time the game starts."),
		/* 19  Back */ TEXT("Back"),
		/* 20  FormTitle */ TEXT("Feedback"),
		/* 21  Close */ TEXT("Close"),
		/* 22  Send */ TEXT("Send"),
		/* 23  ProblemNeeded */ TEXT("This one is needed."),
		/* 24  ProblemRating */ TEXT("Choose a rating from {0} to {1}."),
		/* 25  ProblemOption */ TEXT("Choose one of the options given."),
		/* 26  ProblemsNote */ TEXT("Some answers need a look: see the notes above, then send again."),
		/* 27  ChooseOne */ TEXT("Choose one"),
		/* 28  UploadRecording */ TEXT("Upload your recording"),
		/* 29  UploadRecordingExplanation */ TEXT("Stops recording for the rest of this session and sends what was recorded."),
		/* 30  RecordingOnItsWay */ TEXT("Your video is on its way. Recording has stopped for the rest of this session."),
		/* 31  SessionEndedTitle */ TEXT("Thanks for playing"),
		/* 32  SessionEndedText */ TEXT("This session has ended."),
		/* sw  LanguageSwitch */ TEXT("\u0627\u0644\u0639\u0631\u0628\u064A\u0629"),
	};

	const TCHAR* const ArabicTexts[] = {
		/* 1   ConsentHeading */ TEXT("\u0647\u0644 \u062A\u0631\u063A\u0628 \u0641\u064A \u0645\u0633\u0627\u0639\u062F\u0629 \u0627\u0644\u0645\u0637\u0648\u0631\u064A\u0646 \u0639\u0644\u0649 \u062A\u062D\u0633\u064A\u0646 \u0647\u0630\u0647 \u0627\u0644\u0644\u0639\u0628\u0629\u061F"),
		/* 2   ConsentExplanation */ TEXT("\u0642\u062F \u0646\u0633\u062C\u0644 \u0634\u0627\u0634\u062A\u0643 \u0648\u0623\u062F\u0627\u0621 \u0627\u0644\u0644\u0639\u0628\u0629 \u0623\u062B\u0646\u0627\u0621 \u0627\u0644\u0644\u0639\u0628\u060C \u0648\u0644\u0627 \u064A\u0637\u0644\u0639 \u0639\u0644\u0649 \u0630\u0644\u0643 \u0625\u0644\u0627 \u0645\u0637\u0648\u0631\u0648 \u0627\u0644\u0644\u0639\u0628\u0629."),
		/* 3   ConsentYes */ TEXT("\u0646\u0639\u0645\u060C \u0623\u0631\u063A\u0628 \u0641\u064A \u0627\u0644\u0645\u0633\u0627\u0639\u062F\u0629"),
		/* 4   ConsentNotNow */ TEXT("\u0644\u064A\u0633 \u0627\u0644\u0622\u0646"),
		/* 5   WhatIsCollectedLink */ TEXT("\u0645\u0627 \u0627\u0644\u0630\u064A \u0646\u062C\u0645\u0639\u0647\u061F"),
		/* 6   WhatIsCollectedTitle */ TEXT("\u0645\u0627 \u0627\u0644\u0630\u064A \u0646\u062C\u0645\u0639\u0647"),
		/* 7   ScreenTitle */ TEXT("\u0634\u0627\u0634\u062A\u0643"),
		/* 8   ScreenExplanation */ TEXT("\u0641\u064A\u062F\u064A\u0648 \u0644\u0634\u0627\u0634\u062A\u0643 \u0623\u062B\u0646\u0627\u0621 \u0627\u0644\u0644\u0639\u0628\u060C \u0625\u0646 \u0643\u0627\u0646\u062A \u0627\u0644\u0644\u0639\u0628\u0629 \u062A\u0633\u062C\u0644 \u0630\u0644\u0643."),
		/* 9   HowItRunsTitle */ TEXT("\u0623\u062F\u0627\u0621 \u0627\u0644\u0644\u0639\u0628\u0629"),
		/* 10  HowItRunsExplanation */ TEXT("\u0645\u0639\u062F\u0644 \u0627\u0644\u0625\u0637\u0627\u0631\u0627\u062A \u0648\u0627\u0633\u062A\u0647\u0644\u0627\u0643 \u0627\u0644\u0630\u0627\u0643\u0631\u0629 \u0648\u0627\u0644\u0645\u0631\u0627\u062D\u0644 \u0627\u0644\u062A\u064A \u062A\u062F\u062E\u0644\u0647\u0627."),
		/* 11  WhoSeesItTitle */ TEXT("\u0645\u0646 \u064A\u0637\u0644\u0639 \u0639\u0644\u064A\u0647\u0627"),
		/* 12  WhoSeesItExplanation */ TEXT("\u0645\u0637\u0648\u0631\u0648 \u0627\u0644\u0644\u0639\u0628\u0629 \u0641\u0642\u0637\u060C \u0644\u0645\u0639\u0631\u0641\u0629 \u0645\u0627 \u064A\u062D\u062A\u0627\u062C \u0625\u0644\u0649 \u0625\u0635\u0644\u0627\u062D."),
		/* 13  NotNowTitle */ TEXT("\u0644\u064A\u0633 \u0627\u0644\u0622\u0646"),
		/* 14  NotNowExplanation */ TEXT("\u0644\u0646 \u0646\u0633\u062C\u0644 \u0623\u0648 \u0646\u0631\u0633\u0644 \u0623\u064A \u0634\u064A\u0621. \u0627\u0644\u0645\u0644\u0627\u062D\u0638\u0627\u062A \u0627\u0644\u062A\u064A \u062A\u062E\u062A\u0627\u0631 \u0625\u0631\u0633\u0627\u0644\u0647\u0627 \u062A\u0635\u0644 \u0625\u0644\u0649 \u0627\u0644\u0645\u0637\u0648\u0631\u064A\u0646."),
		/* 15  OtherChoicesTitle */ TEXT("\u062E\u064A\u0627\u0631\u0627\u062A\u0643 \u0627\u0644\u0623\u062E\u0631\u0649"),
		/* 16  OtherChoicesExplanation */ TEXT("\u0644\u0627 \u064A\u0624\u062B\u0631 \u0647\u0630\u0627 \u0641\u064A \u0623\u064A \u062E\u064A\u0627\u0631 \u0622\u062E\u0631 \u0644\u0644\u062E\u0635\u0648\u0635\u064A\u0629 \u062A\u0639\u0631\u0636\u0647 \u0639\u0644\u064A\u0643 \u0627\u0644\u0644\u0639\u0628\u0629."),
		/* 17  AnswerTitle */ TEXT("\u0625\u062C\u0627\u0628\u062A\u0643"),
		/* 18  AnswerKept */ TEXT("\u0646\u062D\u0641\u0638\u0647\u0627 \u0639\u0644\u0649 \u0647\u0630\u0627 \u0627\u0644\u062C\u0647\u0627\u0632 \u0644\u0644\u0645\u0631\u0627\u062A \u0627\u0644\u0642\u0627\u062F\u0645\u0629."),
		/* 18b AnswerAskedOnEveryLaunch */ TEXT("\u0646\u0633\u0623\u0644\u0643 \u0645\u0646 \u062C\u062F\u064A\u062F \u0641\u064A \u0643\u0644 \u0645\u0631\u0629 \u062A\u0628\u062F\u0623 \u0641\u064A\u0647\u0627 \u0627\u0644\u0644\u0639\u0628\u0629."),
		/* 19  Back */ TEXT("\u0631\u062C\u0648\u0639"),
		/* 20  FormTitle */ TEXT("\u0631\u0623\u064A\u0643"),
		/* 21  Close */ TEXT("\u0625\u063A\u0644\u0627\u0642"),
		/* 22  Send */ TEXT("\u0625\u0631\u0633\u0627\u0644"),
		/* 23  ProblemNeeded */ TEXT("\u0647\u0630\u0627 \u0627\u0644\u062D\u0642\u0644 \u0645\u0637\u0644\u0648\u0628."),
		/* 24  ProblemRating */ TEXT("\u0627\u062E\u062A\u0631 \u062A\u0642\u064A\u064A\u0645\u0627\u064B \u0645\u0646 {0} \u0625\u0644\u0649 {1}."),
		/* 25  ProblemOption */ TEXT("\u0627\u062E\u062A\u0631 \u0623\u062D\u062F \u0627\u0644\u062E\u064A\u0627\u0631\u0627\u062A \u0627\u0644\u0645\u062A\u0627\u062D\u0629."),
		/* 26  ProblemsNote */ TEXT("\u0628\u0639\u0636 \u0627\u0644\u0625\u062C\u0627\u0628\u0627\u062A \u062A\u062D\u062A\u0627\u062C \u0625\u0644\u0649 \u0645\u0631\u0627\u062C\u0639\u0629. \u0627\u0646\u0638\u0631 \u0625\u0644\u0649 \u0627\u0644\u062A\u0646\u0628\u064A\u0647\u0627\u062A \u0623\u0639\u0644\u0627\u0647 \u062B\u0645 \u0623\u0639\u062F \u0627\u0644\u0625\u0631\u0633\u0627\u0644."),
		/* 27  ChooseOne */ TEXT("\u0627\u062E\u062A\u0631 \u062E\u064A\u0627\u0631\u0627\u064B"),
		/* 28  UploadRecording */ TEXT("\u0631\u0641\u0639 \u0627\u0644\u062A\u0633\u062C\u064A\u0644"),
		/* 29  UploadRecordingExplanation */ TEXT("\u064A\u0648\u0642\u0641 \u0627\u0644\u062A\u0633\u062C\u064A\u0644 \u0644\u0628\u0642\u064A\u0629 \u0647\u0630\u0647 \u0627\u0644\u062C\u0644\u0633\u0629 \u0648\u064A\u0631\u0633\u0644 \u0645\u0627 \u062A\u0645 \u062A\u0633\u062C\u064A\u0644\u0647."),
		/* 30  RecordingOnItsWay */ TEXT("\u062C\u0627\u0631\u064D \u0625\u0631\u0633\u0627\u0644 \u0627\u0644\u0641\u064A\u062F\u064A\u0648. \u062A\u0648\u0642\u0641 \u0627\u0644\u062A\u0633\u062C\u064A\u0644 \u0644\u0628\u0642\u064A\u0629 \u0647\u0630\u0647 \u0627\u0644\u062C\u0644\u0633\u0629."),
		/* 31  SessionEndedTitle */ TEXT("\u0634\u0643\u0631\u0627\u064B \u0639\u0644\u0649 \u0627\u0644\u0644\u0639\u0628"),
		/* 32  SessionEndedText */ TEXT("\u0627\u0646\u062A\u0647\u062A \u0647\u0630\u0647 \u0627\u0644\u062C\u0644\u0633\u0629."),
		/* sw  LanguageSwitch */ TEXT("English"),
	};

	static_assert(UE_ARRAY_COUNT(EnglishTexts) == static_cast<int32>(EProtokitePlaytestPanelText::Count), "Every panel text needs its English.");
	static_assert(UE_ARRAY_COUNT(ArabicTexts) == static_cast<int32>(EProtokitePlaytestPanelText::Count), "Every panel text needs its Arabic.");
}

const TCHAR* ProtokitePlaytestPanelTexts::Get(EProtokitePlaytestPanelText Text, EProtokitePlaytestTextLanguage Language)
{
	const int32 Index = static_cast<int32>(Text);
	return Language == EProtokitePlaytestTextLanguage::Arabic ? ArabicTexts[Index] : EnglishTexts[Index];
}

EProtokitePlaytestTextLanguage ProtokitePlaytestPanelTexts::GetLanguage()
{
	return GetDefault<UProtokitePlaytestSettings>()->TextLanguage;
}
