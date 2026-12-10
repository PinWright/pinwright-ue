// Copyright (c) 2026 Alexander Penkin. MIT License.

// Tests for the `sdf` implicit-solid generator (Model/PwModelSdf.h).
//
// Geometry is asserted by SURFACE HEIGHT at chosen points - the topmost triangle covering the
// point in plan - rather than by counts, because every claim the construct makes is a height:
// a later prism wins, a carve reaches its floor through its profile, a mound raises it. Health is
// asserted through the compiler's published fields, which is the documented gate.
#include "Misc/AutomationTest.h"

#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"

#include "DynamicMesh/DynamicMesh3.h"
#include "UDynamicMesh.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#include "Model/PwModelCompiler.h"
#include "Model/PwModelDiagnostic.h"
#include "Model/PwModelParser.h"
#include "Model/PwModelSdf.h"
#include "Model/PwModelShapeOps.h"
#include "DynamicMesh/DynamicMeshAABBTree3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"

namespace
{
// Prefixed: this module builds with bUseUnity = true.

FString SdfTest_Join(const TArray<FPwDiagnostic>& Diagnostics)
{
    TArray<FString> Lines;
    for (const FPwDiagnostic& Diagnostic : Diagnostics)
    {
        Lines.Add(Diagnostic.ToString());
    }
    return Lines.Num() ? FString::Join(Lines, TEXT(" | ")) : FString(TEXT("<none>"));
}

bool SdfTest_HasCode(const TArray<FPwDiagnostic>& Diagnostics, const TCHAR* Code)
{
    return Diagnostics.ContainsByPredicate([Code](const FPwDiagnostic& D) { return D.Code == Code; });
}

// A closed N-gon of radius R about (CX, CY), as a point_list2 literal.
FString SdfTest_Circle(double CX, double CY, double R, int32 N = 48)
{
    TArray<FString> Points;
    for (int32 I = 0; I < N; ++I)
    {
        const double A = 2.0 * UE_DOUBLE_PI * I / N;
        Points.Add(FString::Printf(TEXT("(%.4f, %.4f)"), CX + R * FMath::Cos(A), CY + R * FMath::Sin(A)));
    }
    return TEXT("[") + FString::Join(Points, TEXT(", ")) + TEXT("]");
}

FString SdfTest_Square(double X0, double Y0, double X1, double Y1)
{
    return FString::Printf(TEXT("[(%g, %g), (%g, %g), (%g, %g), (%g, %g)]"), X0, Y0, X1, Y0, X1, Y1, X0, Y1);
}

// One part holding one sdf op with the given body.
FString SdfTest_Doc(const FString& Header, const FString& Body)
{
    return FString::Printf(TEXT("pwmodel 0\npart ground {\n    sdf %s {\n%s    }\n}\n"), *Header, *Body);
}

// Parses Source and runs the part's first op (an sdf) straight through the generator.
bool SdfTest_Generate(FAutomationTestBase& Test, const FString& Source, UE::Geometry::FDynamicMesh3& Out)
{
    FPwModelDocument Document;
    TArray<FPwDiagnostic> Diagnostics;
    if (!FPwModelParser::Parse(Source, Document, Diagnostics) || Document.Parts.Num() == 0
        || Document.Parts[0].Ops.Num() == 0)
    {
        Test.AddError(FString::Printf(TEXT("the document parses. %s"), *SdfTest_Join(Diagnostics)));
        return false;
    }
    TStrongObjectPtr<UDynamicMesh> Mesh(NewObject<UDynamicMesh>(GetTransientPackage()));
    const GeometryOps::FOpResult Result =
        PwModelSdf::Generate(Document.Parts[0].Ops[0], Mesh.Get(), FTransform::Identity, FString());
    if (!Result.bSuccess)
    {
        Test.AddError(FString::Printf(TEXT("sdf generates: %s %s"), *Result.ErrorCode, *Result.ErrorMessage));
        return false;
    }
    Mesh->ProcessMesh([&Out](const UE::Geometry::FDynamicMesh3& Built) { Out = Built; });
    return Out.TriangleCount() > 0;
}

// Height of the topmost triangle covering (X, Y) in plan; -inf when none does.
double SdfTest_SurfaceZ(const UE::Geometry::FDynamicMesh3& Mesh, double X, double Y)
{
    double Best = -TNumericLimits<double>::Max();
    for (const int32 T : Mesh.TriangleIndicesItr())
    {
        FVector3d A, B, C;
        Mesh.GetTriVertices(T, A, B, C);
        const double D = (B.Y - C.Y) * (A.X - C.X) + (C.X - B.X) * (A.Y - C.Y);
        if (FMath::Abs(D) < 1e-12)
        {
            continue;
        }
        const double L0 = ((B.Y - C.Y) * (X - C.X) + (C.X - B.X) * (Y - C.Y)) / D;
        const double L1 = ((C.Y - A.Y) * (X - C.X) + (A.X - C.X) * (Y - C.Y)) / D;
        const double L2 = 1.0 - L0 - L1;
        if (L0 >= -1e-9 && L1 >= -1e-9 && L2 >= -1e-9)
        {
            Best = FMath::Max(Best, L0 * A.Z + L1 * B.Z + L2 * C.Z);
        }
    }
    return Best;
}

// A bowl: flat deck at 0, a round pocket of rim radius 300, floor 150 down, 100 transition.
FString SdfTest_BowlBody()
{
    return FString::Printf(
        TEXT("        heightfield z=0\n")
        TEXT("        carve outline=%s floor=-150 radius=100\n"), *SdfTest_Circle(0, 0, 300));
}

FPwModelCompileResult SdfTest_Validate(const FString& Source)
{
    FPwModelCompileOptions Options;
    Options.bValidateOnly = true;
    Options.bSave = false;
    return FPwModelCompiler::Compile(Source, Options);
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfSingleBowlTest,
    "PinWright.Model.Sdf.SingleBowlTileFollowsTheProfile",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfSingleBowlTest::RunTest(const FString& Parameters)
{
    UE::Geometry::FDynamicMesh3 Mesh;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=10 region=(-500, -500, 500, 500)"), SdfTest_BowlBody()), Mesh))
    {
        return false;
    }

    // Deck, floor, and two points on the transition arc: centre (u=100, v=-50), radius 100.
    // u = 50 inside the rim: -50 - sqrt(100^2 - 50^2) = -136.60; u = 20: -50 - sqrt(100^2 - 80^2) = -110.
    TestNearlyEqual(TEXT("the deck stays at 0"), SdfTest_SurfaceZ(Mesh, 420, 410), 0.0, 0.5);
    TestNearlyEqual(TEXT("the floor sits 150 down"), SdfTest_SurfaceZ(Mesh, 10, -20), -150.0, 0.5);
    TestNearlyEqual(TEXT("the arc 50 inside the rim"), SdfTest_SurfaceZ(Mesh, 250, 0), -136.60, 3.0);
    TestNearlyEqual(TEXT("the arc 20 inside the rim"), SdfTest_SurfaceZ(Mesh, 0, -280), -110.0, 4.0);

    // The 50-unit vertical extension above the arc: a column just inside the rim is open down to
    // the arc, a column just outside is deck.
    TestTrue(TEXT("just inside the rim the surface is below the extension"), SdfTest_SurfaceZ(Mesh, -285, 0) < -50.0);
    TestNearlyEqual(TEXT("just outside the rim is deck"), SdfTest_SurfaceZ(Mesh, -315, 0), 0.0, 0.5);

    // The deck faces up: area-weighted mean normal points +Z (UE's left-handed winding).
    FVector3d Sum = FVector3d::ZeroVector;
    for (const int32 T : Mesh.TriangleIndicesItr())
    {
        FVector3d A, B, C;
        Mesh.GetTriVertices(T, A, B, C);
        Sum += (C - A).Cross(B - A);
    }
    TestTrue(*FString::Printf(TEXT("the surface faces up (mean normal z %g)"), Sum.Z), Sum.Z > 0.0);
    return true;
}

// edge= rounds the rim to a circular arc: centre R outside the rim and R below the deck.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfCarveEdgeTest,
    "PinWright.Model.Sdf.CarveEdgeRoundsTheRim",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfCarveEdgeTest::RunTest(const FString& Parameters)
{
    const FString Header = TEXT("voxel=5 region=(-400, -100, -200, 100)");
    const FString Body = FString::Printf(
        TEXT("        heightfield z=0\n")
        TEXT("        carve outline=%s floor=-150 radius=100 edge=30\n"), *SdfTest_Circle(0, 0, 300, 360));
    UE::Geometry::FDynamicMesh3 Mesh;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, Body), Mesh))
    {
        return false;
    }
    // 45 degrees round the arc: 30 (1 - cos 45) = 8.79 outside the rim and as far down.
    TestNearlyEqual(TEXT("the rounded rim at 45 degrees"), SdfTest_SurfaceZ(Mesh, -308.79, 0), -8.79, 1.5);
    TestNearlyEqual(TEXT("the deck beyond the round is untouched"), SdfTest_SurfaceZ(Mesh, -340, 0), 0.0, 0.5);
    TestTrue(TEXT("on the rim line the surface has dropped the full radius"), SdfTest_SurfaceZ(Mesh, -300.5, 0) < -20.0);

    // The round is the corner between the wall and the rim level only: a deck standing above a
    // lower rim= keeps its height outside the outline, and a level whose side runs along the wall
    // just inside the outline is not rounded against.
    UE::Geometry::FDynamicMesh3 HighDeck;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=50\n        carve outline=%s rim=0 floor=-150 radius=100 edge=10\n"),
            *SdfTest_Circle(0, 0, 300, 360))), HighDeck))
    {
        return false;
    }
    TestNearlyEqual(TEXT("a deck above the rim keeps its height outside the outline"), SdfTest_SurfaceZ(HighDeck, -330, 0), 50.0, 0.5);
    return true;
}

// radius_outline gives each wall its own constant radius; a repeated corner point switches it
// there without a transition.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfPerWallRadiusTest,
    "PinWright.Model.Sdf.PerWallRadiusFromOutline",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfPerWallRadiusTest::RunTest(const FString& Parameters)
{
    const FString Body = TEXT("        heightfield z=0\n")
        TEXT("        carve outline=[(-300, -300), (300, -300), (300, -300), (300, 300), (-300, 300), (-300, -300)] ")
        TEXT("floor=-150 radius_outline=(100, 100, 40, 40, 40, 40)\n");
    UE::Geometry::FDynamicMesh3 Mesh;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=5 region=(-400, -400, 400, 400)"), Body), Mesh))
    {
        return false;
    }
    // South wall, radius 100: arc centre 100 inside, 50 down; 50 inside: -50 - sqrt(100^2 - 50^2).
    TestNearlyEqual(TEXT("the radius-100 wall"), SdfTest_SurfaceZ(Mesh, 0, -250), -136.60, 1.5);
    // East wall, radius 40: arc centre 40 inside, 110 down; 20 inside: -110 - sqrt(40^2 - 20^2).
    TestNearlyEqual(TEXT("the radius-40 wall"), SdfTest_SurfaceZ(Mesh, 280, 0), -144.64, 1.5);
    TestNearlyEqual(TEXT("past its arc it is floor"), SdfTest_SurfaceZ(Mesh, 250, 0), -150.0, 0.5);
    return true;
}

// flat cuts a flat terrace into the carve floor and rises out of it on a circular arc.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfFlatTest,
    "PinWright.Model.Sdf.FlatTerracesTheFloor",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfFlatTest::RunTest(const FString& Parameters)
{
    const FString Body = FString::Printf(
        TEXT("        heightfield z=0\n")
        TEXT("        carve outline=%s floor=-100 radius=50 {\n")
        TEXT("            flat outline=%s z=-200 radius=80\n")
        TEXT("        }\n"), *SdfTest_Circle(0, 0, 400, 96), *SdfTest_Square(-100, -100, 100, 100));
    UE::Geometry::FDynamicMesh3 Mesh;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=5 region=(-450, -450, 450, 450)"), Body), Mesh))
    {
        return false;
    }
    TestNearlyEqual(TEXT("inside the flat the floor is its z"), SdfTest_SurfaceZ(Mesh, 0, 0), -200.0, 0.5);
    // 40 outside the flat: -200 + 80 - sqrt(80^2 - 40^2).
    TestNearlyEqual(TEXT("the rise out of the flat is a circular arc"), SdfTest_SurfaceZ(Mesh, 140, 0), -189.28, 1.0);
    TestNearlyEqual(TEXT("beyond the rise the carve floor holds"), SdfTest_SurfaceZ(Mesh, 210, 0), -100.0, 0.5);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfZonePriorityTest,
    "PinWright.Model.Sdf.LaterReplacePrismWins",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfZonePriorityTest::RunTest(const FString& Parameters)
{
    const FString High = FString::Printf(TEXT("        prism outline=%s top=100 replace=true\n"), *SdfTest_Square(-300, -300, 100, 100));
    const FString Low = FString::Printf(TEXT("        prism outline=%s top=50 replace=true\n"), *SdfTest_Square(-100, -100, 300, 300));
    const FString Header = TEXT("voxel=10 region=(-400, -400, 400, 400)");

    UE::Geometry::FDynamicMesh3 LowLast, HighLast, Pit;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, TEXT("        heightfield z=0\n") + High + Low), LowLast)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, TEXT("        heightfield z=0\n") + Low + High), HighLast))
    {
        return false;
    }
    TestNearlyEqual(TEXT("overlap: the later (lower) prism wins"), SdfTest_SurfaceZ(LowLast, 0, 0), 50.0, 0.5);
    TestNearlyEqual(TEXT("overlap: the later (higher) prism wins"), SdfTest_SurfaceZ(HighLast, 0, 0), 100.0, 0.5);
    TestNearlyEqual(TEXT("the first prism keeps the rest of its outline"), SdfTest_SurfaceZ(LowLast, -200, -200), 100.0, 0.5);
    TestNearlyEqual(TEXT("ground outside both"), SdfTest_SurfaceZ(LowLast, 350, -350), 0.0, 0.5);

    // replace is what makes a pit possible: a union could only add.
    const FString PitBody = FString::Printf(TEXT("        heightfield z=0\n        prism outline=%s top=-80 replace=true\n"),
        *SdfTest_Square(-100, -100, 100, 100));
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, PitBody), Pit))
    {
        return false;
    }
    TestNearlyEqual(TEXT("a replace prism below the ground cuts a pit"), SdfTest_SurfaceZ(Pit, 0, 0), -80.0, 0.5);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfMoundTest,
    "PinWright.Model.Sdf.MoundRaisesFloorAndDeck",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfMoundTest::RunTest(const FString& Parameters)
{
    const FString Header = TEXT("voxel=10 region=(-500, -500, 500, 500)");
    const FString InCarve = FString::Printf(
        TEXT("        heightfield z=0\n")
        TEXT("        carve outline=%s floor=-200 radius=50 {\n")
        TEXT("            mound at=(0, 0) height=120 radius=150\n")
        TEXT("        }\n"), *SdfTest_Circle(0, 0, 400));
    UE::Geometry::FDynamicMesh3 Hump, Jump;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, InCarve), Hump))
    {
        return false;
    }
    TestNearlyEqual(TEXT("the mound raises the floor by its height at its core"), SdfTest_SurfaceZ(Hump, 0, 0), -80.0, 1.0);
    TestNearlyEqual(TEXT("half a shoulder out it is at half height (cosine)"), SdfTest_SurfaceZ(Hump, 75, 0), -140.0, 2.0);
    TestNearlyEqual(TEXT("beyond its shoulder the floor is untouched"), SdfTest_SurfaceZ(Hump, 0, 220), -200.0, 1.0);

    const FString OnDeck = TEXT("        heightfield z=0\n        mound at=(0, 0) height=60 radius=200\n");
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, OnDeck), Jump))
    {
        return false;
    }
    TestNearlyEqual(TEXT("a standalone mound stands on the deck"), SdfTest_SurfaceZ(Jump, 0, 0), 60.0, 1.0);
    TestNearlyEqual(TEXT("with the same cosine shoulder"), SdfTest_SurfaceZ(Jump, 100, 0), 30.0, 2.0);
    TestNearlyEqual(TEXT("and leaves the deck beyond it"), SdfTest_SurfaceZ(Jump, 300, 0), 0.0, 0.5);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfHealthGateTest,
    "PinWright.Model.Sdf.HealthGateClosedSolidAndOpenTile",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfHealthGateTest::RunTest(const FString& Parameters)
{
    // A shape that stays inside its region is a closed solid: the published gate applies.
    const FPwModelCompileResult Ball = SdfTest_Validate(SdfTest_Doc(
        TEXT("voxel=5 region=(-120, -120, 120, 120) reduce=0.9"), TEXT("        sphere at=(0, 0, 0) radius=100\n")));
    TestTrue(*FString::Printf(TEXT("the sphere validates. %s"), *SdfTest_Join(Ball.Diagnostics)), Ball.bSuccess);
    TestEqual(TEXT("closed: no boundary edges"), Ball.MeshBoundaryEdges, 0);
    const double Expected = 4.0 / 3.0 * UE_DOUBLE_PI * 100.0 * 100.0 * 100.0;
    TestTrue(*FString::Printf(TEXT("positive volume within 3%% of the sphere's (%g vs %g)"), Ball.MeshSignedVolume, Expected),
        FMath::Abs(Ball.MeshSignedVolume - Expected) < 0.03 * Expected);
    TestEqual(TEXT("no self-intersections"), Ball.MeshSelfIntersections, 0);
    TestEqual(TEXT("no non-manifold vertices"), Ball.MeshNonManifoldVertices, 0);
    TestEqual(TEXT("consistent orientation"), Ball.MeshInconsistentEdges, 0);

    // A terrain tile reaches the region sides and bottom, so it is an open surface. Its gate:
    // manifold, consistently oriented, no self-intersections, and every boundary edge on a side.
    const FString TileHeader = TEXT("voxel=10 region=(-500, -500, 500, 500) reduce=0.9");
    const FPwModelCompileResult Tile = SdfTest_Validate(SdfTest_Doc(TileHeader, SdfTest_BowlBody()));
    TestTrue(*FString::Printf(TEXT("the tile validates. %s"), *SdfTest_Join(Tile.Diagnostics)), Tile.bSuccess);
    TestTrue(TEXT("the tile is open"), Tile.MeshBoundaryEdges > 0);
    TestEqual(TEXT("tile: no self-intersections"), Tile.MeshSelfIntersections, 0);
    TestEqual(TEXT("tile: no non-manifold vertices"), Tile.MeshNonManifoldVertices, 0);
    TestEqual(TEXT("tile: consistent orientation"), Tile.MeshInconsistentEdges, 0);
    TestEqual(TEXT("tile: one connected surface"), Tile.MeshComponentCount, 1);

    UE::Geometry::FDynamicMesh3 Mesh;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TileHeader, SdfTest_BowlBody()), Mesh))
    {
        return false;
    }
    int32 Inner = 0;
    for (const int32 E : Mesh.BoundaryEdgeIndicesItr())
    {
        const UE::Geometry::FIndex2i V = Mesh.GetEdgeV(E);
        for (const int32 Vid : { V.A, V.B })
        {
            const FVector3d P = Mesh.GetVertex(Vid);
            const bool bOnSide = FMath::IsNearlyEqual(FMath::Abs(P.X), 500.0, 1e-6) || FMath::IsNearlyEqual(FMath::Abs(P.Y), 500.0, 1e-6);
            Inner += bOnSide ? 0 : 1;
        }
    }
    TestEqual(TEXT("every boundary vertex lies on a region side"), Inner, 0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfDeterminismAndSeamTest,
    "PinWright.Model.Sdf.IdenticalTextIdenticalMeshAndSeamsMeet",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfDeterminismAndSeamTest::RunTest(const FString& Parameters)
{
    const FString Body = SdfTest_BowlBody();
    UE::Geometry::FDynamicMesh3 First, Second, West, East;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=10 region=(-500, -500, 500, 500) reduce=0.9"), Body), First)
        || !SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=10 region=(-500, -500, 500, 500) reduce=0.9"), Body), Second))
    {
        return false;
    }
    bool bSame = First.VertexCount() == Second.VertexCount() && First.TriangleCount() == Second.TriangleCount();
    for (const int32 V : First.VertexIndicesItr())
    {
        bSame = bSame && Second.IsVertex(V) && First.GetVertex(V) == Second.GetVertex(V);
    }
    for (const int32 T : First.TriangleIndicesItr())
    {
        bSame = bSame && Second.IsTriangle(T) && First.GetTriangle(T) == Second.GetTriangle(T);
    }
    TestTrue(TEXT("two compiles of one text give the same vertices and triangles, in the same order"), bSame);

    // Two regions sharing the plane x = 0 end in the same boundary edges on it, simplified or not.
    // Edges, not vertices: a point where the solid only touches the plane from one side is a
    // vertex of that side alone and opens no gap.
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=10 region=(-500, -500, 0, 500) reduce=0.9"), Body), West)
        || !SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=10 region=(0, -500, 500, 500) reduce=0.9"), Body), East))
    {
        return false;
    }
    auto SeamEdges = [](const UE::Geometry::FDynamicMesh3& Mesh)
    {
        TArray<FString> Edges;
        for (const int32 E : Mesh.BoundaryEdgeIndicesItr())
        {
            const UE::Geometry::FIndex2i V = Mesh.GetEdgeV(E);
            FVector3d A = Mesh.GetVertex(V.A);
            FVector3d B = Mesh.GetVertex(V.B);
            if (FMath::Abs(A.X) < 1e-6 && FMath::Abs(B.X) < 1e-6)
            {
                if (A.Y > B.Y || (A.Y == B.Y && A.Z > B.Z))
                {
                    Swap(A, B);
                }
                Edges.Add(FString::Printf(TEXT("%.6f %.6f %.6f %.6f"), A.Y, A.Z, B.Y, B.Z));
            }
        }
        Edges.Sort();
        return Edges;
    };
    const TArray<FString> WestSeam = SeamEdges(West);
    const TArray<FString> EastSeam = SeamEdges(East);
    TestTrue(*FString::Printf(TEXT("the shared seam has the same boundary edges on both sides (%d vs %d)"), WestSeam.Num(), EastSeam.Num()),
        WestSeam.Num() > 0 && WestSeam == EastSeam);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfGridFieldTest,
    "PinWright.Model.Sdf.GridFileFieldIsBilinear",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfGridFieldTest::RunTest(const FString& Parameters)
{
    // A 3 x 3 float32 grid of z = 0.1 * x over x, y in {-500, 0, 500}: bilinear reproduces it
    // exactly, so any sample error is the reader's.
    const FString Dir = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / TEXT("PinWrightTests"));
    IFileManager::Get().MakeDirectory(*Dir, true);
    const FString Stem = Dir / FString::Printf(TEXT("sdf_grid_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));

    const FString Header = TEXT("{'descr': '<f4', 'fortran_order': False, 'shape': (3, 3), }");
    TArray<uint8> Bytes = { 0x93, 'N', 'U', 'M', 'P', 'Y', 1, 0 };
    const int32 Padded = ((10 + Header.Len() + 1 + 63) / 64) * 64 - 10;
    Bytes.Add(uint8(Padded & 0xff));
    Bytes.Add(uint8(Padded >> 8));
    for (int32 I = 0; I < Padded; ++I)
    {
        Bytes.Add(I < Header.Len() ? uint8(Header[I]) : (I == Padded - 1 ? uint8('\n') : uint8(' ')));
    }
    for (int32 Row = 0; Row < 3; ++Row)
    {
        for (int32 Col = 0; Col < 3; ++Col)
        {
            const float V = 0.1f * (-500.f + 500.f * Col);
            Bytes.Append(reinterpret_cast<const uint8*>(&V), 4);
        }
    }
    FFileHelper::SaveArrayToFile(Bytes, *(Stem + TEXT(".npy")));
    FFileHelper::SaveStringToFile(TEXT("{\"x0\": -500, \"y0\": -500, \"cell\": 500}"), *(Stem + TEXT(".json")));

    UE::Geometry::FDynamicMesh3 Mesh;
    const bool bBuilt = SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=10 region=(-400, -400, 400, 400)"),
        FString::Printf(TEXT("        heightfield z_grid=\"%s.npy\"\n"), *Stem)), Mesh);
    IFileManager::Get().Delete(*(Stem + TEXT(".npy")));
    IFileManager::Get().Delete(*(Stem + TEXT(".json")));
    if (!bBuilt)
    {
        return false;
    }
    TestNearlyEqual(TEXT("z at x = 250"), SdfTest_SurfaceZ(Mesh, 250, 37), 25.0, 0.5);
    TestNearlyEqual(TEXT("z at x = -330"), SdfTest_SurfaceZ(Mesh, -330, -200), -33.0, 0.5);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfParserTest,
    "PinWright.Model.Sdf.ParserRefusesAmbiguousStatements",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfParserTest::RunTest(const FString& Parameters)
{
    struct FCase
    {
        const TCHAR* Body;
        const TCHAR* Code;
    };
    const FCase Cases[] = {
        { TEXT("        heightfield z=0 z_plane=(0, 0, 0)\n"), PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT },
        { TEXT("        heightfield\n"), PwSourceDiagnosticCodes::PWSRC_MISSING_PARAM },
        { TEXT("        carve outline=[(0, 0), (10, 0), (0, 10)] floor=-1 depth=1 radius=1\n"), PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT },
        { TEXT("        carve outline=[(0, 0), (10, 0), (0, 10)] floor=-1 radius=1 bank=30\n"), PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT },
        { TEXT("        carve outline=[(0, 0), (10, 0), (0, 10)] floor=-1 radius=1 {\n            sphere at=(0, 0, 0) radius=1\n        }\n"), PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP },
        { TEXT("        carve outline=[(0, 0), (10, 0), (0, 10)] floor=-1 radius=1 {\n            mound at=(1, 1) height=1 radius=1 base=0\n        }\n"), PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT },
        { TEXT("        mound at=(1, 1) path=[(0, 0), (1, 1)] height=1 radius=1\n"), PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT },
        { TEXT("        prism outline=[(0, 0), (10, 0)] top=1\n"), PwSourceDiagnosticCodes::PWSRC_BAD_VALUE },
        { TEXT("        cylinder radius=1\n"), PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP },
        { TEXT("        flat outline=[(0, 0), (10, 0), (0, 10)] z=-1 radius=1\n"), PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP },
        { TEXT("        carve outline=[(0, 0), (10, 0), (0, 10)] floor=-1 radius=1 radius_by_depth=[(0, 1), (5, 2)]\n"), PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT },
        { TEXT("        carve outline=[(0, 0), (10, 0), (0, 10)] rim=0 rim_smooth=10 floor=-1 radius=1\n"), PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT },
        { TEXT("        prism outline=[(0, 0), (10, 0), (0, 10)] top=1 {\n            raise path=[(0, 0), (5, 5)] z=2\n        }\n"), PwSourceDiagnosticCodes::PWSRC_MISSING_PARAM },
        { TEXT("        prism outline=[(0, 0), (10, 0), (0, 10)] top=1 {\n            raise path=[(0, 0), (5, 5)] outline=[(0, 0), (1, 0), (0, 1)] z=2 bank=30\n        }\n"), PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT },
        { TEXT("        prism outline=[(0, 0), (10, 0), (0, 10)] top=1 {\n            wall select=[(0, 0), (1, 0), (0, 1)] bank=30\n        }\n"), PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP },
        { TEXT("        wall select=[(0, 0), (1, 0), (0, 1)] bank=30\n"), PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP },
        { TEXT("        raise path=[(0, 0), (5, 5)] z=2 bank=30\n"), PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP },
        { TEXT("        prism outline=[(0, 0), (10, 0), (0, 10)] top=1 {\n            mound at=(1, 1) height=1 radius=1 base=0\n        }\n"), PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT },
        { TEXT("        carve outline=[(0, 0), (10, 0), (0, 10)] floor=-1 radius=1 foot=2 foot_smooth=sideways\n"), PwSourceDiagnosticCodes::PWSRC_BAD_VALUE },
    };
    for (const FCase& Case : Cases)
    {
        FPwModelDocument Document;
        TArray<FPwDiagnostic> Diagnostics;
        FPwModelParser::Parse(SdfTest_Doc(TEXT("voxel=10 region=(0, 0, 100, 100)"), Case.Body), Document, Diagnostics);
        TestTrue(*FString::Printf(TEXT("%s -> %s. Got: %s"), Case.Body, Case.Code, *SdfTest_Join(Diagnostics)),
            SdfTest_HasCode(Diagnostics, Case.Code));
    }

    // The sdf vocabulary stays inside its block, and a well-formed body parses clean.
    FPwModelDocument Document;
    TArray<FPwDiagnostic> Diagnostics;
    FPwModelParser::Parse(TEXT("pwmodel 0\npart p {\n    prism outline=[(0, 0), (10, 0), (0, 10)] top=1\n}\n"), Document, Diagnostics);
    TestTrue(TEXT("prism outside an sdf block is an unknown part op"), SdfTest_HasCode(Diagnostics, PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP));

    const bool bClean = FPwModelParser::Parse(SdfTest_Doc(TEXT("voxel=10 region=(0, 0, 100, 100) reduce=0.5"),
        TEXT("        heightfield z_points=[(0, 0, 1), (100, 100, 3)]\n")
        TEXT("        prism outline=[(10, 10), (90, 10), (50, 90)] top_plane=(5, 0.1, 0) replace=true\n")
        TEXT("        subtract blend=5 {\n            sphere at=(50, 50, 10) radius=20\n        }\n")
        TEXT("        carve outline=[(20, 20), (80, 20), (80, 80), (20, 80)] depth=30 bank=40\n")
        TEXT("        prism outline=[(0, 0), (40, 0), (40, 40)] top=2 grow=1 replace=true {\n")
        TEXT("            flat outline=[(5, 5), (10, 5), (10, 10)] z=1 radius=2 radius_top=1\n")
        TEXT("            raise path=[(0, 0), (30, 30)] z=4 bank=20 radius=3\n")
        TEXT("            raise outline=[(0, 0), (3, 0), (0, 3)] z=3 radius=2 radius_top=1\n")
        TEXT("            mound at=(5, 5) height=1 radius=2\n")
        TEXT("        }\n")
        TEXT("        carve outline=[(20, 20), (80, 20), (80, 80), (20, 80)] floor=-30 radius_by_depth=[(10, 5), (30, 9)] foot=10 foot_blur=2 foot_smooth=floor rim_smooth=20 floor_above_rim=true cap=1 {\n")
        TEXT("            wall select=[(70, 0), (100, 0), (100, 100), (70, 100)] bank=30 radius=4\n")
        TEXT("            raise path=[(30, 50), (70, 50)] z=5 radius=8 radius_top=6\n")
        TEXT("        }\n")),
        Document, Diagnostics);
    TestTrue(*FString::Printf(TEXT("a well-formed body parses clean. %s"), *SdfTest_Join(Diagnostics)), bClean);
    return true;
}

// flat radius_top: the rise is an S-curve (concave radius, convex radius_top, tangent) up to the
// base level. Step 100, R 80, Rt 60: theta = acos(1 - 100/140), concave part 80 sin(theta) = 76.7
// wide, whole step 140 sin(theta) = 134.2 wide.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfFlatSCurveTest,
    "PinWright.Model.Sdf.FlatRadiusTopIsAnSCurve",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfFlatSCurveTest::RunTest(const FString& Parameters)
{
    const FString Body = FString::Printf(
        TEXT("        heightfield z=0\n")
        TEXT("        carve outline=%s floor=-100 radius=50 {\n")
        TEXT("            flat outline=%s z=-200 radius=80 radius_top=60\n")
        TEXT("        }\n"), *SdfTest_Circle(0, 0, 420, 96), *SdfTest_Square(-100, -100, 100, 100));
    UE::Geometry::FDynamicMesh3 Mesh;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=5 region=(-450, -450, 450, 450)"), Body), Mesh))
    {
        return false;
    }
    const double W = 140.0 * FMath::Sin(FMath::Acos(1.0 - 100.0 / 140.0));
    TestNearlyEqual(TEXT("inside the flat"), SdfTest_SurfaceZ(Mesh, 0, 0), -200.0, 0.5);
    // 40 out: concave arc, 80 - sqrt(80^2 - 40^2) above the flat.
    TestNearlyEqual(TEXT("the concave part"), SdfTest_SurfaceZ(Mesh, 140, 0), -189.28, 1.0);
    // 120 out: convex arc, 100 - (60 - sqrt(60^2 - (W - 120)^2)) above the flat.
    const double Convex = -200.0 + 100.0 - (60.0 - FMath::Sqrt(3600.0 - FMath::Square(W - 120.0)));
    TestNearlyEqual(TEXT("the convex part"), SdfTest_SurfaceZ(Mesh, 220, 0), Convex, 1.0);
    TestNearlyEqual(TEXT("past the step the base holds, with no crease"), SdfTest_SurfaceZ(Mesh, 245, 0), -100.0, 0.5);
    return true;
}

// raise in a prism block: a straight bank (unclipped), a filleted bank (stops at the base with a
// toe arc) and a roller (S-curve, measured from the crest).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfRaiseTest,
    "PinWright.Model.Sdf.RaiseBanksAndRollers",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfRaiseTest::RunTest(const FString& Parameters)
{
    const FString Header = TEXT("voxel=5 region=(-300, -300, 300, 300)");
    auto Build = [&](const TCHAR* Raise, UE::Geometry::FDynamicMesh3& Mesh)
    {
        return SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=-50\n")
            TEXT("        prism outline=%s top=0 replace=true {\n            %s\n        }\n"),
            *SdfTest_Square(-280, -280, 280, 280), Raise)), Mesh);
    };
    UE::Geometry::FDynamicMesh3 Bank, Fillet, Roller;
    if (!Build(TEXT("raise path=[(-400, 0), (400, 0)] z=100 bank=45"), Bank)
        || !Build(TEXT("raise path=[(-400, 0), (400, 0)] z=100 bank=30 radius=100"), Fillet)
        || !Build(TEXT("raise path=[(-400, 0), (400, 0)] z=100 radius=80 radius_top=60"), Roller))
    {
        return false;
    }
    TestNearlyEqual(TEXT("bank: on the line"), SdfTest_SurfaceZ(Bank, 10, 0), 100.0, 0.5);
    TestNearlyEqual(TEXT("bank: 45 degrees, 50 out"), SdfTest_SurfaceZ(Bank, 10, 50), 50.0, 0.8);
    TestNearlyEqual(TEXT("bank: meets the base"), SdfTest_SurfaceZ(Bank, 10, 150), 0.0, 0.5);

    // 30 degrees, H 100, fillet 100: straight to 100/tan30 - 100 tan15 cos30 = 150.0, the arc
    // ends at 100/tan30 + 100 tan15 = 200.0.
    TestNearlyEqual(TEXT("filleted bank: the straight part"), SdfTest_SurfaceZ(Fillet, 10, -100), 100.0 - 100.0 * FMath::Tan(FMath::DegreesToRadians(30.0)), 0.8);
    const double C = 100.0 / FMath::Tan(FMath::DegreesToRadians(30.0)) + 100.0 * FMath::Tan(FMath::DegreesToRadians(15.0));
    TestNearlyEqual(TEXT("filleted bank: the toe arc"), SdfTest_SurfaceZ(Fillet, 10, -180), 100.0 - 100.0 + 100.0 - FMath::Sqrt(10000.0 - FMath::Square(C - 180.0)), 0.8);
    TestNearlyEqual(TEXT("filleted bank: the base"), SdfTest_SurfaceZ(Fillet, 10, -230), 0.0, 0.5);

    // Roller: H 100, R 80, Rt 60, W = 140 sin(acos(1 - 100/140)); at distance d from the crest
    // line the height is SRise(W - d).
    const double W = 140.0 * FMath::Sin(FMath::Acos(1.0 - 100.0 / 140.0));
    TestNearlyEqual(TEXT("roller: the crest"), SdfTest_SurfaceZ(Roller, 10, 0), 100.0, 0.5);
    TestNearlyEqual(TEXT("roller: the convex shoulder"), SdfTest_SurfaceZ(Roller, 10, W - 120.0),
        100.0 - (60.0 - FMath::Sqrt(3600.0 - FMath::Square(W - 120.0))), 1.0);
    TestNearlyEqual(TEXT("roller: the concave foot"), SdfTest_SurfaceZ(Roller, 10, W - 40.0), 80.0 - FMath::Sqrt(6400.0 - 1600.0), 1.0);
    TestNearlyEqual(TEXT("roller: the base"), SdfTest_SurfaceZ(Roller, 10, W + 20.0), 0.0, 0.5);
    return true;
}

// wall: the selected run of the rim is a straight bank, the rest keeps the carve's radius profile.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfWallTest,
    "PinWright.Model.Sdf.WallBanksARunOfTheRim",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfWallTest::RunTest(const FString& Parameters)
{
    const FString Body = FString::Printf(
        TEXT("        heightfield z=0\n")
        TEXT("        carve outline=%s floor=-150 radius=100 {\n")
        TEXT("            wall select=%s bank=45\n")
        TEXT("        }\n"), *SdfTest_Square(-300, -300, 300, 300), *SdfTest_Square(250, -400, 400, 400));
    UE::Geometry::FDynamicMesh3 Mesh;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=5 region=(-400, -400, 400, 400)"), Body), Mesh))
    {
        return false;
    }
    TestNearlyEqual(TEXT("the east wall is a 45 degree bank: 40 in, 40 down"), SdfTest_SurfaceZ(Mesh, 260, 0), -40.0, 0.8);
    TestNearlyEqual(TEXT("and meets the floor 150 in"), SdfTest_SurfaceZ(Mesh, 140, 0), -150.0, 0.5);
    TestNearlyEqual(TEXT("the west wall keeps its radius profile"), SdfTest_SurfaceZ(Mesh, -250, 0), -136.60, 1.5);
    return true;
}

// wall radius= without bank: the run keeps the transition profile with its own radius. Radius 50 into a
// floor 150 down: 20 in from the east rim the arc centre is 30 further in, 100 down, so z = -100 - 40.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfWallRadiusTest,
    "PinWright.Model.Sdf.WallRadiusGivesARunItsOwnTransition",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfWallRadiusTest::RunTest(const FString& Parameters)
{
    const FString Body = FString::Printf(
        TEXT("        heightfield z=0\n")
        TEXT("        carve outline=%s floor=-150 radius=100 {\n")
        TEXT("            wall select=%s radius=50\n")
        TEXT("        }\n"), *SdfTest_Square(-300, -300, 300, 300), *SdfTest_Square(250, -400, 400, 400));
    UE::Geometry::FDynamicMesh3 Mesh;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=5 region=(-400, -400, 400, 400)"), Body), Mesh))
    {
        return false;
    }
    TestNearlyEqual(TEXT("the east run: radius 50"), SdfTest_SurfaceZ(Mesh, 280, 0), -140.0, 1.0);
    TestNearlyEqual(TEXT("the west wall keeps the carve's radius 100"), SdfTest_SurfaceZ(Mesh, -250, 0), -136.60, 1.5);
    return true;
}

// wall carve=false: the selected run carves no wall of its own, so the floor runs out to that rim (the other runs'
// walls are 300 away); wall ext: a 45 deg bank that starts 40 below the rim behind a vertical face.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfWallCarveExtTest,
    "PinWright.Model.Sdf.WallCarveFalseAndExtShapeARun",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfWallCarveExtTest::RunTest(const FString& Parameters)
{
    auto Body = [](const TCHAR* Wall)
    {
        return FString::Printf(
            TEXT("        heightfield z=0\n")
            TEXT("        carve outline=%s floor=-150 radius=100 {\n")
            TEXT("            wall select=%s %s\n")
            TEXT("        }\n"), *SdfTest_Square(-300, -300, 300, 300), *SdfTest_Square(250, -400, 400, 400), Wall);
    };
    const FString Header = TEXT("voxel=5 region=(-400, -400, 400, 400)");
    UE::Geometry::FDynamicMesh3 NoCarve, Ext;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, Body(TEXT("carve=false"))), NoCarve)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, Body(TEXT("bank=45 ext=40"))), Ext))
    {
        return false;
    }
    TestNearlyEqual(TEXT("carve=false: the floor runs out to the east rim"), SdfTest_SurfaceZ(NoCarve, 280, 0), -150.0, 0.8);
    TestNearlyEqual(TEXT("carve=false: the west wall keeps its radius profile"), SdfTest_SurfaceZ(NoCarve, -250, 0), -136.60, 1.5);
    TestNearlyEqual(TEXT("ext: 20 in from the rim, 40 face + 20 of 45 deg bank"), SdfTest_SurfaceZ(Ext, 280, 0), -60.0, 1.0);
    TestNearlyEqual(TEXT("ext: the bank meets the floor 150 down, 110 in"), SdfTest_SurfaceZ(Ext, 180, 0), -150.0, 0.6);
    return true;
}

// foot: the wall's depth is read at its foot. East wall of a square pocket, floor rising toward
// the wall (-200 + 0.2 x), radius 100: the foot is 100 in, where the floor is 160 down, so 50 in the
// wall is the profile of a 160-deep wall, not of the 150 under the point.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfFootTest,
    "PinWright.Model.Sdf.FootReadsTheDepthAtTheWallFoot",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfFootTest::RunTest(const FString& Parameters)
{
    const FString Header = TEXT("voxel=5 region=(100, -100, 400, 100)");
    auto Body = [](const TCHAR* Extra)
    {
        return FString::Printf(TEXT("        heightfield z=0\n        carve outline=%s floor_plane=(-200, 0.2, 0) radius=100 %s\n"),
            *SdfTest_Square(-300, -300, 300, 300), Extra);
    };
    UE::Geometry::FDynamicMesh3 Under, Foot;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, Body(TEXT(""))), Under)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, Body(TEXT("foot=100"))), Foot))
    {
        return false;
    }
    TestNearlyEqual(TEXT("without foot: the depth under the point (150)"), SdfTest_SurfaceZ(Under, 250, 0), -50.0 - FMath::Sqrt(7500.0), 1.5);
    TestNearlyEqual(TEXT("with foot: the depth at the foot (160)"), SdfTest_SurfaceZ(Foot, 250, 0), -60.0 - FMath::Sqrt(7500.0), 1.5);
    TestNearlyEqual(TEXT("past the foot the local floor"), SdfTest_SurfaceZ(Foot, 150, 0), -170.0, 0.5);
    UE::Geometry::FDynamicMesh3 NoBlur;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, Body(TEXT("foot=100 foot_blur=10 foot_smooth=none"))), NoBlur))
    {
        return false;
    }
    TestNearlyEqual(TEXT("foot_smooth=none: the unblurred foot depth"), SdfTest_SurfaceZ(NoBlur, 250, 0), -60.0 - FMath::Sqrt(7500.0), 1.5);
    return true;
}

// rim_smooth reads the rim from the deck OUTSIDE the outline: a pit whose own column is a low deck
// keeps the higher rim of the level around it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfRimSmoothTest,
    "PinWright.Model.Sdf.RimSmoothFollowsTheDeckOutside",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfRimSmoothTest::RunTest(const FString& Parameters)
{
    const FString Header = TEXT("voxel=5 region=(-400, -400, 400, 400)");
    auto Body = [](const TCHAR* Rim)
    {
        return FString::Printf(
            TEXT("        heightfield z=0\n")
            TEXT("        prism outline=%s top=40 replace=true\n")
            TEXT("        prism outline=%s top=0 replace=true\n")
            TEXT("        carve outline=%s floor=-200 radius=300 %s\n"),
            *SdfTest_Square(0, -500, 500, 500), *SdfTest_Circle(0, 0, 300, 96), *SdfTest_Circle(0, 0, 300, 96), Rim);
    };
    UE::Geometry::FDynamicMesh3 Ground, Smooth;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, Body(TEXT(""))), Ground)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, Body(TEXT("rim_smooth=100"))), Smooth))
    {
        return false;
    }
    // 40 inside the east rim, radius 300 into a floor 240 (rim 40) or 200 (rim 0) down.
    auto Arc = [](double Rim, double U)
    {
        const double D = Rim + 200.0;
        const double XC = FMath::Sqrt(90000.0 - FMath::Square(300.0 - D));
        return Rim + (300.0 - D) - FMath::Sqrt(90000.0 - FMath::Square(XC - U));
    };
    TestNearlyEqual(TEXT("deck rim: the pit's own deck (0)"), SdfTest_SurfaceZ(Ground, 260, 0), Arc(0.0, 40.0), 1.5);
    TestNearlyEqual(TEXT("rim_smooth: the level outside (40)"), SdfTest_SurfaceZ(Smooth, 260, 0), Arc(40.0, 40.0), 1.5);
    TestNearlyEqual(TEXT("rim_smooth: the west rim stays at 0"), SdfTest_SurfaceZ(Smooth, -260, 0), Arc(0.0, 40.0), 1.5);

    // A 40-wide ledge crossing the north rim: the running median over the window removes it,
    // rim_smooth_along=false keeps it.
    auto Ledge = [](const TCHAR* Extra)
    {
        return FString::Printf(
            TEXT("        heightfield z=0\n")
            TEXT("        prism outline=%s top=40 replace=true\n")
            TEXT("        prism outline=%s top=0 replace=true\n")
            TEXT("        carve outline=%s floor=-200 radius=300 rim_smooth=100 %s\n"),
            *SdfTest_Square(-20, 0, 20, 500), *SdfTest_Circle(0, 0, 300, 96), *SdfTest_Circle(0, 0, 300, 96), Extra);
    };
    UE::Geometry::FDynamicMesh3 Along, Raw;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, Ledge(TEXT(""))), Along)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, Ledge(TEXT("rim_smooth_along=false"))), Raw))
    {
        return false;
    }
    TestNearlyEqual(TEXT("smoothed along: the narrow ledge is gone"), SdfTest_SurfaceZ(Along, 0, 260), Arc(0.0, 40.0), 1.5);
    TestNearlyEqual(TEXT("rim_smooth_along=false: the ledge sets the rim"), SdfTest_SurfaceZ(Raw, 0, 260), Arc(40.0, 40.0), 1.5);
    return true;
}

// floor_above_rim: a roller whose crest is above the deck stands as solid; without it the carve
// only removes and the crest is capped at the rim.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfFloorAboveRimTest,
    "PinWright.Model.Sdf.FloorAboveRimAddsSolid",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfFloorAboveRimTest::RunTest(const FString& Parameters)
{
    const FString Header = TEXT("voxel=5 region=(-350, -350, 350, 350)");
    auto Body = [](const TCHAR* Flag)
    {
        return FString::Printf(
            TEXT("        heightfield z=0\n")
            TEXT("        carve outline=%s floor=-150 radius=50 %s {\n")
            TEXT("            raise path=[(-100, 0), (100, 0)] z=40 radius=100 radius_top=100\n")
            TEXT("        }\n"), *SdfTest_Circle(0, 0, 300, 96), Flag);
    };
    UE::Geometry::FDynamicMesh3 Capped, Raised;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, Body(TEXT(""))), Capped)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, Body(TEXT("floor_above_rim=true"))), Raised))
    {
        return false;
    }
    TestNearlyEqual(TEXT("without: the crest is capped at the rim"), SdfTest_SurfaceZ(Capped, 0, 0), 0.0, 0.5);
    TestNearlyEqual(TEXT("with: the crest stands 40 above the rim"), SdfTest_SurfaceZ(Raised, 0, 0), 40.0, 0.5);
    TestNearlyEqual(TEXT("the floor away from it is unchanged"), SdfTest_SurfaceZ(Raised, 0, -230), -150.0, 0.5);
    return true;
}

// prism grow: the taller of two meeting levels stands grow past the shared outline, whichever
// comes first; carve cap clears what stands above the deck in a band around the rim.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfGrowCapTest,
    "PinWright.Model.Sdf.PrismGrowAndCarveCap",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfGrowCapTest::RunTest(const FString& Parameters)
{
    const FString Header = TEXT("voxel=2 region=(-60, -60, 60, 60)");
    UE::Geometry::FDynamicMesh3 TallFirst, TallLast, Blade, Capped;
    const FString West = SdfTest_Square(-100, -100, 0, 100);
    const FString East = SdfTest_Square(0, -100, 100, 100);
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(TEXT("        heightfield z=0\n        prism outline=%s top=30 replace=true grow=10\n        prism outline=%s top=10 replace=true grow=10\n"), *West, *East)), TallFirst)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(TEXT("        heightfield z=0\n        prism outline=%s top=10 replace=true grow=10\n        prism outline=%s top=30 replace=true grow=10\n"), *East, *West)), TallLast))
    {
        return false;
    }
    TestNearlyEqual(TEXT("taller level first: it stands 10 past the outline"), SdfTest_SurfaceZ(TallFirst, 5, 0), 30.0, 0.5);
    TestNearlyEqual(TEXT("taller level first: beyond the band the lower level"), SdfTest_SurfaceZ(TallFirst, 15, 0), 10.0, 0.5);
    TestNearlyEqual(TEXT("taller level last: the same"), SdfTest_SurfaceZ(TallLast, 5, 0), 30.0, 0.5);

    const FString Base = SdfTest_Square(-40, -40, 40, 40);
    auto Pit = [&](const TCHAR* Cap)
    {
        return SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=0\n        prism outline=%s top=20 replace=true grow=6\n")
            TEXT("        carve outline=%s floor=-30 radius=10 %s\n"), *Base, *Base, Cap));
    };
    if (!SdfTest_Generate(*this, Pit(TEXT("")), Blade) || !SdfTest_Generate(*this, Pit(TEXT("cap=8")), Capped))
    {
        return false;
    }
    TestNearlyEqual(TEXT("the grown base deck leaves a blade outside the rim"), SdfTest_SurfaceZ(Blade, 43, 0), 20.0, 0.5);
    TestNearlyEqual(TEXT("cap clears it to the deck outside"), SdfTest_SurfaceZ(Capped, 43, 0), 0.0, 0.5);
    TestNearlyEqual(TEXT("cap leaves the deck beyond its band"), SdfTest_SurfaceZ(Capped, 55, 0), 0.0, 0.5);
    return true;
}

// raise foot=floor stands a roller on the floor after the flats: in a pit it rises from the pit
// floor and leaves the pit beyond its width alone. On the base (default) the same roller, lower than
// the base, lifts everything back to the base and fills the pit.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfRaiseFootTest,
    "PinWright.Model.Sdf.RaiseFootStandsOnTheFloor",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfRaiseFootTest::RunTest(const FString& Parameters)
{
    auto Doc = [](const TCHAR* Foot)
    {
        return SdfTest_Doc(TEXT("voxel=2 region=(-100, -30, 40, 30)"), FString::Printf(
            TEXT("        heightfield z=-100\n        prism outline=%s top=0 replace=true {\n")
            TEXT("            flat outline=%s z=-40 radius=5\n")
            TEXT("            raise path=[(-60, -300), (-60, 300)] z=-20 radius=10 radius_top=10%s\n        }\n"),
            *SdfTest_Square(-300, -300, 300, 300), *SdfTest_Square(-300, -300, 0, 300), Foot));
    };
    UE::Geometry::FDynamicMesh3 OnBase, OnFloor;
    if (!SdfTest_Generate(*this, Doc(TEXT("")), OnBase) || !SdfTest_Generate(*this, Doc(TEXT(" foot=floor")), OnFloor))
    {
        return false;
    }
    TestNearlyEqual(TEXT("foot=floor: the crest"), SdfTest_SurfaceZ(OnFloor, -60, 0), -20.0, 0.5);
    TestNearlyEqual(TEXT("foot=floor: the pit beyond the roller's 20 width"), SdfTest_SurfaceZ(OnFloor, -20, 0), -40.0, 0.5);
    // S-curve of 20 on concave 10 / convex 10: half way out (d = 10) it is half way up.
    TestNearlyEqual(TEXT("foot=floor: half way down the flank"), SdfTest_SurfaceZ(OnFloor, -50, 0), -30.0, 0.5);
    TestNearlyEqual(TEXT("foot=base: the roller fills the pit to the base"), SdfTest_SurfaceZ(OnBase, -20, 0), 0.0, 0.5);
    return true;
}

// cradle: inside its circle behind the lip the floor is the inner sphere, behind it the mound crests
// on the outer sphere, and in front of the lip the sphere only lowers the floor.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfCradleTest,
    "PinWright.Model.Sdf.CradleFollowsItsSpheres",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfCradleTest::RunTest(const FString& Parameters)
{
    // Floor -70, sphere centre at z -40, inner radius 50 (its bottom 20 below the floor), shell 10, opening
    // towards +X: behind is x < 0.
    UE::Geometry::FDynamicMesh3 Mesh;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=2 region=(-140, -20, 80, 20)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-70 radius=20 {\n")
            TEXT("            cradle at=(0, 0, -40) radius=50 shell=10 open=(1, 0) radius_foot=30\n        }\n"),
            *SdfTest_Square(-400, -400, 400, 400))), Mesh))
    {
        return false;
    }
    TestNearlyEqual(TEXT("behind, inside the circle: the inner sphere"), SdfTest_SurfaceZ(Mesh, -30, 0), -80.0, 0.6);
    TestNearlyEqual(TEXT("in front: the inner sphere below the floor"), SdfTest_SurfaceZ(Mesh, 10, 0), -40.0 - FMath::Sqrt(2400.0), 0.6);
    TestNearlyEqual(TEXT("in front, where the sphere is above the floor: the floor"), SdfTest_SurfaceZ(Mesh, 45, 0), -70.0, 0.6);
    // Mound behind: 90 above the floor, as tall as foot 30 + outer 60, so it is an S-curve whose
    // convex part is the outer sphere: at d = 52 that is -40 + sqrt(60^2 - 52^2).
    TestNearlyEqual(TEXT("behind, just outside the circle: the outer sphere"), SdfTest_SurfaceZ(Mesh, -52, 0),
        -40.0 + FMath::Sqrt(60.0 * 60.0 - 52.0 * 52.0), 0.8);

    // phi=(90, 180): only the north-west quadrant is behind. 45 out at 135 degrees the inner sphere is
    // above the floor and taken; at 225 degrees (in front) the floor stays.
    UE::Geometry::FDynamicMesh3 Wedge;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=2 region=(-80, -60, 20, 60)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-70 radius=20 {\n")
            TEXT("            cradle at=(0, 0, -40) radius=50 shell=10 open=(1, 0) radius_foot=30 phi=(90, 180)\n        }\n"),
            *SdfTest_Square(-400, -400, 400, 400))), Wedge))
    {
        return false;
    }
    const double C45 = 45.0 * UE_DOUBLE_HALF_SQRT_2;
    TestNearlyEqual(TEXT("phi: inside the wedge, the inner sphere"), SdfTest_SurfaceZ(Wedge, -C45, C45), -40.0 - FMath::Sqrt(2500.0 - 2025.0), 1.0);
    TestNearlyEqual(TEXT("phi: outside the wedge, the floor"), SdfTest_SurfaceZ(Wedge, -C45, -C45), -70.0, 1.0);
    return true;
}

// rim_blend slopes the deck outside the rim up from the deck to a higher rim, so the deck meets the
// wall top: half way across the band, half way up. A deck above the rim is left alone.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfRimBlendTest,
    "PinWright.Model.Sdf.RimBlendMeetsTheDeck",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfRimBlendTest::RunTest(const FString& Parameters)
{
    const FString Pit = SdfTest_Square(-40, -40, 40, 40);
    auto Doc = [&](const TCHAR* Extra)
    {
        return SdfTest_Doc(TEXT("voxel=2 region=(-70, -70, 70, 70)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-30 radius=10 %s\n"), *Pit, Extra));
    };
    UE::Geometry::FDynamicMesh3 Plain, Above, Below;
    if (!SdfTest_Generate(*this, Doc(TEXT("rim=20")), Plain)
        || !SdfTest_Generate(*this, Doc(TEXT("rim=20 rim_blend=10")), Above)
        || !SdfTest_Generate(*this, Doc(TEXT("rim=-10 rim_blend=10 cap=2")), Below))
    {
        return false;
    }
    TestNearlyEqual(TEXT("without rim_blend the deck stays below a higher rim"), SdfTest_SurfaceZ(Plain, 45, 0), 0.0, 0.5);
    TestNearlyEqual(TEXT("filled half way up to the rim, half way across the band"), SdfTest_SurfaceZ(Above, 45, 0), 10.0, 0.5);
    TestNearlyEqual(TEXT("filled to the rim at the outline"), SdfTest_SurfaceZ(Above, 41, 0), 18.0, 0.5);
    TestNearlyEqual(TEXT("the deck beyond the band"), SdfTest_SurfaceZ(Above, 55, 0), 0.0, 0.5);
    TestNearlyEqual(TEXT("a deck above the rim is left alone"), SdfTest_SurfaceZ(Below, 45, 0), 0.0, 0.5);
    return true;
}

// reduce keeps its bound: every vertex, edge midpoint and triangle centroid of the reduced mesh
// lies within a tenth of a voxel of the sampled surface, and the result does not cross itself.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfReduceBoundTest,
    "PinWright.Model.Sdf.ReduceStaysWithinATenthOfAVoxel",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfReduceBoundTest::RunTest(const FString& Parameters)
{
    // Sharp rims (no edge=) at an angle to the lattice: the saw-tooth case decimation can fold.
    const FString Body = FString::Printf(
        TEXT("        heightfield z_plane=(0, 0.03, 0.01)\n")
        TEXT("        carve outline=%s floor=-120 radius=60\n")
        TEXT("        carve outline=[(-380, -100), (-100, -380), (-60, -340), (-340, -60)] depth=50 bank=40\n"),
        *SdfTest_Circle(80, 60, 260, 37));
    UE::Geometry::FDynamicMesh3 Sampled, Reduced;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=5 region=(-400, -400, 400, 400)"), Body), Sampled)
        || !SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=5 region=(-400, -400, 400, 400) reduce=0.95"), Body), Reduced))
    {
        return false;
    }
    TestTrue(*FString::Printf(TEXT("reduce removed triangles (%d -> %d)"), Sampled.TriangleCount(), Reduced.TriangleCount()),
        Reduced.TriangleCount() < Sampled.TriangleCount() / 4);
    UE::Geometry::FDynamicMeshAABBTree3 Tree(&Sampled, true);
    double Worst = 0.0;
    auto Check = [&](const FVector3d& P)
    {
        double DistSq = 0.0;
        Tree.FindNearestTriangle(P, DistSq);
        Worst = FMath::Max(Worst, FMath::Sqrt(DistSq));
    };
    for (const int32 V : Reduced.VertexIndicesItr())
    {
        Check(Reduced.GetVertex(V));
    }
    for (const int32 E : Reduced.EdgeIndicesItr())
    {
        const UE::Geometry::FIndex2i EV = Reduced.GetEdgeV(E);
        Check(0.5 * (Reduced.GetVertex(EV.A) + Reduced.GetVertex(EV.B)));
    }
    for (const int32 T : Reduced.TriangleIndicesItr())
    {
        Check(Reduced.GetTriCentroid(T));
    }
    TestTrue(*FString::Printf(TEXT("worst sample %.4f within 0.5 (a tenth of the voxel)"), Worst), Worst <= 0.5 + 1e-6);

    const FPwModelCompileResult Health = SdfTest_Validate(SdfTest_Doc(TEXT("voxel=5 region=(-400, -400, 400, 400) reduce=0.95"), Body));
    TestEqual(TEXT("no self-intersections"), Health.MeshSelfIntersections, 0);
    TestEqual(TEXT("no degenerate triangles"), Health.MeshDegenerateTriangles, 0);
    TestEqual(TEXT("consistent orientation"), Health.MeshInconsistentEdges, 0);
    return true;
}

// filter_outline cuts the mesh along the polygon before selecting, so the material border is the
// outline itself, not the triangles' saw teeth, and the surface stays watertight.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfFilterOutlineTest,
    "PinWright.Model.Sdf.FilterOutlineCutsTheBorder",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfFilterOutlineTest::RunTest(const FString& Parameters)
{
    FPwModelDocument Document;
    TArray<FPwDiagnostic> Diagnostics;
    if (!FPwModelParser::Parse(SdfTest_Doc(TEXT("voxel=20 region=(-200, -200, 200, 200) reduce=0.9"), TEXT("        heightfield z=0\n")),
            Document, Diagnostics))
    {
        AddError(SdfTest_Join(Diagnostics));
        return false;
    }
    TStrongObjectPtr<UDynamicMesh> Mesh(NewObject<UDynamicMesh>(GetTransientPackage()));
    if (!PwModelSdf::Generate(Document.Parts[0].Ops[0], Mesh.Get(), FTransform::Identity, FString()).bSuccess)
    {
        AddError(TEXT("the plane generates"));
        return false;
    }
    PwModelShapeOps::FRegion Region;
    Region.Outline = { FVector2d(-123.4, -150.0), FVector2d(140.0, -97.3), FVector2d(31.7, 162.9) };
    const GeometryOps::FOpResult Result = PwModelShapeOps::SetMaterialInRegion(Mesh.Get(), Region, 1);
    TestTrue(*FString::Printf(TEXT("set_material succeeds: %s"), *Result.ErrorMessage), Result.bSuccess);

    auto Side = [&Region](const FVector3d& P)
    {
        // +1 inside the triangle outline (all edges counter-clockwise), -1 outside, 0 on an edge.
        double MinS = TNumericLimits<double>::Max();
        for (int32 I = 0; I < 3; ++I)
        {
            const FVector2d A = Region.Outline[I];
            const FVector2d E = Region.Outline[(I + 1) % 3] - A;
            MinS = FMath::Min(MinS, (E.X * (P.Y - A.Y) - E.Y * (P.X - A.X)) / E.Length());
        }
        return MinS > 1e-6 ? 1 : (MinS < -1e-6 ? -1 : 0);
    };
    int32 Wrong = 0;
    double Area = 0.0;
    Mesh->ProcessMesh([&](const UE::Geometry::FDynamicMesh3& Built)
    {
        const UE::Geometry::FDynamicMeshMaterialAttribute* Ids = Built.Attributes()->GetMaterialID();
        for (const int32 T : Built.TriangleIndicesItr())
        {
            FVector3d A, B, C;
            Built.GetTriVertices(T, A, B, C);
            const int32 Want = Ids->GetValue(T) == 1 ? 1 : -1;
            for (const FVector3d& P : { A, B, C })
            {
                const int32 S = Side(P);
                Wrong += (S != 0 && S != Want) ? 1 : 0;
            }
            if (Want == 1)
            {
                Area += 0.5 * FMath::Abs((B.X - A.X) * (C.Y - A.Y) - (C.X - A.X) * (B.Y - A.Y));
            }
        }
        TestTrue(TEXT("the cut mesh is valid (no T-junctions, manifold)"), Built.CheckValidity({}, UE::Geometry::EValidityCheckFailMode::ReturnOnly));
        int32 Inner = 0;
        for (const int32 E : Built.BoundaryEdgeIndicesItr())
        {
            const FVector3d P = Built.GetVertex(Built.GetEdgeV(E).A);
            Inner += (FMath::IsNearlyEqual(FMath::Abs(P.X), 200.0, 1e-6) || FMath::IsNearlyEqual(FMath::Abs(P.Y), 200.0, 1e-6)) ? 0 : 1;
        }
        TestEqual(TEXT("the cut opened no hole"), Inner, 0);
    });
    TestEqual(TEXT("no triangle straddles the outline"), Wrong, 0);
    const FVector2d E1 = Region.Outline[1] - Region.Outline[0];
    const FVector2d E2 = Region.Outline[2] - Region.Outline[0];
    const double Expected = 0.5 * FMath::Abs(E1.X * E2.Y - E1.Y * E2.X);
    TestNearlyEqual(TEXT("the selected area is the outline's area"), Area, Expected, 1e-3 * Expected);
    return true;
}

// toe runs split a flat's toe by the nearest point of its outline: an S-step to z_top that stops at its
// width (east), a flat that carries on to w_max then stops (west), and the flat's own arc elsewhere (north).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfFlatToeTest,
    "PinWright.Model.Sdf.FlatToeRunsAndZTop",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfFlatToeTest::RunTest(const FString& Parameters)
{
    const FString Header = TEXT("voxel=2 region=(-160, -20, 160, 170)");
    UE::Geometry::FDynamicMesh3 Runs, Top;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-100 radius=20 {\n")
            TEXT("            flat outline=%s z=-200 radius=50\n")
            TEXT("            toe select=%s radius=20 radius_top=20 z_top=-150\n")
            TEXT("            toe select=%s flat=true w_max=30\n        }\n"),
            *SdfTest_Square(-400, -400, 400, 400), *SdfTest_Square(-100, -100, 100, 100),
            *SdfTest_Square(90, -500, 500, 500), *SdfTest_Square(-500, -500, -90, 500))), Runs)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-100 radius=20 {\n")
            TEXT("            flat outline=%s z=-200 z_top=-150 radius=20 radius_top=20\n        }\n"),
            *SdfTest_Square(-400, -400, 400, 400), *SdfTest_Square(-100, -100, 100, 100))), Top))
    {
        return false;
    }
    // S-step 50 high on 20 / 20: concave, vertical, convex; at d = 10 and d = 30.
    TestNearlyEqual(TEXT("east run: concave foot"), SdfTest_SurfaceZ(Runs, 110, 0), -200.0 + 20.0 - FMath::Sqrt(300.0), 1.0);
    TestNearlyEqual(TEXT("east run: convex top"), SdfTest_SurfaceZ(Runs, 130, 0), -170.0 + FMath::Sqrt(300.0), 1.0);
    TestNearlyEqual(TEXT("east run: past its width the base"), SdfTest_SurfaceZ(Runs, 150, 0), -100.0, 1.0);
    TestNearlyEqual(TEXT("west run: the flat carries on"), SdfTest_SurfaceZ(Runs, -120, 0), -200.0, 1.0);
    TestNearlyEqual(TEXT("west run: past w_max the base"), SdfTest_SurfaceZ(Runs, -140, 0), -100.0, 1.0);
    TestNearlyEqual(TEXT("north: the flat's own radius"), SdfTest_SurfaceZ(Runs, 0, 110), -150.0 - FMath::Sqrt(2400.0), 1.0);
    TestNearlyEqual(TEXT("flat z_top: convex top"), SdfTest_SurfaceZ(Top, 0, 130), -170.0 + FMath::Sqrt(300.0), 1.0);
    TestNearlyEqual(TEXT("flat z_top: past its width the base"), SdfTest_SurfaceZ(Top, 0, 150), -100.0, 1.0);

    // Two runs whose select polygons leave a 0.6 sliver at y = 0: toe points in it take the nearest run
    // (within 2 units), so the S-step runs straight through instead of the flat's own arc in a ridge.
    UE::Geometry::FDynamicMesh3 Gap;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=2 region=(90, -20, 160, 20)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-100 radius=20 {\n")
            TEXT("            flat outline=%s z=-200 radius=50\n")
            TEXT("            toe select=%s radius=20 radius_top=20 z_top=-150\n")
            TEXT("            toe select=%s radius=20 radius_top=20 z_top=-150\n        }\n"),
            *SdfTest_Square(-400, -400, 400, 400), *SdfTest_Square(-100, -100, 100, 100),
            *SdfTest_Square(90, -500, 500, -0.3), *SdfTest_Square(90, 0.3, 500, 500))), Gap))
    {
        return false;
    }
    TestNearlyEqual(TEXT("sliver between runs: the nearest run's step"), SdfTest_SurfaceZ(Gap, 130, 0), -170.0 + FMath::Sqrt(300.0), 1.0);

    // A flat=true run (south of y = 0) hands over to the flat's own arc (radius 50) within end=40 of its free end at
    // (100, 0): 20 along the toe from the end, half way, so half the arc's rise; 50 along, none; past the end the arc.
    auto EndDoc = [&](const TCHAR* End)
    {
        return SdfTest_Doc(TEXT("voxel=2 region=(110, -70, 150, 40)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-100 radius=20 {\n")
            TEXT("            flat outline=%s z=-200 radius=50\n")
            TEXT("            toe select=%s flat=true w_max=100 %s\n        }\n"),
            *SdfTest_Square(-400, -400, 400, 400), *SdfTest_Square(-100, -100, 100, 100), *SdfTest_Square(-500, -500, 500, 0), End));
    };
    UE::Geometry::FDynamicMesh3 Handover, Crisp;
    if (!SdfTest_Generate(*this, EndDoc(TEXT("end=40")), Handover) || !SdfTest_Generate(*this, EndDoc(TEXT("")), Crisp))
    {
        return false;
    }
    const double Arc30 = 50.0 - FMath::Sqrt(2500.0 - 900.0);
    TestNearlyEqual(TEXT("end: half way through the hand-over, half the arc"), SdfTest_SurfaceZ(Handover, 130, -20), -200.0 + 0.5 * Arc30, 1.0);
    TestNearlyEqual(TEXT("end: past the hand-over, the flat"), SdfTest_SurfaceZ(Handover, 130, -50), -200.0, 1.0);
    TestNearlyEqual(TEXT("end: past the run, the arc"), SdfTest_SurfaceZ(Handover, 130, 20), -200.0 + Arc30, 1.0);
    TestNearlyEqual(TEXT("without end: the flat up to the run's end"), SdfTest_SurfaceZ(Crisp, 130, -20), -200.0, 1.0);
    return true;
}

// cone: straight flanks whose slope the plan ellipse at zref sets (zref defaults to the base under the
// apex), elliptic along angle; s_profile: an S hump of radius / radius_top from the floor to the apex.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfConeTest,
    "PinWright.Model.Sdf.ConeFlanksAndSProfile",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfConeTest::RunTest(const FString& Parameters)
{
    auto Doc = [](const TCHAR* Cone)
    {
        return SdfTest_Doc(TEXT("voxel=2 region=(-20, -20, 170, 170)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-100 radius=20 {\n            cone %s\n        }\n"),
            *SdfTest_Square(-400, -400, 400, 400), Cone));
    };
    UE::Geometry::FDynamicMesh3 Flank, S;
    if (!SdfTest_Generate(*this, Doc(TEXT("at=(0, 0, -20) axes=(200, 100) angle=90")), Flank)
        || !SdfTest_Generate(*this, Doc(TEXT("at=(0, 0, -20) axes=(1, 1) radius=40 radius_top=40 s_profile=true")), S))
    {
        return false;
    }
    // 80 high over b = 100: slope 0.8 in the short-axis metric; along +Y (axis a = 200) half as steep.
    TestNearlyEqual(TEXT("cone: across the axis"), SdfTest_SurfaceZ(Flank, 50, 0), -60.0, 1.0);
    TestNearlyEqual(TEXT("cone: along the long axis"), SdfTest_SurfaceZ(Flank, 0, 100), -60.0, 1.0);
    TestNearlyEqual(TEXT("cone: the floor past the foot"), SdfTest_SurfaceZ(Flank, 150, 0), -100.0, 1.0);
    TestNearlyEqual(TEXT("s_profile: half way out, half way up"), SdfTest_SurfaceZ(S, 40, 0), -60.0, 1.0);
    TestNearlyEqual(TEXT("s_profile: crest"), SdfTest_SurfaceZ(S, 3, 0), -20.0 - (40.0 - FMath::Sqrt(1600.0 - 9.0)), 1.0);
    return true;
}

// cradle extras: lip_off moves the lip plane back, inner=shell drops the floor to the mid-shell sphere,
// mound_cap stops the mound at the equator, end_deg banks its ends in front of the lip, bowl_flat
// flattens the bowl, and a mouth carves an S-stepped trough in front.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfCradleExtrasTest,
    "PinWright.Model.Sdf.CradleLipOffShellCapEndsBowlAndMouth",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfCradleExtrasTest::RunTest(const FString& Parameters)
{
    auto Doc = [](const TCHAR* Extra)
    {
        return SdfTest_Doc(TEXT("voxel=2 region=(-70, -20, 60, 70)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-70 radius=20 {\n")
            TEXT("            cradle at=(0, 0, -40) radius=50 shell=10 open=(1, 0) radius_foot=30 %s\n        }\n"),
            *SdfTest_Square(-400, -400, 400, 400), Extra));
    };
    UE::Geometry::FDynamicMesh3 Plain, LipOff, Shell, Cap, Ends, Bowl, Mouth, All;
    if (!SdfTest_Generate(*this, Doc(TEXT("")), Plain) || !SdfTest_Generate(*this, Doc(TEXT("lip_off=20")), LipOff)
        || !SdfTest_Generate(*this, Doc(TEXT("inner=shell")), Shell) || !SdfTest_Generate(*this, Doc(TEXT("mound_cap=true")), Cap)
        || !SdfTest_Generate(*this, Doc(TEXT("end_deg=45")), Ends) || !SdfTest_Generate(*this, Doc(TEXT("bowl_flat=20")), Bowl)
        || !SdfTest_Generate(*this, Doc(TEXT("mouth_z_top=-60 mouth_flat=20 mouth_radius=20 mouth_radius_top=20")), Mouth)
        || !SdfTest_Generate(*this, Doc(TEXT("mound_all=true")), All))
    {
        return false;
    }
    TestNearlyEqual(TEXT("plain: the mound just behind the lip"), SdfTest_SurfaceZ(Plain, -10, 52), -40.0 + FMath::Sqrt(3600.0 - 100.0 - 2704.0), 1.0);
    TestNearlyEqual(TEXT("lip_off: in front of the moved lip, the floor"), SdfTest_SurfaceZ(LipOff, -10, 52), -70.0, 1.0);
    TestNearlyEqual(TEXT("inner=shell: the mid-shell sphere"), SdfTest_SurfaceZ(Shell, -30, 0), -40.0 - FMath::Sqrt(3025.0 - 900.0), 1.0);
    TestNearlyEqual(TEXT("mound_cap: the mound stops at the equator"), SdfTest_SurfaceZ(Cap, -52, 0), -40.0, 1.0);
    TestNearlyEqual(TEXT("end_deg: 45 deg down from the lip edge"), SdfTest_SurfaceZ(Ends, 25, 52), -65.0, 1.0);
    TestNearlyEqual(TEXT("bowl_flat: side arc of radius 40"), SdfTest_SurfaceZ(Bowl, -30, 0), -50.0 - FMath::Sqrt(1200.0), 1.0);
    TestNearlyEqual(TEXT("mouth: concave foot of the step"), SdfTest_SurfaceZ(Mouth, 30, 0), -90.0 + 20.0 - FMath::Sqrt(300.0), 1.0);
    TestNearlyEqual(TEXT("without mouth: the sphere there"), SdfTest_SurfaceZ(Plain, 30, 0), -80.0, 1.0);
    TestNearlyEqual(TEXT("mound_all: in front of the lip the mound, stopped at the equator"), SdfTest_SurfaceZ(All, 10, 55), -40.0, 1.0);
    TestNearlyEqual(TEXT("without mound_all: the floor there"), SdfTest_SurfaceZ(Plain, 10, 55), -70.0, 1.0);
    return true;
}

// trans_h, wall toe and depth, rim_depth, run_feet: the wall profile's own extras.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfWallExtrasTest,
    "PinWright.Model.Sdf.TransHToeDepthRimDepthRunFeet",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfWallExtrasTest::RunTest(const FString& Parameters)
{
    const FString Header = TEXT("voxel=2 region=(-300, -20, 300, 20)");
    const FString Pit = SdfTest_Square(-300, -300, 300, 300);
    const FString East = SdfTest_Square(250, -400, 400, 400);
    UE::Geometry::FDynamicMesh3 TransH, Toe, Depth, RimDepth, Feet, NoFeet;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-150 radius=100 trans_h=50\n"), *Pit)), TransH)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-150 radius=100 {\n            wall select=%s radius=50 toe=120\n        }\n"), *Pit, *East)), Toe)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-150 radius=100 {\n            wall select=%s radius=50 depth=80\n        }\n"), *Pit, *East)), Depth)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-200 radius=50 rim_depth=[(300, 0, 100), (-300, 0, 60)]\n"), *Pit)), RimDepth))
    {
        return false;
    }
    // trans_h: a 100 vertical, then 50 of the radius-100 arc (plan width 86.6) to the floor.
    TestNearlyEqual(TEXT("trans_h: partial arc 40 in"), SdfTest_SurfaceZ(TransH, 260, 0), -50.0 - FMath::Sqrt(10000.0 - FMath::Square(86.6025 - 40.0)), 1.0);
    TestNearlyEqual(TEXT("trans_h: the floor past the arc"), SdfTest_SurfaceZ(TransH, 200, 0), -150.0, 1.0);
    // toe: the radius-50 arc ends 120 in, so it runs from 70 to 120 in.
    TestNearlyEqual(TEXT("toe: arc anchored at the toe"), SdfTest_SurfaceZ(Toe, 200, 0), -100.0 - FMath::Sqrt(2500.0 - 400.0), 1.0);
    TestNearlyEqual(TEXT("toe: floor past the toe"), SdfTest_SurfaceZ(Toe, 170, 0), -150.0, 1.0);
    // depth: an 80-deep wall (30 vertical + radius 50), nothing past its toe.
    TestNearlyEqual(TEXT("depth: constant-depth wall"), SdfTest_SurfaceZ(Depth, 275, 0), -30.0 - FMath::Sqrt(2500.0 - 625.0), 1.0);
    TestNearlyEqual(TEXT("depth: the floor past its toe"), SdfTest_SurfaceZ(Depth, 240, 0), -150.0, 1.0);
    // rim_depth: 100 deep at the east rim, 60 at the west; the floor past the toe.
    TestNearlyEqual(TEXT("rim_depth: east wall 100 deep"), SdfTest_SurfaceZ(RimDepth, 275, 0), -50.0 - FMath::Sqrt(2500.0 - 625.0), 1.0);
    TestNearlyEqual(TEXT("rim_depth: west wall 60 deep"), SdfTest_SurfaceZ(RimDepth, -275, 0), -10.0 - FMath::Sqrt(2500.0 - 625.0), 1.0);
    TestNearlyEqual(TEXT("rim_depth: the floor past the toe"), SdfTest_SurfaceZ(RimDepth, 200, 0), -200.0, 1.0);
    // Between the control points the depth eases (smoothstep): (150, -300) is 450 of the 1200 from the east
    // control point to the west one, T = 0.375, so 100 - 40 * 0.316 = 87.3 deep, not the linear 85.
    UE::Geometry::FDynamicMesh3 RimDepthEase;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=2 region=(130, -300, 170, -240)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-200 radius=50 rim_depth=[(300, 0, 100), (-300, 0, 60)]\n"), *Pit)), RimDepthEase))
    {
        return false;
    }
    const double TEase = 0.375 * 0.375 * (3.0 - 2.0 * 0.375);
    TestNearlyEqual(TEXT("rim_depth: smoothstep between control points"), SdfTest_SurfaceZ(RimDepthEase, 150, -275),
        -(100.0 - 40.0 * TEase - 50.0) - FMath::Sqrt(2500.0 - 625.0), 1.0);
    UE::Geometry::FDynamicMesh3 RimDepthRef;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-200 radius=50 rim_depth=[(300, 0, 100), (-300, 0, 60)] rim_depth_ref=-10\n"), *Pit)), RimDepthRef))
    {
        return false;
    }
    TestNearlyEqual(TEXT("rim_depth_ref: the toe 100 below the ref level -10"), SdfTest_SurfaceZ(RimDepthRef, 275, 0), -60.0 - FMath::Sqrt(2500.0 - 625.0), 1.0);

    // run_feet: floor rising toward the east wall (-200 + 0.2 x); the east run (radius 30) reads its depth
    // at its own foot 30 in (146) instead of at the carve's 100 (160).
    const FString FeetHeader = TEXT("voxel=2 region=(150, -20, 300, 20)");
    auto FeetDoc = [&](const TCHAR* Extra)
    {
        return SdfTest_Doc(FeetHeader, FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor_plane=(-200, 0.2, 0) radius=100 foot=100 %s {\n")
            TEXT("            wall select=%s radius=30\n        }\n"), *Pit, Extra, *East));
    };
    if (!SdfTest_Generate(*this, FeetDoc(TEXT("run_feet=true")), Feet) || !SdfTest_Generate(*this, FeetDoc(TEXT("")), NoFeet))
    {
        return false;
    }
    TestNearlyEqual(TEXT("run_feet: the run's own foot depth"), SdfTest_SurfaceZ(Feet, 280, 0), -116.0 - FMath::Sqrt(800.0), 1.5);
    TestNearlyEqual(TEXT("shared foot: the carve's foot depth"), SdfTest_SurfaceZ(NoFeet, 280, 0), -130.0 - FMath::Sqrt(800.0), 1.5);
    return true;
}

// level: a second shaped surface joined to the one it sits in, the higher (with=max) or the lower (with=min);
// here top = max(-100, min(-20, max(-60, a 45 deg ridge at 0 along x = 0))).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfLevelTest,
    "PinWright.Model.Sdf.LevelsJoinShapedSurfaces",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfLevelTest::RunTest(const FString& Parameters)
{
    UE::Geometry::FDynamicMesh3 Mesh;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=2 region=(-20, -20, 130, 20)"), FString::Printf(
            TEXT("        heightfield z=-200\n        prism outline=%s top=-100 replace=true {\n")
            TEXT("            level z=-20 {\n                level z=-60 with=min {\n")
            TEXT("                    raise path=[(0, -300), (0, 300)] z=0 bank=45\n                }\n            }\n        }\n"),
            *SdfTest_Square(-300, -300, 300, 300))), Mesh))
    {
        return false;
    }
    TestNearlyEqual(TEXT("the ridge capped by the outer level"), SdfTest_SurfaceZ(Mesh, 5, 0), -20.0, 1.0);
    TestNearlyEqual(TEXT("the ridge flank below the cap"), SdfTest_SurfaceZ(Mesh, 50, 0), -50.0, 1.0);
    TestNearlyEqual(TEXT("the inner level's own base"), SdfTest_SurfaceZ(Mesh, 100, 0), -60.0, 1.0);
    return true;
}

// reduce leaves no fold: two triangles across one edge turned back onto each other (normals opposite)
// overlap in their plane, though the crossing check's tree query skips them as neighbours; a later
// filter_outline cut separates them and the health report flags a self-intersection. The document is
// skatepark tile x01_y02 cut to the 4 m region where reduce folded a pair on the lattice plane y = 4060.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfReduceNoFoldTest,
    "PinWright.Model.Sdf.ReduceLeavesNoFold",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfReduceNoFoldTest::RunTest(const FString& Parameters)
{
    UE::Geometry::FDynamicMesh3 Mesh;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=5 region=(-6220, 3860, -5820, 4260) reduce=0.95"), FString(
            TEXT("        heightfield z=0\n")
            TEXT("        prism outline=[(-6229, 3956.4), (-6254.4, 4096.9), (-6253.3, 4161), (-6240, 4245.2), (-6240, 4320), (-5760, 4320), (-5760, 3800), (-6175.9, 3800)] top_plane=(7.6, 0.000683, -0.000396) grow=2 replace=true\n")
            TEXT("        prism outline=[(-5992.5, 4316.8), (-6022.4, 4265.1), (-6036.1, 4232.3), (-6049.8, 4182.6), (-6054.5, 4139.4), (-6054.4, 4097.4), (-6049.2, 4056.7), (-6041.9, 4030.2), (-6187.5, 3990.1), (-6194.8, 4016.5), (-6199, 4037.6), (-6204.2, 4078.3), (-6205.5, 4097), (-6205.6, 4139), (-6204.7, 4155.7), (-6200, 4198.9), (-6198.2, 4210.9), (-6195.4, 4222.7), (-6181.7, 4272.4), (-6175.5, 4290.5), (-6163.2, 4320), (-5989.9, 4320)] top_plane=(7.6, 0.000683, -0.000396) grow=2 replace=true {\n")
            TEXT("            raise outline=[(-6071.3, 4022.1), (-6078.6, 4048.6), (-6079.4, 4052.8), (-6084.6, 4093.5), (-6084.9, 4097.3), (-6084.9, 4108.9), (-6054.4, 4108.9), (-6054.4, 4097.4), (-6049.2, 4056.7), (-6041.9, 4030.2)] z_plane=(-2731.342, -0.0728399302, 0.568979609) radius=106.68\n")
            TEXT("        }\n")
            TEXT("        carve outline=[(-5948.4, 3869.5), (-5978.3, 3898.1), (-6019.2, 3967.6), (-6036.2, 4009.6), (-6049.2, 4056.7), (-6054.4, 4097.4), (-6054.5, 4139.4), (-6049.8, 4182.6), (-6036.1, 4232.3), (-6022.4, 4265.1), (-5992.5, 4316.8), (-5989.9, 4320), (-5760, 4320), (-5760, 3800), (-5857.9, 3800)] rim_smooth=100 rim_smooth_along=false floor_plane=(7.6, 0.000683, -0.000396) radius=5 foot=5 foot_blur=10 foot_smooth=none run_feet=true floor_above_rim=true cap=2 edge=7.5 {\n")
            TEXT("            flat outline=[(-4298.5, 3442.6), (-4301.5, 3463.5), (-4311.4, 3482.2), (-4327.2, 3496.4), (-4346.9, 3504.3), (-4368, 3505), (-4388.1, 3498.4), (-4432.9, 3478.4), (-4480, 3464.8), (-4528.5, 3457.9), (-4577.5, 3457.8), (-4626, 3464.6), (-4673.1, 3478.1), (-4717.9, 3498.1), (-4759.5, 3524), (-4790.3, 3542.1), (-4824.1, 3553.9), (-4859.6, 3558.8), (-4895.3, 3556.8), (-4930, 3547.8), (-4981.3, 3532.6), (-5034, 3524), (-5087.5, 3522.2), (-5140.7, 3527.2), (-5190, 3538.2), (-5190, 3570), (-5500, 3570), (-5500, 3300), (-5190, 3300), (-5190, 3401.5), (-5183.8, 3402.7), (-5140.8, 3415), (-5096.5, 3421.6), (-5051.8, 3422.2), (-5007.4, 3416.8), (-4964.2, 3405.6), (-4922.8, 3388.7), (-4437, 3151.7), (-4412.3, 3143.7), (-4386.4, 3143), (-4361.3, 3149.6), (-4339.1, 3163), (-4321.6, 3182.1), (-4310, 3205.3), (-4305.5, 3230.8)] z_plane=(-175.28, 0.000683, -0.000396) radius=228.6\n")
            TEXT("            flat outline=[(-5773, 3978.9), (-5792.7, 3997.8), (-5807.6, 4020.7), (-5817.1, 4046.3), (-5820.6, 4073.3), (-5818.1, 4100.5), (-5809.5, 4126.5), (-5795.4, 4149.8), (-5776.5, 4169.5), (-5760, 4183.2), (-5760, 3968.9)] z_plane=(-175.28, 0.000683, -0.000396) radius=228.6\n")
            TEXT("            toe select=[(-5774.8, 3976.5), (-5775.1, 3976.7), (-5794.8, 3995.6), (-5795, 3995.9), (-5795.2, 3996.2), (-5810.1, 4019.1), (-5810.3, 4019.4), (-5810.4, 4019.7), (-5819.9, 4045.3), (-5820, 4045.6), (-5820.1, 4045.9), (-5823.6, 4072.9), (-5823.6, 4073.2), (-5823.6, 4073.6), (-5821.1, 4100.8), (-5821, 4101.1), (-5820.9, 4101.4), (-5812.3, 4127.4), (-5812.2, 4127.8), (-5812.1, 4128.1), (-5798, 4151.4), (-5797.8, 4151.6), (-5797.6, 4151.9), (-5778.7, 4171.6), (-5774.3, 4167.4), (-5793, 4148), (-5806.8, 4125.2), (-5815.1, 4099.9), (-5817.6, 4073.4), (-5814.2, 4047), (-5804.9, 4022.1), (-5790.4, 3999.7), (-5771, 3981.2), (-5760, 3972.7), (-5760, 3965.1)] radius=5 flat=true w_max=230\n")
            TEXT("            raise outline=[(-6084.9, 4108.9), (-6085, 4139.3), (-6084.8, 4142.7), (-6080.1, 4185.9), (-6079.7, 4188.3), (-6079.2, 4190.7), (-6077.6, 4196.6), (-6048.2, 4188.5), (-6049.8, 4182.6), (-6054.5, 4139.4), (-6054.4, 4108.9)] z_plane=(-344.278, 0.0123713606, 0.113591583) bank=60 radius=213.36 foot=floor\n")
            TEXT("            raise outline=[(-6071.3, 4022.1), (-6078.6, 4048.6), (-6079.4, 4052.8), (-6084.6, 4093.5), (-6084.9, 4097.3), (-6084.9, 4108.9), (-6054.4, 4108.9), (-6054.4, 4097.4), (-6049.2, 4056.7), (-6041.9, 4030.2)] z_plane=(-2731.342, -0.0728399302, 0.568979609) bank=60 radius=213.36 foot=floor\n")
            TEXT("        }\n")
            )), Mesh))
    {
        return false;
    }
    int32 Folds = 0;
    for (const int32 E : Mesh.EdgeIndicesItr())
    {
        const UE::Geometry::FIndex2i T = Mesh.GetEdgeT(E);
        Folds += T.B != IndexConstants::InvalidID && Mesh.GetTriNormal(T.A).Dot(Mesh.GetTriNormal(T.B)) < -0.9998 ? 1 : 0;
    }
    TestTrue(TEXT("the region reduced"), Mesh.TriangleCount() > 0 && Mesh.TriangleCount() < 20000);
    TestEqual(TEXT("no edge joins two triangles folded onto each other"), Folds, 0);
    return true;
}

// Algebraic circle fit (x - a)^2 + (z - b)^2 = R^2 to points (X, Z): returns R.
double SdfTest_CircleRadius(const TArray<double>& X, const TArray<double>& Z)
{
    // Solve [2x 2z 1] [a b c] = x^2 + z^2 in least squares (normal equations, 3x3).
    double M[3][4] = {};
    for (int32 K = 0; K < X.Num(); ++K)
    {
        const double Row[3] = { 2.0 * X[K], 2.0 * Z[K], 1.0 };
        const double Rhs = X[K] * X[K] + Z[K] * Z[K];
        for (int32 P = 0; P < 3; ++P)
        {
            for (int32 Q = 0; Q < 3; ++Q)
            {
                M[P][Q] += Row[P] * Row[Q];
            }
            M[P][3] += Row[P] * Rhs;
        }
    }
    for (int32 C = 0; C < 3; ++C)
    {
        int32 Piv = C;
        for (int32 P = C + 1; P < 3; ++P)
        {
            Piv = FMath::Abs(M[P][C]) > FMath::Abs(M[Piv][C]) ? P : Piv;
        }
        for (int32 Q = 0; Q < 4; ++Q)
        {
            Swap(M[C][Q], M[Piv][Q]);
        }
        for (int32 P = 0; P < 3; ++P)
        {
            if (P != C)
            {
                const double Fct = M[P][C] / M[C][C];
                for (int32 Q = 0; Q < 4; ++Q)
                {
                    M[P][Q] -= Fct * M[C][Q];
                }
            }
        }
    }
    const double A = M[0][3] / M[0][0], B = M[1][3] / M[1][1], Cc = M[2][3] / M[2][2];
    return FMath::Sqrt(Cc + A * A + B * B);
}

// fillet: a rolling-ball fillet of radius r between a modifier and the floor so far. Two 45 degree banks meeting
// at 90 degrees get a circular fillet of exactly r; a spine crossing an S-profile volcano at their crests gets no
// spike above the crests; a ridge crest beside a cradle's shell gets a sweep of r from the crest up into the shell
// (the shell above the equator belongs to a hood, so only the fillet rises there); fillet=0 is the crisp union.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfFilletTest,
    "PinWright.Model.Sdf.FilletIsARollingBall",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfFilletTest::RunTest(const FString& Parameters)
{
    const FString Pit = SdfTest_Square(-400, -400, 400, 400);
    // Two ridges falling at 45 degrees towards each other: a 90 degree valley at x = 0, z = -100.
    auto Planes = [&](const TCHAR* Fillet)
    {
        return SdfTest_Doc(TEXT("voxel=2 region=(-80, -20, 80, 20)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-300 radius=20 {\n")
            TEXT("            raise path=[(-100, -300), (-100, 300)] z=0 bank=45\n")
            TEXT("            raise path=[(100, -300), (100, 300)] z=0 bank=45 %s\n        }\n"), *Pit, Fillet));
    };
    UE::Geometry::FDynamicMesh3 PCrisp, PZero, PFil;
    if (!SdfTest_Generate(*this, Planes(TEXT("")), PCrisp) || !SdfTest_Generate(*this, Planes(TEXT("fillet=0")), PZero)
        || !SdfTest_Generate(*this, Planes(TEXT("fillet=60")), PFil))
    {
        return false;
    }
    TestNearlyEqual(TEXT("fillet=0 is the crisp intersection"), SdfTest_SurfaceZ(PZero, 10, 0), SdfTest_SurfaceZ(PCrisp, 10, 0), 0.01);
    TestNearlyEqual(TEXT("90 degree valley: the fillet's low point, r (sqrt 2 - 1) above the crease"),
        SdfTest_SurfaceZ(PFil, 0, 0), -100.0 + 60.0 * (UE_DOUBLE_SQRT_2 - 1.0), 0.8);
    TestNearlyEqual(TEXT("90 degree valley: the bank past the fillet's tangent point"), SdfTest_SurfaceZ(PFil, 60, 0), -40.0, 0.6);
    {
        TArray<double> X, Z;
        for (int32 K = -34; K <= 34; ++K)
        {
            X.Add(K);
            Z.Add(SdfTest_SurfaceZ(PFil, K, 0));
        }
        const double R = SdfTest_CircleRadius(X, Z);
        TestTrue(FString::Printf(TEXT("90 degree valley: a circular fillet of radius 60 (fit %.2f)"), R), FMath::Abs(R - 60.0) < 0.02 * 60.0);
    }

    // A spine (roller along x) crossing an S-profile volcano, both cresting at -40 over the origin.
    auto Cross = [&](const TCHAR* Fillet)
    {
        return SdfTest_Doc(TEXT("voxel=2 region=(-40, -40, 140, 90)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-100 radius=20 {\n")
            TEXT("            raise path=[(-300, 0), (300, 0)] z=-40 radius=40 radius_top=20 foot=floor %s\n")
            TEXT("            cone at=(0, 0, -40) axes=(1, 1) radius=40 radius_top=40 s_profile=true %s\n        }\n"), *Pit, Fillet, Fillet));
    };
    UE::Geometry::FDynamicMesh3 CCrisp, CFil;
    if (!SdfTest_Generate(*this, Cross(TEXT("")), CCrisp) || !SdfTest_Generate(*this, Cross(TEXT("fillet=50")), CFil))
    {
        return false;
    }
    double MaxCrest = -1.0e9, MinAdd = 1.0e9, MaxAdd = -1.0e9;
    for (int32 I = -30; I <= 130; I += 5)
    {
        for (int32 J = -30; J <= 80; J += 5)
        {
            const double Zf = SdfTest_SurfaceZ(CFil, I, J);
            if (FMath::Abs(I) <= 30 && FMath::Abs(J) <= 30)
            {
                MaxCrest = FMath::Max(MaxCrest, Zf);
            }
            MinAdd = FMath::Min(MinAdd, Zf - SdfTest_SurfaceZ(CCrisp, I, J));
            MaxAdd = FMath::Max(MaxAdd, Zf - SdfTest_SurfaceZ(CCrisp, I, J));
        }
    }
    TestTrue(FString::Printf(TEXT("crossing crests: no spike (highest %.2f, crests -40)"), MaxCrest), MaxCrest <= -40.0 + 0.6);
    TestTrue(FString::Printf(TEXT("crossing crests: the fillet only adds (lowest %.2f)"), MinAdd), MinAdd > -0.6);
    TestTrue(FString::Printf(TEXT("crossing crests: the valleys are filled (up to %.2f)"), MaxAdd), MaxAdd > 1.0);

    // A roller (crest radius 10) cresting at the equator (-40) 20 from a cradle's shell (outer radius 60): the fillet sweeps from the crest up
    // into the shell; without it the mound is capped at the equator and the gap dips.
    auto Shell = [&](const TCHAR* Fillet)
    {
        return SdfTest_Doc(TEXT("voxel=2 region=(-110, -20, -40, 20)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-100 radius=20 {\n")
            TEXT("            raise path=[(-80, -300), (-80, 300)] z=-40 radius=5 radius_top=10 foot=floor\n")
            TEXT("            cradle at=(0, 0, -40) radius=50 shell=10 open=(1, 0) radius_foot=5 mound_cap=true mound_all=true foot=surface %s\n        }\n"),
            *Pit, Fillet));
    };
    UE::Geometry::FDynamicMesh3 SCrisp, SFil;
    if (!SdfTest_Generate(*this, Shell(TEXT("")), SCrisp) || !SdfTest_Generate(*this, Shell(TEXT("fillet=30")), SFil))
    {
        return false;
    }
    {
        TArray<double> X, Z;
        double Top = -1.0e9;
        for (int32 K = -79; K <= -61; ++K)
        {
            const double Zf = SdfTest_SurfaceZ(SFil, K, 0);
            Top = FMath::Max(Top, Zf);
            if (Zf - SdfTest_SurfaceZ(SCrisp, K, 0) > 0.5)
            {
                X.Add(K);
                Z.Add(Zf);
            }
        }
        TestTrue(FString::Printf(TEXT("crest to shell: the fillet rises above the crest into the shell (to %.2f)"), Top), Top > -40.0 + 2.0);
        const double R = X.Num() >= 5 ? SdfTest_CircleRadius(X, Z) : 0.0;
        TestTrue(FString::Printf(TEXT("crest to shell: a sweep of radius 30 (fit %.2f over %d points)"), R, X.Num()), FMath::Abs(R - 30.0) < 0.05 * 30.0);
    }
    return true;
}

// wall rim… gives a run its own rim height; wall knee… starts a bank face at a level with a vertical face above it;
// raise foot=below stands a raise on the floor after the earlier raises.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfRunRimKneeBelowTest,
    "PinWright.Model.Sdf.WallRimKneeAndFootBelow",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfRunRimKneeBelowTest::RunTest(const FString& Parameters)
{
    const FString Header = TEXT("voxel=2 region=(200, -20, 300, 20)");
    const FString Pit = SdfTest_Square(-300, -300, 300, 300);
    const FString East = SdfTest_Square(250, -400, 400, 400);
    UE::Geometry::FDynamicMesh3 Rim, Knee;
    if (!SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-150 radius=100 {\n            wall select=%s radius=50 rim=-120\n        }\n"), *Pit, *East)), Rim)
        || !SdfTest_Generate(*this, SdfTest_Doc(Header, FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-150 radius=100 {\n            wall select=%s bank=45 knee=-60\n        }\n"), *Pit, *East)), Knee))
    {
        return false;
    }
    // rim -120: 30 deep, radius 50, so the arc starts at the rim with a plan width of sqrt(50^2 - 20^2).
    const double W = FMath::Sqrt(2500.0 - 400.0);
    TestNearlyEqual(TEXT("rim: the run's arc from its own rim"), SdfTest_SurfaceZ(Rim, 280, 0), -100.0 - FMath::Sqrt(2500.0 - FMath::Square(W - 20.0)), 1.0);
    TestNearlyEqual(TEXT("knee: the bank face starts at -60"), SdfTest_SurfaceZ(Knee, 280, 0), -80.0, 1.0);

    auto Below = [&](const TCHAR* Foot)
    {
        return SdfTest_Doc(TEXT("voxel=2 region=(-20, -20, 60, 20)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-100 radius=20 {\n")
            TEXT("            raise outline=%s z=-50 bank=45 radius=10 foot=floor\n")
            TEXT("            raise path=[(0, -300), (0, 300)] z=-20 radius=30 radius_top=30 foot=%s\n        }\n"),
            *Pit, *SdfTest_Square(-200, -200, 200, 200), Foot));
    };
    UE::Geometry::FDynamicMesh3 OnBelow, OnFloor;
    if (!SdfTest_Generate(*this, Below(TEXT("below")), OnBelow) || !SdfTest_Generate(*this, Below(TEXT("floor")), OnFloor))
    {
        return false;
    }
    // foot=below: the roller stands on the mesa top (-50): 30 high on 30 / 30, plan width 60 sin(60 deg); 30 out it is on
    // the concave foot. foot=floor: it would stand on -100 and be the mesa top there.
    const double Wb = 60.0 * FMath::Sin(FMath::Acos(0.5));
    TestNearlyEqual(TEXT("foot=below: on the earlier raise"), SdfTest_SurfaceZ(OnBelow, 30, 0), -50.0 + 30.0 - FMath::Sqrt(900.0 - FMath::Square(Wb - 30.0)), 1.0);
    TestNearlyEqual(TEXT("foot=floor: the mesa top there"), SdfTest_SurfaceZ(OnFloor, 30, 0), -50.0, 1.0);
    return true;
}

// lift: the walls' rim is the higher of the smoothed rim and the lift surface at the rim point; the deck stays.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfLiftTest,
    "PinWright.Model.Sdf.LiftRaisesTheWallsRimNotTheDeck",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfLiftTest::RunTest(const FString& Parameters)
{
    auto Doc = [](const TCHAR* Lift)
    {
        return SdfTest_Doc(TEXT("voxel=2 region=(200, -20, 320, 20)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s rim_smooth=100 floor=-30 radius=100 {\n%s        }\n"),
            *SdfTest_Square(-300, -300, 300, 300), Lift));
    };
    UE::Geometry::FDynamicMesh3 Plain, Lifted;
    if (!SdfTest_Generate(*this, Doc(TEXT("")), Plain)
        || !SdfTest_Generate(*this, Doc(*FString::Printf(TEXT("            lift z=-1000 {\n                raise outline=%s z=40 bank=45\n            }\n"),
            *SdfTest_Square(250, -400, 400, 400))), Lifted))
    {
        return false;
    }
    // Without the lift the wall is 30 deep (arc of 100 from the rim, plan width sqrt(100^2 - 70^2)); with it 70 deep.
    const double W0 = FMath::Sqrt(10000.0 - 4900.0), W1 = FMath::Sqrt(10000.0 - 900.0);
    TestNearlyEqual(TEXT("plain: a 30 deep wall"), SdfTest_SurfaceZ(Plain, 270, 0), 70.0 - FMath::Sqrt(10000.0 - FMath::Square(W0 - 30.0)), 1.0);
    TestNearlyEqual(TEXT("lift: the wall cut from the lifted rim (70 deep)"), SdfTest_SurfaceZ(Lifted, 270, 0), 70.0 - FMath::Sqrt(10000.0 - FMath::Square(W1 - 30.0)), 1.0);
    TestNearlyEqual(TEXT("lift: the deck outside stays"), SdfTest_SurfaceZ(Lifted, 310, 0), 0.0, 0.5);
    return true;
}

// raise z_along: the crest height by distance along the path; cone foot_d: an S-profile foot landing at d from the apex.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfZAlongFootDTest,
    "PinWright.Model.Sdf.RaiseZAlongAndConeFootD",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfZAlongFootDTest::RunTest(const FString& Parameters)
{
    const FString Pit = SdfTest_Square(-400, -400, 400, 400);
    UE::Geometry::FDynamicMesh3 Along, FootD;
    if (!SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=2 region=(-20, -20, 20, 180)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-100 radius=20 {\n")
            TEXT("            raise path=[(0, -300), (0, 300)] z_along=[(0, -60), (600, -20)] radius=10 radius_top=10 foot=floor\n        }\n"), *Pit)), Along)
        || !SdfTest_Generate(*this, SdfTest_Doc(TEXT("voxel=2 region=(-20, -20, 120, 20)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-100 radius=20 {\n")
            TEXT("            cone at=(0, 0, -40) axes=(1, 1) radius_top=40 s_profile=true foot_d=100\n        }\n"), *Pit)), FootD))
    {
        return false;
    }
    TestNearlyEqual(TEXT("z_along: the crest half way along"), SdfTest_SurfaceZ(Along, 0, 0), -40.0, 1.0);
    TestNearlyEqual(TEXT("z_along: the crest three quarters along"), SdfTest_SurfaceZ(Along, 0, 150), -30.0, 1.0);
    // H 60, foot at 100: radius sum (100^2 + 60^2) / 120, concave foot that less 40; 50 out it is on the concave foot.
    const double RS = (10000.0 + 3600.0) / 120.0, Rf = RS - 40.0;
    TestNearlyEqual(TEXT("foot_d: on the concave foot"), SdfTest_SurfaceZ(FootD, 50, 0), -100.0 + Rf - FMath::Sqrt(Rf * Rf - 2500.0), 1.0);
    TestNearlyEqual(TEXT("foot_d: the floor past the drawn toe circle"), SdfTest_SurfaceZ(FootD, 105, 0), -100.0, 0.5);
    return true;
}

// raise late: a roller applied after the cradle's mound and before its bowl carve, so the mound (foot=surface) does not
// stand on it and the bowl still cuts it; mask: no effect outside the outline.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelSdfRaiseLateMaskTest,
    "PinWright.Model.Sdf.RaiseLateAndMask",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelSdfRaiseLateMaskTest::RunTest(const FString& Parameters)
{
    auto Doc = [](const TCHAR* Extra)
    {
        return SdfTest_Doc(TEXT("voxel=2 region=(-80, -20, 110, 20)"), FString::Printf(
            TEXT("        heightfield z=0\n        carve outline=%s floor=-70 radius=20 {\n")
            TEXT("            raise path=[(-200, 0), (200, 0)] z=-50 radius=10 radius_top=10 foot=floor %s\n")
            TEXT("            cradle at=(0, 0, -40) radius=50 shell=10 open=(1, 0) radius_foot=30 foot=surface\n        }\n"),
            *SdfTest_Square(-400, -400, 400, 400), Extra));
    };
    UE::Geometry::FDynamicMesh3 Early, Late, Masked;
    if (!SdfTest_Generate(*this, Doc(TEXT("")), Early) || !SdfTest_Generate(*this, Doc(TEXT("late=true")), Late)
        || !SdfTest_Generate(*this, Doc(TEXT("late=true mask=[(0, -50), (200, -50), (200, 50), (0, 50)]")), Masked))
    {
        return false;
    }
    // The mound (Ro 60, foot 30) 65 out: on the roller's crest (-50) when early, on the floor (-70) when late.
    const double Sin = FMath::Sin(FMath::Acos(1.0 - 70.0 / 90.0));
    TestNearlyEqual(TEXT("early: the mound stands on the roller"), SdfTest_SurfaceZ(Early, -65, 0), -50.0 + 30.0 - FMath::Sqrt(900.0 - FMath::Square(90.0 * Sin - 65.0)), 1.5);
    TestNearlyEqual(TEXT("late: the roller's crest past the mound"), SdfTest_SurfaceZ(Late, -65, 0), -50.0, 1.0);
    TestNearlyEqual(TEXT("late: the bowl still cuts the roller"), SdfTest_SurfaceZ(Late, -30, 0), -40.0 - FMath::Sqrt(1600.0), 1.0);
    TestNearlyEqual(TEXT("mask: outside it, the mound on the floor"), SdfTest_SurfaceZ(Masked, -65, 0), -70.0 + 30.0 - FMath::Sqrt(900.0 - 625.0), 1.5);
    TestNearlyEqual(TEXT("mask: inside it, the crest"), SdfTest_SurfaceZ(Masked, 100, 0), -50.0, 1.0);
    return true;
}
