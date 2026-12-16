// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"
#include "Misc/FlockEngineCompat.h"

#if WITH_AUTOMATION_TESTS

#include "ProtokitePlaytestConfig.h"
#include "ProtokitePlaytestFormAnswers.h"
#include "ProtokitePlaytestPanelTexts.h"
#include "ProtokitePlaytestSettings.h"
#include "SProtokitePlaytestConsentWidget.h"
#include "SProtokitePlaytestFormWidget.h"
#include "Tests/ProtokitePlaytestSubsystemTestSupport.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"

namespace
{
	using EText = EProtokitePlaytestPanelText;
	using ELanguage = EProtokitePlaytestTextLanguage;

	/** Sets Text Language for one test and puts the previous value back when it ends. */
	struct FScopedTextLanguage
	{
		UProtokitePlaytestSettings* Settings = GetMutableDefault<UProtokitePlaytestSettings>();
		ELanguage Saved = Settings->TextLanguage;

		explicit FScopedTextLanguage(ELanguage Language) { Settings->TextLanguage = Language; }
		~FScopedTextLanguage() { Settings->TextLanguage = Saved; }
	};

	/** A form with one question of each kind that can be answered wrongly, the first of them needed. */
	FProtokitePlaytestForm MakeFormWithARequiredQuestion()
	{
		FProtokitePlaytestFormField Needed;
		Needed.Id = TEXT("steps");
		Needed.Type = ProtokitePlaytestFormFieldTypes::Text;
		Needed.Label = TEXT("Steps to reproduce");
		Needed.Required = true;

		FProtokitePlaytestFormField Rating;
		Rating.Id = TEXT("rating");
		Rating.Type = ProtokitePlaytestFormFieldTypes::Rating;
		Rating.Label = TEXT("How was it?");
		Rating.Required = false;

		FProtokitePlaytestFormField Select;
		Select.Id = TEXT("category");
		Select.Type = ProtokitePlaytestFormFieldTypes::Select;
		Select.Label = TEXT("What is this about?");
		Select.Required = false;
		Select.Options = { TEXT("Bug"), TEXT("Other") };

		FProtokitePlaytestForm Form;
		Form.Id = TEXT("form-1");
		Form.Fields = { Needed, Rating, Select };
		return Form;
	}

	bool HasArabicLetters(const FString& Text)
	{
		for (const TCHAR Letter : Text)
		{
			if (Letter >= 0x0621 && Letter <= 0x064A)
			{
				return true;
			}
		}
		return false;
	}

	/** Digits as Arabic and Persian write them, which these texts never use. */
	bool HasEasternDigits(const FString& Text)
	{
		for (const TCHAR Letter : Text)
		{
			if ((Letter >= 0x0660 && Letter <= 0x0669) || (Letter >= 0x06F0 && Letter <= 0x06F9))
			{
				return true;
			}
		}
		return false;
	}
}

/**
 * Every text the panels draw exists in both languages. A text added in English alone would put an English line in an
 * Arabic panel, or nothing at all, and no player-facing wording may be left to chance.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestTextsBothLanguagesTest,
	"Protokite.Playtest.Texts.EveryTextIsInBothLanguages",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestTextsBothLanguagesTest::RunTest(const FString& Parameters)
{
	for (int32 Index = 0; Index < static_cast<int32>(EText::Count); ++Index)
	{
		const FString English = ProtokitePlaytestPanelTexts::Get(static_cast<EText>(Index), ELanguage::English);
		const FString Arabic = ProtokitePlaytestPanelTexts::Get(static_cast<EText>(Index), ELanguage::Arabic);
		const FString Which = FString::Printf(TEXT("Text %d (%s)"), Index, *English);

		TestFalse(*(Which + TEXT(": has English")), English.IsEmpty());
		if (static_cast<EText>(Index) == EText::LanguageSwitch)
		{
			// The form's language switch names the other language in its own letters: its two columns are the other way round.
			TestTrue(*(Which + TEXT(": the English form's switch is in Arabic letters")), HasArabicLetters(English));
			TestFalse(*(Which + TEXT(": the Arabic form's switch has no Arabic letter")), HasArabicLetters(Arabic));
		}
		else
		{
			TestFalse(*(Which + TEXT(": the English has no Arabic letter")), HasArabicLetters(English));
			TestTrue(*(Which + TEXT(": has Arabic")), HasArabicLetters(Arabic));
		}
		// Digits stay Western in the Arabic, so a rating reads 1 to 5 in both.
		TestFalse(*(Which + TEXT(": the Arabic keeps Western digits")), HasEasternDigits(Arabic));
	}

	// The wording a build has always shown is the English list's, letter for letter.
	TestEqualSensitive(TEXT("The question"), ProtokitePlaytestPanelTexts::Get(EText::ConsentHeading, ELanguage::English),
		TEXT("Help the developers improve this game?"));
	TestEqualSensitive(TEXT("The form's own title"), ProtokitePlaytestPanelTexts::Get(EText::FormTitle, ELanguage::English), TEXT("Feedback"));
	TestEqualSensitive(TEXT("The session-ended screen"), ProtokitePlaytestPanelTexts::Get(EText::SessionEndedText, ELanguage::English),
		TEXT("This session has ended."));
	return true;
}

/**
 * Text Language picks the language, and nothing else does: English unless the project says Arabic. The problems a form's
 * answers have are named in that language too, since the form draws them as they come.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestTextsSettingTest,
	"Protokite.Playtest.Texts.TheSettingPicksTheLanguage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestTextsSettingTest::RunTest(const FString& Parameters)
{
	const FProtokitePlaytestForm Form = MakeFormWithARequiredQuestion();
	FProtokitePlaytestFormAnswers Answers;
	Answers.SetRating(TEXT("rating"), 9);
	Answers.SetChosenOption(TEXT("category"), TEXT("Something else"));

	for (const ELanguage Language : { ELanguage::English, ELanguage::Arabic })
	{
		const FScopedTextLanguage Scoped(Language);
		const FString Which = Language == ELanguage::Arabic ? TEXT("Arabic") : TEXT("English");
		TestEqual(*(Which + TEXT(": the language the panels are drawn in")),
			static_cast<int32>(ProtokitePlaytestPanelTexts::GetLanguage()), static_cast<int32>(Language));

		const TArray<FProtokitePlaytestFormProblem> Problems = Answers.FindProblems(Form);
		if (!TestEqual(*(Which + TEXT(": three problems")), Problems.Num(), 3))
		{
			return false;
		}
		TestEqualSensitive(*(Which + TEXT(": a needed answer left out")), *Problems[0].Message,
			ProtokitePlaytestPanelTexts::Get(EText::ProblemNeeded, Language));
		TestEqualSensitive(*(Which + TEXT(": a rating out of range, its range in Western digits")), *Problems[1].Message,
			*FString(ProtokitePlaytestPanelTexts::Get(EText::ProblemRating, Language)).Replace(TEXT("{0}"), TEXT("1")).Replace(TEXT("{1}"), TEXT("5")));
		TestEqualSensitive(*(Which + TEXT(": an option the form never offered")), *Problems[2].Message,
			ProtokitePlaytestPanelTexts::Get(EText::ProblemOption, Language));
		TestEqual(*(Which + TEXT(": said in Arabic only when Arabic is picked")), HasArabicLetters(Problems[0].Message), Language == ELanguage::Arabic);
	}

	// The English is the wording a form has always shown.
	const FScopedTextLanguage English(ELanguage::English);
	TestEqualSensitive(TEXT("A rating out of range, in English"), *Answers.FindProblems(Form)[1].Message, TEXT("Choose a rating from 1 to 5."));
	return true;
}

/**
 * An Arabic panel is laid out right to left through Slate's own flow direction, so every row, alignment and margin under
 * it is mirrored by the engine. An English panel is left exactly as it was laid out before there was a language to pick.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestTextsFlowDirectionTest,
	"Protokite.Playtest.Texts.AnArabicPanelIsLaidOutRightToLeft",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestTextsFlowDirectionTest::RunTest(const FString& Parameters)
{
	for (const ELanguage Language : { ELanguage::English, ELanguage::Arabic })
	{
		const FString Which = Language == ELanguage::Arabic ? TEXT("Arabic") : TEXT("English");
		const int32 Expected = static_cast<int32>(Language == ELanguage::Arabic ? EFlowDirectionPreference::RightToLeft : EFlowDirectionPreference::Inherit);

		const TSharedRef<SWidget> Question = SNew(SProtokitePlaytestConsentWidget).Language(Language);
		const TSharedRef<SWidget> Form = SNew(SProtokitePlaytestFormWidget).Form(MakeFormWithARequiredQuestion()).Language(Language);
		const TSharedRef<SWidget> Ended = SNew(SProtokitePlaytestSessionEndedWidget).Language(Language);
		TestEqual(*(Which + TEXT(": the consent question")), static_cast<int32>(Question->GetFlowDirectionPreference()), Expected);
		TestEqual(*(Which + TEXT(": the feedback form")), static_cast<int32>(Form->GetFlowDirectionPreference()), Expected);
		TestEqual(*(Which + TEXT(": the session-ended screen")), static_cast<int32>(Ended->GetFlowDirectionPreference()), Expected);
	}
	return true;
}

/** The consent question's answers and its pop-up are drawn from the same list in either language, the every-launch line included. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestTextsConsentTest,
	"Protokite.Playtest.Texts.TheConsentQuestionAndItsPopUpFollowTheLanguage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestTextsConsentTest::RunTest(const FString& Parameters)
{
	for (const ELanguage Language : { ELanguage::English, ELanguage::Arabic })
	{
		const FString Which = Language == ELanguage::Arabic ? TEXT("Arabic") : TEXT("English");

		const TArray<FProtokitePlaytestConsentOption> Offered = SProtokitePlaytestConsentWidget::GetOptions(Language);
		if (TestEqual(*(Which + TEXT(": two answers")), Offered.Num(), 2))
		{
			TestEqualSensitive(*(Which + TEXT(": yes")), Offered[0].Title, ProtokitePlaytestPanelTexts::Get(EText::ConsentYes, Language));
			TestEqualSensitive(*(Which + TEXT(": not now")), Offered[1].Title, ProtokitePlaytestPanelTexts::Get(EText::ConsentNotNow, Language));
			TestEqual(*(Which + TEXT(": the answers are in Arabic only when Arabic is picked")), HasArabicLetters(Offered[0].Title), Language == ELanguage::Arabic);
		}

		const TArray<FProtokitePlaytestCollectedPart> Kept = SProtokitePlaytestConsentWidget::GetWhatIsCollected(/*bAskedOnEveryLaunch*/ false, Language);
		const TArray<FProtokitePlaytestCollectedPart> AskedAgain = SProtokitePlaytestConsentWidget::GetWhatIsCollected(/*bAskedOnEveryLaunch*/ true, Language);
		if (TestEqual(*(Which + TEXT(": six parts")), Kept.Num(), 6) && TestEqual(*(Which + TEXT(": six parts, asked on every launch")), AskedAgain.Num(), 6))
		{
			TestEqualSensitive(*(Which + TEXT(": the first part's title")), Kept[0].Title, ProtokitePlaytestPanelTexts::Get(EText::ScreenTitle, Language));
			TestEqualSensitive(*(Which + TEXT(": an answer that is kept")), Kept.Last().Explanation, ProtokitePlaytestPanelTexts::Get(EText::AnswerKept, Language));
			TestEqualSensitive(*(Which + TEXT(": an answer asked for on every launch")), AskedAgain.Last().Explanation,
				ProtokitePlaytestPanelTexts::Get(EText::AnswerAskedOnEveryLaunch, Language));
		}
	}
	return true;
}

/**
 * A send that finds problems says so under the questions, in the form's language. In a long form the question a problem
 * belongs to may be scrolled out of sight, and a Send that seems to do nothing reads as a form that is broken.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestTextsProblemsNoteTest,
	"Protokite.Playtest.Texts.ASendThatFindsProblemsSaysSoUnderTheQuestions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestTextsProblemsNoteTest::RunTest(const FString& Parameters)
{
	for (const ELanguage Language : { ELanguage::English, ELanguage::Arabic })
	{
		const FString Which = Language == ELanguage::Arabic ? TEXT("Arabic") : TEXT("English");
		int32 Sent = 0;
		const TSharedRef<SProtokitePlaytestFormWidget> Widget = SNew(SProtokitePlaytestFormWidget)
			.Form(MakeFormWithARequiredQuestion())
			.Language(Language)
			.OnSubmitted_Lambda([&Sent](const FProtokitePlaytestFormAnswers&) { ++Sent; });

		TestTrue(*(Which + TEXT(": nothing is said before a send is tried")),
			Widget->GetProblemsNoteVisibilityForTesting() == EVisibility::Collapsed);
		TestEqualSensitive(*(Which + TEXT(": the note is the list's")), *Widget->GetProblemsNoteForTesting().ToString(),
			ProtokitePlaytestPanelTexts::Get(EText::ProblemsNote, Language));

		TestEqual(*(Which + TEXT(": a send with the needed answer missing finds it")), Widget->TrySubmitForTesting().Num(), 1);
		TestTrue(*(Which + TEXT(": and the note shows")), Widget->GetProblemsNoteVisibilityForTesting() == EVisibility::Visible);
		TestEqual(*(Which + TEXT(": nothing was sent")), Sent, 0);
	}
	return true;
}

/**
 * The form's language switch names the other language in its own letters: Arabic on an English form, English on an
 * Arabic one. Both are in the one list, beside every other text.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestTextsSwitchLabelTest,
	"Protokite.Playtest.Texts.TheLanguageSwitchNamesTheOtherLanguage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestTextsSwitchLabelTest::RunTest(const FString& Parameters)
{
	const FString Arabic = TEXT("\u0627\u0644\u0639\u0631\u0628\u064A\u0629");
	TestEqualSensitive(TEXT("On an English form it reads Arabic"), ProtokitePlaytestPanelTexts::Get(EText::LanguageSwitch, ELanguage::English), *Arabic);
	TestEqualSensitive(TEXT("On an Arabic form it reads English"), ProtokitePlaytestPanelTexts::Get(EText::LanguageSwitch, ELanguage::Arabic), TEXT("English"));

	const TSharedRef<SProtokitePlaytestFormWidget> English = SNew(SProtokitePlaytestFormWidget).Form(MakeFormWithARequiredQuestion()).Language(ELanguage::English);
	const TSharedRef<SProtokitePlaytestFormWidget> InArabic = SNew(SProtokitePlaytestFormWidget).Form(MakeFormWithARequiredQuestion()).Language(ELanguage::Arabic);
	TestEqualSensitive(TEXT("The English form's switch"), *English->GetLanguageSwitchLabelForTesting().ToString(), *Arabic);
	TestEqualSensitive(TEXT("The Arabic form's switch"), *InArabic->GetLanguageSwitchLabelForTesting().ToString(), TEXT("English"));
	return true;
}

namespace
{
	/** Every widget of the given Slate type under Root, in the order they are laid out. */
	void CollectWidgets(const TSharedRef<SWidget>& Root, const FName Type, TArray<TSharedRef<SWidget>>& Found)
	{
		if (Root->GetType() == Type)
		{
			Found.Add(Root);
		}
		FChildren* Children = Root->GetChildren();
		for (int32 Index = 0; Children != nullptr && Index < Children->Num(); ++Index)
		{
			CollectWidgets(Children->GetChildAt(Index), Type, Found);
		}
	}

	/** The test form with a question of every kind a player can leave answered: the needed text first. */
	FProtokitePlaytestForm MakeFormWithEveryKind()
	{
		FProtokitePlaytestForm Form = MakeFormWithARequiredQuestion();
		FProtokitePlaytestFormField Name;
		Name.Id = TEXT("name");
		Name.Type = ProtokitePlaytestFormFieldTypes::Text;
		Name.Label = TEXT("Your name");
		Name.Required = false;
		FProtokitePlaytestFormField Story;
		Story.Id = TEXT("story");
		Story.Type = ProtokitePlaytestFormFieldTypes::TextArea;
		Story.Label = TEXT("What happened?");
		Story.Required = false;
		FProtokitePlaytestFormField Again;
		Again.Id = TEXT("again");
		Again.Type = ProtokitePlaytestFormFieldTypes::Checkbox;
		Again.Label = TEXT("Would you play it again?");
		Again.Required = false;
		Form.Fields.Append({ Name, Story, Again });
		return Form;
	}
}

/**
 * Pressing the switch draws the form again in the other language, its layout direction and its problems included, and
 * every answer given stays: in the answers and in the boxes that show them. Pressed again, it comes back.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestTextsSwitchTest,
	"Protokite.Playtest.Texts.TheSwitchRedrawsTheFormAndKeepsTheAnswers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestTextsSwitchTest::RunTest(const FString& Parameters)
{
	TArray<ELanguage> Chosen;
	const TSharedRef<SProtokitePlaytestFormWidget> Widget = SNew(SProtokitePlaytestFormWidget)
		.Form(MakeFormWithEveryKind())
		.Language(ELanguage::English)
		.OnLanguageChosen_Lambda([&Chosen](ELanguage Language) { Chosen.Add(Language); });

	// A send with the needed answer missing, then answers to the rest.
	TestEqual(TEXT("Precondition: the send finds the needed answer missing"), Widget->TrySubmitForTesting().Num(), 1);
	TestEqualSensitive(TEXT("Precondition: said in English"), *Widget->GetProblemTextForTesting(TEXT("steps")).ToString(),
		ProtokitePlaytestPanelTexts::Get(EText::ProblemNeeded, ELanguage::English));
	FProtokitePlaytestFormAnswers& Answers = Widget->EditAnswersForTesting();
	Answers.SetRating(TEXT("rating"), 4);
	Answers.SetChosenOption(TEXT("category"), TEXT("Bug"));
	Answers.SetText(TEXT("name"), TEXT("Sam"));
	Answers.SetText(TEXT("story"), TEXT("I fell through the floor"));
	Answers.SetChecked(TEXT("again"), true);

	Widget->PressLanguageSwitchForTesting();
	TestEqual(TEXT("The form is in Arabic"), static_cast<int32>(Widget->GetLanguageForTesting()), static_cast<int32>(ELanguage::Arabic));
	TestEqual(TEXT("Laid out right to left"), static_cast<int32>(Widget->GetFlowDirectionPreference()), static_cast<int32>(EFlowDirectionPreference::RightToLeft));
	TestEqualSensitive(TEXT("The switch now reads English"), *Widget->GetLanguageSwitchLabelForTesting().ToString(), TEXT("English"));
	TestEqualSensitive(TEXT("The problem found is said in Arabic"), *Widget->GetProblemTextForTesting(TEXT("steps")).ToString(),
		ProtokitePlaytestPanelTexts::Get(EText::ProblemNeeded, ELanguage::Arabic));
	TestTrue(TEXT("And the note under the questions still shows"), Widget->GetProblemsNoteVisibilityForTesting() == EVisibility::Visible);
	if (TestEqual(TEXT("The player's choice is said once"), Chosen.Num(), 1))
	{
		TestEqual(TEXT("As Arabic"), static_cast<int32>(Chosen[0]), static_cast<int32>(ELanguage::Arabic));
	}

	const FProtokitePlaytestFormAnswers& Kept = Widget->GetAnswers();
	TestEqual(TEXT("The rating is kept"), Kept.GetRating(TEXT("rating")), 4);
	TestEqualSensitive(TEXT("The option is kept"), *Kept.GetText(TEXT("category")), TEXT("Bug"));
	TestEqualSensitive(TEXT("The text is kept"), *Kept.GetText(TEXT("name")), TEXT("Sam"));
	TestEqualSensitive(TEXT("The long text is kept"), *Kept.GetText(TEXT("story")), TEXT("I fell through the floor"));
	TestTrue(TEXT("The tick is kept"), Kept.IsChecked(TEXT("again")));

	TArray<TSharedRef<SWidget>> Boxes;
	CollectWidgets(Widget, TEXT("SEditableTextBox"), Boxes);
	TArray<TSharedRef<SWidget>> LongBoxes;
	CollectWidgets(Widget, TEXT("SMultiLineEditableTextBox"), LongBoxes);
	TArray<TSharedRef<SWidget>> Ticks;
	CollectWidgets(Widget, TEXT("SCheckBox"), Ticks);
	if (TestEqual(TEXT("Two one-line boxes"), Boxes.Num(), 2) && TestEqual(TEXT("One long box"), LongBoxes.Num(), 1) && TestEqual(TEXT("One tick box"), Ticks.Num(), 1))
	{
		TestEqualSensitive(TEXT("The name's box shows it"), *StaticCastSharedRef<SEditableTextBox>(Boxes[1])->GetText().ToString(), TEXT("Sam"));
		TestEqualSensitive(TEXT("The long box shows it"), *StaticCastSharedRef<SMultiLineEditableTextBox>(LongBoxes[0])->GetText().ToString(), TEXT("I fell through the floor"));
		TestTrue(TEXT("The tick box is ticked"), StaticCastSharedRef<SCheckBox>(Ticks[0])->IsChecked());
	}

	Widget->PressLanguageSwitchForTesting();
	TestEqual(TEXT("Pressed again, English"), static_cast<int32>(Widget->GetLanguageForTesting()), static_cast<int32>(ELanguage::English));
	TestEqual(TEXT("Left to right as before"), static_cast<int32>(Widget->GetFlowDirectionPreference()), static_cast<int32>(EFlowDirectionPreference::Inherit));
	TestEqualSensitive(TEXT("With the answers still there"), *Widget->GetAnswers().GetText(TEXT("name")), TEXT("Sam"));
	TestEqualSensitive(TEXT("And the problem in English"), *Widget->GetProblemTextForTesting(TEXT("steps")).ToString(),
		ProtokitePlaytestPanelTexts::Get(EText::ProblemNeeded, ELanguage::English));
	return true;
}

/**
 * The player's choice holds for the rest of the launch: a form opened again and the session-ended screen are drawn in it.
 * It is not saved: Text Language is unchanged, and the next launch starts in it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProtokitePlaytestTextsSwitchHoldsTest,
	"Protokite.Playtest.Texts.ThePlayersLanguageHoldsForTheLaunchAndIsNotSaved",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FProtokitePlaytestTextsSwitchHoldsTest::RunTest(const FString& Parameters)
{
	const FScopedTextLanguage Setting(ELanguage::English);
	{
		ProtokitePlaytestSubsystemTesting::FPlaytestFixture Launch;
		Launch.Playtest->MakeFeedbackFormWidgetForTesting()->PressLanguageSwitchForTesting();
		TestEqual(TEXT("The form and the session-ended screen follow the player's choice"),
			static_cast<int32>(Launch.Playtest->GetFormLanguageForTesting()), static_cast<int32>(ELanguage::Arabic));
		TestEqual(TEXT("A form opened again is in it"),
			static_cast<int32>(Launch.Playtest->MakeFeedbackFormWidgetForTesting()->GetLanguageForTesting()), static_cast<int32>(ELanguage::Arabic));
		TestEqual(TEXT("Text Language is unchanged"), static_cast<int32>(GetDefault<UProtokitePlaytestSettings>()->TextLanguage),
			static_cast<int32>(ELanguage::English));
	}
	ProtokitePlaytestSubsystemTesting::FPlaytestFixture NextLaunch;
	TestEqual(TEXT("The next launch starts in Text Language"),
		static_cast<int32>(NextLaunch.Playtest->MakeFeedbackFormWidgetForTesting()->GetLanguageForTesting()), static_cast<int32>(ELanguage::English));
	return true;
}

#endif
