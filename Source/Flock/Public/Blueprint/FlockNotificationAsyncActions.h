// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#pragma once

#include "CoreMinimal.h"
#include "Http/FlockError.h"
#include "Http/FlockResult.h"
#include "Kismet/BlueprintAsyncActionBase.h"
#include "Models/FlockCommandModels.h"
#include "Models/FlockNotificationModels.h"
#include "FlockNotificationAsyncActions.generated.h"

/**
 * Blueprint async nodes for the notification inbox. Each resolves the SDK from its world context on
 * Activate and fires exactly one pin; when the SDK is unavailable the failure pin fires with a Validation
 * error.
 *
 * Every node here needs a signed-in player and fails with an Auth error without one — an inbox belongs to
 * a player, so there is nothing sensible to return when nobody is signed in.
 *
 * These are the in-app half of notifications and work on their own. Receiving a message as a *push* banner
 * additionally requires the game to register a device token, which is a separate call.
 */

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockNotificationPagePin, const FFlockNotificationPage&, Notifications, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockUnreadCountPin, int32, UnreadCount, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockNotificationSummaryPin, const FFlockNotificationSummary&, Summary, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockNotificationPin, const FFlockNotification&, Notification, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockMarkAllReadPin, const FFlockMarkAllReadResult&, Result, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockNotificationPreferencesPin, const FFlockNotificationPreferences&, Preferences, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockNotificationTemplatesPin, const TArray<FFlockNotificationTemplate>&, Templates, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockNotificationTemplatePin, const FFlockNotificationTemplate&, Template, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockScheduledNotificationPin, const FFlockScheduledNotification&, Scheduled, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockScheduledNotificationPagePin, const FFlockScheduledNotificationPage&, Scheduled, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockCancelAllSchedulesPin, int32, CanceledCount, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockDeviceTokenPin, const FFlockDeviceToken&, DeviceToken, const FFlockError&, Error);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FFlockUnregisterDeviceTokenPin, const FFlockUnregisterDeviceTokenResult&, Result, const FFlockError&, Error);

/** Fetches a page of the signed-in player's inbox, newest first. */
UCLASS()
class FLOCK_API UFlockGetNotificationsAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockNotificationPagePin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockNotificationPagePin OnFailure;

	/** Unread Only filters to messages the player has not opened. Page is 1-based. */
	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Notifications", AdvancedDisplay = "Page,Limit"), Category = "Flock|Notifications")
	static UFlockGetNotificationsAction* GetNotifications(UObject* WorldContextObject, bool bUnreadOnly = false,
		int32 Page = 1, int32 Limit = 50);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockNotificationPage>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;

	bool bUnreadOnly = false;
	int32 Page = 1;
	int32 Limit = 50;
};

/** The unread message count — the cheapest call for a badge. */
UCLASS()
class FLOCK_API UFlockGetUnreadNotificationCountAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockUnreadCountPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockUnreadCountPin OnFailure;

	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Unread Notification Count"), Category = "Flock|Notifications")
	static UFlockGetUnreadNotificationCountAction* GetUnreadCount(UObject* WorldContextObject);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<int32>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;
};

/** Unread count plus the most recent few messages, in one call — the bell-icon payload. */
UCLASS()
class FLOCK_API UFlockGetNotificationSummaryAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockNotificationSummaryPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockNotificationSummaryPin OnFailure;

	/** Limit caps the preview list, not the unread count. */
	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Notification Summary", AdvancedDisplay = "Limit"), Category = "Flock|Notifications")
	static UFlockGetNotificationSummaryAction* GetSummary(UObject* WorldContextObject, int32 Limit = 10);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockNotificationSummary>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;

	int32 Limit = 10;
};

/** Marks one notification read and returns the updated row. Marking an already-read message succeeds. */
UCLASS()
class FLOCK_API UFlockMarkNotificationReadAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockNotificationPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockNotificationPin OnFailure;

	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Mark Notification Read"), Category = "Flock|Notifications")
	static UFlockMarkNotificationReadAction* MarkRead(UObject* WorldContextObject, const FString& NotificationId);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockNotification>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;

	FString NotificationId;
};

/** Marks the whole inbox read. Updated is how many rows flipped; zero is a success, not a failure. */
UCLASS()
class FLOCK_API UFlockMarkAllNotificationsReadAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockMarkAllReadPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockMarkAllReadPin OnFailure;

	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Mark All Notifications Read"), Category = "Flock|Notifications")
	static UFlockMarkAllNotificationsReadAction* MarkAllRead(UObject* WorldContextObject);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockMarkAllReadResult>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;
};

/** Reads whether push and email reach the player. Both are on until the player turns one off. */
UCLASS()
class FLOCK_API UFlockGetNotificationPreferencesAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockNotificationPreferencesPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockNotificationPreferencesPin OnFailure;

	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Notification Preferences"), Category = "Flock|Notifications")
	static UFlockGetNotificationPreferencesAction* GetPreferences(UObject* WorldContextObject);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockNotificationPreferences>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;
};

/** Turns push or email on or off for the player, on every device. Preferences holds both as they now are. */
UCLASS()
class FLOCK_API UFlockUpdateNotificationPreferencesAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockNotificationPreferencesPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockNotificationPreferencesPin OnFailure;

	/**
	 * Preferences holds both switches as they now are on success, and nothing to go by on failure.
	 *
	 * @param bChangePush Tick to change push to Push Enabled; unticked leaves it as it is.
	 * @param bChangeEmail Tick to change email to Email Enabled; unticked leaves it as it is.
	 */
	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Update Notification Preferences"), Category = "Flock|Notifications")
	static UFlockUpdateNotificationPreferencesAction* UpdatePreferences(UObject* WorldContextObject, bool bChangePush, bool bPushEnabled,
		bool bChangeEmail, bool bEmailEnabled);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockNotificationPreferences>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;

	TOptional<bool> PushEnabled;
	TOptional<bool> EmailEnabled;
};

/** Every notification template this game can schedule against. Works signed out — the catalog is game-scoped. */
UCLASS()
class FLOCK_API UFlockGetNotificationTemplatesAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockNotificationTemplatesPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockNotificationTemplatesPin OnFailure;

	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Notification Templates"), Category = "Flock|Notifications")
	static UFlockGetNotificationTemplatesAction* GetTemplates(UObject* WorldContextObject);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<TArray<FFlockNotificationTemplate>>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;
};

/** One template by the name shown on the dashboard. An unknown name fails as a Validation error. */
UCLASS()
class FLOCK_API UFlockGetNotificationTemplateByNameAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockNotificationTemplatePin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockNotificationTemplatePin OnFailure;

	/** An empty Locale takes the template's default. */
	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Notification Template By Name", AdvancedDisplay = "Locale"), Category = "Flock|Notifications")
	static UFlockGetNotificationTemplateByNameAction* GetByName(UObject* WorldContextObject,
		const FString& TemplateName, const FString& Locale);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockNotificationTemplate>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;

	FString TemplateName;
	FString Locale;
};

/**
 * Asks the backend to deliver a templated notification later. Server-side, so it fires whether or not the
 * game is running.
 *
 * Addressed by template **name** — the thing a designer has from the dashboard. The id is resolved
 * internally and memoized. Build Variables with the Flock Command Data Set nodes; leaving Channels empty
 * lets the template's own defaults apply.
 */
UCLASS()
class FLOCK_API UFlockScheduleNotificationAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockScheduledNotificationPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockScheduledNotificationPin OnFailure;

	/** Deliver At is UTC. */
	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Schedule Notification", AdvancedDisplay = "Variables,Channels"), Category = "Flock|Notifications")
	static UFlockScheduleNotificationAction* Schedule(UObject* WorldContextObject, const FString& TemplateName,
		FDateTime DeliverAtUtc, FFlockCommandData Variables, const TArray<EFlockNotificationChannel>& Channels);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockScheduledNotification>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;

	FString TemplateName;
	FDateTime DeliverAtUtc;
	FFlockCommandData Variables;
	TArray<EFlockNotificationChannel> Channels;
};

/** Cancels a scheduled notification and returns the canceled row. */
UCLASS()
class FLOCK_API UFlockCancelScheduledNotificationAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockScheduledNotificationPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockScheduledNotificationPin OnFailure;

	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Cancel Scheduled Notification"), Category = "Flock|Notifications")
	static UFlockCancelScheduledNotificationAction* Cancel(UObject* WorldContextObject, const FString& ScheduledId);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockScheduledNotification>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;

	FString ScheduledId;
};

/**
 * Lists the player's scheduled notifications **as the server knows them**.
 *
 * Prefer this over anything this install wrote down: it survives a reinstall and sees reminders scheduled
 * on another device, which is exactly the case that used to leave a player unable to cancel their own.
 *
 * Status filters the listing and defaults to pending. It is a plain string because the server owns the
 * set of states — use the Flock Schedule Status nodes rather than typing one, so a graph and C++ compare
 * against the same spelling. Never cached, so this needs a network.
 */
UCLASS()
class FLOCK_API UFlockGetScheduledNotificationsAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockScheduledNotificationPagePin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockScheduledNotificationPagePin OnFailure;

	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Get Scheduled Notifications", AdvancedDisplay = "Page,Limit"), Category = "Flock|Notifications")
	static UFlockGetScheduledNotificationsAction* GetScheduled(UObject* WorldContextObject,
		const FString& Status = TEXT("pending"), int32 Page = 1, int32 Limit = 100);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockScheduledNotificationPage>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;

	FString Status;
	int32 Page = 1;
	int32 Limit = 100;
};

/**
 * Cancels every reminder the player has pending and reports how many the server actually cancelled.
 *
 * **Use this rather than looping Cancel Scheduled Notification over a listing.** A Blueprint ForEach
 * fires every iteration in the same frame, and each cancel rewrites the stored pending list on
 * completion — so parallel cancels race and the last one home resurrects entries the others removed.
 * This node walks them sequentially for exactly that reason.
 *
 * It cancels what the *server* lists, so it also clears reminders set before a reinstall or on another
 * device. Entries the server no longer recognises are dropped rather than failing the batch; a transient
 * failure stops the run and reports the error, leaving the rest for a later call.
 */
UCLASS()
class FLOCK_API UFlockCancelAllScheduledNotificationsAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockCancelAllSchedulesPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockCancelAllSchedulesPin OnFailure;

	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Cancel All Scheduled Notifications"), Category = "Flock|Notifications")
	static UFlockCancelAllScheduledNotificationsAction* CancelAll(UObject* WorldContextObject);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<int32>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;
};

/**
 * Registers a push token for the signed-in player, taking the platform from the running build.
 *
 * **Flock does not fetch the token** — get it from your push plugin (Firebase Cloud Messaging's On Token
 * Received, or OneSignal) and pass the string in. Fails with a Validation error on desktop, console and in
 * the editor, where the push backend has no platform to file it under; use Flock Get Current Device
 * Platform to hide the option there instead.
 */
UCLASS()
class FLOCK_API UFlockRegisterDeviceTokenAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockDeviceTokenPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockDeviceTokenPin OnFailure;

	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Register Device Token"), Category = "Flock|Notifications")
	static UFlockRegisterDeviceTokenAction* Register(UObject* WorldContextObject, const FString& Token);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockDeviceToken>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;

	FString Token;
};

/**
 * Registers a push token under an explicit platform, for a token that did not come from the running build
 * — a web token from an embedded view, say. Most graphs want Flock Register Device Token instead.
 */
UCLASS()
class FLOCK_API UFlockRegisterDeviceTokenForPlatformAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockDeviceTokenPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockDeviceTokenPin OnFailure;

	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Register Device Token For Platform"), Category = "Flock|Notifications")
	static UFlockRegisterDeviceTokenForPlatformAction* RegisterForPlatform(UObject* WorldContextObject,
		EFlockDevicePlatform Platform, const FString& Token);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockDeviceToken>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;

	EFlockDevicePlatform Platform = EFlockDevicePlatform::Android;
	FString Token;
};

/** Stops push delivery to a token. Deactivated false means there was nothing to deactivate. */
UCLASS()
class FLOCK_API UFlockUnregisterDeviceTokenAction : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintAssignable)
	FFlockUnregisterDeviceTokenPin OnSuccess;

	UPROPERTY(BlueprintAssignable)
	FFlockUnregisterDeviceTokenPin OnFailure;

	UFUNCTION(BlueprintCallable, meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
		DisplayName = "Flock Unregister Device Token"), Category = "Flock|Notifications")
	static UFlockUnregisterDeviceTokenAction* Unregister(UObject* WorldContextObject, const FString& Token);

	virtual void Activate() override;

private:
	void Complete(const TFlockResult<FFlockUnregisterDeviceTokenResult>& Result);

	UPROPERTY()
	TObjectPtr<UObject> WorldContextObject;

	FString Token;
};
