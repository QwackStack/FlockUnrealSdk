// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Auth/FlockAuthSession.h"
#include "Auth/FlockJwt.h"
#include "FlockEvents.h"
#include "FlockLogger.h"
#include "Http/FlockHttpClient.h"
#include "Misc/Base64.h"
#include "Tests/Support/FlockEventTestListener.h"
#include "Tests/Support/FlockFakeTransport.h"
#include "Tests/Support/FlockMemoryTokenStore.h"
#include "Tests/Support/FlockRecordingLogger.h"

namespace FlockRenewalTestHelpers
{
	FString Token(const FString& PlayerId, int64 ExpiresInSeconds = 3600)
	{
		FString Encoded = FBase64::Encode(FString::Printf(TEXT("{\"sub\":\"%s\",\"exp\":%lld}"), *PlayerId,
			FDateTime::UtcNow().ToUnixTimestamp() + ExpiresInSeconds));
		Encoded.ReplaceInline(TEXT("+"), TEXT("-"));
		Encoded.ReplaceInline(TEXT("/"), TEXT("_"));
		Encoded.ReplaceInline(TEXT("="), TEXT(""));
		return FString::Printf(TEXT("h.%s.s"), *Encoded);
	}

	FFlockHttpResponse Renewed(const FString& PlayerId, const FString& RefreshToken)
	{
		return FFlockFakeTransport::Ok(FString::Printf(TEXT("{\"player_id\":\"%s\",\"access_token\":\"%s\",\"refresh_token\":\"%s\"}"),
			*PlayerId, *Token(PlayerId, 7200), *RefreshToken));
	}

	/** One copy of the game, on a saved sign-in it can share with another copy. */
	struct FCopyOfTheGame
	{
		TSharedRef<FFlockFakeTransport> Fake = MakeShared<FFlockFakeTransport>();
		TSharedRef<FFlockRecordingLogger> Log = MakeShared<FFlockRecordingLogger>();
		TSharedRef<FFlockAuthSession> Session;
		UFlockEvents* Events = NewObject<UFlockEvents>();
		UFlockEventTestListener* Listener = NewObject<UFlockEventTestListener>();

		explicit FCopyOfTheGame(const TSharedRef<FFlockMemoryTokenStore>& Saved)
			: Session(MakeShared<FFlockAuthSession>(MakeShared<FFlockHttpClient>(Fake, MakeShared<FFlockNullLogger>()), Saved,
				Log, TEXT("http://x/v1"), TMap<FString, FString>()))
		{
			Events->OnTokenRefreshed.AddDynamic(Listener, &UFlockEventTestListener::HandleTokenRefreshed);
			Events->OnAuthExpired.AddDynamic(Listener, &UFlockEventTestListener::HandleAuthExpired);
			Session->SetEvents(Events);
		}

		void SignIn(const FString& PlayerId, const FString& RefreshToken)
		{
			FString Error;
			Session->SetTokens(Token(PlayerId), RefreshToken, Error);
		}

		bool Renew()
		{
			bool bRenewed = false;
			Session->RefreshAccessToken([&bRenewed](bool bOk) { bRenewed = bOk; });
			return bRenewed;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockRenewalSavedSignInTest, "Flock.Auth.Renewal.AnotherPlayersSavedSignInIsLeftAlone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockRenewalSavedSignInTest::RunTest(const FString& Parameters)
{
	using namespace FlockRenewalTestHelpers;

	// Refused: the first copy's player signs out there, and the second copy's saved sign-in stays.
	{
		const TSharedRef<FFlockMemoryTokenStore> Saved = MakeShared<FFlockMemoryTokenStore>();
		FCopyOfTheGame First(Saved);
		FCopyOfTheGame Second(Saved);
		First.SignIn(TEXT("p-1"), TEXT("r-1"));
		Second.SignIn(TEXT("p-2"), TEXT("r-2"));
		First.Fake->On(TEXT("token/refresh"), FFlockFakeTransport::Status(401, TEXT("")));
		TestFalse(TEXT("refused"), First.Renew());
		TestFalse(TEXT("the first copy is signed out"), First.Session->IsAuthenticated());
		TestEqual(TEXT("and says so"), First.Listener->AuthExpiredCount, 1);
		TestTrue(TEXT("a sign-in is still saved"), Saved->bHasTokens);
		TestEqual(TEXT("the second player's"), Saved->Stored.RefreshToken, FString(TEXT("r-2")));
	}
	// Renewed: the first copy carries on, and the second copy's saved sign-in stays.
	{
		const TSharedRef<FFlockMemoryTokenStore> Saved = MakeShared<FFlockMemoryTokenStore>();
		FCopyOfTheGame First(Saved);
		FCopyOfTheGame Second(Saved);
		First.SignIn(TEXT("p-1"), TEXT("r-1"));
		Second.SignIn(TEXT("p-2"), TEXT("r-2"));
		First.Fake->On(TEXT("token/refresh"), Renewed(TEXT("p-1"), TEXT("r-1b")));
		TestTrue(TEXT("renewed"), First.Renew());
		TestEqual(TEXT("the first copy holds its new pair"), First.Session->GetRefreshTokenValue(), FString(TEXT("r-1b")));
		TestEqual(TEXT("the second player's sign-in is the saved one"), Saved->Stored.RefreshToken, FString(TEXT("r-2")));
	}
	// Counter-cases: its own saved sign-in is replaced by a renewal and deleted by a refusal, and one missing is saved again.
	{
		const TSharedRef<FFlockMemoryTokenStore> Saved = MakeShared<FFlockMemoryTokenStore>();
		FCopyOfTheGame Only(Saved);
		Only.SignIn(TEXT("p-1"), TEXT("r-1"));
		Only.Fake->On(TEXT("token/refresh"), Renewed(TEXT("p-1"), TEXT("r-1b")));
		TestTrue(TEXT("own: renewed"), Only.Renew());
		TestEqual(TEXT("own: the new pair is saved"), Saved->Stored.RefreshToken, FString(TEXT("r-1b")));
		Saved->Clear();
		TestTrue(TEXT("none saved: renewed"), Only.Renew());
		TestTrue(TEXT("none saved: the new pair is saved"), Saved->bHasTokens);
		Only.Fake->On(TEXT("token/refresh"), FFlockFakeTransport::Status(401, TEXT("")));
		TestFalse(TEXT("own: refused"), Only.Renew());
		TestFalse(TEXT("own: the saved sign-in is deleted"), Saved->bHasTokens);
	}
	// Counter-case: a new sign-in replaces whoever is saved, and a sign-out the player asked for deletes it.
	{
		const TSharedRef<FFlockMemoryTokenStore> Saved = MakeShared<FFlockMemoryTokenStore>();
		FCopyOfTheGame First(Saved);
		FCopyOfTheGame Second(Saved);
		Second.SignIn(TEXT("p-2"), TEXT("r-2"));
		First.SignIn(TEXT("p-1"), TEXT("r-1"));
		TestEqual(TEXT("a new sign-in is saved over another player's"), Saved->Stored.RefreshToken, FString(TEXT("r-1")));
		Second.Session->ClearTokens();
		TestFalse(TEXT("a sign-out deletes what is saved"), Saved->bHasTokens);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlockRenewalPlayerTest, "Flock.Auth.Renewal.AnAnswerForAnotherPlayer_OrWithNoToken_IsNotUsed",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlockRenewalPlayerTest::RunTest(const FString& Parameters)
{
	using namespace FlockRenewalTestHelpers;
	const TPair<const TCHAR*, FFlockHttpResponse> Answers[] =
	{
		{ TEXT("another player's"), Renewed(TEXT("p-9"), TEXT("r-9")) },
		{ TEXT("an empty object"), FFlockFakeTransport::Ok(TEXT("{}")) },
		{ TEXT("an empty token"), FFlockFakeTransport::Ok(TEXT("{\"player_id\":\"p-1\",\"access_token\":\"\"}")) },
		{ TEXT("a token that cannot be read"), FFlockFakeTransport::Ok(TEXT("{\"player_id\":\"p-1\",\"access_token\":\"not-a-token\",\"refresh_token\":\"r-9\"}")) },
	};
	for (const TPair<const TCHAR*, FFlockHttpResponse>& Answer : Answers)
	{
		const TSharedRef<FFlockMemoryTokenStore> Saved = MakeShared<FFlockMemoryTokenStore>();
		FCopyOfTheGame Copy(Saved);
		Copy.SignIn(TEXT("p-1"), TEXT("r-1"));
		Copy.Fake->On(TEXT("token/refresh"), Answer.Value);
		TestFalse(FString::Printf(TEXT("%s: not renewed"), Answer.Key), Copy.Renew());
		TestEqual(FString::Printf(TEXT("%s: the player stays"), Answer.Key), Copy.Session->GetPlayerId(), FString(TEXT("p-1")));
		TestEqual(FString::Printf(TEXT("%s: with their refresh token"), Answer.Key), Copy.Session->GetRefreshTokenValue(), FString(TEXT("r-1")));
		TestEqual(FString::Printf(TEXT("%s: and their saved sign-in"), Answer.Key), Saved->Stored.RefreshToken, FString(TEXT("r-1")));
		TestEqual(FString::Printf(TEXT("%s: nothing is raised"), Answer.Key), Copy.Listener->AuthExpiredCount + Copy.Listener->TokenRefreshedCount, 0);
		if (TestEqual(FString::Printf(TEXT("%s: one error is logged"), Answer.Key), Copy.Log->Errors.Num(), 1))
		{
			TestTrue(FString::Printf(TEXT("%s: with what to check"), Answer.Key), Copy.Log->Errors[0].Contains(TEXT("a proxy")));
		}
		// The next renewal, answered properly, goes through.
		Copy.Fake->On(TEXT("token/refresh"), Renewed(TEXT("p-1"), TEXT("r-1b")));
		TestTrue(FString::Printf(TEXT("%s: the next one renews"), Answer.Key), Copy.Renew());
	}

	// Answered after a shut-down: none of them replaces the saved sign-in.
	for (const TPair<const TCHAR*, FFlockHttpResponse>& Answer : Answers)
	{
		const TSharedRef<FFlockMemoryTokenStore> Saved = MakeShared<FFlockMemoryTokenStore>();
		FCopyOfTheGame Copy(Saved);
		Copy.SignIn(TEXT("p-1"), TEXT("r-1"));
		Copy.Fake->bDeferred = true;
		Copy.Fake->On(TEXT("token/refresh"), Answer.Value);
		Copy.Renew();
		Copy.Session->EndSignInForShutdown();
		Copy.Fake->FlushPending();
		TestEqual(FString::Printf(TEXT("%s, after a shut-down: the saved sign-in stays the player's"), Answer.Key), Saved->Stored.RefreshToken, FString(TEXT("r-1")));
	}
	return true;
}

#endif // WITH_AUTOMATION_TESTS
