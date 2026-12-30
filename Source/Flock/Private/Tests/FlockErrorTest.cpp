// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"
#include "Misc/FlockEngineCompat.h"

#if WITH_AUTOMATION_TESTS

#include "Http/FlockError.h"
#include "Http/FlockRetryHandler.h"
#include "Http/FlockErrorHints.h"
#include "Http/FlockErrorLibrary.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockErrorAlreadyRegisteredTest, "Flock.Http.Error.AlreadyRegistered",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockErrorAlreadyRegisteredTest::RunTest(const FString& Parameters)
{
	const TCHAR* IdentityCodes[] = {
		TEXT("player.email_already_registered"),
		TEXT("player.device_already_registered"),
		TEXT("player.google_account_already_registered"),
		TEXT("player.apple_account_already_registered"),
		TEXT("player.steam_account_already_registered"),
	};
	for (const TCHAR* Code : IdentityCodes)
	{
		const FFlockError Error = FFlockError::Make(EFlockErrorType::Validation, TEXT("Email already registered"),
			400, FString(), Code);
		TestTrue(FString::Printf(TEXT("%s -> already registered"), Code), Error.IsAlreadyRegistered());
		TestTrue(FString::Printf(TEXT("%s -> library agrees"), Code), UFlockErrorLibrary::IsAlreadyRegistered(Error));
	}

	// A taken display name is a different fix, so it is deliberately outside the group.
	TestFalse(TEXT("name taken excluded"),
		FFlockError::Make(EFlockErrorType::Validation, TEXT("Name already registered"), 400, FString(),
			TEXT("player.name_already_registered")).IsAlreadyRegistered());

	TestFalse(TEXT("no code -> false"),
		FFlockError::Make(EFlockErrorType::Network, TEXT("The server failed while handling the request"), 500).IsAlreadyRegistered());

	TestFalse(TEXT("unrelated code -> false"),
		FFlockError::Make(EFlockErrorType::Network, TEXT("Shop item not found"), 404, FString(),
			TEXT("shop.item_not_found")).IsAlreadyRegistered());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockErrorDisplayTest, "Flock.Http.Error.Display",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockErrorDisplayTest::RunTest(const FString& Parameters)
{
	const FFlockError Error = FFlockError::Make(EFlockErrorType::Validation, TEXT("Password too short"),
		422, TEXT("{\"detail\":{\"code\":\"player.invalid_registration_request\",\"message\":\"Password too short\"}}"),
		TEXT("player.invalid_registration_request"), TEXT("Password too short"));

	TestEqual(TEXT("server message carried"), Error.ServerMessage, FString(TEXT("Password too short")));
	TestEqual(TEXT("the message is what is wrong"), Error.Message, FString(TEXT("Password too short")));

	const FString Text = Error.ToString();
	TestTrue(TEXT("display has type"), Text.Contains(TEXT("Validation")));
	TestTrue(TEXT("display has status"), Text.Contains(TEXT("422")));
	TestTrue(TEXT("display has body"), Text.Contains(TEXT("{\"detail\"")));

	// Client-side errors carry no status; the display text must not claim one.
	const FString NoStatus = FFlockError::Make(EFlockErrorType::Timeout, TEXT("The server did not answer in time")).ToString();
	TestFalse(TEXT("no status -> no HTTP suffix"), NoStatus.Contains(TEXT("HTTP")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockErrorComposedMessageTest, "Flock.Http.Error.ComposedMessage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockErrorComposedMessageTest::RunTest(const FString& Parameters)
{
	FFlockError Error = FFlockError::Make(EFlockErrorType::Validation, TEXT("Not enough gold"),
		400, TEXT("{\"detail\":{\"code\":\"shop.insufficient_funds\",\"message\":\"Not enough gold\"}}"),
		TEXT("shop.insufficient_funds"), TEXT("Not enough gold"));
	Error.Operation = TEXT("Purchase shop item");

	const FString Composed = Error.ToDisplayText();
	TestEqual(TEXT("library composes the same text"), UFlockErrorLibrary::ToDisplayString(Error), Composed);
	TestEqualSensitive(TEXT("operation, reason, tag, then the fix"), Composed,
		FString(TEXT("Purchase shop item failed: Not enough gold [shop.insufficient_funds, HTTP 400]\nFix: "))
			+ FFlockErrorHints::For(EFlockErrorCode::ShopInsufficientFunds));
	TestEqualSensitive(TEXT("the same without the operation"), Error.ReasonAndFix(),
		FString(TEXT("Not enough gold [shop.insufficient_funds, HTTP 400]\nFix: ")) + FFlockErrorHints::For(EFlockErrorCode::ShopInsufficientFunds));

	// Unbounded payload stays on ToString(); the composed line is what an error tracker buckets on.
	TestFalse(TEXT("body kept out of the composed text"), Composed.Contains(TEXT("{\"detail\"")));
	TestTrue(TEXT("body still on ToString"), Error.ToString().Contains(TEXT("{\"detail\"")));

	// No code: the status rides on the tag, and the fix is the one for an answer that did not come from Flock.
	const FFlockError Bare = FFlockError::Make(EFlockErrorType::Validation, TEXT("The server refused a value in the request"), 422);
	TestTrue(TEXT("a bare failure tags its status"), Bare.ToDisplayText().StartsWith(TEXT("The server refused a value in the request [HTTP 422]\nFix: ")));

	// A failure the SDK finds itself: no status, no code, its own fix.
	const FFlockError ClientSide = FFlockError::MakeWithFix(EFlockErrorType::Validation, TEXT("Shop Item ID is empty"), TEXT("Pass a Shop Item ID."));
	TestEqualSensitive(TEXT("client-side text is its reason and its fix"), ClientSide.ToDisplayText(),
		FString(TEXT("Shop Item ID is empty\nFix: Pass a Shop Item ID.")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockErrorFailedSendActionTest, "Flock.Http.Error.AWrongApiKeySpendsNoSendAttempt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockErrorFailedSendActionTest::RunTest(const FString& Parameters)
{
	const auto ActionFor = [](EFlockErrorType Type, int32 Status, const TCHAR* Code)
	{
		return DecideFailedSendAction(FFlockError::Make(Type, TEXT("Refused"), Status, FString(), Code));
	};
	TestTrue(TEXT("an invalid key: kept, no attempt spent"),
		ActionFor(EFlockErrorType::Auth, 401, TEXT("game.invalid_api_key")) == EFlockFailedSendAction::RetryWithoutCountingAttempt);
	TestTrue(TEXT("a missing key: kept, no attempt spent"),
		ActionFor(EFlockErrorType::Auth, 401, TEXT("game.missing_api_key")) == EFlockFailedSendAction::RetryWithoutCountingAttempt);
	// Controls: any other 401 spends one, and a game code of another status is judged by its status.
	TestTrue(TEXT("a 401 about the player: kept, one attempt spent"),
		ActionFor(EFlockErrorType::Auth, 401, TEXT("player.expired_token")) == EFlockFailedSendAction::RetryCountingAttempt);
	// Refused before the server reads the entry.
	TestTrue(TEXT("another game's version: kept, no attempt spent"),
		ActionFor(EFlockErrorType::Network, 404, TEXT("game_version.game_version_not_found")) == EFlockFailedSendAction::RetryWithoutCountingAttempt);
	TestTrue(TEXT("a 404 about what was sent: discarded"),
		ActionFor(EFlockErrorType::Network, 404, TEXT("player_data.not_found")) == EFlockFailedSendAction::Discard);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockErrorHintStampedTest, "Flock.Http.Error.HintStamped",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockErrorHintStampedTest::RunTest(const FString& Parameters)
{
	// Make is the one place a failure is built, so the fix travels with every one.
	const FFlockError Coded = FFlockError::Make(EFlockErrorType::Validation, TEXT("Device already registered"),
		400, FString(), TEXT("player.device_already_registered"));
	TestEqual(TEXT("hint stamped from the code"), Coded.Hint,
		FFlockErrorHints::For(EFlockErrorCode::PlayerDeviceAlreadyRegistered));
	TestTrue(TEXT("hint is not empty"), !Coded.Hint.IsEmpty());
	TestEqualSensitive(TEXT("and it is the failure's fix"), Coded.Hint, FFlockErrorHints::ForFailure(Coded));
	TestTrue(TEXT("signs in with the id the SDK keeps or the same id registered, never registers again"),
		Coded.Hint.Contains(TEXT("device id left empty")) && Coded.Hint.Contains(TEXT("same id you registered")));

	// A code this SDK version does not recognize has no advice of its own; the fix for its kind names it.
	const FFlockError Unrecognized = FFlockError::Make(EFlockErrorType::Validation, TEXT("Something new"),
		400, FString(), TEXT("player.something_new"));
	TestEqual(TEXT("unknown code parses to Unknown"), Unrecognized.ErrorCode, EFlockErrorCode::Unknown);
	TestTrue(TEXT("unknown code -> the fix names it"), Unrecognized.Hint.Contains(TEXT("player.something_new")));

	TestFalse(TEXT("no code -> a fix for the kind"),
		FFlockError::Make(EFlockErrorType::Timeout, TEXT("The server did not answer in time")).Hint.IsEmpty());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockErrorSetupRefusalKeptTest, "Flock.Http.Error.ARefusalAboutTheSetup_NeverDiscardsAQueuedWrite",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockErrorSetupRefusalKeptTest::RunTest(const FString& Parameters)
{
	const auto ActionFor = [](int32 Status, const TCHAR* Code)
	{
		return DecideFailedSendAction(FFlockError::Make(EFlockErrorType::Network, TEXT("Refused"), Status, FString(), Code));
	};
	// About the build's key or version, whatever the status: refused before the server reads what was sent.
	for (const TCHAR* Code : { TEXT("game.game_not_found"), TEXT("game_version.game_version_not_found"), TEXT("game_version.not_active") })
	{
		TestTrue(FString::Printf(TEXT("%s: kept, no attempt spent"), Code), ActionFor(404, Code) == EFlockFailedSendAction::RetryWithoutCountingAttempt);
	}
	// Something that is not a Flock server (a proxy, a wrong address), or a server without the route: nothing read what was sent.
	TestTrue(TEXT("a 404 with no code: kept, no attempt spent"), ActionFor(404, TEXT("")) == EFlockFailedSendAction::RetryWithoutCountingAttempt);
	TestTrue(TEXT("a 405: kept, no attempt spent"), ActionFor(405, TEXT("")) == EFlockFailedSendAction::RetryWithoutCountingAttempt);
	const auto NotFound = [](const TCHAR* Reason)
	{
		FFlockError Error = FFlockError::Make(EFlockErrorType::Network, TEXT("Refused"), 404, FString(), TEXT("request.not_found"));
		Error.ServerMessage = Reason;
		return DecideFailedSendAction(Error);
	};
	TestTrue(TEXT("no route answered: kept, no attempt spent"), NotFound(TEXT("Not Found")) == EFlockFailedSendAction::RetryWithoutCountingAttempt);
	TestTrue(TEXT("the same code naming what was not found: discarded"), NotFound(TEXT("Player data not found")) == EFlockFailedSendAction::Discard);
	// Counter-cases: Flock's own answers about what was sent.
	TestTrue(TEXT("a 404 with a code: discarded"), ActionFor(404, TEXT("player_data.not_found")) == EFlockFailedSendAction::Discard);
	TestTrue(TEXT("a game command's code is about the command: discarded"),
		ActionFor(404, TEXT("game_command.player_template_not_found")) == EFlockFailedSendAction::Discard);
	TestTrue(TEXT("a config's code: discarded"), ActionFor(404, TEXT("game_config.config_not_found")) == EFlockFailedSendAction::Discard);
	TestTrue(TEXT("a 422 with no code: discarded"), ActionFor(422, TEXT("")) == EFlockFailedSendAction::Discard);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockErrorSetupAdviceTest, "Flock.Http.Error.SetupFailuresSayWhoFixesThem",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FFlockErrorSetupAdviceTest::RunTest(const FString& Parameters)
{
	const auto FixFor = [](int32 Status, const TCHAR* Code) { return FFlockError::Make(EFlockErrorType::Network, TEXT("Refused"), Status, FString(), Code).Hint; };

	// No dashboard page makes a signing key.
	const FString Key = FixFor(500, TEXT("player.game_jwk_not_configured"));
	TestTrue(FString::Printf(TEXT("a missing signing key is Flock support's to add (%s)"), *Key), Key.Contains(TEXT("Flock support")));
	TestFalse(TEXT("and the call is not sent again"),
		FFlockRetryHandler::ShouldRetry(FFlockError::Make(EFlockErrorType::Network, TEXT("x"), 500, FString(), TEXT("player.game_jwk_not_configured")), true));
	TestTrue(TEXT("another 500 still is"), FFlockRetryHandler::ShouldRetry(FFlockError::Make(EFlockErrorType::Network, TEXT("x"), 500), true));

	for (const TCHAR* Code : { TEXT("API_CALLS_LIMIT_EXCEEDED"), TEXT("ANALYTICS_EVENTS_LIMIT_EXCEEDED") })
	{
		const FString Plan = FixFor(429, Code);
		TestTrue(FString::Printf(TEXT("%s names the plan (%s)"), Code, *Plan), Plan.Contains(TEXT("Flock plan")));
		TestTrue(FString::Printf(TEXT("%s is still sent again"), Code),
			FFlockRetryHandler::ShouldRetry(FFlockError::Make(EFlockErrorType::Network, TEXT("x"), 429, FString(), Code), true));
	}

	const FString Config = FixFor(404, TEXT("game_patch.game_config_not_found"));
	TestTrue(FString::Printf(TEXT("an unknown config id is what the fix is about (%s)"), *Config), Config.Contains(TEXT("No config of this game has that id")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
