// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

#include "CoreMinimal.h"
#include "Handlers/Render/PreviewViewportCaptureUtils.h"

class FHandlerContext;
class FJsonObject;
class UWorld;

namespace PinWrightOpenLevelCapture
{
    struct FWorldMatchDecision
    {
        bool bAllowed = false;
        bool bViewportIsPieWorld = false;
        bool bMapsMatch = false;
        FString ErrorCode;
        FString Reason;
        FString EditorMapName;
        FString ViewportMapName;
    };

    using FSuccessDecorator = TFunction<void(
        const PinWrightRenderCapture::FViewportCaptureOutput&,
        const TSharedPtr<FJsonObject>&)>;

    FWorldMatchDecision EvaluateViewportWorldMatch(
        const UWorld* EditorWorld, const UWorld* ViewportWorld, bool bAllowPieWorld);

    // The `pieWorldWarning` text: non-empty only when PIE worlds are live and this capture was of
    // the EDITOR world, so none of the live PIE actors are in the frame.
    FString MakePieWorldWarning(bool bCapturedPieWorld, int32 LivePieWorldCount);

    bool Handle(FHandlerContext& Ctx);
    // Subdirectory is under Saved/Screenshots; `shots` with an outputFolder passes OpenLevel/<folder>.
    bool Handle(FHandlerContext& Ctx,
        const PinWrightRenderCapture::FViewportCaptureHooks& Hooks,
        const FSuccessDecorator& DecorateSuccess,
        const FString& Subdirectory = TEXT("OpenLevel"));
}
