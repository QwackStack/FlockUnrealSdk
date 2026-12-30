# Code generation

**Tools → Flock → Sync Schemas** fetches this game version's player templates, game configs, and shops and
generates typed assets from them, into `Content/Flock/Generated`. By default there is no C++ involved: no
toolchain, no compile, no editor restart. (`Flock.SyncSchemas` does the same from the console, and a
**Codegen Target** setting switches the whole thing to generated C++ — see below.)

![The Tools → Flock menu open, showing Resolve Game Version, Sync Schemas and Clean Generated](images/codegen-menu.png)

What you get:

- **A struct per template and config** with real typed pins — ints, floats, strings, bools, arrays,
  string-keyed maps, and nested objects as their own structs.
- **`FlockShopItemId`, `FlockCurrencyId`, `FlockAchievementId`** — pick an item or an achievement from a
  dropdown instead of typing an id. `FlockCurrencyId` lists the game currencies `Add Funds` grants: the ones your shops
  price in and the ones your `currency`-tagged template holds under `game_currencies`; a real-money item's currency is never one of them (its item is still in `FlockShopItemId`).
- **One node per config and template** — `Get Gameplay`, `Get Currencies`, `Save Currencies`. Each carries
  its own fetch and id, and answers with `Completed` / `Failed` exec pins, the typed struct, and an
  `Error`. (These are macros, so they live in event graphs; the library is parented to Actor, covering
  Actors, ActorComponents and the Level Blueprint.)
- **One node per command** — `Purchase`, `Unlock Achievement`, `Add Funds`, each taking the matching
  generated enum. `Add Funds` also bakes your `currency`-tagged template id, so it skips the lookup the
  SDK would otherwise do at runtime.
- **A function library**: each template's and config's id as a constant, `Read …` / `Make … Update`
  conversions between a fetched row and its typed struct, and lookups turning a picked enum member into
  the id the SDK sends. Grouped in the node menu under **Flock → Generated → Ids / Structs / Lookups**.
- **A content catalog asset** listing everything the backend declares — select it in the Content Browser
  to browse your content model with no code and no dashboard login.

## Blueprint

Reading a game config is **one node** — the fetch, its id, and the conversion are all inside it. For a
config named Gameplay the node is `Get Gameplay`; its **Completed** pin runs with the typed **Struct**, its
**Failed** pin with the **Error**. Break that struct for typed pins. Here, for a config named Test Config:

![A Get Test Config macro node in an event graph, its Struct pin feeding Break Test Config Config, which has a typed Test Name pin](images/codegen-get-config.png)

### Changing a player's data

A read-modify-write is `Get <Template>` → the engine's **Set members in struct** → `Save <Template>`:

1. Place `Get Currencies` and `Save Currencies`.
2. Drag off `Get`'s **Struct** pin and add **Set members in Currencies Template**, between the two.
3. Select that node and, in the **Details** panel, tick the members you want to write. Each ticked member
   gets an input pin; type or wire the new value in.
4. Run execution through all three, wire the modified struct into `Save`'s **Struct**, and wire `Get`'s
   **Row Id** into `Save`'s **Row Id**.

The picture shows the three nodes before the last wire of step 4: `Save`'s **Struct** is still empty there, and takes **Set
members**' *Struct Out*.

![Get Player Level → Set members in Player Level Template → Save Player Level, with Get's Struct into Set members' Struct Ref, Row Id carried across to Save, and two members ticked: Level, fed by Make Player Level Template Level, and Test, typed in. Save Player Level's Struct pin is not wired yet](images/codegen-get-save.png)

![The Details panel for a Set members in struct node, showing the member checkboxes — the thing you tick to expose a pin](images/codegen-set-members-details.png)

`Get` hands out the row id because `Save` needs it and nothing else can supply it — it identifies this
player's row. Pass it straight through.

Two things about that middle node:

- **Unticked members are left untouched**, keeping whatever `Get` fetched. Ticking is how you say "write
  this one", so the members you never think about stay as they are.
- **`Save` sends the whole struct**, not just the members you ticked. That is why the `Get` is not
  optional: build a struct from scratch with *Make* instead and every field you didn't fill goes to the
  server as `0` or `""`, overwriting the row.

One thing `Save` does for you: where the row holds a value the struct could not take (text where the template now says a number), a
member you left as `Get` read it is sent as the row holds it, not as the `0`, false or empty read in its place. Fields inside an
object or a dictionary are kept the same way. So is a field the row holds as null (not set yet, such as a
locked achievement), and a decimal your struct rounds. A list is kept while you leave it as it was read; once you change it, it goes as your
struct has it. A field inside an object that the template no longer has is left out, as the server refuses a row that has it. The server
takes the save only once every field fits the template, and until then it fails with
`GameCommandTemplateValidationFailed`, naming the field. A save made offline has already answered success, so it is dropped with an
error in the log instead. Set that member to a value of the new type, and the save goes through. Setting it to exactly what it read
as (mostly `0`, false or empty) looks the same as leaving it, so clear such a field with **Flock Update Player Data Field**.
Building the chain by hand, use **Flock Struct To Save Data** in place of the write function: it needs the row's id, and works for
a row read since the player signed in.

Unreal shows Set-members pins unticked by default and gives no way to change that, which is worth knowing
rather than working around — the tick is the difference between "don't change this" and "set this to
nothing".

Every generated node is built from pieces you can also use directly, if you want to assemble a chain by
hand: `Flock Resolve Config Data`, its **Config Id** pin fed by the library's `Gameplay Config Id`
constant, then `Read Gameplay Config` on its data, then `Break Gameplay Config`.

The command nodes work the same way: `Purchase` takes a `FlockShopItemId`, `Unlock Achievement` a
`FlockAchievementId`, and `Add Funds` a `FlockCurrencyId` and an amount, each picked from a dropdown, each
with `Completed` / `Failed` pins.

## C++ — generating a module instead

![Project Settings → Plugins → Flock SDK Settings, its Codegen section, showing the Codegen Target dropdown](images/codegen-target-setting.png)

**Codegen Target** in settings picks what a sync emits — `Blueprint` (the default, everything above) or
`C++`. A project gets one or the other, because the two would otherwise put two entries for every entity
in the action menu; switching clears the other's output on the next sync (only what codegen made: see
[What codegen deletes](#what-codegen-deletes)).

The C++ target writes a module under `Source/FlockGenerated` (named after the folder, so `FlockGenerated`
by default), registers it in your `.uproject`, and emits a `USTRUCT` per template and config, a `UENUM` per
id set, and a typed call surface, `FFlockGenerated`, in `FlockGeneratedAccessors.h`.

To call it from your game module, add both modules to its `Build.cs`:

```csharp
PrivateDependencyModuleNames.AddRange(new string[] { "Flock", "FlockGenerated" });
```

Then, for a template named Player Level (an object field `level` holding an int `stage`), a shop item named
Gem Pack, a currency Gold and an achievement First Win:

```cpp
#include "FlockGeneratedAccessors.h"

const TWeakObjectPtr<AMyActor> WeakThis(this);
FFlockGenerated::GetPlayerLevel(this,
    [WeakThis](TFlockResult<FPlayerLevelTemplate> Result, const FString& RowId)
    {
        AMyActor* Self = WeakThis.Get();
        if (!Self || !Result.bSuccess)
        {
            return;
        }
        FPlayerLevelTemplate Level = Result.Value;
        Level.Level.Stage = 5;
        FFlockGenerated::SavePlayerLevel(Self, RowId, Level, nullptr);
    });

auto OnDone = [](TFlockResult<FFlockPlayerData> Result) { /* Result.Value is the updated row */ };
FFlockGenerated::UnlockAchievement(this, EFlockAchievementId::FirstWin, OnDone);
FFlockGenerated::AddFunds(this, EFlockCurrencyId::Gold, 100, OnDone);
FFlockGenerated::Purchase(this, EFlockShopItemId::GemPack, [](TFlockResult<FFlockPurchaseResult> Result) {});
```

Each call takes a world context (any object in the game world) and fails through its callback, rather than
crashing, before the SDK has initialized. A template gets `Get<Name>` and `Save<Name>`, a config `Get<Name>`;
`Purchase`, `UnlockAchievement` and `AddFunds` appear when the backend declares shop items, achievements and
currencies.

Things worth knowing about this target:

- **A sync does not build or restart for you.** Unreal cannot load new reflection data into a running
  editor, so a rebuild and a restart are needed before the generated types exist. The sync says so.
- **Members read as idiomatic C++** — a field declared `game_currencies` becomes `GameCurrencies`, and a
  field whose name is not a legal identifier at all (`200`, `class`) becomes one (`_200`, `Class`) rather
  than being skipped. The declared name travels alongside in a generated lookup table, so a write still
  goes out as `game_currencies` at every depth. You never see the translation, and never register
  anything — codegen emits the table and the module that installs it on load.
- **The row id travels beside the struct, not inside it.** `Get` hands back both; `Save` takes both.
- **Generated structs are `BlueprintType`**, so graphs still see them — through *Flock Data To Struct* and
  *Flock Struct To Command Data* rather than the one-node macros, which are the Blueprint target's.
- **A Blueprint-only project is refused**, not converted. Add a C++ class first, or stay on the Blueprint
  target — which is exactly why it is the default.

**Tools → Flock → Clean Generated** removes everything a sync wrote, on either target. Any Blueprint still
referencing a generated struct or enum is listed before anything is deleted. The generated C++ module's
skeleton is kept, so a cleaned project still builds.

### What codegen deletes

Only what it made. Every asset a sync generates carries a mark, and every generated C++ file opens with a
`Generated by Flock` banner; a Clean and a switch of target delete those and nothing else. Assets and files
of your own in the generated folders are kept, and the summary names the kept assets. Still, give each
setting a folder of its own (**Project Settings → Plugins → Flock SDK Settings**, its **Codegen** section):

- **Generated Content Path** (`/Game/Flock/Generated` by default) must be a folder below a content folder.
  A whole content folder such as `/Game`, a path with `.` or `..`, and content outside the project (the
  engine's) are refused before anything is written or deleted.
- **Generated Code Path** (`Source/FlockGenerated` by default) must not be a module of your own. A C++ sync
  refuses to overwrite a `.Build.cs` it did not write, and leaves that module's files alone.
- **An asset of your own under a name codegen writes** (a struct called `GameplayConfig`, say) is left alone, the
  sync warns which one, and the rest is generated. Rename or move yours, run Fix Up Redirectors on the folder, then sync again. The first sync after a Flock SDK
  before 1.38.2 is the exception: it replaces such an asset, as that SDK marked none of its own.
- **A `USTRUCT` or `UCLASS` of your project or the engine under a name codegen writes** keeps its name too: the generated struct
  takes `_2` (`FGameplayConfig_2`).

Assets generated by an SDK before 1.38.2 carry no mark, so a Clean keeps them and names them. Run Sync
Schemas once on the Blueprint target and codegen marks every asset it still makes; delete any left over by
hand. The sync knows them by its manifest, `flock_schema_manifest.json` in the Generated Code Path folder: without that
file they are taken for your own, and the warning says to delete them.

### When a sync writes nothing

- **Nothing changed.** When the schema, the SDK version, Codegen Target and the generated output are all as the last sync
  left them, the sync says it is up to date and writes nothing, so nothing shows up in source control. A generated file or
  asset that is missing or was edited by hand is written again, and so is everything after a sync that gave a warning.
- **The Game Version declares nothing.** With no template, config or shop in it, the sync fails and keeps what the last one
  generated: this is usually the wrong Game Version in the settings. To remove the generated code, use Clean Generated.

For CI, a commandlet gives you an exit code:

```bash
UnrealEditor-Cmd.exe <YourProject>.uproject "-run=FlockEditor.FlockCodegen" -mode=verify -unattended -nullrhi
```

`verify` is read-only and answers `0` when the committed output matches the backend, `2` when it has drifted, and `1` when it could not run at all — an unreachable backend or bad settings. Those last two are
kept apart on purpose: a network blip should not send anyone off to regenerate perfectly good output.
`-mode=sync` (the default) regenerates instead, and answers `0` or `1`.

Drift is any of these, and the log line says which: the schema or the Game Version changed, another version of the Flock SDK
generated the output, Codegen Target was switched, or a generated file or asset is missing or was edited by hand. So after
updating the Flock SDK, run Sync Schemas once and commit what it writes, or `verify` answers `2`.

Things worth knowing:

- **Generated members carry the names your template declares.** That is what makes an update built from a
  generated struct acceptable to the server — a field declared `game_currencies` reads back as
  `GameCurrencies`, and writing that spelling is rejected. The generated conversions hide the difference.
- **Regenerating replaces what it owns.** Treat `Content/Flock/Generated` as Flock's; a sync that finds a change rewrites it.
  **Commit the folder** — your Blueprints hold hard references to the generated structs, so a teammate
  cloning a repo without them gets broken graphs until they sync.
- **A picked item stays picked.** A new shop item, currency or achievement goes to the end of its list, so a node that
  picked one keeps it, and one renamed on the dashboard shows its new name on the node. One removed there leaves the list, and
  a node that picked it has to be given another.
- **Game configs are read-only.** They get a `Get …` and a `Read …`, but no `Save` and no update builder:
  configs are game-wide and changed from the dashboard, not by a client.
- **A field name that cannot be a Blueprint member** (a space, a dot, a leading digit) is skipped with a
  warning rather than renamed, because renaming it would silently produce updates the server rejects.
  Rename it on the dashboard to use it from Blueprint.
- **The editor warns when your generated assets are stale** — that is, generated for a different game
  version than the one baked into project settings. Re-sync.
- **Nothing generated is referenced at runtime except what you use**, and the catalog never is, so it
  stays out of packaged builds.

---

[← Back to the README](../README.md)
