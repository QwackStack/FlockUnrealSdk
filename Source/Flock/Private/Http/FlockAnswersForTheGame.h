// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Queue.h"
#include "Templates/SharedPointer.h"

/**
 * Answers heard on the engine's HTTP thread, waiting for the game thread. The module holds the one there is, as the engine has one
 * HTTP module: the wait at a game's end is for every request, whichever client sent it.
 *
 * Handed over from the core ticker, never from the engine's own HTTP callbacks: those cannot run inside one another, and a game may
 * shut Flock down, which waits for requests, from what it does with an answer.
 */
class FFlockAnswersForTheGame : public TSharedFromThis<FFlockAnswersForTheGame>
{
public:
	/** One more answer is to come. Game thread. */
	void Expect() { ++Expected; }

	/** An expected answer will not come: the request never started. Game thread. */
	void StopExpecting() { --Expected; }

	/** Whether an answer is still to be heard or handed over. Game thread. */
	bool IsExpecting() const { return Expected > 0; }

	/** Hands an answer to the game thread with its next frame, or with the next HandOver. Any thread. */
	void Add(TFunction<void()>&& Answer);

	/** Hands over every answer that has come, and says whether there was any. Game thread; an answer may itself lead back here. */
	bool HandOver();

private:
	TQueue<TFunction<void()>, EQueueMode::Mpsc> Answers;
	int32 Expected = 0;
};

/** The one the module holds. Game thread, while the module is loaded. */
TSharedRef<FFlockAnswersForTheGame> FlockAnswersForTheGame();
