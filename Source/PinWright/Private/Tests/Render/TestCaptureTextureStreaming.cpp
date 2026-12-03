// Copyright (c) 2026 Alexander Penkin. MIT License.

// The viewport block of every capture that ran WaitForCaptureContent (the level viewport and
// render.capture_actor_preview) reports the pre-capture texture streaming wait,
// and warns only when requests were still in flight or textures still compiling: a frame drawn
// with low mips looks like a blurry asset, so the response must say which one it is.

#include "Misc/AutomationTest.h"

#include "Handlers/Render/PreviewViewportCaptureUtils.h"

#include "Dom/JsonObject.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCaptureTextureStreamingReportTest,
    "PinWright.render.texture_streaming.ViewportBlockReportsTheWait",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCaptureTextureStreamingReportTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightRenderCapture;

    {
        FViewportCaptureOutput Capture;
        Capture.bCaptureContentWaitMeasured = true;
        Capture.bTextureStreamingEnabled = true;
        Capture.TextureStreamingMs = 12.0;
        const TSharedPtr<FJsonObject> Streaming =
            MakeViewportInfoObject(Capture)->GetObjectField(TEXT("textureStreaming"));
        TestTrue(TEXT("enabled is reported"), Streaming->GetBoolField(TEXT("enabled")));
        TestEqual(TEXT("waitMs is reported"), Streaming->GetNumberField(TEXT("waitMs")), 12.0);
        TestFalse(TEXT("no streamingWarning once everything streamed in"),
            Streaming->HasField(TEXT("streamingWarning")));
    }

    {
        FViewportCaptureOutput Capture;
        Capture.bCaptureContentWaitMeasured = true;
        Capture.bTextureStreamingEnabled = true;
        Capture.TextureStreamingPending = 4;
        const TSharedPtr<FJsonObject> Streaming =
            MakeViewportInfoObject(Capture)->GetObjectField(TEXT("textureStreaming"));
        TestEqual(TEXT("pendingRequests is reported"),
            static_cast<int32>(Streaming->GetNumberField(TEXT("pendingRequests"))), 4);
        TestTrue(TEXT("requests still in flight carry a streamingWarning"),
            Streaming->HasField(TEXT("streamingWarning")));
    }

    {
        FViewportCaptureOutput Capture;
        Capture.bCaptureContentWaitMeasured = true;
        Capture.bTextureStreamingEnabled = true;
        Capture.AssetsCompiling = 2;
        const TSharedPtr<FJsonObject> Streaming =
            MakeViewportInfoObject(Capture)->GetObjectField(TEXT("textureStreaming"));
        TestEqual(TEXT("assetsCompiling is reported"),
            static_cast<int32>(Streaming->GetNumberField(TEXT("assetsCompiling"))), 2);
        TestTrue(TEXT("assets still compiling carry a streamingWarning"),
            Streaming->HasField(TEXT("streamingWarning")));
    }

    {
        FViewportCaptureOutput Capture;
        TestFalse(TEXT("a capture that ran no content wait publishes no streaming block"),
            MakeViewportInfoObject(Capture)->HasField(TEXT("textureStreaming")));
    }
    return true;
}
