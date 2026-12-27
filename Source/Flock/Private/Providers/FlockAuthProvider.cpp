// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Providers/FlockAuthProvider.h"
#include "Auth/FlockFileTokenStore.h"
#include "FlockEvents.h"
#include "GenericPlatform/GenericPlatformProperties.h"
#include "Http/FlockEndpoints.h"

FFlockAuthProvider::FFlockAuthProvider(const TSharedRef<FFlockHttpClient>& InClient, const FFlockRetryPolicy& InPolicy,
	const TSharedRef<IFlockLogger>& InLogger, const TSharedRef<FFlockAuthSession>& InSession,
	const TWeakObjectPtr<UFlockEvents>& InEvents, const FString& InVersionedApiUrl,
	const TSharedPtr<FFlockDeviceIdFile>& InDeviceIdFile)
	: FFlockProviderBase(InClient, InPolicy, InLogger)
	, Session(InSession)
	, Events(InEvents)
	, VersionedApiUrl(InVersionedApiUrl)
	, DeviceIdFile(InDeviceIdFile.IsValid() ? InDeviceIdFile.ToSharedRef() : MakeShared<FFlockDeviceIdFile>(FFlockFileTokenStore::DefaultFolder()))
{
	SetAuthSession(InSession);
}

FString FFlockAuthProvider::AuthUrl(const FString& Endpoint) const
{
	return FString::Printf(TEXT("%s/%s"), *VersionedApiUrl, *Endpoint);
}

FString FFlockAuthProvider::ThisDeviceId() const
{
	const TSharedRef<IFlockLogger> Log = Logger;
	return DeviceIdFile->Read([Log](const FString& Line) { Log->LogWarning(Line); });
}

FString FFlockAuthProvider::DeviceIdOrThisDevice(const FString& DeviceId) const
{
	// Never trimmed: an id the game passes is the one the server knows.
	return DeviceId.IsEmpty() ? ThisDeviceId() : DeviceId;
}

// ── Login ──

FFlockRequestHandle FFlockAuthProvider::LoginWithEmail(const FString& Email, const FString& Password,
	TFunction<void(TFlockResult<FFlockPlayerLoginResponse>)> OnComplete)
{
	FFlockPlayerLoginRequest Request;
	Request.LoginType = TEXT("email");
	Request.Email = Email;
	Request.Password = Password;
	return ExecuteAuth(Request, FlockEndpoints::PlayerLogin, TEXT("Email login"), EFlockAuthMethod::Email, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LoginWithDevice(const FString& DeviceId,
	TFunction<void(TFlockResult<FFlockPlayerLoginResponse>)> OnComplete)
{
	FFlockPlayerDeviceLoginRequest Request;
	Request.DeviceType = FPlatformProperties::IniPlatformName();
	Request.DeviceId = DeviceIdOrThisDevice(DeviceId);
	return ExecuteAuth(Request, FlockEndpoints::PlayerLoginDevice, TEXT("Device login"), EFlockAuthMethod::Device, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LoginWithGoogle(const FString& IdToken,
	TFunction<void(TFlockResult<FFlockPlayerLoginResponse>)> OnComplete)
{
	FFlockPlayerGoogleLoginRequest Request;
	Request.IdToken = IdToken;
	return ExecuteAuth(Request, FlockEndpoints::PlayerLoginGoogle, TEXT("Google login"), EFlockAuthMethod::Google, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LoginWithApple(const FString& IdentityToken,
	TFunction<void(TFlockResult<FFlockPlayerLoginResponse>)> OnComplete)
{
	FFlockPlayerAppleLoginRequest Request;
	Request.IdentityToken = IdentityToken;
	return ExecuteAuth(Request, FlockEndpoints::PlayerLoginApple, TEXT("Apple login"), EFlockAuthMethod::Apple, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LoginWithSteam(const FString& SessionTicket,
	TFunction<void(TFlockResult<FFlockPlayerLoginResponse>)> OnComplete)
{
	FFlockPlayerSteamLoginRequest Request;
	Request.SessionTicket = SessionTicket;
	return ExecuteAuth(Request, FlockEndpoints::PlayerLoginSteam, TEXT("Steam login"), EFlockAuthMethod::Steam, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LoginWithFacebook(const FString& FacebookId,
	TFunction<void(TFlockResult<FFlockPlayerLoginResponse>)> OnComplete)
{
	FFlockPlayerLoginRequest Request;
	Request.LoginType = TEXT("facebook");
	Request.FacebookId = FacebookId;
	return ExecuteAuth(Request, FlockEndpoints::PlayerLogin, TEXT("Facebook login"), EFlockAuthMethod::Facebook, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LoginWithDiscord(const FString& DiscordId,
	TFunction<void(TFlockResult<FFlockPlayerLoginResponse>)> OnComplete)
{
	FFlockPlayerLoginRequest Request;
	Request.LoginType = TEXT("discord");
	Request.DiscordId = DiscordId;
	return ExecuteAuth(Request, FlockEndpoints::PlayerLogin, TEXT("Discord login"), EFlockAuthMethod::Discord, MoveTemp(OnComplete));
}

// ── Register ──

FFlockRequestHandle FFlockAuthProvider::RegisterWithEmail(const FString& Email, const FString& Password,
	const FString& Name, TFunction<void(TFlockResult<FFlockRegisterResult>)> OnComplete)
{
	FFlockPlayerEmailRegistrationRequest Request;
	Request.Email = Email;
	Request.Password = Password;
	Request.Name = Name;
	return ExecuteRegistration(Request, FlockEndpoints::PlayerRegister, TEXT("Email registration"),
		EFlockAuthMethod::Email, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::RegisterWithDevice(const FString& DeviceId, const FString& Name,
	TFunction<void(TFlockResult<FFlockRegisterResult>)> OnComplete)
{
	FFlockPlayerDeviceRegistrationRequest Request;
	Request.DeviceType = FPlatformProperties::IniPlatformName();
	Request.DeviceId = DeviceIdOrThisDevice(DeviceId);
	Request.Name = Name;
	return ExecuteRegistration(Request, FlockEndpoints::PlayerRegisterDevice, TEXT("Device registration"),
		EFlockAuthMethod::Device, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::RegisterWithGoogle(const FString& IdToken, const FString& Name,
	TFunction<void(TFlockResult<FFlockRegisterResult>)> OnComplete)
{
	FFlockPlayerGoogleRegistrationRequest Request;
	Request.IdToken = IdToken;
	Request.Name = Name;
	return ExecuteRegistration(Request, FlockEndpoints::PlayerRegisterGoogle, TEXT("Google registration"),
		EFlockAuthMethod::Google, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::RegisterWithApple(const FString& IdentityToken, const FString& Name,
	TFunction<void(TFlockResult<FFlockRegisterResult>)> OnComplete)
{
	FFlockPlayerAppleRegistrationRequest Request;
	Request.IdentityToken = IdentityToken;
	Request.Name = Name;
	return ExecuteRegistration(Request, FlockEndpoints::PlayerRegisterApple, TEXT("Apple registration"),
		EFlockAuthMethod::Apple, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::RegisterWithSteam(const FString& SessionTicket, const FString& Name,
	TFunction<void(TFlockResult<FFlockRegisterResult>)> OnComplete)
{
	FFlockPlayerSteamRegistrationRequest Request;
	Request.SessionTicket = SessionTicket;
	Request.Name = Name;
	return ExecuteRegistration(Request, FlockEndpoints::PlayerRegisterSteam, TEXT("Steam registration"),
		EFlockAuthMethod::Steam, MoveTemp(OnComplete));
}

// ── Session ──

void FFlockAuthProvider::TryRestoreSession(TFunction<void(bool)> OnComplete)
{
	*bRestoringSession = true;

	// Every capture is shared/weak/value so the async refresh leg stays safe if the provider is
	// torn down mid-restore.
	const TSharedRef<FFlockAuthSession> SessionRef = Session;
	const TWeakObjectPtr<UFlockEvents> EventsWeak = Events;
	const TSharedRef<IFlockLogger> Log = Logger;
	const TSharedRef<bool> RestoringFlag = bRestoringSession;
	// Restore runs outside Execute (it may never touch the network), so it tags its own logs.
	const FString LoggedContext = DecorateContext(TEXT("Session restore"));
	TFunction<void(bool)> Finish = [RestoringFlag, EventsWeak, OnComplete, SessionRef](bool bRestored)
	{
		*RestoringFlag = false;
		// A restore still renewing when Flock shut down is the ended initialization's; the next one restores for itself.
		UFlockEvents* Hub = SessionRef->IsShutDown() ? nullptr : EventsWeak.Get();
		if (Hub != nullptr)
		{
			Hub->InvokeSessionRestored(bRestored);
		}
		if (OnComplete)
		{
			OnComplete(bRestored);
		}
	};

	FFlockStoredTokens Stored;
	if (!SessionRef->LoadPersisted(Stored) || Stored.AccessToken.IsEmpty())
	{
		Finish(false);
		return;
	}

	FString SetError;
	if (!SessionRef->SetTokens(Stored.AccessToken, Stored.RefreshToken, SetError))
	{
		Log->LogWarning(FString::Printf(TEXT("%s -> stored tokens unusable, clearing them: %s"), *LoggedContext, *SetError));
		SessionRef->ClearTokens();
		Finish(false);
		return;
	}

	// Carry the original login method forward, so a restored session reports how the player first signed in.
	SessionRef->SetAuthMethod(Stored.AuthMethod.IsSet() ? Stored.AuthMethod.GetValue() : EFlockAuthMethod::SessionRestore);

	TFunction<void()> CompleteRestored = [SessionRef, EventsWeak, Log, Finish, LoggedContext]()
	{
		Log->LogInfo(FString::Printf(TEXT("%s -> restored PlayerId: %s"), *LoggedContext, *SessionRef->GetPlayerId()));
		if (UFlockEvents* Hub = EventsWeak.Get())
		{
			FFlockAuthInfo Info;
			Info.PlayerId = SessionRef->GetPlayerId();
			Info.Method = EFlockAuthMethod::SessionRestore;
			Hub->InvokeAuthenticated(Info);
		}
		Finish(true);
	};

	if (SessionRef->IsTokenExpired())
	{
		const int32 RestoredSignIn = SessionRef->GetSignInNumber();
		SessionRef->RefreshAccessToken([SessionRef, Log, LoggedContext, RestoredSignIn, Finish, CompleteRestored](bool bRefreshed)
		{
			// A refresh the server refused cleared the sign-in, and another sign-in meanwhile replaced it.
			if (SessionRef->GetSignInNumber() != RestoredSignIn || !SessionRef->IsAuthenticated())
			{
				Finish(false);
				return;
			}
			// Any other failure keeps it: a launch with no network, or a wrong API key, does not sign the player out, and the
			// next call refreshes the token again.
			if (!bRefreshed)
			{
				Log->LogWarning(FString::Printf(TEXT("%s -> the token could not be refreshed, for the reason logged before this; the "
					"sign-in is kept and the next call refreshes it"), *LoggedContext));
			}
			CompleteRestored();
		});
		return;
	}

	CompleteRestored();
}

void FFlockAuthProvider::Logout()
{
	const bool bWasAuthenticated = Session->IsAuthenticated();
	Session->ClearTokens();
	if (bWasAuthenticated)
	{
		if (UFlockEvents* Hub = Events.Get())
		{
			Hub->InvokeLoggedOut();
		}
	}
}

void FFlockAuthProvider::RefreshToken(TFunction<void(bool)> OnComplete)
{
	Session->RefreshAccessToken(MoveTemp(OnComplete));
}

// ── Account ──

FFlockRequestHandle FFlockAuthProvider::ForgotPassword(const FString& Email,
	TFunction<void(TFlockResult<FFlockAuthActionResponse>)> OnComplete)
{
	if (!RequireNotEmpty<FFlockAuthActionResponse>(Email, TEXT("Email"), OnComplete))
	{
		return FFlockRequestHandle();
	}
	FFlockPlayerPasswordForgotRequest Request;
	Request.Email = Email;
	// The email in the body names the account; no token acts here.
	return PostAccount<FFlockPlayerPasswordForgotRequest, FFlockAuthActionResponse>(
		Request, FlockEndpoints::PlayerPasswordForgot, TEXT("Password forgot"), /*bActsForThePlayer*/ false, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::ResetPassword(const FString& Email, const FString& Code,
	const FString& NewPassword, TFunction<void(TFlockResult<FFlockAuthActionResponse>)> OnComplete)
{
	// Not gated on sign-in: a player who forgot their password is usually signed out, and the route takes no token.
	if (!RequireNotEmpty<FFlockAuthActionResponse>(Email, TEXT("Email"), OnComplete)
		|| !RequireNotEmpty<FFlockAuthActionResponse>(Code, TEXT("Code"), OnComplete)
		|| !RequireNotEmpty<FFlockAuthActionResponse>(NewPassword, TEXT("NewPassword"), OnComplete))
	{
		return FFlockRequestHandle();
	}
	FFlockPlayerPasswordResetRequest Request;
	Request.Email = Email;
	Request.Code = Code;
	Request.NewPassword = NewPassword;
	// The email and code in the body name the account (the route takes no token), so a retry resets the same one.
	return PostAccount<FFlockPlayerPasswordResetRequest, FFlockAuthActionResponse>(
		Request, FlockEndpoints::PlayerPasswordReset, TEXT("Password reset"), /*bActsForThePlayer*/ false, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::SendEmailVerification(TFunction<void(TFlockResult<FFlockAuthActionResponse>)> OnComplete)
{
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = Session;
	const FString Url = AuthUrl(FlockEndpoints::PlayerEmailSendVerification);
	return Execute<FFlockAuthActionResponse>(ForTheCurrentSignInOnly<FFlockAuthActionResponse>(
		[ClientRef, SessionRef, Url](TFunction<void(TFlockResult<FFlockAuthActionResponse>)> OnAttempt)
		{
			return ClientRef->PostJsonRaw<FFlockAuthActionResponse>(Url, SessionRef->GetAuthHeaders(), TEXT("{}"), MoveTemp(OnAttempt));
		}),
		MoveTemp(OnComplete), TEXT("Send email verification"), /*bIdempotent*/ false);
}

FFlockRequestHandle FFlockAuthProvider::VerifyEmail(const FString& Code,
	TFunction<void(TFlockResult<FFlockAuthActionResponse>)> OnComplete)
{
	if (!RequireNotEmpty<FFlockAuthActionResponse>(Code, TEXT("Code"), OnComplete))
	{
		return FFlockRequestHandle();
	}
	FFlockPlayerEmailVerifyRequest Request;
	Request.Code = Code;
	return PostAccount<FFlockPlayerEmailVerifyRequest, FFlockAuthActionResponse>(
		Request, FlockEndpoints::PlayerEmailVerify, TEXT("Verify email"), /*bActsForThePlayer*/ true, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::RevokeToken(TFunction<void(TFlockResult<FFlockTokenRevokeResponse>)> OnComplete)
{
	if (!RequireAuthenticated<FFlockTokenRevokeResponse>(OnComplete))
	{
		return FFlockRequestHandle();
	}
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = Session;
	const FString Url = AuthUrl(FlockEndpoints::PlayerTokenRevoke);
	return Execute<FFlockTokenRevokeResponse>(ForTheCurrentSignInOnly<FFlockTokenRevokeResponse>(
		[ClientRef, SessionRef, Url](TFunction<void(TFlockResult<FFlockTokenRevokeResponse>)> OnAttempt)
		{
			return ClientRef->PostJsonRaw<FFlockTokenRevokeResponse>(Url, SessionRef->GetAuthHeaders(), TEXT("{}"), MoveTemp(OnAttempt));
		}),
		[OnComplete](TFlockResult<FFlockTokenRevokeResponse> Result)
		{
			if (Result.bSuccess && !Result.Value.Revoked)
			{
				if (OnComplete)
				{
					OnComplete(TFlockResult<FFlockTokenRevokeResponse>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Auth,
						TEXT("The server did not confirm the sign-in was revoked"), TEXT("Revoke it again; until the server confirms, the sign-in stays usable on the server until it expires."))));
				}
				return;
			}
			if (OnComplete)
			{
				OnComplete(Result);
			}
		},
		TEXT("Token revoke"), /*bIdempotent*/ false);
}

FFlockRequestHandle FFlockAuthProvider::IsNameAvailable(const FString& Name,
	TFunction<void(TFlockResult<FFlockNameAvailableResponse>)> OnComplete)
{
	if (!RequireNotEmpty<FFlockNameAvailableResponse>(Name, TEXT("Name"), OnComplete))
	{
		return FFlockRequestHandle();
	}
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = Session;
	const FString Url = AuthUrl(FlockEndpoints::PlayerNameAvailable(Name));
	return Execute<FFlockNameAvailableResponse>(
		[ClientRef, SessionRef, Url](TFunction<void(TFlockResult<FFlockNameAvailableResponse>)> OnAttempt)
		{
			return ClientRef->GetRaw<FFlockNameAvailableResponse>(Url, SessionRef->GetAuthHeaders(), MoveTemp(OnAttempt));
		},
		MoveTemp(OnComplete), TEXT("Name availability"));
}

// ── Account linking ──

void FFlockAuthProvider::AdoptAccounts(FFlockPlayerAccountsResponse& Response)
{
	for (FFlockPlayerLinkedAccount& Account : Response.Accounts)
	{
		Account.ProviderType = FFlockCredentialProviders::Parse(Account.Provider);
	}
}

FFlockRequestHandle FFlockAuthProvider::GetLinkedAccounts(
	TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnComplete)
{
	if (!RequireAuthenticated<FFlockPlayerAccountsResponse>(OnComplete))
	{
		return FFlockRequestHandle();
	}
	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = Session;
	const FString Url = AuthUrl(FlockEndpoints::PlayerAccounts);
	return Execute<FFlockPlayerAccountsResponse>(ForTheCurrentSignInOnly<FFlockPlayerAccountsResponse>(
		[ClientRef, SessionRef, Url](TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnAttempt)
		{
			// Raw (non-enveloped): the player auth routes return the model at the root.
			return ClientRef->GetRaw<FFlockPlayerAccountsResponse>(Url, SessionRef->GetAuthHeaders(), MoveTemp(OnAttempt));
		}),
		[OnComplete](TFlockResult<FFlockPlayerAccountsResponse> Result)
		{
			if (Result.bSuccess)
			{
				AdoptAccounts(Result.Value);
			}
			if (OnComplete)
			{
				OnComplete(Result);
			}
		},
		TEXT("List linked accounts"));
}

FFlockRequestHandle FFlockAuthProvider::LinkEmail(const FString& Email, const FString& Password,
	TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnComplete)
{
	if (!RequireAuthenticated<FFlockPlayerAccountsResponse>(OnComplete)
		|| !RequireNotEmpty<FFlockPlayerAccountsResponse>(Email, TEXT("Email"), OnComplete)
		|| !RequireNotEmpty<FFlockPlayerAccountsResponse>(Password, TEXT("Password"), OnComplete))
	{
		return FFlockRequestHandle();
	}
	FFlockPlayerLinkEmailRequest Request;
	Request.Email = Email;
	Request.Password = Password;
	return Link(Request, FlockEndpoints::PlayerLinkEmail, EFlockCredentialProvider::Email,
		TEXT("Link email"), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LinkDevice(const FString& DeviceId,
	TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnComplete)
{
	if (!RequireAuthenticated<FFlockPlayerAccountsResponse>(OnComplete))
	{
		return FFlockRequestHandle();
	}
	FFlockPlayerLinkDeviceRequest Request;
	Request.DeviceType = FPlatformProperties::IniPlatformName();
	Request.DeviceId = DeviceIdOrThisDevice(DeviceId);
	return Link(Request, FlockEndpoints::PlayerLinkDevice, EFlockCredentialProvider::DeviceId,
		TEXT("Link device"), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LinkGoogle(const FString& IdToken,
	TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnComplete)
{
	return LinkOAuth(EFlockCredentialProvider::Google, IdToken, TEXT("IdToken"), TEXT("Link Google"), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LinkApple(const FString& IdentityToken,
	TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnComplete)
{
	return LinkOAuth(EFlockCredentialProvider::Apple, IdentityToken, TEXT("IdentityToken"), TEXT("Link Apple"), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LinkSteam(const FString& SessionTicket,
	TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnComplete)
{
	return LinkOAuth(EFlockCredentialProvider::Steam, SessionTicket, TEXT("SessionTicket"), TEXT("Link Steam"), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LinkFacebook(const FString& FacebookToken,
	TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnComplete)
{
	return LinkOAuth(EFlockCredentialProvider::Facebook, FacebookToken, TEXT("FacebookToken"), TEXT("Link Facebook"), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LinkDiscord(const FString& DiscordToken,
	TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnComplete)
{
	return LinkOAuth(EFlockCredentialProvider::Discord, DiscordToken, TEXT("DiscordToken"), TEXT("Link Discord"), MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::LinkOAuth(EFlockCredentialProvider Provider, const FString& Token,
	const FString& TokenArgName, const FString& Context,
	TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnComplete)
{
	if (!RequireAuthenticated<FFlockPlayerAccountsResponse>(OnComplete)
		|| !RequireNotEmpty<FFlockPlayerAccountsResponse>(Token, TokenArgName, OnComplete))
	{
		return FFlockRequestHandle();
	}
	const FString Wire = FFlockCredentialProviders::ToWire(Provider);
	if (Wire.IsEmpty())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockPlayerAccountsResponse>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
				TEXT("Unknown is not a credential provider the SDK can send"), TEXT("Pass one of the other EFlockCredentialProvider values, such as Google or Steam."))));
		}
		return FFlockRequestHandle();
	}
	FFlockPlayerLinkOAuthRequest Request;
	Request.Token = Token;
	return Link(Request, FlockEndpoints::PlayerLinkOAuth(Wire), Provider, Context, MoveTemp(OnComplete));
}

FFlockRequestHandle FFlockAuthProvider::Unlink(EFlockCredentialProvider Provider,
	TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnComplete)
{
	if (!RequireAuthenticated<FFlockPlayerAccountsResponse>(OnComplete))
	{
		return FFlockRequestHandle();
	}
	const FString Wire = FFlockCredentialProviders::ToWire(Provider);
	if (Wire.IsEmpty())
	{
		if (OnComplete)
		{
			OnComplete(TFlockResult<FFlockPlayerAccountsResponse>::Fail(FFlockError::MakeWithFix(EFlockErrorType::Validation,
				TEXT("Unknown is not a credential provider the SDK can send"), TEXT("Pass one of the other EFlockCredentialProvider values, such as Google or Steam."))));
		}
		return FFlockRequestHandle();
	}

	const TSharedRef<FFlockHttpClient> ClientRef = Client;
	const TSharedRef<FFlockAuthSession> SessionRef = Session;
	const TWeakObjectPtr<UFlockEvents> EventsWeak = Events;
	const TSharedRef<IFlockLogger> Log = Logger;
	const FString Context = FString::Printf(TEXT("Unlink %s"), *Wire);
	const FString LoggedContext = DecorateContext(Context);
	const FString Url = AuthUrl(FlockEndpoints::PlayerUnlink(Wire));
	// The route takes no body; an empty object keeps it a well-formed JSON POST.
	return Execute<FFlockPlayerAccountsResponse>(ForTheCurrentSignInOnly<FFlockPlayerAccountsResponse>(
		[ClientRef, SessionRef, Url](TFunction<void(TFlockResult<FFlockPlayerAccountsResponse>)> OnAttempt)
		{
			return ClientRef->PostJsonRaw<FFlockPlayerAccountsResponse>(Url, SessionRef->GetAuthHeaders(), TEXT("{}"), MoveTemp(OnAttempt));
		}),
		[SessionRef, EventsWeak, Log, LoggedContext, Provider, OnComplete](TFlockResult<FFlockPlayerAccountsResponse> Result)
		{
			if (Result.bSuccess)
			{
				AdoptAccounts(Result.Value);
				Log->LogInfo(FString::Printf(TEXT("%s from player: %s"), *LoggedContext, *SessionRef->GetPlayerId()));
				// Answered after Flock shut down: the next initialization's listeners did not ask.
				if (UFlockEvents* Hub = SessionRef->IsShutDown() ? nullptr : EventsWeak.Get())
				{
					Hub->InvokeAccountUnlinked(Provider);
				}
			}
			if (OnComplete)
			{
				OnComplete(Result);
			}
		},
		Context, /*bIdempotent*/ false);
}
