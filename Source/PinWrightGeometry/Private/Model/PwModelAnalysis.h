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
