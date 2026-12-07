// Copyright (c) 2026 Alexander Penkin. MIT License.

// Tests for audio.list_active_sounds, plus the world resolution of the runtime play/mix verbs
// (audio.play_sound_at_location and siblings) whose sounds it lists.
//
// HOST SPLIT. The suite runs with -nosound, where no audio device manager exists
// (FAudioDeviceManager::GetOrCreate refuses when FApp::CanEverRenderAudio() is false), so nothing
// can play. Two tests cover the two halves:
//   - RowDescribesTheActiveSoundItWasGiven drives the row builder with a hand-made FActiveSound and
//     runs everywhere.
//   - FireAndForgetSoundIsListedOrDeviceAbsenceIsAnError pins BOTH directions through the handler:
//     no device must be the AUDIO_DEVICE_UNAVAILABLE error (never an empty list), and with a device
//     a PlaySoundAtLocation sound - which creates no UAudioComponent - must appear as a row. The
//     second half emits the skip marker on an audio-disabled host.
//   - FrozenPlaybackRowOmitsStartWorldTime drives the row builder with playback not advancing (a
//     non-realtime editor world): the start time would read "now" on every call, so it is omitted.
//   - PlayAndMixVerbsResolveTheirWorld pins the `world` parameter of the runtime verbs: an unknown
//     value and a named world that does not exist are errors before any asset lookup, and a play with
//     no PIE running echoes the editor world it landed in.

#include "Misc/AutomationTest.h"
#include "Dom/JsonObject.h"
#include "Tests/TestUtils.h"
#include "Tests/TestSkipReporting.h"
#include "UObject/StrongObjectPtr.h"

#include "Handlers/Audio/AudioActiveSoundSnapshot.h"
#include "Handlers/ErrorCodes.h"

#include "ActiveSound.h"
#include "AudioDevice.h"
#include "AudioDeviceManager.h"
#include "AudioThread.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/App.h"
#include "Misc/EngineVersionComparison.h"
#include "Sound/SoundWave.h"
#include "Sound/SoundWaveProcedural.h"

namespace TestAudioListActiveSoundsHelpers
{
    const TCHAR* const MethodName = TEXT("audio.list_active_sounds");

    TSharedPtr<FJsonObject> FindRowBySoundPath(const TSharedPtr<FJsonObject>& Result, const FString& SoundPath)
    {
        const TArray<TSharedPtr<FJsonValue>>* Sounds = nullptr;
        if (!Result.IsValid() || !Result->TryGetArrayField(TEXT("sounds"), Sounds))
        {
            return nullptr;
        }
        for (const TSharedPtr<FJsonValue>& Value : *Sounds)
        {
            const TSharedPtr<FJsonObject> Row = Value.IsValid() ? Value->AsObject() : nullptr;
            FString Path;
            if (Row.IsValid() && Row->TryGetStringField(TEXT("soundPath"), Path) && Path == SoundPath)
            {
                return Row;
            }
        }
        return nullptr;
    }

    // StopSoundsUsingResource matches by wave instance, which a sound has not grown before the
    // device's next update, so stop by FActiveSound::GetSound on the audio thread and fence.
    void StopSoundsPlaying(FAudioDevice* Device, const USoundBase* Sound)
    {
        FAudioThread::RunCommandOnAudioThread([Device, Sound]()
        {
            for (FActiveSound* ActiveSound : Device->GetActiveSounds())
            {
                if (ActiveSound && ActiveSound->GetSound() == Sound)
                {
                    Device->AddSoundToStop(ActiveSound);
                }
            }
        });
        FAudioCommandFence Fence;
        Fence.BeginFence();
        Fence.Wait();
    }
}

// =========================================================================
// A. The row reports the FActiveSound it was handed, and `virtualized` is the caller's container,
//    not a constant: the same sound flips with it, and only the live row carries a start time.
// =========================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioListActiveSoundsRowDescribesTest,
    "PinWright.audio.list_active_sounds.RowDescribesTheActiveSoundItWasGiven",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAudioListActiveSoundsRowDescribesTest::RunTest(const FString& Parameters)
{
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    TStrongObjectPtr<USoundWave> Wave(NewObject<USoundWave>(GetTransientPackage()));
    if (!TestNotNull(TEXT("editor world exists"), World) || !TestTrue(TEXT("fixture wave created"), Wave.IsValid()))
    {
        return false;
    }

    FActiveSound ActiveSound;
    ActiveSound.SetSound(Wave.Get());
    ActiveSound.SetWorld(World);
    ActiveSound.bLocationDefined = true;
    ActiveSound.Transform.SetTranslation(FVector(12.0, -34.0, 56.0));
    ActiveSound.PlaybackTime = 1.25f;
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 7, 0)
    ActiveSound.PlaybackTimeUnscaled = 1.0f;
#endif
    ActiveSound.RequestedStartTime = 0.5f;
    TestEqual(TEXT("precondition: no owning component (the fire-and-forget shape)"),
        ActiveSound.GetAudioComponentID(), static_cast<uint64>(0));

    const TSharedRef<FJsonObject> Live = PwActiveSoundSnapshot::DescribeActiveSound(ActiveSound, 7, false, true);
    TestEqual(TEXT("soundPath is the played asset"), Live->GetStringField(TEXT("soundPath")), Wave->GetPathName());
    TestEqual(TEXT("deviceId echoes the device it was read from"), Live->GetNumberField(TEXT("deviceId")), 7.0);
    TestFalse(TEXT("live row is not virtualized"), Live->GetBoolField(TEXT("virtualized")));
    TestTrue(TEXT("hasLocation follows bLocationDefined"), Live->GetBoolField(TEXT("hasLocation")));
    const TSharedPtr<FJsonObject> Loc = Live->GetObjectField(TEXT("location"));
    TestEqual(TEXT("location.x"), Loc->GetNumberField(TEXT("x")), 12.0);
    TestEqual(TEXT("location.y"), Loc->GetNumberField(TEXT("y")), -34.0);
    TestEqual(TEXT("location.z"), Loc->GetNumberField(TEXT("z")), 56.0);
    TestEqual(TEXT("playbackTimeSeconds"), Live->GetNumberField(TEXT("playbackTimeSeconds")), 1.25);
    TestEqual(TEXT("requestedStartTime"), Live->GetNumberField(TEXT("requestedStartTime")), 0.5);
    TestEqual(TEXT("world is the sound's world"), Live->GetStringField(TEXT("world")), World->GetPathName());
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 7, 0)
    TestEqual(TEXT("startWorldTimeSeconds = world time - unscaled playback (engine WorldTimeWhenPlayed)"),
        Live->GetNumberField(TEXT("startWorldTimeSeconds")), World->GetTimeSeconds() - 1.0, 1e-3);
#else
    TestFalse(TEXT("UE 5.5-5.6 keep no unscaled playback time, so startWorldTimeSeconds is omitted"),
        Live->HasField(TEXT("startWorldTimeSeconds")));
#endif
    TestTrue(TEXT("no owning component reports audioComponentPath as JSON null"),
        Live->HasTypedField<EJson::Null>(TEXT("audioComponentPath")));
    TestTrue(TEXT("no owner reports ownerName as JSON null"),
        Live->HasTypedField<EJson::Null>(TEXT("ownerName")));

    const TSharedRef<FJsonObject> Virtual = PwActiveSoundSnapshot::DescribeActiveSound(ActiveSound, 7, true, true);
    TestTrue(TEXT("the same sound read from the virtual-loop container reports virtualized"),
        Virtual->GetBoolField(TEXT("virtualized")));
    TestFalse(TEXT("a virtualized row omits startWorldTimeSeconds (unscaled time is frozen while virtual)"),
        Virtual->HasField(TEXT("startWorldTimeSeconds")));
    return true;
}

// =========================================================================
// B. Both directions through the handler. No device: an error, not an empty success. A device: a
//    sound started with UGameplayStatics::PlaySoundAtLocation (no UAudioComponent) is listed.
// =========================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioListActiveSoundsFireAndForgetTest,
    "PinWright.audio.list_active_sounds.FireAndForgetSoundIsListedOrDeviceAbsenceIsAnError",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAudioListActiveSoundsFireAndForgetTest::RunTest(const FString& Parameters)
{
    using namespace TestAudioListActiveSoundsHelpers;

    // Independent of the handler's IterateOverAllDevices walk.
    FAudioDeviceManager* Manager = GEngine ? GEngine->GetAudioDeviceManager() : nullptr;
    const bool bHasDevice = Manager && Manager->GetNumActiveAudioDevices() > 0;

    if (!bHasDevice)
    {
        FTestResponseCapture Capture;
        const bool bFound = InvokeHandlerWithCapture(MethodName, MakeShared<FJsonObject>(), Capture);
        TestTrue(TEXT("audio.list_active_sounds is registered"), bFound);
        TestTrue(TEXT("handler responded"), Capture.bWasCalled);
        TestFalse(TEXT("no audio device is an error, never an empty list"), Capture.bSuccess);
        TestEqual(TEXT("error code"), Capture.ErrorCode, FString(ErrorCodes::ERR_AUDIO_DEVICE_UNAVAILABLE));
        bool bCanRender = !FApp::CanEverRenderAudio();
        TestTrue(TEXT("error payload carries canEverRenderAudio"),
            Capture.Result.IsValid() && Capture.Result->TryGetBoolField(TEXT("canEverRenderAudio"), bCanRender));
        TestEqual(TEXT("canEverRenderAudio matches the host"), bCanRender, FApp::CanEverRenderAudio());
        PinWrightTestSkip::SkipAssertions(*this, TEXT("suite-runs-nosound"),
            FString::Printf(TEXT("no audio device (canEverRenderAudio=%s), so the fire-and-forget row ")
                TEXT("half was not measured; run with audio enabled."),
                FApp::CanEverRenderAudio() ? TEXT("true") : TEXT("false")));
        return true;
    }

    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    FAudioDevice* Device = World ? World->GetAudioDeviceRaw() : nullptr;
    if (!TestNotNull(TEXT("editor world exists"), World) || !TestNotNull(TEXT("editor world has an audio device"), Device))
    {
        return false;
    }
    if (!World->bAllowAudioPlayback)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("audio-playback-disallowed"),
            TEXT("the editor world has bAllowAudioPlayback=false, so PlaySoundAtLocation is a no-op here."));
        return true;
    }

    // A fresh USoundWaveProcedural has bLooping=false and Duration=-1, so set bLooping: GetDuration()
    // then reports INDEFINITELY_LOOPING_DURATION, PlaySoundAtLocation skips its audibility cull and the
    // sound cannot finish between the play and the read. No attenuation and no concurrency, so it
    // cannot be virtualized either and the stop below reaches it in the active list.
    TStrongObjectPtr<USoundWaveProcedural> Wave(NewObject<USoundWaveProcedural>(GetTransientPackage()));
    Wave->bLooping = true;
    const FVector Location(321.0, 654.0, 987.0);
    UGameplayStatics::PlaySoundAtLocation(World, Wave.Get(), Location, FRotator::ZeroRotator);

    FTestResponseCapture Capture;
    InvokeHandlerWithCapture(MethodName, MakeShared<FJsonObject>(), Capture);
    StopSoundsPlaying(Device, Wave.Get());

    TestTrue(FString::Printf(TEXT("handler succeeded (errorCode='%s')"), *Capture.ErrorCode), Capture.bSuccess);
    const TSharedPtr<FJsonObject> Row = FindRowBySoundPath(Capture.Result, Wave->GetPathName());
    if (!TestTrue(TEXT("the PlaySoundAtLocation sound is listed although no UAudioComponent exists"), Row.IsValid()))
    {
        return true;
    }
    TestTrue(TEXT("fire-and-forget row has a null audioComponentPath"),
        Row->HasTypedField<EJson::Null>(TEXT("audioComponentPath")));
    TestEqual(TEXT("fire-and-forget row has audioComponentId 0"), Row->GetNumberField(TEXT("audioComponentId")), 0.0);
    TestFalse(TEXT("an unattenuated, unlimited sound is in the active list, not virtualized"),
        Row->GetBoolField(TEXT("virtualized")));
    const TSharedPtr<FJsonObject> Loc = Row->GetObjectField(TEXT("location"));
    TestEqual(TEXT("location.x is the play location"), Loc->GetNumberField(TEXT("x")), Location.X);
    TestEqual(TEXT("location.z is the play location"), Loc->GetNumberField(TEXT("z")), Location.Z);
    bool bAdvancing = true;
    if (TestTrue(TEXT("top level carries playbackTimeAdvancing"),
        Capture.Result->TryGetBoolField(TEXT("playbackTimeAdvancing"), bAdvancing)) && !bAdvancing)
    {
        TestFalse(TEXT("frozen playback omits startWorldTimeSeconds"), Row->HasField(TEXT("startWorldTimeSeconds")));
    }
    return true;
}

// =========================================================================
// C. Playback not advancing (an editor world without realtime audio, or a paused PIE): the engine
//    leaves PlaybackTimeUnscaled where it is, so world time minus it is "now", not a start time.
// =========================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioListActiveSoundsFrozenPlaybackTest,
    "PinWright.audio.list_active_sounds.FrozenPlaybackRowOmitsStartWorldTime",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAudioListActiveSoundsFrozenPlaybackTest::RunTest(const FString& Parameters)
{
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    TStrongObjectPtr<USoundWave> Wave(NewObject<USoundWave>(GetTransientPackage()));
    if (!TestNotNull(TEXT("editor world exists"), World) || !TestTrue(TEXT("fixture wave created"), Wave.IsValid()))
    {
        return false;
    }

    FActiveSound ActiveSound;
    ActiveSound.SetSound(Wave.Get());
    ActiveSound.SetWorld(World);

    const TSharedRef<FJsonObject> Frozen = PwActiveSoundSnapshot::DescribeActiveSound(ActiveSound, 1, false, false);
    TestFalse(TEXT("a live row whose playback is not advancing omits startWorldTimeSeconds"),
        Frozen->HasField(TEXT("startWorldTimeSeconds")));
    TestTrue(TEXT("playbackTimeSeconds is still reported"), Frozen->HasField(TEXT("playbackTimeSeconds")));

    const TSharedRef<FJsonObject> Advancing = PwActiveSoundSnapshot::DescribeActiveSound(ActiveSound, 1, false, true);
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 7, 0)
    TestTrue(TEXT("the same row with playback advancing carries startWorldTimeSeconds"),
        Advancing->HasField(TEXT("startWorldTimeSeconds")));
#else
    TestFalse(TEXT("UE 5.5-5.6 omit startWorldTimeSeconds even while playback advances"),
        Advancing->HasField(TEXT("startWorldTimeSeconds")));
#endif
    return true;
}

// =========================================================================
// D. The runtime play/mix verbs resolve `world` before touching any asset: an unknown value is
//    INVALID_ARGUMENT, 'pie' with no PIE is NO_WORLD, and with no PIE a play lands in, and echoes,
//    the editor world. Before the fix they ignored `world` and always used the editor world.
// =========================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioRuntimeVerbsResolveWorldTest,
    "PinWright.audio.runtime_world.PlayAndMixVerbsResolveTheirWorld",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAudioRuntimeVerbsResolveWorldTest::RunTest(const FString& Parameters)
{
    using namespace TestAudioListActiveSoundsHelpers;

    if (!TestNull(TEXT("test assumes no active PIE world"), GEditor ? GEditor->PlayWorld.Get() : nullptr))
    {
        return false;
    }

    // Every runtime verb routed through the resolver, with its required params as unresolvable names:
    // the world check must answer first, so ASSET_NOT_FOUND here means the verb skipped it.
    const TCHAR* const Missing = TEXT("/Game/PinWrightTests/NoSuchAudioAsset");
    struct FVerbCase { const TCHAR* Method; TArray<const TCHAR*> Keys; };
    const FVerbCase Verbs[] = {
        {TEXT("audio.play_sound_at_location"), {TEXT("soundPath")}},
        {TEXT("audio.play_sound_2d"), {TEXT("soundPath")}},
        {TEXT("audio.spawn_sound_at_location"), {TEXT("soundPath")}},
        {TEXT("audio.play_sound_attached"), {TEXT("soundPath"), TEXT("actorName")}},
        {TEXT("audio.fade_sound_out"), {TEXT("actorName")}},
        {TEXT("audio.fade_sound_in"), {TEXT("actorName")}},
        {TEXT("audio.push_sound_mix"), {TEXT("mixName")}},
        {TEXT("audio.pop_sound_mix"), {TEXT("mixName")}},
        {TEXT("audio.set_base_sound_mix"), {TEXT("mixName")}},
        {TEXT("audio.set_sound_mix_class_override"), {TEXT("mixName"), TEXT("soundClassName")}},
        {TEXT("audio.clear_sound_mix_class_override"), {TEXT("mixName"), TEXT("soundClassName")}},
    };
    for (const FVerbCase& Verb : Verbs)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        for (const TCHAR* Key : Verb.Keys)
        {
            Payload->SetStringField(Key, Missing);
        }
        Payload->SetStringField(TEXT("world"), TEXT("bogus"));
        FTestResponseCapture Capture;
        TestTrue(FString::Printf(TEXT("%s is registered"), Verb.Method), InvokeHandlerWithCapture(Verb.Method, Payload, Capture));
        TestFalse(FString::Printf(TEXT("%s: unknown world is an error"), Verb.Method), Capture.bSuccess);
        TestEqual(FString::Printf(TEXT("%s: unknown world error code"), Verb.Method),
            Capture.ErrorCode, FString(ErrorCodes::ERR_INVALID_ARGUMENT));
    }

    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("soundPath"), Missing);
        Payload->SetStringField(TEXT("world"), TEXT("pie"));
        FTestResponseCapture Capture;
        InvokeHandlerWithCapture(TEXT("audio.play_sound_at_location"), Payload, Capture);
        TestFalse(TEXT("'pie' with no PIE running is an error, never a play into another world"), Capture.bSuccess);
        TestEqual(TEXT("'pie' with no PIE error code"), Capture.ErrorCode, FString(ErrorCodes::ERR_NO_WORLD));
    }

    UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!TestNotNull(TEXT("editor world exists"), EditorWorld))
    {
        return false;
    }
    // Resolved by StaticFindObject on its full path, so no on-disk asset is needed. Without a device
    // (-nosound) the play is a no-op; with one, the sound is stopped below.
    TStrongObjectPtr<USoundWaveProcedural> Wave(NewObject<USoundWaveProcedural>(GetTransientPackage()));
    for (const TCHAR* Mode : {TEXT(""), TEXT("editor")})
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("soundPath"), Wave->GetPathName());
        if (*Mode)
        {
            Payload->SetStringField(TEXT("world"), Mode);
        }
        FTestResponseCapture Capture;
        InvokeHandlerWithCapture(TEXT("audio.play_sound_at_location"), Payload, Capture);
        if (FAudioDevice* Device = EditorWorld->GetAudioDeviceRaw())
        {
            StopSoundsPlaying(Device, Wave.Get());
        }
        const FString Expected = *Mode ? FString(Mode) : FString(TEXT("auto"));
        if (!TestTrue(FString::Printf(TEXT("world '%s': play succeeded (errorCode='%s')"), *Expected, *Capture.ErrorCode),
            Capture.bSuccess && Capture.Result.IsValid()))
        {
            continue;
        }
        FString World, WorldPath;
        TestTrue(FString::Printf(TEXT("world '%s': response echoes world"), *Expected),
            Capture.Result->TryGetStringField(TEXT("world"), World));
        TestEqual(FString::Printf(TEXT("world '%s': echoed mode"), *Expected), World, Expected);
        TestTrue(FString::Printf(TEXT("world '%s': response echoes worldPath"), *Expected),
            Capture.Result->TryGetStringField(TEXT("worldPath"), WorldPath));
        TestEqual(FString::Printf(TEXT("world '%s': with no PIE the play lands in the editor world"), *Expected),
            WorldPath, EditorWorld->GetPathName());
    }
    return true;
}
