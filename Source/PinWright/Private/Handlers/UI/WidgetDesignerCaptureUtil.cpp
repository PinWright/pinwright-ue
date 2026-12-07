// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Handlers/UI/WidgetDesignerCaptureUtil.h"

#include "Handlers/UI/WidgetAuthoringUtils.h"
#include "Handlers/UI/WidgetDesignerCaptureInternal.h"
#include "Handlers/UI/WidgetGeometryResolver.h"
#include "Blueprint/UserWidget.h"
#include "ImageUtils.h"
#include "Math/UnrealMathUtility.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Utils/ScreenshotUtils.h"
#include "WidgetBlueprint.h"
#include "WidgetBlueprintEditor.h"
#include "Utils/RenderingAvailability.h"

#include "Compat/EngineVersionCompat.h"
#include "Engine/Texture.h"
#include "MaterialShared.h"
#include "Materials/MaterialInterface.h"
#include "RHI.h"
#include "ShaderCore.h"
#include "Slate/SlateTextureAtlasInterface.h"
#include "Types/InvisibleToWidgetReflectorMetaData.h"
#include "UMGStyle.h"
#include "Widgets/Layout/SBorder.h"
#include "UObject/UObjectHash.h"
#include "Utils/AssetCompilePump.h"
#include "Widgets/SWidget.h"

namespace WidgetDesignerCaptureUtil
{

namespace
{
    FMaterialResource* PWDesignerCaptureMaterialResource(UMaterialInterface* Material)
    {
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 7, 0)
        return Material ? Material->GetMaterialResource(GMaxRHIShaderPlatform) : nullptr;
#else
        return Material ? Material->GetMaterialResource(GMaxRHIFeatureLevel) : nullptr;
#endif
    }

    // Bounded wait: pump the game-thread half of asset/shader compilation (which nothing else
    // drives while this call holds the game thread) until every collected texture has finished
    // compiling and every material has a complete game-thread shader map, or the budget runs
    // out. Whatever is still pending is named in OutInfo rather than waited on further.
    void PWDesignerCaptureWaitForRenderAssets(UUserWidget* Preview, FCaptureInfo& OutInfo)
    {
        TArray<UTexture*> Textures;
        TArray<UMaterialInterface*> Materials;
        CollectRenderAssets(Preview, Textures, Materials);
        OutInfo.ReadinessTextures = Textures.Num();
        OutInfo.ReadinessMaterials = Materials.Num();

        for (UMaterialInterface* Material : Materials)
        {
            FMaterialResource* Resource = PWDesignerCaptureMaterialResource(Material);
            if (Resource && !Resource->IsGameThreadShaderMapComplete())
            {
                Resource->SubmitCompileJobs_GameThread(EShaderCompileJobPriority::High);
            }
        }

        TArray<UObject*> Pending;
        auto RefreshPending = [&]()
        {
            Pending.Reset();
            for (UTexture* Texture : Textures)
            {
                if (Texture->IsCompiling())
                {
                    Pending.Add(Texture);
                }
            }
            for (UMaterialInterface* Material : Materials)
            {
                FMaterialResource* Resource = PWDesignerCaptureMaterialResource(Material);
                if (Resource && !Resource->IsGameThreadShaderMapComplete())
                {
                    Pending.Add(Material);
                }
            }
        };

        const double StartSeconds = FPlatformTime::Seconds();
        RefreshPending();
        while (Pending.Num() > 0
            && FPlatformTime::Seconds() - StartSeconds < WidgetDesignerCaptureInternal::ReadinessBudgetSeconds())
        {
            PinWright::AssetCompile::AdvanceOnGameThread();
            FPlatformProcess::Sleep(0.005f);
            RefreshPending();
        }
        OutInfo.ReadinessWaitSeconds = FPlatformTime::Seconds() - StartSeconds;

        // Mip residency is a separate question from compilation; it decides sharp vs blurry
        // rather than drawn vs missing, so it is waited on but not reported.
        for (UTexture* Texture : Textures)
        {
            if (!Pending.Contains(Texture))
            {
                Texture->WaitForStreaming();
            }
        }

        for (UObject* Object : Pending)
        {
            OutInfo.NotReadyAssets.Add(Object->GetPathName());
        }
        OutInfo.bPreviewComplete = Pending.Num() == 0;
    }

    // UWidget::CreateDesignerOutline wraps every panel built at design time in
    //   SOverlay(+FInvisibleToWidgetReflectorMetaData on 5.7+) { content, SBorder(+same metadata on 5.6+, MarchingAnts) }
    // with the border's visibility fixed when the Slate widget is built, so no designer flag
    // can remove it from an existing preview. Collapse those borders for the render and put
    // the exact prior visibility back afterwards; the preview UUserWidget (and any transient
    // overrides applied to it) is left untouched.
    class FPWScopedHideDesignerOutlines
    {
    public:
        explicit FPWScopedHideDesignerOutlines(const TSharedRef<SWidget>& Root)
        {
            Visit(Root);
        }

        ~FPWScopedHideDesignerOutlines()
        {
            for (const TPair<TWeakPtr<SWidget>, EVisibility>& Entry : Hidden)
            {
                if (TSharedPtr<SWidget> Widget = Entry.Key.Pin())
                {
                    Widget->SetVisibility(Entry.Value);
                }
            }
        }

        FPWScopedHideDesignerOutlines(const FPWScopedHideDesignerOutlines&) = delete;
        FPWScopedHideDesignerOutlines& operator=(const FPWScopedHideDesignerOutlines&) = delete;

        int32 Num() const { return Hidden.Num(); }

    private:
        void Visit(const TSharedRef<SWidget>& Widget)
        {
            static const FName OverlayType(TEXT("SOverlay"));
            static const FName BorderType(TEXT("SBorder"));
            FChildren* Children = Widget->GetChildren();
            if (!Children)
            {
                return;
            }
            // UE 5.6 tags only the border, not the overlay (5.7 added the overlay metadata).
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 7, 0)
            const bool bOverlayTagged = Widget->GetMetaData<FInvisibleToWidgetReflectorMetaData>().IsValid();
#else
            const bool bOverlayTagged = true;
#endif
            if (Widget->GetType() == OverlayType
                && bOverlayTagged
                && Children->Num() == 2)
            {
                TSharedRef<SWidget> Ants = Children->GetChildAt(1);
                // UE 5.5 tags neither widget, so there the border is recognised by its MarchingAnts brush.
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 6, 0)
                const bool bAntsBorder = Ants->GetType() == BorderType
                    && Ants->GetMetaData<FInvisibleToWidgetReflectorMetaData>().IsValid();
#else
                const bool bAntsBorder = Ants->GetType() == BorderType
                    && StaticCastSharedRef<SBorder>(Ants)->GetBorderImage() == FUMGStyle::Get().GetBrush("MarchingAnts");
#endif
                if (bAntsBorder
                    && Ants->GetVisibility() != EVisibility::Collapsed)
                {
                    Hidden.Emplace(Ants, Ants->GetVisibility());
                    Ants->SetVisibility(EVisibility::Collapsed);
                }
            }
            for (int32 Index = 0; Index < Children->Num(); ++Index)
            {
                Visit(Children->GetChildAt(Index));
            }
        }

        TArray<TPair<TWeakPtr<SWidget>, EVisibility>> Hidden;
    };
}

// Counterfactual for Tests/Widget/TestWidgetDesignerCaptureAlpha.cpp: delete the
// PinWrightScreenshotUtils::ForceOpaqueAlpha call below and the uncovered region of a
// preview comes back alpha 0 in the decoded PNG —
// PreviewPathStampsOpaque fails. Move the fraction measurement to AFTER the stamp and it
// reads 0 on every input — AlphaZeroFractionIsMeasuredBeforeTheStamp fails. The test never
// touches alpha itself and never calls ForceOpaqueAlpha directly, which is the lesson
// recorded at Tests/Assets/TestGenerateThumbnail.cpp:18-24: a test that supplies the fix it
// is meant to verify proves nothing.
bool StampOpaqueAndEncodePng(
    int32 Width,
    int32 Height,
    TArray<FColor>& ColorData,
    TArray<uint8>& OutPng,
    double& OutAlphaZeroFractionBeforeStamp,
    FString& OutError)
{
    OutPng.Reset();
    OutError.Reset();
    OutAlphaZeroFractionBeforeStamp = 0.0;

    if (Width <= 0 || Height <= 0 || int64(ColorData.Num()) < int64(Width) * int64(Height))
    {
        OutError = TEXT("ENCODE_FAILED");
        return false;
    }

    // BEFORE the stamp, and it has to be: ForceOpaqueAlpha rewrites A to 0xFF on every
    // pixel, so the same loop run afterwards returns 0 for every possible input. Same
    // ordering rule PinWrightScreenshotUtils::IsBlankReadback carries in ScreenshotUtils.h,
    // and the one TestScreenshotBlankCapture.cpp:239-244 pins.
    int64 AlphaZeroPixels = 0;
    for (const FColor& Pixel : ColorData)
    {
        if (Pixel.A == 0)
        {
            ++AlphaZeroPixels;
        }
    }
    OutAlphaZeroFractionBeforeStamp = double(AlphaZeroPixels) / double(ColorData.Num());

    // FWidgetRenderer draws into a render target whose ClearColor is
    // FLinearColor::Transparent, so an unfilled region of the Designer preview reads back at
    // alpha 0 and encoding it raw yields a PNG that reads as blank in any alpha-compositing
    // viewer while its RGB is intact (B-horizontal-orthographic-views-render-no-geometry is
    // the same failure on the viewport paths). This was the plugin's only capture path with
    // no stamp; the sibling window branch in WidgetDesignerScreenshotHandler.cpp:310 already
    // had one, which is how the gap read as fixed. The transparency that is destroyed here
    // is published as OutAlphaZeroFractionBeforeStamp rather than silently dropped.
    PinWrightScreenshotUtils::ForceOpaqueAlpha(ColorData);

    TArray64<uint8> PngData;
    FImageUtils::PNGCompressImageArray(Width, Height,
        TArrayView64<const FColor>(ColorData.GetData(), ColorData.Num()), PngData);
    if (PngData.Num() == 0)
    {
        OutError = TEXT("ENCODE_FAILED");
        return false;
    }

    // PNG byte count fits in int32: callers clamp MaxSize to 16384, so raw RGBA pixels stay
    // well below INT32_MAX and PNG-compressed output is strictly smaller. Skip Append's
    // per-element loop in favor of a single Memcpy.
    OutPng.SetNumUninitialized(PngData.Num());
    FMemory::Memcpy(OutPng.GetData(), PngData.GetData(), PngData.Num());
    return true;
}

bool RenderSlateWidgetToSrgbColors(
    const TSharedRef<SWidget>& Widget,
    FIntPoint DrawSize,
    TArray<FColor>& OutColorData,
    FString& OutError)
{
    // EXACTLY ONE sRGB ENCODE MUST REACH THE PIXELS, AND THE RENDER TARGET IS THE ONE THAT
    // PERFORMS IT. CreateTargetFor(..., /*bUseGammaCorrection=*/true) leaves bForceLinearGamma
    // false, so UTextureRenderTarget2D::IsSRGB() is true, the RHI texture is created with
    // TexCreate_SRGB, and every write is encoded by the ROP on the way out. The Slate shader
    // must therefore stay in LINEAR space: FWidgetRenderer(true) sets
    // FSlate3DRenderer::bGammaCorrection, which reaches the pixel shader as a DisplayGamma !=
    // 1 and runs LinearToSrgb a second time. That was B-screenshot-designer-double-srgb — a
    // linear tint of (0.0185, 0.0742, 0.1357) read back (106,149,170) where (37,77,103) is
    // correct, every colour wrong by exactly one transfer function while the image still
    // looked plausible.
    //
    // This is the pairing UMG's own widget-to-texture consumer uses (UWidgetComponent's
    // bApplyGammaCorrection=false over a hardware-sRGB target) and the one
    // OrthoTileCaptureUtils relies on for the same reason. It also puts
    // ESlateBatchDrawFlag::NoGamma batches — which skip the shader encode unconditionally — in
    // the same output space as everything else in the frame, instead of one encode behind it.
    //
    // Do NOT correct a wrong colour here by flipping BOTH flags: that yields raw linear bytes,
    // which is a different wrong answer, and never by applying an inverse curve.
    return PinWrightScreenshotUtils::RenderSlateWidgetToSrgbColors(
        Widget, DrawSize, /*DrawScale=*/1.0f, OutColorData, OutError);
}

void CollectRenderAssets(UObject* Root,
    TArray<UTexture*>& OutTextures, TArray<UMaterialInterface*>& OutMaterials)
{
    TArray<UObject*> Owners;
    // Default argument = include nested objects on every engine (the bool overload is
    // deprecated on 5.8, the EGetObjectsFlags one does not exist before it).
    GetObjectsWithOuter(Root, Owners);
    Owners.Add(Root);

    TArray<UObject*> Referenced;
    FReferenceFinder Finder(Referenced);
    for (UObject* Owner : Owners)
    {
        Finder.FindReferences(Owner);
    }

    for (UObject* Object : Referenced)
    {
        if (UTexture* Texture = Cast<UTexture>(Object))
        {
            OutTextures.AddUnique(Texture);
        }
        else if (UMaterialInterface* Material = Cast<UMaterialInterface>(Object))
        {
            OutMaterials.AddUnique(Material);
        }
        else if (ISlateTextureAtlasInterface* Atlas = Cast<ISlateTextureAtlasInterface>(Object))
        {
            if (UTexture* AtlasTexture = Atlas->GetSlateAtlasData().AtlasTexture)
            {
                OutTextures.AddUnique(AtlasTexture);
            }
        }
    }

    for (UMaterialInterface* Material : OutMaterials)
    {
        TArray<UTexture*> Used;
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 7, 0)
        Material->GetUsedTextures(Used);
#else
        Material->GetUsedTextures(Used, EMaterialQualityLevel::Num,
            /*bAllQualityLevels*/ true, GMaxRHIFeatureLevel, /*bAllFeatureLevels*/ true);
#endif
        for (UTexture* Texture : Used)
        {
            if (Texture)
            {
                OutTextures.AddUnique(Texture);
            }
        }
    }
}

bool CapturePreviewToPng(
    UWidgetBlueprint* WidgetBlueprint,
    int32 MaxSize,
    TArray<uint8>& OutPng,
    FString& OutError,
    FCaptureInfo* OutInfo,
    bool bDesignerAlreadyOpen)
{
    OutPng.Reset();
    OutError.Reset();
    if (OutInfo)
    {
        *OutInfo = FCaptureInfo{};
    }

    if (!WidgetBlueprint)
    {
        OutError = TEXT("WIDGET_BLUEPRINT_NULL");
        return false;
    }

    // No renderer (-NullRHI, mode 'headless'): the designer preview never paints, so there is
    // nothing to read back. asset.dump records this under `skipped` for preview.png.
    if (!PinWrightRendering::IsAvailable())
    {
        OutError = TEXT("RENDERING_UNAVAILABLE: no GPU renderer (-NullRHI); run the editor in mode 'offscreen' or 'visible'");
        return false;
    }

    if (MaxSize <= 0 || MaxSize > 16384)
    {
        OutError = TEXT("INVALID_MAX_SIZE");
        return false;
    }

    if (!GEditor)
    {
        OutError = TEXT("EDITOR_NOT_AVAILABLE");
        return false;
    }

    FString ReadinessError;
    if (!WidgetDesignerCaptureInternal::QueryDesignerCaptureReadiness(ReadinessError))
    {
        OutError = MoveTemp(ReadinessError);
        return false;
    }

    UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
    if (!AssetEditorSubsystem)
    {
        OutError = TEXT("SUBSYSTEM_MISSING");
        return false;
    }

    // Restores the editor's prior open/closed state on every exit path, including the error
    // returns below. Without it the asset.dump widget aspect left one Designer open per widget it
    // dumped, and each was an editor holding an asset a later compile would rebuild underneath it
    // (board B-screenshot-designer-leaves-designer-open-compile-crash). When
    // widget.screenshot_designer is the caller its own outer scope already opened the editor, so
    // this one sees bWasAlreadyOpen and owns nothing - the close stays with the scope that opened
    // it.
    WidgetDesignerCaptureInternal::FScopedDesignerAssetEditor ScopedDesigner(WidgetBlueprint);
    if (!ScopedDesigner.IsOpen())
    {
        OutError = TEXT("OPEN_FAILED");
        return false;
    }

    FWidgetBlueprintEditor* WidgetEditor = FWidgetGeometryResolver::FindWidgetBlueprintEditor(
        WidgetBlueprint, true);
    if (!WidgetEditor)
    {
        OutError = TEXT("EDITOR_NOT_FOUND");
        return false;
    }

    FWidgetDesignerPreviewTarget DesignerTarget;
    FString ResolveError;
    if (!WidgetDesignerCaptureInternal::ResolveDesignerPreviewTargetWithRetry(
        WidgetBlueprint, WidgetEditor, DesignerTarget, ResolveError,
        bDesignerAlreadyOpen))
    {
        OutError = ResolveError.IsEmpty() ? TEXT("PREVIEW_NOT_FOUND") : ResolveError;
        return false;
    }
    if (!DesignerTarget.DesignerViewSlate.IsValid() || !DesignerTarget.bHasPreviewCropRect)
    {
        OutError = TEXT("PREVIEW_BOUNDS_NOT_FOUND");
        return false;
    }

    UUserWidget* PreviewWidget = WidgetEditor->GetPreview();
    if (!PreviewWidget)
    {
        OutError = TEXT("PREVIEW_NOT_FOUND");
        return false;
    }

    // Before the single draw, not after: the frame is only as complete as what it samples.
    FCaptureInfo Readiness;
    PWDesignerCaptureWaitForRenderAssets(PreviewWidget, Readiness);
    // The wait pumps compilation, which runs post-compile callbacks; re-read the preview
    // rather than trusting the pointer across them.
    PreviewWidget = WidgetEditor->GetPreview();
    if (!PreviewWidget)
    {
        OutError = TEXT("PREVIEW_NOT_FOUND");
        return false;
    }

    const FVector2D Natural = DesignerTarget.PreviewGeometry.GetAbsoluteSize();
    const double LongAxis = FMath::Max(Natural.X, Natural.Y);
    if (LongAxis <= 0.0)
    {
        OutError = TEXT("PREVIEW_ZERO_SIZE");
        return false;
    }
    const double Factor = double(MaxSize) / LongAxis;
    const FIntPoint PreviewDrawSize(
        FMath::Max(1, FMath::RoundToInt(Natural.X * Factor)),
        FMath::Max(1, FMath::RoundToInt(Natural.Y * Factor)));

    // The Designer binds each preview widget's Slate visibility to its eye flag only, so without
    // this an authored-Collapsed widget draws and a visibilityOverrides entry never reaches the
    // frame (B-screenshot-designer-not-runtime-faithful). Push the runtime visibility for this
    // render, then have the toolkit rebuild the preview on its next tick, which restores the
    // designer bindings on every widget this touched.
    if (WidgetAuthoringHelpers::ApplyRuntimeVisibilityToPreview(PreviewWidget))
    {
        WidgetEditor->InvalidatePreview(/*bViewOnly=*/false);
    }

    // Renderer and render target live in RenderSlateWidgetToSrgbColors so the sRGB pairing
    // has one definition; its contract (encoded exactly once, error codes) is on the header.
    TSharedRef<SWidget> PreviewSlate = PreviewWidget->TakeWidget();
    TArray<FColor> ColorData;
    FString RenderError;
    int32 DesignerOutlinesHidden = 0;
    {
        // Preview captures promise no Designer chrome; the dashed per-panel outlines are part
        // of the preview's own Slate tree, so they are collapsed for exactly this draw.
        FPWScopedHideDesignerOutlines HideOutlines(PreviewSlate);
        DesignerOutlinesHidden = HideOutlines.Num();
        if (!RenderSlateWidgetToSrgbColors(PreviewSlate, PreviewDrawSize, ColorData, RenderError))
        {
            OutError = MoveTemp(RenderError);
            return false;
        }
    }

    // The stamp and the encode are one call so this function cannot reach PNG bytes without
    // stamping. Contract and the byte-level consequence for existing callers are on
    // StampOpaqueAndEncodePng / CapturePreviewToPng in WidgetDesignerCaptureUtil.h.
    double AlphaZeroFraction = 0.0;
    FString EncodeError;
    if (!StampOpaqueAndEncodePng(PreviewDrawSize.X, PreviewDrawSize.Y, ColorData, OutPng,
        AlphaZeroFraction, EncodeError))
    {
        OutError = MoveTemp(EncodeError);
        return false;
    }

    if (OutInfo)
    {
        OutInfo->Width = PreviewDrawSize.X;
        OutInfo->Height = PreviewDrawSize.Y;
        OutInfo->DpiScale = DesignerTarget.DpiScale;
        OutInfo->bOpaqueStamped = true;
        OutInfo->AlphaZeroFraction = AlphaZeroFraction;
        OutInfo->ReadinessTextures = Readiness.ReadinessTextures;
        OutInfo->ReadinessMaterials = Readiness.ReadinessMaterials;
        OutInfo->ReadinessWaitSeconds = Readiness.ReadinessWaitSeconds;
        OutInfo->NotReadyAssets = MoveTemp(Readiness.NotReadyAssets);
        OutInfo->bPreviewComplete = Readiness.bPreviewComplete;
        OutInfo->DesignerOutlinesHidden = DesignerOutlinesHidden;
        if (DesignerTarget.Preview)
        {
            OutInfo->PreviewName = DesignerTarget.Preview->GetName();
        }
    }
    return true;
}

} // namespace WidgetDesignerCaptureUtil
