// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "Misc/EngineVersionComparison.h"
#include "HAL/PreprocessorHelpers.h" // PREPROCESSOR_TO_STRING, so the warning cannot drift from the macros

/**
 * The single home for the SDK's engine-version claim, and for any engine-conditional code.
 *
 * **The rule: `UE_VERSION_OLDER_THAN`, `UE_VERSION_NEWER_THAN` and `ENGINE_*_VERSION` appear nowhere
 * else in this plugin.** A version guard scattered across the codebase is a guard nobody can audit;
 * here, the whole of the SDK's engine-compatibility surface is one file you can read in a minute. The
 * CI consistency job enforces it.
 *
 * Almost all of the SDK is spanned by spellings that compile unchanged on every engine in the range,
 * and that is deliberate: where an engine API moved, the SDK was moved onto the portable API rather
 * than given a guard, because a guard is a thing somebody must re-audit every time the range changes.
 * **A few things have no portable spelling**, and they live at the bottom of this file:
 *
 *   - `UUserDefinedStruct`'s header. It moved from `Engine/` to `StructUtils/` in 5.5, and the old
 *     path is not a fallback: from 5.6 the `Engine/` header forwards only under
 *     `UE_ENABLE_INCLUDE_ORDER_DEPRECATED_IN_5_5`, which a module on the latest include order does
 *     not have. So 5.4 can use only one spelling and 5.6+ can use only the other.
 *   - A package's metadata, which codegen marks each asset it makes with: `UPackage::GetMetaData()`
 *     returns a `UMetaData*` below 5.6 and an `FMetaData&` from 5.6. Editor-only.
 *   - `FAutomationTestBase::TestEqualSensitive`, which arrived in 5.5. Below that the SDK supplies its
 *     own, so the tests read the same on every engine. Test-only: nothing a game compiles depends on it.
 *   - The engine allocator's members and global, which one relay test stands a counter in for. Test-only.
 *
 * Everything else is still portable by construction, and a new guard belongs here rather than beside
 * the code that needs it - the CI job in .github/workflows/engine-claim.yml fails on one found
 * anywhere else.
 *
 * The supported range
 * -------------------
 * The range is what has actually been built and tested, not what is hoped to work. Both ends are real:
 *
 *   - Below the floor is a hard error. An unsupported engine otherwise produces a cascade of
 *     unknown-symbol errors that name everything except the actual problem.
 *   - Above the ceiling is a *warning*, and the SDK still compiles. A newer engine usually breaks
 *     nothing, and refusing to build would break every consumer the day a new engine ships even when
 *     nothing actually changed. If something did break, the compiler says so on its own. The warning
 *     exists to prompt a maintainer to run the sweep, not to stop anyone working.
 *
 * Moving either end
 * -----------------
 * Install the engine, run `Tooling/Build-AllEngines.ps1` (which builds *and* runs the test suite on
 * every installed engine, and reports what it could not cover), fix what breaks, then move the end here
 * and in README.md together - the CI consistency job fails if those disagree. (`Flock.uplugin` carries no
 * engine field and must not: see the README.)
 *
 * Known version-sensitive APIs the SDK already uses, for whoever does that work:
 *   - `EJsonObjectConversionFlags::SkipStandardizeCase`  (5.1+, so 5.0 can never be supported)
 *   - `IHttpRequest::SetResponseBodyReceiveStream`       (5.0+)
 *   - `FTSTicker`, `TObjectPtr`                          (5.0+)
 *   - `FJsonObject::Values` key type                     (FString, then an interned shared string)
 *   - `UUserDefinedStruct`'s header                      (Engine/ below 5.5, StructUtils/ from 5.5)
 *   - `UPackage::GetMetaData()`                          (a UMetaData pointer below 5.6, an FMetaData
 *     reference from 5.6)
 *   - `FAutomationTestBase::TestEqualSensitive`          (5.5+; stood in for below that)
 *   - `EAutomationTestFlags`                             (a struct-scoped enum, then an enum class in
 *     5.5 - the spellings the tests use compile as both, and nothing stores or returns the type)
 *
 * The `FJsonObject::Values` entry is why the SDK reaches for `HasField` / `TryGetField` / `SetField`
 * wherever it can: those have stable signatures across the range, and the container behind them does
 * not. Where the SDK does loop over `Values` directly, it spells the pair `auto` and reads the key as
 * `FString(*Pair.Key)`: UE 5.8 interns the key (`UE::TSharedString`), so a pair named
 * `TPair<FString, TSharedPtr<FJsonValue>>` is a converted copy. MSVC accepts that silently; clang
 * (Android, and Apple's platforms) refuses it under -Werror,-Wrange-loop-construct, which is how the
 * Android build on 5.8 found it.
 *
 * ASCII only in this file. Tooling on both sides reads it - a PowerShell script and a shell script in
 * CI - and a BOM-less round trip through Windows PowerShell turns non-ASCII into mojibake.
 */

#define FLOCK_ENGINE_FLOOR_MAJOR 5
#define FLOCK_ENGINE_FLOOR_MINOR 4

#define FLOCK_ENGINE_CEILING_MAJOR 5
#define FLOCK_ENGINE_CEILING_MINOR 8

// A plugin compiled against an engine below the floor produces a cascade of unknown-symbol errors that
// name everything except the actual problem. This turns that into one line.
static_assert(!UE_VERSION_OLDER_THAN(FLOCK_ENGINE_FLOOR_MAJOR, FLOCK_ENGINE_FLOOR_MINOR, 0),
	"The Flock SDK requires Unreal Engine 5.4 or newer. Older engines are not a supported configuration - "
	"see Source/Flock/Public/Misc/FlockEngineCompat.h.");

// Deliberately a warning rather than an error - see "The supported range" above. Anyone hitting this is
// on an engine newer than anything the SDK has been run against; the SDK will very likely work, and the
// resolution is to run the sweep and move the ceiling, not to patch around this line.
//
// Spelled as "not older than the next minor" rather than NEWER_THAN(ceiling): NEWER_THAN compares the
// patch too, so NEWER_THAN(5, 8, 0) would fire on 5.8.1 - a patch release of an engine that IS in range.
// The +1 lands the comparison on the first minor outside the range, which is what the ceiling means.
#if !UE_VERSION_OLDER_THAN(FLOCK_ENGINE_CEILING_MAJOR, FLOCK_ENGINE_CEILING_MINOR + 1, 0)
	#pragma message("Flock SDK: this engine is newer than UE " \
		PREPROCESSOR_TO_STRING(FLOCK_ENGINE_CEILING_MAJOR) "." PREPROCESSOR_TO_STRING(FLOCK_ENGINE_CEILING_MINOR) \
		", the newest version the SDK has been built and tested against. It should work; it is simply " \
		"unverified. Run Tooling/Build-AllEngines.ps1 to confirm, then move the ceiling here, in " \
		"Flock.uplugin and in README.md together.")
#endif

// UUserDefinedStruct moved from Engine/ to StructUtils/ in UE 5.5, and NEITHER spelling is portable across the
// range: 5.4 has only the Engine/ one, and from 5.6 the Engine/ header forwards to StructUtils/ only under
// UE_ENABLE_INCLUDE_ORDER_DEPRECATED_IN_5_5, which a module on the latest include order does not have. So the path
// is named here and the codegen files include this macro rather than either spelling.
#if UE_VERSION_OLDER_THAN(5, 5, 0)
	#define FLOCK_USER_DEFINED_STRUCT_HEADER "Engine/UserDefinedStruct.h"
#else
	#define FLOCK_USER_DEFINED_STRUCT_HEADER "StructUtils/UserDefinedStruct.h"
#endif

// A package's metadata - the editor-only notes each object in it can carry, which codegen marks every asset it makes
// with - is a UMetaData object reached through a pointer below UE 5.6, and an FMetaData member reached by reference from
// UE 5.6. Both have the same SetValue.
#define FLOCK_ENGINE_PACKAGE_METADATA_IS_A_MEMBER (!UE_VERSION_OLDER_THAN(5, 6, 0))

// From UE 5.8 ForEachObjectWithPackage takes EGetObjectsFlags; its true/false overload is deprecated there.
#define FLOCK_ENGINE_OBJECT_WALK_TAKES_FLAGS (!UE_VERSION_OLDER_THAN(5, 8, 0))

// From UE 5.5 the engine's allocator (FMalloc) zeroes memory and marks its per-thread caches through members of its own;
// the relay's allocation test, which stands a counter in for the allocator, passes those on only where they exist.
#define FLOCK_ENGINE_ALLOCATOR_MARKS_ITS_CACHES (!UE_VERSION_OLDER_THAN(5, 5, 0))

// UE 5.5 added the allocator's size of free cached memory; UE 5.6 split it into what can be freed at once and the total.
#define FLOCK_ENGINE_ALLOCATOR_TELLS_FREE_CACHED_MEMORY (!UE_VERSION_OLDER_THAN(5, 5, 0))
#define FLOCK_ENGINE_ALLOCATOR_SPLITS_FREE_CACHED_MEMORY (!UE_VERSION_OLDER_THAN(5, 6, 0))

// The pointer the engine allocates through, which the same test swaps for its counter: from UE 5.6 the global GMalloc is a
// read-only reference to the engine's own UE::Private::GMalloc.
#if UE_VERSION_OLDER_THAN(5, 6, 0)
#define FLOCK_ENGINE_ALLOCATOR GMalloc
#else
#define FLOCK_ENGINE_ALLOCATOR UE::Private::GMalloc
#endif

// FAutomationTestBase::TestEqualSensitive - the string check that reads letter case - arrived in UE 5.5. Below that
// the SDK supplies its own, so the same test source reads the same on every engine in the range.
#define FLOCK_ENGINE_HAS_TEST_EQUAL_SENSITIVE (!UE_VERSION_OLDER_THAN(5, 5, 0))

// Google Play takes new builds only from a Billing Library still supported (Billing 7 ended 2026-11-01). UE 5.4 to 5.7 ship
// Billing 6 or 7 with their Google Play subsystem; UE 5.8 ships Billing 8.1.0, so Flock's store module buys on Android from 5.8.
#define FLOCK_ENGINE_GOOGLE_PLAY_BILLING_IS_CURRENT (!UE_VERSION_OLDER_THAN(5, 8, 0))

// UE 5.8 ends a Development or editor process that waits for its HTTP requests from inside a request's completion.
#define FLOCK_ENGINE_FORBIDS_WAITING_IN_AN_HTTP_COMPLETION (!UE_VERSION_OLDER_THAN(5, 8, 0))

#if WITH_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"

namespace FlockEngineCompat
{
	/**
	 * What TestEqualSensitive does on the engines that have it: fails the check unless the two strings are the same
	 * letter for letter. It lives here, rather than beside the other spelling checks in the Flock module's private
	 * test support, because FlockEditor and the playtest plugin call it too and neither can reach that folder. Built on
	 * every engine, so a test helper outside a RunTest (where the stand-in macro below cannot reach `this`) calls it too.
	 */
	inline bool CheckEqualSpelledExactly(FAutomationTestBase& Test, const FString& What, const FString& Actual,
		const FString& Expected)
	{
		if (Actual.Equals(Expected, ESearchCase::CaseSensitive))
		{
			return true;
		}
		Test.AddError(FString::Printf(TEXT("Expected '%s' to be '%s', but it was '%s'."), *What, *Expected, *Actual), 1);
		return false;
	}
}

#endif // WITH_AUTOMATION_TESTS

#if WITH_AUTOMATION_TESTS && !FLOCK_ENGINE_HAS_TEST_EQUAL_SENSITIVE

// A macro, because the call sites name it the way the engine's own is named: unqualified, inside a test's RunTest,
// where `this` is the test. On UE 5.5 and newer this is not defined at all and the engine's member is what runs.
#define TestEqualSensitive(What, Actual, Expected) \
	FlockEngineCompat::CheckEqualSpelledExactly(*this, What, Actual, Expected)

#endif // WITH_AUTOMATION_TESTS && !FLOCK_ENGINE_HAS_TEST_EQUAL_SENSITIVE
