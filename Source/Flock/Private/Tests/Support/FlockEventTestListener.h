// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "FlockEventModels.h"
#include "Http/FlockError.h"
#include "Models/FlockAuthModels.h"
#include "Models/FlockNotificationModels.h"
#include "FlockEventTestListener.generated.h"

/**
 * Bind target for the event automation tests: dynamic delegates need UFUNCTION handlers on a UObject,
 * so plain lambdas can't subscribe. Not guarded by WITH_AUTOMATION_TESTS on purpose — UHT generates
 * its registration unconditionally.
 */
UCLASS()
class UFlockEventTestListener : public UObject
{
	GENERATED_BODY()

public:
	int32 InitializedCount = 0;
	int32 FailedCount = 0;
	FString LastError;
	int32 ShutdownCount = 0;
	int32 AuthenticatedCount = 0;
	FFlockAuthInfo LastAuthInfo;
	int32 ConsentCount = 0;
	bool bLastConsent = false;
	int32 SessionEndedCount = 0;
	FFlockSessionEndedArgs LastSessionEnded;
	int32 SessionRegisteredCount = 0;
	FString LastRegisteredSessionId;
	FString LastRegisteredServerSessionId;
	int32 TokenRefreshedCount = 0;
	int32 AuthExpiredCount = 0;
	int32 LoggedOutCount = 0;
	int32 SessionRestoredCount = 0;
	bool bLastSessionRestored = false;
	int32 AccountLinkedCount = 0;
	int32 AccountUnlinkedCount = 0;
	EFlockCredentialProvider LastLinkedProvider = EFlockCredentialProvider::Unknown;
	EFlockCredentialProvider LastUnlinkedProvider = EFlockCredentialProvider::Unknown;
	int32 UnreadCountChangedCount = 0;
	int32 LastUnreadCount = -1;
	/** Every notification announced, in raise order — order is the assertion for the oldest-first rule. */
	TArray<FFlockNotification> ReceivedNotifications;

	UFUNCTION()
	void HandleInitialized()
	{
		++InitializedCount;
		if (WhenInitialized)
		{
			WhenInitialized();
		}
	}

	UFUNCTION()
	void HandleInitializationFailed(const FString& Error) { ++FailedCount; LastError = Error; }

	UFUNCTION()
	void HandleShutdown() { ++ShutdownCount; }

	UFUNCTION()
	void HandleAuthenticated(const FFlockAuthInfo& Info)
	{
		++AuthenticatedCount;
		LastAuthInfo = Info;
		if (WhenAuthenticated)
		{
			WhenAuthenticated();
		}
	}

	/** Runs inside HandleAuthenticated, when set. */
	TFunction<void()> WhenAuthenticated;

	UFUNCTION()
	void HandleConsentChanged(bool bGranted) { ++ConsentCount; bLastConsent = bGranted; }

	UFUNCTION()
	void HandleSessionEnded(const FFlockSessionEndedArgs& Args)
	{
		++SessionEndedCount;
		LastSessionEnded = Args;
		if (WhenSessionEnded)
		{
			WhenSessionEnded();
		}
	}

	/** What a game does when it hears that a session ended. */
	TFunction<void()> WhenSessionEnded;
	TFunction<void()> WhenInitialized;

	UFUNCTION()
	void HandleSessionRegistered(const FString& SessionId, const FString& ServerSessionId)
	{
		++SessionRegisteredCount;
		LastRegisteredSessionId = SessionId;
		LastRegisteredServerSessionId = ServerSessionId;
	}

	UFUNCTION()
	void HandleTokenRefreshed() { ++TokenRefreshedCount; }

	UFUNCTION()
	void HandleAuthExpired() { ++AuthExpiredCount; }

	UFUNCTION()
	void HandleLoggedOut() { ++LoggedOutCount; }

	UFUNCTION()
	void HandleSessionRestored(bool bRestored) { ++SessionRestoredCount; bLastSessionRestored = bRestored; }

	UFUNCTION()
	void HandleAccountLinked(EFlockCredentialProvider Provider) { ++AccountLinkedCount; LastLinkedProvider = Provider; }

	UFUNCTION()
	void HandleAccountUnlinked(EFlockCredentialProvider Provider) { ++AccountUnlinkedCount; LastUnlinkedProvider = Provider; }

	UFUNCTION()
	void HandleUnreadCountChanged(int32 Count) { ++UnreadCountChangedCount; LastUnreadCount = Count; }

	UFUNCTION()
	void HandleNotificationReceived(const FFlockNotification& Notification)
	{
		ReceivedNotifications.Add(Notification);
		if (WhenNotified)
		{
			WhenNotified();
		}
	}

	/** What the game does on each notification. */
	TFunction<void()> WhenNotified;
};

/** Bind target for the auth async-node pin tests (dynamic delegates need UFUNCTION handlers). */
UCLASS()
class UFlockAuthNodeTestListener : public UObject
{
	GENERATED_BODY()

public:
	int32 LoginPinCount = 0;
	int32 RegisterPinCount = 0;
	int32 RestorePinCount = 0;
	int32 AccountPinCount = 0;
	int32 NamePinCount = 0;
	FFlockError LastError;

	UFUNCTION()
	void HandleLoginPin(const FFlockPlayerLoginResponse& Response, const FFlockError& Error) { ++LoginPinCount; LastError = Error; }

	UFUNCTION()
	void HandleRegisterPin(const FFlockRegisterResult& Result, const FFlockError& Error) { ++RegisterPinCount; LastError = Error; }

	UFUNCTION()
	void HandleRestorePin() { ++RestorePinCount; }

	UFUNCTION()
	void HandleAccountPin(const FFlockError& Error) { ++AccountPinCount; LastError = Error; }

	UFUNCTION()
	void HandleNamePin(bool bAvailable, const FFlockError& Error) { ++NamePinCount; LastError = Error; }

	// ── Analytics nodes ──

	int32 FlushPinCount = 0;
	int32 SessionPinCount = 0;
	FString LastSessionId;

	UFUNCTION()
	void HandleFlushPin(const FFlockError& Error) { ++FlushPinCount; LastError = Error; }

	UFUNCTION()
	void HandleSessionPin(const FString& SessionId, const FFlockError& Error)
	{
		++SessionPinCount;
		LastSessionId = SessionId;
		LastError = Error;
	}
};
