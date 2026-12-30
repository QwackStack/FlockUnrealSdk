// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Framework/Application/IInputProcessor.h"
#include "InputCoreTypes.h"
#include "Input/Events.h"

/**
 * Watches for one key, or one mouse button, above the game's input.
 *
 * A Slate input processor rather than a binding on a player controller: a playtest build should not need the game to
 * add an input action, and a game that swaps controllers or runs without one would lose the binding. It only ever
 * answers the one key it was given, so the game's own input is untouched.
 */
class FProtokitePlaytestKeyWatcher : public IInputProcessor
{
public:
	/** InOnPressed answers whether it used the press; one it did not use goes on to the game. */
	FProtokitePlaytestKeyWatcher(const FKey& InKey, TFunction<bool()> InOnPressed)
		: Key(InKey)
		, OnPressed(MoveTemp(InOnPressed))
	{
	}

	virtual void Tick(const float, FSlateApplication&, TSharedRef<ICursor>) override {}

	virtual bool HandleKeyDownEvent(FSlateApplication&, const FKeyEvent& Event) override
	{
		return Event.GetKey() == Key && !Event.IsRepeat() && OnPressed();
	}

	virtual bool HandleMouseButtonDownEvent(FSlateApplication&, const FPointerEvent& Event) override
	{
		return Event.GetEffectingButton() == Key && OnPressed();
	}

	/** The second of two quick presses arrives as this instead of as a press. */
	virtual bool HandleMouseButtonDoubleClickEvent(FSlateApplication& Application, const FPointerEvent& Event) override
	{
		return HandleMouseButtonDownEvent(Application, Event);
	}

private:
	FKey Key;
	TFunction<bool()> OnPressed;
};
