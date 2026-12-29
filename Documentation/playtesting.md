# Playtesting with Protokite

Protokite Playtest is an optional plugin that turns a Development build of your game into a playtest build for
Protokite. While a playtest runs, each launch of the game becomes a session on the playtest's **Sessions** page (or
several, when the game starts and ends them itself), and the playtest decides what a session collects:

| Playtest feature | What the game sends | Where it shows |
|---|---|---|
| Always | A session for the launch, or for each part of play the game starts one for, named after the player's Steam id or this install's device id; when a player is signed in to Flock, their sign-in too, so the session can be linked to their Qwacks Community account | Protokite **Sessions** |
| `video_recording` | A recording of the game's screen, uploaded when it ends | The session's recording player |
| `heavy_analytics` | A performance window every ten seconds of play, each level load, and your own playtest events | Flock **Game Metrics**, under the `playtest` category |
| `exception_capturing` | Nothing extra: the Flock SDK already reports exceptions, and the playtest only asks for them | Flock **Diagnostics → Errors** |
| A published feedback form | The player's answers | The session card, and the playtest's **Feedback form** page |

Everything is switched on the playtest's page in Protokite, so changing what a playtest collects needs no new build.

## Before you start

- **The Flock SDK is set up and working** in the project: API URL, API Key, Game Name and Game Version, with the
  Flock panel showing nothing to fix. The playtest runs through the Flock SDK and sends its API key.
- **A playtest exists in Protokite.** Creating one makes a Flock game version for it, named `pt-` followed by the
  test's id.
- **Playtest builds are Development builds.** A Shipping build compiles logging out, so the Flock SDK cannot report
  error lines or failed ensures from it (see [Shipping builds](#shipping-builds)).
- **Video is recorded on 64-bit Windows only.** Other platforms run every other part of the playtest and log once that
  they record no video.

## 1. Install the plugin

Releases carry `ProtokitePlaytest-<version>.zip` beside the Flock SDK's zip, from the same tag and at the same version.

1. Extract it into your project's `Plugins/` folder, so `Plugins/ProtokitePlaytest/` sits beside
   `Plugins/FlockUnrealSdk/`.
2. Enable **Protokite Playtest** under **Edit → Plugins**, and restart the editor so it builds.

If you cloned the SDK repository, copy or link `Plugins/FlockUnrealSdk/OptionalPlugins/ProtokitePlaytest/` to
`Plugins/ProtokitePlaytest/`: Unreal does not load a plugin from where that folder sits. Leave the plugin out of projects
that are not running playtests.

## 2. Point the build at the playtest

1. In *Project Settings → Plugins → Protokite Playtest Settings*, turn on **Enable Playtesting**. **Protokite API URL**
   is already set to production, `https://api-protokite.qwacks.com`; change it only to point at a local Protokite such as
   `http://localhost:8020`. The URL must start with `http://` or `https://` and contain no spaces; one that does not is
   refused rather than tidied up.
2. Open the test in Protokite and copy its ID: the Flock version ID its **SDK** block shows, or the test's own ID.
3. Paste it into **Playtest ID** on the same settings page. The editor finds the playtest through Flock, shows its version
   under **Playtest Version ID** and says so in a notification and the log. Commit `DefaultGame.ini`, which holds both.

The Flock SDK's **Game Version** stays your game's own, so player templates, configs and the shop work in a playtest build as in any
other: only what goes to Protokite names the playtest's version.

| Playtest ID | The build joins |
|---|---|
| Filled in | That playtest. Use this for a build you send to players |
| Empty | The game's newest playtest, whichever is newest when the game starts. A playtest created later is joined from the next launch, never in the middle of one |
| Empty, with **Game Version** set to a playtest's own name, `pt-<test id>` | That playtest, with the whole game under the playtest's version. This is the way before 1.59.0, and it still works |

- **A Playtest ID that was not found leaves playtesting off**, with a warning: a build never joins another playtest in its place. The
  editor looks for it when Playtest ID, or the Flock SDK's API URL or API Key, changes and, until it is found with those
  settings, again when the project opens and as Play starts. When Flock cannot be reached, what was found before is kept.
- **Packaging warns, and goes on**, when Playtest ID is set and was not found, or was found with another API URL or API Key than the
  Flock SDK has now. Look for `Playtest ID` in the packaging log before you send a build out.

Pressing **Play** says in the Play message log whatever in these settings would stop the playtest or change it,
each with a link to the page that fixes it: an empty or unusable Protokite API URL, a Playtest ID that was not found, the
Flock SDK's analytics turned off, a Game Version almost named like a playtest's (`PT-` for `pt-`), the settings a playtest session waits on,
and that a build with no Playtest ID joins the newest playtest. Nothing is said while **Enable Playtesting** is off.

## 3. Sign a player in

**A playtest never signs a player in.** The playtest session starts from the Flock session, and a Flock session starts
once your game signs a player in, with **Analytics Enabled** and **Analytics Auto Start Session** on (or a Start
Session call) and consent granted when **Analytics Require Explicit Consent** is on. A device sign-in is enough and
needs no account.

When a player is signed in to Flock, the session start also carries their sign-in, so Protokite can link the session to the
player's Qwacks Community account when they have one. Nothing else is needed from the game:

- **A sign-in with a minute or less left** is renewed first, once per sign-in. One that could not be renewed but has not
  run out yet is still sent.
- **With no one signed in**, or a sign-in that has run out and cannot be renewed, the session starts unlinked.
- **Only the sign-in the launch's first Flock session started under** is linked: if the player signs out, anyone signs in,
  or the Flock SDK shuts down before the session starts, it starts unlinked.
- **The sign-in goes with the session start alone** and is never logged.

A playtest build with no sign-in screen of its own can sign in from the console in Development builds:
`Flock.LoginWithDevice` signs in with this install's device id (the one the SDK keeps), registering it the first time;
`Flock.LoginWithDevice <id>` signs in with an id of your own.

## 4. What the player is asked

**A playtest build asks its player what it may collect, and collects nothing until they answer.** The question is drawn
over the game as soon as this build's playtest is loaded: *Help the developers improve this game?*, under the Qwacks logo,
with two answers:

| Answer | What the playtest then collects |
|---|---|
| Yes, help the developers | Everything the playtest turns on |
| Not now | Nothing at all: no recording, nothing sent, and no session for the launch -- exactly what this build does with **Enable Playtesting** off. The answer is kept like any other, so the player is not asked again unless your game asks (below) or the build asks on every launch. It also deletes the open session's recordings not sent yet, and any still waiting for a session ([below](#when-the-player-says-no-after-recording)) |

A **What's collected?** link under the question opens a pop-up over it that explains what is recorded and collected,
who gets it, and what *Not now* means; **Back** shuts it. No answer is taken while the pop-up is open, nor in the half
second after the question appears or the pop-up shuts, so a player still clicking never answers a question they did
not read. Recording the screen only, or play data only, is not offered on the question: your own screen can still
record either (below).

**It is the playtest's own question and its pop-up says so.** The Flock SDK's **Analytics Require Explicit Consent** is a
different question, asked by your game in your game's words about your game's analytics; neither answer moves the other.
The playtest's answer is kept in `Saved/ProtokitePlaytest/playtest_consent.json` and used by every later launch of that
build, unless it asks on every launch. Nothing an earlier launch left waiting is sent while the question is still on screen, and nothing is sent at all
while the answer is *collect nothing* -- a player who changes their mind has it sent in the same launch, or in the next one when sending had already begun as they said no. The feedback form is not covered by it either way: it is sent only when a player fills it in and presses Send.

What a playtest asks for and what the player allowed are both named in the log when playtesting becomes ready, and
`playtest_consent` and `playtest_consent_asked` ride along with every session start, so a session with no recording
reads as a player who asked for none rather than a build that went wrong.

### The language of the panels

**Text Language** in *Project Settings → Plugins → Protokite Playtest Settings* picks the language the plugin's own texts
start in at each launch: the consent question and its pop-up, the feedback form's own labels and notes, and the
session-ended screen.

| Setting | Default | What it does |
| --- | --- | --- |
| Text Language | English | English or Arabic, the language every panel starts in at each launch. It is yours to pick: it does not follow the language of the player's machine or of your game |

**The form has a language switch** at the far end of its title row: **العربية** on an English form, **English** on an Arabic one,
each language's name in its own letters. Pressing it draws the form again in the other language, laid out to match, and
keeps every answer given and every problem a send found. The player's choice holds until the game is closed: a form
opened again and the session-ended screen are drawn in it. It is never saved, so the next launch starts in Text Language
again. The consent question and its pop-up have no switch and are always in Text Language. There is no setting to hide
the switch.

With **Arabic**:

- **The panels are laid out right to left.** Text starts at the right and rows are mirrored: the form's icon and title, the
  mark on a needed question, the rating's buttons (1 on the right), a checkbox, a dropdown's arrow, Close and Send.
- **What you wrote on Protokite is drawn as written.** The form's title and description, its questions, their help and
  their options are not translated: write them in Arabic for an Arabic form. A text left in English still starts at the
  right with the rest of the form, in its own reading order, and so does what a player types.
- **Digits stay Western**: a rating reads 1 to 5.
- **A form's problems are named in Arabic too**, in the plugin's form and in a form of your own (**Find Feedback Form
  Problems**).
- **The Arabic is drawn with the engine's own Arabic font**, since the panels' font has no Arabic. There is nothing to
  add to your project: a packaged game carries that font with the engine's other fonts. It has one weight, so a heading
  that is bold in English is drawn regular in Arabic.

Every text in both languages, in the order a player meets them. Line 18b replaces line 18 when the question is asked on
every launch, and line 20 is the form's title when the playtest gave it none:

| # | English | Arabic |
| --- | --- | --- |
| 1 | Help the developers improve this game? | هل ترغب في مساعدة المطورين على تحسين هذه اللعبة؟ |
| 2 | We may record your screen and how the game runs while you play. Only the game's developers see it. | قد نسجل شاشتك وأداء اللعبة أثناء اللعب، ولا يطلع على ذلك إلا مطورو اللعبة. |
| 3 | Yes, help the developers | نعم، أرغب في المساعدة |
| 4 | Not now | ليس الآن |
| 5 | What's collected? | ما الذي نجمعه؟ |
| 6 | What's collected | ما الذي نجمعه |
| 7 | Your screen | شاشتك |
| 8 | A video of your screen while you play, if this game records one. | فيديو لشاشتك أثناء اللعب، إن كانت اللعبة تسجل ذلك. |
| 9 | How the game runs | أداء اللعبة |
| 10 | Frame rate, memory and the levels you load. | معدل الإطارات واستهلاك الذاكرة والمراحل التي تدخلها. |
| 11 | Who sees it | من يطلع عليها |
| 12 | Only the game's developers, to find what to fix. | مطورو اللعبة فقط، لمعرفة ما يحتاج إلى إصلاح. |
| 13 | Not now | ليس الآن |
| 14 | Nothing is recorded or sent. Feedback you choose to send still reaches the developers. | لن نسجل أو نرسل أي شيء. الملاحظات التي تختار إرسالها تصل إلى المطورين. |
| 15 | Your other choices | خياراتك الأخرى |
| 16 | This does not change any privacy choice the game asks you about. | لا يؤثر هذا في أي خيار آخر للخصوصية تعرضه عليك اللعبة. |
| 17 | Your answer | إجابتك |
| 18 | Saved on this device for next time. | نحفظها على هذا الجهاز للمرات القادمة. |
| 18b | Asked again every time the game starts. | نسألك من جديد في كل مرة تبدأ فيها اللعبة. |
| 19 | Back | رجوع |
| 20 | Feedback | رأيك |
| 21 | Close | إغلاق |
| 22 | Send | إرسال |
| 23 | This one is needed. | هذا الحقل مطلوب. |
| 24 | Choose a rating from 1 to 5. | اختر تقييماً من 1 إلى 5. |
| 25 | Choose one of the options given. | اختر أحد الخيارات المتاحة. |
| 26 | Some answers need a look: see the notes above, then send again. | بعض الإجابات تحتاج إلى مراجعة. انظر إلى التنبيهات أعلاه ثم أعد الإرسال. |
| 27 | Choose one | اختر خياراً |
| 28 | Upload your recording | رفع التسجيل |
| 29 | Stops recording for the rest of this session and sends what was recorded. | يوقف التسجيل لبقية هذه الجلسة ويرسل ما تم تسجيله. |
| 30 | Your video is on its way. Recording has stopped for the rest of this session. | جارٍ إرسال الفيديو. توقف التسجيل لبقية هذه الجلسة. |
| 31 | Thanks for playing | شكراً على اللعب |
| 32 | This session has ended. | انتهت هذه الجلسة. |

The form's language switch names the other language: **العربية** on an English form, **English** on an Arabic one.

### Asking in your own screens

Your game can take this question over. The answer is one of five values (`EProtokitePlaytestConsentChoice`):

| Answer | Means |
|---|---|
| Not Answered (`NotAnswered`) | No answer yet: nothing is collected. Recording it forgets the answer, so the question is put again |
| Video And Play Data (`VideoAndPlayData`) | The screen and play data: the question's *Yes, help the developers* |
| Video Only (`VideoOnly`) | The screen recording alone; no performance windows, level loads or playtest events |
| Play Data Only (`PlayDataOnly`) | Those alone; no recording |
| Nothing (`Nothing`) | Nothing at all: the question's *Not now* |

| Node (C++ on `UProtokitePlaytestLibrary`) | Does |
|---|---|
| **Protokite Get Playtest Consent** (`GetPlaytestConsent`) | What the build collects under: the player's answer, everything in a build that does not ask, nothing while a build that asks waits for one |
| **Protokite Get Players Consent Answer** (`GetPlayersConsentAnswer`) | What the player answered; Not Answered when they have not |
| **Protokite Describe Playtest Consent** (`DescribePlaytestConsent`) | One sentence saying what an answer allows |
| **Protokite Set Playtest Consent** (`SetPlaytestConsent`) | Records an answer from your own screen. It is kept on this machine, used by every later launch and takes effect at once: an answer without the screen stops a recording that is running, and deletes the open session's recordings not sent yet and any waiting for a session ([below](#when-the-player-says-no-after-recording)). With **Ask For Playtest Consent On Every Launch** on, it holds until the game is closed and is not saved. Returns false when it could not be saved |
| **Protokite Ask For Playtest Consent** (`AskForPlaytestConsent`) | Puts the plugin's question again now: what a "change what this playtest collects" entry in your menu calls. False, changing nothing, when no playtest is loaded, the feedback form is open, or there is no viewport to draw in |
| **Protokite Is Consent Question Open** (`IsConsentQuestionOpen`) | True while the question is on screen |

![Custom event Agree Clicked calling Protokite Set Playtest Consent with Video And Play Data; a second custom event Show Consent Again calling Protokite Ask For Playtest Consent](images/playtest-consent-own.png)

The same in C++ (the module must be in your Build.cs: see [Calling the plugin from C++](#calling-the-plugin-from-c)).
`WorldContextObject` is any object in the game's world, such as the widget making the call (`this`):

```cpp
#include "ProtokitePlaytestLibrary.h"

// Your consent screen's "Yes" button: the screen and play data.
if (!UProtokitePlaytestLibrary::SetPlaytestConsent(WorldContextObject, EProtokitePlaytestConsentChoice::VideoAndPlayData))
{
    // Not saved: no playtest subsystem in this game, or the answer could not be written to disk.
}

// A "Change what this playtest collects" entry in your menu: the plugin's own question, again.
if (!UProtokitePlaytestLibrary::AskForPlaytestConsent(WorldContextObject))
{
    // No playtest loaded, the feedback form is open, or no viewport to draw the question in.
}

// What the player chose, in the words they were shown.
const EProtokitePlaytestConsentChoice Answer = UProtokitePlaytestLibrary::GetPlayersConsentAnswer(WorldContextObject);
UE_LOG(LogTemp, Display, TEXT("%s"), *UProtokitePlaytestLibrary::DescribePlaytestConsent(Answer));
```

A player who has answered is not asked again by later launches, so an answer your screen records before this build's playtest
loads means the plugin's own question never appears. At a booth, where each launch is another player's, turn on
**Ask For Playtest Consent On Every Launch** (see [A session with a time limit](#a-session-with-a-time-limit)); the answer is then
not saved.

While the question is up the player's input goes to it and the game keeps running, so a game that asks during play
pauses first if being unable to act would cost the player something. The plugin never pauses for it: your game knows
when its player can be interrupted, and pausing does nothing in a multiplayer match.

Turn **Ask The Player For Playtest Consent** off in *Protokite Playtest Settings* only where your players have been asked
another way, for an internal test on your own machines, or for an automated run with nobody there to answer. The build
then collects what the playtest turns on, and each session says the player was never asked. **An answer a player has
already given is still honoured** in such a build: the setting decides whether the question is put, not whether an
answer counts.

## 5. Play

The log, under `LogProtokitePlaytest`, says what the playtest is doing:

1. *Playtesting is set up and waiting for the Flock SDK to initialize*, then *fetching this build's playtest from
   Protokite*.
2. *Playtesting is ready*, naming the playtest and the features it turns on.
3. *Protokite session … started*, once a player is signed in and the Flock session has reached the server.

The session appears on the playtest's **Sessions** page. It ends when the game shuts down, or earlier with
**Protokite End Playtest Session**. A later Flock session, a sign-out or the Flock SDK initializing again neither ends nor
restarts it: by default a launch is one session.

### Starting and ending sessions yourself

A game that records only part of its play, one match or one level, turns **Start Session And Recording Automatically** off
in *Project Settings → Plugins → Protokite Playtest Settings*. Nothing then starts until the game asks:

| Node (C++ on the subsystem) | Does | Returns false, with the reason in the log, when |
|---|---|---|
| **Protokite Start Playtest Session** (`StartPlaytestSession`) | Starts a session once a player's Flock session has reached the server, naming the latest one. True means asked for: **On Playtest Session Changed** says when it has started, and **Protokite Get Playtest Session Id** fills in then | One is starting, open or still ending; the playtest is not ready; the player chose to have nothing collected |
| **Protokite Start Video Recording** (`StartVideoRecording`) | Records the screen, for the open session or, with none open, for the next one started | One is recording or still being saved; the playtest is not ready; the player's answer or the playtest does not allow video; video cannot be recorded here; **Recordings Disk Budget** has no room left |
| **Protokite Stop Video Recording** (`StopVideoRecording`) | Stops the recording, which is then uploaded to its session | Nothing is recording |
| **Protokite End Playtest Session** (`EndPlaytestSession`) | Stops the recording, uploads it to this session, and sends the end once the upload has an answer. A new session may then be started | No session is open, or it is already ending |

One session and one recording at a time. With the setting on, the launch's first session and its recording start by
themselves as before, and every session the game starts after an end is recorded too.

To know when a session opens and closes, bind the playtest subsystem's **On Playtest Session Changed** event (C++:
`OnPlaytestSessionChanged`), raised on the game thread with the session's id and **Started**: true once Protokite has
answered the start (**Protokite Get Playtest Session Id** is then set), false when its end is sent, after its recording's
upload has answered (the id is then empty). It is a good place to start the next session. It is not raised for a start
that failed, or while the game is closing. Whether Protokite took the end is what `EndPlaytestSession`'s callback says.

![Custom event Match Started runs into Protokite Start Playtest Session and Protokite Start Video Recording; custom event Match Ended runs into Protokite End Playtest Session](images/playtest-record-one-match.png)

In C++, the end can tell the game whether Protokite took it:

```cpp
#include "ProtokitePlaytestLibrary.h"
#include "ProtokitePlaytestSubsystem.h"

// With Start Session And Recording Automatically off, the game records one match.
void Playtesting_RecordOneMatch_Start(UObject* WorldContextObject)
{
    if (!UProtokitePlaytestLibrary::StartPlaytestSession(WorldContextObject))
    {
        // Not ready, one already open, or the player chose nothing: the log says which.
    }
    UProtokitePlaytestLibrary::StartVideoRecording(WorldContextObject);
}

void Playtesting_RecordOneMatch_End(UProtokitePlaytestSubsystem* Playtest)
{
    // Stops the recording, uploads it to this session, then ends the session.
    Playtest->EndPlaytestSession([](bool bEnded, const FString& WhyNot)
    {
        if (!bEnded)
        {
            UE_LOG(LogTemp, Warning, TEXT("The playtest session could not be ended: %s"), *WhyNot);
        }
    });
}
```

Each change of status is logged once. A setting or a refusal that stops the playtest is a warning naming the setting;
waiting, fetching and being ready are ordinary lines; **Turned Off** says nothing, since it is every build that is not a
playtest build. Every status (`EProtokitePlaytestStatus`):

| Status | Meaning | Fix |
|---|---|---|
| `TurnedOff` | **Enable Playtesting** is off, or the game has no playtest subsystem | Nothing, in a build that is not a playtest build. Otherwise turn **Enable Playtesting** on |
| `ProtokiteApiUrlMissing` | **Enable Playtesting** is on and the URL is empty | Set **Protokite API URL** (production is `https://api-protokite.qwacks.com`) |
| `ProtokiteApiUrlUnusable` | No `http://` or `https://`, no host, or a space or line break in it | Correct the URL; it is never trimmed for you |
| `WaitingForFlock` | The settings are complete and the Flock SDK is not initialized yet, or has shut down | Nothing, once Flock initializes. If it stays here, read why Flock did not initialize (its settings, its log) |
| `FetchingPlaytestConfig` | Flock is initialized and this build's playtest is being fetched from Protokite | Nothing: it moves on by itself |
| `PlaytestIdNotResolved` | **Playtest ID** is set, and the editor has not found that playtest through Flock | Copy the ID again from the playtest's page, check the Flock SDK's API URL and API Key, and open the project while Flock can be reached |
| `PlaytestNotLinked` | Protokite has no playtest for this build: the one it named is gone, or the game has none | Paste the playtest's ID into **Playtest ID**, or create a playtest |
| `ProtokiteRefusedApiKey` | Protokite turned down the Flock API key, or the request reached it without one | Check **API Key** in the Flock SDK's settings |
| `PlaytestConfigUnavailable` | Protokite or the network kept failing, or the answer could not be read | Nothing: it is fetched again when the next Flock session starts, or when Flock initializes again |
| `PlaytestConfigForAnotherVersion` | Protokite answered with the playtest of a different Game Version ID than the one this build sent | Look for a proxy between the game and Protokite that drops the `X-Game-Version-ID` header |
| `PlaytestNoLongerCollecting` | The playtest has closed and takes no more sessions; playtest work stays off until the game is launched again | Reopen it in Protokite, or set **Playtest ID** to a running one |
| `WaitingForPlayerConsent` | The playtest is loaded and the player has not said what it may collect | Nothing: it is asked over the game. A console can answer with `ProtokitePlaytest.AnswerConsent` |
| `PlayerRefusedPlaytest` | The player asked for nothing to be collected | Nothing: it is their answer. **Protokite Ask For Playtest Consent** puts the question again |
| `Ready` | Playtest work may run. It does not mean a player is signed in or the session has started | Nothing |
| `Stopped` | The playtest subsystem has shut down with its game instance | Nothing: nothing runs after this |

In Blueprint, **Protokite Get Playtest Status** answers the same question, and **Protokite Describe Playtest Status** turns it
into the sentence the log uses. In Blueprint the values read as words (`ProtokiteApiUrlMissing` is *Protokite Api Url
Missing*).

### A session with a time limit

For an event or a booth where each player gets a turn, set these in *Project Settings → Plugins → Protokite Playtest
Settings*:

| Setting | Default | What it does |
| --- | --- | --- |
| Session Length (Minutes) | 0 | How long a launch's session lasts. 0 is no limit, and so is a value that is not a finite number (an edited config file can hold one) |
| Start Session Timer Automatically | on | Off, nothing is counted until the game calls **Protokite Start Session Timer** (below) |
| Show Session Timer | on | Shows the time left over the game while it counts down |
| Session Timer Position | Top Center | Where the timer sits, a short way in from the edge: Top Left, Top Center, Top Right, Bottom Left, Bottom Center or Bottom Right |
| Session Timer Size | Medium | Small, Medium (about the size of the feedback form's title) or Large |
| Session Timer Opacity | 1 | How solid the timer is drawn, from 0.2 to 1 |
| Session Timer Hide Key | none | A key or mouse button the player presses to hide and show the timer until the game is closed. Nothing is saved |
| Ask For Playtest Consent On Every Launch | off | On, the answer kept on the machine is not read when the game starts, so every launch's player is asked, and their answer holds until the game is closed and is not saved. The **What's collected?** pop-up then says *Asked again every time the game starts.* where it said *Saved on this device for next time.* It changes nothing while Ask The Player For Playtest Consent is off |

With **Session Length** set:

- **The time starts** once this build's playtest is loaded and the player has answered the consent question, whatever the
  answer (unless Start Session Timer Automatically is off, below). A build that does not ask starts it as soon as the playtest is loaded.
- **To start it yourself**, after a tutorial or a menu say, turn **Start Session Timer Automatically** off and call
  **Protokite Start Session Timer** (`StartSessionTimer` on the subsystem). The time then starts at the call, or, when the
  player has not answered yet, at the answer: never before it. The call lasts for its launch only. It returns false, with
  the reason and the fix in a warning, when Session Length is not a number above 0, or when the time has already started or run out this
  launch. True means the call is taken: the count starts once allowed, and never in a launch whose playtest does not load.
- **It runs in real time**: a paused or slowed game and a change of level do not stop it. It is up once a launch.
- **The timer** shows the time left over the game as minutes and seconds (`4:59`, and `75:00` for an hour and a quarter),
  digits only, light with a thin dark outline, from the moment the time starts until it is up, when it goes as the form
  opens. It never takes a click or a key and changes neither the cursor nor the pause; a run that draws nothing shows none.
- **When it is up** the feedback form opens, unless it is already open. A playtest with no published form skips this step.
- **When the form closes**, sent or not, the session ends as **Protokite End Playtest Session** ends it: the recording is
  stopped and uploaded, then the end is sent. A session that only opens after the time is up is ended at once.
- **A session-ended screen** (*Thanks for playing. This session has ended.*) then stays over the game until the game is
  closed, with the game paused under it wherever it can be paused (pausing does nothing in a multiplayer match). It has
  nothing to press, and **Feedback Form Key** does nothing while it shows. The next player's turn is the next launch.

## Video recording

When the playtest turns `video_recording` on, the game's screen is recorded from the moment the playtest loads (or from
**Protokite Start Video Recording**, see [Starting and ending sessions yourself](#starting-and-ending-sessions-yourself)),
one recording at a time, to a WebM file a browser plays. Background time is not recorded. The **Video Recording**
settings in *Protokite Playtest Settings* set the size, frame rate and bitrate (1280×720, 30 frames a second and
2000 kbps by default), and two limits, whichever comes first: **Recording Length Limit** (60 minutes) and
**Recording Size Limit** (1536 MB).

A recording is uploaded to its session:

- when a length or size limit ends it;
- when the game asks, with **Protokite Stop And Upload Playtest Recording** (C++:
  `UProtokitePlaytestLibrary::StopAndUploadPlaytestRecording`, or the subsystem's `StopVideoRecordingAndUploadIt`) or the
  feedback form's **Upload your recording** button;
- when the game stops it, with **Protokite Stop Video Recording**, or ends its session, with **Protokite End Playtest
  Session**;
- when a session starts, for recordings made while none was open;
- and at the start of a later launch, for anything an earlier launch could not send: a failed upload, a quit, a crash.

Quitting does not upload: a whole recording cannot be sent inside a shutdown, so it is kept and the next launch sends
it. A recording is deleted once uploaded. Recordings wait under `Saved/ProtokitePlaytest/Recordings/`, inside
**Recordings Disk Budget** (4096 MB), and when room is short the oldest test videos go first and recordings waiting to be
uploaded go last. A recording no playtest session started for, by the time its launch ends, can never be uploaded, so the
next launch deletes it.

Offer a player a way to send their recording only while **Protokite Can Send Playtest Recording** is true. It is false
when no session is open for the recording, and pressing a button then would stop the recording and send nothing yet.

### When the player says no after recording

An answer that does not allow the screen to be recorded reaches what was already recorded:

- the recording in progress stops and is deleted, also when a yes follows at once;
- the open session's recordings whose upload failed, and those waiting for a session to start, are deleted;
- an upload of the open session's recording already sending its file may still finish. If it fails, it is not tried again and the
  recording is deleted;
- a recording of a session your game has **ended** stays on disk: the player it shows agreed to it, and the next answer is the next
  player's. On a machine several players share, end the session with **Protokite End Playtest Session** before the next player is asked;
- recordings an earlier launch left stay on disk. While the answer is Nothing, none of them is sent; with play data only, they still are;
- a test video, or one made with **Record Video In Play In Editor**, may still be recorded. Neither is ever uploaded.

### Hearing how the upload went

To tell the player how it went, bind the playtest subsystem's **On Recording Upload Changed** event. It is raised on the
game thread each time an upload changes, for this launch's recordings and for those an earlier launch left, with one
**Protokite Playtest Upload Update** (`FProtokitePlaytestUploadUpdate`):

| Member | Holds |
|---|---|
| `State` (*State*) | `Started` as the upload begins; then `Uploaded` (the file is deleted) or `Kept` (it stays on disk for a later chance, or was deleted because the player said no while it was uploading). `Kept` also comes alone when an upload cannot begin: no session open yet (it goes to the next one started), or the Flock SDK not running. `WaitingForWiFi` is never raised by this plugin, which records only on 64-bit Windows |
| `PlaytestSessionId` (*Playtest Session Id*) | The session it goes to; empty while it waits for one |
| `bFromAnEarlierLaunch` (*From An Earlier Launch*) | True for a recording an earlier launch left, sent by this one |
| `BytesSent` (*Bytes Sent*) | How much was sent, when `Uploaded` |
| `WhyNot` (*Why Not*) | Why it was not sent, when `Kept` |

The event is not raised while the game is closing, for a recording deleted because the player no longer allows the screen to
be recorded (unless its upload had already started), or for a test video.

In Blueprint, reach the subsystem by searching the node menu for **Get ProtokitePlaytestSubsystem** (under *GameInstance
Subsystems*); in the graph the node is titled **Protokite Playtest Subsystem**. Drag off it and bind the event once, such as on
Event BeginPlay:

![Event BeginPlay runs into Bind Event to On Recording Upload Changed, whose Target is the Protokite Playtest Subsystem node; the bound custom event Recording Upload Changed breaks the Update, and when its State equals Kept, prints Why Not](images/playtest-recording-uploaded.png)

In C++ the handler is a `UFUNCTION` of your game instance (or any `UObject` that outlives the recording), bound with
`AddDynamic`. The module must be in your Build.cs: see [Calling the plugin from C++](#calling-the-plugin-from-c).

```cpp
// MyGameInstance.h
UFUNCTION()
void HandleRecordingUploadChanged(const FProtokitePlaytestUploadUpdate& Update);

// MyGameInstance.cpp
#include "ProtokitePlaytestSubsystem.h"

void UMyGameInstance::Init()
{
    Super::Init();
    if (UProtokitePlaytestSubsystem* Playtest = GetSubsystem<UProtokitePlaytestSubsystem>())
    {
        Playtest->OnRecordingUploadChanged.AddDynamic(this, &UMyGameInstance::HandleRecordingUploadChanged);
    }
}

void UMyGameInstance::HandleRecordingUploadChanged(const FProtokitePlaytestUploadUpdate& Update)
{
    switch (Update.State)
    {
    case EProtokitePlaytestUploadState::Started:
        UE_LOG(LogTemp, Display, TEXT("Sending your recording to session %s."), *Update.PlaytestSessionId);
        break;
    case EProtokitePlaytestUploadState::Uploaded:
        UE_LOG(LogTemp, Display, TEXT("Your recording reached the studio (%lld bytes). Thank you."), Update.BytesSent);
        break;
    default:
        UE_LOG(LogTemp, Warning, TEXT("Your recording was not sent: %s"), *Update.WhyNot);
        break;
    }
}
```

From an actor or a widget, the subsystem is `GetGameInstance()->GetSubsystem<UProtokitePlaytestSubsystem>()`.

## Heavy analytics

When the playtest turns `heavy_analytics` on, the plugin sends through the Flock SDK's analytics, under the `playtest`
category:

- `performance_window` for every ten seconds of play: median, 95th and 99th percentile frame time, hitches, and memory
  used and at its peak;
- `level_loaded` for every level this game instance loads, with the level before it and, for a blocking load, how long
  it took;
- your own events, with **Protokite Record Playtest Event** (below).

Nothing is sent while the Flock SDK's **Analytics Enabled** is off; the log says so once.

### Recording your own playtest events

**Protokite Record Playtest Event** takes the event's name and its properties. Build the properties the way you build an
analytics event's:

1. Start with **Make Flock Event Properties** (under *Flock | Analytics*): empty properties, with nothing to wire in.
2. Add one field per node: **Flock Event Property (Integer)**, **(String)**, **(Float)**, **(Boolean)** or **(String Array)**.
   Each returns the properties with one more field, so chain them.
3. Feed the last one into the node's **Properties**. Leave **Properties** unwired to send none.

![Custom event Boss Defeated, Make Flock Event Properties, Flock Event Property (Integer) with key seconds and value 95, and Protokite Record Playtest Event with event name boss_defeated and those properties](images/playtest-record-event.png)

In C++ (the module must be in your Build.cs: see [Calling the plugin from C++](#calling-the-plugin-from-c)):

```cpp
#include "ProtokitePlaytestLibrary.h"

FFlockCommandData Properties;
Properties.Set(TEXT("seconds"), 95);
if (!UProtokitePlaytestLibrary::RecordPlaytestEvent(WorldContextObject, TEXT("boss_defeated"), Properties))
{
    // Not recorded. That is normal outside a playtest build, so a game calls this freely.
}
```

It returns false, and records nothing, when:

- playtesting is not **Ready**, or the playtest does not turn `heavy_analytics` on, or the player did not allow play data;
- the name is one the plugin sends itself (`performance_window`, `level_loaded`);
- the Flock SDK refuses the event: its analytics off (**Analytics Enabled**), consent withheld, an empty name,
  `session_started`, one of the Flock SDK's own events (`session_end`, `app_open`, `first_launch`, `app_update`,
  `store_purchase`, `screen_view`), or a name over 200 characters.

Each event also carries the Flock SDK's `flock_` parameters (platform, device, versions, language, session number).

It never waits on the network.

## Exceptions

Exceptions stay the Flock SDK's: it captures error lines, failed ensures, Blueprint script errors such as Accessed
None, and crashes, with its own settings under **Analytics | Exceptions**, and reports them on **Diagnostics → Errors**
(see [Diagnostics](diagnostics.md)). A playtest's `exception_capturing` switch never turns that on or off. When a
playtest asks for exceptions and **Analytics Capture Exceptions** is off, the log warns once as the session starts.

To check exceptions reach the dashboard, type `Flock.RaiseTestException error` or
`Flock.RaiseTestException blueprint 100` in the console of a Development build. A hundred of the same fault arrive as
one report, then one repeat report counting the other ninety-nine once the repeat window closes.

## The feedback form

When the playtest publishes a feedback form, the plugin draws it over the game:

- **Players open it** with **Feedback Form Key** (F9 by default; set it to none to turn the key off), or **your game opens
  it**, from a pause menu for example (below).
- **While it is open** the mouse shows and typing goes to it; closing or sending it puts both back as they were.
- **Pause The Game While The Form Is Open** is off by default, because pausing does nothing in a multiplayer game and loses
  what a single player was about to describe.
- **Every question comes from the playtest**, so editing the form in Protokite changes what players see with no new build.
- **Answers are checked before sending**, with every problem shown against its question and a note under the questions
  saying that some answers need a look. A form that cannot be sent is kept
  and sent by a later launch, and sending again in the same session replaces the earlier answers.

### Opening it from your own menu

1. Ask **Protokite Can Open Feedback Form**. It is false when there is no form to show (playtesting is not ready, or the
   playtest published none): leave your "Give feedback" entry out rather than offering one that does nothing.
2. Call **Protokite Open Feedback Form**. It returns false, and changes nothing, when there is no form to show or it is
   already open. **Protokite Close Feedback Form** closes it without sending; **Protokite Is Feedback Form Open** says whether
   it is up.

![Custom event Open Feedback From Pause Menu, Protokite Can Open Feedback Form into a Branch, and on True Protokite Open Feedback Form](images/playtest-feedback-form-open.png)

The same in C++ (the module must be in your Build.cs: see [Calling the plugin from C++](#calling-the-plugin-from-c)).
`WorldContextObject` is any object in the game's world, such as the pause menu widget (`this`):

```cpp
#include "ProtokitePlaytestLibrary.h"

// Show the pause menu's "Give feedback" button only when there is a form to open.
const bool bOfferFeedback = UProtokitePlaytestLibrary::CanOpenFeedbackForm(WorldContextObject);

// When the player presses it:
if (bOfferFeedback && !UProtokitePlaytestLibrary::OpenFeedbackForm(WorldContextObject))
{
    // Already open, or the form went away since the menu was drawn.
}
```

### Your own logos on the form

Set them under **Feedback Form** in *Project Settings → Plugins → Protokite Playtest Settings*, or from a Blueprint with
**Protokite Get Playtest Settings**; every one is read each time the form opens.

| Setting | Default | What it does |
| --- | --- | --- |
| Feedback Form Logos | empty | Your own images, such as your studio's or an event's sponsors', drawn left to right in one row above the form's title, with a thin line under them. Import them as below |
| Feedback Form Logo Height | 40 | How tall each logo is drawn, from 16 to 96, at the same scale as the rest of the form |
| Feedback Form Footer Logo | empty | Empty, the form shows Powered by Qwacks at its bottom left, on the row of Close and Send. Set, one small image of your own is drawn there instead. There is no setting to hide the mark; your own image replaces it |
| Feedback Form Footer Logo Height | 22 | How tall the footer logo is drawn, from 12 to 48, at the same scale as the rest of the form |

How they are drawn:

- Each logo keeps its own shape. When the row does not fit, all of them are drawn smaller together; a logo wider than the
  form is drawn smaller too. An empty slot is left out.
- On a narrow form the footer logo is drawn smaller, never the buttons.
- Images with transparent backgrounds suit the form's dark panel.
- The images listed here are packaged with your game.

How to import each image, the footer logo included:

- **Padding and Resizing** set to **None**. Otherwise it is stretched to a power of two and drawn soft, or padded and drawn
  squeezed above a band of padding.
- **With mipmaps**, so it stays smooth drawn smaller: **Mip Gen Settings** anything but **NoMipmaps**, and not
  **FromTextureGroup** when the Texture Group is **UI**.

### A form of your own

A game can draw the questions in its own UI and still have the plugin check, keep and send the answers.

1. **Read the form** with **Protokite Get Feedback Form**. It returns false, with an empty form, when there is none: the
   same test as Can Open Feedback Form. The form's `Fields` are the questions, in the order the studio arranged them.
2. **Draw each question by its kind.** Each one has:

   | Member | Holds |
   |---|---|
   | `Id` | Where its answer goes: give it to the Set nodes |
   | `Type` | Its kind. Compare it with the **Protokite Feedback Question Kind Text / Text Area / Rating / Select / Checkbox** nodes (C++: `IsOfKind` with `ProtokitePlaytestFormFieldTypes`), never a typed name. Treat a kind you do not know as text, which is how the server reads it |
   | `Label`, `HelpText` | What to show; `HelpText` is empty when there is none |
   | `Options` | A select question's choices; empty for other kinds |
   | `Required` | Whether it needs an answer |

3. **Record each answer** with the node for its kind:

   | Kind | Node (C++ on `FProtokitePlaytestFormAnswers`) | Answer |
   |---|---|---|
   | Text, Text Area, and any kind you do not know | **Set Feedback Text Answer** (`SetText`) | the text |
   | Rating | **Set Feedback Rating Answer** (`SetRating`) | 1 to 5; 0 clears it, which reads as unanswered |
   | Checkbox | **Set Feedback Checkbox Answer** (`SetChecked`) | ticked or not |
   | Select | **Set Feedback Chosen Option** (`SetChosenOption`) | one of the question's `Options`, letter for letter |

4. **Find the problems** with **Find Feedback Form Problems** (Answers, Form): every question the server would turn the
   answers away over, in the form's order, each with its `FieldId` and a `Message` to show the player. Empty means they
   would be taken.
5. **Send** with **Protokite Send Feedback Form Answers**. It returns:
   - **true** when the answers were sent, or kept on disk to be sent by a later launch: the player is never made to wait;
   - **false**, with a warning in the log saying why, when there is no playtest or no published form, nobody to attribute
     the answers to, or they could be neither kept nor sent.

   It sends what it is given: answers with problems are sent and refused, so find the problems first.

Two rules that are easy to miss:

- **Set every checkbox**, ticked or not. The server counts an unticked box as an answer, and a needed checkbox that
  was never set is missing.
- **A chosen option must match letter for letter.** The server compares options exactly, so `crash` is not `Crash`.

**In Blueprint the Set nodes have no execution pins and change nothing in place.** Each takes an Answers value and returns a new one with
that answer added: wire its return into the next Set node's **Answers**. Leave the first one's **Answers** unwired: it
starts from no answers. Set an **Answers** variable (of type *Protokite Playtest Form Answers*) to the last one's return, and
give that variable to Find Feedback Form Problems and Send.

![Custom event Send My Feedback, Protokite Get Feedback Form into a Branch, Set Feedback Rating Answer (fun, 4) feeding Set Feedback Text Answer (comments, The second level was too long), the result set into an Answers variable, Find Feedback Form Problems on Answers and the form, its Length compared with 0 into a Branch, and on True Protokite Send Feedback Form Answers](images/playtest-feedback-form-own.png)

In C++ the answers are one `FProtokitePlaytestFormAnswers` that the setters change in place. The module must be in your
Build.cs: see [Calling the plugin from C++](#calling-the-plugin-from-c). The ids below belong to an example form; yours come
from `Form.Fields`.

```cpp
#include "ProtokitePlaytestLibrary.h"

// 1. Read the form. False when the playtest published none: leave your feedback screen out.
FProtokitePlaytestForm Form;
if (!UProtokitePlaytestLibrary::GetFeedbackForm(WorldContextObject, Form))
{
    return;
}

// 2. Draw each question by its kind.
for (const FProtokitePlaytestFormField& Question : Form.Fields)
{
    // Question.Label and Question.HelpText to show; Question.Required when it needs an answer.
    if (Question.IsOfKind(ProtokitePlaytestFormFieldTypes::Rating))
    {
        // Five stars.
    }
    else if (Question.IsOfKind(ProtokitePlaytestFormFieldTypes::Checkbox))
    {
        // A tickbox.
    }
    else if (Question.IsOfKind(ProtokitePlaytestFormFieldTypes::Select))
    {
        // One button for each of Question.Options.
    }
    else if (Question.IsOfKind(ProtokitePlaytestFormFieldTypes::TextArea))
    {
        // A box of several lines.
    }
    else
    {
        // Text, and any kind this plugin does not know: a one-line text box.
    }
}

// 3. Record what the player entered, each with the setter for its question's kind.
FProtokitePlaytestFormAnswers Answers;
Answers.SetRating(TEXT("fun"), 4);
Answers.SetText(TEXT("comments"), TEXT("The second level was too long"));
Answers.SetChecked(TEXT("would_play_again"), false);           // every checkbox, ticked or not
Answers.SetChosenOption(TEXT("controller"), TEXT("Keyboard"));  // one of the question's Options, letter for letter

// 4. Show each problem against its question, and send nothing while there are any.
const TArray<FProtokitePlaytestFormProblem> Problems = Answers.FindProblems(Form);
for (const FProtokitePlaytestFormProblem& Problem : Problems)
{
    UE_LOG(LogTemp, Display, TEXT("%s: %s"), *Problem.FieldId, *Problem.Message);
    // To act on what is wrong, compare Problem.Kind (AnswerNeeded, RatingOutOfRange, NotAnOption): Message changes with Text Language.
}
if (Problems.Num() > 0)
{
    return;
}

// 5. Send: true when sent or kept for a later launch; false, with the log saying why, when it cannot go at all.
if (!UProtokitePlaytestLibrary::SendFeedbackFormAnswers(WorldContextObject, Answers))
{
    UE_LOG(LogTemp, Warning, TEXT("The feedback could not be sent or kept."));
}
```

## Blueprint nodes

All under *Protokite | Playtest*. Each finds the playtest from the calling graph and is safe in every build: with no
playtest running it answers false, empty or Turned Off and changes nothing. The exception is **Protokite Get Playtest
Settings**, which needs no playtest and hands back the project's settings.

| Node | Answers or does |
|---|---|
| Protokite Get Playtest Status, Protokite Is Playtest Ready, Protokite Describe Playtest Status | Whether playtest work may run, and why not |
| Protokite Is Playtest Feature Enabled, with Protokite Playtest Feature Video Recording / Exception Capturing / Heavy Analytics | Whether the playtest turns a feature on |
| Protokite Get Playtest Consent, Protokite Get Players Consent Answer, Protokite Describe Playtest Consent | What the player let the playtest collect |
| Protokite Set Playtest Consent, Protokite Ask For Playtest Consent, Protokite Is Consent Question Open | Answering it from your own screens, and asking it again |
| Protokite Get Playtest Session Id, Protokite Start Playtest Session, Protokite End Playtest Session | The Protokite session |
| Protokite Start Session Timer | Starts counting Session Length, with Start Session Timer Automatically off |
| Protokite Record Playtest Event | Records one of your own playtest events |
| Protokite Is Recording Video, Protokite Start Video Recording, Protokite Stop Video Recording | The recording |
| Protokite Can Send Playtest Recording, Protokite Stop And Upload Playtest Recording | Sending the recording now |
| Protokite Can Open Feedback Form, Protokite Open / Close Feedback Form, Protokite Is Feedback Form Open | The built-in form |
| Protokite Get Playtest Settings | The project's playtest settings, to change the form's logos while the game runs. It needs no playtest. A change is not saved and lasts until the game quits; in Play In Editor it lasts until the editor closes, and saving Project Settings meanwhile keeps it |
| Protokite Get Feedback Form, Set Feedback Text Answer, Set Feedback Rating Answer, Set Feedback Checkbox Answer, Set Feedback Chosen Option, Find Feedback Form Problems, Protokite Send Feedback Form Answers | A form of your own |
| Protokite Feedback Question Kind Text / Text Area / Rating / Select / Checkbox | A question's kind, to compare with its Type |

The playtest subsystem's own events, **On Recording Upload Changed** and **On Playtest Session Changed**, are reached through
the node **Get ProtokitePlaytestSubsystem** in the node menu, titled **Protokite Playtest Subsystem** in the graph (see
[Hearing how the upload went](#hearing-how-the-upload-went) and
[Starting and ending sessions yourself](#starting-and-ending-sessions-yourself)).

## Calling the plugin from C++

Every node above is a static function of `UProtokitePlaytestLibrary` (`ProtokitePlaytestLibrary.h`), named as the node is
without "Protokite" (**Protokite Open Feedback Form** is `OpenFeedbackForm`), and the subsystem is
`UProtokitePlaytestSubsystem` (`ProtokitePlaytestSubsystem.h`). To include them, add the module to your game module's
`Build.cs`:

```csharp
PrivateDependencyModuleNames.Add("ProtokitePlaytest");
```

**That makes the optional plugin required by your module**: the game no longer builds without Protokite Playtest installed
and enabled. A game that keeps the plugin optional, so it can leave it out of builds that are not playtests, calls the
Blueprint nodes instead, which need no Build.cs line.

## Trying it in the editor

- **Before any playtest exists**, tick **Record Video In Play In Editor** in *Project Settings → Plugins → Protokite
  Playtest Local Settings* and press Play, or type `ProtokitePlaytest.RecordTestVideo 30` in a Development build's console.
  Test videos are saved under `Saved/ProtokitePlaytest/Recordings/TestVideos/` and never uploaded.
- **Against a real playtest**, press Play with the settings above and sign in with `Flock.LoginWithDevice`. Then:

| Console command (Development builds) | Does |
|---|---|
| `ProtokitePlaytest.AnswerConsent <answer>` | Answers what the playtest may collect: `video_and_play_data`, `video_only`, `play_data_only`, `nothing`, or `not_answered` to be asked again |
| `ProtokitePlaytest.OpenFeedbackForm [seconds]` | Opens the form, after a wait if given |
| `ProtokitePlaytest.SendTestFeedback [seconds]` | Fills in the published form and sends it, to check answers reach Protokite |
| `ProtokitePlaytest.StopVideoRecordingAndUploadIt [seconds]` | Stops the recording and uploads it |
| `ProtokitePlaytest.StopVideoRecording` | Stops the recording; like any finished one, it is uploaded when it has a session |
| `Flock.RaiseTestException [error\|blueprint] [times]` | Raises a fault the Flock SDK reports |
| `ProtokitePlaytest.SelfTest [closed playtest's Game Version ID]` | Checks the whole playtest against Protokite; see below |

The waits exist because every `-ExecCmds` command runs on the first frame, before anything has been recorded or a
session has started.

## Checking a playtest build

`ProtokitePlaytest.SelfTest` checks everything a playtest build does against your real Protokite in one go, and logs a
line per step and a count at the end: `Playtest self-test finished: 16 passed, 0 failed, 1 skipped.` Development builds
only.

Each check sits beside a request Protokite must refuse: a wrong API key, a missing one, a version no playtest is linked
to, a session start that names no player, a form missing a needed answer or choosing an option that is not on the list,
and a form, upload link and end for a session that does not exist. A check that only ever succeeds cannot tell a working
build from a broken one. A refusal passes only with its own HTTP status and, for a form, the question it names.

It signs nobody in, so sign in first. From a script:

```
UnrealEditor-Cmd.exe MyGame.uproject -game -windowed -ExecCmds="Flock.LoginWithDevice, ProtokitePlaytest.SelfTest, Flock.QuitAfterSeconds 90" -log
```

- **It ends the launch's session as its last step**, so run it in a launch of its own. A session a refusal should have
  prevented is ended at once, so a run leaves nothing open.
- **It leaves a trace on your dashboards:** one filled-in form on its session, one `playtest_self_test` event, one
  Blueprint fault naming `ProtokitePlaytestSelfTestTarget` (raised twice, so its repeat is counted) and the launch's
  recording.
- **A step is skipped, saying why,** when the playtest does not turn its feature on; when the build has no video
  encoder, which is every platform but 64-bit Windows; when the launch cannot draw (`-nullrhi`), since nothing is
  recorded; when **Analytics Cache Failed Events** is off, since a report sent the moment
  it is made cannot be watched; and for a closed playtest unless you name one:
  `ProtokitePlaytest.SelfTest <Game Version ID of a closed playtest>`.

## Shipping builds

A Shipping build that has **Enable Playtesting** on, or that carries a playtest's `pt-` Game Version, gets a warning
while it builds, and the build still succeeds. The warning comes from the plugin's build rules, which a clean build
reads but an unchanged rebuild skips, so package a release from a clean build. A Shipping build also sends the Flock SDK's `exception_capture_limited`
entry, once per build, naming what it cannot capture there. Build playtests as Development, and point a `pt-` Game Version back
at a release version before shipping.

## Telling your players

A playtest build records the player's screen when the playtest turns video on, and sends what they type into the
feedback form. Tell your testers before they play: what is recorded, that it goes to your studio's Protokite
playtest, and how to reach you to have it removed. Nothing is collected unless **Enable Playtesting** is on in the build
and the playtest in Protokite turns the feature on, and a build without the plugin collects none of it.

The build asks them too, before collecting anything, and does what they answer -- see [What the player is
asked](#4-what-the-player-is-asked). That question is about this playtest alone; anything your game collects of its own
is still yours to ask about.

## What stays on the player's machine

| Folder under `Saved/ProtokitePlaytest/` | Holds | Until |
|---|---|---|
| `Recordings/Playtest/` | Playtest recordings, each with the session it belongs to | Uploaded, deleted when the player says no ([above](#when-the-player-says-no-after-recording)), or deleted for disk room, oldest last |
| `Recordings/TestVideos/` | Test videos | Deleted for disk room, oldest first |
| `FeedbackForms/` | Answers that could not be sent | Sent, or refused by the server |
| `device_id.txt` | This install's device id, when no Steam id is available | Kept, so one install stays one player |
| `playtest_consent.json` | What the player let this playtest collect | Kept, so they are asked once rather than every launch. Not read while Ask For Playtest Consent On Every Launch is on, and deleted when that launch's player answers |
