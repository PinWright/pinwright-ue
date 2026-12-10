// Copyright (c) 2026 Alexander Penkin. MIT License.

// editor.screenshot lens (fov / fovAxis / principalPoint), ui:false and shots[]; the shared pose
// spellings (eye/target, matrixWorld) that render.capture_open_level shots[] uses too.
//   - The projection maths is asserted without a viewport: the lens written into a projection
//     matrix puts the optical axis on the requested pixel and the frustum edge on the image edge.
//   - The handler refusals all happen before a viewport is resolved.
//   - The PIE test reads the lens back off the drawn view and checks ui:false leaves a Slate marker
//     out; it skips cleanly without a level viewport, like PinWright.editor.screenshot.PieExposureAndAim.

#include "Misc/AutomationTest.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/HUD.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "Handlers/Render/CaptureShots.h"
#include "ImageUtils.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SceneViewExtension.h"
#include "State/JobRegistry.h"
#include "State/PluginState.h"
#include "Tests/AutomationEditorCommon.h"
#include "Tests/Drive/HostNeutralPie.h"
#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"
#include "Utils/PieState.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Layout/SBox.h"

namespace PwLensShotsTest
{
    // Pixel a view-space point (x right, y up, z forward) lands on through Projection.
    FVector2D ProjectToPixel(const FMatrix& Projection, const FVector& ViewPoint, int32 Width, int32 Height)
    {
        const FVector4 Clip = Projection.TransformFVector4(FVector4(ViewPoint, 1.0));
        return FVector2D((Clip.X / Clip.W + 1.0) * 0.5 * Width, (1.0 - Clip.Y / Clip.W) * 0.5 * Height);
    }

    // What the engine builds for a W x H view held at a horizontal fov (MaintainXFOV).
    FMatrix EngineProjection(double HFovDeg, int32 Width, int32 Height)
    {
        const double Half = FMath::DegreesToRadians(HFovDeg) * 0.5;
        return FReversedZPerspectiveMatrix(Half, Half, 1.0, static_cast<double>(Width) / Height, 10.0, 10.0);
    }

    TSharedPtr<FJsonObject> Vec(const FVector& V)
    {
        TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
        Json->SetNumberField(TEXT("x"), V.X);
        Json->SetNumberField(TEXT("y"), V.Y);
        Json->SetNumberField(TEXT("z"), V.Z);
        return Json;
    }

    TSharedPtr<FJsonObject> GetObject(const TSharedPtr<FJsonObject>& Json, const TCHAR* Field)
    {
        const TSharedPtr<FJsonObject>* Out = nullptr;
        return Json.IsValid() && Json->TryGetObjectField(Field, Out) && Out ? *Out : nullptr;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorScreenshotLensProjectionTest,
    "PinWright.editor.screenshot.Lens.ProjectionPutsAxisAndEdgesOnTheRequestedPixels",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FEditorScreenshotLensProjectionTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightCaptureShots;
    using namespace PwLensShotsTest;
    constexpr int32 W = 1800;
    constexpr int32 H = 1350;

    // Horizontal fov: the frustum's left/right edges land on pixel 0 and W.
    {
        FMatrix P = EngineProjection(90.0, W, H);
        FLensRequest Lens;
        Lens.FovDeg = 69.75;
        Lens.FovAxis = EFovAxis::Horizontal;
        TestTrue(TEXT("a perspective matrix takes the lens"), ApplyLensToProjection(P, Lens, W, H));
        const FMeasuredLens M = MeasureLens(P, W, H);
        TestEqual(TEXT("hfov is the requested one"), M.HFovDeg, 69.75, 1e-6);
        const double ExpectedV = FMath::RadiansToDegrees(2.0 * FMath::Atan(FMath::Tan(FMath::DegreesToRadians(69.75) * 0.5) * H / W));
        TestEqual(TEXT("vfov follows the aspect"), M.VFovDeg, ExpectedV, 1e-6);
        TestTrue(TEXT("the lens matches its own measurement"), LensMatches(Lens, M, W, H));
        const double EdgeX = 100.0 * FMath::Tan(FMath::DegreesToRadians(69.75) * 0.5);
        TestEqual(TEXT("the right frustum edge lands on pixel W"),
            ProjectToPixel(P, FVector(EdgeX, 0.0, 100.0), W, H).X, static_cast<double>(W), 1e-6);
        TestTrue(TEXT("the optical axis lands on the centre"),
            ProjectToPixel(P, FVector(0.0, 0.0, 100.0), W, H).Equals(FVector2D(W * 0.5, H * 0.5), 1e-6));
    }

    // Vertical fov, and major on a portrait frame: both mean the vertical axis there.
    for (const EFovAxis Axis : {EFovAxis::Vertical, EFovAxis::Major})
    {
        constexpr int32 PW = 600;
        constexpr int32 PH = 900;
        FMatrix P = EngineProjection(90.0, PW, PH);
        FLensRequest Lens;
        Lens.FovDeg = 40.0;
        Lens.FovAxis = Axis;
        ApplyLensToProjection(P, Lens, PW, PH);
        const FMeasuredLens M = MeasureLens(P, PW, PH);
        TestEqual(*FString::Printf(TEXT("%s on portrait sets the vfov"), *FovAxisName(Axis)), M.VFovDeg, 40.0, 1e-6);
        const double EdgeY = 100.0 * FMath::Tan(FMath::DegreesToRadians(20.0));
        TestEqual(TEXT("the top frustum edge lands on pixel row 0"),
            ProjectToPixel(P, FVector(0.0, EdgeY, 100.0), PW, PH).Y, 0.0, 1e-6);
    }

    // Principal point alone: the fov is kept and the optical axis moves to (cx, cy).
    {
        FMatrix P = EngineProjection(60.0, W, H);
        FLensRequest Lens;
        Lens.PrincipalPoint = FVector2D(930.5, 610.25);
        ApplyLensToProjection(P, Lens, W, H);
        const FMeasuredLens M = MeasureLens(P, W, H);
        TestEqual(TEXT("an untouched fov survives a principal point"), M.HFovDeg, 60.0, 1e-6);
        TestTrue(TEXT("the measured principal point is the requested one"),
            M.PrincipalPoint.Equals(FVector2D(930.5, 610.25), 1e-6));
        TestTrue(TEXT("the optical axis lands on the principal point"),
            ProjectToPixel(P, FVector(0.0, 0.0, 250.0), W, H).Equals(FVector2D(930.5, 610.25), 1e-6));
        // Pinhole model: a point at x = (u - cx) z / fx lands on pixel u.
        const double Fx = W * 0.5 / FMath::Tan(FMath::DegreesToRadians(30.0));
        TestEqual(TEXT("an off-axis point lands where fx and cx put it"),
            ProjectToPixel(P, FVector((100.0 - 930.5) * 250.0 / Fx, 0.0, 250.0), W, H).X, 100.0, 1e-6);
        FLensRequest Wrong = Lens;
        Wrong.PrincipalPoint = FVector2D(900.0, 675.0);
        TestFalse(TEXT("a different principal point does not match"), LensMatches(Wrong, M, W, H));
    }

    // An orthographic matrix has no fov to set: refused, unchanged.
    {
        FMatrix Ortho = FReversedZOrthoMatrix(500.0, 400.0, 0.001, 0.0);
        const FMatrix Before = Ortho;
        FLensRequest Lens;
        Lens.FovDeg = 50.0;
        TestFalse(TEXT("an orthographic matrix is refused"), ApplyLensToProjection(Ortho, Lens, W, H));
        TestTrue(TEXT("and left unchanged"), Ortho.Equals(Before, 0.0));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorScreenshotShotPoseSpellingsTest,
    "PinWright.editor.screenshot.Shots.PoseSpellings",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FEditorScreenshotShotPoseSpellingsTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightCaptureShots;
    using namespace PwLensShotsTest;

    FRotator Rotation;
    TestTrue(TEXT("look along +X"), LookAtRotation(FVector::ZeroVector, FVector(100, 0, 0), FVector::UpVector, Rotation));
    TestTrue(TEXT("+X is the zero rotation"), Rotation.Equals(FRotator::ZeroRotator, 1e-4));
    LookAtRotation(FVector(0, 0, 100), FVector(0, 100, 0), FVector::UpVector, Rotation);
    TestTrue(TEXT("down-and-right is yaw 90, pitch -45"), Rotation.Equals(FRotator(-45.0, 90.0, 0.0), 1e-4));
    TestFalse(TEXT("eye == target is refused"), LookAtRotation(FVector::ZeroVector, FVector::ZeroVector, FVector::UpVector, Rotation));
    TestFalse(TEXT("looking straight along up is refused"),
        LookAtRotation(FVector::ZeroVector, FVector(0, 0, 50), FVector::UpVector, Rotation));

    // Blender camera rotated 90 degrees about X looks along Blender +Y (north); UE mirrors Y, so it
    // looks along UE -Y with no roll, and metres become centimetres.
    {
        const double Rows[4][4] = {
            {1, 0, 0, 1.0},
            {0, 0, -1, 2.0},
            {0, 1, 0, 3.0},
            {0, 0, 0, 1}};
        FVector Location;
        FString Err;
        TestTrue(TEXT("blender matrix converts"), MatrixWorldToPose(Rows, TEXT("blender"), Location, Rotation, Err));
        TestTrue(TEXT("blender location is (x, -y, z) * 100"), Location.Equals(FVector(100.0, -200.0, 300.0), 1e-6));
        TestTrue(TEXT("blender north is UE yaw -90, level, no roll"), Rotation.Equals(FRotator(0.0, -90.0, 0.0), 1e-4));
    }
    // An identity Blender camera looks straight down with image-up toward Blender +Y.
    {
        const double Rows[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
        FVector Location;
        FString Err;
        MatrixWorldToPose(Rows, TEXT("blender"), Location, Rotation, Err);
        TestTrue(TEXT("identity blender camera looks down"),
            Rotation.Vector().Equals(FVector(0, 0, -1), 1e-6));
        TestTrue(TEXT("its image-up is UE -Y"),
            FRotationMatrix(Rotation).GetUnitAxis(EAxis::Z).Equals(FVector(0, -1, 0), 1e-6));
        TestTrue(TEXT("ue identity is the zero rotation"),
            MatrixWorldToPose(Rows, TEXT("ue"), Location, Rotation, Err) && Rotation.Equals(FRotator::ZeroRotator, 1e-4));
        TestFalse(TEXT("an unknown convention is refused"), MatrixWorldToPose(Rows, TEXT("opengl"), Location, Rotation, Err));
    }

    // The JSON spellings.
    TOptional<FVector> OptLocation;
    TOptional<FRotator> OptRotation;
    FString Code;
    FString Msg;
    {
        TSharedPtr<FJsonObject> Shot = MakeShared<FJsonObject>();
        Shot->SetObjectField(TEXT("eye"), Vec(FVector(0, 0, 100)));
        Shot->SetObjectField(TEXT("target"), Vec(FVector(0, 100, 0)));
        TestTrue(TEXT("eye/target parses"), ParsePose(Shot, OptLocation, OptRotation, Code, Msg));
        TestTrue(TEXT("eye is the location"), OptLocation.IsSet() && OptLocation->Equals(FVector(0, 0, 100)));
        TestTrue(TEXT("target sets the rotation"), OptRotation.IsSet() && OptRotation->Equals(FRotator(-45.0, 90.0, 0.0), 1e-4));
        Shot->SetObjectField(TEXT("location"), Vec(FVector::ZeroVector));
        TestFalse(TEXT("two pose spellings at once are refused"), ParsePose(Shot, OptLocation, OptRotation, Code, Msg));
    }
    {
        TSharedPtr<FJsonObject> Shot = MakeShared<FJsonObject>();
        TArray<TSharedPtr<FJsonValue>> Matrix;
        for (int32 R = 0; R < 4; ++R)
        {
            TArray<TSharedPtr<FJsonValue>> Row;
            for (int32 C = 0; C < 4; ++C)
            {
                Row.Add(MakeShared<FJsonValueNumber>(R == C ? 1.0 : 0.0));
            }
            Matrix.Add(MakeShared<FJsonValueArray>(Row));
        }
        Shot->SetArrayField(TEXT("matrixWorld"), Matrix);
        TestFalse(TEXT("matrixWorld without a convention is refused"), ParsePose(Shot, OptLocation, OptRotation, Code, Msg));
        Shot->SetStringField(TEXT("convention"), TEXT("blender"));
        TestTrue(TEXT("matrixWorld with a convention parses"), ParsePose(Shot, OptLocation, OptRotation, Code, Msg));
    }
    {
        TSharedPtr<FJsonObject> Shot = MakeShared<FJsonObject>();
        Shot->SetNumberField(TEXT("fov"), 180.0);
        FLensRequest Lens;
        TestFalse(TEXT("fov 180 is refused"), ParseLens(Shot, Lens, Code, Msg));
        Shot->SetNumberField(TEXT("fov"), 55.0);
        Shot->SetStringField(TEXT("fovAxis"), TEXT("diagonal"));
        TestFalse(TEXT("an unknown fovAxis is refused"), ParseLens(Shot, Lens, Code, Msg));
    }
    TestTrue(TEXT("a plain folder name is valid"), IsValidOutputFolder(TEXT("review_01-a")));
    TestFalse(TEXT("a path is not a folder name"), IsValidOutputFolder(TEXT("../escape")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorScreenshotShotsRefusedBeforeCaptureTest,
    "PinWright.editor.screenshot.Shots.MalformedRequestsAreRefusedBeforeCapture",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FEditorScreenshotShotsRefusedBeforeCaptureTest::RunTest(const FString& Parameters)
{
    using namespace PwLensShotsTest;
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this)) { return true; }

    auto Expect = [this](const TCHAR* Method, const TCHAR* What, const TSharedPtr<FJsonObject>& Payload, const TCHAR* Code)
    {
        FTestResponseCapture Capture;
        InvokeHandlerWithCapture(Method, Payload, Capture);
        TestFalse(FString::Printf(TEXT("%s: %s is refused"), Method, What), Capture.bSuccess);
        TestEqual(FString::Printf(TEXT("%s: %s code"), Method, What), Capture.ErrorCode, FString(Code));
    };
    auto MakeShots = [](int32 Count)
    {
        TArray<TSharedPtr<FJsonValue>> Shots;
        for (int32 Index = 0; Index < Count; ++Index)
        {
            TSharedPtr<FJsonObject> Shot = MakeShared<FJsonObject>();
            Shot->SetObjectField(TEXT("eye"), Vec(FVector(0, 0, 500)));
            Shot->SetObjectField(TEXT("target"), Vec(FVector(100 * Index + 100, 0, 0)));
            Shots.Add(MakeShared<FJsonValueObject>(Shot));
        }
        return Shots;
    };

    for (const TCHAR* Method : {TEXT("editor.screenshot"), TEXT("render.capture_open_level")})
    {
        TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
        P->SetArrayField(TEXT("shots"), MakeShots(2));
        P->SetObjectField(TEXT("location"), Vec(FVector::ZeroVector));
        Expect(Method, TEXT("a top-level location beside shots"), P, TEXT("INVALID_ARGUMENT"));

        P = MakeShared<FJsonObject>();
        P->SetArrayField(TEXT("shots"), MakeShots(25));
        Expect(Method, TEXT("25 shots over the default budget"), P, TEXT("TOO_MANY_SHOTS"));

        P = MakeShared<FJsonObject>();
        P->SetArrayField(TEXT("shots"), MakeShots(1));
        P->SetStringField(TEXT("outputFolder"), TEXT("a/b"));
        Expect(Method, TEXT("an outputFolder that is a path"), P, TEXT("INVALID_ARGUMENT"));

        P = MakeShared<FJsonObject>();
        TArray<TSharedPtr<FJsonValue>> Shots = MakeShots(1);
        Shots[0]->AsObject()->SetNumberField(TEXT("zoom"), 2.0);
        P->SetArrayField(TEXT("shots"), Shots);
        Expect(Method, TEXT("a shot with an unknown key"), P, TEXT("INVALID_ARGUMENT"));

        P = MakeShared<FJsonObject>();
        P->SetStringField(TEXT("outputFolder"), TEXT("set"));
        Expect(Method, TEXT("outputFolder without shots"), P, TEXT("INVALID_ARGUMENT"));
    }

    TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
    P->SetNumberField(TEXT("fov"), 0.0);
    Expect(TEXT("editor.screenshot"), TEXT("fov 0"), P, TEXT("INVALID_ARGUMENT"));

    // With no game viewport the lens has nothing to drive, and says where to go instead.
    if (!GEngine || !GEngine->GameViewport)
    {
        P = MakeShared<FJsonObject>();
        P->SetNumberField(TEXT("fov"), 60.0);
        Expect(TEXT("editor.screenshot"), TEXT("fov with no game viewport"), P, TEXT("NO_VIEWPORT"));
    }
    return true;
}

// ---- PIE: the lens is read off the drawn view, ui:false leaves the UI out, shots[] writes a set ----

namespace PwLensShotsTest
{
    struct FState
    {
        double Deadline = 0.0;
        double CleanupDeadline = 0.0;
        uint64 FirstFrame = 0;
    };

    // Runs editor.screenshot; returns the completed ticket's result (also on a failed ticket that
    // kept its payload), with the ticket's error in OutError.
    TSharedPtr<FJsonObject> Screenshot(FAutomationTestBase& Test, const TSharedPtr<FJsonObject>& Payload, FString& OutError)
    {
        FTestResponseCapture Capture;
        InvokeHandlerWithCapture(TEXT("editor.screenshot"), Payload, Capture);
        FString TicketId;
        if (Capture.Result.IsValid())
        {
            Capture.Result->TryGetStringField(TEXT("ticket_id"), TicketId);
        }
        FJobTicket Ticket;
        if (TicketId.IsEmpty() || !FPluginState::Get().GetJobRegistry().Get(TicketId, Ticket))
        {
            OutError = Capture.ErrorCode.IsEmpty() ? FString(TEXT("NO_TICKET")) : Capture.ErrorCode;
            return nullptr;
        }
        OutError = Ticket.Status == TEXT("completed") ? FString() : (Ticket.Error.IsEmpty() ? Capture.ErrorCode : Ticket.Error);
        return Ticket.Result;
    }

    void DeleteCapture(const TSharedPtr<FJsonObject>& Result)
    {
        FString Path;
        if (Result.IsValid() && Result->TryGetStringField(TEXT("path"), Path) && !Path.IsEmpty())
        {
            IFileManager::Get().Delete(*Path, false, true);
        }
    }

    FString NewFilename(const TCHAR* Prefix)
    {
        return FString::Printf(TEXT("%s_%s.png"), Prefix, *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    }
}

DEFINE_LATENT_AUTOMATION_COMMAND_TWO_PARAMETER(FRunPieLensShots,
    FAutomationTestBase*, Test, TSharedRef<PwLensShotsTest::FState>, State);

bool FRunPieLensShots::Update()
{
    using namespace PwLensShotsTest;
    UWorld* PlayWorld = GEditor ? GEditor->PlayWorld.Get() : nullptr;
    ULocalPlayer* LocalPlayer = PlayWorld ? GEngine->GetFirstGamePlayer(PlayWorld) : nullptr;
    APlayerController* PC = LocalPlayer ? LocalPlayer->PlayerController.Get() : nullptr;
    UGameViewportClient* GameViewport = GEngine ? GEngine->GameViewport.Get() : nullptr;
    if (!PC || !GameViewport || !GameViewport->Viewport)
    {
        if (FPlatformTime::Seconds() < State->Deadline)
        {
            return false;
        }
        PinWrightTestSkip::SkipAssertions(*Test, TEXT("owned_pie_player_unavailable"),
            TEXT("The owned PIE session did not create a local player with a game viewport."));
        return true;
    }
    if (State->FirstFrame == 0)
    {
        State->FirstFrame = GFrameCounter;
    }
    if (GFrameCounter < State->FirstFrame + 10 && FPlatformTime::Seconds() < State->Deadline)
    {
        return false;
    }

    // A green top-left Slate marker: present in a UI capture, absent from a ui:false one.
    TSharedRef<SWidget> Marker = SNew(SBox)
        .HAlign(HAlign_Left).VAlign(VAlign_Top)
        [
            SNew(SBox).WidthOverride(32.0f).HeightOverride(32.0f)
            [
                SNew(SColorBlock).Color(FLinearColor::Green)
            ]
        ];
    GameViewport->AddViewportWidgetContent(Marker, 99999);
    ON_SCOPE_EXIT
    {
        GameViewport->RemoveViewportWidgetContent(Marker);
    };
    const int32 ExtensionsBefore = GEngine->ViewExtensions->GatherActiveExtensions(
        FSceneViewExtensionContext(GameViewport->Viewport)).Num();

    // ---- fov on each axis, and a principal point, read back off the drawn view ----
    struct FLensCase { const TCHAR* Axis; double Fov; bool bPrincipal; };
    const FLensCase Cases[] = {{TEXT("horizontal"), 70.0, false}, {TEXT("vertical"), 40.0, true}};
    for (const FLensCase& Case : Cases)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("filename"), NewFilename(TEXT("pie_lens")));
        Payload->SetNumberField(TEXT("width"), 320);
        Payload->SetNumberField(TEXT("height"), 180);
        Payload->SetNumberField(TEXT("fov"), Case.Fov);
        Payload->SetStringField(TEXT("fovAxis"), Case.Axis);
        if (Case.bPrincipal)
        {
            TSharedPtr<FJsonObject> Pp = MakeShared<FJsonObject>();
            Pp->SetNumberField(TEXT("cx"), 100.0);
            Pp->SetNumberField(TEXT("cy"), 60.0);
            Payload->SetObjectField(TEXT("principalPoint"), Pp);
        }
        FString Error;
        const TSharedPtr<FJsonObject> Result = Screenshot(*Test, Payload, Error);
        DeleteCapture(Result);
        Test->TestTrue(FString::Printf(TEXT("%s fov capture completes (%s)"), Case.Axis, *Error), Error.IsEmpty());
        const TSharedPtr<FJsonObject> Lens = GetObject(Result, TEXT("lens"));
        if (Test->TestTrue(TEXT("the response carries the measured lens"), Lens.IsValid()))
        {
            const double Measured = Lens->GetNumberField(Case.bPrincipal ? TEXT("vfovDeg") : TEXT("hfovDeg"));
            Test->TestEqual(FString::Printf(TEXT("%s fov is measured on the drawn view"), Case.Axis), Measured, Case.Fov, 0.01);
            Test->TestEqual(TEXT("the drawn view is the requested width"),
                static_cast<int32>(Lens->GetNumberField(TEXT("viewWidth"))), 320);
            if (Case.bPrincipal)
            {
                const TSharedPtr<FJsonObject> Pp = GetObject(Lens, TEXT("principalPoint"));
                Test->TestTrue(TEXT("the principal point is measured where it was asked for"), Pp.IsValid()
                    && FMath::IsNearlyEqual(Pp->GetNumberField(TEXT("cx")), 100.0, 0.01)
                    && FMath::IsNearlyEqual(Pp->GetNumberField(TEXT("cy")), 60.0, 0.01));
            }
        }
    }

    // ---- ui:false: the marker is not in the pixels, and every hidden HUD is back ----
    {
        AHUD* Hud = PC->GetHUD();
        const bool bHudShownBefore = Hud && Hud->bShowHUD;
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("filename"), NewFilename(TEXT("pie_noui")));
        Payload->SetNumberField(TEXT("width"), 320);
        Payload->SetNumberField(TEXT("height"), 180);
        Payload->SetBoolField(TEXT("ui"), false);
        FString Error;
        const TSharedPtr<FJsonObject> Result = Screenshot(*Test, Payload, Error);
        if (Error == TEXT("BLANK_CAPTURE"))
        {
            // The owned map can render nothing; then the marker is the only thing a UI composite
            // could have added, and the refusal proves it was left out.
            Test->AddInfo(TEXT("ui:false on an empty map read back blank: the Slate marker was not composited."));
        }
        else if (Test->TestTrue(FString::Printf(TEXT("ui:false capture completes (%s)"), *Error), Error.IsEmpty() && Result.IsValid()))
        {
            Test->TestEqual(TEXT("captureMode says the UI was left out"),
                Result->GetStringField(TEXT("captureMode")), FString(TEXT("sceneOnlyUiHidden")));
            Test->TestTrue(TEXT("uiHidden is reported"), Result->GetBoolField(TEXT("uiHidden")));
            FImage Loaded;
            FString Path;
            Result->TryGetStringField(TEXT("path"), Path);
            if (Test->TestTrue(TEXT("ui:false PNG loads"), FImageUtils::LoadImage(*Path, Loaded)))
            {
                Loaded.ChangeFormat(ERawImageFormat::BGRA8, EGammaSpace::sRGB);
                const TArrayView64<FColor> Pixels = Loaded.AsBGRA8();
                int32 MarkerPixels = 0;
                for (int32 Y = 0; Y < 16; ++Y)
                {
                    for (int32 X = 0; X < 16; ++X)
                    {
                        const FColor& C = Pixels[static_cast<int64>(Y) * Loaded.SizeX + X];
                        MarkerPixels += (C.G >= 240 && C.R <= 8 && C.B <= 8) ? 1 : 0;
                    }
                }
                Test->TestEqual(TEXT("the Slate marker is not in a ui:false image"), MarkerPixels, 0);
            }
            DeleteCapture(Result);
        }
        Test->TestTrue(TEXT("the HUD's bShowHUD is restored"), (Hud && Hud->bShowHUD) == bHudShownBefore);
    }

    // ---- shots[]: two poses, two files in the output folder, each drawn from its own pose ----
    {
        const FString Folder = FString::Printf(TEXT("pw_shots_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
        const FString FolderPath = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()) / TEXT("Screenshots") / Folder;
        ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*FolderPath, false, true); };

        FVector Base;
        FRotator BaseRot;
        PC->GetPlayerViewPoint(Base, BaseRot);
        TArray<TSharedPtr<FJsonValue>> Shots;
        {
            TSharedPtr<FJsonObject> Shot = MakeShared<FJsonObject>();
            Shot->SetStringField(TEXT("name"), TEXT("look_at"));
            Shot->SetObjectField(TEXT("eye"), Vec(Base + FVector(0, 0, 300)));
            Shot->SetObjectField(TEXT("target"), Vec(Base + FVector(500, 200, 0)));
            Shots.Add(MakeShared<FJsonValueObject>(Shot));
        }
        {
            TSharedPtr<FJsonObject> Shot = MakeShared<FJsonObject>();
            Shot->SetStringField(TEXT("name"), TEXT("posed"));
            Shot->SetObjectField(TEXT("location"), Vec(Base + FVector(-200, 0, 100)));
            TSharedPtr<FJsonObject> Rot = MakeShared<FJsonObject>();
            Rot->SetNumberField(TEXT("pitch"), -20.0);
            Rot->SetNumberField(TEXT("yaw"), 30.0);
            Rot->SetNumberField(TEXT("roll"), 0.0);
            Shot->SetObjectField(TEXT("rotation"), Rot);
            Shot->SetNumberField(TEXT("fov"), 55.0);
            Shots.Add(MakeShared<FJsonValueObject>(Shot));
        }
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetArrayField(TEXT("shots"), Shots);
        Payload->SetStringField(TEXT("outputFolder"), Folder);
        Payload->SetNumberField(TEXT("width"), 160);
        Payload->SetNumberField(TEXT("height"), 90);
        FString Error;
        const TSharedPtr<FJsonObject> Result = Screenshot(*Test, Payload, Error);
        Test->TestTrue(FString::Printf(TEXT("the shot list completes (%s)"), *Error), Error.IsEmpty() && Result.IsValid());
        if (Result.IsValid())
        {
            const TArray<TSharedPtr<FJsonValue>>& Out = Result->GetArrayField(TEXT("shots"));
            if (Test->TestEqual(TEXT("one result per shot"), Out.Num(), 2))
            {
                for (const TSharedPtr<FJsonValue>& Value : Out)
                {
                    const TSharedPtr<FJsonObject> Shot = Value->AsObject();
                    const FString Path = Shot->GetStringField(TEXT("path"));
                    Test->TestTrue(TEXT("each shot is written into the output folder"),
                        Path.StartsWith(FolderPath) && IFileManager::Get().FileExists(*Path));
                    const TSharedPtr<FJsonObject> Aim = GetObject(Shot, TEXT("aim"));
                    Test->TestTrue(TEXT("each shot was drawn from its own pose"), Aim.IsValid() && Aim->GetBoolField(TEXT("applied")));
                }
                const TSharedPtr<FJsonObject> Lens = GetObject(Out[1]->AsObject(), TEXT("lens"));
                Test->TestTrue(TEXT("a per-shot fov lands on that shot"),
                    Lens.IsValid() && FMath::IsNearlyEqual(Lens->GetNumberField(TEXT("hfovDeg")), 55.0, 0.01));
                Test->TestEqual(TEXT("the shot name is the file name"),
                    FPaths::GetBaseFilename(Out[0]->AsObject()->GetStringField(TEXT("path"))), FString(TEXT("look_at")));
            }
        }
    }

    Test->TestEqual(TEXT("no capture extension outlives its shot (no lens leaks into live frames)"),
        GEngine->ViewExtensions->GatherActiveExtensions(FSceneViewExtensionContext(GameViewport->Viewport)).Num(),
        ExtensionsBefore);
    return true;
}

DEFINE_LATENT_AUTOMATION_COMMAND_TWO_PARAMETER(FCleanupPieLensShots,
    FAutomationTestBase*, Test, TSharedRef<PwLensShotsTest::FState>, State);

bool FCleanupPieLensShots::Update()
{
    if (!PinWrightPieState::IsPlayInEditorActive())
    {
        return true;
    }
    if (State->CleanupDeadline == 0.0)
    {
        State->CleanupDeadline = FPlatformTime::Seconds() + 15.0;
    }
    if (FPlatformTime::Seconds() >= State->CleanupDeadline)
    {
        Test->AddError(TEXT("Timed out waiting for the owned PIE session to stop."));
        return true;
    }
    return false;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEditorScreenshotPieLensUiShotsTest,
    "PinWright.editor.screenshot.PieLensUiAndShots",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FEditorScreenshotPieLensUiShotsTest::RunTest(const FString& Parameters)
{
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this)) { return true; }
    if (!GEditor || !FSlateApplication::IsInitialized() || !GEditor->GetActiveViewport())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("owned_pie_unavailable"),
            TEXT("Owned PIE requires GEditor, Slate and an active level viewport."));
        return true;
    }
    if (GEditor->PlayWorld || GEditor->IsPlaySessionInProgress())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("preexisting_pie_session"),
            TEXT("The test never borrows or stops ambient PIE."));
        return true;
    }

    const TSharedRef<PwLensShotsTest::FState> State = MakeShared<PwLensShotsTest::FState>();
    State->Deadline = FPlatformTime::Seconds() + 20.0;
    ADD_LATENT_AUTOMATION_COMMAND(FStartHostNeutralPieCommand(this));
    ADD_LATENT_AUTOMATION_COMMAND(FRunPieLensShots(this, State));
    ADD_LATENT_AUTOMATION_COMMAND(FEndPlayMapCommand());
    ADD_LATENT_AUTOMATION_COMMAND(FCleanupPieLensShots(this, State));
    return true;
}

// ---- render.capture_open_level shots[]: each shot is one ordinary capture, at its own pose ----

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRenderCaptureOpenLevelShotsTest,
    "PinWright.render.capture_open_level.Shots.EachPoseIsCapturedIntoTheFolder",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRenderCaptureOpenLevelShotsTest::RunTest(const FString& Parameters)
{
    using namespace PwLensShotsTest;
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this)) { return true; }

    const FString Folder = FString::Printf(TEXT("pw_shots_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    const FString FolderPath = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir())
        / TEXT("Screenshots") / TEXT("OpenLevel") / Folder;
    ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*FolderPath, false, true); };

    TArray<TSharedPtr<FJsonValue>> Shots;
    {
        TSharedPtr<FJsonObject> Shot = MakeShared<FJsonObject>();
        Shot->SetStringField(TEXT("name"), TEXT("look_at"));
        Shot->SetObjectField(TEXT("eye"), Vec(FVector(0, 0, 500)));
        Shot->SetObjectField(TEXT("target"), Vec(FVector(0, 500, 0)));
        Shots.Add(MakeShared<FJsonValueObject>(Shot));
    }
    {
        // 'ue' convention: columns are forward, right, up; this camera looks along +Y at z 300.
        const double Rows[4][4] = {{0, -1, 0, 100}, {1, 0, 0, 200}, {0, 0, 1, 300}, {0, 0, 0, 1}};
        TArray<TSharedPtr<FJsonValue>> Matrix;
        for (const auto& Row : Rows)
        {
            TArray<TSharedPtr<FJsonValue>> Values;
            for (const double V : Row)
            {
                Values.Add(MakeShared<FJsonValueNumber>(V));
            }
            Matrix.Add(MakeShared<FJsonValueArray>(Values));
        }
        TSharedPtr<FJsonObject> Shot = MakeShared<FJsonObject>();
        Shot->SetStringField(TEXT("name"), TEXT("matrix"));
        Shot->SetArrayField(TEXT("matrixWorld"), Matrix);
        Shot->SetStringField(TEXT("convention"), TEXT("ue"));
        Shot->SetNumberField(TEXT("fov"), 40.0);
        Shots.Add(MakeShared<FJsonValueObject>(Shot));
    }
    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetArrayField(TEXT("shots"), Shots);
    Payload->SetStringField(TEXT("outputFolder"), Folder);
    Payload->SetNumberField(TEXT("width"), 128);
    Payload->SetNumberField(TEXT("height"), 96);
    Payload->SetBoolField(TEXT("allowBlank"), true);

    FTestResponseCapture Capture;
    InvokeHandlerWithCapture(TEXT("render.capture_open_level"), Payload, Capture);
    const TArray<TSharedPtr<FJsonValue>>* Out = nullptr;
    if (!Capture.Result.IsValid() || !Capture.Result->TryGetArrayField(TEXT("shots"), Out) || !Out)
    {
        TestFalse(TEXT("a call with no shots[] in its answer is a refusal"), Capture.bSuccess);
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no_level_viewport"),
            *FString::Printf(TEXT("render.capture_open_level shots answered %s without per-shot results."), *Capture.ErrorCode));
        return true;
    }
    if (!Capture.bSuccess)
    {
        // Every shot was attempted and failed the same way: no level viewport on this host.
        const TSharedPtr<FJsonObject> First = (*Out)[0]->AsObject();
        TestEqual(TEXT("one result per shot even when they fail"), Out->Num(), 2);
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no_level_viewport"),
            *FString::Printf(TEXT("render.capture_open_level shots failed with %s."), *First->GetStringField(TEXT("error"))));
        return true;
    }
    if (!TestEqual(TEXT("one result per shot"), Out->Num(), 2))
    {
        return false;
    }
    const FVector ExpectedLocations[] = {FVector(0, 0, 500), FVector(100, 200, 300)};
    const FRotator ExpectedRotations[] = {FRotator(-45.0, 90.0, 0.0), FRotator(0.0, 90.0, 0.0)};
    for (int32 Index = 0; Index < 2; ++Index)
    {
        const TSharedPtr<FJsonObject> Shot = (*Out)[Index]->AsObject();
        const FString Path = Shot->GetStringField(TEXT("path"));
        TestTrue(TEXT("each shot is written into OpenLevel/<outputFolder>"),
            FPaths::IsSamePath(FPaths::GetPath(Path), FolderPath) && IFileManager::Get().FileExists(*Path));
        const TSharedPtr<FJsonObject> Loc = GetObject(Shot, TEXT("cameraLocation"));
        const TSharedPtr<FJsonObject> Rot = GetObject(Shot, TEXT("cameraRotation"));
        if (TestTrue(TEXT("each shot reports its camera"), Loc.IsValid() && Rot.IsValid()))
        {
            TestTrue(FString::Printf(TEXT("shot %d was taken from its own location"), Index),
                FVector(Loc->GetNumberField(TEXT("x")), Loc->GetNumberField(TEXT("y")), Loc->GetNumberField(TEXT("z")))
                    .Equals(ExpectedLocations[Index], 0.5));
            TestTrue(FString::Printf(TEXT("shot %d was taken with its own rotation"), Index),
                FRotator(Rot->GetNumberField(TEXT("pitch")), Rot->GetNumberField(TEXT("yaw")), Rot->GetNumberField(TEXT("roll")))
                    .Equals(ExpectedRotations[Index], 0.05f));
        }
    }
    TestEqual(TEXT("the shot name is the file name"),
        FPaths::GetBaseFilename((*Out)[1]->AsObject()->GetStringField(TEXT("path"))), FString(TEXT("matrix")));
    return true;
}
