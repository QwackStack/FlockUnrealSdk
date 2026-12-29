// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

#include "ProtokitePlaytestRecordingUploads.h"

#include "FlockLogger.h"
#include "ProtokitePlaytestRecordingUpload.h"
#include "ProtokiteClient.h"

namespace
{
	const FString GameVersionHeader = TEXT("X-Game-Version-ID");
	const TCHAR* const NoLongerAllowed = TEXT("The player's answer no longer allows this recording to be sent.");
}

FProtokitePlaytestRecordingUploads::FProtokitePlaytestRecordingUploads(const TSharedRef<FProtokiteClient>& InClient,
	const TSharedRef<IFlockFileUploader>& InUploader, const TSharedRef<IFlockLogger>& InLogger)
	: Client(InClient)
	, Uploader(InUploader)
	, Logger(InLogger)
{
}

TMap<FString, FString> FProtokitePlaytestRecordingUploads::MakeUploadHeaders(const TMap<FString, FString>& LaunchHeaders,
	const FString& SessionGameVersionId)
{
	TMap<FString, FString> Headers = LaunchHeaders;
	if (!SessionGameVersionId.IsEmpty())
	{
		// The key stays this launch's -- a saved session never holds one -- while the version becomes the session's.
		Headers.Add(GameVersionHeader, SessionGameVersionId);
	}
	return Headers;
}

void FProtokitePlaytestRecordingUploads::UploadOne(const TSharedRef<FProtokitePlaytestRecordingRun>& Run,
	const FProtokitePlaytestRecordingSession& Session, const TMap<FString, FString>& LaunchHeaders,
	TFunction<void(FProtokitePlaytestRecordingUploadOutcome)> OnDone, TFunction<bool()> MayBeSent)
{
	FProtokitePlaytestRecordingUploadOutcome Refused;

	if (Session.IsEmpty() || Session.ProtokiteApiUrl.IsEmpty())
	{
		// No session means nowhere to upload to. The launch pass deletes such a recording; nothing to do here.
		Refused.Error = TEXT("The recording names no Protokite session to upload to.");
		OnDone(Refused);
		return;
	}

	AskForLinkAndSend(Run, Session, MakeUploadHeaders(LaunchHeaders, Session.FlockGameVersionId), 0, MoveTemp(OnDone),
		MoveTemp(MayBeSent));
}

namespace
{
	/**
	 * Whether a second try with a fresh link can mend what went wrong: a link that expired (a 403 not about the signature), a
	 * storage that had a moment (408, 429, 5xx), or no answer while the file is still there to send. A refusal of the request
	 * itself, a content type the link was not signed for, or a file gone, a second link meets the same way.
	 */
	bool AFreshLinkCouldHelp(const FFlockFileUploadOutcome& Sent, const FString& VideoFilePath)
	{
		if (Sent.Result == EFlockHttpResult::Success)
		{
			if (Sent.StatusCode == 403)
			{
				return !Sent.ErrorDetail.Contains(TEXT("SignatureDoesNotMatch"), ESearchCase::CaseSensitive);
			}
			return Sent.StatusCode == 408 || Sent.StatusCode == 429 || Sent.StatusCode >= 500;
		}
		return Sent.Result != EFlockHttpResult::Cancelled && IFileManager::Get().FileExists(*VideoFilePath);
	}
}

void FProtokitePlaytestRecordingUploads::AskForLinkAndSend(const TSharedRef<FProtokitePlaytestRecordingRun>& Run,
	const FProtokitePlaytestRecordingSession& Session, const TMap<FString, FString>& UploadHeaders, int32 AttemptsSoFar,
	TFunction<void(FProtokitePlaytestRecordingUploadOutcome)> OnDone, TFunction<bool()> MayBeSent)
{
	const FString VideoFilePath = Run->GetVideoFilePath();
	const int32 Attempt = AttemptsSoFar + 1;

	// Held by value so the run outlives the whole chain: nothing may delete a file that is being read off disk, and the
	// lock is what says this launch owns it. Never captures this -- the subsystem can go away mid-upload.
	TWeakPtr<FProtokitePlaytestRecordingUploads> WeakSelf = AsShared();

	Client->RequestRecordingUploadLink(Session.ProtokiteApiUrl, UploadHeaders, Session.ProtokiteSessionId,
		ProtokitePlaytestRecordingContentTypes::WebM,
		[WeakSelf, Run, Session, UploadHeaders, Attempt, VideoFilePath, OnDone, MayBeSent]
		(TFlockResult<FProtokitePlaytestRecordingUploadLink> Link)
		{
			const TSharedPtr<FProtokitePlaytestRecordingUploads> Self = WeakSelf.Pin();
			if (!Self.IsValid())
			{
				return;
			}

			FProtokitePlaytestRecordingUploadOutcome Outcome;
			Outcome.LinkRequests = Attempt;

			// The player may have answered while the link was on its way, or before it was asked for.
			if (MayBeSent && !MayBeSent())
			{
				Outcome.Error = NoLongerAllowed;
				OnDone(Outcome);
				return;
			}

			if (!Link.IsSuccess())
			{
				Outcome.Error = FString::Printf(TEXT("Protokite gave nowhere to upload the recording to: %s"),
					*Link.Error.ToDisplayText());
				Self->Logger->LogDebug(Outcome.Error);
				OnDone(Outcome);
				return;
			}

			Self->Uploader->UploadFile(Link.Value.UploadUrl, VideoFilePath, ProtokitePlaytestRecordingContentTypes::WebM,
				Self->UploadTimeoutSeconds, nullptr,
				[WeakSelf, Run, Session, UploadHeaders, Attempt, VideoFilePath, OnDone, MayBeSent](FFlockFileUploadOutcome Sent)
				{
					const TSharedPtr<FProtokitePlaytestRecordingUploads> SelfAgain = WeakSelf.Pin();
					if (!SelfAgain.IsValid())
					{
						return;
					}

					FProtokitePlaytestRecordingUploadOutcome Outcome;
					Outcome.LinkRequests = Attempt;

					// Only the PUT's own 2xx says the bytes arrived; the link said only where to put them.
					if (Sent.IsUploaded())
					{
						Outcome.bUploaded = true;
						Outcome.BytesSent = Sent.BytesSent;

						TArray<FString> FilesLeft;
						Outcome.bRecordingDeleted = Run->DeleteEverything(FilesLeft);
						if (!Outcome.bRecordingDeleted)
						{
							// Uploaded but still on disk: a later launch finds it with no session left to send it to,
							// and deletes it then. Nothing is uploaded twice, because the run is gone from the waiting
							// list either way.
							SelfAgain->Logger->LogDebug(FString::Printf(
								TEXT("The recording was uploaded but %d of its files could not be deleted yet."), FilesLeft.Num()));
						}
						SelfAgain->Logger->LogInfo(FString::Printf(
							TEXT("Playtest recording uploaded for Protokite session %s (%lld bytes)."),
							*Session.ProtokiteSessionId, Sent.BytesSent));
						OnDone(Outcome);
						return;
					}

					Outcome.Error = Sent.ErrorDetail.IsEmpty()
						? FString::Printf(TEXT("The upload failed with status %d."), Sent.StatusCode)
						: FString::Printf(TEXT("The upload failed with status %d: %s"), Sent.StatusCode, *Sent.ErrorDetail);

					if (Attempt < MaxAttempts && AFreshLinkCouldHelp(Sent, VideoFilePath))
					{
						// A link lives only a few minutes and this one has now been spent, so the retry asks for
						// another rather than sending to the same address again.
						SelfAgain->Logger->LogDebug(FString::Printf(
							TEXT("%s Asking for a fresh link and trying once more."), *Outcome.Error));
						SelfAgain->AskForLinkAndSend(Run, Session, UploadHeaders, Attempt, OnDone, MayBeSent);
						return;
					}

					// Kept on disk on purpose: a later launch pushes it.
					SelfAgain->Logger->LogDebug(FString::Printf(
						TEXT("%s The recording is kept for a later launch to upload."), *Outcome.Error));
					OnDone(Outcome);
				});
		}, MayBeSent);
}

void FProtokitePlaytestRecordingUploads::UploadEveryOneWaiting(const FString& RecordingsFolder,
	const TMap<FString, FString>& LaunchHeaders, TFunction<void(int32, int32)> OnDone,
	TFunction<void(const FString&)> OnEachStarted,
	TFunction<void(const FString&, const FProtokitePlaytestRecordingUploadOutcome&)> OnEachFinished, TFunction<bool()> MayBeSent)
{
	const TArray<FProtokitePlaytestRecordingWaitingToUpload> Waiting =
		FProtokitePlaytestRecordingsFolder::FindRecordingsWaitingToUpload(RecordingsFolder);

	// Shared counters rather than captured locals: the steps run one after another through completions.
	const TSharedRef<int32> Uploaded = MakeShared<int32>(0);
	const TSharedRef<int32> Left = MakeShared<int32>(0);
	const TSharedRef<int32> Next = MakeShared<int32>(0);
	const TSharedRef<TArray<FProtokitePlaytestRecordingWaitingToUpload>> ToUpload =
		MakeShared<TArray<FProtokitePlaytestRecordingWaitingToUpload>>(Waiting);

	TWeakPtr<FProtokitePlaytestRecordingUploads> WeakSelf = AsShared();

	// Declared first so it can hand itself to the next step: one at a time, never all at once. It holds itself weakly, and
	// each upload's completion holds it strongly, so it is freed with the last completion rather than never.
	const TSharedRef<TFunction<void()>> UploadNext = MakeShared<TFunction<void()>>();
	const TWeakPtr<TFunction<void()>> WeakUploadNext = UploadNext;
	*UploadNext = [WeakSelf, ToUpload, Uploaded, Left, Next, LaunchHeaders, WeakUploadNext, OnDone, OnEachStarted, OnEachFinished, MayBeSent]()
	{
		const TSharedPtr<FProtokitePlaytestRecordingUploads> Self = WeakSelf.Pin();
		if (!Self.IsValid())
		{
			return;
		}

		while (*Next < ToUpload->Num())
		{
			const FProtokitePlaytestRecordingWaitingToUpload Recording = (*ToUpload)[(*Next)++];
			if (MayBeSent && !MayBeSent())
			{
				++(*Left);
				continue;
			}

			// Taking hold is what says no other launch is uploading this one. One it holds is left alone.
			const TSharedPtr<FProtokitePlaytestRecordingRun> Run = FProtokitePlaytestRecordingRun::ClaimEnded(Recording.RunFolder);
			if (!Run.IsValid())
			{
				++(*Left);
				continue;
			}

			// Whoever is running this step holds it, so it pins; the completion then keeps it for the next one.
			const TSharedPtr<TFunction<void()>> ThisStep = WeakUploadNext.Pin();
			if (!ThisStep.IsValid())
			{
				return;
			}
			if (OnEachStarted)
			{
				OnEachStarted(Recording.Session.ProtokiteSessionId);
			}
			Self->UploadOne(Run.ToSharedRef(), Recording.Session, LaunchHeaders,
				[Uploaded, Left, ThisStep, OnEachFinished, SessionId = Recording.Session.ProtokiteSessionId](FProtokitePlaytestRecordingUploadOutcome Outcome)
				{
					if (OnEachFinished)
					{
						OnEachFinished(SessionId, Outcome);
					}
					if (Outcome.bUploaded)
					{
						++(*Uploaded);
					}
					else
					{
						++(*Left);
					}
					(*ThisStep)();
				}, MayBeSent);
			return;
		}

		OnDone(*Uploaded, *Left);
	};

	(*UploadNext)();
}
