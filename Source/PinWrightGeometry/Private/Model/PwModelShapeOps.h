// Copyright (c) 2026 Alexander Penkin. MIT License.

// PwModelShapeOps.h - the .pwmodel ops with no geometry.* verb behind them that build or edit a
// mesh directly: `loft`, `hexahedron`, the region edits (`set_material`, `delete_faces`),
// `vertex_color_ramp`, and the reference-distance measurement model.validate answers.
// docs/pwmodel-format.md documents each one; docs/research/hub-as-pwmodel-audit-2026-12.md is
// why they exist.
#pragma once

#include "CoreMinimal.h"

#include "Handlers/Geometry/GeometryOps.h"

class UDynamicMesh;
namespace UE { namespace Geometry { class FDynamicMesh3; } }

namespace PwModelShapeOps
{
    // One closed cross-section per frame, stitched point for point. Sections[i] lies in
    // Frames[i]'s local Y-Z plane (u = Y, v = Z), then Local applies. Refuses (FOpResult failure)
    // a section/frame count mismatch, sections of unequal length, fewer than 3 points, or a
    // non-simple section. Oriented outward whichever way the sections are walked.
    GeometryOps::FOpResult GenerateLoft(UDynamicMesh* Mesh, const TArray<TArray<FVector2D>>& Sections,
        const TArray<FTransform>& Frames, bool bClosedPath, bool bCap, const FTransform& Local);

    // Eight corners: bottom ring 0-3, top ring 4-7 in the same order. A unit box moved
    // trilinearly onto them, so one polygroup per face. Refuses a fold or inversion at any corner.
    GeometryOps::FOpResult GenerateHexahedron(UDynamicMesh* Mesh, TArray<FVector> Corners, const FTransform& Local);

    // A triangle is in the region when every selector that is set accepts it: its face normal
    // within AngleTolerance degrees of Direction, its centroid inside Box.
    struct FRegion
    {
        bool bHasDirection = false;
        FVector Direction = FVector::UpVector;
        double AngleTolerance = 45.0;
        bool bHasBox = false;
        FBox Box = FBox(ForceInit);
        // filter_outline: an X-Y polygon (even-odd). The mesh is first cut along its edges, so the
        // selection by centroid follows the outline instead of the triangles' saw teeth.
        TArray<FVector2d> Outline;

        bool IsSet() const { return bHasDirection || bHasBox || Outline.Num() >= 3; }
    };
    TArray<int32> SelectRegion(const UE::Geometry::FDynamicMesh3& Mesh, const FRegion& Region);

    GeometryOps::FOpResult SetMaterialInRegion(UDynamicMesh* Mesh, const FRegion& Region, int32 MaterialID);
    GeometryOps::FOpResult DeleteFacesInRegion(UDynamicMesh* Mesh, const FRegion& Region);

    // Axis 0/1/2 = X/Y/Z. Start != End; values outside the span hold the end colour.
    GeometryOps::FOpResult VertexColorRamp(UDynamicMesh* Mesh, int32 Axis, double Start, double End,
        const FLinearColor& StartColor, const FLinearColor& EndColor, GeometryOps::EColorChannels Channels);

    // Area-weighted, deterministic surface samples (triangle centroids subdivided by a fixed
    // lattice), at most MaxSamples. Include filters triangles; null takes all.
    TArray<FVector> SampleSurface(const UE::Geometry::FDynamicMesh3& Mesh, int32 MaxSamples,
        TFunctionRef<bool(int32)> Include);

    // Distance from each point to the nearest triangle Include accepts.
    struct FDistanceStats
    {
        int32 Samples = 0;
        double Max = 0.0;
        double Mean = 0.0;
        int32 Outside = 0;        // samples farther than the tolerance
        FVector Worst = FVector::ZeroVector;
    };
    FDistanceStats MeasurePointsToMesh(const UE::Geometry::FDynamicMesh3& Mesh,
        TFunctionRef<bool(int32)> Include, const TArray<FVector>& Points, double Tolerance);
}

// The OBJ `v`/`f` reader geometry.import_obj uses (MeshIOHandler.cpp), exposed for the
// reference check so there is one OBJ parser.
bool PwMeshIO_ParseObjText(const FString& Text, TArray<FVector>& OutVertices, TArray<FIntVector>& OutTriangles);
