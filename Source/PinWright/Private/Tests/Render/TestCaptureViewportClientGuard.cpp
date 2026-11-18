// Copyright (c) 2026 Alexander Penkin. MIT License.

// CaptureEditorViewportToPng aims the client it is handed and reads back the scene viewport it is
// handed. While PIE plays inside a Level Editor viewport the two come apart: the viewport is drawn
// by the game client and the level client sits on the editor world, so the requested pose never
// reached the pixels and render.capture_open_level returned the game camera as if it were the pose.
// Reproduced without PIE by handing the live level viewport together with a client it is not
// drawn by.

#include "Misc/AutomationTest.h"

#include "Handlers/ErrorCodes.h"
#include "Handlers/Render/PreviewViewportCaptureUtils.h"
#include "Tests/TestSkipReporting.h"

#include "Editor.h"
#include "EditorViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "IAssetViewport.h"
#include "LevelEditor.h"
#include "Modules/ModuleManager.h"
#include "PreviewScene.h"
#include "Slate/SceneViewport.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCaptureViewportClientGuardTest,
    "PinWright.render.capture_open_level.RefusesViewportDrawnByAnotherClient",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCaptureViewportClientGuardTest::RunTest(const FString& Parameters)
{
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this))
    {
        return true;
    }
    FLevelEditorModule* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor"));
    const TSharedPtr<IAssetViewport> ActiveViewport =
        LevelEditor ? LevelEditor->GetFirstActiveViewport() : nullptr;
    const TSharedPtr<FSceneViewport> SceneViewport =
        ActiveViewport.IsValid() ? ActiveViewport->GetSharedActiveViewport() : nullptr;
    if (!GEditor || !FSlateApplication::IsInitialized() || !SceneViewport.IsValid())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-level-viewport"),
            TEXT("Skipped: no active Level Editor viewport."));
        return true;
    }

    FPreviewScene Scene(FPreviewScene::ConstructionValues()
        .SetCreatePhysicsScene(false).SetTransactional(false));
    FEditorViewportClient OtherClient(nullptr, &Scene);
    if (!TestTrue(TEXT("precondition: the viewport is not drawn by the other client"),
            SceneViewport->GetClient() != &OtherClient))
    {
        return false;
    }
    const FVector LocationBefore = OtherClient.GetViewLocation();

    PinWrightRenderCapture::FViewportCaptureRequest Request;
    Request.Width = 64;
    Request.Height = 64;
    Request.ProjectionMode = TEXT("perspective");
    Request.Location = LocationBefore + FVector(1000.0, 0.0, 0.0);
    Request.Rotation = FRotator(-30.0, 45.0, 0.0);
    Request.bLocationProvided = true;
    Request.bRotationProvided = true;
    Request.bAllowBlank = true;

    PinWrightRenderCapture::FViewportCaptureOutput Capture;
    FString Code;
    FString Message;
    TestFalse(TEXT("a capture through a viewport another client draws is refused"),
        PinWrightRenderCapture::CaptureEditorViewportToPng(OtherClient, SceneViewport, Request,
            TEXT("ClientGuardTest"), TEXT("PinWrightTests"), Capture, Code, Message));
    TestEqual(TEXT("refusal code"), Code, FString(ErrorCodes::ERR_PIE_ACTIVE));
    TestTrue(TEXT("the refusal names the recovery"),
        Message.Contains(TEXT("editor.eject")) && Message.Contains(TEXT("editor.screenshot")));
    TestTrue(TEXT("no file was written"), Capture.Path.IsEmpty());
    TestTrue(TEXT("the client was not aimed"), OtherClient.GetViewLocation().Equals(LocationBefore));
    return true;
}
