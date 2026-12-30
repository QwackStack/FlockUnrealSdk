// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"

/**
 * Gives requests already on their way a bounded chance to finish, for the moment a game is shutting down.
 *
 * The last thing an SDK does is the thing most likely to be lost. A session end is sent from shutdown and the game
 * then tears down around it, so the request is abandoned part-way: the engine's own HTTP module reports "Unbinding
 * delegates for N outstanding Http Requests" and drops them, leaving the session open on the server with no duration.
 * Nothing fails and the SDK logs nothing, because the completion that would have reported it is the thing being
 * unbound.
 *
 * Called while the SDK is still alive, so those completions actually run and say what became of the request. The wait
 * is bounded: requests get two seconds, whatever is still going is cancelled, and a request sent by an answer heard in those two
 * seconds gets the same once more (six seconds at the very most), so it cannot hang a game's exit, and a request that does not make it is cancelled exactly as it would have been a
 * moment later.
 *
 * This matters more than a lost request usually would for a session end with no second chance: one that was not saved
 * first is not re-sent on a later launch, so an end lost here leaves a session open for good.
 */
FLOCK_API void FlockFinishRequestsBeforeShutdown();

/**
 * Whether a shutdown waits for requests on their way: always when the game is ending, since whatever is in flight then
 * (a purchase, a save, a seat given up) loses its answer with the process, and after a session end was just sent. An
 * explicit shutdown mid-game with nothing of its own to send does not hold the game thread.
 */
FLOCK_API bool FlockShouldFinishRequestsBeforeShutdown(bool bGameEnding, bool bSessionEndSent);
