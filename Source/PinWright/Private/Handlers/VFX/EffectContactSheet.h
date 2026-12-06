// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Handlers/Image/ImageOps.h"
#include "NiagaraPlatformSet.h"
#include "UObject/WeakObjectPtr.h"

class UNiagaraComponent;
class UNiagaraSystem;

// Pure halves of effect.capture_sheet (layout, camera and projection math), split out so they are
// testable without a renderer. ReadParticles is the one Niagara-reading helper, shared with
// effect.step_and_capture.
namespace PinWrightEffectContactSheet
{
    // 8x8 is the largest grid; a 1920x1080 sheet already shrinks its tiles to ~236x130 there.
    constexpr int32 MaxTiles = 64;
    constexpr int32 MaxGrid = 8;
    constexpr int32 GapPx = 4;
    constexpr int32 DefaultSheetWidth = 1920;
    constexpr int32 DefaultSheetHeight = 1080;

    // Default instants when the caller names none: fractions of `duration` for onset, peak and
    // dissipation. A burst typically peaks in its first third and is mostly gone by 80%.
    inline const TArray<double>& DefaultTimeFractions()
    {
        static const TArray<double> Fractions = {0.1, 0.35, 0.8};
        return Fractions;
    }
    inline const TArray<FString>& DefaultLabels()
    {
        static const TArray<FString> Labels = {TEXT("onset"), TEXT("peak"), TEXT("dissipation")};
        return Labels;
    }

    // Count instants spread evenly over [Start, End] inclusive; one instant is End.
    inline TArray<double> SpreadTimes(const int32 Count, const double Start, const double End)
    {
        TArray<double> Times;
        for (int32 i = 0; i < Count; ++i)
        {
            Times.Add(Count == 1 ? End : Start + (End - Start) * static_cast<double>(i) / static_cast<double>(Count - 1));
        }
        return Times;
    }

    // The largest tile that fits Columns x Rows tiles plus the gaps into a SheetW x SheetH sheet.
    inline FIntPoint TileSizeForSheet(const int32 SheetW, const int32 SheetH, const int32 Columns, const int32 Rows)
    {
        return FIntPoint((SheetW - (Columns + 1) * GapPx) / FMath::Max(1, Columns),
            (SheetH - (Rows + 1) * GapPx) / FMath::Max(1, Rows));
    }

    // Camera looking at Focus from Distance along the view direction of (Pitch, Yaw, 0): the
    // rotation is the camera's own, so yaw 0 / pitch -20 sits behind -X looking down +X and down.
    inline void OrbitCamera(const FVector& Focus, const double Distance, const double YawDeg, const double PitchDeg,
        FVector& OutLocation, FRotator& OutRotation)
    {
        OutRotation = FRotator(PitchDeg, YawDeg, 0.0);
        OutLocation = Focus - OutRotation.Vector() * Distance;
    }

    // Perspective projection of a world point into a Width x Height frame taken from Location /
    // Rotation with horizontal FovDeg. False when the point is behind or on the camera plane.
    inline bool ProjectPoint(const FVector& World, const FVector& Location, const FRotator& Rotation, const double FovDeg,
        const int32 Width, const int32 Height, FVector2D& OutPixel)
    {
        const FVector Local = Rotation.UnrotateVector(World - Location);
        if (Local.X <= 1.0)
        {
            return false;
        }
        const double Scale = (static_cast<double>(Width) * 0.5) / FMath::Tan(FMath::DegreesToRadians(FovDeg) * 0.5);
        OutPixel = FVector2D(Width * 0.5 + Local.Y / Local.X * Scale, Height * 0.5 - Local.Z / Local.X * Scale);
        return true;
    }

    // Pixel rectangle of Box's 8 corners; false when any corner is behind the camera.
    inline bool ProjectBox(const FBox& Box, const FVector& Location, const FRotator& Rotation, const double FovDeg,
        const int32 Width, const int32 Height, FBox2D& OutRect)
    {
        OutRect = FBox2D(ForceInit);
        for (int32 i = 0; i < 8; ++i)
        {
            FVector2D Pixel;
            const FVector Corner((i & 4) ? Box.Max.X : Box.Min.X, (i & 2) ? Box.Max.Y : Box.Min.Y, (i & 1) ? Box.Max.Z : Box.Min.Z);
            if (!ProjectPoint(Corner, Location, Rotation, FovDeg, Width, Height, Pixel))
            {
                return false;
            }
            OutRect += Pixel;
        }
        return true;
    }

    // Distance from Box's centre, along the view direction of Rotation, at which the projected box
    // reaches Fill of the frame (0.5 = half the frame) in its limiting dimension: the largest
    // corner offset from the frame centre, relative to the half width or half height, equals Fill.
    inline double FitDistanceForBox(const FBox& Box, const FRotator& Rotation, const double FovDeg,
        const int32 Width, const int32 Height, const double Fill)
    {
        const FVector Focus = Box.GetCenter();
        const auto Reach = [&](const double Distance)
        {
            const FVector Location = Focus - Rotation.Vector() * Distance;
            double Worst = 0.0;
            for (int32 i = 0; i < 8; ++i)
            {
                FVector2D Pixel;
                const FVector Corner((i & 4) ? Box.Max.X : Box.Min.X, (i & 2) ? Box.Max.Y : Box.Min.Y, (i & 1) ? Box.Max.Z : Box.Min.Z);
                if (!ProjectPoint(Corner, Location, Rotation, FovDeg, Width, Height, Pixel))
                {
                    return TNumericLimits<double>::Max();
                }
                Worst = FMath::Max3(Worst, FMath::Abs(Pixel.X - Width * 0.5) / (Width * 0.5), FMath::Abs(Pixel.Y - Height * 0.5) / (Height * 0.5));
            }
            return Worst;
        };
        // Reach falls as the camera backs off; bisect for the nearest distance that fits.
        double Near = 1.0;
        double Far = FMath::Max(1000.0, Box.GetExtent().Size() * 1000.0);
        for (int32 Step = 0; Step < 64; ++Step)
        {
            const double Mid = 0.5 * (Near + Far);
            (Reach(Mid) > Fill ? Near : Far) = Mid;
        }
        return Far;
    }

    // Draws the 12 edges of Box and a cross at Origin onto Tile, as seen from the tile's camera.
    // Returns how many edges were drawn (edges with an end behind the camera are skipped).
    int32 DrawBoundsOverlay(PinWrightImage::FBitmap& Tile, const FBox& Box, const FVector& Origin,
        const FVector& Location, const FRotator& Rotation, double FovDeg);

    // Bilinear resize of Src to fit inside W x H keeping its aspect, centred on a dark background.
    bool ResizeFit(const PinWrightImage::FBitmap& Src, int32 W, int32 H, PinWrightImage::FBitmap& Out, FString& OutError);

    // Lays the tiles out left-to-right, top-to-bottom in `Columns` columns on a dark background
    // with GapPx between and around them, and stamps Labels[i] in the top-left of tile i.
    // Every tile must have the size of the first one. MinSheet grows the sheet to at least that
    // size with the grid centred, so a requested sheet size is met exactly.
    bool ComposeSheet(const TArray<PinWrightImage::FBitmap>& Tiles, const TArray<FString>& Labels,
        int32 Columns, PinWrightImage::FBitmap& Out, FString& OutError, FIntPoint MinSheet = FIntPoint::ZeroValue);

    // Live state of a Niagara component: system age, per-emitter particle counts (countExact false
    // for a GPU count read before its readback fence) and the component's world bounds.
    TSharedPtr<FJsonObject> ReadParticles(UNiagaraComponent& Component);

    // Component world bounds (CalcBounds: fixed bounds when the system sets them), no state change.
    FBox ReadComponentBounds(UNiagaraComponent& Component);

    // Box around what the emitters hold, world space: every live CPU particle's Position, plus each
    // active GPU emitter's own bounds (Niagara has no GPU dynamic bounds or CPU-side GPU particle
    // positions, so that is the emitter's fixed bounds, tighter than the system's). Invalid when
    // nothing is live. OutParticles = CPU positions read; OutGpuEmitters = GPU boxes added.
    FBox ReadParticleBounds(UNiagaraComponent& Component, int32& OutParticles, int32& OutGpuEmitters);

    // ReadParticleBounds when it has particles, else ReadComponentBounds.
    FBox ReadBounds(UNiagaraComponent& Component);

    // Scoped Niagara quality level for ONE system: every platform set of the system, its effect
    // type, emitters, emitter overrides and renderers answers Quality through its editor override
    // delegate; the previous delegates (an open system editor's scalability preview, or none) come
    // back on destruction. Global sg.EffectsQuality is untouched: changing it also changed
    // r.MaterialQualityLevel (material recompiles, frames that never settle), and an open Niagara
    // editor's preview delegate overrode the global level for its system anyway.
    struct FNiagaraQualityScope
    {
        TArray<TPair<FNiagaraPlatformSet*, FNiagaraPlatformSet::FOnOverrideQualityLevel>> Saved;
        TWeakObjectPtr<UNiagaraSystem> System;

        void Apply(UNiagaraSystem& InSystem, int32 Quality);
        void Refresh() const;
        ~FNiagaraQualityScope();
    };
}
