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
        TEXT("        carve outline=[(20, 20), (80, 20), (80, 80), (20, 80)] depth=30 bank=40\n")),
        Document, Diagnostics);
    TestTrue(*FString::Printf(TEXT("a well-formed body parses clean. %s"), *SdfTest_Join(Diagnostics)), bClean);
    return true;
}
