// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Model/PwModelAnalysis.h"

#include "Distance/DistTriangle3Triangle3.h"

#include "Intersection/IntrTriangle3Triangle3.h"

namespace PwModelAnalysis
{
using namespace UE::Geometry;

namespace
{
// Each triangle has a vertex strictly on both sides of the other's plane, and they meet: the
// surfaces pass through each other. The engine's own test also counts touching - a face resting
// on a face, or an edge lying on one - which is contact, not a crossing.
bool PwAnalysis_TrianglesCross(const FTriangle3d& A, const FTriangle3d& B)
{
    constexpr double Epsilon = 1e-4;
    auto Straddles = [](const FTriangle3d& Triangle, const FTriangle3d& Plane)
    {
        const FVector3d Normal = Plane.Normal();
        const double Offset = Normal.Dot(Plane.V[0]);
        bool bAbove = false;
        bool bBelow = false;
        for (int32 Index = 0; Index < 3; ++Index)
        {
            const double Signed = Normal.Dot(Triangle.V[Index]) - Offset;
            bAbove |= Signed > Epsilon;
            bBelow |= Signed < -Epsilon;
        }
        return bAbove && bBelow;
    };
    return Straddles(A, B) && Straddles(B, A) && FIntrTriangle3Triangle3d::Intersects(A, B);
}
}

FPartTrees::FPartTrees(const FDynamicMesh3& InMesh, const TMap<int32, int32>& TriangleToPart, int32 PartCount)
    : Mesh(InMesh)
{
    PartTriangles.SetNum(PartCount);
    for (const int32 TriangleID : Mesh.TriangleIndicesItr())
    {
        const int32* Part = TriangleToPart.Find(TriangleID);
        if (Part && PartTriangles.IsValidIndex(*Part))
        {
            PartTriangles[*Part].Add(TriangleID);
        }
    }
    Trees.SetNum(PartCount);
}

bool FPartTrees::HasTriangles(int32 Part) const
{
    return PartTriangles.IsValidIndex(Part) && PartTriangles[Part].Num() > 0;
}

bool FPartTrees::Measure(int32 PartA, int32 PartB, double MaxDistance, FPwModelPartDistance& Out)
{
    if (!HasTriangles(PartA) || !HasTriangles(PartB))
    {
        return false;
    }
    for (const int32 Part : {PartA, PartB})
    {
        if (!Trees[Part])
        {
            Trees[Part] = MakeUnique<FDynamicMeshAABBTree3>(&Mesh, false);
            Trees[Part]->Build(PartTriangles[Part]);
        }
    }

    FDynamicMeshAABBTree3::FQueryOptions Options;
    Options.MaxDistance = MaxDistance;
    double Distance = TNumericLimits<double>::Max();
    const FIndex2i Nearest = Trees[PartA]->FindNearestTriangles(*Trees[PartB], nullptr, Distance, Options);
    if (Nearest.A == IndexConstants::InvalidID || Nearest.B == IndexConstants::InvalidID)
    {
        return false;
    }

    FTriangle3d TriangleA, TriangleB;
    Mesh.GetTriVertices(Nearest.A, TriangleA.V[0], TriangleA.V[1], TriangleA.V[2]);
    Mesh.GetTriVertices(Nearest.B, TriangleB.V[0], TriangleB.V[1], TriangleB.V[2]);
    FDistTriangle3Triangle3d Closest(TriangleA, TriangleB);

    Out.PartA = PartA;
    Out.PartB = PartB;
    Out.Distance = Closest.Get();
    Out.PointA = FVector(Closest.TriangleClosest[0]);
    Out.PointB = FVector(Closest.TriangleClosest[1]);
    // Only a pair that already touches can cross; skipping the test elsewhere keeps the contact
    // graph at one nearest-pair query per candidate pair.
    Out.bIntersects = Out.Distance <= 1e-3
        && Trees[PartA]->find_any_intersection(Trees[PartA]->RootIndex, *Trees[PartB], nullptr,
            Trees[PartB]->RootIndex, 0, PwAnalysis_TrianglesCross,
            FDynamicMeshAABBTree3::FQueryOptions(), FDynamicMeshAABBTree3::FQueryOptions());
    return true;
}

TArray<FPlaneCutSegment> CutWithPlane(const FDynamicMesh3& Mesh, TFunctionRef<bool(int32)> Include,
    const FVector3d& Origin, const FVector3d& Normal)
{
    // One oriented segment per crossed triangle, from the point on its edge that climbs through
    // the plane to the point on the edge that descends. A welded neighbour walks the shared edge
    // the other way, so its segment starts where this one ends: chaining by edge id recovers the
    // polylines (ChainCutSegments).
    TArray<FPlaneCutSegment> Segments;
    for (const int32 TriangleID : Mesh.TriangleIndicesItr())
    {
        if (!Include(TriangleID))
        {
            continue;
        }
        const FIndex3i Tri = Mesh.GetTriangle(TriangleID);
        const FIndex3i Edges = Mesh.GetTriEdges(TriangleID);
        FVector3d V[3];
        double D[3];
        for (int32 J = 0; J < 3; ++J)
        {
            V[J] = Mesh.GetVertex(Tri[J]);
            D[J] = (V[J] - Origin).Dot(Normal);
        }

        int32 Up = INDEX_NONE;
        int32 Down = INDEX_NONE;
        for (int32 J = 0; J < 3; ++J)
        {
            const bool bAbove = D[J] >= 0.0;
            const bool bNextAbove = D[(J + 1) % 3] >= 0.0;
            if (!bAbove && bNextAbove)
            {
                Up = J;
            }
            else if (bAbove && !bNextAbove)
            {
                Down = J;
            }
        }
        if (Up == INDEX_NONE || Down == INDEX_NONE)
        {
            continue;
        }

        auto Cross = [&V, &D](int32 J)
        {
            const int32 K = (J + 1) % 3;
            const double T = D[J] / (D[J] - D[K]);
            return V[J] + (V[K] - V[J]) * T;
        };
        Segments.Add({Edges[Up], Edges[Down], TriangleID, Cross(Up), Cross(Down)});
    }
    return Segments;
}

TArray<FPlaneCutChain> ChainCutSegments(const TArray<FPlaneCutSegment>& Segments)
{
    // ponytail: one segment per start edge; a non-manifold edge shared by more than two
    // triangles keeps the first and reports the rest as open chains.
    TMap<int32, int32> ByFromEdge;
    TSet<int32> ToEdges;
    for (int32 Index = 0; Index < Segments.Num(); ++Index)
    {
        ByFromEdge.FindOrAdd(Segments[Index].FromEdge, Index);
        ToEdges.Add(Segments[Index].ToEdge);
    }

    TArray<FPlaneCutChain> Chains;
    TArray<bool> Visited;
    Visited.SetNumZeroed(Segments.Num());
    auto Walk = [&](int32 Start, bool bClosed)
    {
        FPlaneCutChain& Chain = Chains.AddDefaulted_GetRef();
        Chain.bClosed = bClosed;
        for (int32 Current = Start; Current != INDEX_NONE && !Visited[Current];)
        {
            Visited[Current] = true;
            Chain.Segments.Add(Current);
            const int32* Next = ByFromEdge.Find(Segments[Current].ToEdge);
            Current = Next ? *Next : INDEX_NONE;
        }
    };
    // Heads first: a chain whose start no segment reaches is open. What is left is loops.
    for (int32 Index = 0; Index < Segments.Num(); ++Index)
    {
        if (!Visited[Index] && !ToEdges.Contains(Segments[Index].FromEdge))
        {
            Walk(Index, false);
        }
    }
    for (int32 Index = 0; Index < Segments.Num(); ++Index)
    {
        if (!Visited[Index])
        {
            Walk(Index, true);
        }
    }
    return Chains;
}

FPwModelSection MeasureSection(const FDynamicMesh3& Mesh, TFunctionRef<bool(int32)> Include, double Z)
{
    // The summed shoelace terms of the oriented segments give the enclosed area with holes
    // subtracted.
    const TArray<FPlaneCutSegment> Segments =
        CutWithPlane(Mesh, Include, FVector3d(0.0, 0.0, Z), FVector3d::UnitZ());

    FPwModelSection Section;
    Section.Z = Z;
    double SignedArea2 = 0.0;
    for (const FPlaneCutSegment& Segment : Segments)
    {
        const FVector2d From(Segment.From.X, Segment.From.Y);
        const FVector2d To(Segment.To.X, Segment.To.Y);
        SignedArea2 += From.X * To.Y - To.X * From.Y;
        Section.Perimeter += FVector2d::Distance(From, To);
        Section.Bounds += FVector2D(From);
        Section.Bounds += FVector2D(To);
    }
    for (const FPlaneCutChain& Chain : ChainCutSegments(Segments))
    {
        ++(Chain.bClosed ? Section.Loops : Section.OpenChains);
    }

    Section.Segments = Segments.Num();
    Section.Area = FMath::Abs(SignedArea2) * 0.5;
    return Section;
}

bool BoundsDiffer(const FBox& A, const FBox& B)
{
    if ((A.IsValid != 0) != (B.IsValid != 0))
    {
        return true;
    }
    return A.IsValid != 0 && (!A.Min.Equals(B.Min, 1e-3) || !A.Max.Equals(B.Max, 1e-3));
}

bool VolumeDiffers(double A, double B)
{
    return FMath::Abs(A - B) > FMath::Max(1e-3, 1e-6 * FMath::Max(FMath::Abs(A), FMath::Abs(B)));
}

FPartDiff DiffParts(const TArray<FPwModelPartInfo>& Before, const TArray<FPwModelPartInfo>& After)
{
    FPartDiff Diff;
    for (const FPwModelPartInfo& Part : After)
    {
        const FPwModelPartInfo* Previous = Before.FindByPredicate(
            [&Part](const FPwModelPartInfo& Candidate) { return Candidate.PartName == Part.PartName; });
        if (!Previous)
        {
            Diff.Added.Add(Part.PartName);
        }
        else if (Previous->MeshTriangleCount != Part.MeshTriangleCount
            || Previous->bMeshIsClosed != Part.bMeshIsClosed
            || VolumeDiffers(Previous->MeshSignedVolume, Part.MeshSignedVolume)
            || BoundsDiffer(Previous->MeshBounds, Part.MeshBounds))
        {
            Diff.Changed.Emplace(*Previous, Part);
        }
        else
        {
            ++Diff.Unchanged;
        }
    }
    for (const FPwModelPartInfo& Part : Before)
    {
        if (!After.ContainsByPredicate(
                [&Part](const FPwModelPartInfo& Candidate) { return Candidate.PartName == Part.PartName; }))
        {
            Diff.Removed.Add(Part.PartName);
        }
    }
    return Diff;
}
}
