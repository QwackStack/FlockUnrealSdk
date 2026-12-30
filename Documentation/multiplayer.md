# Multiplayer

Flock's multiplayer is player-hosted: players group up in **parties**, find each other through **matchmaking** or a
join code, and one of them hosts the game session. This guide covers what ships today: **parties**, **sessions**,
**matchmaking**, **connecting players** directly, through **Flock's relay** for players who cannot reach each other directly,
or through a connection of the game's own, and the host **letting in only the session's players**.

Everything here goes through `FFlockMultiplayerProvider`, from `UFlockSubsystem::GetMultiplayerProvider()`. Make its
calls from the game thread. Every party, session and matchmaking call except `GetMatchmakingQueues` needs a signed-in player and fails with `Auth` when
there is none, without a request. From Blueprint, every call is a node under *Flock | Multiplayer*, and a ready-made game
mode lets in only the session's players: see [Blueprint](#blueprint).

In the C++ samples, `Flock` is the Flock subsystem: `GetGameInstance()->GetSubsystem<UFlockSubsystem>()` from an actor or
a widget, `GetSubsystem<UFlockSubsystem>()` inside your game instance. The SDK holds the party and the session it hands
back, so a completion needs to capture nothing to use them; keep them in a `UPROPERTY` of your own (the game instance's,
which outlives level changes) when you need them later.

## Parties

A party is a group of players who will search for a match together. Its **leader** made it, or was handed the lead;
the others joined with its **invite code**, which a player reads out or pastes to a friend. A player is in one party at
a time per game.

**A party lasts until the player leaves it, across launches.** Quitting the game does not leave it, and nothing times it
out on the server. So call `GetMyParty` after the player signs in: it hands back the party the player is still in, or
null.

**Making a party**, which the player then leads:

```cpp
#include "FlockSubsystem.h"
#include "Providers/FlockMultiplayerProvider.h"
#include "Multiplayer/FlockParty.h"

FFlockMultiplayerProvider* Multiplayer = Flock->GetMultiplayerProvider();

// A party of up to 4 (the server's default when the size is left unset), with a setting of the game's own.
Multiplayer->CreateParty(4, FFlockCommandData().Set(TEXT("Mode"), TEXT("duo")),
    [](TFlockResult<UFlockParty*> Result)
    {
        if (!Result.IsSuccess())
        {
            // PartyAlreadyInParty: the player is in one already, and GetMyParty returns it.
            UE_LOG(LogTemp, Warning, TEXT("%s"), *Result.Error.ToDisplayText());
            return;
        }
        // Show the code: the player reads it out or pastes it to a friend.
        UE_LOG(LogTemp, Display, TEXT("Invite code: %s"), *Result.Value->GetInviteCode());
    });
```

**Joining one by its code**, which a friend typed in:

```cpp
// InviteCode: the code the player typed, in any letter case.
Flock->GetMultiplayerProvider()->JoinParty(InviteCode, [](TFlockResult<UFlockParty*> Result)
{
    if (!Result.IsSuccess())
    {
        if (Result.Error.ErrorCode == EFlockErrorCode::PartyInvalidInviteCode)
        {
            // No open party has that code: ask the player to check it.
        }
        UE_LOG(LogTemp, Warning, TEXT("%s"), *Result.Error.ToDisplayText());
        return;
    }
    UFlockParty* Party = Result.Value;
    UE_LOG(LogTemp, Display, TEXT("In %s's party, %d players"), *Party->GetLeaderPlayerId(), Party->GetMembers().Num());
});
```

**After signing in**, the party the player is still in, or none:

```cpp
Flock->GetMultiplayerProvider()->GetMyParty([](TFlockResult<UFlockParty*> Result)
{
    if (Result.IsSuccess() && Result.Value != nullptr)
    {
        // Still in a party from an earlier launch: show its lobby again.
    }
});
```

| Call | Does |
|---|---|
| `CreateParty(MaxSize, Settings, OnComplete)` | Makes a party with the player as its leader and only member. Size 2 to 64; unset is 4. |
| `JoinParty(InviteCode, OnComplete)` | Joins by code. Joining the party the player is already in returns it. |
| `GetMyParty(OnComplete)` | The player's party, read now, or null. The same object each time while it lasts. |

Each call returns an `FFlockRequestHandle`; cancelling it completes the call as `Cancelled`. A create or join the server had
already taken is left in the background, and the next `CreateParty` or `JoinParty` is sent once that is done, so it is not
refused as already in a party. When the server's answer never came, the SDK asks the server
which party the player is in and leaves it if that call could have brought it. A cancel that lands once the SDK holds the party (while it reads the player's search for a
match, each call's last step) hands the party over instead.

### The party object

`UFlockParty` is a Blueprint type; its state reads from Blueprint and C++ alike.

| Read | Gives |
|---|---|
| `GetId()`, `GetInviteCode()` | the party, and the code others join with |
| `GetLeaderPlayerId()`, `IsLeader()` | who leads, and whether it is the signed-in player |
| `GetMembers()` | the players, in the order they joined; when the leader leaves, the first of the others leads |
| `GetMaxSize()` | how many players it takes |
| `GetSettings()` | the game's own data, an `FFlockJsonData` read by dotted path (`TryGetString`, `TryGetInt`, ...) with its keys as written |
| `GetEndReason()`, `HasEnded()` | why it stopped being the player's, or `None` |

Its calls, each completing with the party as it stands afterwards:

| Call | Who | Does |
|---|---|---|
| `Leave(OnComplete)` | anyone | Leaves. If the server says the player is already out, that counts as leaving. The last one out disbands it. |
| `Kick(PlayerId, OnComplete)` | leader | Removes another player. The leader cannot remove themselves. |
| `MakeLeader(PlayerId, OnComplete)` | leader | Hands the lead to another player in the party. |
| `Update(MaxSize, Settings, OnComplete)` | leader | Changes the size, the settings or both; leave one unset to keep it. New settings replace all of the old ones, and the size cannot go below the players already in it. Updates made one right after the other are sent in that order, one at a time. |
| `Disband(OnComplete)` | leader | Ends the party for everyone in it. |
| `HostSession(Settings, OnComplete)` | leader | Hosts a session with every member seated: see [Playing together without matchmaking](#playing-together-without-matchmaking). |

A call on a party that has ended is refused (`Validation`) without a request. The server decides who may do what: a
member who does not lead gets `PartyNotPartyLeader`, a 403 that means "not allowed", never "signed out".

### Keeping it current

The SDK reads a held party again every **Party Refresh Seconds** (Project Settings → Plugins → Flock SDK Settings → Multiplayer; 10 by
default, about 6 requests a minute per player; 0 turns it off), after each change the game makes, and on every
`GetMyParty`. Only the newest reading changes the party: a reading sent before another one landed, or before one of
the game's own changes finished, changes nothing, so the party never steps back to an older state.

Between those reads the server tells the SDK that something changed, and the party is read again within about two seconds: another
player's change does not wait for the refresh. While a party, a search or a session is held, the SDK keeps one request open for this,
which the server answers when there is news or after at most 20 seconds. Nothing depends on it: where it cannot run (a server without live
updates, or an **Http Timeout Seconds** under 1.5), the reads go on at their intervals. With Party Refresh Seconds at 0 the party is
not read this way either.

| Event | Raised when |
|---|---|
| `OnMembersChanged` | someone joined, left or was removed |
| `OnLeaderChanged` | another player leads now |
| `OnSettingsChanged` | the leader changed the party's size or its settings |
| `OnSessionHosted(Session)` | a member of the party hosts a session this player is seated in: see [Playing together without matchmaking](#playing-together-without-matchmaking) |
| `OnEnded(Reason)` | the party stopped being the player's, once |

Each is raised with the party already up to date, and is assignable from Blueprint. The end's reasons:

| `EFlockPartyEndReason` | Means |
|---|---|
| `Left` | the player left it, with `Leave`, even if a refresh saw it first |
| `Disbanded` | the player disbanded it |
| `Removed` | the server no longer lists the player in it: the leader removed them, it was disbanded, or they left it on another device |
| `SignedOut` | the player signed out or another player signed in. The party reads as ended at once, and `OnEnded` is raised on the next frame. The player is still in it on the server, so the next sign-in's `GetMyParty` returns it again. |

When Flock shuts down, a held party ends as `SignedOut` without raising anything. A refresh never takes up another party
the player is in: only a call the game makes does.

### Playing together without matchmaking

The leader hosts a [session](#sessions) for the party, and every member gets a seat in it. Each game hears of it through the
party, so take the session in one place: `OnSessionHosted`, raised on every member's game, the leader's included.

```cpp
// MyLobbyWidget.h
UFUNCTION()
void HandleSessionHosted(UFlockMultiplayerSession* Session);

// MyLobbyWidget.cpp, once the lobby shows the party.
Party->OnSessionHosted.AddDynamic(this, &UMyLobbyWidget::HandleSessionHosted);

if (Party->IsLeader())
{
    Party->HostSession(FFlockMultiplayerSessionSettings().SetMode(TEXT("coop")), nullptr);
}

void UMyLobbyWidget::HandleSessionHosted(UFlockMultiplayerSession* Session)
{
    // Held like any other session: connect to it, see Connecting players.
}
```

A seat a member held in another session is given up, and the party's search for a match ends. It is refused with
`MultiplayerSessionFull` when the party has more players than the session has seats, and with `MultiplayerVersionMismatch`
when a member plays another Game Version, unless the settings turn Same Version Only off. The leader's game hears of the
session before its call completes; the others hear of it from the party's refresh. With Party Refresh Seconds at 0 a member's
game never raises `OnSessionHosted`; it finds the session with `GetMySession`. The session of a match is handed over by `OnSearchEnded` instead.

### Lost answers and sign-ins

Create, kick, make leader and disband are never sent twice after an answer that was lost: a second try could make a
second party or be refused for a change that already happened. Join, leave, update and the reads are tried again. Every
party request is sent only for the sign-in it was made under, so a retry never goes out as the next player.

### Common refusals

| Code | Means |
|---|---|
| `PartyAlreadyInParty` | the player is in a party already; `GetMyParty` returns it |
| `PartyInvalidInviteCode` | no open party has that code |
| `PartyFull` | no free places, or a size below the players already in it |
| `PartyNotPartyLeader` | only the leader can do that |
| `PartyCannotKickLeader` | the leader cannot remove themselves |
| `PartyTargetNotAMember` | that player is not in the party |
| `PartyNotFound` | the party is gone for this player; the SDK ends it as `Removed` |

Every refusal carries a hint naming the fix; see [Errors](errors.md).

## Sessions

A session is one game the players play together. Its **host** is the player whose game the others connect to; the host
made it, or was handed hosting when the host before them left. Other players take a seat with its **join code**. A player
holds one seat at a time per game: hosting or joining another session gives the old seat up.

```cpp
#include "FlockSubsystem.h"
#include "Providers/FlockMultiplayerProvider.h"
#include "Multiplayer/FlockMultiplayerSession.h"

FFlockMultiplayerProvider* Multiplayer = Flock->GetMultiplayerProvider();

// Host a session of up to 4 with data of the game's own; only players on this build's Game Version can join.
Multiplayer->HostSession(4, FFlockCommandData().Set(TEXT("map"), TEXT("dust")), /*bSameVersionOnly*/ true,
    [](TFlockResult<UFlockMultiplayerSession*> Result)
    {
        if (!Result.IsSuccess())
        {
            UE_LOG(LogTemp, Warning, TEXT("%s"), *Result.Error.ToDisplayText());
            return;
        }
        // Show the code, then bring the players in: see Connecting players.
        UE_LOG(LogTemp, Display, TEXT("Join code: %s"), *Result.Value->GetJoinCode());
    });

// A friend joins with the code, in any letter case. JoinCode: what the player typed.
Multiplayer->JoinSession(JoinCode, [](TFlockResult<UFlockMultiplayerSession*> Result)
{
    if (!Result.IsSuccess())
    {
        // MultiplayerInvalidJoinCode, MultiplayerSessionFull, MultiplayerVersionMismatch: see Common refusals.
        UE_LOG(LogTemp, Warning, TEXT("%s"), *Result.Error.ToDisplayText());
    }
});

// After a restart: the session the player is still seated in, or null.
Multiplayer->GetMySession([](TFlockResult<UFlockMultiplayerSession*> Result) { /* Result.Value may be null */ });
```

| Call | Does |
|---|---|
| `HostSession(MaxPlayers, Data, bSameVersionOnly, OnComplete)` | Makes a session with the player as its host and only player. 2 to 16 players; unset takes the game's own player count from the dashboard (8 unless changed there). With `bSameVersionOnly` (the server's default) only players on the host's Game Version can join. |
| `HostSession(Settings, OnComplete)` | The same with every setting a session has, a public one included: see [Session settings](#session-settings). |
| `JoinSession(JoinCode, OnComplete)` | Takes a seat by code. Joining the session the player is seated in returns it. |
| `GetSession(SessionId, OnComplete)` | Reads a session the player holds or once held a seat in. The held session comes back as the same object; one the player is no longer seated in comes back ended, and is not held. |
| `GetMySession(OnComplete)` | The session the player is seated in, found without its id, or null when seated nowhere. |
| `BrowseSessions(Mode, Map, Page, Limit, OnComplete)` | Lists the public sessions the player can join now: see [Public sessions](#public-sessions). |
| `JoinSessionById(SessionId, OnComplete)` | Takes a seat in a public session by its id. A player who held a seat in a private one can come back to it the same way. |
| `QuickJoin(Settings, OnComplete)` | Takes a seat in the fullest public session that fits, or hosts one. |

Each call returns an `FFlockRequestHandle`; cancelling it completes the call as `Cancelled`. A host or join the server had
already taken is given up in the background: a session hosted that way ends, a seat taken is left, and the next call that takes a seat
is sent once that is done.

### Session settings

`FFlockMultiplayerSessionSettings` holds what a session is hosted with, and what its host changes later with `Update`. Give a
setting with its `Set` call, and only those given are sent:

| Setting | Not given, hosting takes |
|---|---|
| `SetPublic` | private: joined with its join code only |
| `SetOpenToNewPlayers` | open; closed, nobody new gets in, by its join code either |
| `SetMode`, `SetMap` | none; what players browse by, 32 and 64 characters at most |
| `SetMaxPlayers` | the game's own player count from the dashboard; 2 to 16 |
| `SetData` | none; the game's own data, under 4 KB. Everyone who browses reads a public session's data, so keep anything private out of it. |
| `SetSameVersionOnly` | only players on the host's Game Version; given when hosting only |

### Public sessions

A public session is listed for every player of the game, and joined by its id or with a quick join.

```cpp
const FFlockMultiplayerSessionSettings Duel = FFlockMultiplayerSessionSettings()
    .SetPublic(true).SetMode(TEXT("duel")).SetMaxPlayers(4);
Multiplayer->HostSession(Duel, OnSession);

// Newest first: the first page of 20 with this mode, on any map.
Multiplayer->BrowseSessions(TEXT("duel"), FString(), 1, 20, [](TFlockResult<FFlockMultiplayerSessionListPage> Result)
{
    if (!Result.IsSuccess())
    {
        UE_LOG(LogTemp, Warning, TEXT("%s"), *Result.Error.ToDisplayText());
        return;
    }
    for (const FFlockMultiplayerSessionListing& Listed : Result.Value.Items)
    {
        UE_LOG(LogTemp, Display, TEXT("%s: %d of %d players"), *Listed.Id, Listed.PlayersSeated, Listed.MaxPlayers);
    }
});

// The session the player chose from the list. ChosenId: its Id.
Multiplayer->JoinSessionById(ChosenId, OnSession);

// Or a seat in the fullest session with this mode; when there is none, a new public one this player hosts.
Multiplayer->QuickJoin(FFlockMultiplayerSessionSettings().SetMode(TEXT("duel")), OnSession);
```

`OnSession` is a completion like the ones above, taking a `TFlockResult<UFlockMultiplayerSession*>`; after a quick join,
`IsHost()` says whether the player hosts.

- The list holds what the player can join now: open to new players, with a free seat, on a Game Version they take. `Mode` and
  `Map` match letter for letter, and empty means any. `Limit` is 1 to 50; `Total` counts the sessions on every page, and `bHasMore`
  says a page follows. A session the host removed this player from can still be listed; joining it is refused with `MultiplayerKicked`.
- Each `FFlockMultiplayerSessionListing` has the session's `Id`, `HostPlayerId`, `PlayersSeated`, `MaxPlayers`, `FreeSeats`, `Mode`,
  `Map`, `Data`, `GameVersionId` and `bSameVersionOnly`.
- A player may ask for the list 30 times a minute by default, so ask when the player opens or refreshes it.
- A quick join only looks at `Mode` and `Map` to find a session; the other settings are for the session it hosts when none fits. That
  session is always public and open, so settings that say private or closed are refused (`Validation`).
- A quick join seats one player. Friends play together through [their party](#playing-together-without-matchmaking).

### The session object

`UFlockMultiplayerSession` is a Blueprint type; its state reads from Blueprint and C++ alike.

| Read | Gives |
|---|---|
| `GetId()`, `GetJoinCode()` | the session, and the code others join with. Only the host reads the code of a private session, which a session is unless its host made it public; it is empty for the other players, so the host hands it out |
| `GetHostPlayerId()`, `IsHost()` | who hosts, and whether it is the signed-in player |
| `GetPlayers()` | the players seated now, longest seated first; when the host leaves, the first of the others hosts. Each one's `Team` is the [team](#teams) matchmaking put them on |
| `HasReplacementSearch()`, `GetReplacementSearch()` | the newest search for [replacement players](#replacement-players) |
| `GetMaxPlayers()` | how many players it takes |
| `GetData()` | the game's own data, as the host last set it, an `FFlockJsonData` with its keys as written |
| `IsPublic()`, `IsOpenToNewPlayers()`, `GetMode()`, `GetMap()` | its [settings](#session-settings) |
| `HasConnection()`, `GetConnection()` | how to reach the host, as the host published it: a `Mode` and its `Values` |
| `GetEndReason()`, `HasEnded()` | why it stopped being the player's, or empty while it lasts |

Its calls, each completing with the session as it stands afterwards:

| Call | Who | Does |
|---|---|---|
| `Leave(OnComplete)` | anyone | Gives the seat up. If the server says the player is already out, that counts as leaving. When the host leaves, the longest seated of the others hosts; the last one out closes the session. |
| `End(OnComplete)` | host | Ends the session for every player. |
| `MakeHost(PlayerId, OnComplete)` | host | Hands hosting to another seated player, who then publishes their own connection. |
| `Update(Settings, OnComplete)` | host | Changes the [settings](#session-settings) given and leaves the others. An empty mode or map clears it, new data replaces all of the old, the size cannot go below the players seated, and Same Version Only cannot be changed. Updates made one right after the other are sent in that order, one at a time. |
| `Kick(PlayerId, OnComplete)` | host | Removes another player, who cannot join this session again; their session ends as `kicked`. One connected through Travel To Session is disconnected. |
| `FindReplacementPlayers(TimeLimitSeconds, OnComplete)`, `StopFindingReplacementPlayers(OnComplete)` | host | Fills the free seats of a match's session: see [Replacement players](#replacement-players). |
| `NewJoinCode(OnComplete)` | host | Gives the session a new join code, read with `GetJoinCode()`. The old one stops working; seated players stay. |
| `PublishConnection(Mode, Values, OnComplete)` | host | Says how to reach the host: a mode (32 characters at most) and the values it needs, under 4 KB in all. Replaces what was published before. |
| `RequestJoinToken(OnComplete)` | anyone | A token proving the player holds a seat, to send the host when connecting; good for 60 s. |
| `VerifyJoinToken(Token, OnComplete)` | host | Checks a token a connecting player sent and answers that player's id; refused with `MultiplayerInvalidJoinToken` when it is not good for this session. |

A call on a session that has ended is refused (`Validation`) without a request. The server decides who may do what: a
player who does not host gets `MultiplayerNotHost`, a 403 that means "not allowed", never "signed out".

Bringing the players' games together adds `TravelToSession`, `PublishDirectConnection`, `WaitForConnection` and
`FindDirectAddress`: see [Connecting players](#connecting-players).

### Keeping the seat, and keeping it current

While the player holds a session, the SDK keeps the seat with a **heartbeat** at the interval the server gives for the
game's timeouts (every 20 s at the defaults). Every session route answers the whole session, so each heartbeat's answer,
and each call's, brings the session up to date: the game needs no reads of its own to see players come and go. Only the
newest reading changes the session; one sent before another landed, or before one of the game's own changes finished,
changes nothing. The server also tells the SDK when the session changed, and it is then read at once rather than at the next
heartbeat (see [Keeping it current](#keeping-it-current)).

The server gives a seat up when it stops hearing from the player (90 s by default; 60 s for the host, after which hosting
moves on). Heartbeats run from the core ticker, which keeps ticking while a desktop game is minimized or covered; a game
that is paused past the timeouts loses its seat, and the first heartbeat back ends the session as `dropped`. A player the host
removed hears it the same way, as `kicked`. A heartbeat
the server refuses for another reason stops with one warning; the next `GetSession` or `GetMySession` starts them again.

| Event | Raised when |
|---|---|
| `OnPlayersChanged` | a player took or gave up a seat, or moved to another team |
| `OnHostChanged` | another player hosts now |
| `OnConnectionChanged` | the host published how to reach it, or published again, or hosting moved and the old address was cleared |
| `OnSettingsChanged` | the host changed the session's settings or data; raised on every player's game, the host's included. A new join code raises it for those who can read the code: every player of a public session, the host alone of a private one |
| `OnReplacementSearchChanged` | the search for replacement players started, filled a seat, had one more to fill, or stopped searching |
| `OnEnded(Reason)` | the session stopped being the player's, once |

Each is raised with the session already up to date, and is assignable from Blueprint. **When hosting moves, the old host's
address is cleared** until the new host publishes theirs, so `HasConnection()` is false meanwhile.

The end's reasons are strings, because the server can add more; compare with `FlockMultiplayerSessionEndReasons` and keep
a default:

| Reason | Means |
|---|---|
| `ended_by_host` | the host ended it |
| `host_left` | the host left and nobody was left to take over |
| `expired` | it reached the game's longest session age |
| `empty` | every player left |
| `left` | the player left it, with `Leave` or from another device; the game's own leave is `left` even when it closed the session |
| `dropped` | the server stopped hearing from the player and gave the seat up |
| `kicked` | the host removed the player, who cannot join this session again |
| `moved_to_another_session` | the player hosted or joined another session, or their party's leader hosted one for the party (`left` when the old session's heartbeat hears of it first) |
| `signed_out` | the player signed out or another player signed in. The session reads as ended at once, and `OnEnded` is raised on the next frame. |

A call that finds the player out of the session (`MultiplayerSessionNotFound`, `MultiplayerNotAParticipant`,
`MultiplayerKicked`) reads the session once to learn why, ends it with that reason, then fails with its own code. A player
dropped or removed before the session itself ended hears `dropped` or `kicked`, not the session's own reason.

### Quitting

When the game quits (its game instance shuts down, Play In Editor stopping included), the SDK gives the seat up on the way
out without waiting for the answer, so the others see the player go at once rather than when the server stops hearing from
them. The session ends as `left`, raising nothing. A game that shuts Flock down itself (`ShutdownSdk`) keeps the seat: the
session ends here as `signed_out` without raising anything, and after initializing again, within the game's timeouts,
`GetMySession` finds it.

### Lost answers and sign-ins

Host, quick join, end, make host and kick are never sent twice after an answer that was lost: a second host would make a second
session, and a second end, hand-over or kick would be refused. Join, leave, update, a new join code, finding replacement players and stopping it, publish, the reads (browsing
included), heartbeats and the token calls are tried again.
Every session request is sent only for the sign-in it was made under, so a retry never goes out as the next player.

### Common refusals

| Code | Means |
|---|---|
| `MultiplayerInvalidJoinCode` | no open session has that code |
| `MultiplayerSessionFull` | no free seats |
| `MultiplayerSessionClosed` | the host closed the session to new players, replacements included |
| `MultiplayerKicked` | the host removed this player, who cannot join the session again |
| `MultiplayerVersionMismatch` | the session keeps to another Game Version |
| `MultiplayerNotHost` | only the host can do that |
| `MultiplayerTargetNotAParticipant` | that player holds no seat in it |
| `MultiplayerCannotKickHost` | the host tried to remove themselves; hand hosting over and leave, or end the session |
| `MultiplayerMaxPlayersBelowSeated` | `Update` asked for fewer seats than players seated |
| `MultiplayerBackfillUnavailable` | replacement players asked for a session no queue made, or whose queue is gone |
| `MultiplayerNoOpenSeats` | replacement players asked for a session that already holds as many players as its queue matches; the seat may just have been filled, so look at `GetPlayers()` |
| `MultiplayerInvalidJoinToken` | a wrong, expired or other session's join token |
| `MultiplayerSessionNotFound` | the session is over, the player holds no seat in it, or `JoinSessionById` named a private one; a held session is ended with the reason a reading gives |

## Matchmaking

Each mode of your game is a **queue** with a smallest and largest number of players, made in the Flock dashboard. A
player, or a whole party, searches in a queue by its name (letter for letter, case included); once the queue holds enough
players, Flock makes a match and seats the players in a session. A party is matched as one group and never split. Players
are matched in the order they search, and the longest waiting hosts. A search that ends without a match is an outcome,
not a failure.

```cpp
#include "FlockSubsystem.h"
#include "Providers/FlockMultiplayerProvider.h"
#include "Multiplayer/FlockParty.h"

// Keep the handle (a member of yours) to cancel the search later.
FFlockRequestHandle Searching = Flock->GetMultiplayerProvider()->FindMatch(TEXT("coop-4"), FFlockMatchmakingOptions(),
    [](TFlockResult<FFlockMatchmakingResult> Result)
    {
        if (!Result.IsSuccess())
        {
            // Cancelled when the game cancelled the handle (the search is cancelled on the server too); any other type
            // after a cancel means the server did not take it, and the search may still find a match;
            // MatchmakingQueueNotFound when no queue has that name.
            UE_LOG(LogTemp, Warning, TEXT("%s"), *Result.Error.ToDisplayText());
            return;
        }
        if (Result.Value.IsMatched() && Result.Value.Session != nullptr)
        {
            // Result.Value.Session is held like any other session (heartbeats, events, Leave): connect to it,
            // see Connecting players.
        }
        else if (Result.Value.Outcome.Equals(FlockMatchmakingOutcomes::Expired, ESearchCase::CaseSensitive))
        {
            UE_LOG(LogTemp, Display, TEXT("Nobody found in time. Search again?"));
        }
        else
        {
            UE_LOG(LogTemp, Display, TEXT("The search stopped: %s"), *Result.Value.Outcome);
        }
    });

// The player gives up: the search is cancelled on the server, and the call completes as Cancelled.
Searching.Cancel();
```

**Search as a party** with the party's own `FindMatch`. The leader's game starts the search; another member's game hears it
through the party, so handle the result in one place: the party's `OnSearchEnded`, raised on every member's game, the
leader's included, and before the `FindMatch` call waiting for that search completes. Its handlers are `UFUNCTION()`s of
your lobby (a widget here):

```cpp
// MyLobbyWidget.h
UFUNCTION()
void HandleSearchStarted();

UFUNCTION()
void HandleSearchEnded(const FFlockMatchmakingResult& Result);

// MyLobbyWidget.cpp, once the lobby shows the party (Party: the UFlockParty from CreateParty, JoinParty or GetMyParty).
Party->OnSearchStarted.AddDynamic(this, &UMyLobbyWidget::HandleSearchStarted);
Party->OnSearchEnded.AddDynamic(this, &UMyLobbyWidget::HandleSearchEnded);

// Only the leader's game searches; the others hear it through the party.
if (Party->IsLeader())
{
    Party->FindMatch(TEXT("coop-4"), FFlockMatchmakingOptions(), nullptr);
}

void UMyLobbyWidget::HandleSearchStarted()
{
    UE_LOG(LogTemp, Display, TEXT("Searching..."));
}

void UMyLobbyWidget::HandleSearchEnded(const FFlockMatchmakingResult& Result)
{
    if (Result.IsMatched() && Result.Session != nullptr)
    {
        // Every member's game holds the same session: connect to it, see Connecting players.
        return;
    }
    UE_LOG(LogTemp, Display, TEXT("The party's search ended: %s"), *Result.Outcome);
}
```

| Call | Does |
|---|---|
| `FindMatch(QueueName, Options, OnComplete)` on the provider | Searches alone. A search of the player's own left from an earlier launch is cancelled first and this one takes its place. |
| `FindMatch(QueueName, Options, OnComplete)` on a party | The leader's game searches as the party. Another member's game waits for the leader's search (it may pass an empty name) and completes with the same match; it makes no search of its own. The wait ends (`Validation`) if the party ends first, or if the player comes to lead it: the new leader then searches with a queue name. |
| `IsSearching()` on a party | True while the party searches, as this game knows: its own `FindMatch`, or the leader's search seen by the party's refresh. |

Each `FindMatch` returns an `FFlockRequestHandle`. Cancelling it cancels the search on the server (a party's, for every
member) and completes the call as `Cancelled`; a match that landed while the cancel was on its way gives its seat up
first. When the server does not take the cancel, the call fails with the server's reason instead: the search still runs, until
its queue's search time runs out (5 minutes by default), and a match it finds seats the player. Search again to replace it, or
find that session with `GetMySession` and leave it. A party's search goes on for every member, and `OnSearchEnded` says how it
ends; to stop it, call the party's `FindMatch`, which waits for the running search, and cancel that call. A search cancelled
while it is still being made completes as `Cancelled` at once, and a cancel that fails after that is a warning in the log.
`FFlockMatchmakingOptions::Attributes` passes your own data with a search, keys as written; matching does not use
it.

### Listing the queues

`GetMatchmakingQueues` reads the game's queues, oldest first, to offer them to the player or to check a name first:

```cpp
Flock->GetMultiplayerProvider()->GetMatchmakingQueues([](TFlockResult<TArray<FFlockMatchmakingQueue>> Result)
{
    if (!Result.IsSuccess())
    {
        UE_LOG(LogTemp, Warning, TEXT("%s"), *Result.Error.ToDisplayText());
        return;
    }
    for (const FFlockMatchmakingQueue& Queue : Result.Value)
    {
        UE_LOG(LogTemp, Display, TEXT("%s: %d to %d players"), *Queue.Name, Queue.MinPlayers, Queue.MaxPlayers);
    }
});
```

`TeamCount` and `TeamSize` are 0 for a queue without teams, and `Data` is the queue's own data from the dashboard.

### Region and skill

A queue can match players by region ("Same region only") or by skill ("Similar skill only"), set on the queue in the Flock
dashboard. Send what it matches on with the search:

```cpp
FFlockMatchmakingOptions Options;
Options.Region = TEXT("eu-west");
Options.bSendSkill = true;
Options.Skill = 1450;
Options.Pings = { { TEXT("eu-west"), 32 }, { TEXT("us-east"), 95 } };
Searching = Flock->GetMultiplayerProvider()->FindMatch(TEXT("ranked"), Options, OnFound);
```

In Blueprint, make a **Flock Matchmaking Options** and pass it to **Flock Find Match** or **Flock Party Find Match**.

| Value | What it is |
|---|---|
| `Region` | A name your game chooses, up to 32 characters, letter case included |
| `Skill`, with `bSendSkill` on | A number on your own scale, from -1,000,000,000 to 1,000,000,000. A queue with teams balances them by it |
| `Pings` | The round trip your game measured to each region, in milliseconds (0 to 60,000), for up to 32 regions. A queue can count a player whose ping to the match's region is low enough as being in it |

Only what you set is sent. A queue that matches by region needs a `Region` for every player, and one that matches by skill a
`Skill`: a search without it is refused with `MatchmakingSearchInputRequired`. A value out of range is refused before sending
(`Validation`).

For a party, the leader's values count for every member. `Members` gives a member their own (a `FFlockMatchRules` by player
id); what it leaves unset stays the leader's. Options passed by a member's game are not sent, so the leader's game puts them
in `Members`. Region names in `Pings` must differ by more than letter case.

| Event on the party | Raised when |
|---|---|
| `OnSearchStarted` | the party started searching: the leader's game from its call, another member's from the party's refresh (**Party Refresh Seconds**) or its own `FindMatch` |
| `OnSearchEnded(Result)` | the party's search ended, with the same result the call gets |

A member's game learns of the leader's search from the party's refresh, so with Party Refresh Seconds at 0 it hears of it
only through its own `FindMatch`. A search from before the game first held the party is not told; the next one is.

### Teams

A queue with teams deals the matched players into them, keeping a party together and balancing the teams' average skill: send
`Skill` for that even when the queue does not match by it. Each player's `Team` in the session's `GetPlayers()` says which: 1
holds the player who waited longest. It is 0 when the queue has no teams, and for a new player who took the seat with the join
code, the session's id or a quick join; a player who comes back to the session keeps their team.

```cpp
for (const FFlockMultiplayerSessionPlayer& Player : Session->GetPlayers())
{
    PlaceOnTeam(Player.PlayerId, Player.Team);   // your own code
}
```

### Replacement players

When players leave a session matchmaking made, its host can have Flock fill the free seats with players searching in that same
queue, judged by the queue's rules:

```cpp
Session->OnReplacementSearchChanged.AddDynamic(this, &UMyGameInstance::ShowReplacementSearch);

// 15 to 3600 seconds, or 0 for the queue's own search time.
Session->FindReplacementPlayers(120, [](TFlockResult<UFlockMultiplayerSession*> Result)
{
    if (Result.IsSuccess())
    {
        UE_LOG(LogTemp, Display, TEXT("%d seats to fill"), Result.Value->GetReplacementSearch().SeatsOpen);
    }
});

Session->StopFindingReplacementPlayers(nullptr);   // players already seated keep their seats
```

- A seat is free up to the size of the queue's match, and one freed while the search runs is filled too. Nobody is seated past
  `GetMaxPlayers()`, so if you lowered it, raise it with `Update` first.
- A replacement joins on the team with the most room, and every player's game hears `OnPlayersChanged`. Their own search ends
  `matched`, with the running session.
- `GetReplacementSearch()` holds the `Status`, `SeatsOpen`, `SeatsFilled` and `ExpiresAt` (UTC) of the newest search. The status is
  a string, because the server can add more; compare with `FlockReplacementSearchStatuses`: `open`, `filled`, `cancelled` (the host
  stopped it), `expired` (its time limit passed) or `ended` (the session ended).
  When the session ends, `OnEnded` alone is raised, and the search may still read `open`: check `HasEnded()` first.
- The session must be open to new players. Asking again while a search is open changes nothing, its time limit included, and
  stopping one that is already over succeeds.

### How a search ends

The SDK checks a search every 3 seconds (2.25 to 3.75, so players do not ask in step), and as soon as the server tells it that the
search changed. `FFlockMatchmakingResult` holds how
it ended:

| `Outcome` | When |
|---|---|
| `FlockMatchmakingOutcomes::Matched` | `Session` is where the players play, held like any other session; `PlayerIds` lists them, the longest waiting first. `Session` is null when reading it failed (`GetMySession` finds it) or when "Create a session when a match forms" is off in the dashboard, which logs one warning a match; your game then makes the session itself. |
| `FlockMatchmakingOutcomes::Expired` | nobody was found within the queue's search time, 5 minutes by default |
| `FlockMatchmakingOutcomes::PartyChanged` | a player joined or left the party during the search, so the server stopped it; the leader searches again |
| `FlockMatchmakingOutcomes::Cancelled` | another game stopped it: a party member's, or the player's own on another device |

The outcomes are strings, because the server can add more: compare with `IsMatched()` or the constants, and treat any
other as ended without a match. A party the player has left raises nothing more, though a call waiting on its search still
completes with how it ended.

### One search at a time

A player searches once at a time per game, in any queue. A second `FindMatch` while one runs here is refused
(`Validation`) without a request, and so is a second call waiting for the same party search. A search alone while the
player's party searches is refused `MatchmakingAlreadyQueued` and leaves the party's search alone: one member's cancel
would stop it for everyone.

### Sign-ins, quitting and shutting down

Every matchmaking request is sent only for the sign-in it was made under. When the player signs out or another player
signs in, the search ends as `Cancelled` on the next frame, and is cancelled on the server as the player who searched, so
nobody is matched with a player who left. That cancel is sent once: with no connection, the search stays until it is matched
or expires. In a party's search it stops the search for every member, as quitting does, and their `OnSearchEnded` says
`cancelled`.

When the game quits (its game instance shuts down, Play In Editor stopping included), the search is cancelled on the way out
without waiting for the answer, so nobody who has gone is matched, and the call completes as `Cancelled`. A search still being
made is cancelled once its ticket lands, and a match already landing gives its seat up, while Flock waits for the requests on
their way. A game that shuts
Flock down itself (`ShutdownSdk`) ends the search here as `Cancelled` with no event and sends nothing; the next `FindMatch`
after initializing again replaces it.

### Common refusals

| Code | Means |
|---|---|
| `MatchmakingQueueNotFound` | no queue by that name in this game. The list of queues is read once a launch; a queue deleted and made again under the same name is found by its new id |
| `MatchmakingAlreadyQueued` | a player in the search already searches: the party's search, or a member searching alone |
| `MatchmakingPartyTooLarge` | the party has more players than the queue takes, or than one of its teams holds |
| `MatchmakingSearchInputRequired` | the queue matches players by region or skill, and a player in the search sent none: see [Region and skill](#region-and-skill) |
| `MatchmakingNotPartyLeader` | only the leader's game can queue the party; leadership moved before the search went out |
| `MatchmakingPlayerNotEligible` | a player is outside the queue's allowed segments |
| `MatchmakingVersionMismatch` | on a "Same game version only" queue, a member's game is on another Game Version, or has not read the party yet: each member's version comes from their game's last party read, so have every member's game call `GetMyParty` once it is running |

Every refusal carries a hint naming the fix; see [Errors](errors.md).

## Connecting players

Once the players hold a session (hosted, joined by code or matched), their games connect to the host's. There are two ways:

- **Over the engine's own networking**, directly or through Flock's relay: `TravelToSession` does it all. The host opens
  its level listening for players and publishes how to reach it; every other player waits for that and travels to the host
  with a Flock join token, which the host checks before letting the player in (its game mode calls Flock's check: see
  [Letting in only the session's players](#letting-in-only-the-sessions-players)). Players who cannot reach the host
  directly go through Flock's relay: see [Through Flock's relay](#through-flocks-relay).
- **A connection of the game's own** (Steam, EOS, anything else): the host publishes it with `PublishConnection(Mode,
  Values)`, and the players read it back from the session's `GetConnection()`.

```cpp
#include "FlockSubsystem.h"
#include "Multiplayer/FlockMultiplayerSession.h"

// Every player's game, host included, once it holds the session. GameInstance: your game instance (this, inside it);
// Session: the UFlockMultiplayerSession it holds.
FFlockTravelToSessionOptions Options;
Options.HostLevel = TEXT("/Game/Maps/Arena");   // the level the host opens; players travel to whatever the host has open
const TWeakObjectPtr<UGameInstance> Game = GameInstance;
Session->TravelToSession(GameInstance, Options, [Game](TFlockResult<FFlockTravelToSessionResult> Result)
{
    // Runs in the level the game is in now: the level the call was made from is gone.
    if (!Result.IsSuccess() || !Game.IsValid())
    {
        return;                                  // a mistake, a publish the server refused, or a cancel
    }
    const FString& Outcome = Result.Value.Outcome;
    if (Outcome.Equals(FlockTravelToSessionOutcomes::StartedAsHost, ESearchCase::CaseSensitive)
        || Outcome.Equals(FlockTravelToSessionOutcomes::Connected, ESearchCase::CaseSensitive))
    {
        UE_LOG(LogTemp, Display, TEXT("In the match"));
    }
    else
    {
        // Compare with FlockTravelToSessionOutcomes and keep a default.
        UE_LOG(LogTemp, Warning, TEXT("Could not join: %s %s"), *Outcome, *Result.Value.RefusedReason);
    }
});
```

Pass anything in the game's world as the first argument, such as an actor or the game instance. The completion runs once
the game is in the level it stays in, so capture what outlives a level change (the game instance, weak pointers), never an
actor of the level the call was made from.

> **Background, which you can skip.** From here to [Letting in only the session's players](#letting-in-only-the-sessions-players),
> this page describes what Travel To Session does underneath: the steps on each side, the relay and how it is reached,
> and direct paths. To get players playing you need only three tables in it: the [outcomes](#how-it-ended),
> the [`Relay` option](#who-goes-through-the-relay) and the [relay failure reasons](#when-the-relay-fails).

### What Travel To Session does

| Who | Does |
|---|---|
| host | Opens `HostLevel` (empty: the level it is in, again, or for a player of the session that has become its host, the level it played with the old host) with the engine's `?listen`; a host already listening for the session keeps its level and its players. Once the level listens, opens its address on Flock's relay (unless `Relay` is Never) and publishes how to reach it on the port its net driver bound: when the port asked for is taken (another game on the same machine), the engine takes the next free one, and that is the one published. Completes `started_as_host`. |
| player | Waits for the host to publish (`WaitForHostSeconds`, 60 by default), reading the session every 2 s. Asks Flock for a join token (it lasts 60 s, so only once the host is known) and travels to the host's LAN address when this device shares the host's public address, through Flock's relay when the host offers it and this device is elsewhere (or the host did not answer on its network), and to the published address otherwise, with the token in the travel URL (`?FlockJoinToken=`). Completes `connected` once the host has let the player in: on a LAN, a few seconds after the host published (the next read of the session, then about two seconds of the engine's own connecting), and `refused` when the host turned the player away. |

#### How it ended

How it ended is the result's `Outcome`, a string because more can come; compare with `FlockTravelToSessionOutcomes`:

| Outcome | Means |
|---|---|
| `started_as_host` | this game hosts: its level listens and how to reach it is published |
| `connected` | this game is in the host's level, let in by the host |
| `host_never_published` | the host did not publish within `WaitForHostSeconds`; this game traveled nowhere |
| `session_ended` | the session ended while this game waited |
| `could_not_connect` | connecting failed, and the engine has taken this game back to its default level; or the host published no address and port this game can use. Logged as a warning naming the address. Outside a LAN, a host that offers no relay must have its port forwarded to it |
| `could_not_start` | the host's level did not open listening for players on an IP address, so nothing was published |
| `not_direct` | the host published a connection of the game's own; the result's `Connection` holds it |
| `refused` | the host turned this player away, and the engine has taken this game back to its default level; the result's `RefusedReason` says why (see below). Logged as a warning naming the fix |
| `relay_failed` | Flock's relay was needed and could not be used; the result's `RelayFailureReason` says why (see [Through Flock's relay](#through-flocks-relay)). A host with Relay Always stops listening |
| `restarted` | the game called Travel To Session again before this one ended, and the newer one took over: nothing to do, its answer follows |

It **fails**, rather than ending with an outcome, only for:

- **a mistake**: no world, an ended session, this game connected to another session's host or to a server of its own,
  hosting another session, a level the engine is still opening 30 s on, a player's `WaitForHostSeconds` of zero or less;
- **a publish the server refused**: a host stops listening on a level it opened for this travel, since nobody can reach a
  host that did not say where it is;
- **a join token Flock would not give**: nothing travels without one; the failure is Flock's, with its fix;
- **a cancel.**

**Cancelling the handle** gives up a player's join token still being asked for or connection still being made (the game
stays in its level), and stops a host listening on a level this travel opened, at once or as soon as it has opened. A host
that kept the level it was listening on keeps it listening.

**Calling it again** while one is under way ends that one `restarted` and begins once the engine has settled. A level the
engine is opening, a connection it is making, or a seamless travel is waited for (at most 30 s), and a level the restarted
travel opened stays for the newer one.

A connection the engine cannot make is the engine's to give up: it waits out its own connection timeout (about 20 s for an
address nobody answers), then loads the game's default level. Travel To Session connects over the engine's IP networking:
a game whose net driver uses Steam's sockets (OnlineSubsystemSteam's `bUseSteamNetworking`, on unless set to false) cannot
listen on an IP address, and ends `could_not_start`; such a game publishes a Steam connection of its own instead.

### Through Flock's relay

Players on different networks rarely reach a host directly: its router lets in nothing it was not told to forward. Flock's
relay carries their packets instead, and Travel To Session uses it with the game's networking code unchanged: the engine's own
net driver keeps its socket, its handshake and its level changes, and the SDK stands in for the other side on this device's
loopback. A relayed player's game travels to 127.0.0.1 on a port of the SDK's; a host gets each relayed player from a loopback
port of its own, so the engine sees one connection a player.

#### Who goes through the relay

`Options.Relay` (`EFlockRelayUse`) says who goes through it. Set it the same on every player of a game:

| Relay | The host | A player |
|---|---|---|
| `WhenNeeded` (default) | opens its address on the relay and publishes it with its own addresses; offers each relayed player a direct path | on the host's network (it shares the host's public address): connects to the host's LAN address, and through the relay when the host does not answer there within 3 s; anywhere else: through the relay. Through the relay, it moves to a direct path once it and the host reach each other (see below) |
| `Always` | publishes its relay address alone, and turns away any player that reaches it another way (`relay_only`, without asking Flock) | through the relay, on the host's network too, and stays on it |
| `Never` | opens no relay and publishes directly | connects to the address the host published; a host that takes players through the relay alone cannot be reached (`could_not_connect`, said in the log) |

A player reserves its own address on the relay server the host is on, says it for its seat, and the host lets in each seated
player's relay address, reading the session every 2 s while it takes players through the relay; a host's check then lets in
only players whose join token checks out, exactly as directly, and `PlayerForConnection` says who each relayed connection is.
The result's `bThroughRelay` says whether the travel went through the relay.

#### When the relay fails

When the relay was needed and could not be used, the travel ends `relay_failed`, and `RelayFailureReason` says why:

| Relay Failure Reason | Means |
|---|---|
| `relay_not_offered` | Flock lists no relay: switched off for this game in the Flock dashboard, or none set up |
| `relay_not_offered_by_host` | this player's Relay is Always, and the host takes nobody through the relay (its Relay is Never, or its relay could not be opened) |
| `relay_server_not_listed` | Flock does not list, for this player, the relay server the host is on |
| `relay_paused` | the studio's relay is paused until its bill is paid |
| `relay_too_many_logins` | more than 12 requests for relay logins a minute, or the seat drew the most logins one seat may (10) |
| `relay_not_in_session` | Flock says the player has no seat in the session |
| `flock_unreachable`, `relay_logins_refused` | Flock did not answer the request for relay logins, or refused it for another reason |
| `relay_unreachable` | no way in to the relay worked: UDP, TCP and TLS, each way Flock lists, over IPv4 and IPv6 (see [Ways in to the relay](#ways-in-to-the-relay-background)); the reason names every way tried and why it failed. A network that blocks all of them, or inspects encrypted traffic, leaves none |
| `relay_wrong_login`, `relay_full`, `relay_open_refused`, `relay_refused` | the relay server refused the login, had no room, would not let the host's packets in, or refused for another reason |
| `relay_lost`, `relay_closed` | the relay let the address go or has answered nothing for 45 s (this device's packets no longer reach it), or it was closed (the session's end) |
| `relay_no_thread` | the relay needs threads of its own, and this launch runs without threads (`-nothreading`) |

Each reason carries its own fix in the warning the log shows. A host whose relay cannot be opened publishes directly under
When Needed (saying why, unless the relay is switched off for the game) and stops hosting under Always (`relay_failed`).

#### Ways in to the relay (background)

The relay is reached over UDP. On a network that blocks UDP to it (some phone hotspots, offices, schools and hotels), the
SDK reaches the same relay another way:

- **The order:** UDP on IPv6, then TCP, then TLS, on every port Flock lists. Each starts once the one before it has failed
  or had its time: half a second for another port of the same kind, 2 seconds otherwise. A blocked way costs the player
  about that, and a network where UDP works opens nothing else.
- **One way is kept.** The first way to open is kept and every other is closed, giving back any relay address it reserved.
- **The host and a player need not use the same way:** a player reaches the host's relay server (told apart by its name) by
  whichever way its own network allows.
- **Over TCP or TLS** a lost packet holds back the ones after it until it is sent again, so play may stutter on a poor
  connection.
- **IPv6.** UDP is tried over IPv6 before any TCP or TLS (a phone hotspot that dropped UDP over IPv4 carried it over IPv6),
  and every way is tried over IPv6 for a network with IPv6 alone. The relay still gives an IPv4 relay address, so such a
  player plays with everyone else, and a direct path still offers IPv4 addresses only. The relay server's IPv6 address is
  asked of the platform's own resolver, since the engine's lookup drops IPv6 answers while `net.DisableIPv6` is 1 (its
  default); the game's setting is left as it is.
- **TLS** is checked against the certificates the engine trusts (the platform's own, as the engine's HTTP module uses, and
  any keys the game pins), so a network that inspects encrypted traffic is refused, and the reason says so. TLS is built
  where the engine builds its SSL module (Windows, Android, Mac, iOS, Linux).
- **Android:** the engine's sockets carry no IPv6 address, so an IPv6 way is refused at once there and the phone uses the
  IPv4 ways, which Android itself carries over a mobile network with IPv6 alone (its 464XLAT translation).
- **Reading it off a log:** with **Enable Debug Logs** on, the log says once, at Info, which way the relay is reached by when
  it is not UDP over IPv4, and why; at Verbose, each way as it is tried and how and when each ended, so a slow opening on a
  player's network can be read off their log.

#### Direct paths for relayed players (background)

This applies with **When Needed** on both ends.

A player that connects through the relay with When Needed, to a host with When Needed, moves off the relay once the two reach
each other, so the game plays on a shorter path and the relay carries nothing for it. Nothing is asked of the game, and the
engine's connection carries on unchanged: the host's net driver hears the player from the same port throughout.

1. Each end asks Flock's STUN servers and the relay server where they see it, then offers that address and its LAN address to
   the other end through the relay.
2. Each end sends probes to the other's addresses (and to wherever the other's probes come from, for a router that gives each
   destination a port of its own). A probe answered proves the path both ways, and the engine's packets go directly from then on.
3. A keep-alive goes each second. A direct path quiet for 4 s goes back to the relay, the other end following when told; the
   relay stays reserved for the session, so going back loses nothing but those 4 s.
4. When no direct path proves itself (the other end never offers within 20 s, or no probe is answered within 6 s), the pair stays
   on the relay for that connection; a connection the game makes again tries again.

With **Enable Debug Logs** on, each move is said once in the log, at Info: `Packets to the host now go directly`, `The direct path to the host went quiet`,
`could not be reached directly (...)`. A host offers its addresses only to players its check let in, and only probes naming
both ends' random keys count, so nobody else on the relay or the internet opens a path. Each end learns the other's public
address this way; **Always** keeps every address hidden and never moves. A device on an SDK before 1.38.0 at either end stays on
the relay: no message of the bridges' own is sent to a device whose connection does not say it reads them (`bridge_messages`),
since the engine closes a connection that such a message reaches.

#### What to know about relayed play (background)

- A host takes at most 64 relayed players. A relay address the host's check has not let in within 30 s gives its place back
  once a new one is heard, so nobody else on the relay can hold every place.
- The relay carries packets up to 1400 bytes; the engine's own are at most 1024. Larger packets are dropped, with one warning.
- A host's level change without seamless travel brings every player back through a new connection, carrying the join token
  of its first travel, which lasts 60 s. So while a player is in its host's game, relayed or not, Travel To Session keeps a
  fresh join token on hand (it asks Flock for a new one once the one it holds has less than 20 s left: about one request every
  40 s), and puts it on that connection before it logs in. Nothing is asked of the game. When no token on hand is good (Flock
  could not give one), a new one is asked for that connection; one that comes after the host has taken the player back (its net
  driver's `ServerTravelPause`, 4 s by default) is too late, and the log says the first token went.
- A player whose game connects again through the same relay address (Travel To Session again while its relay works, or the
  engine's own connection back after a host's level change) reaches the host's engine from a loopback port of its own: the
  engine would hand a new connection from the address its old one still has to the old one, until that one timed out (a minute).
  The player's bridge says so through the relay ahead of each new connection's first three packets, which is all the relay then
  carries for a player on a direct path. A socket the engine remakes for the same connection (`net.RecreateSocketTimeoutThreshold`)
  is no new connection: it keeps its place and its direct path.
- A relay connection holds `mode` `relay`, the direct values above when the host's Relay is When Needed, and three more:

| Value | Holds |
|---|---|
| `relay_address` | the host's address on the relay, `a.b.c.d:port` |
| `relay_server` | the relay server it is on, `name:port` |
| `bridge_messages` | `1`: this device's relay bridge reads the bridges' own messages (a player's seat says it too) |

*End of the background.*

### Letting in only the session's players

A host that travels to its session with `TravelToSession` lets in only players whose Flock join token checks out, one
connection a player, and knows which Flock player each connection is. The engine asks the game mode about each joining
player in `PreLoginAsync`, so the host's game mode calls Flock's check there, in place of the engine's own:

```cpp
// MyGameMode.h
virtual void PreLoginAsync(const FString& Options, const FString& Address, const FUniqueNetIdRepl& UniqueId,
    const FOnPreLoginCompleteDelegate& OnComplete) override;

// MyGameMode.cpp
#include "Multiplayer/FlockJoinChecks.h"

void AMyGameMode::PreLoginAsync(const FString& Options, const FString& Address, const FUniqueNetIdRepl& UniqueId,
    const FOnPreLoginCompleteDelegate& OnComplete)
{
    // Flock's check, then the engine's own (PreLogin, such as a full game), then the game's own below
    // (IsBanned: a check of your own game mode's).
    const TWeakObjectPtr<AMyGameMode> Mode = this;
    FlockJoinChecks::CheckJoiningPlayer(this, Options, Address, UniqueId, OnComplete,
        [Mode](const FFlockJoiningPlayer& Player, FString& OutRefusedReason)
        {
            if (Mode.IsValid() && Mode->IsBanned(Player.PlayerId))
            {
                OutRefusedReason = TEXT("banned");   // the joining player's RefusedReason
                return false;
            }
            return true;
        });
}
```

Or base the game mode on **`AFlockGameModeBase`** (on `AGameModeBase`) or **`AFlockGameMode`** (on `AGameMode`, for
match states), as a Blueprint or in C++: their `PreLoginAsync` does exactly the above, and the game's own check is their
**Approve Joining Player** (`ApproveJoiningPlayer`), overridable in Blueprint, which lets everyone in until overridden.

The game's own check is optional; it runs only for a player Flock has let in, and gets `FFlockJoiningPlayer`: the
`PlayerId` Flock verified, the travel URL's `Options` without Flock's token, the `Address` (127.0.0.1 for a player that came
through Flock's relay) and the `UniqueId` the engine gave. A refusal with no reason is told as `refused_by_the_game`. `OnComplete` is always called, and the game thread never
waits: the answer comes once Flock has answered.

Who a connection is, on the host: `Session->PlayerForConnection(PlayerController)`, such as in `PostLogin`. It answers the
Flock player Flock verified for a joined player, this device's own player for its own controller, and an empty string for a
controller whose connection is gone or was not let in by Flock's check, and while the game does not host that session
through `TravelToSession`. Name players by it, never by what a player sends.

A joining player is turned away for each of these reasons, its `RefusedReason`:

| Reason | Means |
|---|---|
| `no_join_token` | the player's travel URL carried no token: it did not come through `TravelToSession`. Flock is not asked |
| `join_token_invalid` | Flock said the token is not good for this session: made up, another session's, expired (tokens last 60 s), or its player gave up their seat. Flock gives one answer for all four |
| `already_connected` | the same Flock player is already let in through another connection the host hears from. A token checks out any number of times within its 60 s, so the host itself lets one connection a player in; a connection that is gone, or that was turned away, holds no place. One the host has heard nothing from for 5 s (a lost relay, a game that stopped) gives way to the player's newer one once that is let in, and is closed; a newer one that comes sooner waits up to 5 s while the earlier stays quiet. The newer must bring a join token of its own (Travel To Session asks for one each time): the earlier connection's own token, which travels in the clear, never takes its place |
| `flock_unreachable` | Flock did not answer within 8 s, or its answer could not be read, or the host was over its checks a minute (60 by default; the server answers `RequestRateLimited`). Nobody is let in unchecked; the host's log says why |
| `session_ended` | the session has ended |
| `not_host` | the device reached no longer hosts the session |
| `refused_by_the_game` | the game's own check turned the player away without a reason of its own |
| `join_check_missing` | the host's game mode does not call `CheckJoiningPlayer`, so nobody is let in. The host's log says so once, at Error |
| `relay_only` | the host takes players through Flock's relay only (its Relay is Always), and this player reached it another way. Flock is not asked |

`RefusedReason` can also be the game's own reason (`banned` above) or the engine's (such as `Server full.`); compare with
`FlockTravelToSessionRefusedReasons` and keep a default. A player turned away by a host that is not checking through Flock
(its words carry no Flock reason), or by a host closing its connections, ends `could_not_connect`.

How long a check may take: the engine never drops a player its game mode has not answered (measured: still waiting after
130 s), so Flock's check gives Flock 8 s and then turns the player away with a reason. An answer that comes after the player
left, or after the host stopped hosting, lets nobody in and is remembered nowhere; when the host's level stops listening or
Flock shuts down, every player still being checked is turned away (`flock_unreachable`) rather than left waiting. Flock shut
down while the hosted level stays open (listening, or opening) turns every joining player away (`flock_unreachable`, told once
as a warning), whatever the game mode does, until that level closes or the game opens another: nobody can be checked, so
nobody is let in. Leave the hosted level before shutting Flock down.

While the game does not host through `TravelToSession`, `CheckJoiningPlayer` is the engine's own `PreLoginAsync` and the
game's check is not run. Split-screen guests joining through a player's connection carry no token of their own, so a host
checking players turns them away (`no_join_token`). The token travels in the clear unless the game encrypts its
connections; it is bound to one player and one session for 60 s, and the host lets in one connection a player.

### When the host changes

When the host leaves or its game stops, Flock makes the player seated longest the host and raises **On Host Changed** on every
game. The engine cannot move a running game to a new host, so each game calls Travel To Session again with the same options:
the new host hosts, and the others join it. Do the same on **On Relay Lost**, raised once when this device's address on Flock's
relay stops working (its reason a `FlockRelayFailureReasons` value), and on a player when its host publishes another relay
address (the host's own relay was lost), since the player's relay no longer reaches it. A new host's address is On Host
Changed's alone.

```cpp
// MyGameInstance.h
UPROPERTY()
TObjectPtr<UFlockMultiplayerSession> Session;   // the session the game plays
FFlockTravelToSessionOptions TravelOptions;     // the options its first Travel To Session used

UFUNCTION()
void PlayAgain();

UFUNCTION()
void PlayAgainAfterRelayLost(const FString& Reason);

// MyGameInstance.cpp: once the session is held.
Session->OnHostChanged.AddDynamic(this, &UMyGameInstance::PlayAgain);
Session->OnRelayLost.AddDynamic(this, &UMyGameInstance::PlayAgainAfterRelayLost);

void UMyGameInstance::PlayAgain()
{
    if (!Session->HasEnded())
    {
        Session->TravelToSession(this, TravelOptions, [](TFlockResult<FFlockTravelToSessionResult> Result)
        {
            // restarted: a newer call took over, and its own answer follows.
        });
    }
}

void UMyGameInstance::PlayAgainAfterRelayLost(const FString& Reason)
{
    PlayAgain();
}
```

Called again for the session the game plays, Travel To Session does this device's part from wherever the game is:

| This game was | Now | Travel To Session |
|---|---|---|
| the host | still the host | keeps its level and its players, opens its relay address again when it was lost, and publishes again; a refused publish, a cancel or a newer call leaves the level listening |
| the host | a player | stops listening (its players' connections close), waits for the new host, and joins it |
| a player | the host | opens the level it played with the old host listening, unless `HostLevel` names another (the engine may have taken it back to its default level when the old host went), and publishes |
| a player | a player | waits for the new host in the level it is in, then connects; the engine closes the old connection as it sets off |
| a player in the host's game | a player, the same host | answers `connected` at once and keeps its connection: a level's Begin Play that calls it runs on every player that arrives |

Games hear On Host Changed within a second or two of a host leaving, or within about 20 s, at the next heartbeat, where the server
sends no live updates. They are back in the new host's game about 10 s later (measured with three players through the relay, before
live updates: told 18 s on, back 31 s on); a host's game that stops
without leaving is replaced a little over a minute on (Flock's host timeout of 60 s, then its sweep; measured: told 65 s on, back
80 s on). Everything the old host held is gone: its
actors, its game state and its level's state. Keep what a new host needs on every player, and rebuild from it.

A player's connection to a host that went without a word is the engine's: it times out (a minute by default) and the engine
raises **NetworkError** and takes the game back to its default level. Calling Travel To Session again from the Game Instance's
NetworkError event, while the session lasts, takes the player back to the session's host, whoever that is by then. A host lets
a player's newer connection in once it has heard nothing from the earlier one for 5 s, with the new join token Travel To
Session brings.

### The pieces

`TravelToSession` is built from three session calls a game can also use alone, with engine travel of its own:

| Call | Who | Does |
|---|---|---|
| `PublishDirectConnection(Port, OnComplete)` | host | Publishes how to reach this device on `Port`, the port its game listens on. Refused (`Validation`) before any request for a port outside 1 to 65535. |
| `WaitForConnection(TimeoutSeconds, OnComplete)` | player | Completes with the session once the host has published (`HasConnection()`), once the session has ended (`HasEnded()`), or with neither when the time runs out. Reads the session every 2 s meanwhile; a host change clears the address without ending the wait, unless this player is the new host: the wait then completes at once, with `IsHost()` true, as this device is the one to publish. Completes at once when the host has already published. |
| `FindDirectAddress(OnComplete)` | player | The address and port to connect to (`FFlockDirectAddress`): the host's LAN address when this device shares its public address, the published address otherwise. `Address` is empty when the host published no dotted IPv4 address and whole port from 1 to 65535 (a port sent as text, "7777", counts). |

A direct connection holds `mode` `direct` and four values; the server checks none of them, so the SDK does:

| Value | Holds |
|---|---|
| `address` | the host's public address when it is known, its LAN address otherwise |
| `port` | the port, a number |
| `lan_address` | the address the host's game sends from toward the internet; left out when unknown |
| `public_address` | the address the host is seen from on the internet; left out when unknown |

The public address comes from one request to the STUN server Flock lists (`stun.l.google.com` unless the game's backend
lists another), asked from a dual-stack socket where the platform makes one, a plain IPv4 socket otherwise. Flock's list is
read once a launch, asked with no session so a direct connection is never counted as relay use; a list that cannot be read is
not kept, and is warned about. When no STUN server answers within 2 s, the connection offers the LAN address alone, which
only players on the same network can reach, with one warning per launch.

### A connection of the game's own

```cpp
// Host: say how to reach it on Steam. The mode is the game's own word, 32 characters at most.
// MySteamId: the host's own Steam id, from your Steam code.
Session->PublishConnection(TEXT("steam"), FFlockCommandData().Set(TEXT("steam_id"), MySteamId), nullptr);

// Players: TravelToSession ends not_direct holding it; or read it whenever OnConnectionChanged says it changed.
FString HostSteamId;
if (Session->HasConnection() && Session->GetConnection().Mode.Equals(TEXT("steam"), ESearchCase::CaseSensitive)
    && Session->GetConnection().Values.TryGetString(TEXT("steam_id"), HostSteamId))
{
    // Connect to HostSteamId through your Steam code.
}
```

### Outside a LAN

Players on other networks reach a direct host only when its port is forwarded to it on the host's router. Flock's relay needs
no forwarding, and Travel To Session uses it for them by default: see [Through Flock's relay](#through-flocks-relay).

## The multiplayer sample

The plugin's **Content/Samples/Multiplayer** folder (turn on **Show Plugin Content** in the Content Browser's settings) holds a
sample made of Blueprints only, with no C++ of its own. Every Flock call in it is a node, so it reads as the Blueprint version of
this guide:

| Asset | What it is |
|---|---|
| `BP_FlockSampleGameInstance` | The Game Instance. Its Event Graph signs in with a device name, hosts, joins by code, quick matches, holds the session, calls **Flock Travel To Session**, calls it again on **On Host Changed** and **On Relay Lost**, gives the seat up when a travel does not get in, and leaves. Its **Status** says what it is doing. |
| `WBP_FlockMultiplayerSample` | A card in the screen's corner with a field and a button for each, and the Game Instance's status line. |
| `FlockMultiplayerSample` | The level. Its World Settings run **Flock Game Mode Base**, so its host lets in only the session's players; its Level Blueprint shows the widget. |

![The sample in a game: its card in the screen's corner with a field and a button for each call, the status line saying the game is in the session and showing the join code to share](images/multiplayer-sample-in-game.png)

To try it:

1. In **Project Settings → Maps & Modes**, set **Game Instance Class** to `BP_FlockSampleGameInstance`. Travel To Session runs in
   the Game Instance because its pins fire once the level has changed; until it is set, the widget says so.
2. Open the `FlockMultiplayerSample` level and start two standalone games of it (**Play → Standalone Game**, twice), or run a
   packaged build twice.
3. In each game, type a different device name and press **Sign In**: two copies on one computer would otherwise be one player.
4. Press **Host** in one; type the code its status shows into the other and press **Join**. Or press **Quick Match** in both, with
   the name of a queue your game has in the Flock dashboard.
5. **Leave** gives the seat up and opens the sample's level again, on its own.

The sample uses Travel To Session's default options (Relay When Needed), so a friend on another network joins through Flock's
relay. To build on it, copy the folder into your project's Content and change the copies.

How it works: each button of the widget calls an event of the Game Instance, and each event is one row of nodes in the Game
Instance's Event Graph, under a comment saying what it does. Sign In, Host and Join each call one node and say how it went;
Host and Join end in **Play** with the session they got:

![The Sign In, Host and Join rows: Flock Login With Device, Flock Host Session and Flock Join Session, each On Success going on (Host and Join to Play) and each On Failure setting Status to the error's words](images/multiplayer-sample-sign-in-host-join.png)

**Play** holds the session, binds its **On Host Changed** and **On Relay Lost** to Travel Again and its **On Ended** to a status
line, then travels:

![The Play row: Set Session, Bind Event to On Host Changed, On Relay Lost and On Ended, the status line with the join code, then Travel Again; below, the bound HostChanged and RelayLost events each calling Travel Again](images/multiplayer-sample-play.png)

**Travel Again** is **Flock Travel To Session** for the session held, while it lasts. A travel that does not get in because a
newer one took over (Outcome **Restarted**) needs nothing; any other gives the seat up, saying why:

![The Travel Again row: two Branches (the session is held and has not ended), Flock Travel To Session with its Options, On Joined setting the status with the join code, On Not Joined comparing the Outcome with Flock Travel Outcome Restarted and otherwise leaving the session, On Failure saying the error's words and leaving](images/multiplayer-sample-travel-again.png)

Quick Match searches the queue its field names and plays the session matched:

![The Quick Match row: Flock Find Match, its result broken into the session for Play, On No Match saying the outcome and On Failure the error's words](images/multiplayer-sample-quick-match.png)

## Blueprint

Every call above is an async node under *Flock | Multiplayer*, named as the call is, and fires exactly one of its pins. The
party and session objects' state and events are already Blueprint (a party's **On Members Changed**, a session's **On Ended**,
**On Host Changed**, **On Relay Lost** and the rest); the nodes add the calls.

| Node | Pins |
|---|---|
| Flock Create Party, Flock Join Party | On Success (the party) · On Failure (the error) |
| Flock Get My Party | On Party · On No Party · On Failure |
| Flock Leave Party, Flock Kick From Party, Flock Make Party Leader, Flock Update Party, Flock Disband Party | On Success (the party as it stands, ended after a leave or disband) · On Failure |
| Flock Host Session, Flock Host Session With Settings, Flock Join Session, Flock Join Session By Id, Flock Quick Join Session, Flock Party Host Session, Flock Get Session | On Success (the session) · On Failure |
| Flock Browse Sessions | On Success (the page: its Items are the sessions) · On Failure |
| Flock Update Session, Flock Kick From Session, Flock New Session Join Code, Flock Find Replacement Players, Flock Stop Finding Replacement Players | On Success (the session) · On Failure |
| Flock Get Matchmaking Queues | On Success (the queues) · On Failure |
| Flock Get My Session | On Session · On No Session · On Failure |
| Flock Leave Session, Flock End Session, Flock Make Session Host, Flock Publish Connection, Flock Publish Direct Connection | On Success (the session) · On Failure |
| Flock Find Match, Flock Party Find Match | On Matched (the result: its Session is where the players play) · On No Match (the result: its Outcome says how the search ended) · On Failure |
| Flock Request Join Token | On Success (the token) · On Failure |
| Flock Verify Join Token | On Success (the player the token was given to) · On Failure |
| Flock Find Direct Address | On Success (the address) · On Failure |
| Flock Wait For Connection | On Connection · On Session Ended · On Timed Out · On Failure |
| Flock Travel To Session | On Joined (started as host, or connected) · On Not Joined (the result's Outcome and Refused Reason say why) · On Failure (a mistake, such as an ended session) |

Max Size and Max Players left at 0 take the server's default (a party of 4) and the game's own count from the dashboard;
Update Party's New Max Size 0 keeps the size, and its Replace Settings off keeps the settings. **Session settings** are given
with **Make Flock Multiplayer Session Settings**: select it and tick, in the Details panel, each setting to give. A ticked one shows
its pin and is sent; the others are left to the server's default, or, in Update Session, as they are. A node that acts on a party or
a session and is given none fires On Failure and sends nothing. On No Match and On Not Joined carry outcomes the server adds
later too, so compare the result's Outcome with the nodes below and keep a default.

**Cancelling.** Find Match, Party Find Match, Wait For Connection and Travel To Session hand out the node itself on their
**Async Action** pin; its **Cancel** stops the search on the server, the wait, or the travel. A cancel the game asks for fires
no pin; Flock shutting down while a node waits fires On Failure. The game instance keeps every node until a pin has fired, so
a search left running by a graph that called the node again still answers.

**Call Travel To Session from the Game Instance Blueprint**, where the engine's own **NetworkError** and **TravelError**
events are. Its pins fire once the level has changed, so a widget or an actor of the current level is gone by then and never
sees how the travel ended: a refused player included, since the engine takes it back to its default level. Called from inside
the level, the node warns in the log, naming the caller. **When the host changes**, bind the session's On Host Changed and On
Relay Lost there too, each to Flock Travel To Session with the same Options (see [When the host changes](#when-the-host-changes)):
the travel it replaces fires On Not Joined with the Outcome Restarted, which needs nothing done.

**Spellings.** Every value a result can carry is a node with no execution pins, so a graph compares rather than types it: **Flock Travel Outcome**
(Started As Host, Connected, Host Never Published, Session Ended, Could Not Connect, Could Not Start, Not Direct, Refused,
Relay Failed, Restarted), **Flock Refused Reason** (No Join Token, Join Token Invalid, Already Connected, Flock Unreachable, Session
Ended, Not Host, Refused By The Game, Join Check Missing, Relay Only), **Flock Relay Failure** (Not Offered, Not Offered By
The Host, Server Not Listed, Paused, Too Many Logins, Not In Session, Flock Unreachable, Logins Refused, Unreachable, Wrong
Login, Full, Open Refused, Refused, Lost, Closed, No Thread), **Flock Matchmaking Outcome** (Matched, Expired, Party Changed,
Cancelled), **Flock Session End Reason** (Ended By Host, Host Left, Expired, Empty, Left, Dropped, Moved To Another Session,
Signed Out, Kicked), **Flock Connection Mode Direct** and **Relay**, **Flock Direct Connection Value** (Address, Port, LAN Address,
Public Address), **Flock Relay Connection Value** (Relay Address, Relay Server), and **Is Matched**. Travel To Session's
Options carry **Relay** (When Needed, Always or Never).

**Letting in only the session's players.** Make the game's game mode a Blueprint based on **Flock Game Mode Base** (or **Flock
Game Mode**, for match states) and set it in the project's Maps & Modes. To turn players away, override **Approve Joining
Player**: it gets the Joining Player (the Player Id Flock verified, the travel's Options, the Address) after Flock's check and
the engine's own, returns whether to let the player in, and its Refused Reason reaches the player's Travel To Session (empty
reads as Refused By The Game). Name players by **Player For Connection** on the session, such as in **OnPostLogin**.
