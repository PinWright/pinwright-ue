// Copyright (c) 2026 Alexander Penkin. MIT License.

// Regression test for E-sequencer-property-unit-drift (reworded to center the real,
// source-confirmed defect).
//
// sequencer.set_properties advertises playbackStart/playbackEnd as display-rate frame
// numbers (RPC_PARAM_OPT "...(display-rate frame number)"), but before the fix it cast the
// value straight into a tick-resolution FFrameNumber with NO display->tick conversion
// (StartFrame = FFrameNumber(static_cast<int32>(PlaybackStartValue))). So at 24 fps over a
// 24000-tick resolution a caller passing playbackEnd:120 (frame 120 = 5 s) silently got a
// 120-tick (0.005 s) range -- a ~1000x error returned with applied:true and no warning. The
// fix routes both bounds (and the lengthInFrames delta) through
// SequenceHelpers::DisplayFrameToTick, the same helper the keyframe path uses, so the stored
// range honors the documented "frame" contract.
//
// This test drives the REAL registered sequencer.set_properties handler through
// InvokeHandlerWithCapture (production code, not a copy). The fixture is a real /Game
// LevelSequence created in-code via the registered sequencer.create handler -- required
// because sequencer.set_properties resolves its path through UEditorAssetLibrary::LoadAsset,
// which rejects /Engine/Transient paths. The sequence is pinned to an explicit 24 fps
// display rate and 24000 tick resolution, then the test asserts the MovieScene's stored
// playback range is the frame->tick conversion (frame 30 -> 30000 ticks, frame 120 ->
// 120000 ticks), NOT the raw unconverted frame numbers. Counterfactual: revert the
// DisplayFrameToTick calls to the bare FFrameNumber cast and the stored bounds become
// 30 / 120, so every conversion assertion fails. A missing fixture is a hard failure
// (TestTrue/TestNotNull record the error), never a skip.
#include "Misc/AutomationTest.h"
#include "Tests/AutomationSuiteMaintenance.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "EditorAssetLibrary.h"
#include "Handlers/ErrorCodes.h"
#include "Misc/ScopeExit.h"
#include "Tests/Infra/DispatcherTestHelpers.h"
#include "Tests/TestUtils.h"

#include "LevelSequence.h"
#include "MovieScene.h"
#include "Misc/FrameRate.h"
#include "Misc/Guid.h"

namespace
{
    // The tick frame the handler must store for a display-rate Frame, mirroring
    // SequenceHelpers::DisplayFrameToTick (TransformTime from the scene's display rate to its
    // tick resolution, FloorToFrame). Kept local because the production helper is a
    // file-internal static in SequenceHandler.cpp.
    FFrameNumber SetPropsExpectedTick(UMovieScene* MovieScene, double Frame)
    {
        return FFrameRate::TransformTime(
                   FFrameTime(FFrameNumber(static_cast<int32>(Frame))),
                   MovieScene->GetDisplayRate(), MovieScene->GetTickResolution())
            .FloorToFrame();
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSetPropertiesPlaybackRangeFramesToTicksTest,
    "PinWright.Sequencer.SetProperties.PlaybackRangeFramesToTicks",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FSetPropertiesPlaybackRangeFramesToTicksTest::RunTest(const FString& Parameters)
{
    TestTrue(TEXT("sequencer.set_properties handler registered"),
        IsHandlerRegistered(TEXT("sequencer.set_properties")));

    // Build the fixture in-code via the registered sequencer.create handler: a real /Game
    // asset so sequencer.set_properties' UEditorAssetLibrary::LoadAsset can resolve it.
    const FString SeqName = FString::Printf(TEXT("MCP_SetPropsUnits_%s"),
        *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    const FString DestFolder = FString(PinWrightSuiteMaintenance::ScratchRootPackagePath()) / TEXT("MCP_SetPropsUnitsProbe");
    const FString FullPath = FString::Printf(TEXT("%s/%s"), *DestFolder, *SeqName);

    TSharedPtr<FJsonObject> CreatePayload = MakeShared<FJsonObject>();
    CreatePayload->SetStringField(TEXT("name"), SeqName);
    CreatePayload->SetStringField(TEXT("path"), DestFolder);
    FTestResponseCapture CreateCapture;
    TestTrue(TEXT("sequencer.create handler registered"),
        InvokeHandlerWithCapture(TEXT("sequencer.create"), CreatePayload, CreateCapture));
    if (!TestTrue(TEXT("sequencer.create reported success"), CreateCapture.bSuccess))
    {
        CleanupTestAsset(FullPath);
        return true; // hard failure already recorded
    }
    if (!TestTrue(TEXT("probe sequence asset exists after create"),
            UEditorAssetLibrary::DoesAssetExist(FullPath)))
    {
        CleanupTestAsset(FullPath);
        return true;
    }

    ULevelSequence* Sequence = Cast<ULevelSequence>(UEditorAssetLibrary::LoadAsset(FullPath));
    if (!TestNotNull(TEXT("probe LevelSequence loads"), Sequence))
    {
        CleanupTestAsset(FullPath);
        return true;
    }
    UMovieScene* MovieScene = Sequence->GetMovieScene();
    if (!TestNotNull(TEXT("MovieScene present"), MovieScene))
    {
        CleanupTestAsset(FullPath);
        return true;
    }

    // Pin a display rate distinct from the tick resolution so frame != tick and the
    // conversion is discriminating: 24 fps display over 24000-tick resolution = 1000 ticks
    // per frame.
    MovieScene->SetTickResolutionDirectly(FFrameRate(24000, 1));
    MovieScene->SetDisplayRate(FFrameRate(24, 1));

    const double StartFrameInput = 30.0;   // frame 30  -> 30000 ticks (1.25 s)
    const double EndFrameInput = 120.0;    // frame 120 -> 120000 ticks (5 s)

    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("path"), FullPath);
    Payload->SetNumberField(TEXT("playbackStart"), StartFrameInput);
    Payload->SetNumberField(TEXT("playbackEnd"), EndFrameInput);

    FTestResponseCapture Capture;
    TestTrue(TEXT("sequencer.set_properties handler invoked"),
        InvokeHandlerWithCapture(TEXT("sequencer.set_properties"), Payload, Capture));
    TestTrue(TEXT("handler responded"), Capture.bWasCalled);
    if (!TestTrue(TEXT("handler reported success"), Capture.bSuccess))
    {
        CleanupTestAsset(FullPath);
        return true;
    }

    // Ground truth: the stored playback range must be the frame->tick conversion, not the
    // raw display-frame numbers.
    const FFrameNumber ExpectedStart = SetPropsExpectedTick(MovieScene, StartFrameInput); // 30000
    const FFrameNumber ExpectedEnd = SetPropsExpectedTick(MovieScene, EndFrameInput);     // 120000
    const TRange<FFrameNumber> Stored = MovieScene->GetPlaybackRange();

    TestEqual(TEXT("stored playback start is the frame->tick conversion (30 -> 30000)"),
        Stored.GetLowerBoundValue().Value, ExpectedStart.Value);
    TestEqual(TEXT("stored playback end is the frame->tick conversion (120 -> 120000)"),
        Stored.GetUpperBoundValue().Value, ExpectedEnd.Value);

    // Anti-regression: the bounds must NOT be the raw, unconverted frame numbers the pre-fix
    // bare cast stored (30 and 120 ticks = a ~1000x-too-short range).
    TestNotEqual(TEXT("stored start is not the unconverted raw frame (30)"),
        Stored.GetLowerBoundValue().Value, static_cast<int32>(StartFrameInput));
    TestNotEqual(TEXT("stored end is not the unconverted raw frame (120)"),
        Stored.GetUpperBoundValue().Value, static_cast<int32>(EndFrameInput));

    // The response echoes the tick-resolution range (consistent with get_properties) and
    // carries tickResolution so the echoed ticks are self-describing.
    if (TestTrue(TEXT("response result present"), Capture.Result.IsValid()))
    {
        double EchoedEnd = 0.0;
        TestTrue(TEXT("response echoes playbackEnd"),
            Capture.Result->TryGetNumberField(TEXT("playbackEnd"), EchoedEnd));
        TestEqual(TEXT("echoed playbackEnd matches the stored tick range"),
            static_cast<int32>(EchoedEnd), ExpectedEnd.Value);
        const TSharedPtr<FJsonObject>* TickResolutionObj = nullptr;
        TestTrue(TEXT("response carries tickResolution"),
            Capture.Result->TryGetObjectField(TEXT("tickResolution"), TickResolutionObj));
    }

    CleanupTestAsset(FullPath);
    return true;
}

// B-sequencer-set-properties-frame-rate-coerced: set_properties refused only frameRate <= 0 and
// then wrote Clamp(RoundToInt(v), 1, 960)/1 with success, so 29.97 became 30, 2000 became 960 and
// JSON true became 1 fps. It now shares sequencer.set_display_rate's strict parse. Routed through
// a real FRpcDispatcher so the param gate is included. Counterfactual: restore the round/clamp and
// every bad value below is written with success, "24000/1001" is refused by the `number` gate,
// and 2000 is stored as 960.
namespace TestSetPropertiesFrameRateHelpers
{
    struct FSetPropsCall
    {
        bool bSuccess = false;
        FString ErrorCode;
        TSharedPtr<FJsonObject> Result;
    };

    FSetPropsCall SetFrameRate(FRpcDispatcher& Dispatcher, DispatcherTestHelpers::FSinkPtr& Sink,
        const FString& SeqPath, const TSharedPtr<FJsonValue>& FrameRate, bool bWithPlaybackEnd)
    {
        TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
        Params->SetStringField(TEXT("path"), SeqPath);
        Params->SetField(TEXT("frameRate"), FrameRate);
        if (bWithPlaybackEnd)
        {
            Params->SetNumberField(TEXT("playbackEnd"), 77.0);
        }
        FSetPropsCall Call;
        DispatcherTestHelpers::Dispatch(Dispatcher, Sink, TEXT("sequencer.set_properties"),
            TEXT("req-set-properties-frame-rate"), Params, Call.bSuccess, Call.Result, Call.ErrorCode);
        return Call;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSetPropertiesFrameRateStrictParseTest,
    "PinWright.Sequencer.SetProperties.FrameRateStrictParse",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FSetPropertiesFrameRateStrictParseTest::RunTest(const FString& Parameters)
{
    using namespace TestSetPropertiesFrameRateHelpers;

    const FString SeqName = FString::Printf(TEXT("MCP_SetPropsRate_%s"),
        *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    const FString DestFolder = FString(PinWrightSuiteMaintenance::ScratchRootPackagePath()) / TEXT("MCP_SetPropsRateProbe");
    const FString FullPath = FString::Printf(TEXT("%s/%s"), *DestFolder, *SeqName);
    ON_SCOPE_EXIT { CleanupTestAsset(FullPath); };

    TSharedPtr<FJsonObject> CreatePayload = MakeShared<FJsonObject>();
    CreatePayload->SetStringField(TEXT("name"), SeqName);
    CreatePayload->SetStringField(TEXT("path"), DestFolder);
    FTestResponseCapture CreateCapture;
    InvokeHandlerWithCapture(TEXT("sequencer.create"), CreatePayload, CreateCapture);
    if (!TestTrue(FString::Printf(TEXT("fixture: sequencer.create succeeded (code=%s)"), *CreateCapture.ErrorCode),
            CreateCapture.bSuccess && UEditorAssetLibrary::DoesAssetExist(FullPath)))
    {
        return true;
    }
    ULevelSequence* Sequence = Cast<ULevelSequence>(UEditorAssetLibrary::LoadAsset(FullPath));
    UMovieScene* MovieScene = Sequence ? Sequence->GetMovieScene() : nullptr;
    if (!TestNotNull(TEXT("probe sequence has a MovieScene"), MovieScene))
    {
        return true;
    }

    DispatcherTestHelpers::FSinkPtr Sink;
    FRpcDispatcher Dispatcher;
    DispatcherTestHelpers::MakeDispatcher(Sink, Dispatcher);

    MovieScene->SetDisplayRate(FFrameRate(25, 1));
    const TRange<FFrameNumber> SeedRange = MovieScene->GetPlaybackRange();

    const TArray<TPair<FString, TSharedPtr<FJsonValue>>> BadValues = {
        { TEXT("\"oopsfps\""),         MakeShared<FJsonValueString>(TEXT("oopsfps")) },
        { TEXT("\"24/not-a-number\""), MakeShared<FJsonValueString>(TEXT("24/not-a-number")) },
        { TEXT("\"24/0\""),            MakeShared<FJsonValueString>(TEXT("24/0")) },
        { TEXT("\"0/1\""),             MakeShared<FJsonValueString>(TEXT("0/1")) },
        { TEXT("\"-24/1\""),           MakeShared<FJsonValueString>(TEXT("-24/1")) },
        { TEXT("\"24/1001/5\""),       MakeShared<FJsonValueString>(TEXT("24/1001/5")) },
        { TEXT("\"30x\""),             MakeShared<FJsonValueString>(TEXT("30x")) },
        { TEXT("\"29.97\""),           MakeShared<FJsonValueString>(TEXT("29.97")) },
        { TEXT("0"),                    MakeShared<FJsonValueNumber>(0.0) },
        { TEXT("-24"),                  MakeShared<FJsonValueNumber>(-24.0) },
        { TEXT("29.97"),                MakeShared<FJsonValueNumber>(29.97) },
        { TEXT("true"),                 MakeShared<FJsonValueBoolean>(true) },
    };
    for (const TPair<FString, TSharedPtr<FJsonValue>>& Bad : BadValues)
    {
        // With a playbackEnd in the same call: the refusal must come before ANY write.
        const FSetPropsCall Call = SetFrameRate(Dispatcher, Sink, FullPath, Bad.Value, /*bWithPlaybackEnd*/ true);
        TestFalse(FString::Printf(TEXT("frameRate=%s is refused"), *Bad.Key), Call.bSuccess);
        TestEqual(FString::Printf(TEXT("frameRate=%s refusal code"), *Bad.Key),
            Call.ErrorCode, FString(ErrorCodes::ERR_INVALID_ARGUMENT));
        const FFrameRate Stored = MovieScene->GetDisplayRate();
        TestTrue(FString::Printf(TEXT("frameRate=%s left the stored rate at 25/1 (got %d/%d)"),
            *Bad.Key, Stored.Numerator, Stored.Denominator), Stored == FFrameRate(25, 1));
        TestTrue(FString::Printf(TEXT("frameRate=%s left the playback range untouched"), *Bad.Key),
            MovieScene->GetPlaybackRange() == SeedRange);
    }

    struct FGoodCase
    {
        const TCHAR* Label;
        TSharedPtr<FJsonValue> Value;
        FFrameRate Expected;
    };
    const TArray<FGoodCase> GoodValues = {
        { TEXT("\"24000/1001\""), MakeShared<FJsonValueString>(TEXT("24000/1001")), FFrameRate(24000, 1001) },
        { TEXT("\"30fps\""),      MakeShared<FJsonValueString>(TEXT("30fps")),      FFrameRate(30, 1) },
        { TEXT("2000"),            MakeShared<FJsonValueNumber>(2000.0),             FFrameRate(2000, 1) },
        { TEXT("60"),              MakeShared<FJsonValueNumber>(60.0),               FFrameRate(60, 1) },
    };
    for (const FGoodCase& Good : GoodValues)
    {
        const FSetPropsCall Call = SetFrameRate(Dispatcher, Sink, FullPath, Good.Value, /*bWithPlaybackEnd*/ false);
        TestTrue(FString::Printf(TEXT("frameRate=%s accepted through the dispatcher (code=%s)"),
            Good.Label, *Call.ErrorCode), Call.bSuccess);
        const FFrameRate Stored = MovieScene->GetDisplayRate();
        TestTrue(FString::Printf(TEXT("frameRate=%s stored exactly %d/%d (got %d/%d)"), Good.Label,
            Good.Expected.Numerator, Good.Expected.Denominator, Stored.Numerator, Stored.Denominator),
            Stored == Good.Expected);
        const TSharedPtr<FJsonObject>* Echo = nullptr;
        TestTrue(FString::Printf(TEXT("frameRate=%s echoes the stored rate"), Good.Label),
            Call.Result.IsValid() && Call.Result->TryGetObjectField(TEXT("frameRate"), Echo) && Echo
                && static_cast<int32>((*Echo)->GetNumberField(TEXT("numerator"))) == Stored.Numerator
                && static_cast<int32>((*Echo)->GetNumberField(TEXT("denominator"))) == Stored.Denominator);
    }
    return true;
}
