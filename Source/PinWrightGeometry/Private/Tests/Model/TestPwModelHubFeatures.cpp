// Copyright (c) 2026 Alexander Penkin. MIT License.

// The features the hub audit found missing (docs/research/hub-as-pwmodel-audit-2026-12.md):
// nested lists and `loft`, per-op bevel, `hexahedron`, region edits (set_material, delete_faces),
// vertex_color_ramp, collision `limits`, the reference-distance check, and the cross-file
// model.intersect / model.clearance verbs. Boxes and squares with known extents, so every
// volume and distance below is exact arithmetic.
#include "Misc/AutomationTest.h"

#include "Model/PwModelAst.h"
#include "Model/PwModelCompiler.h"
#include "Model/PwModelDiagnostic.h"
#include "Model/PwModelParser.h"
#include "Model/PwModelShapeOps.h"
#include "Handlers/Geometry/GeometryOps_Primitives.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "HAL/FileManager.h"
#include "Handlers/ErrorCodes.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Tests/Infra/DispatcherTestHelpers.h"
#include "UDynamicMesh.h"
#include "UObject/Package.h"

namespace
{
// Uniquely prefixed: this module builds with bUseUnity = true.
FPwModelCompileResult HubFeaturesTest_Validate(const FString& Source,
    const FPwModelCompileOptions& Base = FPwModelCompileOptions())
{
    FPwModelCompileOptions Options = Base;
    Options.bValidateOnly = true;
    Options.bSave = false;
    return FPwModelCompiler::Compile(Source, Options);
}

FString HubFeaturesTest_Describe(const FPwModelCompileResult& Result)
{
    return FString::Printf(TEXT("success=%d diagnostics=[%s]"),
        Result.bSuccess ? 1 : 0, *JoinPwDiagnostics(Result.Diagnostics));
}

bool HubFeaturesTest_Has(const TArray<FPwDiagnostic>& Diagnostics, const TCHAR* Code, const TCHAR* Fragment = TEXT(""))
{
    return Diagnostics.ContainsByPredicate([Code, Fragment](const FPwDiagnostic& D)
    {
        return D.Code == Code && D.Message.Contains(Fragment);
    });
}

FString HubFeaturesTest_Part(const TCHAR* Body)
{
    return FString::Printf(TEXT("pwmodel 0\npart p {\n%s\n}\n"), Body);
}

UDynamicMesh* HubFeaturesTest_Box(double Size, const FVector& At = FVector::ZeroVector)
{
    UDynamicMesh* Mesh = NewObject<UDynamicMesh>(GetTransientPackage());
    GeometryOps::FBoxParams Box;
    Box.Size = FVector(Size);
    GeometryOps::GenerateBox(Mesh, Box, FTransform(At));
    return Mesh;
}
}

// ============================================================================
// Nested lists
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelHubNestedListTest,
    "PinWright.Model.HubFeatures.NestedListParsesSectionsAndRefusesMixedShapes",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelHubNestedListTest::RunTest(const FString& Parameters)
{
    // Two sections over three lines: the line rules for a list hold for a list of lists.
    const FString Good = HubFeaturesTest_Part(
        TEXT("    loft path=[(0, 0, 0, 0, 0, 0), (50, 0, 0, 0, 0, 0)] sections=[\n")
        TEXT("        [(-5, -5), (5, -5), (5, 5), (-5, 5)],\n")
        TEXT("        [(-8, -8), (8, -8), (8, 8), (-8, 8)]\n")
        TEXT("    ]"));
    FPwModelDocument Document;
    TArray<FPwDiagnostic> Diagnostics;
    if (TestTrue(*FString::Printf(TEXT("parses: [%s]"), *JoinPwDiagnostics(Diagnostics)),
            FPwModelParser::Parse(Good, Document, Diagnostics))
        && TestEqual(TEXT("one op"), Document.Parts.Num() == 1 ? Document.Parts[0].Ops.Num() : 0, 1))
    {
        const FPwValue* Sections = Document.Parts[0].Ops[0].Params.Find(TEXT("sections"));
        if (TestNotNull(TEXT("sections read"), Sections))
        {
            TestEqual(TEXT("a nested list"), static_cast<int32>(Sections->Type), static_cast<int32>(EPwValueType::NestedList));
            TestEqual(TEXT("two sections"), Sections->Items.Num(), 2);
            if (Sections->Items.Num() == 2)
            {
                TestEqual(TEXT("each a tuple list"), static_cast<int32>(Sections->Items[1].Type),
                    static_cast<int32>(EPwValueType::TupleList));
                TestEqual(TEXT("four points"), Sections->Items[1].TupleList.Num(), 4);
            }
        }
    }

    // A flat point list where a section list is wanted, a list mixing lists and tuples, and a
    // 3D point inside a section.
    struct FCase { const TCHAR* Sections; const TCHAR* Code; };
    const FCase Cases[] = {
        { TEXT("[(0, 0), (1, 0), (1, 1)]"), PwSourceDiagnosticCodes::PWSRC_BAD_VALUE },
        { TEXT("[[(0, 0), (1, 0), (1, 1)], (2, 2)]"), nullptr },
        { TEXT("[[(0, 0, 0), (1, 0, 0), (1, 1, 0)], [(0, 0), (1, 0), (1, 1)]]"), PwSourceDiagnosticCodes::PWSRC_BAD_TUPLE_ARITY },
    };
    for (const FCase& Case : Cases)
    {
        FPwModelDocument Bad;
        TArray<FPwDiagnostic> BadDiagnostics;
        const bool bParsed = FPwModelParser::Parse(HubFeaturesTest_Part(*FString::Printf(
            TEXT("    loft path=[(0, 0, 0, 0, 0, 0), (50, 0, 0, 0, 0, 0)] sections=%s"), Case.Sections)), Bad, BadDiagnostics);
        TestFalse(*FString::Printf(TEXT("%s is refused"), Case.Sections), bParsed);
        if (Case.Code)
        {
            TestTrue(*FString::Printf(TEXT("%s as %s: [%s]"), Case.Sections, Case.Code, *JoinPwDiagnostics(BadDiagnostics)),
                HubFeaturesTest_Has(BadDiagnostics, Case.Code));
        }
    }

    // The flat forms are unchanged.
    FPwModelDocument Flat;
    TArray<FPwDiagnostic> FlatDiagnostics;
    TestTrue(TEXT("a point list still parses"), FPwModelParser::Parse(HubFeaturesTest_Part(
        TEXT("    extrude_polygon polygon=[(0, 0), (10, 0), (10, 10)] height=5")), Flat, FlatDiagnostics));
    return true;
}

// ============================================================================
// loft
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelHubLoftTest,
    "PinWright.Model.HubFeatures.LoftBuildsAClosedOutwardSolidEitherWinding",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelHubLoftTest::RunTest(const FString& Parameters)
{
    // A 20 x 20 square carried 90 along X: volume 36,000, whichever way the square is walked.
    const TCHAR* const Squares[] = {
        TEXT("[(-10, -10), (10, -10), (10, 10), (-10, 10)]"),
        TEXT("[(-10, 10), (10, 10), (10, -10), (-10, -10)]"),
    };
    for (const TCHAR* Square : Squares)
    {
        const FPwModelCompileResult Result = HubFeaturesTest_Validate(HubFeaturesTest_Part(*FString::Printf(
            TEXT("    loft path=[(0, 0, 0, 0, 0, 0), (30, 0, 0, 0, 0, 0), (90, 0, 0, 0, 0, 0)] sections=[%s, %s, %s]"),
            Square, Square, Square)));
        const FString Context = FString::Printf(TEXT("%s: %s"), Square, *HubFeaturesTest_Describe(Result));
        if (!TestTrue(*FString::Printf(TEXT("compiles. %s"), *Context), Result.bSuccess && Result.Parts.Num() == 1))
        {
            continue;
        }
        const FPwModelPartInfo& Part = Result.Parts[0];
        TestTrue(*FString::Printf(TEXT("closed. %s"), *Context), Part.bMeshIsClosed);
        TestEqual(*FString::Printf(TEXT("outward volume. %s"), *Context), Part.MeshSignedVolume, 36000.0, 1.0);
        TestTrue(*FString::Printf(TEXT("bounds. %s"), *Context),
            Part.MeshBounds.Min.Equals(FVector(0, -10, -10), 1e-3) && Part.MeshBounds.Max.Equals(FVector(90, 10, 10), 1e-3));
    }

    // A ring: eight frames round Z, each turned so its +X runs along the ring and its +Y points
    // at the centre. The section spans radius 90..110.
    FString Frames, Sections;
    for (int32 Index = 0; Index < 8; ++Index)
    {
        const double Angle = 45.0 * Index;
        const double Radians = FMath::DegreesToRadians(Angle);
        Frames += FString::Printf(TEXT("%s(%.6f, %.6f, 0, 0, 0, %.1f)"), Index ? TEXT(", ") : TEXT(""),
            100.0 * FMath::Cos(Radians), 100.0 * FMath::Sin(Radians), Angle + 90.0);
        Sections += FString::Printf(TEXT("%s%s"), Index ? TEXT(", ") : TEXT(""), Squares[0]);
    }
    const FPwModelCompileResult Ring = HubFeaturesTest_Validate(HubFeaturesTest_Part(*FString::Printf(
        TEXT("    loft closed_path=true path=[%s] sections=[%s]"), *Frames, *Sections)));
    if (TestTrue(*FString::Printf(TEXT("ring compiles. %s"), *HubFeaturesTest_Describe(Ring)), Ring.bSuccess && Ring.Parts.Num() == 1))
    {
        TestTrue(TEXT("ring closed"), Ring.Parts[0].bMeshIsClosed);
        TestTrue(TEXT("ring outward"), Ring.Parts[0].MeshSignedVolume > 0.0);
        TestEqual(TEXT("ring reaches radius 110"), Ring.Parts[0].MeshBounds.Max.X, 110.0, 1e-3);
        TestEqual(TEXT("ring is 20 tall"), Ring.Parts[0].MeshBounds.GetSize().Z, 20.0, 1e-3);
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelHubLoftRefusalTest,
    "PinWright.Model.HubFeatures.LoftRefusesSectionsThatDoNotMatchThePath",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelHubLoftRefusalTest::RunTest(const FString& Parameters)
{
    struct FCase { const TCHAR* Body; const TCHAR* Fragment; };
    const FCase Cases[] = {
        { TEXT("    loft path=[(0, 0, 0, 0, 0, 0), (50, 0, 0, 0, 0, 0)] sections=[[(0, 0), (1, 0), (1, 1)]]"),
          TEXT("one section per frame") },
        { TEXT("    loft path=[(0, 0, 0, 0, 0, 0), (50, 0, 0, 0, 0, 0)] sections=[[(0, 0), (1, 0), (1, 1)], [(0, 0), (1, 0), (1, 1), (0, 1)]]"),
          TEXT("same number of points") },
        { TEXT("    loft closed_path=true path=[(0, 0, 0, 0, 0, 0), (50, 0, 0, 0, 0, 0)] sections=[[(0, 0), (1, 0), (1, 1)], [(0, 0), (1, 0), (1, 1)]]"),
          TEXT("to close a ring") },
        { TEXT("    loft path=[(0, 0, 0, 0, 0, 0), (50, 0, 0, 0, 0, 0)] sections=[[(0, 0), (1, 1), (1, 0), (0, 1)], [(0, 0), (1, 0), (1, 1), (0, 1)]]"),
          TEXT("not a simple cross-section") },
    };
    for (const FCase& Case : Cases)
    {
        const FPwModelCompileResult Result = HubFeaturesTest_Validate(HubFeaturesTest_Part(Case.Body));
        TestFalse(*FString::Printf(TEXT("refused: %s"), Case.Fragment), Result.bSuccess);
        TestTrue(*FString::Printf(TEXT("as PWMODEL_OP_FAILED naming '%s'. %s"), Case.Fragment, *HubFeaturesTest_Describe(Result)),
            HubFeaturesTest_Has(Result.Diagnostics, PwModelDiagnosticCodes::PWMODEL_OP_FAILED, Case.Fragment));
    }
    return true;
}

// ============================================================================
// Per-op bevel
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelHubPerOpBevelTest,
    "PinWright.Model.HubFeatures.PerOpBevelChamfersOnlyItsOwnOp",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelHubPerOpBevelTest::RunTest(const FString& Parameters)
{
    const auto Triangles = [this](const TCHAR* Body, FBox* OutBounds = nullptr)
    {
        const FPwModelCompileResult Result = HubFeaturesTest_Validate(HubFeaturesTest_Part(Body));
        if (!TestTrue(*FString::Printf(TEXT("compiles: %s. %s"), Body, *HubFeaturesTest_Describe(Result)),
                Result.bSuccess && Result.Parts.Num() == 1))
        {
            return -1;
        }
        if (OutBounds)
        {
            *OutBounds = Result.Parts[0].MeshBounds;
        }
        return Result.Parts[0].MeshTriangleCount;
    };

    const int32 Plain = Triangles(TEXT("    box size=(64, 32, 12)"));
    FBox Bounds(ForceInit);
    const int32 Bevelled = Triangles(TEXT("    box size=(64, 32, 12) bevel=1.2 bevel_segments=1"), &Bounds);
    const int32 Stud = Triangles(TEXT("    cylinder radius=4.8 height=2 segments=16 at=(0, 0, 7)"));
    const int32 Both = Triangles(TEXT("    box size=(64, 32, 12) bevel=1.2 bevel_segments=1\n    cylinder radius=4.8 height=2 segments=16 at=(0, 0, 7)"));

    TestTrue(*FString::Printf(TEXT("the bevel adds faces (%d -> %d)"), Plain, Bevelled), Bevelled > Plain);
    TestTrue(TEXT("and keeps the box's extent"),
        Bounds.Min.Equals(FVector(-32, -16, -6), 1e-3) && Bounds.Max.Equals(FVector(32, 16, 6), 1e-3));
    TestEqual(TEXT("a stud added afterwards is not bevelled"), Both, Bevelled + Stud);

    const FPwModelCompileResult Lonely = HubFeaturesTest_Validate(HubFeaturesTest_Part(TEXT("    box size=(10, 10, 10) bevel_segments=2")));
    TestTrue(*FString::Printf(TEXT("bevel_segments alone warns. %s"), *HubFeaturesTest_Describe(Lonely)),
        HubFeaturesTest_Has(Lonely.Diagnostics, PwModelDiagnosticCodes::PWMODEL_STAGE_WARNING, TEXT("bevel_segments")));
    return true;
}

// ============================================================================
// hexahedron
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelHubHexahedronTest,
    "PinWright.Model.HubFeatures.HexahedronTakesEightCornersEitherWindingAndRefusesAFold",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelHubHexahedronTest::RunTest(const FString& Parameters)
{
    // A 10 cube written both ways round, then a wedge whose top falls from 10 to 4 along X:
    // volume 10 * 10 * 7 = 700.
    struct FCase { const TCHAR* Corners; double Volume; double MaxZ; };
    const FCase Cases[] = {
        { TEXT("[(0, 0, 0), (10, 0, 0), (10, 10, 0), (0, 10, 0), (0, 0, 10), (10, 0, 10), (10, 10, 10), (0, 10, 10)]"), 1000.0, 10.0 },
        { TEXT("[(0, 0, 0), (0, 10, 0), (10, 10, 0), (10, 0, 0), (0, 0, 10), (0, 10, 10), (10, 10, 10), (10, 0, 10)]"), 1000.0, 10.0 },
        { TEXT("[(0, 0, 0), (10, 0, 0), (10, 10, 0), (0, 10, 0), (0, 0, 10), (10, 0, 4), (10, 10, 4), (0, 10, 10)]"), 700.0, 10.0 },
    };
    for (const FCase& Case : Cases)
    {
        const FPwModelCompileResult Result = HubFeaturesTest_Validate(HubFeaturesTest_Part(*FString::Printf(
            TEXT("    hexahedron corners=%s"), Case.Corners)));
        const FString Context = FString::Printf(TEXT("%s: %s"), Case.Corners, *HubFeaturesTest_Describe(Result));
        if (!TestTrue(*FString::Printf(TEXT("compiles. %s"), *Context), Result.bSuccess && Result.Parts.Num() == 1))
        {
            continue;
        }
        TestTrue(*FString::Printf(TEXT("closed. %s"), *Context), Result.Parts[0].bMeshIsClosed);
        TestEqual(*FString::Printf(TEXT("outward volume. %s"), *Context), Result.Parts[0].MeshSignedVolume, Case.Volume, 1e-3);
        TestEqual(*FString::Printf(TEXT("top. %s"), *Context), Result.Parts[0].MeshBounds.Max.Z, Case.MaxZ, 1e-6);
    }

    const FPwModelCompileResult Bevelled = HubFeaturesTest_Validate(HubFeaturesTest_Part(
        TEXT("    hexahedron bevel=0.6 corners=[(0, 0, 0), (10, 0, 0), (10, 10, 0), (0, 10, 0), (0, 0, 10), (10, 0, 4), (10, 10, 4), (0, 10, 10)]")));
    TestTrue(*FString::Printf(TEXT("takes a per-op bevel. %s"), *HubFeaturesTest_Describe(Bevelled)),
        Bevelled.bSuccess && Bevelled.Parts.Num() == 1 && Bevelled.Parts[0].MeshTriangleCount > 12);

    // Top corners 4 and 6 swapped: the top ring is no longer over the bottom one.
    const FPwModelCompileResult Folded = HubFeaturesTest_Validate(HubFeaturesTest_Part(
        TEXT("    hexahedron corners=[(0, 0, 0), (10, 0, 0), (10, 10, 0), (0, 10, 0), (10, 10, 10), (10, 0, 10), (0, 0, 10), (0, 10, 10)]")));
    TestTrue(*FString::Printf(TEXT("a fold is refused. %s"), *HubFeaturesTest_Describe(Folded)),
        !Folded.bSuccess && HubFeaturesTest_Has(Folded.Diagnostics, PwModelDiagnosticCodes::PWMODEL_OP_FAILED, TEXT("folds over")));

    const FPwModelCompileResult Seven = HubFeaturesTest_Validate(HubFeaturesTest_Part(
        TEXT("    hexahedron corners=[(0, 0, 0), (10, 0, 0), (10, 10, 0), (0, 10, 0), (0, 0, 10), (10, 0, 10), (10, 10, 10)]")));
    TestTrue(*FString::Printf(TEXT("seven corners are refused. %s"), *HubFeaturesTest_Describe(Seven)),
        !Seven.bSuccess && HubFeaturesTest_Has(Seven.Diagnostics, PwModelDiagnosticCodes::PWMODEL_OP_FAILED, TEXT("exactly 8")));
    return true;
}

// ============================================================================
// Region edits and the colour ramp
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelHubRegionTest,
    "PinWright.Model.HubFeatures.SetMaterialAndDeleteFacesSelectByRegion",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelHubRegionTest::RunTest(const FString& Parameters)
{
    PwModelShapeOps::FRegion Up;
    Up.bHasDirection = true;
    Up.Direction = FVector::UpVector;

    UDynamicMesh* Painted = HubFeaturesTest_Box(100.0);
    TestTrue(TEXT("set_material succeeds"), PwModelShapeOps::SetMaterialInRegion(Painted, Up, 3).bSuccess);
    int32 OnThree = 0;
    Painted->ProcessMesh([&OnThree](const UE::Geometry::FDynamicMesh3& Mesh)
    {
        const UE::Geometry::FDynamicMeshMaterialAttribute* Ids = Mesh.Attributes() ? Mesh.Attributes()->GetMaterialID() : nullptr;
        for (const int32 TriangleID : Mesh.TriangleIndicesItr())
        {
            OnThree += (Ids && Ids->GetValue(TriangleID) == 3) ? 1 : 0;
        }
    });
    TestEqual(TEXT("the two top triangles moved"), OnThree, 2);

    PwModelShapeOps::FRegion Box;
    Box.bHasBox = true;
    Box.Box = FBox(FVector(-60, -60, 40), FVector(60, 60, 60));
    UDynamicMesh* Culled = HubFeaturesTest_Box(100.0);
    TestTrue(TEXT("delete_faces succeeds"), PwModelShapeOps::DeleteFacesInRegion(Culled, Box).bSuccess);
    TestEqual(TEXT("the top face is gone"), Culled->GetTriangleCount(), 10);

    // Through the compiler: the slot appears, an unset region is refused, an empty one warns.
    const FPwModelCompileResult Slots = HubFeaturesTest_Validate(HubFeaturesTest_Part(
        TEXT("    box size=(100, 100, 100) material=\"Body\"\n    set_material face_direction=(0, 0, 1) material=\"Top\"")));
    TestTrue(*FString::Printf(TEXT("set_material compiles. %s"), *HubFeaturesTest_Describe(Slots)), Slots.bSuccess);
    TestTrue(TEXT("both slots"), Slots.MaterialSlotList.ContainsByPredicate([](const FPwModelSlotReport& S) { return S.Name == TEXT("Top"); })
        && Slots.MaterialSlotList.ContainsByPredicate([](const FPwModelSlotReport& S) { return S.Name == TEXT("Body"); }));

    const FPwModelCompileResult Unset = HubFeaturesTest_Validate(HubFeaturesTest_Part(
        TEXT("    box size=(100, 100, 100)\n    set_material material=\"Top\"")));
    TestTrue(*FString::Printf(TEXT("an unset region is refused. %s"), *HubFeaturesTest_Describe(Unset)),
        HubFeaturesTest_Has(Unset.Diagnostics, PwModelDiagnosticCodes::PWMODEL_OP_FAILED, TEXT("needs a region")));

    const FPwModelCompileResult Empty = HubFeaturesTest_Validate(HubFeaturesTest_Part(
        TEXT("    box size=(100, 100, 100)\n    set_material filter_box_min=(500, 500, 500) filter_box_max=(600, 600, 600) material=\"Top\"")));
    TestTrue(*FString::Printf(TEXT("an empty region warns. %s"), *HubFeaturesTest_Describe(Empty)),
        HubFeaturesTest_Has(Empty.Diagnostics, PwModelDiagnosticCodes::PWMODEL_STAGE_WARNING, TEXT("matched no triangle")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelHubColorRampTest,
    "PinWright.Model.HubFeatures.VertexColorRampLerpsAlongTheAxis",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelHubColorRampTest::RunTest(const FString& Parameters)
{
    // Box z -50..50, ramp white at z -50 to black at z 50, red channel only: the bottom keeps
    // red 1, the top gets red 0, and green stays white everywhere.
    UDynamicMesh* Mesh = HubFeaturesTest_Box(100.0);
    TestTrue(TEXT("ramp succeeds"), PwModelShapeOps::VertexColorRamp(Mesh, 2, -50.0, 50.0,
        FLinearColor::White, FLinearColor::Black, GeometryOps::EColorChannels::R).bSuccess);
    int32 Checked = 0, Wrong = 0;
    Mesh->ProcessMesh([&](const UE::Geometry::FDynamicMesh3& Edit)
    {
        const UE::Geometry::FDynamicMeshColorOverlay* Colors = Edit.Attributes() ? Edit.Attributes()->PrimaryColors() : nullptr;
        if (!Colors)
        {
            return;
        }
        for (const int32 TriangleID : Edit.TriangleIndicesItr())
        {
            const UE::Geometry::FIndex3i Vertices = Edit.GetTriangle(TriangleID);
            const UE::Geometry::FIndex3i Elements = Colors->GetTriangle(TriangleID);
            for (int32 Corner = 0; Corner < 3; ++Corner)
            {
                const double Z = Edit.GetVertex(Vertices[Corner]).Z;
                const FVector4f Color = Colors->GetElement(Elements[Corner]);
                const double ExpectedRed = 1.0 - (Z + 50.0) / 100.0;
                Wrong += (FMath::Abs(Color.X - ExpectedRed) > 1e-3 || FMath::Abs(Color.Y - 1.0f) > 1e-3) ? 1 : 0;
                ++Checked;
            }
        }
    });
    TestEqual(TEXT("every corner coloured"), Checked, 36);
    TestEqual(TEXT("no corner off the ramp"), Wrong, 0);

    const FPwModelCompileResult Flat = HubFeaturesTest_Validate(HubFeaturesTest_Part(
        TEXT("    box size=(10, 10, 10)\n    vertex_color_ramp start=3 end=3")));
    TestTrue(*FString::Printf(TEXT("start == end is refused. %s"), *HubFeaturesTest_Describe(Flat)),
        !Flat.bSuccess && HubFeaturesTest_Has(Flat.Diagnostics, PwModelDiagnosticCodes::PWMODEL_OP_FAILED));
    const FPwModelCompileResult Good = HubFeaturesTest_Validate(HubFeaturesTest_Part(
        TEXT("    box size=(10, 10, 10)\n    vertex_color_ramp axis=x start=-5 end=5 end_color=(0.2, 0.4, 0.1, 1) channels=\"rgb\"")));
    TestTrue(*FString::Printf(TEXT("compiles. %s"), *HubFeaturesTest_Describe(Good)), Good.bSuccess);
    return true;
}

// ============================================================================
// Collision limits
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelHubCollisionLimitsTest,
    "PinWright.Model.HubFeatures.CollisionLimitsRefuseThinAndTooManyElements",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelHubCollisionLimitsTest::RunTest(const FString& Parameters)
{
    const auto Doc = [](const TCHAR* Collision)
    {
        return FString::Printf(TEXT("pwmodel 0\npart p {\n    box size=(100, 100, 10)\n}\ncollision {\n%s\n}\n"), Collision);
    };
    struct FCase { const TCHAR* Collision; bool bOk; };
    const FCase Cases[] = {
        { TEXT("    box size=(100, 100, 1)"), true },                                         // no limits: opt-in
        { TEXT("    limits\n    box size=(100, 100, 1)"), false },                            // 1 cm < 2 cm
        { TEXT("    limits min_thickness=0.5\n    box size=(100, 100, 1)"), true },
        { TEXT("    limits\n    sphere radius=0.8"), false },                                  // 1.6 cm across
        { TEXT("    limits max_elements=1\n    box size=(10, 10, 10)\n    box size=(10, 10, 10) at=(20, 0, 0)"), false },
        { TEXT("    limits\n    box size=(100, 100, 10)"), true },
    };
    for (const FCase& Case : Cases)
    {
        const FPwModelCompileResult Result = HubFeaturesTest_Validate(Doc(Case.Collision));
        const FString Context = FString::Printf(TEXT("[%s]: %s"), Case.Collision, *HubFeaturesTest_Describe(Result));
        TestEqual(*FString::Printf(TEXT("outcome. %s"), *Context), Result.bSuccess, Case.bOk);
        if (!Case.bOk)
        {
            TestTrue(*FString::Printf(TEXT("as PWMODEL_COLLISION_LIMIT. %s"), *Context),
                HubFeaturesTest_Has(Result.Diagnostics, PwModelDiagnosticCodes::PWMODEL_COLLISION_LIMIT));
        }
    }

    const FPwModelCompileResult Two = HubFeaturesTest_Validate(Doc(TEXT("    limits\n    limits\n    box size=(10, 10, 10)")));
    TestTrue(*FString::Printf(TEXT("two limits are a conflict. %s"), *HubFeaturesTest_Describe(Two)),
        !Two.bSuccess && HubFeaturesTest_Has(Two.Diagnostics, PwModelDiagnosticCodes::PWMODEL_COLLISION_CONFLICT));
    return true;
}

// ============================================================================
// Reference distance
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelHubReferenceTest,
    "PinWright.Model.HubFeatures.ReferenceDistanceMeasuresBothDirections",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelHubReferenceTest::RunTest(const FString& Parameters)
{
    const FString Doc = TEXT("pwmodel 0\npart base {\n    box size=(100, 100, 100)\n}\n");

    FPwModelCompileOptions Options;
    FPwModelCompileOptions::FReferenceRequest OnSurface;
    OnSurface.Points = { FVector(50, 0, 0), FVector(0, 0, 50), FVector(10, 20, -50) };
    Options.References.Add(OnSurface);
    FPwModelCompileOptions::FReferenceRequest Off;
    Off.Part = TEXT("base");
    Off.Points = { FVector(60, 0, 0) };
    Options.References.Add(Off);
    FPwModelCompileOptions::FReferenceRequest Shifted;
    Shifted.Mesh = MakeShared<UE::Geometry::FDynamicMesh3>(HubFeaturesTest_Box(100.0, FVector(2, 0, 0))->GetMeshRef());
    Shifted.Samples = 500;
    Options.References.Add(Shifted);
    FPwModelCompileOptions::FReferenceRequest Unknown;
    Unknown.Part = TEXT("nope");
    Unknown.Points = { FVector::ZeroVector };
    Options.References.Add(Unknown);

    const FPwModelCompileResult Result = HubFeaturesTest_Validate(Doc, Options);
    if (!TestTrue(*FString::Printf(TEXT("compiles. %s"), *HubFeaturesTest_Describe(Result)), Result.bSuccess)
        || !TestEqual(TEXT("three answers; the unknown part is skipped"), Result.References.Num(), 3))
    {
        return true;
    }
    TestTrue(TEXT("unknown part warns"), HubFeaturesTest_Has(Result.Diagnostics, PwModelDiagnosticCodes::PWMODEL_UNKNOWN_QUERY_PART));
    TestEqual(TEXT("points on the surface"), Result.References[0].MaxDistance, 0.0, 1e-6);
    TestEqual(TEXT("none outside"), Result.References[0].Outside, 0);
    TestEqual(TEXT("10 off"), Result.References[1].MaxDistance, 10.0, 1e-6);
    TestEqual(TEXT("one outside"), Result.References[1].Outside, 1);
    TestTrue(TEXT("worst point named"), Result.References[1].Worst.Equals(FVector(60, 0, 0)));
    TestEqual(TEXT("reference to model: 2"), Result.References[2].ReferenceToModelMax, 2.0, 1e-3);
    TestEqual(TEXT("model to reference: 2"), Result.References[2].ModelToReferenceMax, 2.0, 1e-3);
    return true;
}

// ============================================================================
// The RPC halves: reference on model.validate, model.intersect, model.clearance
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelHubSceneHandlerTest,
    "PinWright.Model.HubFeatures.SceneVerbsAnswerAcrossFiles",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelHubSceneHandlerTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::ProjectSavedDir() / TEXT("PinWrightTests") / TEXT("ModelScene")
        / FGuid::NewGuid().ToString(EGuidFormats::Digits);
    ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*Dir, false, true); };

    // ground: z 0..100 over x,y -50..50. post: flush on top of it, x,y -10..10, z 100..120.
    // peg: pushed into ground's +x side (x 40..60, z 30..50).
    const TPair<const TCHAR*, const TCHAR*> Files[] = {
        { TEXT("ground"), TEXT("pwmodel 0\npart slab {\n    box size=(100, 100, 100) at=(0, 0, 50)\n}\n") },
        { TEXT("post"), TEXT("pwmodel 0\npart stem {\n    box size=(20, 20, 20) at=(0, 0, 110)\n}\n") },
        { TEXT("peg"), TEXT("pwmodel 0\npart pin {\n    box size=(20, 20, 20) at=(50, 0, 40)\n}\n") },
    };
    TArray<TSharedPtr<FJsonValue>> Paths;
    for (const TPair<const TCHAR*, const TCHAR*>& File : Files)
    {
        const FString Path = Dir / (FString(File.Key) + TEXT(".pwmodel"));
        if (!TestTrue(TEXT("fixture written"), FFileHelper::SaveStringToFile(FString(File.Value), *Path)))
        {
            return true;
        }
        Paths.Add(MakeShared<FJsonValueString>(Path));
    }
    const FString Obj = Dir / TEXT("plane.obj");
    FFileHelper::SaveStringToFile(FString(TEXT("v 52 -10 -10\nv 52 10 -10\nv 52 10 10\nv 52 -10 10\nf 1 2 3 4\n")), *Obj);

    FRpcDispatcher Dispatcher;
    DispatcherTestHelpers::FSinkPtr Sink;
    DispatcherTestHelpers::MakeDispatcher(Sink, Dispatcher);
    const auto Call = [&](const TCHAR* Method, const TSharedPtr<FJsonObject>& Payload, TSharedPtr<FJsonObject>& Result)
    {
        bool bSuccess = false;
        FString ErrorCode;
        DispatcherTestHelpers::Dispatch(Dispatcher, Sink, Method, TEXT("t-scene"), Payload, bSuccess, Result, ErrorCode);
        return TestTrue(*FString::Printf(TEXT("%s succeeds (%s: %s)"), Method, *ErrorCode, *Sink->Message), bSuccess)
            && Result.IsValid();
    };
    const auto Pair = [](const TCHAR* A, const TCHAR* B)
    {
        TArray<TSharedPtr<FJsonValue>> Names;
        Names.Add(MakeShared<FJsonValueString>(A));
        Names.Add(MakeShared<FJsonValueString>(B));
        return MakeShared<FJsonValueArray>(Names);
    };
    const auto Point = [](double X, double Y, double Z)
    {
        TArray<TSharedPtr<FJsonValue>> XYZ;
        XYZ.Add(MakeShared<FJsonValueNumber>(X));
        XYZ.Add(MakeShared<FJsonValueNumber>(Y));
        XYZ.Add(MakeShared<FJsonValueNumber>(Z));
        return MakeShared<FJsonValueArray>(XYZ);
    };
    TSharedPtr<FJsonObject> Result;

    // reference on model.validate: an OBJ plane 2 beyond a 100 box's +x face.
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("text"), TEXT("pwmodel 0\npart base {\n    box size=(100, 100, 100)\n}\n"));
        TSharedPtr<FJsonObject> Reference = MakeShared<FJsonObject>();
        Reference->SetStringField(TEXT("obj"), Obj);
        Reference->SetNumberField(TEXT("tolerance"), 1.0);
        Payload->SetObjectField(TEXT("reference"), Reference);
        if (Call(TEXT("model.validate"), Payload, Result))
        {
            const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
            if (TestTrue(TEXT("one reference row"), Result->TryGetArrayField(TEXT("reference"), Rows) && Rows->Num() == 1))
            {
                const TSharedPtr<FJsonObject> Row = (*Rows)[0]->AsObject();
                TestEqual(TEXT("reference to model is 2"), Row->GetNumberField(TEXT("referenceToModelMax")), 2.0, 1e-3);
                TestFalse(TEXT("outside the 1 tolerance"), Row->GetBoolField(TEXT("withinTolerance")));
            }
        }
    }

    // model.intersect: peg crosses ground; post sits flush on it.
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetArrayField(TEXT("files"), Paths);
        if (Call(TEXT("model.intersect"), Payload, Result))
        {
            const TArray<TSharedPtr<FJsonValue>>& Hits = Result->GetArrayField(TEXT("intersections"));
            if (TestEqual(TEXT("one intersection"), Hits.Num(), 1))
            {
                const TSharedPtr<FJsonObject> Hit = Hits[0]->AsObject();
                const FString Names = Hit->GetStringField(TEXT("a")) + TEXT("|") + Hit->GetStringField(TEXT("b"));
                TestTrue(*FString::Printf(TEXT("ground and peg (%s)"), *Names),
                    Names.Contains(TEXT("ground:slab")) && Names.Contains(TEXT("peg:pin")));
            }
            TestEqual(TEXT("post touches flush"), Result->GetArrayField(TEXT("touching")).Num(), 1);
            TestFalse(TEXT("not clean"), Result->GetBoolField(TEXT("clean")));
        }
        TArray<TSharedPtr<FJsonValue>> Exempt;
        Exempt.Add(Pair(TEXT("ground"), TEXT("pin")));
        Payload->SetArrayField(TEXT("exempt"), Exempt);
        if (Call(TEXT("model.intersect"), Payload, Result))
        {
            TestEqual(TEXT("exempted"), static_cast<int32>(Result->GetNumberField(TEXT("exempted"))), 1);
            TestTrue(TEXT("clean once exempt"), Result->GetBoolField(TEXT("clean")));
        }
    }

    // model.clearance: post to peg, and two lanes over ground.
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetArrayField(TEXT("files"), Paths);
        TArray<TSharedPtr<FJsonValue>> Pairs;
        Pairs.Add(Pair(TEXT("post"), TEXT("peg:pin")));
        Payload->SetArrayField(TEXT("pairs"), Pairs);

        const auto Lane = [&Point](double X)
        {
            TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
            TArray<TSharedPtr<FJsonValue>> Points;
            Points.Add(Point(X, -40, 100));
            Points.Add(Point(X, 0, 100));
            Points.Add(Point(X, 40, 100));
            Out->SetArrayField(TEXT("points"), Points);
            Out->SetNumberField(TEXT("halfWidth"), 5);
            Out->SetNumberField(TEXT("free"), 29);
            TArray<TSharedPtr<FJsonValue>> Ride;
            Ride.Add(MakeShared<FJsonValueString>(TEXT("ground")));
            Out->SetArrayField(TEXT("ride"), Ride);
            return MakeShared<FJsonValueObject>(Out);
        };
        TArray<TSharedPtr<FJsonValue>> Lanes;
        Lanes.Add(Lane(-30));   // clear of the post
        Lanes.Add(Lane(0));     // runs over the post
        Payload->SetArrayField(TEXT("lanes"), Lanes);
        if (Call(TEXT("model.clearance"), Payload, Result))
        {
            const TArray<TSharedPtr<FJsonValue>>& Rows = Result->GetArrayField(TEXT("pairs"));
            // post x -10..10 z 100..120; peg x 40..60 z 30..50: nearest corners (10, 100) / (40, 50).
            if (TestEqual(TEXT("one pair row"), Rows.Num(), 1))
            {
                TestEqual(TEXT("post to peg"), Rows[0]->AsObject()->GetNumberField(TEXT("distance")),
                    FMath::Sqrt(30.0 * 30.0 + 50.0 * 50.0), 1e-3);
            }
            const TArray<TSharedPtr<FJsonValue>>& LaneRows = Result->GetArrayField(TEXT("lanes"));
            if (TestEqual(TEXT("two lane rows"), LaneRows.Num(), 2))
            {
                TestEqual(TEXT("the clear lane"), static_cast<int32>(LaneRows[0]->AsObject()->GetNumberField(TEXT("blockedCount"))), 0);
                TestTrue(TEXT("the lane over the post is blocked"), LaneRows[1]->AsObject()->GetNumberField(TEXT("blockedCount")) > 0);
            }
            TestFalse(TEXT("lanes not all clear"), Result->GetBoolField(TEXT("lanesClear")));
        }
    }
    return true;
}

// ============================================================================
// The hub examples
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelHubExamplesTest,
    "PinWright.Model.HubFeatures.HubExamplesCompileClosed",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelHubExamplesTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::ProjectPluginsDir() / TEXT("PinWright") / TEXT("Examples") / TEXT("pwmodel") / TEXT("hub");
    TArray<FString> Names;
    IFileManager::Get().FindFiles(Names, *(Dir / TEXT("*.pwmodel")), true, false);
    if (!TestTrue(*FString::Printf(TEXT("examples found under %s"), *Dir), Names.Num() >= 3))
    {
        return true;
    }
    for (const FString& Name : Names)
    {
        FString Source;
        if (!TestTrue(*FString::Printf(TEXT("%s read"), *Name), FFileHelper::LoadFileToString(Source, *(Dir / Name))))
        {
            continue;
        }
        const FPwModelCompileResult Result = HubFeaturesTest_Validate(Source);
        const FString Context = FString::Printf(TEXT("%s: %s"), *Name, *HubFeaturesTest_Describe(Result));
        if (!TestTrue(*FString::Printf(TEXT("compiles. %s"), *Context), Result.bSuccess))
        {
            continue;
        }
        for (const FPwModelPartInfo& Part : Result.Parts)
        {
            TestTrue(*FString::Printf(TEXT("%s part %s closed and outward (volume %.1f)"), *Name, *Part.PartName,
                Part.MeshSignedVolume), Part.bMeshIsClosed && Part.MeshSignedVolume > 0.0);
        }
    }
    return true;
}
