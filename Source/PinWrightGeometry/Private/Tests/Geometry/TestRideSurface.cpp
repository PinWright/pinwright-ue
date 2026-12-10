// Copyright (c) 2026 Alexander Penkin. MIT License.

// geometry.audit_ride_surface and geometry.compare_section (Handlers/Geometry/RideSurface.h):
// synthetic strips with a known step, gap, crease, radius change and quarter-pipe profile, so every
// asserted number is exact arithmetic. No project content.
#include "Misc/AutomationTest.h"

#include "Audit/AuditFramework.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Handlers/ErrorCodes.h"
#include "Handlers/Geometry/RideSurface.h"
#include "Misc/Guid.h"
#include "Tests/Infra/DispatcherTestHelpers.h"

namespace RideSurfaceTest
{
using UE::Geometry::FDynamicMesh3;
using RideSurface::ECheck;

// The (x, z) profile swept along Y from Y0 to Y1 in Rows rows, two triangles per cell, facing up.
FDynamicMesh3 Strip(const TArray<FVector2d>& Profile, double Y0 = 0.0, double Y1 = 100.0, int32 Rows = 1)
{
    FDynamicMesh3 Mesh;
    const int32 N = Profile.Num();
    for (int32 Row = 0; Row <= Rows; ++Row)
    {
        const double Y = Y0 + (Y1 - Y0) * Row / Rows;
        for (const FVector2d& P : Profile)
        {
            Mesh.AppendVertex(FVector3d(P.X, Y, P.Y));
        }
    }
    for (int32 Row = 0; Row < Rows; ++Row)
    {
        for (int32 Index = 0; Index + 1 < N; ++Index)
        {
            const int32 A = Row * N + Index;
            const int32 B = A + 1;
            const int32 C = B + N;
            const int32 D = A + N;
            Mesh.AppendTriangle(A, B, C);
            Mesh.AppendTriangle(A, C, D);
        }
    }
    if (Mesh.GetTriNormal(0).Z < 0.0)
    {
        Mesh.ReverseOrientation(false);
    }
    return Mesh;
}

// A Cells x Cells plate of Spacing cm squares at z = 0, with one vertex raised by Bump.
FDynamicMesh3 BumpPlate(int32 Cells, double Spacing, int32 BumpI, int32 BumpJ, double Bump)
{
    TArray<FVector2d> Row;
    for (int32 I = 0; I <= Cells; ++I) { Row.Add(FVector2d(I * Spacing, 0.0)); }
    FDynamicMesh3 Mesh = Strip(Row, 0.0, Cells * Spacing, Cells);
    const int32 Vertex = BumpJ * (Cells + 1) + BumpI;
    Mesh.SetVertex(Vertex, Mesh.GetVertex(Vertex) + FVector3d(0.0, 0.0, Bump));
    return Mesh;
}

// Both meshes as one (two components, no shared vertices).
FDynamicMesh3 Merge(const FDynamicMesh3& A, const FDynamicMesh3& B)
{
    FDynamicMesh3 Out = A;
    const int32 Base = Out.MaxVertexID();
    for (const int32 V : B.VertexIndicesItr()) { Out.AppendVertex(B.GetVertex(V)); }
    for (const int32 T : B.TriangleIndicesItr())
    {
        const UE::Geometry::FIndex3i Tri = B.GetTriangle(T);
        Out.AppendTriangle(Base + Tri.A, Base + Tri.B, Base + Tri.C);
    }
    return Out;
}

// A level deck rolling over a 7.5 cm radius edge in six 15 degree facets, a wall down to
// z = -30 and a floor: a designed feature, never a crease or a curvature finding.
TArray<FVector2d> RolledEdgeProfile()
{
    TArray<FVector2d> Profile;
    for (int32 X = 0; X <= 100; X += 10) { Profile.Add(FVector2d(X, 0.0)); }
    for (int32 K = 1; K <= 6; ++K)
    {
        const double A = FMath::DegreesToRadians(15.0 * K);
        Profile.Add(FVector2d(100.0 + 7.5 * FMath::Sin(A), -7.5 + 7.5 * FMath::Cos(A)));
    }
    Profile.Add(FVector2d(107.5, -30.0));
    for (double X = 117.5; X <= 207.5; X += 10.0) { Profile.Add(FVector2d(X, -30.0)); }
    return Profile;
}

// Arc around Center (x, z) of radius R, from FromDeg to ToDeg of tangent angle (0 = level,
// climbing towards +x), StepDeg apart, first point included.
TArray<FVector2d> Arc(const FVector2d& Center, double R, double FromDeg, double ToDeg, double StepDeg)
{
    TArray<FVector2d> Points;
    const int32 Count = FMath::RoundToInt((ToDeg - FromDeg) / StepDeg);
    for (int32 Index = 0; Index <= Count; ++Index)
    {
        const double A = FMath::DegreesToRadians(FromDeg + (ToDeg - FromDeg) * Index / Count);
        Points.Add(FVector2d(Center.X + R * FMath::Sin(A), Center.Y - R * FMath::Cos(A)));
    }
    return Points;
}

void AuditMeshes(const TArray<FDynamicMesh3>& Meshes, const RideSurface::FAuditOptions& Options,
    RideSurface::FAuditResult& Out)
{
    RideSurface::FSurface Surface;
    for (int32 Index = 0; Index < Meshes.Num(); ++Index)
    {
        Surface.AddPiece(Meshes[Index], FString::Printf(TEXT("Tile%d"), Index), TEXT("/Test/Tile"));
    }
    Surface.Finalize(89.5);
    RideSurface::RunAudit(Surface, Options, Out);
}

void Audit(const TArray<TArray<FVector2d>>& Profiles, const RideSurface::FAuditOptions& Options,
    RideSurface::FAuditResult& Out)
{
    TArray<FDynamicMesh3> Meshes;
    for (const TArray<FVector2d>& Profile : Profiles) { Meshes.Add(Strip(Profile)); }
    AuditMeshes(Meshes, Options, Out);
}

const RideSurface::FCheckTally& Tally(const RideSurface::FAuditResult& Result, ECheck Check)
{
    return Result.Tallies[static_cast<int32>(Check)];
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRideSurfaceSeamTest,
    "PinWright.Geometry.RideSurface.SeamStepAndGapAreMeasuredInCm",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRideSurfaceSeamTest::RunTest(const FString& Parameters)
{
    using namespace RideSurfaceTest;
    RideSurface::FAuditOptions Options;
    Options.Checks = PinWrightAudit::CheckBit(ECheck::Seam);

    // Flush neighbours: measured, and clean. The failure direction - a seam that was never
    // compared must not read like this.
    RideSurface::FAuditResult Flush;
    Audit({{{0, 0}, {100, 0}}, {{100, 0}, {200, 0}}}, Options, Flush);
    TestEqual(TEXT("flush tiles share one seam"), Flush.SeamPairs, 1);
    TestTrue(TEXT("flush seam was sampled"), Tally(Flush, ECheck::Seam).Measured > 0);
    TestEqual(TEXT("flush seam has no finding"), Flush.Findings.Num(), 0);

    // A 3 cm step.
    RideSurface::FAuditResult Step;
    Audit({{{0, 0}, {100, 0}}, {{100, 3}, {200, 3}}}, Options, Step);
    if (TestEqual(TEXT("one seam finding for the stepped pair"), Step.Findings.Num(), 1))
    {
        const RideSurface::FFinding& Finding = Step.Findings[0];
        TestTrue(TEXT("it is a seam"), Finding.Check == ECheck::Seam);
        TestEqual(TEXT("step is 3 cm"), FMath::Abs(Finding.StepCm), 3.0, 1e-3);
        TestEqual(TEXT("no gap"), Finding.GapCm, 0.0, 1e-3);
        TestEqual(TEXT("no kink"), Finding.KinkDeg, 0.0, 1e-3);
        TestEqual(TEXT("score is step over maxStepCm"), Finding.Score, 3.0 / Options.MaxStepCm, 1e-3);
        TestEqual(TEXT("witness on the seam line"), Finding.Witness.X, 100.0, 5.0);
        TestEqual(TEXT("the other witness is 3 cm away"), FVector3d::Distance(Finding.Witness, Finding.WitnessOther), 3.0, 1e-3);
        TestTrue(TEXT("both tiles named"), (Finding.PieceA == 0 && Finding.PieceB == 1) || (Finding.PieceA == 1 && Finding.PieceB == 0));
    }

    // A 3 cm gap at the same height.
    RideSurface::FAuditResult Gap;
    Audit({{{0, 0}, {100, 0}}, {{103, 0}, {203, 0}}}, Options, Gap);
    if (TestEqual(TEXT("one seam finding for the gapped pair"), Gap.Findings.Num(), 1))
    {
        TestEqual(TEXT("gap is 3 cm"), Gap.Findings[0].GapCm, 3.0, 1e-3);
        TestEqual(TEXT("no step"), Gap.Findings[0].StepCm, 0.0, 1e-3);
    }

    // Excluded seam: every sample is near the exclusion line, so nothing is flagged and the
    // samples are counted as excluded rather than vanishing.
    Options.Exclude.Add({{FVector3d(100, -20, 0), FVector3d(100, 120, 0)}, false});
    Options.ExcludeRadiusCm = 12.0;
    RideSurface::FAuditResult Excluded;
    Audit({{{0, 0}, {100, 0}}, {{100, 3}, {200, 3}}}, Options, Excluded);
    TestEqual(TEXT("excluded seam has no finding"), Excluded.Findings.Num(), 0);
    TestTrue(TEXT("excluded samples are counted"), Tally(Excluded, ECheck::Seam).Excluded > 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRideSurfaceSeamCounterpartTest,
    "PinWright.Geometry.RideSurface.SeamIgnoresWallFacesAndOwnSurface",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRideSurfaceSeamCounterpartTest::RunTest(const FString& Parameters)
{
    using namespace RideSurfaceTest;
    RideSurface::FAuditOptions Options;
    Options.Checks = PinWrightAudit::CheckBit(ECheck::Seam);

    // A deck with a 4 cm bevel at its edge, and a separate steep wall face (80 degrees, still
    // drivable) starting 0.5 cm below it. The bevel leans towards the wall, but the deck's drivable
    // side faces up: the wall is no counterpart, from either side.
    const double WallRun = 36.0 * FMath::Tan(FMath::DegreesToRadians(10.0));
    RideSurface::FAuditResult Wall;
    AuditMeshes({Strip({{0, 0}, {95, 0}, {100, -4}}), Strip({{100, -4.5}, {100 + WallRun, -40.5}})}, Options, Wall);
    TestEqual(TEXT("a wall face below a wall top is not a seam"), Wall.Findings.Num(), 0);
    TestEqual(TEXT("and nothing was paired with it"), Wall.SeamPairs, 0);
    TestTrue(TEXT("the rims were sampled"), Wall.RimSamples > 0);

    // One mesh: a deck with a 5 cm box on it, its walls welded to the deck. From the box top the
    // deck lies across the edge, but it is the same surface (one component): a ledge, not a seam.
    RideSurface::FAuditResult Own;
    AuditMeshes({Strip({{0, 0}, {50, 0}, {50, 5}, {100, 5}, {100, 0}, {200, 0}}, 0.0, 100.0, 10)}, Options, Own);
    TestEqual(TEXT("a ledge onto the mesh's own surface is not a seam"), Own.Findings.Num(), 0);
    TestTrue(TEXT("its rims found their own surface across"), Own.FreeRimSamples > 0);

    // One mesh of two open patches meeting with a 2 cm step: a real seam inside the mesh.
    RideSurface::FAuditResult Patches;
    AuditMeshes({Merge(Strip({{0, 0}, {100, 0}}), Strip({{100, 2}, {200, 2}}))}, Options, Patches);
    if (TestEqual(TEXT("two patches with a step are one seam"), Patches.Findings.Num(), 1))
    {
        TestEqual(TEXT("inside one mesh"), Patches.Findings[0].PieceA, Patches.Findings[0].PieceB);
        TestEqual(TEXT("step is 2 cm"), FMath::Abs(Patches.Findings[0].StepCm), 2.0, 1e-3);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRideSurfaceSeamKinkTest,
    "PinWright.Geometry.RideSurface.SeamKinkCountsOnlyIsolatedKinks",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRideSurfaceSeamKinkTest::RunTest(const FString& Parameters)
{
    using namespace RideSurfaceTest;
    RideSurface::FAuditOptions Options;
    Options.Checks = PinWrightAudit::CheckBit(ECheck::Seam);

    // Facet-scale disagreement: each tile's last 3 cm facet dips 7.5 degrees into the seam, a 15
    // degree kink between the two boundary facets, while the surfaces a stencil step away agree.
    const double Dip = 3.0 * FMath::Tan(FMath::DegreesToRadians(7.5));
    RideSurface::FAuditResult Facets;
    Audit({{{0, 0}, {97, 0}, {100, -Dip}}, {{100, -Dip}, {103, 0}, {200, 0}}}, Options, Facets);
    TestTrue(TEXT("facet-scale seam was measured"), Tally(Facets, ECheck::Seam).Measured > 0);
    TestEqual(TEXT("a facet-scale kink at a seam is not a finding"), Facets.Findings.Num(), 0);

    // A real kink: flat into a 15 degree incline exactly at the seam, flush.
    const double Rise = 100.0 * FMath::Tan(FMath::DegreesToRadians(15.0));
    RideSurface::FAuditResult Kink;
    Audit({{{0, 0}, {100, 0}}, {{100, 0}, {200, Rise}}}, Options, Kink);
    if (TestEqual(TEXT("an isolated kink at a seam is one finding"), Kink.Findings.Num(), 1))
    {
        const RideSurface::FFinding& Finding = Kink.Findings[0];
        TestEqual(TEXT("kink is 15 deg"), Finding.KinkDeg, 15.0, 1e-3);
        TestEqual(TEXT("its excess is 15 deg"), Finding.ExcessDeg, 15.0, 0.5);
        TestEqual(TEXT("flush"), Finding.StepCm, 0.0, 1e-3);
    }

    // A designed crisp edge: 25 degrees, above featureTurnDeg. Not a seam finding.
    const double Steep = 100.0 * FMath::Tan(FMath::DegreesToRadians(25.0));
    RideSurface::FAuditResult Crisp;
    Audit({{{0, 0}, {100, 0}}, {{100, 0}, {200, Steep}}}, Options, Crisp);
    TestEqual(TEXT("a crisp designed edge on a seam is not a finding"), Crisp.Findings.Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRideSurfaceSeamMaskTest,
    "PinWright.Geometry.RideSurface.SeamFindsAFloorStepUnlessMasked",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRideSurfaceSeamMaskTest::RunTest(const FString& Parameters)
{
    using namespace RideSurfaceTest;
    // Two tiles with skirts down to z = -30 meeting at x = 100, the second floor 7 cm lower: a real
    // floor step. Each floor's rim meets its own vertical skirt; the other tile's floor lies across.
    const TArray<FDynamicMesh3> Tiles = {
        Strip({{0, 0}, {100, 0}, {100, -30}}),
        Strip({{200, -7}, {100, -7}, {100, -30}})};
    RideSurface::FAuditOptions Options;
    Options.Checks = PinWrightAudit::CheckBit(ECheck::Seam);

    RideSurface::FAuditResult Step;
    AuditMeshes(Tiles, Options, Step);
    if (TestEqual(TEXT("a 7 cm floor step between skirted tiles is one seam"), Step.Findings.Num(), 1))
    {
        TestEqual(TEXT("step is 7 cm"), FMath::Abs(Step.Findings[0].StepCm), 7.0, 1e-3);
        TestEqual(TEXT("no gap"), Step.Findings[0].GapCm, 0.0, 1e-3);
    }

    // Outside the ride area: counted, not reported.
    RideSurface::FAuditOptions Area = Options;
    Area.RideArea.Add({FVector2d(0, 0), FVector2d(60, 0), FVector2d(60, 100), FVector2d(0, 100)});
    RideSurface::FAuditResult Outside;
    AuditMeshes(Tiles, Area, Outside);
    TestEqual(TEXT("a seam outside the ride area is not a finding"), Outside.Findings.Num(), 0);
    TestTrue(TEXT("it is counted outside the ride area"), Tally(Outside, ECheck::Seam).OutsideRideArea > 0);

    // Under a blocker (a solid plate 20 cm above the seam): counted, not reported.
    RideSurface::FSurface Blockers;
    Blockers.AddPiece(Strip({{80, 20}, {120, 20}}, -10.0, 110.0), TEXT("Blocker"), TEXT("/Test/Blocker"));
    Blockers.Finalize(180.0);
    RideSurface::FAuditOptions Covered = Options;
    Covered.Blockers = &Blockers;
    RideSurface::FAuditResult Blocked;
    AuditMeshes(Tiles, Covered, Blocked);
    TestEqual(TEXT("a seam under a blocker is not a finding"), Blocked.Findings.Num(), 0);
    TestTrue(TEXT("it is counted as blocked"), Tally(Blocked, ECheck::Seam).Blocked > 0);

    // A polyline with its own radius excludes it even when the shared radius is tiny.
    RideSurface::FAuditOptions Line = Options;
    Line.ExcludeRadiusCm = 0.1;
    RideSurface::FPolyline Along;
    Along.Points = {FVector3d(100, -20, 0), FVector3d(100, 120, 0)};
    Along.RadiusCm = 12.0;
    Line.Exclude.Add(Along);
    RideSurface::FAuditResult Excluded;
    AuditMeshes(Tiles, Line, Excluded);
    TestEqual(TEXT("a seam on an excluded line is not a finding"), Excluded.Findings.Num(), 0);
    TestTrue(TEXT("it is counted as excluded"), Tally(Excluded, ECheck::Seam).Excluded > 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRideSurfaceCrispEdgeTest,
    "PinWright.Geometry.RideSurface.CrispEdgesReportModeFindsUndesignedCrispEdges",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRideSurfaceCrispEdgeTest::RunTest(const FString& Parameters)
{
    using namespace RideSurfaceTest;
    // A flat floor cut by a planar wall at 30 degrees with no tangent toe (x = 100), and a designed
    // crisp wall top at x = 200 that the caller lists as an exclude line.
    const double Rise = 100.0 * FMath::Tan(FMath::DegreesToRadians(30.0));
    const TArray<FDynamicMesh3> Floor = {Strip({{0, 0}, {100, 0}, {200, Rise}, {300, Rise}}, 0.0, 100.0, 10)};
    RideSurface::FPolyline Designed;
    Designed.Points = {FVector3d(200, -20, 0), FVector3d(200, 120, 0)};
    Designed.RadiusCm = 10.0;

    RideSurface::FAuditOptions Options;
    Options.Checks = PinWrightAudit::CheckBit(ECheck::Crease);
    Options.Exclude.Add(Designed);
    RideSurface::FAuditResult DesignedMode;
    AuditMeshes(Floor, Options, DesignedMode);
    TestEqual(TEXT("designed mode: crisp edges are designed"), DesignedMode.Findings.Num(), 0);
    TestTrue(TEXT("designed mode: counted as designed features"), Tally(DesignedMode, ECheck::Crease).Feature > 0);

    Options.bReportCrispEdges = true;
    RideSurface::FAuditResult ReportMode;
    AuditMeshes(Floor, Options, ReportMode);
    if (TestEqual(TEXT("report mode: the undesigned 30 degree crease is one finding"), ReportMode.Findings.Num(), 1))
    {
        TestEqual(TEXT("at the floor/wall line"), ReportMode.Findings[0].Witness.X, 100.0, 1e-6);
        TestEqual(TEXT("turning 30 degrees"), ReportMode.Findings[0].ExcessDeg, 30.0, 1.0);
    }
    TestTrue(TEXT("report mode: the designed crisp line is excluded"), Tally(ReportMode, ECheck::Crease).Excluded > 0);

    // The same crease on a tile boundary: a seam kink.
    const TArray<TArray<FVector2d>> Tiles = {{{0, 0}, {100, 0}}, {{100, 0}, {200, Rise}}};
    RideSurface::FAuditOptions SeamOptions;
    SeamOptions.Checks = PinWrightAudit::CheckBit(ECheck::Seam);
    RideSurface::FAuditResult SeamDesigned;
    Audit(Tiles, SeamOptions, SeamDesigned);
    TestEqual(TEXT("designed mode: a crisp seam is designed"), SeamDesigned.Findings.Num(), 0);

    SeamOptions.bReportCrispEdges = true;
    RideSurface::FAuditResult SeamReport;
    Audit(Tiles, SeamOptions, SeamReport);
    if (TestEqual(TEXT("report mode: a crisp seam is one finding"), SeamReport.Findings.Num(), 1))
    {
        TestEqual(TEXT("kink is 30 deg"), SeamReport.Findings[0].KinkDeg, 30.0, 1e-3);
        TestEqual(TEXT("flush"), SeamReport.Findings[0].StepCm, 0.0, 1e-3);
    }

    RideSurface::FPolyline OnSeam;
    OnSeam.Points = {FVector3d(100, -20, 0), FVector3d(100, 120, 0)};
    SeamOptions.Exclude.Add(OnSeam);
    RideSurface::FAuditResult SeamExcluded;
    Audit(Tiles, SeamOptions, SeamExcluded);
    TestEqual(TEXT("report mode: a crisp seam on an exclude line is not a finding"), SeamExcluded.Findings.Num(), 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRideSurfaceCreaseTest,
    "PinWright.Geometry.RideSurface.CreaseFlagsAnIsolatedBumpNotALine",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRideSurfaceCreaseTest::RunTest(const FString& Parameters)
{
    using namespace RideSurfaceTest;
    RideSurface::FAuditOptions Options;
    Options.Checks = PinWrightAudit::CheckBit(ECheck::Crease);

    // A flat plate has no candidate edge at all.
    RideSurface::FAuditResult Flat;
    AuditMeshes({BumpPlate(20, 10.0, 10, 10, 0.0)}, Options, Flat);
    TestEqual(TEXT("flat plate: no candidate edges"), Tally(Flat, ECheck::Crease).Measured, 0);
    TestEqual(TEXT("flat plate: no finding"), Flat.Findings.Num(), 0);

    // One vertex raised 2 cm in the middle of a 10 cm grid: an isolated kink, ONE finding.
    RideSurface::FAuditResult Bump;
    AuditMeshes({BumpPlate(20, 10.0, 10, 10, 2.0)}, Options, Bump);
    if (TestEqual(TEXT("the bump is one crease finding"), Bump.Findings.Num(), 1))
    {
        const RideSurface::FFinding& Finding = Bump.Findings[0];
        TestTrue(TEXT("excess is over creaseDeg"), Finding.ExcessDeg > Options.CreaseDeg);
        TestTrue(TEXT("score is excess over creaseDeg"), FMath::IsNearlyEqual(Finding.Score, Finding.ExcessDeg / Options.CreaseDeg, 1e-9));
        TestTrue(TEXT("witness at the bump"), FVector3d::Dist2D(Finding.Witness, FVector3d(100, 100, 0)) < 15.0);
        TestTrue(TEXT("flagged points clustered into it"), Finding.Points >= 1);
    }

    // A straight 15 degree crease across a 100 cm strip (ten rows): a crease LINE, as a bank toe
    // is, so it is counted and not reported.
    const double Rise = 100.0 * FMath::Tan(FMath::DegreesToRadians(15.0));
    RideSurface::FAuditResult Line;
    AuditMeshes({Strip({{0, 0}, {100, 0}, {200, Rise}}, 0.0, 100.0, 10)}, Options, Line);
    TestEqual(TEXT("a straight crease line is not an isolated kink"), Line.Findings.Num(), 0);
    TestTrue(TEXT("it is counted on a crease line"), Tally(Line, ECheck::Crease).Line > 0);

    // A rolled edge: each facet bends 15 degrees, more than creaseDeg, but together they turn 90.
    RideSurface::FAuditResult Rolled;
    AuditMeshes({Strip(RolledEdgeProfile(), 0.0, 100.0, 10)}, Options, Rolled);
    TestEqual(TEXT("a rolled edge has no crease finding"), Rolled.Findings.Num(), 0);
    TestTrue(TEXT("its facets are candidates"), Tally(Rolled, ECheck::Crease).Measured > 0);
    TestTrue(TEXT("and read as a designed feature"), Tally(Rolled, ECheck::Crease).Feature > 0);

    // Excluded by a plan polyline through the bump.
    Options.Exclude.Add({{FVector3d(80, 80, 0), FVector3d(120, 120, 0)}, false});
    Options.ExcludeRadiusCm = 30.0;
    RideSurface::FAuditResult Excluded;
    AuditMeshes({BumpPlate(20, 10.0, 10, 10, 2.0)}, Options, Excluded);
    TestEqual(TEXT("an excluded kink is not a finding"), Excluded.Findings.Num(), 0);
    TestTrue(TEXT("it is counted as excluded"), Tally(Excluded, ECheck::Crease).Excluded > 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRideSurfaceCurvatureTest,
    "PinWright.Geometry.RideSurface.CurvatureFlagsABumpNotATangentJoin",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRideSurfaceCurvatureTest::RunTest(const FString& Parameters)
{
    using namespace RideSurfaceTest;
    RideSurface::FAuditOptions Options;
    Options.Checks = PinWrightAudit::CheckBit(ECheck::CurvatureJump);
    Options.CurvatureLines.Add({FVector2d(-10, 45), FVector2d(300, 45)});

    // Designed tangent joins: level into R = 150 cm, and R = 200 cm into R = 100 cm. The curvature
    // changes, the tangent does not: nothing fires.
    TArray<FVector2d> FlatIntoArc = {{0, 0}, {50, 0}};
    for (const FVector2d& P : Arc(FVector2d(100, 150), 150.0, 0.0, 60.0, 1.0)) { FlatIntoArc.Add(P); }
    RideSurface::FAuditResult Join;
    Audit({FlatIntoArc}, Options, Join);
    TestEqual(TEXT("one section chain over the join"), Join.SectionChains, 1);
    TestTrue(TEXT("points were measured"), Tally(Join, ECheck::CurvatureJump).Measured > 0);
    TestEqual(TEXT("a flat-to-arc tangent join is clean"), Join.Findings.Num(), 0);

    TArray<FVector2d> TwoRadii = Arc(FVector2d(0, 200), 200.0, 0.0, 30.0, 0.25);
    const FVector2d Joint = TwoRadii.Last();
    const FVector2d Center2 = Joint + 100.0 * FVector2d(-FMath::Sin(UE_DOUBLE_PI / 6.0), FMath::Cos(UE_DOUBLE_PI / 6.0));
    TArray<FVector2d> Second = Arc(Center2, 100.0, 30.0, 60.0, 0.25);
    Second.RemoveAt(0);
    TwoRadii.Append(Second);
    RideSurface::FAuditResult Radii;
    Audit({TwoRadii}, Options, Radii);
    TestTrue(TEXT("two radii: measured"), Tally(Radii, ECheck::CurvatureJump).Measured > 0);
    TestEqual(TEXT("a change of radius is clean"), Radii.Findings.Num(), 0);

    // A rolled edge is a designed feature.
    RideSurface::FAuditResult Rolled;
    AuditMeshes({Strip(RolledEdgeProfile(), 0.0, 100.0, 10)}, Options, Rolled);
    TestEqual(TEXT("a rolled edge has no curvature finding"), Rolled.Findings.Num(), 0);
    TestTrue(TEXT("the section crossed it as a feature"), Tally(Rolled, ECheck::CurvatureJump).Feature > 0);

    // A 3 cm bump on a 10 cm grid, sectioned 1 cm off its apex row: one finding at the bump. A
    // symmetric bump reads about its slope angle as excess (16.7 degrees here); a 2 cm bump's 11.3
    // stays under the default 12.
    Options.CurvatureLines = {{FVector2d(-10, 101), FVector2d(210, 101)}};
    RideSurface::FAuditResult Bump;
    AuditMeshes({BumpPlate(20, 10.0, 10, 10, 3.0)}, Options, Bump);
    if (TestEqual(TEXT("one curvature finding at the bump"), Bump.Findings.Num(), 1))
    {
        const RideSurface::FFinding& Finding = Bump.Findings[0];
        TestTrue(TEXT("excess is over curvatureExcessDeg"), Finding.ExcessDeg > Options.CurvatureExcessDeg);
        TestEqual(TEXT("at the bump"), Finding.Witness.X, 100.0, 12.0);
        TestEqual(TEXT("on the section line"), Finding.Witness.Y, 101.0, 1e-6);
        TestTrue(TEXT("the centre bends against its neighbours"),
            Finding.BendDeg * Finding.BendBeforeDeg < 0.0 || Finding.BendDeg * Finding.BendAfterDeg < 0.0);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRideSurfaceSectionTest,
    "PinWright.Geometry.RideSurface.SectionOfAQuarterPipeMatchesItsProfile",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRideSurfaceSectionTest::RunTest(const FString& Parameters)
{
    using namespace RideSurfaceTest;
    // A 100 cm flat tile and a separate quarter pipe of radius 150 cm rising to vertical, so the
    // cut joins two meshes. The plan line starts 50 cm before the flat: s = x + 50.
    RideSurface::FSurface Surface;
    Surface.AddPiece(Strip({{0, 0}, {100, 0}}), TEXT("Flat"), TEXT("/Test/Flat"));
    Surface.AddPiece(Strip(Arc(FVector2d(100, 150), 150.0, 0.0, 90.0, 0.5)), TEXT("Quarter"), TEXT("/Test/Quarter"));
    Surface.Finalize(90.0);
    const TArray<FVector2d> Line = {FVector2d(-50, 50), FVector2d(300, 50)};
    const TArray<RideSurface::FSectionChain> Chains = RideSurface::CutSection(Surface, Line, 1.0);
    if (!TestEqual(TEXT("one joined cut across both meshes"), Chains.Num(), 1))
    {
        return true;
    }
    TestEqual(TEXT("it crosses both pieces"), Chains[0].Pieces.Num(), 2);
    TestTrue(TEXT("cut starts at the flat's edge"), Chains[0].Points[0].Equals(FVector2d(50, 0), 1e-6));
    TestTrue(TEXT("cut ends at the vertical top"), Chains[0].Points.Last().Equals(FVector2d(300, 150), 1e-6));
    TestTrue(TEXT("plan to world maps s back"), RideSurface::PlanToWorld(Line, 50.0, 7.0).Equals(FVector3d(0, 50, 7), 1e-9));

    // The drawn profile itself: covered end to end, no deviation beyond chord sag.
    TArray<FVector2d> Exact = {{50, 0}};
    for (const FVector2d& P : Arc(FVector2d(150, 150), 150.0, 0.0, 90.0, 1.0)) { Exact.Add(P); }
    const RideSurface::FProfileComparison Same = RideSurface::CompareProfile(Chains, Exact, 1.0, 5.0);
    TestEqual(TEXT("exact profile is fully covered"), Same.Covered, Same.Samples);
    TestEqual(TEXT("no holes"), Same.Holes.Num(), 0);
    TestTrue(TEXT("normal deviation is chord sag only"), Same.Normal.MaxAbs < 0.02);

    // A flat reference 2 cm above the flat tile: vertical and normal both read -2.
    const RideSurface::FProfileComparison High = RideSurface::CompareProfile(Chains, {{50, 2}, {150, 2}}, 1.0, 5.0);
    TestEqual(TEXT("vertical mean is -2"), High.Vertical.Mean, -2.0, 1e-6);
    TestEqual(TEXT("vertical max abs is 2"), High.Vertical.MaxAbs, 2.0, 1e-6);
    TestEqual(TEXT("normal mean is -2"), High.Normal.Mean, -2.0, 1e-4);

    // The profile offset 2 cm inward (flat at z = 2, arc radius 148), starting 50 cm before the
    // surface: one hole from s = 0 to the last sample farther than 5 cm, then -2 cm normal.
    TArray<FVector2d> Offset = {{0, 2}};
    for (const FVector2d& P : Arc(FVector2d(150, 150), 148.0, 0.0, 90.0, 1.0)) { Offset.Add(P); }
    const RideSurface::FProfileComparison Shifted = RideSurface::CompareProfile(Chains, Offset, 1.0, 5.0);
    if (TestEqual(TEXT("one hole before the surface"), Shifted.Holes.Num(), 1))
    {
        TestEqual(TEXT("hole starts at s = 0"), Shifted.Holes[0].X, 0.0, 1e-9);
        TestEqual(TEXT("hole ends where the cut is within 5 cm"), Shifted.Holes[0].Y, 45.0, 1.0);
    }
    TestTrue(TEXT("coverage is partial"), Shifted.Coverage < 1.0 && Shifted.Coverage > 0.8);
    TestEqual(TEXT("normal p95 is 2 cm"), Shifted.Normal.P95Abs, 2.0, 0.05);
    TestEqual(TEXT("normal mean is -2 cm (cut below / outside the reference)"), Shifted.Normal.Mean, -2.0, 0.05);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRideSurfaceHandlerRefusalTest,
    "PinWright.Geometry.RideSurface.HandlersRefuseWhatTheyCannotMeasure",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FRideSurfaceHandlerRefusalTest::RunTest(const FString& Parameters)
{
    FRpcDispatcher Dispatcher;
    DispatcherTestHelpers::FSinkPtr Sink;
    DispatcherTestHelpers::MakeDispatcher(Sink, Dispatcher);
    auto Call = [&](const TCHAR* Method, const TSharedPtr<FJsonObject>& Payload)
    {
        bool bSuccess = false;
        FString Code;
        DispatcherTestHelpers::Dispatch(Dispatcher, Sink, Method, TEXT("t-ride"), Payload, bSuccess, Code);
        return bSuccess ? FString(TEXT("success")) : Code;
    };
    auto Points = [](const TArray<FVector2d>& In)
    {
        TArray<TSharedPtr<FJsonValue>> Out;
        for (const FVector2d& P : In)
        {
            Out.Add(MakeShared<FJsonValueArray>(TArray<TSharedPtr<FJsonValue>>{
                MakeShared<FJsonValueNumber>(P.X), MakeShared<FJsonValueNumber>(P.Y)}));
        }
        return Out;
    };
    const FString NoSuchFolder = TEXT("PinWrightTests/RideSurface/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);

    TestEqual(TEXT("audit with no selector is refused"),
        Call(TEXT("geometry.audit_ride_surface"), MakeShared<FJsonObject>()), FString(ErrorCodes::ERR_INVALID_ARGUMENT));

    TSharedPtr<FJsonObject> Empty = MakeShared<FJsonObject>();
    Empty->SetStringField(TEXT("folder"), NoSuchFolder);
    TestEqual(TEXT("audit of a folder holding nothing is an error, not a clean pass"),
        Call(TEXT("geometry.audit_ride_surface"), Empty), FString(ErrorCodes::ERR_NO_ACTORS_MATCHED));

    TSharedPtr<FJsonObject> Typo = MakeShared<FJsonObject>();
    Typo->SetStringField(TEXT("folder"), NoSuchFolder);
    Typo->SetArrayField(TEXT("checks"), {MakeShared<FJsonValueString>(TEXT("seams"))});
    TestEqual(TEXT("an unknown check id is refused"),
        Call(TEXT("geometry.audit_ride_surface"), Typo), FString(ErrorCodes::ERR_INVALID_ARGUMENT));

    TSharedPtr<FJsonObject> Section = MakeShared<FJsonObject>();
    Section->SetStringField(TEXT("folder"), NoSuchFolder);
    Section->SetArrayField(TEXT("line"), Points({{0, 0}}));
    Section->SetArrayField(TEXT("profile"), Points({{0, 0}, {100, 0}}));
    TestEqual(TEXT("a one-point line is refused"),
        Call(TEXT("geometry.compare_section"), Section), FString(ErrorCodes::ERR_INVALID_ARGUMENT));

    Section->SetArrayField(TEXT("line"), Points({{0, 0}, {100, 0}}));
    Section->SetStringField(TEXT("profileUnit"), TEXT("ft"));
    TestEqual(TEXT("an unknown profile unit is refused"),
        Call(TEXT("geometry.compare_section"), Section), FString(ErrorCodes::ERR_INVALID_ARGUMENT));

    Section->SetStringField(TEXT("profileUnit"), TEXT("m"));
    TestEqual(TEXT("a section of nothing is an error"),
        Call(TEXT("geometry.compare_section"), Section), FString(ErrorCodes::ERR_NO_ACTORS_MATCHED));
    return true;
}
