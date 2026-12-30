// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Http/FlockAnswersForTheGame.h"
#include "Containers/Ticker.h"

void FFlockAnswersForTheGame::Add(TFunction<void()>&& Answer)
{
	Answers.Enqueue(MoveTemp(Answer));
	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Self = AsShared()](float)
	{
		Self->HandOver();
		return false;
	}));
}

bool FFlockAnswersForTheGame::HandOver()
{
	bool bHandedOver = false;
	TFunction<void()> Answer;
	while (Answers.Dequeue(Answer))
	{
		// Counted off before it runs: an answer that shuts Flock down does not wait for itself.
		--Expected;
		const TFunction<void()> Mine = MoveTemp(Answer);
		Mine();
		bHandedOver = true;
	}
	return bHandedOver;
}
