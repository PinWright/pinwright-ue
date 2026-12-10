// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Model/PwModelCurve.h"

#include "Math/RotationMatrix.h"

namespace PwModelCurve
{
namespace
{
// Uniquely prefixed: this module builds with bUseUnity = true.
constexpr double PwModelCurve_Coincident = 0.01;   // the 0.01 uu "returns to its start" rule
constexpr double PwModelCurve_Epsilon = 1e-6;

FQuat PwModelCurve_TangentQuat(const FVector& Tangent)
{
    return FRotationMatrix::MakeFromX(Tangent).ToQuat();
}

FTransform PwModelCurve_EvalPiece(const FPiece& Piece, double U)
{
    if (Piece.IsArc())
    {
        const double A = U / Piece.Radius;
        const double C = FMath::Cos(A);
        const double S = FMath::Sin(A);
        const FVector Position = Piece.Center + Piece.Radius * (Piece.E1 * C + Piece.E2 * S);
        return FTransform(PwModelCurve_TangentQuat(Piece.E2 * C - Piece.E1 * S), Position);
    }
    const FVector Position = Piece.Start + Piece.Direction * U;
    if (Piece.bFrameRotation)
    {
        const double Alpha = Piece.Length > 0.0 ? FMath::Clamp(U / Piece.Length, 0.0, 1.0) : 0.0;
        return FTransform(FQuat::Slerp(Piece.Q0, Piece.Q1, Alpha).GetNormalized(), Position);
    }
    return FTransform(PwModelCurve_TangentQuat(Piece.Direction), Position);
}

void PwModelCurve_AddLine(FCurve& Curve, const FVector& A, const FVector& B)
{
    const double Length = FVector::Dist(A, B);
    if (Length <= PwModelCurve_Epsilon)
    {
        return;   // two arcs meeting with no run between them (a square rounded into a circle)
    }
    FPiece& Piece = Curve.Pieces.AddDefaulted_GetRef();
    Piece.Start = A;
    Piece.Length = Length;
    Piece.Direction = (B - A) / Length;
}
}

double FCurve::Length() const
{
    double Total = 0.0;
    for (const FPiece& Piece : Pieces)
    {
        Total += Piece.Length;
    }
    return Total;
}

FTransform FCurve::Evaluate(double Distance) const
{
    if (Pieces.Num() == 0)
    {
        return FTransform::Identity;
    }
    const double Total = Length();
    Distance = bClosed ? FMath::Fmod(Distance, Total) : FMath::Clamp(Distance, 0.0, Total);
    if (Distance < 0.0)
    {
        Distance += Total;
    }
    for (int32 Index = 0; Index < Pieces.Num() - 1; ++Index)
    {
        if (Distance <= Pieces[Index].Length)
        {
            return PwModelCurve_EvalPiece(Pieces[Index], Distance);
        }
        Distance -= Pieces[Index].Length;
    }
    return PwModelCurve_EvalPiece(Pieces.Last(), FMath::Min(Distance, Pieces.Last().Length));
}

TArray<FTransform> FCurve::Sample(double Chord, double MaxAngleDegrees) const
{
    TArray<FTransform> Frames;
    const double MaxAngle = FMath::DegreesToRadians(FMath::Max(MaxAngleDegrees, 0.01));
    for (int32 Index = 0; Index < Pieces.Num(); ++Index)
    {
        const FPiece& Piece = Pieces[Index];
        FTransform Start = PwModelCurve_EvalPiece(Piece, 0.0);

        // Two straight runs meeting at a sharp corner: the section there faces the bisector, so
        // the swept wall keeps its width through the corner instead of shearing to one side.
        const FPiece* Previous = Index > 0 ? &Pieces[Index - 1] : (bClosed ? &Pieces.Last() : nullptr);
        if (Previous && Previous != &Piece && !Previous->IsArc() && !Piece.IsArc() && !Piece.bFrameRotation)
        {
            const FVector Bisector = (Previous->Direction + Piece.Direction).GetSafeNormal();
            if (!Bisector.IsNearlyZero())
            {
                Start.SetRotation(PwModelCurve_TangentQuat(Bisector));
            }
        }
        Frames.Add(Start);

        if (Piece.IsArc())
        {
            // A chord spanning angle t sits R (1 - cos(t / 2)) inside the arc at its middle.
            const double ChordAngle =
                2.0 * FMath::Acos(FMath::Clamp(1.0 - Chord / Piece.Radius, -1.0, 1.0));
            const double Step = FMath::Max(FMath::Min(ChordAngle, MaxAngle), 1e-4);
            const double Angle = Piece.Length / Piece.Radius;
            const int32 Steps = FMath::Max(1, FMath::CeilToInt32(Angle / Step - 1e-9));
            for (int32 StepIndex = 1; StepIndex < Steps; ++StepIndex)
            {
                Frames.Add(PwModelCurve_EvalPiece(Piece, Piece.Length * StepIndex / Steps));
            }
        }
    }
    if (!bClosed && Pieces.Num() > 0)
    {
        Frames.Add(PwModelCurve_EvalPiece(Pieces.Last(), Pieces.Last().Length));
    }
    return Frames;
}

bool BuildFromPoints(const TArray<FVector4>& Points, bool bClosed, FCurve& Out, FString& OutError)
{
    Out = FCurve();
    Out.bClosed = bClosed;

    TArray<FVector> P;
    TArray<double> R;
    for (const FVector4& Point : Points)
    {
        P.Add(FVector(Point.X, Point.Y, Point.Z));
        R.Add(Point.W);
    }
    if (bClosed && P.Num() > 3 && FVector::Dist(P.Last(), P[0]) <= PwModelCurve_Coincident)
    {
        P.Pop();
        R.Pop();
    }

    const int32 N = P.Num();
    if (N < (bClosed ? 3 : 2))
    {
        OutError = FString::Printf(TEXT("'curve' needs at least %d distinct points%s, but carries %d"),
            bClosed ? 3 : 2, bClosed ? TEXT(" to close a loop") : TEXT(""), N);
        return false;
    }
    for (int32 Index = 0; Index < N; ++Index)
    {
        if (R[Index] < 0.0)
        {
            OutError = FString::Printf(TEXT("'curve' point %d has a negative radius (%g); a corner radius is 0 (sharp) or positive"),
                Index, R[Index]);
            return false;
        }
    }
    if (!bClosed && (R[0] != 0.0 || R[N - 1] != 0.0))
    {
        const int32 Index = R[0] != 0.0 ? 0 : N - 1;
        OutError = FString::Printf(TEXT("'curve' point %d carries radius %g, but it is an end of an open curve and has no corner to round; write 0, or closed=true to make it a corner"),
            Index, R[Index]);
        return false;
    }

    // Segment k runs from point k to point k + 1 (wrapping on a closed curve).
    const int32 SegmentCount = bClosed ? N : N - 1;
    TArray<FVector> Direction;
    TArray<double> SegmentLength;
    for (int32 K = 0; K < SegmentCount; ++K)
    {
        const FVector Delta = P[(K + 1) % N] - P[K];
        const double Length = Delta.Size();
        if (Length <= PwModelCurve_Coincident)
        {
            OutError = FString::Printf(TEXT("'curve' points %d and %d coincide"), K, (K + 1) % N);
            return false;
        }
        Direction.Add(Delta / Length);
        SegmentLength.Add(Length);
    }

    // How far each rounded corner eats into its two runs: r tan(turn / 2).
    TArray<double> Trim;
    Trim.Init(0.0, N);
    for (int32 I = 0; I < N; ++I)
    {
        const bool bCorner = bClosed || (I > 0 && I < N - 1);
        if (!bCorner || R[I] == 0.0)
        {
            continue;
        }
        const FVector& D1 = Direction[(I - 1 + SegmentCount) % SegmentCount];
        const FVector& D2 = Direction[I % SegmentCount];
        const double Turn = FMath::Acos(FMath::Clamp(FVector::DotProduct(D1, D2), -1.0, 1.0));
        if (Turn <= PwModelCurve_Epsilon)
        {
            continue;   // straight through: nothing to round
        }
        if (Turn >= UE_DOUBLE_PI - 1e-4)
        {
            OutError = FString::Printf(TEXT("'curve' doubles back on itself at point %d; a corner radius cannot round a reversal"), I);
            return false;
        }
        Trim[I] = R[I] * FMath::Tan(Turn * 0.5);
    }
    for (int32 K = 0; K < SegmentCount; ++K)
    {
        const int32 B = (K + 1) % N;
        if (Trim[K] + Trim[B] > SegmentLength[K] + 1e-6)
        {
            OutError = FString::Printf(TEXT("'curve' corners at points %d and %d need %g uu of the %g uu run between them; reduce their radii"),
                K, B, Trim[K] + Trim[B], SegmentLength[K]);
            return false;
        }
    }

    for (int32 K = 0; K < SegmentCount; ++K)
    {
        const int32 B = (K + 1) % N;
        PwModelCurve_AddLine(Out, P[K] + Direction[K] * Trim[K], P[B] - Direction[K] * Trim[B]);
        if (Trim[B] <= 0.0)
        {
            continue;
        }
        // The arc rounding corner B, from the end of run K into run K + 1. A closed curve
        // therefore starts where its first corner's arc ends and finishes with that arc.
        const FVector& D1 = Direction[K];
        const FVector& D2 = Direction[B % SegmentCount];
        const double Turn = FMath::Acos(FMath::Clamp(FVector::DotProduct(D1, D2), -1.0, 1.0));
        const FVector Inward = (D2 - D1 * FVector::DotProduct(D1, D2)).GetSafeNormal();
        FPiece& Arc = Out.Pieces.AddDefaulted_GetRef();
        Arc.Start = P[B] - D1 * Trim[B];
        Arc.Radius = R[B];
        Arc.Length = R[B] * Turn;
        Arc.Center = Arc.Start + Inward * R[B];
        Arc.E1 = -Inward;
        Arc.E2 = D1;
        Arc.Direction = D1;
    }
    return true;
}

bool BuildFromFrames(const TArray<FTransform>& Frames, bool bClosed, FCurve& Out, FString& OutError)
{
    Out = FCurve();
    Out.bClosed = bClosed;

    TArray<FTransform> F = Frames;
    if (bClosed && F.Num() > 3
        && FVector::Dist(F.Last().GetLocation(), F[0].GetLocation()) <= PwModelCurve_Coincident)
    {
        F.Pop();
    }
    const int32 SegmentCount = bClosed ? F.Num() : F.Num() - 1;
    for (int32 K = 0; K < SegmentCount; ++K)
    {
        const FTransform& A = F[K];
        const FTransform& B = F[(K + 1) % F.Num()];
        const double Length = FVector::Dist(A.GetLocation(), B.GetLocation());
        if (Length <= PwModelCurve_Epsilon)
        {
            continue;
        }
        FPiece& Piece = Out.Pieces.AddDefaulted_GetRef();
        Piece.Start = A.GetLocation();
        Piece.Length = Length;
        Piece.Direction = (B.GetLocation() - A.GetLocation()) / Length;
        Piece.bFrameRotation = true;
        Piece.Q0 = A.GetRotation();
        Piece.Q1 = B.GetRotation();
    }
    if (Out.Pieces.Num() == 0)
    {
        OutError = TEXT("'path' has no length to space copies along: every frame sits at the same point");
        return false;
    }
    return true;
}

bool SpacedStations(double Length, double Spacing, ESpacingMode Mode, bool bEnds, bool bClosed,
                    int32 MaxCount, TArray<double>& Out, FString& OutError)
{
    Out.Reset();
    const double Tol = 1e-4;
    if (Spacing <= 0.0)
    {
        OutError = TEXT("'spacing' must be positive");
        return false;
    }
    // Counted before any array is filled, so a runaway spacing is refused without allocating it.
    const double Estimate = Length / Spacing + 2.0;
    if (Estimate > MaxCount + 2.0)
    {
        OutError = FString::Printf(TEXT("'spacing' %g along %g uu places about %.0f copies; spaced placement is bounded at %d"),
            Spacing, Length, Estimate - 1.0, MaxCount);
        return false;
    }

    if (Mode == ESpacingMode::Fit)
    {
        const int32 Steps = FMath::Max(1, FMath::CeilToInt32((Length - Tol) / Spacing));
        const int32 Last = bClosed ? Steps - 1 : Steps;
        for (int32 K = 0; K <= Last; ++K)
        {
            Out.Add(Length * K / Steps);
        }
    }
    else
    {
        const double Reach = bClosed ? Length - Tol : Length + Tol;
        const int32 Count = FMath::FloorToInt32(Reach / Spacing) + 1;
        const double Offset = (Mode == ESpacingMode::Center && !bClosed)
            ? FMath::Max(0.0, (Length - (Count - 1) * Spacing) * 0.5) : 0.0;
        for (int32 K = 0; K < Count; ++K)
        {
            Out.Add(FMath::Min(Offset + K * Spacing, Length));
        }
    }

    if (!bEnds && !bClosed)
    {
        Out.RemoveAll([Length, Tol](double S) { return S <= Tol || S >= Length - Tol; });
    }
    if (Out.Num() == 0)
    {
        OutError = FString::Printf(TEXT("'spacing' %g along %g uu with ends=false places no copies"), Spacing, Length);
        return false;
    }
    if (Out.Num() > MaxCount)
    {
        OutError = FString::Printf(TEXT("'spacing' %g along %g uu places %d copies; spaced placement is bounded at %d"),
            Spacing, Length, Out.Num(), MaxCount);
        return false;
    }
    return true;
}
}
