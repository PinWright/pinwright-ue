// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Utils/ScreenshotUtils.h"

#include "Compat/EngineVersionCompat.h"
#include "Handlers/ErrorCodes.h"
#include "Camera/CameraTypes.h" // FMinimalViewInfo, the aimed view point
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Scene.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/UserInterfaceSettings.h"
#include "Engine/World.h"
#include "GameFramework/HUD.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "ImageUtils.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "PinWrightRuntimeSubsystem.h" // LogPinWrightSubsystem
#include "Rendering/SlateRenderer.h"
#include "RenderingThread.h"
#include "RHI.h" // GIsRHIInitialized, guarding the shared readback flush
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "Slate/SceneViewport.h"
#include "Slate/SGameLayerManager.h"
#include "Slate/WidgetRenderer.h"
#include "TextureResource.h"
#include "UnrealClient.h"
#include "UObject/StrongObjectPtr.h"
#include "Framework/Application/SlateApplication.h"
#include "Layout/Children.h"
#include "Widgets/SWidget.h"
#include "Widgets/SViewport.h"

namespace PinWrightScreenshotUtils
{
namespace
{
    // The stamp a GENERATED screenshot name carries.
    //
    // WHY IT IS NOT JUST A TIMESTAMP. It used to be `%Y%m%d_%H%M%S` alone - one-second
    // resolution and nothing else - while a viewport capture on this machine takes about 60 ms.
    // Two captures issued back to back therefore composed the SAME path, the second
    // FFileHelper::SaveArrayToFile overwrote the first, and BOTH responses returned success with a
    // `path` field: one of them naming a file that by then held the other's pixels. Nothing failed,
    // nothing warned, and every downstream comparison of "shot A vs shot B" silently compared one
    // file with itself. That is how PinWright.render.capture_asset_preview.
    // PinnedCapturesReproduceWithinTolerance measured a same-EV100 difference of 0.000 for weeks -
    // and how, on the one run whose three captures happened to STRADDLE a second boundary, it
    // finally reported 89.134 for both its same-pin and its cross-EV measure: identical because
    // two of the three files were the same file.
    //
    // Milliseconds alone would not close it - two captures can land in one millisecond, and the
    // wall clock can step backwards under NTP or a DST change - so a process-lifetime sequence is
    // appended as well. The sequence is what makes the guarantee unconditional.
    FString GeneratedNameStamp()
    {
        static FThreadSafeCounter Sequence;
        const FDateTime Now = FDateTime::Now();
        return FString::Printf(TEXT("%s_%03d_%04d"),
            *Now.ToString(TEXT("%Y%m%d_%H%M%S")),
            Now.GetMillisecond(),
            Sequence.Increment() % 10000);
    }

    bool ExposureFieldsMatch(
        const FPostProcessSettings& Actual, const FPostProcessSettings& Expected)
    {
        return Actual.bOverride_AutoExposureMethod == Expected.bOverride_AutoExposureMethod
            && Actual.AutoExposureMethod == Expected.AutoExposureMethod
            && Actual.bOverride_AutoExposureApplyPhysicalCameraExposure ==
                Expected.bOverride_AutoExposureApplyPhysicalCameraExposure
            && Actual.AutoExposureApplyPhysicalCameraExposure ==
                Expected.AutoExposureApplyPhysicalCameraExposure
            && Actual.bOverride_CameraISO == Expected.bOverride_CameraISO
            && FMath::IsNearlyEqual(Actual.CameraISO, Expected.CameraISO)
            && Actual.bOverride_CameraShutterSpeed == Expected.bOverride_CameraShutterSpeed
            && FMath::IsNearlyEqual(Actual.CameraShutterSpeed, Expected.CameraShutterSpeed)
            && Actual.bOverride_DepthOfFieldFstop == Expected.bOverride_DepthOfFieldFstop
            && FMath::IsNearlyEqual(Actual.DepthOfFieldFstop, Expected.DepthOfFieldFstop)
            && Actual.bOverride_AutoExposureBias == Expected.bOverride_AutoExposureBias
            && FMath::IsNearlyEqual(Actual.AutoExposureBias, Expected.AutoExposureBias)
            && Actual.bOverride_AutoExposureBiasCurve == Expected.bOverride_AutoExposureBiasCurve
            && Actual.AutoExposureBiasCurve == Expected.AutoExposureBiasCurve;
    }

    // Draw-scoped view extension for the game viewport: pins exposure (when asked), overrides the
    // view point (when aimed), and in every case records what the drawn view actually carried.
    class FGameViewportExposureViewExtension final : public FSceneViewExtensionBase
    {
    public:
        FGameViewportExposureViewExtension(const FAutoRegister& AutoRegister,
            FViewport* InViewport, bool bInPin, float InEv100,
            const TOptional<FVector>& InAimLocation, const TOptional<FRotator>& InAimRotation,
            const PinWrightCaptureShots::FLensRequest& InLens)
            : FSceneViewExtensionBase(AutoRegister)
            , Viewport(InViewport)
            , bPin(bInPin)
            , Ev100(InEv100)
            , AimLocation(InAimLocation)
            , AimRotation(InAimRotation)
            , Lens(InLens)
        {
        }

        virtual void SetupViewFamily(FSceneViewFamily& InViewFamily) override
        {
            if (InViewFamily.RenderTarget == Viewport)
            {
                bObserved = false;
                bAllApplied = true;
                bFamilyApplied = false;
                ViewCount = 0;
                if (!bPin)
                {
                    return;
                }
                // This is the renderer's authoritative fixed-exposure path. Unlike selecting
                // AEM_Manual alone, it cannot be replaced by r.EyeAdaptation.MethodOverride.
                InViewFamily.ExposureSettings.bFixed = true;
                InViewFamily.ExposureSettings.FixedEV100 = Ev100;
                bFamilyApplied = InViewFamily.ExposureSettings.bFixed
                    && FMath::IsNearlyEqual(InViewFamily.ExposureSettings.FixedEV100, Ev100);
            }
        }

        // ULocalPlayer::GetViewPoint runs this after the player camera manager, before the view
        // (and its culling) is built, so the whole frame is drawn from the aimed pose.
        virtual void SetupViewPoint(APlayerController* Player, FMinimalViewInfo& InViewInfo) override
        {
            if (AimLocation.IsSet())
            {
                InViewInfo.Location = AimLocation.GetValue();
            }
            if (AimRotation.IsSet())
            {
                InViewInfo.Rotation = AimRotation.GetValue();
            }
            if (Lens.IsSet())
            {
                // The lens owns the whole frame: no letterbox from a camera's constrained aspect.
                InViewInfo.bConstrainAspectRatio = false;
                const FIntPoint Size = Viewport ? Viewport->GetSizeXY() : FIntPoint::ZeroValue;
                if (Lens.FovDeg.IsSet() && Size.X > 0 && Size.Y > 0)
                {
                    // Horizontal FOV for LOD and culling; the matrix itself is written below.
                    double TanX = 1.0;
                    double TanY = 1.0;
                    PinWrightCaptureShots::ResolveTangents(Lens, Size.X, Size.Y, TanX, TanY);
                    InViewInfo.FOV = static_cast<float>(FMath::RadiansToDegrees(2.0 * FMath::Atan(TanX)));
                }
            }
        }

        // ULocalPlayer::GetProjectionData runs this after the engine built the projection from the
        // view info, so the lens is exact whatever the camera's aspect-ratio axis constraint.
        virtual void SetupViewProjectionMatrix(FSceneViewProjectionData& InOutProjectionData) override
        {
            if (Lens.IsSet())
            {
                const FIntRect Rect = InOutProjectionData.GetViewRect();
                PinWrightCaptureShots::ApplyLensToProjection(
                    InOutProjectionData.ProjectionMatrix, Lens, Rect.Width(), Rect.Height());
            }
        }

        virtual void SetupView(FSceneViewFamily& InViewFamily, FSceneView& InView) override
        {
            if (InViewFamily.RenderTarget != Viewport)
            {
                return;
            }

            if (bPin)
            {
                FPostProcessSettings Expected = InView.FinalPostProcessSettings;
                ApplyFixedEv100ToPostProcessSettings(Expected, Ev100);
                ApplyFixedEv100ToPostProcessSettings(InView.FinalPostProcessSettings, Ev100);
                bAllApplied &= ExposureFieldsMatch(InView.FinalPostProcessSettings, Expected);
            }
            if ((AimLocation.IsSet() || AimRotation.IsSet()) && !bCameraCutSent)
            {
                // The aimed pose is a jump from the live camera: drop temporal history (TAA/TSR,
                // motion blur) on the first aimed view instead of smearing the old pose into it.
                InView.bCameraCut = true;
                bCameraCutSent = true;
            }
            // Measured off the view, not echoed from the request. This extension runs last, so the
            // family override and the view pose are what the renderer receives.
            bFamilyFixed = InViewFamily.ExposureSettings.bFixed;
            FamilyFixedEv100 = InViewFamily.ExposureSettings.FixedEV100;
            ReadbackGain = InView.GetLastEyeAdaptationExposure();
            ViewLocation = InView.ViewLocation;
            ViewRotation = InView.ViewRotation;
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 8, 0)
            const FMatrix& Projection = InView.ViewMatrices.GetViewToClip();
#else
            const FMatrix& Projection = InView.ViewMatrices.GetProjectionMatrix();
#endif
            ViewSize = InView.UnscaledViewRect.Size();
            bPerspective = Projection.M[3][3] == 0.0;
            MeasuredLens = PinWrightCaptureShots::MeasureLens(Projection, ViewSize.X, ViewSize.Y);
            bObserved = true;
            ++ViewCount;
        }

        // Pure virtual through UE 5.5 (ISceneViewExtension gained empty defaults in 5.6). The
        // fixed exposure is applied in SetupViewFamily/SetupView; nothing is done at submit time.
        virtual void BeginRenderViewFamily(FSceneViewFamily& InViewFamily) override {}

        virtual int32 GetPriority() const override
        {
            // Extensions execute from highest to lowest priority. Run last so camera modifiers,
            // stereo devices, and every other extension have already supplied their final blend.
            return MIN_int32;
        }

        bool WasApplied() const
        {
            return bObserved && bAllApplied && bFamilyApplied && ViewCount > 0;
        }
        bool WasObserved() const { return bObserved && ViewCount > 0; }
        int32 GetViewCount() const { return ViewCount; }
        bool IsFamilyFixed() const { return bFamilyFixed; }
        float GetFamilyFixedEv100() const { return FamilyFixedEv100; }
        float GetReadbackGain() const { return ReadbackGain; }
        const FVector& GetViewLocation() const { return ViewLocation; }
        const FRotator& GetViewRotation() const { return ViewRotation; }
        bool IsLensMeasured() const { return WasObserved() && bPerspective; }
        const PinWrightCaptureShots::FMeasuredLens& GetMeasuredLens() const { return MeasuredLens; }
        FIntPoint GetViewSize() const { return ViewSize; }
        bool WasLensApplied() const
        {
            return !Lens.IsSet()
                || (IsLensMeasured() && PinWrightCaptureShots::LensMatches(Lens, MeasuredLens, ViewSize.X, ViewSize.Y));
        }

        // The view was built from the requested pose: 0.1 cm and 0.01 degree tolerances.
        bool WasAimApplied() const
        {
            if (!WasObserved())
            {
                return false;
            }
            const bool bLocationOk = !AimLocation.IsSet()
                || ViewLocation.Equals(AimLocation.GetValue(), 0.1);
            const bool bRotationOk = !AimRotation.IsSet()
                || FMath::RadiansToDegrees(ViewRotation.Quaternion().AngularDistance(
                    AimRotation.GetValue().Quaternion())) <= 0.01;
            return bLocationOk && bRotationOk;
        }

    protected:
        virtual bool IsActiveThisFrame_Internal(
            const FSceneViewExtensionContext& Context) const override
        {
            return Context.Viewport == Viewport;
        }

    private:
        FViewport* Viewport = nullptr;
        bool bPin = false;
        float Ev100 = 0.0f;
        TOptional<FVector> AimLocation;
        TOptional<FRotator> AimRotation;
        PinWrightCaptureShots::FLensRequest Lens;
        bool bObserved = false;
        bool bAllApplied = true;
        bool bFamilyApplied = false;
        bool bCameraCutSent = false;
        int32 ViewCount = 0;
        bool bFamilyFixed = false;
        float FamilyFixedEv100 = 0.0f;
        float ReadbackGain = 0.0f;
        FVector ViewLocation = FVector::ZeroVector;
        FRotator ViewRotation = FRotator::ZeroRotator;
        bool bPerspective = false;
        PinWrightCaptureShots::FMeasuredLens MeasuredLens;
        FIntPoint ViewSize = FIntPoint::ZeroValue;
    };

    // ui:false. Turns off bShowHUD on every local player's AHUD in World and restores exactly the
    // ones it turned off.
    class FScopedHudHide
    {
    public:
        FScopedHudHide(UWorld* World, bool bHide)
        {
            if (!bHide || !World)
            {
                return;
            }
            for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
            {
                APlayerController* PC = It->Get();
                AHUD* Hud = PC && PC->IsLocalController() ? PC->GetHUD() : nullptr;
                if (Hud && Hud->bShowHUD)
                {
                    Hud->bShowHUD = false;
                    Hidden.Add(Hud);
                }
            }
        }
        ~FScopedHudHide()
        {
            for (const TWeakObjectPtr<AHUD>& Hud : Hidden)
            {
                if (Hud.IsValid())
                {
                    Hud->bShowHUD = true;
                }
            }
        }
        int32 Num() const { return Hidden.Num(); }

    private:
        TArray<TWeakObjectPtr<AHUD>> Hidden;
    };

    class FScopedGameViewportSize
    {
    public:
        FScopedGameViewportSize(FSceneViewport* InViewport, FIntPoint DesiredSize)
            : Viewport(InViewport)
            , bRequested(DesiredSize != FIntPoint::ZeroValue)
        {
            if (!Viewport)
            {
                return;
            }
            OriginalSize = Viewport->GetSizeXY();
            bWasFixed = Viewport->HasFixedSize();
            if (!bRequested)
            {
                bApplied = true;
                return;
            }
            if (OriginalSize.X <= 0 || OriginalSize.Y <= 0)
            {
                return;
            }
            if (DesiredSize != OriginalSize)
            {
                Viewport->SetFixedViewportSize(DesiredSize.X, DesiredSize.Y);
                bChanged = true;
            }
            bApplied = Viewport->GetSizeXY() == DesiredSize;
        }

        ~FScopedGameViewportSize()
        {
            Restore();
        }

        bool WasApplied() const { return bApplied; }
        FIntPoint GetOriginalSize() const { return OriginalSize; }
        bool WasOriginallyFixed() const { return bWasFixed; }

        bool Restore()
        {
            if (bRestored)
            {
                return bRestoreSucceeded;
            }
            bRestored = true;
            if (!bRequested)
            {
                bRestoreSucceeded = true;
                return true;
            }
            if (!Viewport)
            {
                bRestoreSucceeded = false;
                return false;
            }
            if (bChanged)
            {
                Viewport->SetFixedViewportSize(OriginalSize.X, OriginalSize.Y);
                if (!bWasFixed)
                {
                    Viewport->SetFixedViewportSize(0, 0);
                }
            }
            bRestoreSucceeded = Viewport->GetSizeXY() == OriginalSize
                && Viewport->HasFixedSize() == bWasFixed;
            return bRestoreSucceeded;
        }

    private:
        FSceneViewport* Viewport = nullptr;
        FIntPoint OriginalSize = FIntPoint::ZeroValue;
        bool bRequested = false;
        bool bWasFixed = false;
        bool bChanged = false;
        bool bApplied = false;
        bool bRestored = false;
        bool bRestoreSucceeded = false;
    };
}

    FString MakeScreenshotFilename(FString RequestedFilename, const FString& DefaultPrefix,
        bool* bOutGenerated)
    {
        if (bOutGenerated)
        {
            *bOutGenerated = false;
        }
        const FString EffectivePrefix = DefaultPrefix.IsEmpty() ? TEXT("Screenshot") : DefaultPrefix;
        if (RequestedFilename.IsEmpty())
        {
            RequestedFilename = FString::Printf(TEXT("%s_%s"),
                *EffectivePrefix, *GeneratedNameStamp());
            if (bOutGenerated)
            {
                *bOutGenerated = true;
            }
        }

        RequestedFilename = FPaths::GetCleanFilename(RequestedFilename);
        if (RequestedFilename.Contains(TEXT("..")) ||
            RequestedFilename.Contains(TEXT("/")) ||
            RequestedFilename.Contains(TEXT("\\")))
        {
            RequestedFilename = FString::Printf(TEXT("%s_%s"),
                *EffectivePrefix, *GeneratedNameStamp());
            if (bOutGenerated)
            {
                *bOutGenerated = true;
            }
        }

        if (!RequestedFilename.EndsWith(TEXT(".png"), ESearchCase::IgnoreCase))
        {
            RequestedFilename += TEXT(".png");
        }

        return RequestedFilename;
    }

    FString MakeScreenshotOutputPath(const FString& RequestedFilename, const FString& DefaultPrefix,
        const FString& Subdirectory, FString& OutFilename)
    {
        // Absolute: ProjectSavedDir() is relative to Engine/Binaries/<Platform> when the project
        // shares a root with the engine, and every caller echoes this path back to the client.
        FString ScreenshotDir =
            FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()) / TEXT("Screenshots");
        if (!Subdirectory.IsEmpty())
        {
            ScreenshotDir /= Subdirectory;
        }

        IFileManager::Get().MakeDirectory(*ScreenshotDir, true);
        bool bGenerated = false;
        OutFilename = MakeScreenshotFilename(RequestedFilename, DefaultPrefix, &bGenerated);
        FString FullPath = ScreenshotDir / OutFilename;
        // A GENERATED name must never land on a file that already exists. The stamp already makes
        // it unique within this process; this closes the two cases the stamp cannot see - a file
        // left by an earlier editor session, and a second editor running against the same
        // checkout (docs/multi-checkout-setup.md). A CALLER-SUPPLIED name is deliberately left
        // alone and still overwrites; the ortho tile grid's `<prefix>_r<row>c<col>.png` depends on
        // that determinism. Disposable pose-list captures instead use generated or GUID names.
        for (int32 Attempt = 0; bGenerated && Attempt < 64
            && IFileManager::Get().FileExists(*FullPath); ++Attempt)
        {
            OutFilename = MakeScreenshotFilename(FString(), DefaultPrefix);
            FullPath = ScreenshotDir / OutFilename;
        }
        return FullPath;
    }

    FString MakeUiScreenshotPath(const FString& RequestedPath, const FString& RequestedFilename,
        FString& OutFilename)
    {
        FString ScreenshotPath = RequestedPath;
        if (ScreenshotPath.IsEmpty())
        {
            ScreenshotPath = FPaths::ProjectSavedDir() / TEXT("Screenshots/WindowsEditor");
        }

        // Filename routes through MakeScreenshotFilename (.png guard + traversal strip,
        // contract in ScreenshotUtils.h); the target directory is the separate RequestedPath.
        OutFilename = MakeScreenshotFilename(RequestedFilename, TEXT(""));

        FString FullPath = FPaths::Combine(ScreenshotPath, OutFilename);
        // Absolute, resolved the way the platform file layer resolves a relative write (against
        // the base dir), so the echoed screenshotPath names the file actually written.
        // MakeStandardFilename produced the ../../../-relative engine form.
        return FPaths::ConvertRelativePathToFull(FullPath);
    }

    void ForceOpaqueAlpha(TArray<FColor>& Bitmap)
    {
        for (FColor& Pixel : Bitmap)
        {
            Pixel.A = 0xFF;
        }
    }

    bool IsBlankReadback(const TArray<FColor>& Bitmap)
    {
        // Contract in ScreenshotUtils.h. An empty bitmap is "nothing read", not "blank" —
        // the size guards at the call sites own that case and report it as CAPTURE_FAILED.
        if (Bitmap.Num() == 0)
        {
            return false;
        }
        for (const FColor& Pixel : Bitmap)
        {
            // FColor::ToPackedARGB() folds all four channels into one comparison, so this
            // bails on the first non-zero byte — a real frame exits on an early pixel and
            // only a genuinely all-zero surface pays the full scan.
            if (Pixel.ToPackedARGB() != 0)
            {
                return false;
            }
        }
        return true;
    }

    bool EncodeBitmapToPng(int32 Width, int32 Height, const TArray<FColor>& Bitmap,
        TArray<uint8>& OutPng)
    {
        OutPng.Reset();

        // FImageUtils::PNGCompressImageArray builds an FImageView over Width*Height pixels
        // without validating the source count, so a bitmap smaller than Width*Height would
        // read out of bounds — reject degenerate/mismatched input up front.
        const int64 PixelCount = static_cast<int64>(Width) * static_cast<int64>(Height);
        if (Width <= 0 || Height <= 0 || Bitmap.Num() < PixelCount)
        {
            return false;
        }

        // Delegate to the engine's canonical FColor(BGRA8) -> PNG encoder — the same path
        // the sibling capture verbs use (e.g. PreviewViewportCaptureUtils, the level-viewport
        // branch of editor.screenshot) — so every FColor -> PNG capture shares one
        // implementation instead of a hand-rolled IImageWrapper SetRaw/GetCompressed dance.
        TArray64<uint8> Png64;
        FImageUtils::PNGCompressImageArray(Width, Height,
            TArrayView64<const FColor>(Bitmap.GetData(), Bitmap.Num()), Png64);
        OutPng = Png64;
        return OutPng.Num() > 0;
    }

    void ApplyFixedEv100ToPostProcessSettings(FPostProcessSettings& Settings, float Ev100)
    {
        Settings.bOverride_AutoExposureMethod = true;
        Settings.AutoExposureMethod = AEM_Manual;
        Settings.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
        Settings.AutoExposureApplyPhysicalCameraExposure = true;
        Settings.bOverride_CameraISO = true;
        Settings.CameraISO = 100.0f;
        Settings.bOverride_DepthOfFieldFstop = true;
        Settings.DepthOfFieldFstop = 1.0f;
        Settings.bOverride_CameraShutterSpeed = true;
        Settings.CameraShutterSpeed = FMath::Exp2(Ev100);
        Settings.bOverride_AutoExposureBias = true;
        Settings.AutoExposureBias = 0.0f;
        Settings.bOverride_AutoExposureBiasCurve = true;
        Settings.AutoExposureBiasCurve = nullptr;
    }

    bool RenderSlateWidgetToSrgbColors(const TSharedRef<SWidget>& Widget, FIntPoint DrawSize,
        float DrawScale, TArray<FColor>& OutColorData, FString& OutErrorCode)
    {
        OutColorData.Reset();
        OutErrorCode.Reset();
        if (DrawSize.X <= 0 || DrawSize.Y <= 0 || !FMath::IsFinite(DrawScale)
            || DrawScale <= 0.0f)
        {
            OutErrorCode = TEXT("PREVIEW_ZERO_SIZE");
            return false;
        }

        TSharedPtr<FWidgetRenderer> WidgetRenderer =
            MakeShared<FWidgetRenderer>(/*bUseGammaCorrection=*/false);
        TStrongObjectPtr<UTextureRenderTarget2D> RenderTarget(FWidgetRenderer::CreateTargetFor(
            FVector2D(DrawSize.X, DrawSize.Y), TF_Bilinear, /*bUseGammaCorrection=*/true));
        if (!RenderTarget.IsValid())
        {
            OutErrorCode = TEXT("RT_CREATE_FAILED");
            return false;
        }

        WidgetRenderer->DrawWidget(RenderTarget.Get(), Widget, DrawScale,
            FVector2D(DrawSize.X, DrawSize.Y), /*DeltaTime=*/0.0f,
            /*bDeferRenderTargetUpdate=*/false);
        FlushRenderingCommands();

        FTextureRenderTargetResource* Resource = RenderTarget->GameThread_GetRenderTargetResource();
        if (!Resource || !Resource->ReadPixels(OutColorData))
        {
            OutColorData.Reset();
            OutErrorCode = ErrorCodes::ERR_READ_PIXELS_FAILED;
            RenderTarget->ReleaseResource();
            return false;
        }
        RenderTarget->ReleaseResource();
        return true;
    }

    TArray<FString> FindWebBrowsersMissingFromOverlay(const TSharedRef<SWidget>& Root,
        FIntPoint DrawSize, float DrawScale, const TArray<FColor>& Overlay)
    {
        // Matched by type name so this util needs nothing from the WebBrowser module.
        static const FName WebBrowserViewType(TEXT("SWebBrowserView"));
        TArray<TSharedRef<SWidget>> Browsers;
        TFunction<void(const TSharedRef<SWidget>&)> Collect = [&](const TSharedRef<SWidget>& Widget)
        {
            if (!Widget->GetVisibility().IsVisible())
            {
                return;
            }
            if (Widget->GetType() == WebBrowserViewType)
            {
                Browsers.Add(Widget);
                return;
            }
            FChildren* Children = Widget->GetChildren();
            for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
            {
                Collect(Children->GetChildAt(Index));
            }
        };
        Collect(Root);

        TArray<FString> Omitted;
        for (const TSharedRef<SWidget>& Browser : Browsers)
        {
            const float Opacity = Browser->GetRenderOpacity();
            Browser->SetRenderOpacity(0.0f);
            TArray<FColor> Without;
            FString IgnoredError;
            const bool bRendered = RenderSlateWidgetToSrgbColors(Root, DrawSize, DrawScale, Without,
                IgnoredError);
            Browser->SetRenderOpacity(Opacity);
            if (bRendered && Without == Overlay)
            {
                Omitted.Add(WebBrowserViewType.ToString());
            }
        }
        return Omitted;
    }

    bool CompositePremultipliedSlateLayer(TArray<FColor>& Scene, const TArray<FColor>& Overlay)
    {
        if (Scene.Num() == 0 || Scene.Num() != Overlay.Num())
        {
            return false;
        }

        for (int32 Index = 0; Index < Scene.Num(); ++Index)
        {
            const float Alpha = static_cast<float>(Overlay[Index].A) / 255.0f;
            const FLinearColor SceneLinear = FLinearColor::FromSRGBColor(Scene[Index]);
            const FLinearColor OverlayLinear = FLinearColor::FromSRGBColor(Overlay[Index]);
            const FLinearColor Composite(
                OverlayLinear.R + SceneLinear.R * (1.0f - Alpha),
                OverlayLinear.G + SceneLinear.G * (1.0f - Alpha),
                OverlayLinear.B + SceneLinear.B * (1.0f - Alpha),
                1.0f);
            Scene[Index] = Composite.ToFColorSRGB();
        }
        return true;
    }

    bool CaptureGameViewportToPngFile(const FString& OutPath, int32& OutWidth, int32& OutHeight,
        FString& OutErrorCode, TArray<uint8>* OutPngData,
        const FGameViewportCaptureOptions* Options,
        FGameViewportCaptureMetadata* OutMetadata)
    {
        OutWidth = 0;
        OutHeight = 0;
        OutErrorCode.Reset();
        if (OutPngData)
        {
            OutPngData->Reset();
        }
        if (OutMetadata)
        {
            *OutMetadata = FGameViewportCaptureMetadata();
        }

        const FGameViewportCaptureOptions DefaultOptions;
        const FGameViewportCaptureOptions& CaptureOptions = Options ? *Options : DefaultOptions;
        UGameViewportClient* GameViewportClient = CaptureOptions.GameViewport
            ? CaptureOptions.GameViewport
            : (GEngine ? GEngine->GameViewport.Get() : nullptr);
        FViewport* Viewport = GameViewportClient ? GameViewportClient->Viewport : nullptr;
        if (!Viewport)
        {
            OutErrorCode = TEXT("NO_VIEWPORT");
            return false;
        }
        const bool bFixedSizeRequested = CaptureOptions.OutputSize != FIntPoint::ZeroValue;
        const int64 RequestedPixels = static_cast<int64>(CaptureOptions.OutputSize.X)
            * static_cast<int64>(CaptureOptions.OutputSize.Y);
        if ((bFixedSizeRequested && (CaptureOptions.OutputSize.X <= 0 || CaptureOptions.OutputSize.Y <= 0
                || CaptureOptions.OutputSize.X > MaxGameViewportCaptureDimension
                || CaptureOptions.OutputSize.Y > MaxGameViewportCaptureDimension
                || RequestedPixels > MaxGameViewportCapturePixels))
            || (CaptureOptions.bPinExposure && !FMath::IsFinite(CaptureOptions.ExposureEv100)))
        {
            OutErrorCode = TEXT("INVALID_ARGUMENT");
            return false;
        }

        FSceneViewport* SceneViewport = MCP_GAME_SCENE_VIEWPORT(GameViewportClient);
        if (bFixedSizeRequested && !SceneViewport)
        {
            OutErrorCode = ErrorCodes::ERR_FIXED_SIZE_CAPTURE_UNAVAILABLE;
            return false;
        }

        TSharedPtr<FGameViewportExposureViewExtension, ESPMode::ThreadSafe> ExposureScope;
        const bool bAimRequested = CaptureOptions.AimLocation.IsSet() || CaptureOptions.AimRotation.IsSet();
        const bool bLensRequested = CaptureOptions.Lens.IsSet();
        if (CaptureOptions.bPinExposure || CaptureOptions.bObserveExposure || bAimRequested || bLensRequested)
        {
            ExposureScope = FSceneViewExtensions::NewExtension<FGameViewportExposureViewExtension>(
                Viewport, CaptureOptions.bPinExposure, CaptureOptions.ExposureEv100,
                CaptureOptions.AimLocation, CaptureOptions.AimRotation, CaptureOptions.Lens);
        }
        // Declared before SizeScope, so the HUDs come back only after the viewport restore.
        FScopedHudHide HudHide(GameViewportClient->GetWorld(), CaptureOptions.bHideUi);

        FScopedGameViewportSize SizeScope(SceneViewport, CaptureOptions.OutputSize);
        // Declared after SizeScope so it runs first: on every exit path the extension is released
        // before the viewport restore redraws, so that redraw is neither pinned nor aimed.
        ON_SCOPE_EXIT
        {
            ExposureScope.Reset();
        };
        if (bFixedSizeRequested && !SizeScope.WasApplied())
        {
            OutErrorCode = ErrorCodes::ERR_FIXED_SIZE_CAPTURE_UNAVAILABLE;
            return false;
        }

        // The shared readback preamble, at the last point before ANY of the three readback
        // branches below. The viewport resize and the exposure extension above are the work whose
        // resources must be settled before a copy is set up against them.
        const bool bReadbackFlushed = FlushBeforeReadback();

        TArray<FColor> Bitmap;
        bool bUsedNativeBackBuffer = false;
        TArray<FString> OmittedWidgets;
        if (bFixedSizeRequested || CaptureOptions.bHideUi)
        {
            // SetFixedViewportSize has already drawn once. Draw again after the resize notification
            // so the scene view and every resize-aware HUD have observed the requested extent. With
            // ui:false this is also the draw the hidden HUDs and the lens apply to.
            Viewport->Draw();
            const FIntPoint ReadSize = bFixedSizeRequested ? CaptureOptions.OutputSize : Viewport->GetSizeXY();
            if (!Viewport->ReadPixels(Bitmap) || ReadSize.X <= 0 || ReadSize.Y <= 0
                || Bitmap.Num() < ReadSize.X * ReadSize.Y)
            {
                OutErrorCode = TEXT("CAPTURE_FAILED");
                return false;
            }
            OutWidth = ReadSize.X;
            OutHeight = ReadSize.Y;
        }
        if (bFixedSizeRequested && !CaptureOptions.bHideUi)
        {
            if (!FSlateApplication::IsInitialized())
            {
                OutErrorCode = ErrorCodes::ERR_FIXED_SIZE_CAPTURE_UNAVAILABLE;
                return false;
            }
            TSharedPtr<IGameLayerManager> GameLayerManager = GameViewportClient->GetGameLayerManager();
            TSharedPtr<SViewport> ViewportWidget = GameViewportClient->GetGameViewportWidget();
            if (!GameLayerManager.IsValid() || !ViewportWidget.IsValid())
            {
                OutErrorCode = ErrorCodes::ERR_FIXED_SIZE_CAPTURE_UNAVAILABLE;
                return false;
            }

            TArray<FColor> Overlay;
            FString SlateError;
            const float DrawScale = FMath::Max(
                ViewportWidget->GetCachedGeometry().Scale, UE_KINDA_SMALL_NUMBER);
            // SGameLayerManager contains the SViewport as well as the game layers. Hide only
            // that child while the virtual window paints, otherwise the scene is sampled into
            // Overlay and blended over the separate exact-size scene readback a second time.
            const float ViewportOpacity = ViewportWidget->GetRenderOpacity();
            ViewportWidget->SetRenderOpacity(0.0f);
            const TSharedRef<SWidget> LayerRoot = MCP_GAME_LAYER_MANAGER_WIDGET(GameLayerManager);
            const bool bRenderedOverlay = RenderSlateWidgetToSrgbColors(
                LayerRoot, CaptureOptions.OutputSize, DrawScale, Overlay, SlateError);
            if (bRenderedOverlay)
            {
                OmittedWidgets = FindWebBrowsersMissingFromOverlay(
                    LayerRoot, CaptureOptions.OutputSize, DrawScale, Overlay);
            }
            ViewportWidget->SetRenderOpacity(ViewportOpacity);
            if (!bRenderedOverlay || !CompositePremultipliedSlateLayer(Bitmap, Overlay))
            {
                OutErrorCode = ErrorCodes::ERR_FIXED_SIZE_CAPTURE_UNAVAILABLE;
                return false;
            }
        }
        else if (!bFixedSizeRequested && !CaptureOptions.bHideUi)
        {
            if (ExposureScope.IsValid())
            {
                // The native-size path normally reads the last presented back buffer. A scoped
                // exposure/aim request must first draw one frame while its extension is live.
                Viewport->Draw();
            }

            // Capture the live *composited* frame — the 3D scene PLUS the Slate/UMG viewport
            // overlay (HUD widgets added via AddToViewport) — by reading the game-viewport
            // widget's window back buffer through TakeSlateScreenshot.
            if (FSlateApplication::IsInitialized())
            {
                TSharedPtr<SViewport> ViewportWidget = GameViewportClient->GetGameViewportWidget();
                if (ViewportWidget.IsValid())
                {
                    FIntVector ImageSize(0, 0, 0);
                    if (TakeSlateScreenshot(
                            StaticCastSharedRef<SWidget>(ViewportWidget.ToSharedRef()), Bitmap, ImageSize)
                        && ImageSize.X > 0 && ImageSize.Y > 0
                        && Bitmap.Num() >= ImageSize.X * ImageSize.Y)
                    {
                        OutWidth = ImageSize.X;
                        OutHeight = ImageSize.Y;
                        bUsedNativeBackBuffer = true;
                    }
                    else
                    {
                        Bitmap.Reset();
                    }
                }
            }
        }

        // Fallback: scene-only viewport readback (no UMG overlay). Reached when Slate is
        // unavailable or the back-buffer capture failed (e.g. -RenderOffScreen headless
        // capture). Keeps the verb functional — a scene-only frame beats a hard failure.
        if (Bitmap.Num() == 0)
        {
            if (!Viewport->ReadPixels(Bitmap) || Bitmap.Num() == 0)
            {
                OutErrorCode = TEXT("CAPTURE_FAILED");
                return false;
            }
            const FIntPoint Size = Viewport->GetSizeXY();
            OutWidth = Size.X;
            OutHeight = Size.Y;
        }

        const bool bExposureApplied = ExposureScope.IsValid() && ExposureScope->WasApplied();
        const int32 ExposureViewCount = ExposureScope.IsValid()
            ? ExposureScope->GetViewCount()
            : 0;
        const bool bViewObserved = ExposureScope.IsValid() && ExposureScope->WasObserved();
        const bool bAimApplied = bAimRequested && ExposureScope.IsValid() && ExposureScope->WasAimApplied();
        const bool bLensApplied = bLensRequested && ExposureScope.IsValid() && ExposureScope->WasLensApplied();
        FGameViewportCaptureMetadata Metadata;
        if (bViewObserved)
        {
            Metadata.bLensMeasured = ExposureScope->IsLensMeasured();
            Metadata.MeasuredLens = ExposureScope->GetMeasuredLens();
            Metadata.ViewSize = ExposureScope->GetViewSize();
            Metadata.bFamilyExposureFixed = ExposureScope->IsFamilyFixed();
            Metadata.FamilyFixedEv100 = ExposureScope->GetFamilyFixedEv100();
            Metadata.ReadbackExposureGain = ExposureScope->GetReadbackGain();
            Metadata.ViewLocation = ExposureScope->GetViewLocation();
            Metadata.ViewRotation = ExposureScope->GetViewRotation();
        }
        // Releasing the only strong reference removes the draw-scoped extension. It changed only
        // the finalized FSceneView settings, so there is no camera or viewport state to restore.
        ExposureScope.Reset();
        const bool bViewportRestored = SizeScope.Restore();
        if (!bViewportRestored)
        {
            OutErrorCode = ErrorCodes::ERR_VIEWPORT_RESTORE_FAILED;
            return false;
        }
        if (CaptureOptions.bPinExposure && !bExposureApplied)
        {
            OutErrorCode = ErrorCodes::ERR_EXPOSURE_PIN_FAILED;
            return false;
        }
        if ((bAimRequested && !bAimApplied) || (bLensRequested && !bLensApplied))
        {
            // No frame from the live camera passed off as the aimed one.
            OutErrorCode = ErrorCodes::ERR_CAPTURE_CAMERA_NOT_APPLIED;
            return false;
        }

        Metadata.bAimRequested = bAimRequested;
        Metadata.bAimApplied = bAimApplied;
        Metadata.bLensApplied = bLensApplied;
        Metadata.bUiHidden = CaptureOptions.bHideUi;
        Metadata.HudsHidden = HudHide.Num();
        Metadata.OriginalViewportSize = SizeScope.GetOriginalSize();
        Metadata.bViewportWasFixed = SizeScope.WasOriginallyFixed();
        Metadata.bViewportRestored = bViewportRestored;
        Metadata.bUsedOffscreenComposite = bFixedSizeRequested && !CaptureOptions.bHideUi;
        Metadata.bUsedNativeBackBuffer = bUsedNativeBackBuffer;
        Metadata.DpiScale = GetDefault<UUserInterfaceSettings>()->GetDPIScaleBasedOnSize(
            FIntPoint(OutWidth, OutHeight));
        Metadata.bExposureApplied = CaptureOptions.bPinExposure && bExposureApplied;
        Metadata.bExposureRestored = true;
        Metadata.ExposureViewCount = ExposureViewCount;
        Metadata.bReadbackFlushed = bReadbackFlushed;
        Metadata.OmittedWidgets = MoveTemp(OmittedWidgets);

        // Reject a never-drawn surface BEFORE the alpha stamp below rewrites it into a
        // plausible opaque-black frame. The readback itself is already GPU-coherent
        // (FSlateApplication::TakeScreenshot and FRenderTarget::ReadPixels each enqueue and
        // flush internally), so there is no further readback to force here — what leaked was
        // a *stale* surface: the scene-only fallback reads whatever the game viewport's
        // render target last held, which is all zeros when nothing has ever been presented
        // into it (headless / -RenderOffScreen, a minimized viewport, PIE before its first
        // frame). That produced a valid, correctly sized, entirely black PNG on disk plus a
        // success response — and, for ui.screenshot, the same black frame echoed back as
        // base64. A typed failure is the honest answer; silently shipping an empty frame is
        // the one outcome this path must never produce.
        if (IsBlankReadback(Bitmap))
        {
            OutErrorCode = TEXT("BLANK_CAPTURE");
            return false;
        }

        // Force opaque alpha for BOTH capture paths above, not just the back-buffer one.
        // The window back buffer carries sub-opaque alpha in HUD-transparent regions, and a
        // scene-only FViewport::ReadPixels carries alpha 0 over every scene pixel — the exact
        // shape of B-horizontal-orthographic-views-render-no-geometry, where a PNG that was
        // 99.97% transparent read as a blank frame in an alpha-compositing viewer while the
        // geometry sat untouched in the RGB planes. The fallback is the headless /
        // -RenderOffScreen path, so leaving it unstamped meant the transparency bug survived
        // exactly where it is least likely to be eyeballed. A screen capture is an opaque
        // frame either way, so there is nothing to preserve by stamping conditionally.
        ForceOpaqueAlpha(Bitmap);

        // Always PNG-encode. These verbs are contractually PNG (the .png OutPath, the
        // editor.screenshot "Capture a PNG screenshot" summary, and ui.screenshot's
        // mimeType:image/png), so route through EncodeBitmapToPng rather than
        // FImageUtils::ThumbnailCompressImageArray, which emitted JPEG into a var named
        // PngData while the genuine PNG encode sat in a dead PngData.Num()==0 fallback that
        // never ran for a valid bitmap (B-viewport-screenshot-writes-jpeg).
        TArray<uint8> PngData;
        if (!EncodeBitmapToPng(OutWidth, OutHeight, Bitmap, PngData))
        {
            OutErrorCode = TEXT("CAPTURE_FAILED");
            return false;
        }

        IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutPath), true);
        if (!FFileHelper::SaveArrayToFile(PngData, *OutPath))
        {
            OutErrorCode = TEXT("WRITE_FAILED");
            return false;
        }

        if (OutPngData)
        {
            *OutPngData = MoveTemp(PngData);
        }
        if (OutMetadata)
        {
            *OutMetadata = Metadata;
        }
        return true;
    }

    namespace
    {
        // THE one address this plugin ever hands FSlateRenderer::PrepareToTakeScreenshot. Static
        // storage duration is the point: if a readback ever escapes to a later Slate frame despite
        // the disarm below, it writes into live memory instead of a returned stack frame.
        TArray<FColor>& GetSlateScreenshotDestination()
        {
            static TArray<FColor> Destination;
            return Destination;
        }

        // Game-thread only, like every path that touches ScreenshotState.
        bool bSlateScreenshotRequestPending = false;

        // Point the renderer's screenshot state at a window nothing can match. FSlateViewportInfo
        // pointers in WindowsToRender are never null, so a null capture window makes the state
        // permanently unmatchable - inert, and fully overwritten by the next real request, which
        // sets all four of its fields. FSlateApplication::TakeScreenshot / TakeHDRScreenshot are
        // the engine's only other callers and both arm and draw within one call, so any state
        // still armed when we get here is a leak, never someone else's live request.
        // FSlateRHIRenderer::PrepareToTakeScreenshot resolves the window with FindRef() and keeps
        // its flags in a ScreenshotState struct, which is what makes the null-window re-arm safe
        // and inert.
        void DisarmSlateScreenshotState()
        {
            if (FSlateApplication::IsInitialized())
            {
                if (FSlateRenderer* Renderer = FSlateApplication::Get().GetRenderer())
                {
                    Renderer->PrepareToTakeScreenshot(
                        FIntRect(), &GetSlateScreenshotDestination(), nullptr);
                }
            }
            bSlateScreenshotRequestPending = false;
        }
    }

    bool FlushBeforeReadback()
    {
        // Game thread only: FlushRenderingCommands blocks the calling thread on the render thread,
        // which is legal from the game thread and a deadlock from anywhere else.
        if (!IsInGameThread() || !GIsRHIInitialized)
        {
            return false;
        }
        // Drains the render command queue AND, through
        // ImmediateFlush(FlushRHIThreadFlushResources), the RHI thread and its pending resource
        // deletions -- so resources the preceding draws created, resized or released are settled
        // before the readback's copy is set up. Contract and its limits: ScreenshotUtils.h.
        FlushRenderingCommands();
        return true;
    }

    bool HasPendingSlateScreenshotRequest()
    {
        return bSlateScreenshotRequestPending;
    }

    int32 SlateScreenshotDestinationPixelCount()
    {
        return GetSlateScreenshotDestination().Num();
    }

    bool TakeSlateScreenshot(const TSharedRef<SWidget>& Widget, TArray<FColor>& OutColorData,
        FIntVector& OutSize)
    {
        OutColorData.Reset();
        OutSize = FIntVector(0, 0, 0);

        if (!FSlateApplication::IsInitialized())
        {
            return false;
        }

        TArray<FColor>& Destination = GetSlateScreenshotDestination();
        Destination.Reset();

        bSlateScreenshotRequestPending = true;
        const bool bCaptured = FSlateApplication::Get().TakeScreenshot(Widget, Destination, OutSize);
        // Unconditional, and before anything else can return: the engine clears its own state only
        // when the target window was in the pass, and reports no way to tell whether it was. Making
        // the disarm structural rather than conditional is what turns "no pending state on return"
        // into a property of this function instead of a property of the window's luck.
        DisarmSlateScreenshotState();

        const int64 ExpectedPixels = static_cast<int64>(OutSize.X) * static_cast<int64>(OutSize.Y);
        if (!bCaptured || OutSize.X <= 0 || OutSize.Y <= 0 || Destination.Num() < ExpectedPixels)
        {
            // The readback did not run in this call, so the window was not drawn in the pass Slate
            // just performed. Worth a line: the crash this guards against leaves no trace of its
            // own, and this is the only moment at which the condition is observable. Log, NOT
            // Warning: a UE_LOG warning raised while an automation test is running is elevated to
            // a test error (see Tests/TestSkipReporting.h), and this branch is exactly what the
            // regression test drives.
            UE_LOG(LogPinWrightSubsystem, Log,
                TEXT("Slate screenshot did not complete in-call (rect %dx%d, %d pixels read); "
                     "pending renderer state disarmed."),
                OutSize.X, OutSize.Y, Destination.Num());
            Destination.Empty();
            return false;
        }

        OutColorData = MoveTemp(Destination);
        Destination.Empty();
        return true;
    }
}
