// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Http/FlockError.h"
#include "Http/FlockErrorHints.h"
#include "UObject/Class.h"

FFlockError FFlockError::Make(EFlockErrorType InType, const FString& InMessage, int32 InStatusCode,
	const FString& InBody, const FString& InCode, const FString& InServerMessage)
{
	FFlockError Error;
	Error.Type = InType;
	Error.Message = InMessage;
	Error.StatusCode = InStatusCode;
	Error.Body = InBody;
	Error.Code = InCode;
	Error.ErrorCode = FFlockErrorCodes::Parse(InCode);
	Error.ServerMessage = InServerMessage;
	// One place: every failure gets its fix here, whichever layer built it.
	Error.Hint = FFlockErrorHints::ForFailure(Error);
	return Error;
}

FFlockError FFlockError::MakeWithFix(EFlockErrorType InType, const FString& InMessage, const FString& InFix, int32 InStatusCode)
{
	FFlockError Error = Make(InType, InMessage, InStatusCode);
	if (!InFix.IsEmpty())
	{
		Error.Hint = InFix;
	}
	return Error;
}

FString FFlockError::ToString() const
{
	const UEnum* TypeEnum = StaticEnum<EFlockErrorType>();
	const FString TypeName = TypeEnum ? TypeEnum->GetNameStringByValue(static_cast<int64>(Type)) : TEXT("Error");

	FString Text = StatusCode > 0
		? FString::Printf(TEXT("[%s] %s (HTTP %d)"), *TypeName, *Message, StatusCode)
		: FString::Printf(TEXT("[%s] %s"), *TypeName, *Message);

	if (!Body.IsEmpty())
	{
		Text += FString::Printf(TEXT("\nResponse body: %s"), *Body);
	}
	return Text;
}

FString FFlockError::ToDisplayText() const
{
	return Operation.IsEmpty() ? ReasonAndFix() : Operation + TEXT(" failed: ") + ReasonAndFix();
}

FString FFlockError::ReasonAndFix() const
{
	FString Text = Message;

	// Bounded, low-cardinality identifiers only, so error-tracker grouping stays meaningful.
	if (!Code.IsEmpty() && StatusCode > 0)
	{
		Text += FString::Printf(TEXT(" [%s, HTTP %d]"), *Code, StatusCode);
	}
	else if (!Code.IsEmpty())
	{
		Text += FString::Printf(TEXT(" [%s]"), *Code);
	}
	else if (StatusCode > 0)
	{
		Text += FString::Printf(TEXT(" [HTTP %d]"), StatusCode);
	}

	if (!Hint.IsEmpty())
	{
		Text += TEXT("\nFix: ") + Hint;
	}
	return Text;
}

bool FFlockError::IsAlreadyRegistered() const
{
	switch (ErrorCode)
	{
	case EFlockErrorCode::PlayerEmailAlreadyRegistered:
	case EFlockErrorCode::PlayerDeviceAlreadyRegistered:
	case EFlockErrorCode::PlayerGoogleAccountAlreadyRegistered:
	case EFlockErrorCode::PlayerAppleAccountAlreadyRegistered:
	case EFlockErrorCode::PlayerSteamAccountAlreadyRegistered:
		return true;
	default:
		return false;
	}
}

bool FFlockError::IsAboutTheGamesApiKey() const
{
	return StatusCode == 401 && Code.StartsWith(TEXT("game."), ESearchCase::CaseSensitive);
}

bool FFlockError::IsAboutTheGamesKeyOrVersion() const
{
	return Code.StartsWith(TEXT("game."), ESearchCase::CaseSensitive) || Code.StartsWith(TEXT("game_version."), ESearchCase::CaseSensitive);
}

bool FFlockError::IsAboutTheAddress() const
{
	// The server gives request.not_found to its own "X not found" answers too; only the bare words are the router's.
	return StatusCode == 405 || (StatusCode == 404 && (Code.IsEmpty()
		|| (ErrorCode == EFlockErrorCode::RequestNotFound && ServerMessage.Equals(TEXT("Not Found"), ESearchCase::CaseSensitive))));
}

bool FFlockError::IsPermanentStatus(int32 InStatusCode)
{
	if (InStatusCode == 408 || InStatusCode == 429)
	{
		return false;
	}
	return InStatusCode >= 400 && InStatusCode < 500;
}

bool FFlockError::IsNotProcessed(int32 InStatusCode)
{
	return InStatusCode == 408 || InStatusCode == 429;
}

bool FFlockError::LeavesTheOutcomeUnknown(const FFlockError& Error)
{
	switch (Error.Type)
	{
	case EFlockErrorType::Serialization:
	case EFlockErrorType::Timeout:
	case EFlockErrorType::Connection:
		return true;
	case EFlockErrorType::Network:
		// A server failure with a code of its own names its cause (a setting to fix), so the server refused before doing it.
		return (Error.StatusCode == 0 || Error.StatusCode >= 500) && FFlockErrorHints::For(Error.ErrorCode).IsEmpty();
	default:
		return false;
	}
}

bool FFlockError::IsPermanentFailure(const FFlockError& Error)
{
	// Ambiguous, not authoritative: the SDK could not read the response, which says nothing about whether
	// the server applied the write. The status rides along from the exchange, so a captive portal's HTML
	// 200 arrives here as Serialization/200 — decided by status it looks transient and stalls the queue,
	// decided by type it looks permanent and throws away a change the server never saw. Keep it; an attempt
	// cap is what stops it holding the queue forever.
	if (Error.Type == EFlockErrorType::Serialization)
	{
		return false;
	}

	// Refused before the server reads what was sent, or answered by no route, so it says nothing about that.
	if (Error.IsAboutTheGamesKeyOrVersion() || Error.IsAboutTheAddress())
	{
		return false;
	}

	// 401 clears on the next sign-in. A 403 is only this backend's answer when it carries a coded body —
	// a bare one is a proxy or WAF between us and the server, and dropping the write on that loses data to
	// an intermediary that never consulted the backend at all.
	if (Error.Type == EFlockErrorType::Auth)
	{
		return Error.StatusCode == 403 && !Error.Code.IsEmpty();
	}

	return IsPermanentStatus(Error.StatusCode);
}
