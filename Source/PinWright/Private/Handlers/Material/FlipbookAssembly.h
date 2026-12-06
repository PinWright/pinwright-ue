// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

#include "CoreMinimal.h"
#include "Handlers/Image/ImageOps.h"

// Pure CPU half of texture.assemble_flipbook (no UObject, no RHI), split out for tests.
namespace PinWrightFlipbook
{
    constexpr int32 MaxFrames = 1024;
    constexpr int32 MaxAtlasSize = 8192;
    // Optical flow runs on cells downscaled to at most this many pixels on the long side.
    constexpr int32 FlowMaxSide = 128;

    // Square-ish grid: Cols = ceil(sqrt(N)), Rows = ceil(N / Cols). A caller value > 0 wins;
    // with only one of the two given, the other is derived. False when Rows * Cols < Frames.
    bool ResolveGrid(int32 Frames, int32 RequestedRows, int32 RequestedCols, int32& OutRows, int32& OutCols);

    // Box-filtered downscale / bilinear upscale of one bitmap to W x H.
    void Resample(const PinWrightImage::FBitmap& Src, int32 W, int32 H, PinWrightImage::FBitmap& Out);

    // Frame i goes into cell (i % Cols, i / Cols), scaled to (CellW - 2*Padding) x (CellH - 2*Padding)
    // and centred; the padding ring repeats the frame's edge pixels so mips and bilinear taps do
    // not bleed a neighbouring cell. Unused cells stay transparent black.
    bool AssembleAtlas(const TArray<PinWrightImage::FBitmap>& Frames, int32 Rows, int32 Cols,
        int32 CellW, int32 CellH, int32 Padding, PinWrightImage::FBitmap& Out, FString& OutError);

    // Block-matching optical flow from A to B (same size), on luma * alpha. Returns one vector per
    // pixel of A in PIXELS (+X right, +Y down): where that pixel's content sits in B. Blocks with no
    // signal get zero. Sub-pixel by parabola fit on the match cost.
    void ComputeFlow(const PinWrightImage::FBitmap& A, const PinWrightImage::FBitmap& B,
        int32 BlockSize, int32 SearchRadius, TArray<FVector2f>& OutFlow);

    // Per-frame flow (frame i -> i+1, last frame zero, or -> frame 0 when bLoop) at cell resolution,
    // encoded R = 0.5 + 0.5*u/S, G = 0.5 + 0.5*v/S with u, v in frame-UV units (+v down) and
    // S = OutStrength, the largest |u| or |v| (decode: uv = (rg * 2 - 1) * S). Same layout as
    // AssembleAtlas (padding ring included).
    bool AssembleMotionVectorAtlas(const TArray<PinWrightImage::FBitmap>& Frames, int32 Rows, int32 Cols,
        int32 CellW, int32 CellH, int32 Padding, bool bLoop, PinWrightImage::FBitmap& Out,
        float& OutStrength, FString& OutError);

    // "frame2" before "frame10": digit runs compare by value.
    bool NaturalLess(const FString& A, const FString& B);
}
