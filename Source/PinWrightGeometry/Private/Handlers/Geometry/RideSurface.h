// Copyright (c) 2026 Alexander Penkin. MIT License.

// RideSurface.h - measurements over a set of placed meshes treated as ONE drivable surface:
// seams between meshes, creases inside a mesh, curvature jumps along vertical sections, and a
// vertical section compared against a drawn reference profile. Backs geometry.audit_ride_surface
// and geometry.compare_section (RideSurfaceHandler.cpp).
//
// Pure geometry over world-space FDynamicMesh3 copies: no actors, no assets, no JSON except the
// two image renderers' bitmap output. The handler turns actors into pieces; the tests build pieces
// from synthetic meshes, so every number here is checkable without project content.
//
// Units are world centimetres, +Z up. "Drivable" means a triangle whose facing normal is within
// MaxSlopeDeg of +Z, so slab side walls and undersides never take part.
#pragma once

#include "CoreMinimal.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAABBTree3.h"

namespace PinWrightImage { struct FBitmap; }

namespace RideSurface
{
    struct FPiece
    {
        FString Label;     // actor label, plus component / instance when an actor has several
        FString MeshPath;  // the static mesh asset the triangles came from
        int32 TriangleCount = 0;
        int32 DuplicatedTriangles = 0; // non-manifold triangles kept on their own vertices
    };

    // Every piece appended into one mesh. Pieces never share vertices, so every edge belongs to
    // one piece and a seam is always between two pieces' boundaries. Not copyable: the tree points
    // at Mesh.
    class FSurface
    {
    public:
        FSurface() = default;
        FSurface(const FSurface&) = delete;
        FSurface& operator=(const FSurface&) = delete;

        // WorldMesh is already in world space. Returns the piece index.
        int32 AddPiece(const UE::Geometry::FDynamicMesh3& WorldMesh, const FString& Label,
            const FString& MeshPath);
        // Classify drivable triangles and build the spatial tree. Call once, after the last piece.
        void Finalize(double MaxSlopeDeg);

        UE::Geometry::FDynamicMesh3 Mesh;
        TArray<int32> TriPiece;
        TArray<int32> TriComponent; // edge-connected component (all triangles), set by Finalize
        TArray<FVector3d> TriNormal;
        TArray<bool> Drivable;
        TArray<FPiece> Pieces;
        FBox DrivableBounds = FBox(ForceInit);
        int32 DrivableTriangles = 0;
        TUniquePtr<UE::Geometry::FDynamicMeshAABBTree3> Tree;
    };

    // A plan polyline (world XY) with an optional Z. bHasZ false means distances are measured in
    // plan only.
    struct FPolyline
    {
        TArray<FVector3d> Points;
        bool bHasZ = false;
        double RadiusCm = -1.0; // < 0: the caller's shared radius
    };

    // ---- vertical sections ----

    // One connected run of a vertical section in (s, z): s is the distance along the plan line
    // from its first point, z is world Z. Pieces are the indices of the meshes it crosses.
    struct FSectionChain
    {
        TArray<FVector2d> Points;
        TArray<int32> Pieces;
    };

    // Cut the drivable triangles with the vertical plane(s) through PlanLine (>= 2 XY points;
    // each leg is its own plane and s continues across legs). Chains run with s increasing and
    // runs from different pieces are joined where their ends lie within JoinTolerance.
    TArray<FSectionChain> CutSection(const FSurface& Surface, const TArray<FVector2d>& PlanLine,
        double JoinTolerance);
    // World point at distance S along PlanLine, at height Z.
    FVector3d PlanToWorld(const TArray<FVector2d>& PlanLine, double S, double Z);

    // ---- audit ----

    enum class ECheck : uint8
    {
        Seam,
        Crease,
        CurvatureJump,
        Count
    };
    constexpr int32 CheckCount = static_cast<int32>(ECheck::Count);

    // The thresholds below were tuned offline on a decimated, tiled skatepark (2026-12-10) and are
    // starting values, not universal ones; every one is a wire parameter.
    struct FAuditOptions
    {
        uint32 Checks = 0b111;
        // Net turn of the surface across a kink stencil at or above this (or any one window of it
        // at or above twice this) is a designed feature: a rolled edge, a fillet, a bank toe, a
        // coping. Also the dihedral above which a drivable triangle meeting a non-drivable one is
        // a mesh rim (where another mesh can join).
        double FeatureTurnDeg = 20.0;
        // An isolated kink: the bend across an edge exceeds the range set by the bends just
        // before and after it by more than this. Also the seam normal-kink threshold.
        double CreaseDeg = 12.0;
        // Kink stencil step h: normals at +-h and +-3h across the edge. Rim suppression radius is
        // 2h; the crease-line annulus is [2h, 4.5h] with 2.5h of supporting crease length.
        double KinkSpanCm = 8.0;
        double MaxStepCm = 0.5;
        double MaxGapCm = 1.0;
        double SeamSearchRadiusCm = 10.0;
        double SeamSampleSpacingCm = 5.0;
        // Section anomaly: the bend over the window centred on a point lies outside the range of
        // the bends over the windows either side by more than this.
        double CurvatureExcessDeg = 12.0;
        double CurvatureStepCm = 2.0;
        double CurvatureWindowCm = 20.0;
        // crispEdges "report": a turn of FeatureTurnDeg or more concentrated at one edge (seam or
        // crease) is a finding unless an Exclude line covers it; rolled edges stay designed. The
        // caller passes every designed crisp line, and what is left is crisp and not designed.
        bool bReportCrispEdges = false;
        // Flagged points of one check within this distance of a finding join it.
        double ClusterRadiusCm = 100.0;
        TArray<TArray<FVector2d>> CurvatureLines; // plan polylines to section
        TArray<FPolyline> Exclude;
        double ExcludeRadiusCm = 5.0;
        // Plan polygons the ride surface lies in; empty means everywhere. Measurements outside are
        // counted, not reported.
        TArray<TArray<FVector2d>> RideArea;
        // Solid features that cover or shut off concrete (walls, coping, boxes). A measurement under
        // one, or within BlockerClearanceCm of one, is counted, not reported. Not owned.
        const FSurface* Blockers = nullptr;
        double BlockerClearanceCm = 5.0;
    };

    struct FFinding
    {
        ECheck Check = ECheck::Seam;
        double Score = 0.0; // worst measured value over its threshold; > 1 for every finding
        int32 PieceA = INDEX_NONE;
        int32 PieceB = INDEX_NONE;
        FVector3d Witness = FVector3d::Zero();
        FVector3d WitnessOther = FVector3d::Zero(); // seam: the point across the seam
        // Seam: the step of the worst-|step| sample (signed, + means PieceB above PieceA along
        // PieceA's normal), the widest gap, the largest normal kink across the seam. PieceB may
        // equal PieceA where one mesh has an open seam inside itself.
        double StepCm = 0.0;
        double GapCm = 0.0;
        double KinkDeg = 0.0;
        int32 Samples = 0;
        int32 FlaggedSamples = 0;
        // Crease and curvature: the worst point's excess over the range of its neighbours, and the
        // three bends it came from (centre, before, after; signed degrees), plus how many flagged
        // points the finding gathers.
        double ExcessDeg = 0.0;
        double BendDeg = 0.0;
        double BendBeforeDeg = 0.0;
        double BendAfterDeg = 0.0;
        int32 Points = 0;
        // Curvature: section line index and s along it.
        int32 Line = INDEX_NONE;
        double S = 0.0;
    };

    struct FCheckTally
    {
        int32 Measured = 0;   // seam: matched samples; crease: candidate edges; curvature: section points
        int32 Flagged = 0;    // findings
        int32 Points = 0;     // flagged points before clustering (crease, curvature)
        int32 Excluded = 0;   // dropped by the exclusion polylines
        int32 Feature = 0;    // designed features (net turn >= FeatureTurnDeg)
        int32 Line = 0;       // on a crease line (dense crease edges around it)
        int32 NearRim = 0;    // within 2h of a mesh rim
        int32 Unmeasured = 0; // the stencil left the drivable surface
        int32 OutsideRideArea = 0;
        int32 Blocked = 0;    // under or against a blocker
    };

    struct FAuditResult
    {
        TArray<FFinding> Findings;
        FCheckTally Tallies[CheckCount];
        int32 RimSamples = 0;            // seam samples taken on mesh rims
        int32 FreeRimSamples = 0;        // ... with no other surface across them
        int32 SeamPairs = 0;             // piece pairs (or one piece with itself) that share a seam
        int32 SectionLines = 0;
        int32 SectionChains = 0;
        int32 ChainsTooShort = 0;        // shorter than the curvature stencil: not measured
    };

    void RunAudit(const FSurface& Surface, const FAuditOptions& Options, FAuditResult& Out);

    // Plan grid of section lines along X and along Y over Bounds, Spacing apart.
    TArray<TArray<FVector2d>> GridLines(const FBox& Bounds, double Spacing);

    // Top-down hillshade of the drivable surface with each finding as a coloured marker (seam red,
    // crease orange, curvature magenta) and the first RankLabels ranks numbered. Image right = +X,
    // image down = +Y. Returns false when the surface has no drivable triangles.
    bool RenderHeatmap(const FSurface& Surface, const TArray<FFinding>& RankedFindings, int32 Width,
        int32 RankLabels, PinWrightImage::FBitmap& Out, double& OutCmPerPixel);

    // ---- profile compare ----

    struct FDeviationStats
    {
        int32 Samples = 0;
        double Mean = 0.0;     // signed
        double MeanAbs = 0.0;
        double P95Abs = 0.0;
        double MaxAbs = 0.0;
        double Min = 0.0;
        double Max = 0.0;
    };

    struct FProfileComparison
    {
        int32 Samples = 0;
        int32 Covered = 0;           // reference samples with a cut within HoleDistance
        double Coverage = 0.0;
        FDeviationStats Vertical;    // cut z - reference z at the reference s (covered samples)
        FDeviationStats Normal;      // distance to the cut, + where the cut lies on the reference's up side
        TArray<FVector2d> Holes;     // (sFrom, sTo) runs of uncovered reference samples
        FVector2d WorstAt = FVector2d::Zero(); // reference (s, z) of the largest |normal|
        double WorstNormal = 0.0;
    };

    // Reference is a polyline in (s, z) cm. It is resampled every SampleStep along its length.
    FProfileComparison CompareProfile(const TArray<FSectionChain>& Chains,
        const TArray<FVector2d>& Reference, double SampleStep, double HoleDistance);

    // (s, z) plot at equal scale: cut chains white, reference green, holes red along the bottom.
    void RenderProfilePlot(const TArray<FSectionChain>& Chains, const TArray<FVector2d>& Reference,
        const FProfileComparison& Comparison, int32 Width, PinWrightImage::FBitmap& Out);
}
