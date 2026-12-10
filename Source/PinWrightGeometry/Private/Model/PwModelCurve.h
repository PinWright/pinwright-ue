// Copyright (c) 2026 Alexander Penkin. MIT License.

// PwModelCurve.h - `curve=` and `spacing=` on the path-driven ops (docs/pwmodel-format.md,
// "Curves and spaced placement").
//
// A curve is written as corner points `[(x, y, z, radius), …]`: straight runs between the
// points, each corner rounded by a tangent arc of that radius (0 keeps it sharp). The arcs are
// exact here and sampled to a chord tolerance only when a sweep needs frames, so a curved fence,
// rail or kerb is one statement instead of a hand-written frame per degree. Spaced placement
// (`array_along_path spacing=`) evaluates the curve at arc-length stations, so copies sit on the
// true arc rather than on its sampled chords.
//
// Plain math: no mesh, no UObject, so the tests can measure the sampling without a compile.
#pragma once

#include "CoreMinimal.h"

namespace PwModelCurve
{
    // A straight run or a circular arc, walked from Start for Length uu.
    struct FPiece
    {
        FVector Start = FVector::ZeroVector;
        double Length = 0.0;

        // Line. A line built from `path=` frames (BuildFromFrames) carries the authored rotations
        // and slerps Q0 -> Q1; a line of a `curve=` faces along Direction.
        FVector Direction = FVector::XAxisVector;
        bool bFrameRotation = false;
        FQuat Q0 = FQuat::Identity;
        FQuat Q1 = FQuat::Identity;

        // Arc when Radius > 0: Position(a) = Center + Radius * (E1 cos a + E2 sin a), a in
        // [0, Length / Radius]; E1 points from the centre to Start, E2 is the tangent there.
        double Radius = 0.0;
        FVector Center = FVector::ZeroVector;
        FVector E1 = FVector::ZeroVector;
        FVector E2 = FVector::ZeroVector;

        bool IsArc() const { return Radius > 0.0; }
    };

    struct FCurve
    {
        TArray<FPiece> Pieces;
        bool bClosed = false;

        double Length() const;

        // Position and frame at arc length Distance (clamped on an open curve, wrapped on a closed
        // one). The frame's +X is the tangent and its +Y stays horizontal (roll 0), the same
        // orientation a sweep's profile and a copy's local axes expect.
        FTransform Evaluate(double Distance) const;

        // Frames for a sweep: every piece's start, arcs subdivided so no chord strays more than
        // Chord uu from the arc and no step turns more than MaxAngleDegrees. An open curve ends
        // with its end point; a closed one does not repeat its start. A sharp corner faces along
        // the bisector of its two runs.
        TArray<FTransform> Sample(double Chord, double MaxAngleDegrees) const;
    };

    // `curve=` points (x, y, z, radius). A closed curve whose last point repeats the first
    // (within 0.01 uu) drops it. Refuses, with OutError naming the point: fewer than 2 points (3
    // closed), coincident neighbours, a negative radius, a radius on an open curve's end point, a
    // rounded corner that reverses direction, and corners whose arcs need more of a run than the
    // run has.
    bool BuildFromPoints(const TArray<FVector4>& Points, bool bClosed, FCurve& Out, FString& OutError);

    // `path=` frames as straight runs, for spaced placement along an authored frame list.
    bool BuildFromFrames(const TArray<FTransform>& Frames, bool bClosed, FCurve& Out, FString& OutError);

    enum class ESpacingMode : uint8
    {
        Start,   // 0, S, 2S, … up to the end; the remainder is left at the end
        Center,  // the same count and step, the remainder split between both ends
        Fit      // the fewest equal steps no longer than S, so copies land on both ends
    };

    // Arc-length stations for `spacing=`. bEnds=false drops stations on an open curve's ends. A
    // closed curve has no ends: Start and Center coincide, and Fit divides the loop evenly.
    // Refuses no stations at all and more than MaxCount of them.
    bool SpacedStations(double Length, double Spacing, ESpacingMode Mode, bool bEnds, bool bClosed,
                        int32 MaxCount, TArray<double>& Out, FString& OutError);
}
