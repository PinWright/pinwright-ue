// Copyright (c) 2026 Alexander Penkin. MIT License.

// Coverage for the visual-debug half of effect.capture_sheet: grid timing and sheet sizing, the
// orbit camera / fit / projection math behind `orbit` and `drawBounds`, the reference fit, the
// argument refusals, one live single-timeline grid, and the Int / Vector2 parameter types of
// effect.set_niagara_parameter.

#include "Misc/AutomationTest.h"

#include "Handlers/Niagara/NiagaraInstanceUtils.h"
#include "Handlers/VFX/EffectContactSheet.h"
#include "Handlers/VFX/EffectRuntimeUtils.h"
#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"
#include "Tests/TestWorldUtils.h"

#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "Misc/App.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "NiagaraComponent.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"

namespace PwCaptureSheetDebugTest
{
    static PinWrightImage::FBitmap Solid(int32 W, int32 H, const FColor& C)
    {
        PinWrightImage::FBitmap B;
        B.Width = W;
        B.Height = H;
        B.Pixels.Init(C, W * H);
        return B;
    }

    static TSharedPtr<FJsonValue> Num(double V) { return MakeShared<FJsonValueNumber>(V); }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwCaptureSheetMathTest,
    "PinWright.effect.capture_sheet.GridCameraAndOverlayMath",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FPwCaptureSheetMathTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightEffectContactSheet;
    using namespace PwCaptureSheetDebugTest;

    const TArray<double> Times = SpreadTimes(4, 0.5, 2.0);
    TestEqual(TEXT("4 instants"), Times.Num(), 4);
    TestEqual(TEXT("first is start"), Times[0], 0.5);
    TestEqual(TEXT("last is end"), Times[3], 2.0);
    TestEqual(TEXT("evenly spread"), Times[1], 1.0);
    TestEqual(TEXT("one instant is end"), SpreadTimes(1, 0.5, 2.0)[0], 2.0);

    const FIntPoint Tile = TileSizeForSheet(1920, 1080, 3, 3);
    TestEqual(TEXT("3x3 tile width fills 1920 with gaps"), Tile.X, (1920 - 4 * GapPx) / 3);
    TestEqual(TEXT("3x3 tile height fills 1080 with gaps"), Tile.Y, (1080 - 4 * GapPx) / 3);

    // The orbit camera looks at its focus: the focus projects to the frame centre.
    const FVector Focus(100, 200, 50);
    FVector Location;
    FRotator Rotation;
    OrbitCamera(Focus, 500, 30, -20, Location, Rotation);
    TestTrue(TEXT("orbit distance"), FMath::IsNearlyEqual((Location - Focus).Size(), 500.0, 1e-6));
    TestTrue(TEXT("pitch -20 puts the camera above the focus"), Location.Z > Focus.Z);
    FVector2D Pixel;
    TestTrue(TEXT("focus is in front"), ProjectPoint(Focus, Location, Rotation, 60, 640, 360, Pixel));
    TestTrue(TEXT("focus at centre"), Pixel.Equals(FVector2D(320, 180), 0.05));
    TestFalse(TEXT("a point behind the camera does not project"),
        ProjectPoint(Location - Rotation.Vector() * 10, Location, Rotation, 60, 640, 360, Pixel));

    // FitDistanceForBox: a long low trail fills half the frame in its limiting dimension (width
    // here), and a tall column fills half the height.
    const FRotator View(-20, 90, 0);
    for (const FBox& Fit : {FBox(FVector(-300, -10, 0), FVector(0, 10, 30)), FBox(FVector(-10, -10, 0), FVector(10, 10, 300))})
    {
        const double Distance = FitDistanceForBox(Fit, View, 50, 640, 360, 0.5);
        OrbitCamera(Fit.GetCenter(), Distance, View.Yaw, View.Pitch, Location, Rotation);
        FBox2D Rect;
        TestTrue(TEXT("fitted box is in front"), ProjectBox(Fit, Location, Rotation, 50, 640, 360, Rect));
        const double Reach = FMath::Max(FMath::Max(FMath::Abs(Rect.Min.X - 320), FMath::Abs(Rect.Max.X - 320)) / 320,
            FMath::Max(FMath::Abs(Rect.Min.Y - 180), FMath::Abs(Rect.Max.Y - 180)) / 180);
        TestTrue(*FString::Printf(TEXT("fitted box reaches 0.5 of the frame (%.3f)"), Reach), FMath::IsNearlyEqual(Reach, 0.5, 0.01));
    }

    // The overlay draws all 12 edges of a box in front of the camera, none behind it.
    PinWrightImage::FBitmap Frame = Solid(160, 90, FColor::Black);
    OrbitCamera(FVector::ZeroVector, 400, 0, -10, Location, Rotation);
    const FBox Box(FVector(-50, -50, -50), FVector(50, 50, 50));
    TestEqual(TEXT("12 edges drawn"), DrawBoundsOverlay(Frame, Box, FVector::ZeroVector, Location, Rotation, 60), 12);
    TestTrue(TEXT("overlay changed pixels"), Frame.Pixels.ContainsByPredicate([](const FColor& C) { return C != FColor::Black; }));
    PinWrightImage::FBitmap Behind = Solid(160, 90, FColor::Black);
    TestEqual(TEXT("box behind the camera draws nothing"),
        DrawBoundsOverlay(Behind, Box.ShiftBy(-Rotation.Vector() * 1000), FVector(-1000, 0, 0), Location, Rotation, 60), 0);

    // Reference fit keeps the aspect: a 200x100 image in a 100x100 tile fills a centred 100x50 band.
    PinWrightImage::FBitmap Fitted;
    FString Error;
    TestTrue(TEXT("fit"), ResizeFit(Solid(200, 100, FColor::Red), 100, 100, Fitted, Error));
    TestEqual(TEXT("fit width"), Fitted.Width, 100);
    TestEqual(TEXT("band"), Fitted.Pixels[50 * 100 + 50], FColor::Red);
    TestEqual(TEXT("letterbox"), Fitted.Pixels[5 * 100 + 50], FColor(24, 24, 24, 255));

    // A requested sheet size is met exactly, with the grid centred.
    PinWrightImage::FBitmap Sheet;
    TestTrue(TEXT("compose to size"), ComposeSheet({Solid(50, 40, FColor::Green), Solid(50, 40, FColor::Green)}, {}, 2, Sheet, Error, FIntPoint(200, 100)));
    TestEqual(TEXT("sheet width"), Sheet.Width, 200);
    TestEqual(TEXT("sheet height"), Sheet.Height, 100);
    TestEqual(TEXT("grid centred"), Sheet.Pixels[50 * 200 + 100 - 2 * 25 - GapPx / 2 + 10], FColor::Green);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwCaptureSheetRefusalsTest,
    "PinWright.effect.capture_sheet.DebugArgumentRefusals",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FPwCaptureSheetRefusalsTest::RunTest(const FString& Parameters)
{
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this)) { return true; }
    using namespace PwCaptureSheetDebugTest;

    const auto Expect = [this](const TCHAR* Case, const TFunction<void(FJsonObject&)>& Fill)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("systemName"), TEXT("not-resolved"));
        Fill(*Payload);
        FTestResponseCapture Response;
        InvokeHandlerWithCapture(TEXT("effect.capture_sheet"), Payload, Response);
        TestFalse(*FString::Printf(TEXT("%s refused"), Case), Response.bSuccess);
        TestEqual(*FString::Printf(TEXT("%s is INVALID_PARAMS before target lookup"), Case),
            Response.ErrorCode, FString(TEXT("INVALID_PARAMS")));
    };
    Expect(TEXT("grid with times"), [](FJsonObject& P)
        { P.SetNumberField(TEXT("grid"), 2); P.SetArrayField(TEXT("times"), {Num(0.5)}); });
    Expect(TEXT("grid 9"), [](FJsonObject& P) { P.SetNumberField(TEXT("grid"), 9); });
    Expect(TEXT("timeRange without grid"), [](FJsonObject& P) { P.SetArrayField(TEXT("timeRange"), {Num(0.1), Num(1)}); });
    Expect(TEXT("reversed timeRange"), [](FJsonObject& P)
        { P.SetNumberField(TEXT("grid"), 2); P.SetArrayField(TEXT("timeRange"), {Num(1), Num(0.1)}); });
    Expect(TEXT("single timeline going back"), [](FJsonObject& P) { P.SetArrayField(TEXT("times"), {Num(0.5), Num(0.2)}); });
    Expect(TEXT("grid with tile width"), [](FJsonObject& P) { P.SetNumberField(TEXT("grid"), 2); P.SetNumberField(TEXT("width"), 256); });
    Expect(TEXT("tiles under 64 px"), [](FJsonObject& P)
        { P.SetNumberField(TEXT("grid"), 8); P.SetNumberField(TEXT("sheetWidth"), 320); P.SetNumberField(TEXT("sheetHeight"), 240); });
    Expect(TEXT("orbit with location"), [](FJsonObject& P)
    {
        TSharedPtr<FJsonObject> Orbit = MakeShared<FJsonObject>();
        Orbit->SetNumberField(TEXT("distance"), 300);
        P.SetObjectField(TEXT("orbit"), Orbit);
        TSharedPtr<FJsonObject> Loc = MakeShared<FJsonObject>();
        Loc->SetNumberField(TEXT("x"), 0); Loc->SetNumberField(TEXT("y"), 0); Loc->SetNumberField(TEXT("z"), 0);
        P.SetObjectField(TEXT("location"), Loc);
    });
    Expect(TEXT("orbit without distance or fitBounds"), [](FJsonObject& P)
        { P.SetObjectField(TEXT("orbit"), MakeShared<FJsonObject>()); });
    Expect(TEXT("unknown orbit.fitBounds mode"), [](FJsonObject& P)
    {
        TSharedPtr<FJsonObject> Orbit = MakeShared<FJsonObject>();
        Orbit->SetStringField(TEXT("fitBounds"), TEXT("diagonal"));
        P.SetObjectField(TEXT("orbit"), Orbit);
    });
    Expect(TEXT("orbit.fill out of range"), [](FJsonObject& P)
    {
        TSharedPtr<FJsonObject> Orbit = MakeShared<FJsonObject>();
        Orbit->SetStringField(TEXT("fitBounds"), TEXT("tile"));
        Orbit->SetNumberField(TEXT("fill"), 1.5);
        P.SetObjectField(TEXT("orbit"), Orbit);
    });
    Expect(TEXT("unknown effectsQuality"), [](FJsonObject& P) { P.SetStringField(TEXT("effectsQuality"), TEXT("ultra")); });

    TestTrue(TEXT("Int is a runtime parameter type"), PinWrightNiagara::IsSupportedRuntimeParameterType(TEXT("Int")));
    TestTrue(TEXT("Vector2 is a runtime parameter type"), PinWrightNiagara::IsSupportedRuntimeParameterType(TEXT("vector2")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwCaptureSheetSingleTimelineLiveTest,
    "PinWright.effect.capture_sheet.SingleTimelineGridLive",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FPwCaptureSheetSingleTimelineLiveTest::RunTest(const FString& Parameters)
{
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this)) { return true; }
    using namespace PwCaptureSheetDebugTest;
    if (!FApp::CanEverRender() || !GEditor || !FSlateApplication::IsInitialized())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-editor-viewport"),
            TEXT("No renderable editor viewport, so the capture path was not exercised."));
        return true;
    }
    FScopedEditorWorldActorGuard WorldGuard;

    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("systemPath"), TEXT("/Niagara/DefaultAssets/Templates/Systems/FountainLightweight.FountainLightweight"));
    Payload->SetNumberField(TEXT("grid"), 2);
    Payload->SetArrayField(TEXT("timeRange"), {Num(0.2), Num(0.8)});
    Payload->SetNumberField(TEXT("sheetWidth"), 320);
    Payload->SetNumberField(TEXT("sheetHeight"), 240);
    Payload->SetNumberField(TEXT("exposure"), 0);
    Payload->SetBoolField(TEXT("drawBounds"), true);
    TSharedPtr<FJsonObject> Orbit = MakeShared<FJsonObject>();
    Orbit->SetNumberField(TEXT("distance"), 600);
    Orbit->SetNumberField(TEXT("yaw"), 45);
    Payload->SetObjectField(TEXT("orbit"), Orbit);
    const FString Base = FString::Printf(TEXT("PwSheetDebug_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8));
    Payload->SetStringField(TEXT("filename"), Base);

    FTestResponseCapture Response;
    InvokeHandlerWithCapture(TEXT("effect.capture_sheet"), Payload, Response);
    if (!TestTrue(FString::Printf(TEXT("capture_sheet succeeded (%s: %s)"), *Response.ErrorCode, *Response.Message), Response.bSuccess) ||
        !Response.Result.IsValid())
    {
        return false;
    }
    TestEqual(TEXT("sheet is exactly the requested width"), static_cast<int32>(Response.Result->GetNumberField(TEXT("width"))), 320);
    TestEqual(TEXT("sheet is exactly the requested height"), static_cast<int32>(Response.Result->GetNumberField(TEXT("height"))), 240);
    TestEqual(TEXT("single timeline"), Response.Result->GetStringField(TEXT("timeline")), FString(TEXT("single")));
    const TArray<TSharedPtr<FJsonValue>>& Tiles = Response.Result->GetArrayField(TEXT("tiles"));
    TestEqual(TEXT("2x2 tiles"), Tiles.Num(), 4);
    double PrevAge = 0.0;
    for (int32 i = 0; i < Tiles.Num(); ++i)
    {
        const TSharedPtr<FJsonObject> Tile = Tiles[i]->AsObject();
        const TSharedPtr<FJsonObject> Particles = Tile->GetObjectField(TEXT("effect"))->GetObjectField(TEXT("particles"));
        const double Age = Particles->GetNumberField(TEXT("systemAge"));
        // One run: each tile's age is its requested instant, not a fresh run's age.
        TestTrue(*FString::Printf(TEXT("tile %d age %.3f matches %.3f"), i, Age, Tile->GetNumberField(TEXT("seconds"))),
            FMath::IsNearlyEqual(Age, Tile->GetNumberField(TEXT("seconds")), 0.01));
        TestTrue(*FString::Printf(TEXT("tile %d ages forward"), i), Age > PrevAge);
        PrevAge = Age;
        TestTrue(*FString::Printf(TEXT("tile %d reports emitters"), i), Particles->GetArrayField(TEXT("emitters")).Num() > 0);
        TestTrue(*FString::Printf(TEXT("tile %d reports its camera"), i), Tile->HasField(TEXT("camera")));
        IFileManager::Get().Delete(*Tile->GetStringField(TEXT("path")), false, true, true);
    }
    IFileManager::Get().Delete(*Response.Result->GetStringField(TEXT("path")), false, true, true);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwEffectResetClearsParticlesTest,
    "PinWright.effect.step_and_capture.ResetDoesNotDoubleABurst",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FPwEffectResetClearsParticlesTest::RunTest(const FString& Parameters)
{
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this)) { return true; }
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    UNiagaraSystem* System = LoadObject<UNiagaraSystem>(nullptr,
        TEXT("/Niagara/DefaultAssets/Templates/Systems/SimpleExplosion.SimpleExplosion"));
    if (!World || !System)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("fixture-unavailable"),
            TEXT("The editor world or the stock SimpleExplosion system is unavailable."));
        return true;
    }
    FScopedEditorWorldActorGuard WorldGuard;
    UNiagaraComponent* Component = UNiagaraFunctionLibrary::SpawnSystemAtLocation(
        World, System, FVector::ZeroVector, FRotator::ZeroRotator, FVector::OneVector, /*bAutoDestroy=*/false,
        /*bAutoActivate=*/false);
    if (!TestNotNull(TEXT("component spawned"), Component))
    {
        return false;
    }
    ON_SCOPE_EXIT { Component->DestroyComponent(); };
    PinWrightEffectRuntime::FNiagaraTarget Target;
    Target.Component = Component;
    FString Code;
    FString Message;
    // Same reset + advance twice: the second run must not carry the first run's particles.
    const auto RunOnce = [&]() -> int32
    {
        PinWrightEffectRuntime::Activate(Target, /*bReset=*/true, Code, Message);
        PinWrightEffectRuntime::FAdvanceResult Result;
        PinWrightEffectRuntime::Advance(Target, 6, 1.0f / 60.0f, Result, Code, Message);
        const TSharedPtr<FJsonObject> Particles = PinWrightEffectContactSheet::ReadParticles(*Component);
        return static_cast<int32>(Particles->GetNumberField(TEXT("total")));
    };
    const int32 First = RunOnce();
    const int32 Second = RunOnce();
    TestTrue(FString::Printf(TEXT("the burst spawned particles (%d)"), First), First > 0);
    TestEqual(TEXT("a reset run has the same particle count as the first"), Second, First);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwNiagaraQualityScopeTest,
    "PinWright.effect.capture_sheet.QualityScopePinsAndRestores",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FPwNiagaraQualityScopeTest::RunTest(const FString& Parameters)
{
    UNiagaraSystem* System = LoadObject<UNiagaraSystem>(nullptr,
        TEXT("/Niagara/DefaultAssets/Templates/Systems/SimpleExplosion.SimpleExplosion"));
    if (!System)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("fixture-unavailable"),
            TEXT("The stock SimpleExplosion system is unavailable."));
        return true;
    }
    FNiagaraPlatformSet& SystemSet = System->GetScalabilityPlatformSet();
    const bool bBoundBefore = SystemSet.OnOverrideQualityLevelDelegate.IsBound();
    {
        PinWrightEffectContactSheet::FNiagaraQualityScope Scope;
        Scope.Apply(*System, 0);
        // System set plus at least one emitter set.
        TestTrue(TEXT("system and emitter platform sets pinned"), Scope.Saved.Num() >= 2);
        TestTrue(TEXT("system set answers the requested level"),
            SystemSet.OnOverrideQualityLevelDelegate.IsBound() && SystemSet.OnOverrideQualityLevelDelegate.Execute() == 0);
    }
    TestEqual(TEXT("previous binding state restored"), SystemSet.OnOverrideQualityLevelDelegate.IsBound(), bBoundBefore);
    return true;
}
