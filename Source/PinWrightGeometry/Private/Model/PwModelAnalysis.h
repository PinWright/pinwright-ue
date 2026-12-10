// Copyright (c) 2026 Alexander Penkin. MIT License.

// PwModelAnalysis.h - measurements over the merged mesh that the compile report answers:
// part-to-part distance (contact graph and clearance), horizontal sections, and the part diff
// between two compile results. Pure geometry; no diagnostics, no JSON.
#pragma once

#include "CoreMinimal.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAABBTree3.h"
#include "Model/PwModelCompiler.h"

namespace PwModelAnalysis
{
    // One AABB tree per part over that part's triangles in the merged mesh.
    class FPartTrees
    {
    public:
        FPartTrees(const UE::Geometry::FDynamicMesh3& Mesh, const TMap<int32, int32>& TriangleToPart,
            int32 PartCount);

        bool HasTriangles(int32 Part) const;
        const TArray<int32>& Triangles(int32 Part) const { return PartTriangles[Part]; }

        // Nearest distance between two parts, or false when it exceeds MaxDistance.
        bool Measure(int32 PartA, int32 PartB, double MaxDistance, FPwModelPartDistance& Out);

    private:
        const UE::Geometry::FDynamicMesh3& Mesh;
        TArray<TArray<int32>> PartTriangles;
        TArray<TUniquePtr<UE::Geometry::FDynamicMeshAABBTree3>> Trees;
    };

    // One triangle's crossing of a plane: From lies on the edge that climbs through the plane
    // (signed distance along the normal going from negative to non-negative), To on the edge that
    // descends. A vertex exactly on the plane counts as above it.
    struct FPlaneCutSegment
    {
        int32 FromEdge = INDEX_NONE;
        int32 ToEdge = INDEX_NONE;
        int32 TriangleID = INDEX_NONE;
        FVector3d From = FVector3d::Zero();
        FVector3d To = FVector3d::Zero();
    };

    // Cut the triangles Include accepts with the plane through Origin with unit Normal. Shared by
    // MeasureSection (horizontal) and the vertical ride-surface sections (RideSurface.h).
    TArray<FPlaneCutSegment> CutWithPlane(const UE::Geometry::FDynamicMesh3& Mesh,
        TFunctionRef<bool(int32 TriangleID)> Include, const FVector3d& Origin, const FVector3d& Normal);

    // Segment indices in walk order, chained through shared edge ids (welded topology only; two
    // meshes that merely touch do not chain). Open chains first, then closed loops.
    struct FPlaneCutChain
    {
        TArray<int32> Segments;
        bool bClosed = false;
    };
    TArray<FPlaneCutChain> ChainCutSegments(const TArray<FPlaneCutSegment>& Segments);

    // Slice the triangles Include accepts with the plane z = Z. A vertex exactly on the plane
    // counts as above it, so a face lying in the plane contributes nothing and its rim is cut once.
    FPwModelSection MeasureSection(const UE::Geometry::FDynamicMesh3& Mesh,
        TFunctionRef<bool(int32 TriangleID)> Include, double Z);

    // Part diff, matched by name. A part is unchanged when its triangle count, closedness,
    // signed volume and bounds all agree within a small tolerance.
    struct FPartDiff
    {
        TArray<FString> Added;
        TArray<FString> Removed;
        TArray<TPair<FPwModelPartInfo, FPwModelPartInfo>> Changed; // (before, after)
        int32 Unchanged = 0;
    };
    FPartDiff DiffParts(const TArray<FPwModelPartInfo>& Before, const TArray<FPwModelPartInfo>& After);
    bool BoundsDiffer(const FBox& A, const FBox& B);
    bool VolumeDiffers(double A, double B);
}
