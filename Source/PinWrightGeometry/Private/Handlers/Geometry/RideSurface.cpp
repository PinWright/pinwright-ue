// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Handlers/Geometry/RideSurface.h"

#include "Algo/Reverse.h"
#include "Audit/AuditFramework.h"
#include "Distance/DistPoint3Triangle3.h"
#include "Handlers/Image/ImageOps.h"
#include "Handlers/Render/BitmapPaint.h"
#include "Model/PwModelAnalysis.h"

namespace RideSurface
{
using namespace UE::Geometry;

// Every helper is prefixed RideSurface_: this module builds with bUseUnity = true.
namespace
{
double RideSurface_AngleDeg(const FVector3d& A, const FVector3d& B)
{
    return FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(A.Dot(B), -1.0, 1.0)));
}

double RideSurface_PointSegmentDistance(const FVector3d& P, const FVector3d& A, const FVector3d& B)
{
    const FVector3d AB = B - A;
    const double Length2 = AB.SquaredLength();
    const double T = Length2 > 0.0 ? FMath::Clamp((P - A).Dot(AB) / Length2, 0.0, 1.0) : 0.0;
    return FVector3d::Distance(P, A + AB * T);
}

FVector2d RideSurface_ClosestOnSegment(const FVector2d& P, const FVector2d& A, const FVector2d& B)
{
    const FVector2d AB = B - A;
    const double Length2 = AB.SquaredLength();
    const double T = Length2 > 0.0 ? FMath::Clamp((P - A).Dot(AB) / Length2, 0.0, 1.0) : 0.0;
    return A + AB * T;
}

bool RideSurface_IsExcluded(const FAuditOptions& Options, const FVector3d& Point)
{
    for (const FPolyline& Line : Options.Exclude)
    {
        auto Flatten = [&Line](FVector3d P) { if (!Line.bHasZ) { P.Z = 0.0; } return P; };
        const FVector3d P = Flatten(Point);
        for (int32 Index = 0; Index < Line.Points.Num(); ++Index)
        {
            const FVector3d A = Flatten(Line.Points[Index]);
            const FVector3d B = Flatten(Line.Points[FMath::Min(Index + 1, Line.Points.Num() - 1)]);
            if (RideSurface_PointSegmentDistance(P, A, B) <= Options.ExcludeRadiusCm)
            {
                return true;
            }
        }
    }
    return false;
}

// The parts of a polyline whose X (= s) lies in [S0, S1]; a run that leaves the range ends.
TArray<TArray<FVector2d>> RideSurface_ClipToRange(const TArray<FVector2d>& Points, double S0, double S1)
{
    TArray<TArray<FVector2d>> Runs;
    bool bOpen = false;
    for (int32 Index = 0; Index + 1 < Points.Num(); ++Index)
    {
        const FVector2d P = Points[Index];
        const FVector2d Q = Points[Index + 1];
        double T0 = 0.0;
        double T1 = 1.0;
        const double Delta = Q.X - P.X;
        if (FMath::Abs(Delta) < 1e-12)
        {
            if (P.X < S0 || P.X > S1)
            {
                bOpen = false;
                continue;
            }
        }
        else
        {
            const double Ta = (S0 - P.X) / Delta;
            const double Tb = (S1 - P.X) / Delta;
            T0 = FMath::Max(0.0, FMath::Min(Ta, Tb));
            T1 = FMath::Min(1.0, FMath::Max(Ta, Tb));
            if (T0 > T1)
            {
                bOpen = false;
                continue;
            }
        }
        if (!bOpen || T0 > 0.0)
        {
            Runs.AddDefaulted_GetRef().Add(P + (Q - P) * T0);
            bOpen = true;
        }
        Runs.Last().Add(P + (Q - P) * T1);
        bOpen = T1 >= 1.0;
    }
    return Runs;
}

// Uniform arc-length samples, first point included.
TArray<FVector2d> RideSurface_Resample(const TArray<FVector2d>& Points, double Step)
{
    TArray<FVector2d> Out;
    if (Points.Num() < 2 || Step <= 0.0)
    {
        return Out;
    }
    Out.Add(Points[0]);
    double Carry = 0.0; // arc length since the last emitted sample
    for (int32 Index = 0; Index + 1 < Points.Num(); ++Index)
    {
        const FVector2d A = Points[Index];
        const FVector2d B = Points[Index + 1];
        const double Length = FVector2d::Distance(A, B);
        if (Length <= 0.0)
        {
            continue;
        }
        double T = Step - Carry;
        while (T <= Length)
        {
            Out.Add(A + (B - A) * (T / Length));
            T += Step;
        }
        Carry = Length - (T - Step);
    }
    return Out;
}

struct FRideSurface_SeamPair
{
    int32 Samples = 0;
    int32 Flagged = 0;
    double BestScore = 0.0;
    double MaxAbsStep = -1.0;
    double SignedStep = 0.0;
    double MaxGap = 0.0;
    double MaxKink = 0.0;
    double MaxKinkExcess = 0.0;
    int32 WitnessPiece = INDEX_NONE;
    int32 OtherPiece = INDEX_NONE;
    FVector3d Witness = FVector3d::Zero();
    FVector3d WitnessOther = FVector3d::Zero();
};

// Points in a uniform 3D hash, each with a weight; answers "how much weight lies between R0 and R1
// of P". Cell size must be >= the largest R1 asked.
struct FRideSurface_PointGrid
{
    double Cell = 1.0;
    TMap<FIntVector, TArray<int32>> Cells;
    TArray<FVector3d> Points;
    TArray<double> Weights;

    FIntVector Key(const FVector3d& P) const
    {
        return FIntVector(FMath::FloorToInt(P.X / Cell), FMath::FloorToInt(P.Y / Cell), FMath::FloorToInt(P.Z / Cell));
    }
    void Add(const FVector3d& P, double Weight)
    {
        Cells.FindOrAdd(Key(P)).Add(Points.Num());
        Points.Add(P);
        Weights.Add(Weight);
    }
    double SumWithin(const FVector3d& P, double R0, double R1) const
    {
        const FIntVector C = Key(P);
        double Sum = 0.0;
        for (int32 X = -1; X <= 1; ++X)
        for (int32 Y = -1; Y <= 1; ++Y)
        for (int32 Z = -1; Z <= 1; ++Z)
        {
            if (const TArray<int32>* Ids = Cells.Find(C + FIntVector(X, Y, Z)))
            {
                for (const int32 Id : *Ids)
                {
                    const double D = FVector3d::Distance(P, Points[Id]);
                    if (D >= R0 && D <= R1) { Sum += Weights[Id]; }
                }
            }
        }
        return Sum;
    }
};

double RideSurface_Bend(const FVector3d& A, const FVector3d& B, const FVector3d& Axis)
{
    return FMath::RadiansToDegrees(FMath::Atan2(A.Cross(B).Dot(Axis), A.Dot(B)));
}

// The kink rule shared by creases and sections. Before/Centre/After are signed bends (degrees)
// over three consecutive equal spans. A net turn of FeatureTurnDeg (or one span turning twice
// that) is a designed feature. Otherwise the excess is how far the centre bend lies outside the
// range of its neighbours: a tangent change of radius keeps the centre between them (zero), an
// isolated kink, bump or dip puts it outside.
enum class ERideSurface_Kink : uint8 { Clean, Feature, Kink };
ERideSurface_Kink RideSurface_Classify(double Before, double Centre, double After, double FeatureTurnDeg,
    double Threshold, double& OutExcess)
{
    OutExcess = 0.0;
    if (FMath::Abs(Before + Centre + After) >= FeatureTurnDeg
        || FMath::Max3(FMath::Abs(Before), FMath::Abs(Centre), FMath::Abs(After)) >= 2.0 * FeatureTurnDeg)
    {
        return ERideSurface_Kink::Feature;
    }
    OutExcess = FMath::Max3(FMath::Min(Before, After) - Centre, Centre - FMath::Max(Before, After), 0.0);
    return OutExcess > Threshold ? ERideSurface_Kink::Kink : ERideSurface_Kink::Clean;
}

struct FRideSurface_KinkPoint
{
    FVector3d P;
    double Excess;
    double Before;
    double Centre;
    double After;
    int32 Piece;
    int32 Line;
    double S;
};

// Flagged points of one check, worst first, gathered into findings within ClusterRadiusCm.
void RideSurface_Cluster(ECheck Check, TArray<FRideSurface_KinkPoint>& Points, double Threshold,
    const FAuditOptions& Options, FAuditResult& Out)
{
    Points.Sort([](const FRideSurface_KinkPoint& A, const FRideSurface_KinkPoint& B) { return A.Excess > B.Excess; });
    const int32 First = Out.Findings.Num();
    for (const FRideSurface_KinkPoint& Point : Points)
    {
        FFinding* Into = nullptr;
        for (int32 Index = First; Index < Out.Findings.Num() && !Into; ++Index)
        {
            if (FVector3d::Distance(Out.Findings[Index].Witness, Point.P) <= Options.ClusterRadiusCm)
            {
                Into = &Out.Findings[Index];
            }
        }
        if (Into)
        {
            ++Into->Points;
            continue;
        }
        FFinding& Finding = Out.Findings.AddDefaulted_GetRef();
        Finding.Check = Check;
        Finding.Score = Point.Excess / FMath::Max(Threshold, 1e-6);
        Finding.PieceA = Point.Piece;
        Finding.Witness = Point.P;
        Finding.ExcessDeg = Point.Excess;
        Finding.BendDeg = Point.Centre;
        Finding.BendBeforeDeg = Point.Before;
        Finding.BendAfterDeg = Point.After;
        Finding.Points = 1;
        Finding.Line = Point.Line;
        Finding.S = Point.S;
    }
    FCheckTally& Tally = Out.Tallies[static_cast<int32>(Check)];
    Tally.Points += Points.Num();
    Tally.Flagged += Out.Findings.Num() - First;
}

// The edge classification every check reads.
//
// A RIM is where one mesh's drivable surface ends and another mesh can join it: an open edge, or a
// drivable triangle meeting a non-drivable one (a slab side, a wall) at more than FeatureTurnDeg.
// An edge between two drivable triangles is never a rim, however sharp: it is part of the surface
// (a box top's edge 9 cm from a tile boundary read as a rim used to pair with the neighbour tile
// and report a 9 cm "step"). A drivable triangle that continues smoothly past the slope limit is
// not a rim either.
//
// A crease CANDIDATE is an edge between two drivable triangles whose dihedral exceeds half the
// crease threshold; the same edges, weighted by length, are the crease density that tells a line
// feature (a bank toe, a jagged decimated edge along one) from an isolated kink.
struct FRideSurface_Edges
{
    struct FRim { int32 Edge; int32 Triangle; bool bOpen; };
    TArray<FRim> Rims;
    TArray<int32> Candidates;
    FRideSurface_PointGrid RimPoints;
    FRideSurface_PointGrid Creasy;
};

void RideSurface_ClassifyEdges(const FSurface& Surface, const FAuditOptions& Options, FRideSurface_Edges& Out)
{
    const FDynamicMesh3& Mesh = Surface.Mesh;
    const double H = FMath::Max(Options.KinkSpanCm, 0.1);
    Out.RimPoints.Cell = 2.0 * H;
    Out.Creasy.Cell = 4.5 * H;
    for (const int32 EdgeID : Mesh.EdgeIndicesItr())
    {
        const FIndex2i Tris = Mesh.GetEdgeT(EdgeID);
        const bool bA = Surface.Drivable[Tris.A];
        const bool bOpen = Tris.B == FDynamicMesh3::InvalidID;
        const bool bB = !bOpen && Surface.Drivable[Tris.B];
        if (!bA && !bB)
        {
            continue;
        }
        const FIndex2i Verts = Mesh.GetEdgeV(EdgeID);
        const FVector3d A = Mesh.GetVertex(Verts.A);
        const FVector3d B = Mesh.GetVertex(Verts.B);
        if (bA && bB)
        {
            const double Angle = RideSurface_AngleDeg(Surface.TriNormal[Tris.A], Surface.TriNormal[Tris.B]);
            if (Angle > 0.5 * Options.CreaseDeg)
            {
                Out.Candidates.Add(EdgeID);
                Out.Creasy.Add((A + B) * 0.5, FVector3d::Distance(A, B));
            }
            continue;
        }
        if (!bOpen && RideSurface_AngleDeg(Surface.TriNormal[Tris.A], Surface.TriNormal[Tris.B]) <= Options.FeatureTurnDeg)
        {
            continue;
        }
        Out.Rims.Add({EdgeID, bA ? Tris.A : Tris.B, bOpen});
        const int32 Count = FMath::Max(1, FMath::CeilToInt(FVector3d::Distance(A, B) / (0.5 * H)));
        for (int32 K = 0; K <= Count; ++K)
        {
            Out.RimPoints.Add(A + (B - A) * (static_cast<double>(K) / Count), 1.0);
        }
    }
}

// Seams. Along every rim a sample every SeamSampleSpacingCm looks ACROSS the rim: the drivable
// surface is cut with the plane through the sample perpendicular to the rim edge, and the cut point
// nearest the sample is the counterpart. Taking the nearest point anywhere instead found the
// neighbour BESIDE the sample at a tile corner and read the diagonal as a step.
//
// Only drivable triangles facing within FeatureTurnDeg of the rim's DRIVABLE SIDE answer - the
// surface normal h inside the rim, not the rim triangle, which at a bevelled wall top already leans
// towards the wall and used to pair with the wall face below (a "step" of tens of cm). A wider
// turn than that across a boundary is a designed edge, not a seam. Triangles sharing a vertex with
// the rim triangle never answer. The rim's own mesh takes part: when it is nearest, a wall rim has
// its own surface beyond it (a box top over its own ground), which is no seam, and an open rim has
// a seam inside its own mesh only when the triangle across is itself on an open edge (two patches
// meeting). An own-mesh point behind the rim (gap < -0.5 cm) is the rim's own surface folding back.
//
// A sample whose step and gap are within tolerance counts its normal kink only when the three-bend
// rule (RideSurface_Classify over normals at +-h and +-3h across the seam) calls it an isolated
// kink: two independently tessellated meshes disagree facet by facet at their boundary, and that
// disagreement vanishes a stencil step away.
void RideSurface_Seams(const FSurface& Surface, const FRideSurface_Edges& Edges, const FAuditOptions& Options,
    FAuditResult& Out)
{
    const FDynamicMesh3& Mesh = Surface.Mesh;
    const double CosCounterpart = FMath::Cos(FMath::DegreesToRadians(Options.FeatureTurnDeg));
    const double H = FMath::Max(Options.KinkSpanCm, 0.1);
    const IMeshSpatial::FQueryOptions AnyDrivable(2.0 * H, [&Surface](int32 T) { return Surface.Drivable[T]; });
    const double Radius = Options.SeamSearchRadiusCm;
    const double Spacing = FMath::Max(Options.SeamSampleSpacingCm, 0.01);
    FCheckTally& Tally = Out.Tallies[static_cast<int32>(ECheck::Seam)];
    TMap<uint64, FRideSurface_SeamPair> Pairs;
    TArray<int32> Candidates;
    for (const FRideSurface_Edges::FRim& Rim : Edges.Rims)
    {
        const int32 Piece = Surface.TriPiece[Rim.Triangle];
        const FVector3d Normal = Surface.TriNormal[Rim.Triangle];
        const FIndex3i RimTri = Mesh.GetTriangle(Rim.Triangle);
        const FIndex2i Verts = Mesh.GetEdgeV(Rim.Edge);
        const FVector3d A = Mesh.GetVertex(Verts.A);
        const FVector3d B = Mesh.GetVertex(Verts.B);
        const double Length = FVector3d::Distance(A, B);
        if (Length <= 0.0)
        {
            continue;
        }
        const FVector3d Along = (B - A) / Length;
        // In the triangle's plane, perpendicular to the edge, pointing off the triangle.
        FVector3d Outward = Along.Cross(Normal).GetSafeNormal();
        if (Outward.Dot(Mesh.GetTriCentroid(Rim.Triangle) - (A + B) * 0.5) > 0.0)
        {
            Outward = -Outward;
        }

        const IMeshSpatial::FQueryOptions OwnDrivable(2.0 * H,
            [&Surface, Piece](int32 T) { return Surface.Drivable[T] && Surface.TriPiece[T] == Piece; });
        auto NormalAt = [&Surface](const FVector3d& X, const IMeshSpatial::FQueryOptions& Query, FVector3d& OutNormal)
        {
            double DistanceSquared = 0.0;
            const int32 Hit = Surface.Tree->FindNearestTriangle(X, DistanceSquared, Query);
            if (Hit == FDynamicMesh3::InvalidID)
            {
                return false;
            }
            OutNormal = Surface.TriNormal[Hit];
            return true;
        };

        const int32 Count = FMath::Max(1, FMath::CeilToInt(Length / Spacing));
        for (int32 Sample = 0; Sample < Count; ++Sample)
        {
            const FVector3d P = A + (B - A) * ((Sample + 0.5) / Count);
            ++Out.RimSamples;
            FVector3d Inside = Normal;
            NormalAt(P - Outward * H, OwnDrivable, Inside);
            Candidates.Reset();
            FDynamicMeshAABBTree3::FTreeTraversal Traversal;
            Traversal.NextBoxF = [&P, Radius](const FAxisAlignedBox3d& Box, int) { return Box.DistanceSquared(P) <= Radius * Radius; };
            Traversal.NextTriangleF = [&Candidates](int T) { Candidates.Add(T); };
            Surface.Tree->DoTraversal(Traversal);

            int32 Best = INDEX_NONE;
            double BestDistance = Radius;
            FVector3d BestPoint = P;
            for (const int32 T : Candidates)
            {
                if (!Surface.Drivable[T] || Surface.TriNormal[T].Dot(Inside) < CosCounterpart)
                {
                    continue;
                }
                const FIndex3i Tri = Mesh.GetTriangle(T);
                if (Tri.Contains(RimTri.A) || Tri.Contains(RimTri.B) || Tri.Contains(RimTri.C))
                {
                    continue;
                }
                if (Surface.TriPiece[T] == Piece && Rim.bOpen)
                {
                    // A seam inside one mesh is two patches meeting: the triangle across must be on
                    // an open edge of its own.
                    const FIndex3i TriEdges = Mesh.GetTriEdges(T);
                    if (!Mesh.IsBoundaryEdge(TriEdges.A) && !Mesh.IsBoundaryEdge(TriEdges.B)
                        && !Mesh.IsBoundaryEdge(TriEdges.C))
                    {
                        continue;
                    }
                }
                FVector3d V[3];
                double D[3];
                for (int32 J = 0; J < 3; ++J)
                {
                    V[J] = Mesh.GetVertex(Tri[J]);
                    D[J] = (V[J] - P).Dot(Along);
                }
                FVector3d Cut[2];
                int32 Cuts = 0;
                for (int32 J = 0; J < 3 && Cuts < 2; ++J)
                {
                    const int32 K = (J + 1) % 3;
                    if ((D[J] <= 0.0) == (D[K] <= 0.0))
                    {
                        continue;
                    }
                    Cut[Cuts++] = V[J] + (V[K] - V[J]) * (D[J] / (D[J] - D[K]));
                }
                if (Cuts < 2)
                {
                    continue;
                }
                const FVector3d Segment = Cut[1] - Cut[0];
                const double Length2 = Segment.SquaredLength();
                const double U = Length2 > 0.0 ? FMath::Clamp((P - Cut[0]).Dot(Segment) / Length2, 0.0, 1.0) : 0.0;
                const FVector3d Q = Cut[0] + Segment * U;
                const double Distance = FVector3d::Distance(P, Q);
                if (Distance > BestDistance
                    || (Surface.TriPiece[T] == Piece && (Q - P).Dot(Outward) < -0.5))
                {
                    continue;
                }
                Best = T;
                BestDistance = Distance;
                BestPoint = Q;
            }
            if (Best == INDEX_NONE || (Surface.TriPiece[Best] == Piece && !Rim.bOpen))
            {
                ++Out.FreeRimSamples;
                continue;
            }
            if (RideSurface_IsExcluded(Options, P))
            {
                ++Tally.Excluded;
                continue;
            }
            const FVector3d Delta = BestPoint - P;
            const double Step = Delta.Dot(Normal);
            const double Gap = Delta.Dot(Outward);
            const double Kink = RideSurface_AngleDeg(Normal, Surface.TriNormal[Best]);
            // The kink's share of the score: only an isolated kink at stencil scale counts.
            double KinkExcess = 0.0;
            if (Kink > Options.CreaseDeg)
            {
                FVector3d N[4];
                const double Offsets[4] = {-3.0 * H, -H, H, 3.0 * H};
                bool bMeasured = true;
                for (int32 K = 0; K < 4 && bMeasured; ++K)
                {
                    bMeasured = NormalAt(P + Outward * Offsets[K], AnyDrivable, N[K]);
                }
                if (!bMeasured)
                {
                    ++Tally.Unmeasured;
                }
                else
                {
                    const ERideSurface_Kink Kind = RideSurface_Classify(RideSurface_Bend(N[0], N[1], Along),
                        RideSurface_Bend(N[1], N[2], Along), RideSurface_Bend(N[2], N[3], Along),
                        Options.FeatureTurnDeg, Options.CreaseDeg, KinkExcess);
                    if (Kind == ERideSurface_Kink::Feature)
                    {
                        ++Tally.Feature;
                    }
                    if (Kind != ERideSurface_Kink::Kink)
                    {
                        KinkExcess = 0.0;
                    }
                }
            }
            const int32 Other = Surface.TriPiece[Best];
            const uint64 Key = (static_cast<uint64>(FMath::Min(Piece, Other)) << 32)
                | static_cast<uint32>(FMath::Max(Piece, Other));
            FRideSurface_SeamPair& Pair = Pairs.FindOrAdd(Key);
            ++Tally.Measured;
            ++Pair.Samples;
            const double Score = FMath::Max3(
                FMath::Abs(Step) / FMath::Max(Options.MaxStepCm, 1e-6),
                FMath::Max(Gap, 0.0) / FMath::Max(Options.MaxGapCm, 1e-6),
                KinkExcess / FMath::Max(Options.CreaseDeg, 1e-6));
            Pair.MaxKinkExcess = FMath::Max(Pair.MaxKinkExcess, KinkExcess);
            if (FMath::Abs(Step) > Pair.MaxAbsStep)
            {
                Pair.MaxAbsStep = FMath::Abs(Step);
                Pair.SignedStep = Step;
            }
            Pair.MaxGap = FMath::Max(Pair.MaxGap, Gap);
            Pair.MaxKink = FMath::Max(Pair.MaxKink, Kink);
            if (Score > 1.0)
            {
                ++Pair.Flagged;
            }
            if (Score > Pair.BestScore || Pair.WitnessPiece == INDEX_NONE)
            {
                Pair.BestScore = Score;
                Pair.WitnessPiece = Piece;
                Pair.OtherPiece = Other;
                Pair.Witness = P;
                Pair.WitnessOther = BestPoint;
            }
        }
    }

    Out.SeamPairs = Pairs.Num();
    for (const TPair<uint64, FRideSurface_SeamPair>& Entry : Pairs)
    {
        const FRideSurface_SeamPair& Pair = Entry.Value;
        if (Pair.Flagged == 0)
        {
            continue;
        }
        FFinding& Finding = Out.Findings.AddDefaulted_GetRef();
        Finding.Check = ECheck::Seam;
        Finding.Score = Pair.BestScore;
        Finding.PieceA = Pair.WitnessPiece;
        Finding.PieceB = Pair.OtherPiece;
        Finding.Witness = Pair.Witness;
        Finding.WitnessOther = Pair.WitnessOther;
        Finding.StepCm = Pair.SignedStep;
        Finding.GapCm = Pair.MaxGap;
        Finding.KinkDeg = Pair.MaxKink;
        Finding.ExcessDeg = Pair.MaxKinkExcess;
        Finding.Samples = Pair.Samples;
        Finding.FlaggedSamples = Pair.Flagged;
        ++Tally.Flagged;
    }
}

// Rim proximity and crease-line density, the two "this kink belongs to something bigger" tests.
// Returns true (and counts it) when the point is not an isolated kink.
bool RideSurface_Suppressed(const FRideSurface_Edges& Edges, const FVector3d& P, double H, bool bCheckRim,
    FCheckTally& Tally)
{
    if (bCheckRim && Edges.RimPoints.SumWithin(P, 0.0, 2.0 * H) > 0.0)
    {
        ++Tally.NearRim;
        return true;
    }
    if (Edges.Creasy.SumWithin(P, 2.0 * H, 4.5 * H) >= 2.5 * H)
    {
        ++Tally.Line;
        return true;
    }
    return false;
}

// Creases: isolated kinks inside one mesh. For each candidate edge the surface normal is read at
// +-h and +-3h across it (perpendicular to the edge, in the mean plane of its two triangles), from
// the nearest drivable triangle within 2h, giving the bends over [-3h,-h], [-h,h] and [h,3h].
// RideSurface_Classify then separates designed features from kinks, and a kink is reported only
// when it is away from rims and not on a crease line (crease edges of total length >= 2.5h in the
// annulus [2h, 4.5h] around it: a bank toe, or a jagged decimated edge along one, continues there;
// an isolated kink does not). A curve tessellated into facets reads as a smooth curve, because each
// facet's bend matches its neighbours'.
void RideSurface_Creases(const FSurface& Surface, const FRideSurface_Edges& Edges, const FAuditOptions& Options,
    FAuditResult& Out)
{
    const FDynamicMesh3& Mesh = Surface.Mesh;
    const double H = FMath::Max(Options.KinkSpanCm, 0.1);
    FCheckTally& Tally = Out.Tallies[static_cast<int32>(ECheck::Crease)];
    const IMeshSpatial::FQueryOptions Query(2.0 * H, [&Surface](int32 T) { return Surface.Drivable[T]; });
    TArray<FRideSurface_KinkPoint> Points;
    for (const int32 EdgeID : Edges.Candidates)
    {
        ++Tally.Measured;
        const FIndex2i Tris = Mesh.GetEdgeT(EdgeID);
        const FIndex2i Verts = Mesh.GetEdgeV(EdgeID);
        const FVector3d A = Mesh.GetVertex(Verts.A);
        const FVector3d B = Mesh.GetVertex(Verts.B);
        const FVector3d Along = (B - A).GetSafeNormal();
        const FVector3d Mean = (Surface.TriNormal[Tris.A] + Surface.TriNormal[Tris.B]).GetSafeNormal();
        FVector3d Across = Along.Cross(Mean).GetSafeNormal();
        if (Across.Dot(Mesh.GetTriCentroid(Tris.B) - Mesh.GetTriCentroid(Tris.A)) < 0.0)
        {
            Across = -Across;
        }
        const FVector3d P = (A + B) * 0.5;
        FVector3d N[4];
        const double Offsets[4] = {-3.0 * H, -H, H, 3.0 * H};
        bool bMeasured = true;
        for (int32 K = 0; K < 4 && bMeasured; ++K)
        {
            double DistanceSquared = 0.0;
            const int32 Hit = Surface.Tree->FindNearestTriangle(P + Across * Offsets[K], DistanceSquared, Query);
            bMeasured = Hit != FDynamicMesh3::InvalidID;
            N[K] = bMeasured ? Surface.TriNormal[Hit] : FVector3d::Zero();
        }
        if (!bMeasured)
        {
            ++Tally.Unmeasured;
            continue;
        }
        const double Before = RideSurface_Bend(N[0], N[1], Along);
        const double Centre = RideSurface_Bend(N[1], N[2], Along);
        const double After = RideSurface_Bend(N[2], N[3], Along);
        double Excess = 0.0;
        const ERideSurface_Kink Kind = RideSurface_Classify(Before, Centre, After, Options.FeatureTurnDeg, Options.CreaseDeg, Excess);
        if (Kind == ERideSurface_Kink::Feature)
        {
            ++Tally.Feature;
            continue;
        }
        if (Kind == ERideSurface_Kink::Clean || RideSurface_Suppressed(Edges, P, H, true, Tally))
        {
            continue;
        }
        if (RideSurface_IsExcluded(Options, P))
        {
            ++Tally.Excluded;
            continue;
        }
        Points.Add({P, Excess, Before, Centre, After, Surface.TriPiece[Tris.A], INDEX_NONE, 0.0});
    }
    RideSurface_Cluster(ECheck::Crease, Points, Options.CreaseDeg, Options, Out);
}

// Curvature anomalies along vertical sections: bumps, dips and kinks a section crosses, including
// across meshes. Each chain is resampled every Step cm of arc length and each segment gets its
// tangent angle (unwrapped; s right, z up). With k = Window / (2 Step), the bends at segment J are
// theta[J+k] - theta[J-k] (centre), theta[J-k] - theta[J-3k] (before) and theta[J+3k] - theta[J+k]
// (after), classified by the same rule as creases. A tangent-continuous change of radius (a flat
// running into a transition) keeps the centre bend between its neighbours and never fires; a
// curvature spike does. Crease-line density suppresses points on feature lines.
void RideSurface_Curvature(const FSurface& Surface, const FRideSurface_Edges& Edges, const FSectionChain& Chain,
    int32 LineIndex, const TArray<FVector2d>& PlanLine, const FAuditOptions& Options, FAuditResult& Out,
    TArray<FRideSurface_KinkPoint>& Points)
{
    FCheckTally& Tally = Out.Tallies[static_cast<int32>(ECheck::CurvatureJump)];
    const double Step = FMath::Max(Options.CurvatureStepCm, 0.01);
    const double H = FMath::Max(Options.KinkSpanCm, 0.1);
    const int32 K = FMath::Max(1, FMath::RoundToInt(Options.CurvatureWindowCm / (2.0 * Step)));
    const TArray<FVector2d> Samples = RideSurface_Resample(Chain.Points, Step);
    const int32 Segments = Samples.Num() - 1;
    if (Segments < 6 * K + 1)
    {
        ++Out.ChainsTooShort;
        return;
    }
    TArray<double> Theta;
    Theta.SetNum(Segments);
    for (int32 Index = 0; Index < Segments; ++Index)
    {
        const FVector2d D = Samples[Index + 1] - Samples[Index];
        Theta[Index] = FMath::RadiansToDegrees(FMath::Atan2(D.Y, D.X));
        if (Index > 0)
        {
            while (Theta[Index] - Theta[Index - 1] > 180.0) { Theta[Index] -= 360.0; }
            while (Theta[Index] - Theta[Index - 1] < -180.0) { Theta[Index] += 360.0; }
        }
    }
    for (int32 J = 3 * K; J < Segments - 3 * K; ++J)
    {
        ++Tally.Measured;
        const double Centre = Theta[J + K] - Theta[J - K];
        const double Before = Theta[J - K] - Theta[J - 3 * K];
        const double After = Theta[J + 3 * K] - Theta[J + K];
        double Excess = 0.0;
        const ERideSurface_Kink Kind = RideSurface_Classify(Before, Centre, After, Options.FeatureTurnDeg,
            Options.CurvatureExcessDeg, Excess);
        if (Kind == ERideSurface_Kink::Feature)
        {
            ++Tally.Feature;
            continue;
        }
        if (Kind == ERideSurface_Kink::Clean)
        {
            continue;
        }
        const FVector3d World = PlanToWorld(PlanLine, Samples[J].X, Samples[J].Y);
        if (RideSurface_Suppressed(Edges, World, H, false, Tally))
        {
            continue;
        }
        if (RideSurface_IsExcluded(Options, World))
        {
            ++Tally.Excluded;
            continue;
        }
        double DistanceSquared = 0.0;
        const int32 Nearest = Surface.Tree.IsValid()
            ? Surface.Tree->FindNearestTriangle(World, DistanceSquared) : FDynamicMesh3::InvalidID;
        Points.Add({World, Excess, Before, Centre, After,
            Nearest != FDynamicMesh3::InvalidID ? Surface.TriPiece[Nearest] : INDEX_NONE, LineIndex, Samples[J].X});
    }
}

void RideSurface_Stats(TArray<double>& Values, FDeviationStats& Out)
{
    Out = FDeviationStats();
    Out.Samples = Values.Num();
    if (Values.Num() == 0)
    {
        return;
    }
    Out.Min = Values[0];
    Out.Max = Values[0];
    TArray<double> Abs;
    Abs.Reserve(Values.Num());
    for (const double V : Values)
    {
        Out.Mean += V;
        Out.MeanAbs += FMath::Abs(V);
        Out.Min = FMath::Min(Out.Min, V);
        Out.Max = FMath::Max(Out.Max, V);
        Abs.Add(FMath::Abs(V));
    }
    Out.Mean /= Values.Num();
    Out.MeanAbs /= Values.Num();
    Abs.Sort();
    Out.MaxAbs = Abs.Last();
    Out.P95Abs = Abs[FMath::Clamp(FMath::CeilToInt(0.95 * Abs.Num()) - 1, 0, Abs.Num() - 1)];
}
}

// ---------------------------------------------------------------------------------------------
// FSurface
// ---------------------------------------------------------------------------------------------

int32 FSurface::AddPiece(const FDynamicMesh3& WorldMesh, const FString& Label, const FString& MeshPath)
{
    const int32 PieceIndex = Pieces.Num();
    FPiece& Piece = Pieces.AddDefaulted_GetRef();
    Piece.Label = Label;
    Piece.MeshPath = MeshPath;

    TMap<int32, int32> VertexMap;
    for (const int32 VertexID : WorldMesh.VertexIndicesItr())
    {
        VertexMap.Add(VertexID, Mesh.AppendVertex(WorldMesh.GetVertex(VertexID)));
    }
    for (const int32 TriangleID : WorldMesh.TriangleIndicesItr())
    {
        const FIndex3i T = WorldMesh.GetTriangle(TriangleID);
        int32 New = Mesh.AppendTriangle(VertexMap[T.A], VertexMap[T.B], VertexMap[T.C]);
        if (New < 0)
        {
            // Non-manifold inside the piece: keep the triangle on its own vertices, so it is still
            // measured (its edges read as open).
            New = Mesh.AppendTriangle(Mesh.AppendVertex(WorldMesh.GetVertex(T.A)),
                Mesh.AppendVertex(WorldMesh.GetVertex(T.B)), Mesh.AppendVertex(WorldMesh.GetVertex(T.C)));
            if (New >= 0)
            {
                ++Piece.DuplicatedTriangles;
            }
        }
        if (New >= 0)
        {
            if (TriPiece.Num() <= New)
            {
                TriPiece.SetNum(New + 1);
            }
            TriPiece[New] = PieceIndex;
            ++Piece.TriangleCount;
        }
    }
    return PieceIndex;
}

void FSurface::Finalize(double MaxSlopeDeg)
{
    const double CosLimit = FMath::Cos(FMath::DegreesToRadians(MaxSlopeDeg));
    const int32 MaxID = Mesh.MaxTriangleID();
    TriPiece.SetNum(MaxID);
    TriNormal.Init(FVector3d::Zero(), MaxID);
    Drivable.Init(false, MaxID);
    DrivableBounds = FBox(ForceInit);
    DrivableTriangles = 0;
    for (const int32 TriangleID : Mesh.TriangleIndicesItr())
    {
        FVector3d Normal;
        double Area = 0.0;
        FVector3d Centroid;
        Mesh.GetTriInfo(TriangleID, Normal, Area, Centroid);
        TriNormal[TriangleID] = Normal;
        if (Area > 1e-8 && Normal.Z >= CosLimit)
        {
            Drivable[TriangleID] = true;
            ++DrivableTriangles;
            const FIndex3i T = Mesh.GetTriangle(TriangleID);
            DrivableBounds += Mesh.GetVertex(T.A);
            DrivableBounds += Mesh.GetVertex(T.B);
            DrivableBounds += Mesh.GetVertex(T.C);
        }
    }
    Tree.Reset();
    if (Mesh.TriangleCount() > 0)
    {
        Tree = MakeUnique<FDynamicMeshAABBTree3>(&Mesh, true);
    }
}

// ---------------------------------------------------------------------------------------------
// Sections
// ---------------------------------------------------------------------------------------------

FVector3d PlanToWorld(const TArray<FVector2d>& PlanLine, double S, double Z)
{
    if (PlanLine.Num() == 0)
    {
        return FVector3d(0.0, 0.0, Z);
    }
    double Remaining = S;
    for (int32 Leg = 0; Leg + 1 < PlanLine.Num(); ++Leg)
    {
        const FVector2d A = PlanLine[Leg];
        const FVector2d B = PlanLine[Leg + 1];
        const double Length = FVector2d::Distance(A, B);
        if (Remaining <= Length || Leg + 2 == PlanLine.Num())
        {
            const FVector2d P = Length > 0.0 ? A + (B - A) * (Remaining / Length) : A;
            return FVector3d(P.X, P.Y, Z);
        }
        Remaining -= Length;
    }
    return FVector3d(PlanLine[0].X, PlanLine[0].Y, Z);
}

TArray<FSectionChain> CutSection(const FSurface& Surface, const TArray<FVector2d>& PlanLine,
    double JoinTolerance)
{
    TArray<FSectionChain> Raw;
    double Offset = 0.0;
    const FDynamicMesh3& Mesh = Surface.Mesh;
    for (int32 Leg = 0; Leg + 1 < PlanLine.Num(); ++Leg)
    {
        const FVector2d A = PlanLine[Leg];
        const FVector2d B = PlanLine[Leg + 1];
        const double Length = FVector2d::Distance(A, B);
        if (Length < UE_KINDA_SMALL_NUMBER)
        {
            continue;
        }
        const FVector2d Dir = (B - A) / Length;
        auto LocalS = [&A, &Dir](const FVector3d& P) { return (FVector2d(P.X, P.Y) - A).Dot(Dir); };

        // ponytail: every triangle is tested against every section plane; a 2D grid over the
        // drivable triangles is the upgrade when many lines cut a large surface.
        const TArray<PwModelAnalysis::FPlaneCutSegment> Segments = PwModelAnalysis::CutWithPlane(Mesh,
            [&Surface, &Mesh, &LocalS, Length](int32 TriangleID)
            {
                if (!Surface.Drivable[TriangleID])
                {
                    return false;
                }
                FVector3d V0, V1, V2;
                Mesh.GetTriVertices(TriangleID, V0, V1, V2);
                const double S0 = LocalS(V0);
                const double S1 = LocalS(V1);
                const double S2 = LocalS(V2);
                return FMath::Max3(S0, S1, S2) >= 0.0 && FMath::Min3(S0, S1, S2) <= Length;
            },
            FVector3d(A.X, A.Y, 0.0), FVector3d(-Dir.Y, Dir.X, 0.0));

        for (const PwModelAnalysis::FPlaneCutChain& Chain : PwModelAnalysis::ChainCutSegments(Segments))
        {
            TArray<FVector2d> Points;
            TArray<int32> Pieces;
            for (int32 Index = 0; Index < Chain.Segments.Num(); ++Index)
            {
                const PwModelAnalysis::FPlaneCutSegment& Segment = Segments[Chain.Segments[Index]];
                if (Index == 0)
                {
                    Points.Add(FVector2d(LocalS(Segment.From), Segment.From.Z));
                }
                Points.Add(FVector2d(LocalS(Segment.To), Segment.To.Z));
                Pieces.AddUnique(Surface.TriPiece[Segment.TriangleID]);
            }
            for (TArray<FVector2d>& Run : RideSurface_ClipToRange(Points, 0.0, Length))
            {
                if (Run.Num() < 2)
                {
                    continue;
                }
                for (FVector2d& P : Run)
                {
                    P.X += Offset;
                }
                FSectionChain& Out = Raw.AddDefaulted_GetRef();
                Out.Points = MoveTemp(Run);
                Out.Pieces = Pieces;
            }
        }
        Offset += Length;
    }

    for (FSectionChain& Chain : Raw)
    {
        if (Chain.Points.Last().X < Chain.Points[0].X)
        {
            Algo::Reverse(Chain.Points);
        }
    }
    Raw.Sort([](const FSectionChain& L, const FSectionChain& R) { return L.Points[0].X < R.Points[0].X; });

    // Two meshes never share an edge, so their runs only meet geometrically.
    TArray<FSectionChain> Joined;
    for (FSectionChain& Chain : Raw)
    {
        int32 Best = INDEX_NONE;
        double BestDistance = JoinTolerance;
        for (int32 Index = 0; Index < Joined.Num(); ++Index)
        {
            const double Distance = FVector2d::Distance(Joined[Index].Points.Last(), Chain.Points[0]);
            if (Distance <= BestDistance)
            {
                Best = Index;
                BestDistance = Distance;
            }
        }
        if (Best == INDEX_NONE)
        {
            Joined.Add(MoveTemp(Chain));
            continue;
        }
        Joined[Best].Points.Append(Chain.Points);
        for (const int32 Piece : Chain.Pieces)
        {
            Joined[Best].Pieces.AddUnique(Piece);
        }
    }
    return Joined;
}

// ---------------------------------------------------------------------------------------------
// Audit
// ---------------------------------------------------------------------------------------------

TArray<TArray<FVector2d>> GridLines(const FBox& Bounds, double Spacing)
{
    TArray<TArray<FVector2d>> Lines;
    if (!Bounds.IsValid || Spacing <= 0.0)
    {
        return Lines;
    }
    const FVector Size = Bounds.GetSize();
    const int32 Rows = FMath::Max(1, FMath::FloorToInt(Size.Y / Spacing));
    for (int32 Row = 0; Row < Rows; ++Row)
    {
        const double Y = Bounds.Min.Y + Size.Y * (Row + 0.5) / Rows;
        Lines.Add({FVector2d(Bounds.Min.X, Y), FVector2d(Bounds.Max.X, Y)});
    }
    const int32 Columns = FMath::Max(1, FMath::FloorToInt(Size.X / Spacing));
    for (int32 Column = 0; Column < Columns; ++Column)
    {
        const double X = Bounds.Min.X + Size.X * (Column + 0.5) / Columns;
        Lines.Add({FVector2d(X, Bounds.Min.Y), FVector2d(X, Bounds.Max.Y)});
    }
    return Lines;
}

void RunAudit(const FSurface& Surface, const FAuditOptions& Options, FAuditResult& Out)
{
    Out = FAuditResult();
    if (!Surface.Tree.IsValid())
    {
        return;
    }
    FRideSurface_Edges Edges;
    RideSurface_ClassifyEdges(Surface, Options, Edges);
    if (PinWrightAudit::HasCheck(Options.Checks, ECheck::Seam))
    {
        RideSurface_Seams(Surface, Edges, Options, Out);
    }
    if (PinWrightAudit::HasCheck(Options.Checks, ECheck::Crease))
    {
        RideSurface_Creases(Surface, Edges, Options, Out);
    }
    if (PinWrightAudit::HasCheck(Options.Checks, ECheck::CurvatureJump))
    {
        // A step or gap below the seam thresholds is not a break in the section.
        const double JoinTolerance = FMath::Max(Options.MaxGapCm, Options.MaxStepCm);
        Out.SectionLines = Options.CurvatureLines.Num();
        TArray<FRideSurface_KinkPoint> Points;
        for (int32 Line = 0; Line < Options.CurvatureLines.Num(); ++Line)
        {
            const TArray<FSectionChain> Chains = CutSection(Surface, Options.CurvatureLines[Line], JoinTolerance);
            Out.SectionChains += Chains.Num();
            for (const FSectionChain& Chain : Chains)
            {
                RideSurface_Curvature(Surface, Edges, Chain, Line, Options.CurvatureLines[Line], Options, Out, Points);
            }
        }
        RideSurface_Cluster(ECheck::CurvatureJump, Points, Options.CurvatureExcessDeg, Options, Out);
    }
}

bool RenderHeatmap(const FSurface& Surface, const TArray<FFinding>& RankedFindings, int32 Width,
    int32 RankLabels, PinWrightImage::FBitmap& Out, double& OutCmPerPixel)
{
    namespace Paint = PinWrightBitmapPaint;
    if (!Surface.DrivableBounds.IsValid || !Surface.Tree.IsValid())
    {
        return false;
    }
    constexpr int32 MaxSide = 4096;
    const FBox& Bounds = Surface.DrivableBounds;
    const FVector Size = Bounds.GetSize();
    Width = FMath::Clamp(Width, 64, MaxSide);
    OutCmPerPixel = FMath::Max3(Size.X / Width, Size.Y / MaxSide, 1e-3);
    const int32 Height = FMath::Clamp(FMath::CeilToInt(Size.Y / OutCmPerPixel), 1, MaxSide);
    FString Error;
    if (!PinWrightImage::MakeBitmap(Width, Height, FColor(24, 24, 24, 255), Out, Error))
    {
        return false;
    }

    // Hillshade: one downward ray per pixel against the drivable triangles.
    const IMeshSpatial::FQueryOptions Query([&Surface](int32 T) { return Surface.Drivable[T]; });
    const FVector3d Light = FVector3d(-1.0, -1.0, 2.0).GetSafeNormal();
    const double Top = Bounds.Max.Z + 100.0;
    for (int32 Y = 0; Y < Height; ++Y)
    {
        for (int32 X = 0; X < Width; ++X)
        {
            const FRay3d Ray(FVector3d(Bounds.Min.X + (X + 0.5) * OutCmPerPixel,
                Bounds.Min.Y + (Y + 0.5) * OutCmPerPixel, Top), FVector3d(0.0, 0.0, -1.0), true);
            double RayT = 0.0;
            int32 Hit = FDynamicMesh3::InvalidID;
            if (Surface.Tree->FindNearestHitTriangle(Ray, RayT, Hit, Query))
            {
                const double Shade = 0.35 + 0.65 * FMath::Max(0.0, Surface.TriNormal[Hit].Dot(Light));
                const uint8 Grey = static_cast<uint8>(FMath::Clamp(Shade * 210.0, 0.0, 255.0));
                Out.Pixels[Y * Width + X] = FColor(Grey, Grey, Grey, 255);
            }
        }
    }

    const Paint::FSurface Canvas = Out.Surface();
    auto CheckColor = [](ECheck Check)
    {
        switch (Check)
        {
        case ECheck::Seam: return FColor(255, 40, 40, 255);
        case ECheck::Crease: return FColor(255, 160, 0, 255);
        default: return FColor(230, 60, 230, 255);
        }
    };
    Paint::FLabelStyle Style;
    Style.Scale = 2;
    // Lowest rank last, so rank 1 sits on top.
    for (int32 Rank = RankedFindings.Num() - 1; Rank >= 0; --Rank)
    {
        const FFinding& Finding = RankedFindings[Rank];
        const int32 Px = FMath::RoundToInt((Finding.Witness.X - Bounds.Min.X) / OutCmPerPixel);
        const int32 Py = FMath::RoundToInt((Finding.Witness.Y - Bounds.Min.Y) / OutCmPerPixel);
        const int32 Radius = FMath::Clamp(3 + FMath::RoundToInt(2.0 * FMath::Log2(FMath::Max(Finding.Score, 1.0))), 3, 10);
        Paint::FillRect(Canvas, Px - Radius, Py - Radius, Px + Radius, Py + Radius, Paint::FPaint(CheckColor(Finding.Check), 0.85f));
        if (Rank < RankLabels)
        {
            Paint::DrawLabel(Canvas, FString::FromInt(Rank + 1), Px + Radius + 2, Py - Radius, Style);
        }
    }
    Style.Ink = Paint::FPaint(CheckColor(ECheck::Seam));
    Paint::DrawLabel(Canvas, TEXT("SEAM"), 4, 4, Style);
    Style.Ink = Paint::FPaint(CheckColor(ECheck::Crease));
    Paint::DrawLabel(Canvas, TEXT("CREASE"), 4 + Paint::MeasureLabelTextWidth(TEXT("SEAM "), Style.Scale) + 8, 4, Style);
    Style.Ink = Paint::FPaint(CheckColor(ECheck::CurvatureJump));
    Paint::DrawLabel(Canvas, TEXT("CURVATURE"), 4 + Paint::MeasureLabelTextWidth(TEXT("SEAM CREASE "), Style.Scale) + 16, 4, Style);
    return true;
}

// ---------------------------------------------------------------------------------------------
// Profile compare
// ---------------------------------------------------------------------------------------------

FProfileComparison CompareProfile(const TArray<FSectionChain>& Chains, const TArray<FVector2d>& Reference,
    double SampleStep, double HoleDistance)
{
    FProfileComparison Out;
    TArray<TPair<FVector2d, FVector2d>> Segments;
    for (const FSectionChain& Chain : Chains)
    {
        for (int32 Index = 0; Index + 1 < Chain.Points.Num(); ++Index)
        {
            Segments.Add({Chain.Points[Index], Chain.Points[Index + 1]});
        }
    }

    struct FSample { FVector2d P; FVector2d Tangent; };
    TArray<FSample> Samples;
    const double Step = FMath::Max(SampleStep, 0.01);
    for (int32 Index = 0; Index + 1 < Reference.Num(); ++Index)
    {
        const FVector2d A = Reference[Index];
        const FVector2d B = Reference[Index + 1];
        const double Length = FVector2d::Distance(A, B);
        if (Length <= 0.0)
        {
            continue;
        }
        const FVector2d Tangent = (B - A) / Length;
        const int32 Count = FMath::Max(1, FMath::CeilToInt(Length / Step));
        for (int32 K = 0; K < Count; ++K)
        {
            Samples.Add({A + Tangent * (Length * K / Count), Tangent});
        }
        if (Index + 2 == Reference.Num())
        {
            Samples.Add({B, Tangent});
        }
    }

    TArray<double> Vertical;
    TArray<double> Normal;
    bool bInHole = false;
    double HoleFrom = 0.0;
    double HoleTo = 0.0;
    for (const FSample& Sample : Samples)
    {
        ++Out.Samples;
        double Best = TNumericLimits<double>::Max();
        FVector2d BestQ = Sample.P;
        for (const TPair<FVector2d, FVector2d>& Segment : Segments)
        {
            const FVector2d Q = RideSurface_ClosestOnSegment(Sample.P, Segment.Key, Segment.Value);
            const double Distance = FVector2d::Distance(Sample.P, Q);
            if (Distance < Best)
            {
                Best = Distance;
                BestQ = Q;
            }
        }
        if (Best > HoleDistance)
        {
            if (!bInHole)
            {
                bInHole = true;
                HoleFrom = Sample.P.X;
            }
            HoleTo = Sample.P.X;
            continue;
        }
        if (bInHole)
        {
            Out.Holes.Add(FVector2d(HoleFrom, HoleTo));
            bInHole = false;
        }
        ++Out.Covered;

        const FVector2d Up(-Sample.Tangent.Y, Sample.Tangent.X);
        const double Signed = (BestQ - Sample.P).Dot(Up) >= 0.0 ? Best : -Best;
        Normal.Add(Signed);
        if (FMath::Abs(Signed) >= FMath::Abs(Out.WorstNormal))
        {
            Out.WorstNormal = Signed;
            Out.WorstAt = Sample.P;
        }

        // Vertical: the cut crossing this s nearest in z. Undefined where the cut is vertical or
        // absent at this s, which is why it may count fewer samples than Normal.
        bool bAny = false;
        double BestVertical = 0.0;
        for (const TPair<FVector2d, FVector2d>& Segment : Segments)
        {
            const FVector2d A = Segment.Key;
            const FVector2d B = Segment.Value;
            const double Lo = FMath::Min(A.X, B.X);
            const double Hi = FMath::Max(A.X, B.X);
            if (Hi - Lo < 1e-9 || Sample.P.X < Lo || Sample.P.X > Hi)
            {
                continue;
            }
            const double Z = A.Y + (B.Y - A.Y) * (Sample.P.X - A.X) / (B.X - A.X);
            if (!bAny || FMath::Abs(Z - Sample.P.Y) < FMath::Abs(BestVertical))
            {
                BestVertical = Z - Sample.P.Y;
                bAny = true;
            }
        }
        if (bAny)
        {
            Vertical.Add(BestVertical);
        }
    }
    if (bInHole)
    {
        Out.Holes.Add(FVector2d(HoleFrom, HoleTo));
    }
    Out.Coverage = Out.Samples > 0 ? static_cast<double>(Out.Covered) / Out.Samples : 0.0;
    RideSurface_Stats(Vertical, Out.Vertical);
    RideSurface_Stats(Normal, Out.Normal);
    return Out;
}

void RenderProfilePlot(const TArray<FSectionChain>& Chains, const TArray<FVector2d>& Reference,
    const FProfileComparison& Comparison, int32 Width, PinWrightImage::FBitmap& Out)
{
    namespace Paint = PinWrightBitmapPaint;
    FBox2d Bounds(ForceInit);
    for (const FSectionChain& Chain : Chains)
    {
        for (const FVector2d& P : Chain.Points) { Bounds += P; }
    }
    for (const FVector2d& P : Reference) { Bounds += P; }
    if (!Bounds.bIsValid)
    {
        Bounds = FBox2d(FVector2d::Zero(), FVector2d(1.0, 1.0));
    }
    constexpr int32 MaxSide = 4096;
    constexpr int32 Pad = 32;
    Width = FMath::Clamp(Width, 200, MaxSide);
    const FVector2d Size(FMath::Max(Bounds.GetSize().X, 1.0), FMath::Max(Bounds.GetSize().Y, 1.0));
    const double Scale = FMath::Min((Width - 2.0 * Pad) / Size.X, (MaxSide - 2.0 * Pad) / Size.Y);
    const int32 Height = FMath::Clamp(FMath::CeilToInt(Size.Y * Scale) + 2 * Pad, 100, MaxSide);
    FString Error;
    if (!PinWrightImage::MakeBitmap(Width, Height, FColor(20, 20, 28, 255), Out, Error))
    {
        return;
    }
    const Paint::FSurface Canvas = Out.Surface();
    auto Px = [&](const FVector2d& P)
    {
        return FIntPoint(Pad + FMath::RoundToInt((P.X - Bounds.Min.X) * Scale),
            Height - Pad - FMath::RoundToInt((P.Y - Bounds.Min.Y) * Scale));
    };
    auto Polyline = [&](const TArray<FVector2d>& Points, int32 Thickness, const Paint::FPaint& Pen)
    {
        for (int32 Index = 0; Index + 1 < Points.Num(); ++Index)
        {
            const FIntPoint A = Px(Points[Index]);
            const FIntPoint B = Px(Points[Index + 1]);
            Paint::DrawLine(Canvas, A.X, A.Y, B.X, B.Y, Thickness, Pen);
        }
    };
    Polyline(Reference, 3, Paint::FPaint(FColor(60, 220, 90, 255)));
    for (const FSectionChain& Chain : Chains)
    {
        Polyline(Chain.Points, 1, Paint::FPaint(FColor(255, 255, 255, 255)));
    }
    for (const FVector2d& Hole : Comparison.Holes)
    {
        const int32 X0 = Px(FVector2d(Hole.X, Bounds.Min.Y)).X;
        const int32 X1 = Px(FVector2d(Hole.Y, Bounds.Min.Y)).X;
        Paint::FillRect(Canvas, X0, Height - Pad + 6, FMath::Max(X0, X1), Height - Pad + 12, Paint::FPaint(FColor(255, 40, 40, 255)));
    }
    Paint::FLabelStyle Style;
    Paint::DrawLabel(Canvas, FString::Printf(TEXT("S %.1f-%.1f CM  Z %.1f-%.1f CM"),
        Bounds.Min.X, Bounds.Max.X, Bounds.Min.Y, Bounds.Max.Y), 4, 4, Style);
    Paint::DrawLabel(Canvas, FString::Printf(TEXT("NORMAL MAX %.2f P95 %.2f CM  COVER %.0f"),
        Comparison.Normal.MaxAbs, Comparison.Normal.P95Abs, Comparison.Coverage * 100.0), 4, 22, Style);
}
}
