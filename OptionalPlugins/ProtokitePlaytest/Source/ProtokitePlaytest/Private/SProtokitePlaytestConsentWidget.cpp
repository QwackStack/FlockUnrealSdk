// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "SProtokitePlaytestConsentWidget.h"

#include "Brushes/SlateRoundedBoxBrush.h"
#include "Brushes/SlateDynamicImageBrush.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "ProtokitePlaytestPanelTexts.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	// Given as the colours seen on screen (sRGB): Slate draws in linear colour, so a colour written as linear shows paler.
	const FLinearColor PanelColour(FColor(10, 13, 18, 245));
	const FLinearColor ScreenDimColour(FColor(0, 0, 0, 153));
	const FLinearColor LabelColour(FColor(235, 237, 245));
	const FLinearColor HelpColour(FColor(158, 166, 184));
	const FLinearColor AccentColour(FColor(250, 194, 46));
	const FLinearColor AccentHighlightColour(FColor(255, 217, 107));
	const FLinearColor AccentTextColour(FColor(18, 20, 26));

	FSlateFontInfo Font(int32 Size)
	{
		return FCoreStyle::GetDefaultFontStyle("Regular", Size);
	}

	FSlateFontInfo BoldFont(int32 Size)
	{
		return FCoreStyle::GetDefaultFontStyle("Bold", Size);
	}

	using EText = EProtokitePlaytestPanelText;

	/** The first answer's look: filled in the accent colour, since tinting the style's own grey button would darken it. */
	const FButtonStyle& AccentButtonStyle()
	{
		static const FButtonStyle Style = FButtonStyle(FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("Button"))
			.SetNormal(FSlateRoundedBoxBrush(AccentColour, 4.f))
			.SetHovered(FSlateRoundedBoxBrush(AccentHighlightColour, 4.f))
			.SetPressed(FSlateRoundedBoxBrush(AccentColour, 4.f));
		return Style;
	}

	/** The link's words: the accent colour, like the first answer. */
	const FTextBlockStyle& LinkTextStyle()
	{
		static const FTextBlockStyle Style = FTextBlockStyle(FCoreStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText"))
			.SetFont(Font(11))
			.SetColorAndOpacity(AccentColour);
		return Style;
	}

	TSharedRef<SWidget> Card(float Width, const TSharedRef<SWidget>& Content, const FLinearColor& Colour = PanelColour)
	{
		return SNew(SBox)
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			[
				SNew(SBox)
				.WidthOverride(Width)
				.MaxDesiredHeight(720.f)
				[
					SNew(SBorder)
					.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
					.BorderBackgroundColor(Colour)
					.Padding(28.f)
					[
						Content
					]
				]
			];
	}
}

TArray<FProtokitePlaytestConsentOption> SProtokitePlaytestConsentWidget::GetOptions(EProtokitePlaytestTextLanguage Language)
{
	// The two answers, in the order offered: everything, then nothing. One list, read by the buttons and the tests.
	return {
		{ EProtokitePlaytestConsentChoice::VideoAndPlayData, ProtokitePlaytestPanelTexts::Get(EText::ConsentYes, Language) },
		{ EProtokitePlaytestConsentChoice::Nothing, ProtokitePlaytestPanelTexts::Get(EText::ConsentNotNow, Language) },
	};
}

FString SProtokitePlaytestConsentWidget::GetQwacksLogoPath()
{
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("ProtokitePlaytest"));
	return Plugin.IsValid() ? FPaths::Combine(Plugin->GetBaseDir(), TEXT("Resources"), TEXT("QwacksLogo.png")) : FString();
}

TArray<FProtokitePlaytestCollectedPart> SProtokitePlaytestConsentWidget::GetWhatIsCollected(bool bAskedOnEveryLaunch,
	EProtokitePlaytestTextLanguage Language)
{
	const auto Text = [Language](EText Which) { return ProtokitePlaytestPanelTexts::Get(Which, Language); };
	return {
		{ Text(EText::ScreenTitle), Text(EText::ScreenExplanation) },
		{ Text(EText::HowItRunsTitle), Text(EText::HowItRunsExplanation) },
		{ Text(EText::WhoSeesItTitle), Text(EText::WhoSeesItExplanation) },
		{ Text(EText::NotNowTitle), Text(EText::NotNowExplanation) },
		{ Text(EText::OtherChoicesTitle), Text(EText::OtherChoicesExplanation) },
		// The last part is the player's answer, which a build that asks on every launch does not read back at the next one.
		{ Text(EText::AnswerTitle), Text(bAskedOnEveryLaunch ? EText::AnswerAskedOnEveryLaunch : EText::AnswerKept) },
	};
}

void SProtokitePlaytestConsentWidget::Construct(const FArguments& InArgs)
{
	OnChosen = InArgs._OnChosen;
	Language = InArgs._Language;
	// Slate mirrors every row, alignment and margin under a widget laid out right to left.
	SetFlowDirectionPreference(ProtokitePlaytestPanelTexts::GetFlowDirection(Language));
	AnswersCountFrom = FPlatformTime::Seconds() + SecondsBeforeAnAnswerCounts;
	const FString LogoPath = GetQwacksLogoPath();
	if (!LogoPath.IsEmpty() && FPaths::FileExists(LogoPath))
	{
		QwacksLogoBrush = MakeShared<FSlateDynamicImageBrush>(FName(*LogoPath), FVector2D(48.f, 48.f));
	}

	const TArray<FProtokitePlaytestConsentOption> Offered = GetOptions(Language);
	const TSharedRef<SVerticalBox> Answers = SNew(SVerticalBox);
	for (int32 Index = 0; Index < Offered.Num(); ++Index)
	{
		Answers->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 10.f)
		[
			BuildOption(Offered[Index], Index == 0)
		];
	}

	const TSharedRef<SWidget> Question = SNew(SVerticalBox)
		// The pop-up covers the question; its answers take no press or focus until it shuts.
		.IsEnabled_Lambda([this]() { return !bWhatIsCollectedOpen; })

		// Centred above the heading; left out when the plugin's file is missing.
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 0.f, 0.f, 12.f)
		[
			SNew(SImage)
			.Image(QwacksLogoBrush.Get())
			.Visibility(QwacksLogoBrush.IsValid() ? EVisibility::Visible : EVisibility::Collapsed)
		]

		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(STextBlock)
			.Text(ProtokitePlaytestPanelTexts::GetText(EText::ConsentHeading, Language))
			.Font(BoldFont(22))
			.ColorAndOpacity(LabelColour)
			.AutoWrapText(true)
		]

		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 8.f, 0.f, 0.f)
		[
			SNew(STextBlock)
			.Text(ProtokitePlaytestPanelTexts::GetText(EText::ConsentExplanation, Language))
			.Font(Font(11))
			.ColorAndOpacity(HelpColour)
			.AutoWrapText(true)
		]

		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Left).Padding(0.f, 4.f, 0.f, 0.f)
		[
			SNew(SHyperlink)
			.Text(ProtokitePlaytestPanelTexts::GetText(EText::WhatIsCollectedLink, Language))
			.TextStyle(&LinkTextStyle())
			.OnNavigate_Lambda([this]() { OpenWhatIsCollected(); })
		]

		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 20.f, 0.f, 0.f)
		[
			Answers
		];

	ChildSlot
	[
		SNew(SOverlay)

		+ SOverlay::Slot()
		[
			Card(620.f, Question)
		]

		+ SOverlay::Slot()
		[
			SNew(SBorder)
			.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
			.BorderBackgroundColor(ScreenDimColour)
			.Visibility_Lambda([this]() { return bWhatIsCollectedOpen ? EVisibility::Visible : EVisibility::Collapsed; })
			[
				// Opaque, so the question's words do not show through it.
				Card(560.f, BuildWhatIsCollected(InArgs._AskedOnEveryLaunch), PanelColour.CopyWithNewOpacity(1.f))
			]
		]
	];
}

TSharedRef<SWidget> SProtokitePlaytestConsentWidget::BuildOption(const FProtokitePlaytestConsentOption& Option, bool bOfferedFirst)
{
	const EProtokitePlaytestConsentChoice Choice = Option.Choice;
	return SNew(SButton)
		.HAlign(HAlign_Fill)
		.ContentPadding(FMargin(14.f, 12.f))
		.ButtonStyle(bOfferedFirst ? &AccentButtonStyle() : &FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("Button"))
		.OnClicked(FOnClicked::CreateSP(this, &SProtokitePlaytestConsentWidget::Press, Choice))
		[
			SNew(STextBlock)
			.Text(FText::FromString(Option.Title))
			.Font(BoldFont(13))
			.ColorAndOpacity(bOfferedFirst ? FSlateColor(AccentTextColour) : FSlateColor::UseForeground())
			.AutoWrapText(true)
		];
}

TSharedRef<SWidget> SProtokitePlaytestConsentWidget::BuildWhatIsCollected(bool bAskedOnEveryLaunch)
{
	const TSharedRef<SVerticalBox> Parts = SNew(SVerticalBox);
	for (const FProtokitePlaytestCollectedPart& Part : GetWhatIsCollected(bAskedOnEveryLaunch, Language))
	{
		Parts->AddSlot().AutoHeight()
		[
			SNew(STextBlock)
			.Text(FText::FromString(Part.Title))
			.Font(BoldFont(12))
			.ColorAndOpacity(LabelColour)
			.AutoWrapText(true)
		];
		Parts->AddSlot().AutoHeight().Padding(0.f, 2.f, 0.f, 10.f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(Part.Explanation))
			.Font(Font(10))
			.ColorAndOpacity(HelpColour)
			.AutoWrapText(true)
		];
	}

	return SNew(SVerticalBox)

		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 14.f)
		[
			SNew(STextBlock)
			.Text(ProtokitePlaytestPanelTexts::GetText(EText::WhatIsCollectedTitle, Language))
			.Font(BoldFont(20))
			.ColorAndOpacity(LabelColour)
		]

		+ SVerticalBox::Slot().FillHeight(1.f)
		[
			SNew(SScrollBox)
			+ SScrollBox::Slot()
			[
				Parts
			]
		]

		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 6.f, 0.f, 0.f)
		[
			SNew(SButton)
			.HAlign(HAlign_Fill)
			.ContentPadding(FMargin(14.f, 12.f))
			.OnClicked(this, &SProtokitePlaytestConsentWidget::Back)
			[
				SNew(STextBlock)
				.Text(ProtokitePlaytestPanelTexts::GetText(EText::Back, Language))
				.Font(BoldFont(13))
			]
		];
}

FReply SProtokitePlaytestConsentWidget::Press(EProtokitePlaytestConsentChoice Choice)
{
	if (!bWhatIsCollectedOpen && FPlatformTime::Seconds() >= AnswersCountFrom)
	{
		OnChosen.ExecuteIfBound(Choice);
		return FReply::Handled();
	}
	return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::SetDirectly);
}

FReply SProtokitePlaytestConsentWidget::OpenWhatIsCollected()
{
	bWhatIsCollectedOpen = true;
	return FReply::Handled();
}

FReply SProtokitePlaytestConsentWidget::Back()
{
	bWhatIsCollectedOpen = false;
	// A second click on Back lands on the answer under it.
	AnswersCountFrom = FPlatformTime::Seconds() + SecondsBeforeAnAnswerCounts;
	// Back on the question, not on the hidden Back button or an answer.
	return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::SetDirectly);
}

void SProtokitePlaytestSessionEndedWidget::Construct(const FArguments& InArgs)
{
	const EProtokitePlaytestTextLanguage Language = InArgs._Language;
	SetFlowDirectionPreference(ProtokitePlaytestPanelTexts::GetFlowDirection(Language));

	ChildSlot
	[
		// Over the whole game, dimmed the way the pop-up dims the question, so no click reaches what is under it.
		SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(ScreenDimColour)
		[
			Card(620.f, SNew(SVerticalBox)

				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(STextBlock)
					.Text(ProtokitePlaytestPanelTexts::GetText(EText::SessionEndedTitle, Language))
					.Font(BoldFont(22))
					.ColorAndOpacity(LabelColour)
					.AutoWrapText(true)
				]

				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 8.f, 0.f, 0.f)
				[
					SNew(STextBlock)
					.Text(ProtokitePlaytestPanelTexts::GetText(EText::SessionEndedText, Language))
					.Font(Font(11))
					.ColorAndOpacity(HelpColour)
					.AutoWrapText(true)
				])
		]
	];
}

void SProtokitePlaytestSessionTimerWidget::Construct(const FArguments& InArgs)
{
	using EPosition = EProtokitePlaytestSessionTimerPosition;
	const EPosition Position = InArgs._Position;
	const bool bTop = Position == EPosition::TopLeft || Position == EPosition::TopCenter || Position == EPosition::TopRight;
	const EHorizontalAlignment Across = Position == EPosition::TopLeft || Position == EPosition::BottomLeft ? HAlign_Left
		: Position == EPosition::TopCenter || Position == EPosition::BottomCenter ? HAlign_Center : HAlign_Right;

	// A thin dark edge, so the light digits read over a bright game as well as a dark one.
	FSlateFontInfo Digits = BoldFont(GetFontSize(InArgs._Size));
	Digits.OutlineSettings.OutlineSize = 1;
	Digits.OutlineSettings.OutlineColor = FLinearColor(0.f, 0.f, 0.f, 0.85f);

	ChildSlot
	.HAlign(Across)
	.VAlign(bTop ? VAlign_Top : VAlign_Bottom)
	.Padding(24.f)
	[
		SNew(STextBlock)
		.Text(InArgs._Text)
		.Font(Digits)
		.ColorAndOpacity(LabelColour)
	];

	// Nothing here answers a click or a key: the game under it gets them all.
	SetVisibility(EVisibility::HitTestInvisible);
	SetRenderOpacity(FMath::Clamp(InArgs._Opacity, 0.2f, 1.f));
}

FString SProtokitePlaytestSessionTimerWidget::FormatTimeLeft(double SecondsLeft)
{
	// Rounded up, so the count starts at the whole length and reads 0:00 only once it is up.
	const int64 Seconds = static_cast<int64>(FMath::Clamp(FMath::CeilToDouble(SecondsLeft), 0.0, 1.0e9));
	// Printf rather than FText's number formatting, which follows the game's culture: the digits stay Western.
	return FString::Printf(TEXT("%lld:%02lld"), Seconds / 60, Seconds % 60);
}

int32 SProtokitePlaytestSessionTimerWidget::GetFontSize(EProtokitePlaytestSessionTimerSize Size)
{
	// Medium is the form title's size.
	switch (Size)
	{
	case EProtokitePlaytestSessionTimerSize::Small:
		return 16;
	case EProtokitePlaytestSessionTimerSize::Large:
		return 32;
	default:
		return 22;
	}
}
