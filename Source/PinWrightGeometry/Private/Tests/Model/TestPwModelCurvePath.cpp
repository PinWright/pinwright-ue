// Copyright (c) 2026 Alexander Penkin. MIT License.

// `curve=` and `spacing=` on the path-driven ops (docs/pwmodel-format.md, "Curves and spaced
// placement").
//
// What each test would let through if it were reverted:
//  - ArcSamplesStayWithinTheChordOfTheCircle: a sampler that undersamples (a squarish fence, the
//    defect that asked for the feature) or that faces its frames off the tangent (a sheared tube).
//  - ClosedCircleSweepIsOneWatertightRingWithWorldV: a closed curve handed to sweep with its first
//    frame repeated or its seam unwelded, or a ring whose V stops short of the circumference.
//  - SpacingPlacesCopiesAtArcLengthStations: copies counted per frame instead of per station, a
//    remainder in the wrong place, or copies placed on the sampled chords instead of the arc.
//  - PathFrameDocumentsAreUnchanged: the `path=` branches no longer passing frames as written.
//  - RefusalsNameTheCause: any of the conflicts accepted and one half silently discarded.
#include "Misc/AutomationTest.h"

#include "Handlers/Geometry/GeometryOps_Advanced.h"
#include "Handlers/Geometry/GeometryOps_Boolean.h"
#include "Model/PwModelCompiler.h"
#include "Model/PwModelCurve.h"
#include "Model/PwModelDiagnostic.h"

#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "Selections/MeshConnectedComponents.h"
#include "UDynamicMesh.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
// Uniquely prefixed: this module builds with bUseUnity = true.

// A circle of radius R about the origin: a closed square of side 2R rounded by R at every corner.
TArray<FVector4> CurvePathTest_Circle(double R)
{
    return { FVector4(-R, -R, 0, R), FVector4(R, -R, 0, R), FVector4(R, R, 0, R), FVector4(-R, R, 0, R) };
}

FString CurvePathTest_CircleText(double R)
{
    return FString::Printf(TEXT("[(%g, %g, 0, %g), (%g, %g, 0, %g), (%g, %g, 0, %g), (%g, %g, 0, %g)]"),
        -R, -R, R, R, -R, R, R, R, R, -R, R, R);
}

// The quarter circle of radius 1000 from (1000, 0) to (0, 1000), centred on the origin.
const TCHAR* const CurvePathTest_Quarter = TEXT("[(1000, 0, 0, 0), (1000, 1000, 0, 1000), (0, 1000, 0, 0)]");

FPwModelCompileResult CurvePathTest_Validate(const FString& Source, bool bKeepMesh = false)
{
    FPwModelCompileOptions Options;
    Options.bValidateOnly = true;
    Options.bSave = false;
    Options.bKeepMesh = bKeepMesh;
    return FPwModelCompiler::Compile(Source, Options);
}

FString CurvePathTest_Describe(const FPwModelCompileResult& Result)
{
    return FString::Printf(TEXT("success=%d tris=%d diagnostics=[%s]"),
        Result.bSuccess ? 1 : 0, Result.MeshTriangleCount, *JoinPwDiagnostics(Result.Diagnostics));
}

bool CurvePathTest_Refused(const FPwModelCompileResult& Result, const TCHAR* Fragment)
{
    for (const FPwDiagnostic& Diagnostic : Result.Diagnostics)
    {
        if (Diagnostic.Code == PwModelDiagnosticCodes::PWMODEL_OP_FAILED && Diagnostic.Message.Contains(Fragment))
        {
            return true;
        }
    }
    return false;
}

// A 4 uu box arrayed along the quarter circle; `Extra` carries the spacing parameters.
FString CurvePathTest_ArrayDoc(const FString& Curve, const TCHAR* Extra)
{
    return FString::Printf(TEXT("pwmodel 0\npart posts {\n    box size=(4, 4, 4)\n    array_along_path curve=%s %s\n}\n"),
        *Curve, Extra);
}

// Triangle centroids, sorted: equal for two meshes with the same triangles whatever their vertex
// numbering or welding.
TArray<FVector> CurvePathTest_Centroids(const UE::Geometry::FDynamicMesh3& Mesh)
{
    TArray<FVector> Out;
    for (const int32 Tid : Mesh.TriangleIndicesItr())
    {
        FVector A, B, C;
        Mesh.GetTriVertices(Tid, A, B, C);
        Out.Add((A + B + C) / 3.0);
    }
    Out.Sort([](const FVector& L, const FVector& R)
    {
        return L.X != R.X ? L.X < R.X : (L.Y != R.Y ? L.Y < R.Y : L.Z < R.Z);
    });
    return Out;
}
}

// ============================================================================
// Sampling: every chord within `chord` of the arc, frames on the tangent
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelCurveArcSamplingTest,
    "PinWright.Model.CurvePath.ArcSamplesStayWithinTheChordOfTheCircle",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelCurveArcSamplingTest::RunTest(const FString& Parameters)
{
    constexpr double R = 500.0;
    PwModelCurve::FCurve Circle;
    FString Error;
    if (!TestTrue(*FString::Printf(TEXT("the rounded square builds: %s"), *Error),
            PwModelCurve::BuildFromPoints(CurvePathTest_Circle(R), /*bClosed=*/true, Circle, Error)))
    {
        return false;
    }
    TestEqual(TEXT("its length is the circumference"), Circle.Length(), 2.0 * UE_DOUBLE_PI * R, 1e-6);

    for (const double Chord : { 0.5, 2.0, 10.0 })
    {
        const TArray<FTransform> Frames = Circle.Sample(Chord, /*MaxAngleDegrees=*/90.0);
        // The fewest spans whose sagitta stays within the chord, per quarter arc.
        const int32 PerQuarter = FMath::CeilToInt32((UE_DOUBLE_PI / 2.0) / (2.0 * FMath::Acos(1.0 - Chord / R)) - 1e-9);
        TestEqual(*FString::Printf(TEXT("chord %g: the minimal frame count"), Chord), Frames.Num(), 4 * PerQuarter);

        double WorstOnCircle = 0.0, WorstSagitta = 0.0, WorstTangent = 0.0, WorstRoll = 0.0;
        for (int32 Index = 0; Index < Frames.Num(); ++Index)
        {
            const FVector P = Frames[Index].GetLocation();
            const FVector Next = Frames[(Index + 1) % Frames.Num()].GetLocation();
            WorstOnCircle = FMath::Max(WorstOnCircle, FMath::Abs(P.Size() - R));
            WorstSagitta = FMath::Max(WorstSagitta, R - ((P + Next) * 0.5).Size());
            // +X is the tangent (perpendicular to the radius, CCW), +Y stays horizontal.
            const FVector X = Frames[Index].GetRotation().GetAxisX();
            WorstTangent = FMath::Max(WorstTangent, (X - FVector(-P.Y, P.X, 0).GetSafeNormal()).Size());
            WorstRoll = FMath::Max(WorstRoll, FMath::Abs(Frames[Index].GetRotation().GetAxisY().Z));
        }
        TestTrue(*FString::Printf(TEXT("chord %g: every sample lies on the circle (worst %g)"), Chord, WorstOnCircle),
            WorstOnCircle < 1e-6);
        TestTrue(*FString::Printf(TEXT("chord %g: no span strays further than the chord (worst %g)"), Chord, WorstSagitta),
            WorstSagitta <= Chord + 1e-9);
        TestTrue(*FString::Printf(TEXT("chord %g: frames face along the tangent (worst %g)"), Chord, WorstTangent),
            WorstTangent < 1e-6);
        TestTrue(*FString::Printf(TEXT("chord %g: frames keep +Y horizontal (worst %g)"), Chord, WorstRoll),
            WorstRoll < 1e-6);
    }

    // max_angle bounds the step when the chord would allow a coarser one.
    TestEqual(TEXT("max_angle 10 on a loose chord: 9 spans per quarter"), Circle.Sample(1000.0, 10.0).Num(), 36);

    // An open L: two runs and one rounded corner. Length = both runs minus the corner's trim,
    // plus the arc; the open curve ends on its end point.
    PwModelCurve::FCurve L;
    if (TestTrue(TEXT("the rounded L builds"), PwModelCurve::BuildFromPoints(
            { FVector4(0, 0, 0, 0), FVector4(1000, 0, 0, 200), FVector4(1000, 1000, 0, 0) }, false, L, Error)))
    {
        TestEqual(TEXT("L length: 2 x (1000 - 200) + 200 pi / 2"), L.Length(), 1600.0 + 100.0 * UE_DOUBLE_PI, 1e-6);
        const TArray<FTransform> Frames = L.Sample(0.5, 15.0);
        TestTrue(TEXT("L starts at its first point"), Frames[0].GetLocation().Equals(FVector(0, 0, 0), 1e-9));
        TestTrue(TEXT("L ends at its last point"), Frames.Last().GetLocation().Equals(FVector(1000, 1000, 0), 1e-9));
        TestTrue(TEXT("L's middle sits on the fillet, centred (800, 200)"),
            FMath::IsNearlyEqual((L.Evaluate(L.Length() * 0.5).GetLocation() - FVector(800, 200, 0)).Size(), 200.0, 1e-6));
    }
    return true;
}

// ============================================================================
// A closed circle swept from a curve: one watertight ring, V = circumference
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelCurveClosedSweepTest,
    "PinWright.Model.CurvePath.ClosedCircleSweepIsOneWatertightRingWithWorldV",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelCurveClosedSweepTest::RunTest(const FString& Parameters)
{
    constexpr double R = 500.0;
    constexpr double Chord = 0.5;
    const FString Source = FString::Printf(
        TEXT("pwmodel 0\npart coping {\n    procedural_mesh\n")
        TEXT("    sweep curve=%s closed=true uv_world=true chord=%g profile=[(10, -10), (10, 10), (-10, 10), (-10, -10)] material=\"Coping\"\n}\n"),
        *CurvePathTest_CircleText(R), Chord);
    const FPwModelCompileResult Result = CurvePathTest_Validate(Source, /*bKeepMesh=*/true);
    if (!TestTrue(*FString::Printf(TEXT("the ring compiles. %s"), *CurvePathTest_Describe(Result)),
            Result.bSuccess && Result.Mesh.IsValid()))
    {
        return false;
    }

    const int32 Spans = 4 * FMath::CeilToInt32((UE_DOUBLE_PI / 2.0) / (2.0 * FMath::Acos(1.0 - Chord / R)) - 1e-9);
    TestEqual(TEXT("one connected component"), Result.MeshComponentCount, 1);
    TestEqual(TEXT("no boundary edges at the seam"), Result.MeshBoundaryEdges, 0);
    TestEqual(TEXT("4 sides x one span per sample x 2 triangles, no caps"), Result.MeshTriangleCount, 4 * Spans * 2);

    double MaxV = -1e30;
    const UE::Geometry::FDynamicMesh3& Mesh = *Result.Mesh;
    const UE::Geometry::FDynamicMeshUVOverlay* UVs = Mesh.HasAttributes() ? Mesh.Attributes()->GetUVLayer(0) : nullptr;
    if (!TestNotNull(TEXT("the ring carries UV channel 0"), UVs))
    {
        return false;
    }
    for (const int32 Tid : Mesh.TriangleIndicesItr())
    {
        const UE::Geometry::FIndex3i Elements = UVs->GetTriangle(Tid);
        for (int32 K = 0; K < 3; ++K)
        {
            MaxV = FMath::Max(MaxV, double(UVs->GetElement(Elements[K]).Y));
        }
    }
    // The sampled ring's perimeter falls short of the circle by at most 2 pi chord / 3 uu.
    const double Circumference = 2.0 * UE_DOUBLE_PI * R / 100.0;
    TestTrue(*FString::Printf(TEXT("uv_world V at the seam is the circumference in metres (%g vs %g)"), MaxV, Circumference),
        MaxV <= Circumference + 1e-4 && MaxV >= Circumference - 2.0 * UE_DOUBLE_PI * Chord / 100.0);
    return true;
}

// ============================================================================
// array_along_path spacing=: the count and the arc-length stations
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelCurveSpacingTest,
    "PinWright.Model.CurvePath.SpacingPlacesCopiesAtArcLengthStations",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelCurveSpacingTest::RunTest(const FString& Parameters)
{
    const FPwModelCompileResult Box = CurvePathTest_Validate(TEXT("pwmodel 0\npart posts {\n    box size=(4, 4, 4)\n}\n"));
    if (!TestTrue(TEXT("the lone box compiles"), Box.bSuccess && Box.MeshTriangleCount > 0))
    {
        return false;
    }
    const int32 PerBox = Box.MeshTriangleCount;

    // Quarter circle, R = 1000: length 500 pi = 1570.80.
    struct FCase { const TCHAR* Extra; int32 Copies; };
    const FCase Cases[] = {
        { TEXT("spacing=244"), 7 },                                 // 0 .. 1464, remainder at the end
        { TEXT("spacing=244 spacing_mode=center"), 7 },
        { TEXT("spacing=244 spacing_mode=fit"), 8 },                // 7 equal steps of 224.40, both ends
        { TEXT("spacing=244 spacing_mode=fit ends=false"), 6 },     // between the posts
        { TEXT("spacing=11.5 spacing_mode=center ends=false"), 137 }, // pickets: past the old 100 cap
    };
    for (const FCase& Case : Cases)
    {
        const FPwModelCompileResult Result = CurvePathTest_Validate(CurvePathTest_ArrayDoc(CurvePathTest_Quarter, Case.Extra));
        TestTrue(*FString::Printf(TEXT("'%s' compiles. %s"), Case.Extra, *CurvePathTest_Describe(Result)), Result.bSuccess);
        TestEqual(*FString::Printf(TEXT("'%s' places %d copies"), Case.Extra, Case.Copies),
            Result.MeshTriangleCount, Case.Copies * PerBox);
    }

    // A closed circle has no ends: fit divides 2000 pi into ceil(6283.19 / 244) = 26 equal steps.
    const FPwModelCompileResult Ring = CurvePathTest_Validate(
        CurvePathTest_ArrayDoc(CurvePathTest_CircleText(1000.0), TEXT("spacing=244 spacing_mode=fit closed=true")));
    TestEqual(*FString::Printf(TEXT("closed fit: 26 copies, none doubled at the seam. %s"), *CurvePathTest_Describe(Ring)),
        Ring.MeshTriangleCount, 26 * PerBox);

    // Where they land: copy k of spacing=244 sits on the ARC at angle 0.244 k rad, not on a chord.
    const FPwModelCompileResult Placed = CurvePathTest_Validate(
        CurvePathTest_ArrayDoc(CurvePathTest_Quarter, TEXT("spacing=244")), /*bKeepMesh=*/true);
    if (!TestTrue(TEXT("the placed array compiles"), Placed.bSuccess && Placed.Mesh.IsValid()))
    {
        return false;
    }
    UE::Geometry::FMeshConnectedComponents Components(Placed.Mesh.Get());
    Components.FindConnectedTriangles();
    TArray<FVector> Centres;
    for (int32 C = 0; C < Components.Num(); ++C)
    {
        FVector Sum = FVector::ZeroVector;
        for (const int32 Tid : Components[C].Indices)
        {
            const FVector Centroid = Placed.Mesh->GetTriCentroid(Tid);
            Sum += Centroid;
        }
        Centres.Add(Sum / FMath::Max(1, Components[C].Indices.Num()));
    }
    TestEqual(TEXT("seven separate copies"), Centres.Num(), 7);
    for (int32 K = 0; K < 7; ++K)
    {
        const double Angle = 244.0 * K / 1000.0;
        const FVector Expected(1000.0 * FMath::Cos(Angle), 1000.0 * FMath::Sin(Angle), 0.0);
        double Nearest = TNumericLimits<double>::Max();
        for (const FVector& Centre : Centres)
        {
            Nearest = FMath::Min(Nearest, FVector::Dist(Centre, Expected));
        }
        TestTrue(*FString::Printf(TEXT("copy %d sits at arc length %g (off by %g)"), K, 244.0 * K, Nearest), Nearest < 0.01);
    }

    // center splits the remainder: the first station is (1570.80 - 1464) / 2 along.
    TArray<double> Stations;
    FString Error;
    TestTrue(TEXT("center stations build"), PwModelCurve::SpacedStations(500.0 * UE_DOUBLE_PI, 244.0,
        PwModelCurve::ESpacingMode::Center, true, false, 4096, Stations, Error));
    if (TestEqual(TEXT("center: 7 stations"), Stations.Num(), 7))
    {
        TestEqual(TEXT("center: the remainder is split between the ends"), Stations[0], (500.0 * UE_DOUBLE_PI - 1464.0) * 0.5, 1e-9);
        TestEqual(TEXT("center: the last station mirrors the first"), 500.0 * UE_DOUBLE_PI - Stations.Last(), Stations[0], 1e-9);
    }
    return true;
}

// ============================================================================
// `path=` documents compile exactly as the ops build them from the frames as written
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelCurvePathUnchangedTest,
    "PinWright.Model.CurvePath.PathFrameDocumentsAreUnchanged",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelCurvePathUnchangedTest::RunTest(const FString& Parameters)
{
    const TArray<FTransform> Path = {
        FTransform(FRotator(0, 0, 0), FVector(0, 0, 0)),
        FTransform(FRotator(0, 45, 0), FVector(300, 0, 0)),
        FTransform(FRotator(0, 90, 0), FVector(300, 400, 0)) };
    const TArray<FTransform> Places = {
        FTransform(FRotator(0, 0, 0), FVector(0, 0, 0)),
        FTransform(FRotator(0, 30, 0), FVector(0, 0, 200)) };
    const TCHAR* const PathText = TEXT("[(0, 0, 0, 0, 0, 0), (300, 0, 0, 0, 0, 45), (300, 400, 0, 0, 0, 90)]");
    const TCHAR* const PlacesText = TEXT("[(0, 0, 0, 0, 0, 0), (0, 0, 200, 0, 0, 30)]");
    GeometryOps::FSweepProfile Profile;
    Profile.Vertices = { FVector2D(10.0, -10.0), FVector2D(10.0, 10.0), FVector2D(-10.0, 10.0), FVector2D(-10.0, -10.0) };
    const TCHAR* const ProfileText = TEXT("[(10, -10), (10, 10), (-10, 10), (-10, -10)]");

    for (const bool bSweep : { true, false })
    {
        // The document...
        const FString Source = FString::Printf(
            TEXT("pwmodel 0\npart rail {\n    procedural_mesh\n    %s profile=%s path=%s material=\"Rail\"\n    array_along_path path=%s\n}\n"),
            bSweep ? TEXT("sweep") : TEXT("extrude_along_spline"), ProfileText, PathText, PlacesText);
        const FPwModelCompileResult Result = CurvePathTest_Validate(Source, /*bKeepMesh=*/true);
        if (!TestTrue(*FString::Printf(TEXT("%s document compiles. %s"), bSweep ? TEXT("sweep") : TEXT("extrude"),
                *CurvePathTest_Describe(Result)), Result.bSuccess && Result.Mesh.IsValid()))
        {
            continue;
        }

        // ...against the ops run directly on the literal frames, which is all the path= branches did.
        TStrongObjectPtr<UDynamicMesh> Direct(NewObject<UDynamicMesh>(GetTransientPackage()));
        if (bSweep)
        {
            GeometryOps::FSweepParams Params;
            Params.Profile = Profile;
            GeometryOps::FSweepOutputs Out;
            GeometryOps::Sweep(Direct.Get(), Params, GeometryOps::FSweepPath{ Path, 0.0f, false }, Out);
        }
        else
        {
            GeometryOps::FExtrudeAlongSplineParams Params;
            Params.Profile = Profile;
            GeometryOps::ExtrudeAlongSpline(Direct.Get(), Params, Path);
        }
        GeometryOps::FArrayAlongPathParams ArrayParams;
        ArrayParams.Frames = Places;
        GeometryOps::ArrayAlongPath(Direct.Get(), ArrayParams);

        TArray<FVector> Expected;
        Direct->ProcessMesh([&Expected](const UE::Geometry::FDynamicMesh3& ReadMesh)
        {
            Expected = CurvePathTest_Centroids(ReadMesh);
        });
        const TArray<FVector> Actual = CurvePathTest_Centroids(*Result.Mesh);
        if (TestEqual(TEXT("same triangle count"), Actual.Num(), Expected.Num()))
        {
            double Worst = 0.0;
            for (int32 Index = 0; Index < Actual.Num(); ++Index)
            {
                Worst = FMath::Max(Worst, FVector::Dist(Actual[Index], Expected[Index]));
            }
            TestTrue(*FString::Printf(TEXT("same triangles (worst centroid offset %g)"), Worst), Worst < 1e-6);
        }
    }
    return true;
}

// ============================================================================
// Conflicts and impossible curves are refused, naming the cause
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelCurveRefusalsTest,
    "PinWright.Model.CurvePath.RefusalsNameTheCause",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelCurveRefusalsTest::RunTest(const FString& Parameters)
{
    struct FCase { const TCHAR* Op; const TCHAR* Fragment; };
    const FCase Cases[] = {
        { TEXT("sweep curve=[(0, 0, 0, 0), (100, 0, 0, 0)] path=[(0, 0, 0, 0, 0, 0), (100, 0, 0, 0, 0, 0)]"), TEXT("both describe the path") },
        { TEXT("sweep path=[(0, 0, 0, 0, 0, 0), (100, 0, 0, 0, 0, 0)] chord=2"), TEXT("sample a 'curve='") },
        { TEXT("array_along_path curve=[(0, 0, 0, 0), (100, 0, 0, 0)]"), TEXT("needs spacing=") },
        { TEXT("array_along_path path=[(0, 0, 0, 0, 0, 0)] ends=false"), TEXT("needs spacing=") },
        { TEXT("sweep curve=[(0, 0, 0, 0), (100, 0, 0, 200), (100, 100, 0, 0)]"), TEXT("reduce their radii") },
        { TEXT("sweep curve=[(0, 0, 0, 30), (100, 0, 0, 0)]"), TEXT("end of an open curve") },
        { TEXT("extrude_along_spline curve=[(0, 0, 0, 0), (0, 0, 0, 0)]"), TEXT("coincide") },
        { TEXT("array_along_path curve=[(0, 0, 0, 0), (100000, 0, 0, 0)] spacing=1"), TEXT("bounded at 4096") },
    };
    for (const FCase& Case : Cases)
    {
        const FPwModelCompileResult Result = CurvePathTest_Validate(FString::Printf(
            TEXT("pwmodel 0\npart p {\n    box size=(4, 4, 4)\n    %s\n}\n"), Case.Op));
        TestFalse(*FString::Printf(TEXT("'%s' is refused. %s"), Case.Op, *CurvePathTest_Describe(Result)), Result.bSuccess);
        TestTrue(*FString::Printf(TEXT("'%s' names '%s'. %s"), Case.Op, Case.Fragment, *CurvePathTest_Describe(Result)),
            CurvePathTest_Refused(Result, Case.Fragment));
    }
    return true;
}

// ============================================================================
// upright=true: copies and sweep sections keep world up on a climbing path
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelCurveUprightTest,
    "PinWright.Model.CurvePath.UprightKeepsPostsPlumbAndSectionsVertical",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelCurveUprightTest::RunTest(const FString& Parameters)
{
    // A straight run climbing 500 over 1000 (26.6 deg); posts 4 x 4 x 200 standing on their origin.
    const TCHAR* const Climb = TEXT("[(0, 0, 0, 0), (1000, 0, 500, 0)]");
    auto Posts = [Climb](const TCHAR* Extra)
    {
        return CurvePathTest_Validate(FString::Printf(
            TEXT("pwmodel 0\npart posts {\n    box size=(4, 4, 200) at=(0, 0, 100)\n    array_along_path curve=%s spacing=500 spacing_mode=fit %s\n}\n"),
            Climb, Extra), /*bKeepMesh=*/true);
    };
    // The widest copy along X: 4 when plumb, 4 cos a + 200 sin a = 93 when it pitches with the grade.
    auto WidestX = [](const FPwModelCompileResult& Result)
    {
        UE::Geometry::FMeshConnectedComponents Components(Result.Mesh.Get());
        Components.FindConnectedTriangles();
        double Widest = 0.0;
        for (int32 C = 0; C < Components.Num(); ++C)
        {
            double X0 = TNumericLimits<double>::Max(), X1 = -TNumericLimits<double>::Max();
            for (const int32 Tid : Components[C].Indices)
            {
                FVector A, B, D;
                Result.Mesh->GetTriVertices(Tid, A, B, D);
                X0 = FMath::Min3(X0, A.X, FMath::Min(B.X, D.X));
                X1 = FMath::Max3(X1, A.X, FMath::Max(B.X, D.X));
            }
            Widest = FMath::Max(Widest, X1 - X0);
        }
        return Widest;
    };
    const FPwModelCompileResult Pitched = Posts(TEXT("")), Upright = Posts(TEXT("upright=true"));
    if (!TestTrue(*FString::Printf(TEXT("both arrays compile. %s / %s"), *CurvePathTest_Describe(Pitched), *CurvePathTest_Describe(Upright)),
            Pitched.bSuccess && Upright.bSuccess && Pitched.Mesh.IsValid() && Upright.Mesh.IsValid()))
    {
        return false;
    }
    TestTrue(*FString::Printf(TEXT("default: the copies pitch with the climb (widest %g)"), WidestX(Pitched)), WidestX(Pitched) > 50.0);
    TestNearlyEqual(TEXT("upright: every copy is plumb, 4 wide along X"), WidestX(Upright), 4.0, 0.01);

    // A section 20 wide and 100 tall swept up the same climb: upright, its start face lies in the plane x = 0.
    auto Wall = [Climb](const TCHAR* Extra)
    {
        return CurvePathTest_Validate(FString::Printf(
            TEXT("pwmodel 0\npart wall {\n    procedural_mesh\n    sweep curve=%s profile=[(10, 0), (10, 100), (-10, 100), (-10, 0)] %s\n}\n"),
            Climb, Extra), /*bKeepMesh=*/true);
    };
    auto MinX = [](const FPwModelCompileResult& Result)
    {
        double X0 = TNumericLimits<double>::Max();
        for (const int32 Vid : Result.Mesh->VertexIndicesItr())
        {
            X0 = FMath::Min(X0, Result.Mesh->GetVertex(Vid).X);
        }
        return X0;
    };
    const FPwModelCompileResult Tilted = Wall(TEXT("")), Plumb = Wall(TEXT("upright=true"));
    if (!TestTrue(*FString::Printf(TEXT("both sweeps compile. %s / %s"), *CurvePathTest_Describe(Tilted), *CurvePathTest_Describe(Plumb)),
            Tilted.bSuccess && Plumb.bSuccess && Tilted.Mesh.IsValid() && Plumb.Mesh.IsValid()))
    {
        return false;
    }
    TestTrue(*FString::Printf(TEXT("default: the start section leans back with the climb (min x %g)"), MinX(Tilted)), MinX(Tilted) < -40.0);
    TestNearlyEqual(TEXT("upright: the start section is vertical, in the plane x = 0"), MinX(Plumb), 0.0, 0.01);
    return true;
}
