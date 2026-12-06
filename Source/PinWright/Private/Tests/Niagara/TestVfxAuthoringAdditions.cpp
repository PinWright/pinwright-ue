// Copyright (c) 2026 Alexander Penkin. MIT License.

// Coverage for the VFX authoring additions: effect.capture_sheet's compositor,
// texture.assemble_flipbook's layout / resample / optical flow, and the niagara.create_effect_type,
// niagara.set_effect_type and niagara.create_emitter `template` round trips. The capture half of
// capture_sheet reuses effect.step_and_capture, whose renderer tests live in
// TestEffectStepAndCapture.cpp.

#include "Misc/AutomationTest.h"

#include "Handlers/Material/FlipbookAssembly.h"
#include "Handlers/VFX/EffectContactSheet.h"
#include "Tests/TestUtils.h"

#include "Dom/JsonObject.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"

namespace PwVfxAdditionsTest
{
    static PinWrightImage::FBitmap Solid(int32 W, int32 H, const FColor& C)
    {
        PinWrightImage::FBitmap B;
        B.Width = W;
        B.Height = H;
        B.Pixels.Init(C, W * H);
        return B;
    }

    // Soft round blob, bright on transparent black, so luma * alpha has a clear peak to track.
    static PinWrightImage::FBitmap Blob(int32 W, int32 H, float Cx, float Cy, float Radius)
    {
        PinWrightImage::FBitmap B = Solid(W, H, FColor(0, 0, 0, 0));
        for (int32 Y = 0; Y < H; ++Y)
        {
            for (int32 X = 0; X < W; ++X)
            {
                const float D2 = FMath::Square(X + 0.5f - Cx) + FMath::Square(Y + 0.5f - Cy);
                const uint8 V = static_cast<uint8>(FMath::RoundToInt(255.0f * FMath::Exp(-D2 / (Radius * Radius))));
                B.Pixels[Y * W + X] = FColor(V, V, V, V);
            }
        }
        return B;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwContactSheetComposeTest,
    "PinWright.effect.capture_sheet.ComposeLayout",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FPwContactSheetComposeTest::RunTest(const FString& Parameters)
{
    using namespace PwVfxAdditionsTest;
    const TArray<PinWrightImage::FBitmap> Tiles = {
        Solid(40, 30, FColor::Red), Solid(40, 30, FColor::Green), Solid(40, 30, FColor::Blue)};
    PinWrightImage::FBitmap Sheet;
    FString Error;
    TestTrue(TEXT("compose one row"), PinWrightEffectContactSheet::ComposeSheet(Tiles, {TEXT("A"), TEXT("B"), TEXT("C")}, 3, Sheet, Error));
    const int32 Gap = PinWrightEffectContactSheet::GapPx;
    TestEqual(TEXT("width"), Sheet.Width, 3 * 40 + 4 * Gap);
    TestEqual(TEXT("height"), Sheet.Height, 30 + 2 * Gap);
    // Bottom-right pixel of each tile is clear of the top-left label.
    TestEqual(TEXT("tile 0"), Sheet.Pixels[(Gap + 29) * Sheet.Width + Gap + 39], FColor::Red);
    TestEqual(TEXT("tile 2"), Sheet.Pixels[(Gap + 29) * Sheet.Width + 3 * Gap + 2 * 40 + 39], FColor::Blue);
    TestEqual(TEXT("gap"), Sheet.Pixels[0], FColor(24, 24, 24, 255));

    TestTrue(TEXT("compose two columns"), PinWrightEffectContactSheet::ComposeSheet(Tiles, {}, 2, Sheet, Error));
    TestEqual(TEXT("2-col height"), Sheet.Height, 2 * 30 + 3 * Gap);

    const TArray<PinWrightImage::FBitmap> Mixed = {Solid(40, 30, FColor::Red), Solid(20, 30, FColor::Red)};
    TestFalse(TEXT("size mismatch refused"), PinWrightEffectContactSheet::ComposeSheet(Mixed, {}, 2, Sheet, Error));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwFlipbookLayoutTest,
    "PinWright.texture.assemble_flipbook.LayoutAndPadding",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FPwFlipbookLayoutTest::RunTest(const FString& Parameters)
{
    using namespace PwVfxAdditionsTest;
    int32 Rows = 0;
    int32 Cols = 0;
    TestTrue(TEXT("16"), PinWrightFlipbook::ResolveGrid(16, 0, 0, Rows, Cols));
    TestTrue(TEXT("16 -> 4x4"), Cols == 4 && Rows == 4);
    TestTrue(TEXT("10"), PinWrightFlipbook::ResolveGrid(10, 0, 0, Rows, Cols));
    TestTrue(TEXT("10 -> 4 cols x 3 rows"), Cols == 4 && Rows == 3);
    TestTrue(TEXT("rows given"), PinWrightFlipbook::ResolveGrid(10, 2, 0, Rows, Cols));
    TestEqual(TEXT("rows=2 -> 5 cols"), Cols, 5);
    TestFalse(TEXT("too small grid"), PinWrightFlipbook::ResolveGrid(5, 2, 2, Rows, Cols));

    TestTrue(TEXT("natural sort"), PinWrightFlipbook::NaturalLess(TEXT("smoke_2.png"), TEXT("smoke_10.png")));
    TestFalse(TEXT("natural sort reverse"), PinWrightFlipbook::NaturalLess(TEXT("smoke_10.png"), TEXT("smoke_2.png")));

    const TArray<PinWrightImage::FBitmap> Frames = {Solid(4, 4, FColor::Red), Solid(4, 4, FColor::Green), Solid(8, 8, FColor::Blue)};
    PinWrightImage::FBitmap Atlas;
    FString Error;
    TestTrue(TEXT("assemble"), PinWrightFlipbook::AssembleAtlas(Frames, 2, 2, 6, 6, 1, Atlas, Error));
    TestTrue(TEXT("atlas size 12x12"), Atlas.Width == 12 && Atlas.Height == 12);
    TestEqual(TEXT("padding repeats edge"), Atlas.Pixels[0], FColor::Red);
    TestEqual(TEXT("cell 1"), Atlas.Pixels[3 * 12 + 9], FColor::Green);
    TestEqual(TEXT("cell 2 resampled"), Atlas.Pixels[9 * 12 + 3], FColor::Blue);
    TestEqual(TEXT("unused cell transparent"), Atlas.Pixels[9 * 12 + 9], FColor(0, 0, 0, 0));
    TestFalse(TEXT("padding too large"), PinWrightFlipbook::AssembleAtlas(Frames, 2, 2, 6, 6, 3, Atlas, Error));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwFlipbookFlowTest,
    "PinWright.texture.assemble_flipbook.MotionVectorsTrackShift",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FPwFlipbookFlowTest::RunTest(const FString& Parameters)
{
    using namespace PwVfxAdditionsTest;
    const PinWrightImage::FBitmap A = Blob(64, 64, 24.0f, 30.0f, 8.0f);
    const PinWrightImage::FBitmap B = Blob(64, 64, 28.0f, 32.0f, 8.0f);
    TArray<FVector2f> Flow;
    PinWrightFlipbook::ComputeFlow(A, B, 8, 8, Flow);
    const FVector2f AtBlob = Flow[30 * 64 + 24];
    TestTrue(FString::Printf(TEXT("flow x ~ 4 (got %.2f)"), AtBlob.X), FMath::Abs(AtBlob.X - 4.0f) < 1.0f);
    TestTrue(FString::Printf(TEXT("flow y ~ 2 (got %.2f)"), AtBlob.Y), FMath::Abs(AtBlob.Y - 2.0f) < 1.0f);
    TestTrue(TEXT("empty corner still"), Flow[63 * 64 + 63].IsNearlyZero());

    PinWrightImage::FBitmap Motion;
    float Strength = 0.0f;
    FString Error;
    TestTrue(TEXT("motion atlas"), PinWrightFlipbook::AssembleMotionVectorAtlas({A, B}, 1, 2, 64, 64, 0, false, Motion, Strength, Error));
    TestTrue(TEXT("strength > 0"), Strength > 0.0f);
    const FColor Centre = Motion.Pixels[30 * Motion.Width + 24];
    TestTrue(TEXT("frame 0 moves right (R > 0.5)"), Centre.R > 140);
    TestTrue(TEXT("frame 0 moves down (G > 0.5)"), Centre.G > 128);
    const FColor Last = Motion.Pixels[30 * Motion.Width + 64 + 24];
    TestTrue(TEXT("last frame zero (128,128)"), Last.R == 128 && Last.G == 128);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwNiagaraEffectTypeRoundTripTest,
    "PinWright.niagara.create_effect_type.RoundTripAndAssign",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FPwNiagaraEffectTypeRoundTripTest::RunTest(const FString& Parameters)
{
    const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
    const FString Folder = TEXT("/Game/PinWrightTests");
    const FString EffectTypeName = TEXT("PWEffectType_") + Suffix;
    const FString EmitterName = TEXT("PWEmitterTemplate_") + Suffix;
    const FString SystemName = TEXT("PWEffectTypeSystem_") + Suffix;
    ON_SCOPE_EXIT
    {
        CleanupTestAsset(Folder / EffectTypeName);
        CleanupTestAsset(Folder / EmitterName);
        CleanupTestAsset(Folder / SystemName);
    };

    FTestResponseCapture Capture;
    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("name"), EffectTypeName);
    Payload->SetStringField(TEXT("savePath"), Folder);
    Payload->SetStringField(TEXT("cullReaction"), TEXT("Asleep"));
    Payload->SetStringField(TEXT("updateFrequency"), TEXT("Medium"));
    TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
    Row->SetNumberField(TEXT("quality"), 0);
    Row->SetNumberField(TEXT("maxDistance"), 3000);
    Row->SetNumberField(TEXT("maxInstances"), 8);
    Row->SetNumberField(TEXT("spawnCountScale"), 0.5);
    Payload->SetArrayField(TEXT("qualityLevels"), {MakeShared<FJsonValueObject>(Row)});
    TestTrue(TEXT("handler found"), InvokeHandlerWithCapture(TEXT("niagara.create_effect_type"), Payload, Capture));
    TestTrue(FString::Printf(TEXT("created: %s %s"), *Capture.ErrorCode, *Capture.Message), Capture.bSuccess);
    if (!Capture.bSuccess)
    {
        return true;
    }
    TestEqual(TEXT("cull reaction read back"), Capture.Result->GetStringField(TEXT("cullReaction")), FString(TEXT("DeactivateResume")));
    TestEqual(TEXT("update frequency"), Capture.Result->GetStringField(TEXT("updateFrequency")), FString(TEXT("Medium")));
    const TArray<TSharedPtr<FJsonValue>> Rows = Capture.Result->GetArrayField(TEXT("systemScalability"));
    TestEqual(TEXT("one system row"), Rows.Num(), 1);
    if (Rows.Num() == 1)
    {
        TestEqual(TEXT("max distance"), Rows[0]->AsObject()->GetNumberField(TEXT("maxDistance")), 3000.0);
        TestEqual(TEXT("max instances"), Rows[0]->AsObject()->GetNumberField(TEXT("maxInstances")), 8.0);
    }
    TestEqual(TEXT("one emitter row"), Capture.Result->GetArrayField(TEXT("emitterScalability")).Num(), 1);
    const FString EffectTypePath = Capture.Result->GetStringField(TEXT("effectTypePath"));

    Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("name"), TEXT("x"));
    Payload->SetStringField(TEXT("savePath"), Folder);
    Payload->SetStringField(TEXT("cullReaction"), TEXT("Explode"));
    InvokeHandlerWithCapture(TEXT("niagara.create_effect_type"), Payload, Capture);
    TestEqual(TEXT("bad cull reaction refused"), Capture.ErrorCode, FString(TEXT("INVALID_ARGUMENT")));

    Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("name"), EmitterName);
    Payload->SetStringField(TEXT("savePath"), Folder);
    Payload->SetStringField(TEXT("template"), TEXT("Fountain"));
    InvokeHandlerWithCapture(TEXT("niagara.create_emitter"), Payload, Capture);
    TestTrue(FString::Printf(TEXT("emitter from template: %s"), *Capture.Message), Capture.bSuccess);
    if (Capture.bSuccess)
    {
        TestTrue(TEXT("template echoed"), Capture.Result->GetStringField(TEXT("template")).Contains(TEXT("Fountain")));
    }
    Payload->SetStringField(TEXT("name"), EmitterName + TEXT("_Missing"));
    Payload->SetStringField(TEXT("template"), TEXT("NoSuchTemplate"));
    InvokeHandlerWithCapture(TEXT("niagara.create_emitter"), Payload, Capture);
    TestEqual(TEXT("unknown template refused"), Capture.ErrorCode, FString(TEXT("ASSET_NOT_FOUND")));

    Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("name"), SystemName);
    Payload->SetStringField(TEXT("savePath"), Folder);
    InvokeHandlerWithCapture(TEXT("niagara.create_system"), Payload, Capture);
    TestTrue(TEXT("system created"), Capture.bSuccess);
    if (!Capture.bSuccess)
    {
        return true;
    }
    const FString SystemPath = Capture.Result->GetStringField(TEXT("systemPath"));
    Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("systemPath"), SystemPath);
    Payload->SetStringField(TEXT("effectTypePath"), EffectTypePath);
    InvokeHandlerWithCapture(TEXT("niagara.set_effect_type"), Payload, Capture);
    TestTrue(FString::Printf(TEXT("assigned: %s"), *Capture.Message), Capture.bSuccess);
    if (Capture.bSuccess)
    {
        TestEqual(TEXT("effect type read back"), Capture.Result->GetStringField(TEXT("effectType")), EffectTypePath);
    }
    return true;
}
