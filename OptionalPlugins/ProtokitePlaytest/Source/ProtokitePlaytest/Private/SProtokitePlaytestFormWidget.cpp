// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "SProtokitePlaytestFormWidget.h"

#include "Brushes/SlateDynamicImageBrush.h"
#include "Engine/Texture2D.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "ProtokitePlaytestPanelTexts.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScaleBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	using EText = EProtokitePlaytestPanelText;

	const FLinearColor PanelColour(0.04f, 0.05f, 0.07f, 0.94f);
	const FLinearColor LabelColour(0.92f, 0.93f, 0.96f, 1.f);
	const FLinearColor HelpColour(0.62f, 0.65f, 0.72f, 1.f);
	const FLinearColor ProblemColour(1.f, 0.42f, 0.38f, 1.f);
	const FLinearColor NeededColour(1.f, 0.72f, 0.28f, 1.f);
	const FLinearColor LineColour(0.22f, 0.24f, 0.29f, 1.f);

	constexpr float FormWidth = 620.f;
	constexpr float FormPadding = 28.f;

	/** The room on each side of a logo in the top row. */
	constexpr float LogoSideMargin = 16.f;

	/**
	 * The line under the logos. Measured in a packaged game at 1280x720, where the form is drawn at 0.625 of its size:
	 * 1 and 1.5 units tall (0.6 and 0.9 of a pixel) it was snapped away and never drawn. 2 is a pixel and a quarter there.
	 */
	constexpr float LogoLineThickness = 2.f;

	/** A brush drawing an image at the size it is drawn on the form. */
	TSharedRef<FSlateBrush> BrushFor(UTexture2D& Image, const FVector2D& Size)
	{
		const TSharedRef<FSlateBrush> Brush = MakeShared<FSlateBrush>();
		Brush->SetResourceObject(&Image);
		Brush->ImageSize = Size;
		Brush->DrawAs = ESlateBrushDrawType::Image;
		return Brush;
	}

	/** Drawn at half the file's 64 pixels, so it stays sharp on a high-density screen. */
	constexpr float FormIconSize = 32.f;

	FSlateFontInfo Font(int32 Size)
	{
		return FCoreStyle::GetDefaultFontStyle("Regular", Size);
	}

	FSlateFontInfo BoldFont(int32 Size)
	{
		return FCoreStyle::GetDefaultFontStyle("Bold", Size);
	}
}

FString SProtokitePlaytestFormWidget::GetIconPath()
{
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("ProtokitePlaytest"));
	return Plugin.IsValid() ? FPaths::Combine(Plugin->GetBaseDir(), TEXT("Resources"), TEXT("FeedbackFormIcon.png")) : FString();
}

float SProtokitePlaytestFormWidget::WidestLogo()
{
	return LogoRowWidth() - 2.f * LogoSideMargin;
}

float SProtokitePlaytestFormWidget::LogoRowWidth()
{
	return FormWidth - 2.f * FormPadding;
}

TArray<FVector2D> SProtokitePlaytestFormWidget::FitLogoRow(const TArray<FVector2D>& Sizes, float& OutSideMargin)
{
	const int32 Count = FMath::Max(Sizes.Num(), 1);
	// The margins take at most half the row, so the logos always keep the other half.
	OutSideMargin = FMath::Min(LogoSideMargin, LogoRowWidth() / (4.f * Count));
	double Widths = 0.0;
	for (const FVector2D& Size : Sizes)
	{
		Widths += Size.X;
	}
	const double Room = LogoRowWidth() - 2.0 * OutSideMargin * Count;
	const double Factor = Widths > Room ? Room / Widths : 1.0;
	TArray<FVector2D> Fitted;
	Fitted.Reserve(Sizes.Num());
	for (const FVector2D& Size : Sizes)
	{
		Fitted.Add(Size * Factor);
	}
	return Fitted;
}

TArray<const FSlateBrush*> SProtokitePlaytestFormWidget::GetLogoBrushesForTesting() const
{
	TArray<const FSlateBrush*> Brushes;
	for (const TSharedRef<FSlateBrush>& Brush : LogoBrushes)
	{
		Brushes.Add(&Brush.Get());
	}
	return Brushes;
}

void SProtokitePlaytestFormWidget::Construct(const FArguments& InArgs)
{
	// A brush that loads its file when first drawn. A plain image brush is drawn only from textures a registered style
	// set loaded beforehand, so one made here draws a white square and says nothing. A packaged game carries the file
	// because the plugin's build rules stage it.
	const FString IconPath = GetIconPath();
	if (!IconPath.IsEmpty() && FPaths::FileExists(IconPath))
	{
		IconBrush = MakeShared<FSlateDynamicImageBrush>(FName(*IconPath), FVector2D(FormIconSize, FormIconSize));
	}

	Form = InArgs._Form;
	Language = InArgs._Language;
	OnSubmitted = InArgs._OnSubmitted;
	OnClosed = InArgs._OnClosed;
	CanSendRecording = InArgs._CanSendRecording;
	OnSendRecording = InArgs._OnSendRecording;
	OnLanguageChosen = InArgs._OnLanguageChosen;
	Logos = InArgs._Logos;
	Draw();
}

void SProtokitePlaytestFormWidget::Draw()
{
	// Slate mirrors every row, alignment and margin under a widget laid out right to left.
	SetFlowDirectionPreference(ProtokitePlaytestPanelTexts::GetFlowDirection(Language));

	// The images of a form drawn before point at these brushes: they are let go only once that form has been replaced.
	const TArray<TSharedRef<FSlateBrush>> PreviousLogoBrushes = MoveTemp(LogoBrushes);
	const TSharedPtr<FSlateBrush> PreviousFooterLogoBrush = FooterLogoBrush;
	LogoBrushes.Reset();
	LogoRow.Reset();

	const TSharedRef<SVerticalBox> Fields = SNew(SVerticalBox);
	for (const FProtokitePlaytestFormField& Field : Form.Fields)
	{
		Fields->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 18.f)
		[
			BuildField(Field)
		];
	}

	ChildSlot
	[
		SNew(SBox)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		[
			SNew(SBox)
			.WidthOverride(FormWidth)
			.MaxDesiredHeight(720.f)
			[
				SNew(SBorder)
				.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
				.BorderBackgroundColor(PanelColour)
				.Padding(FormPadding)
				[
					SAssignNew(FormColumn, SVerticalBox)

					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(SHorizontalBox)

						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 12.f, 0.f)
						[
							SNew(SImage)
							.Image(IconBrush.Get())
							.Visibility(IconBrush.IsValid() ? EVisibility::Visible : EVisibility::Collapsed)
						]

						+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
						[
							SNew(STextBlock)
							.Text(Form.Title.IsEmpty() ? ProtokitePlaytestPanelTexts::GetText(EText::FormTitle, Language) : FText::FromString(Form.Title))
							.Justification(ProtokitePlaytestPanelTexts::GetJustification(Language))
							.Font(BoldFont(22))
							.ColorAndOpacity(LabelColour)
						]

						// The switch to the other language, at the far end of the title row: the right in English, the left
						// in Arabic.
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(12.f, 0.f, 0.f, 0.f)
						[
							SNew(SButton)
							.OnClicked(this, &SProtokitePlaytestFormWidget::SwitchLanguage)
							[
								SAssignNew(LanguageSwitchLabel, STextBlock)
								.Text(ProtokitePlaytestPanelTexts::GetText(EText::LanguageSwitch, Language))
								.Font(Font(10))
							]
						]
					]

					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 6.f, 0.f, 0.f)
					[
						SNew(STextBlock)
						.Text(FText::FromString(Form.Description))
						.Justification(ProtokitePlaytestPanelTexts::GetJustification(Language))
						.Font(Font(11))
						.ColorAndOpacity(HelpColour)
						.AutoWrapText(true)
						.Visibility(Form.Description.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible)
					]

					+ SVerticalBox::Slot().FillHeight(1.f).Padding(0.f, 20.f, 0.f, 0.f)
					[
						SNew(SScrollBox)
						+ SScrollBox::Slot()
						[
							Fields
						]
					]

					// A send that found problems says so here, under the questions: in a long form the question a problem
					// belongs to may be scrolled out of sight.
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 8.f, 0.f, 0.f)
					[
						SNew(STextBlock)
						.Text(ProtokitePlaytestPanelTexts::GetText(EText::ProblemsNote, Language))
						.Visibility(this, &SProtokitePlaytestFormWidget::GetProblemsNoteVisibility)
						.Font(Font(11))
						.ColorAndOpacity(ProblemColour)
						.AutoWrapText(true)
					]

					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 14.f, 0.f, 0.f)
					[
						SNew(SButton)
						.HAlign(HAlign_Center)
						.Visibility(this, &SProtokitePlaytestFormWidget::GetSendRecordingVisibility)
						.OnClicked(this, &SProtokitePlaytestFormWidget::SendTheRecording)
						.ToolTipText(ProtokitePlaytestPanelTexts::GetText(EText::UploadRecordingExplanation, Language))
						[
							SNew(STextBlock)
							.Text(ProtokitePlaytestPanelTexts::GetText(EText::UploadRecording, Language))
							.Font(Font(11))
						]
					]

					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 14.f, 0.f, 0.f)
					[
						SNew(STextBlock)
						.Text(ProtokitePlaytestPanelTexts::GetText(EText::RecordingOnItsWay, Language))
						.Visibility(this, &SProtokitePlaytestFormWidget::GetRecordingOnItsWayVisibility)
						.Font(Font(10))
						.ColorAndOpacity(HelpColour)
						.AutoWrapText(true)
					]

					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 16.f, 0.f, 0.f)
					[
						BuildButtonRow()
					]
				]
			]
		]
	];

	// Above the title, and only when there is a logo to draw: with none the form is as it always was.
	const TSharedRef<SWidget> Row = BuildLogoRow();
	if (LogoBrushes.Num() > 0)
	{
		LogoRow = Row;
		FormColumn->InsertSlot(0).AutoHeight().Padding(0.f, 0.f, 0.f, 16.f)
		[
			Row
		];
	}
}

TSharedRef<SWidget> SProtokitePlaytestFormWidget::BuildLogoRow()
{
	// Left to right in their order, centred, on one row: when they do not fit, all are drawn smaller by the same factor,
	// each in its own shape, so the row never passes the form's edges and never pushes the questions down.
	// FProtokitePlaytestFormLogos::FromSettings holds only images that can be drawn, so each one here is drawn.
	TArray<FVector2D> Sizes;
	for (const TStrongObjectPtr<UTexture2D>& Image : Logos.Logos)
	{
		Sizes.Add(FProtokitePlaytestFormLogos::DrawnSize(*Image.Get(), Logos.LogoHeight));
	}
	float SideMargin = LogoSideMargin;
	const TArray<FVector2D> Fitted = FitLogoRow(Sizes, SideMargin);
	const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
	for (int32 Index = 0; Index < Logos.Logos.Num(); ++Index)
	{
		const TSharedRef<FSlateBrush> Brush = BrushFor(*Logos.Logos[Index].Get(), Fitted[Index]);
		LogoBrushes.Add(Brush);
		Row->AddSlot().AutoWidth().Padding(SideMargin, 4.f).VAlign(VAlign_Center)
		[
			SNew(SImage).Image(&Brush.Get())
		];
	}

	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 0.f, 0.f, 10.f)
		[
			Row
		]
		// A thin line between the logos and the form's own title.
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SBox).HeightOverride(LogoLineThickness)
			[
				SNew(SBorder)
				.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
				.BorderBackgroundColor(LineColour)
				.Padding(0.f)
			]
		];
}

TSharedRef<SWidget> SProtokitePlaytestFormWidget::BuildButtonRow()
{
	SAssignNew(ButtonRow, SHorizontalBox);

	// Unset only when even the mark is missing from the plugin.
	UTexture2D* Footer = Logos.FooterLogo.Get();
	if (Footer != nullptr)
	{
		FooterLogoBrush = BrushFor(*Footer, FProtokitePlaytestFormLogos::DrawnSize(*Footer, Logos.FooterLogoHeight));
		// Takes the row's free room on the left, so Close and Send stay at the right; when the room is short, the image
		// is drawn smaller in its own shape, never the buttons.
		ButtonRow->AddSlot().FillWidth(1.f).HAlign(HAlign_Left).VAlign(VAlign_Center).Padding(0.f, 0.f, 10.f, 0.f)
		[
			SAssignNew(FooterLogo, SScaleBox)
			.Stretch(EStretch::ScaleToFit)
			.StretchDirection(EStretchDirection::DownOnly)
			.HAlign(HAlign_Left)
			.VAlign(VAlign_Center)
			[
				SNew(SImage).Image(FooterLogoBrush.Get())
			]
		];
	}
	else
	{
		ButtonRow->AddSlot().FillWidth(1.f)
		[
			SNew(SSpacer)
		];
	}

	ButtonRow->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 10.f, 0.f)
	[
		SAssignNew(CloseButton, SButton)
		.Text(ProtokitePlaytestPanelTexts::GetText(EText::Close, Language))
		.OnClicked_Lambda([this]()
		{
			OnClosed.ExecuteIfBound();
			return FReply::Handled();
		})
	];

	ButtonRow->AddSlot().AutoWidth().VAlign(VAlign_Center)
	[
		SAssignNew(SendButton, SButton)
		.Text(ProtokitePlaytestPanelTexts::GetText(EText::Send, Language))
		.OnClicked_Lambda([this]()
		{
			TrySubmit();
			return FReply::Handled();
		})
	];

	return ButtonRow.ToSharedRef();
}

TSharedRef<SWidget> SProtokitePlaytestFormWidget::BuildField(const FProtokitePlaytestFormField& Field)
{
	const FString FieldId = Field.Id;

	return SNew(SVerticalBox)

		// Held to the side the form is read from. Slate reverses a row laid out right to left but still starts it from
		// the left; an alignment it does mirror, so left here is right in an Arabic form.
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Left)
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(STextBlock)
				.Text(FText::FromString(Field.Label.IsEmpty() ? Field.Id : Field.Label))
				.Font(BoldFont(13))
				.ColorAndOpacity(LabelColour)
			]

			// The marker, not the word "required", so it reads the same in a form of any length.
			+ SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("*")))
				.Font(BoldFont(13))
				.ColorAndOpacity(NeededColour)
				.Visibility(Field.Required ? EVisibility::Visible : EVisibility::Collapsed)
			]
		]

		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 3.f, 0.f, 0.f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(Field.HelpText))
			.Justification(ProtokitePlaytestPanelTexts::GetJustification(Language))
			.Font(Font(10))
			.ColorAndOpacity(HelpColour)
			.AutoWrapText(true)
			.Visibility(Field.HelpText.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible)
		]

		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 8.f, 0.f, 0.f)
		[
			BuildAnswerControl(Field)
		]

		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 5.f, 0.f, 0.f)
		[
			SNew(STextBlock)
			.Text(this, &SProtokitePlaytestFormWidget::GetProblemText, FieldId)
			.Visibility(this, &SProtokitePlaytestFormWidget::GetProblemVisibility, FieldId)
			.Font(Font(10))
			.ColorAndOpacity(ProblemColour)
			.AutoWrapText(true)
		];
}

TSharedRef<SWidget> SProtokitePlaytestFormWidget::BuildAnswerControl(const FProtokitePlaytestFormField& Field)
{
	const FString FieldId = Field.Id;

	if (Field.IsOfKind(ProtokitePlaytestFormFieldTypes::TextArea))
	{
		return SNew(SBox).HeightOverride(96.f)
		[
			SNew(SMultiLineEditableTextBox)
			.Text(FText::FromString(Answers.GetText(FieldId)))
			.AutoWrapText(true)
			.Justification(ProtokitePlaytestPanelTexts::GetJustification(Language))
			.OnTextChanged_Lambda([this, FieldId](const FText& Text) { Answers.SetText(FieldId, Text.ToString()); })
		];
	}

	if (Field.IsOfKind(ProtokitePlaytestFormFieldTypes::Rating))
	{
		return BuildRating(Field);
	}

	if (Field.IsOfKind(ProtokitePlaytestFormFieldTypes::Select))
	{
		return BuildSelect(Field);
	}

	if (Field.IsOfKind(ProtokitePlaytestFormFieldTypes::Checkbox))
	{
		// Recorded straight away, unticked, because the server counts a checkbox as answered whichever way it is set.
		// Leaving it unrecorded would make a required checkbox impossible to satisfy without ticking it, which is
		// stricter than the server and would refuse a submit it would have taken. Only the first time the form is drawn:
		// drawn again in the other language, it shows what the player set.
		if (!Answers.IsAnswered(FieldId))
		{
			Answers.SetChecked(FieldId, false);
		}
		return SNew(SCheckBox)
			.IsChecked_Lambda([this, FieldId]() { return Answers.IsChecked(FieldId) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			// The box keeps its own width and the rest of the row is its free room, for the same reason as the rating's.
			.CheckBoxContentUsesAutoWidth(false)
			.OnCheckStateChanged_Lambda([this, FieldId](ECheckBoxState State)
			{
				Answers.SetChecked(FieldId, State == ECheckBoxState::Checked);
			});
	}

	// Text, and every kind this plugin does not know -- which the server reads as text as well, so a form using a
	// newer kind stays answerable instead of leaving a question nobody can fill in.
	return SNew(SEditableTextBox)
		.Text(FText::FromString(Answers.GetText(FieldId)))
		.Justification(ProtokitePlaytestPanelTexts::GetJustification(Language))
		.OnTextChanged_Lambda([this, FieldId](const FText& Text) { Answers.SetText(FieldId, Text.ToString()); });
}

TSharedRef<SWidget> SProtokitePlaytestFormWidget::BuildRating(const FProtokitePlaytestFormField& Field)
{
	const FString FieldId = Field.Id;
	const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);

	for (int32 Score = ProtokitePlaytestRatings::Lowest; Score <= ProtokitePlaytestRatings::Highest; ++Score)
	{
		Row->AddSlot().AutoWidth().Padding(0.f, 0.f, 6.f, 0.f)
		[
			SNew(SBox).WidthOverride(44.f)
			[
				SNew(SButton)
				.HAlign(HAlign_Center)
				// Western digits whatever the game's own language is, as in every text of the form.
				.Text(FText::FromString(FString::FromInt(Score)))
				.OnClicked_Lambda([this, FieldId, Score]()
				{
					// Picking the score already chosen clears it, so an optional rating can be taken back.
					Answers.SetRating(FieldId, Answers.GetRating(FieldId) == Score ? 0 : Score);
					return FReply::Handled();
				})
				.ButtonColorAndOpacity_Lambda([this, FieldId, Score]()
				{
					return Answers.GetRating(FieldId) == Score
						? FSlateColor(FLinearColor(0.20f, 0.52f, 0.96f, 1.f))
						: FSlateColor(FLinearColor(0.16f, 0.17f, 0.20f, 1.f));
				})
			]
		];
	}
	// The row's free room comes last. Slate reverses a row laid out right to left, so the buttons then start from
	// the right, where an Arabic form is read from; left to right nothing moves.
	Row->AddSlot().FillWidth(1.f)
	[
		SNew(SSpacer)
	];
	return Row;
}

TSharedRef<SWidget> SProtokitePlaytestFormWidget::BuildSelect(const FProtokitePlaytestFormField& Field)
{
	const FString FieldId = Field.Id;

	// The combo box holds a pointer to its list of options, so the list has to outlive this call and never move.
	const TSharedRef<TArray<TSharedPtr<FString>>> Options = SelectOptionLists.Add_GetRef(MakeShared<TArray<TSharedPtr<FString>>>());
	for (const FString& Option : Field.Options)
	{
		Options->Add(MakeShared<FString>(Option));
	}

	return SNew(SComboBox<TSharedPtr<FString>>)
		.OptionsSource(&Options.Get())
		.OnGenerateWidget_Lambda([this](TSharedPtr<FString> Option)
		{
			return SNew(STextBlock).Text(FText::FromString(Option.IsValid() ? *Option : FString())).Font(Font(11))
				.Justification(ProtokitePlaytestPanelTexts::GetJustification(Language));
		})
		.OnSelectionChanged_Lambda([this, FieldId](TSharedPtr<FString> Option, ESelectInfo::Type)
		{
			if (Option.IsValid())
			{
				Answers.SetChosenOption(FieldId, *Option);
			}
		})
		[
			SNew(STextBlock)
			.Font(Font(11))
			.Justification(ProtokitePlaytestPanelTexts::GetJustification(Language))
			.Text_Lambda([this, FieldId]()
			{
				const FString Chosen = Answers.GetText(FieldId);
				return Chosen.IsEmpty() ? ProtokitePlaytestPanelTexts::GetText(EText::ChooseOne, Language) : FText::FromString(Chosen);
			})
		];
}

FText SProtokitePlaytestFormWidget::GetProblemText(FString FieldId) const
{
	for (const FProtokitePlaytestFormProblem& Problem : Problems)
	{
		if (Problem.FieldId.Equals(FieldId, ESearchCase::CaseSensitive))
		{
			return FText::FromString(Problem.Message);
		}
	}
	return FText::GetEmpty();
}

EVisibility SProtokitePlaytestFormWidget::GetProblemVisibility(FString FieldId) const
{
	return GetProblemText(FieldId).IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
}

EVisibility SProtokitePlaytestFormWidget::GetProblemsNoteVisibility() const
{
	return Problems.Num() > 0 ? EVisibility::Visible : EVisibility::Collapsed;
}

FText SProtokitePlaytestFormWidget::GetLanguageSwitchLabelForTesting() const
{
	return LanguageSwitchLabel.IsValid() ? LanguageSwitchLabel->GetText() : FText::GetEmpty();
}

FReply SProtokitePlaytestFormWidget::SwitchLanguage()
{
	using ELanguage = EProtokitePlaytestTextLanguage;
	Language = Language == ELanguage::Arabic ? ELanguage::English : ELanguage::Arabic;
	// The same answers as the last send, so the same problems, said in the new language.
	if (Problems.Num() > 0)
	{
		Problems = AnswersAtLastSend.FindProblems(Form, Language);
	}
	Draw();
	OnLanguageChosen.ExecuteIfBound(Language);
	// The switch pressed belonged to the form drawn before: focus goes to the form itself.
	return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::SetDirectly);
}

FText SProtokitePlaytestFormWidget::GetProblemsNoteForTesting() const
{
	return ProtokitePlaytestPanelTexts::GetText(EText::ProblemsNote, Language);
}

TArray<FProtokitePlaytestFormProblem> SProtokitePlaytestFormWidget::TrySubmit()
{
	// Checked here so a player is told before a request is spent, with the same rules the server keeps. Shown only
	// from now on: a form complaining while someone is still typing reads as broken.
	AnswersAtLastSend = Answers;
	Problems = Answers.FindProblems(Form, Language);
	if (Problems.Num() == 0)
	{
		OnSubmitted.ExecuteIfBound(Answers);
	}
	return Problems;
}

EVisibility SProtokitePlaytestFormWidget::GetSendRecordingVisibility() const
{
	// Offered only while there is something to send. A playtest that records no video, or one whose recording has
	// already stopped, shows nothing rather than a button that would do nothing.
	if (bAskedForTheRecording || !CanSendRecording.IsBound())
	{
		return EVisibility::Collapsed;
	}
	return CanSendRecording.Execute() ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SProtokitePlaytestFormWidget::GetRecordingOnItsWayVisibility() const
{
	// Only once sending really began, never merely because the button was pressed.
	return bTheRecordingIsOnItsWay ? EVisibility::Visible : EVisibility::Collapsed;
}

FReply SProtokitePlaytestFormWidget::SendTheRecording()
{
	// Remembered here rather than read back from the recording: there is one recording a launch, so asking twice could
	// only ever send the same video again, and the player should see that their asking was taken.
	bAskedForTheRecording = true;
	bTheRecordingIsOnItsWay = OnSendRecording.IsBound() && OnSendRecording.Execute();
	return FReply::Handled();
}
