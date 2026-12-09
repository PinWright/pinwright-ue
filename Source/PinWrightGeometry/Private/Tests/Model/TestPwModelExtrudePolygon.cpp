// Copyright (c) 2026 Alexander Penkin. MIT License.

// `extrude_polygon` and the authored sweep-path ceiling (docs/pwmodel-format.md, "extrude_polygon"
// and "Path-driven ops").
//
// extrude_polygon is asserted on the built mesh, not on a triangle count: the two ways it can be
// wrong both keep the count. A clockwise outline handed to the engine unoriented comes back closed
// and inside out (only the signed volume goes negative), and a non-simple outline comes back
// closed with overlapping cap triangles. A concave outline is used so the ear clipper is really
// exercised.
//
// The path ceiling used to be 257 frames, borrowed from the RPC spline sampler. The test writes a
// path well past that, as a multi-line list, and one past the new bound.
#include "Misc/AutomationTest.h"

#include "Model/PwModelCompiler.h"
#include "Model/PwModelDiagnostic.h"

namespace
{
// Uniquely prefixed: this module builds with bUseUnity = true.
FPwModelCompileResult ExtrudePolygonTest_Validate(const FString& Source)
{
    FPwModelCompileOptions Options;
    Options.bValidateOnly = true;
    Options.bSave = false;
    return FPwModelCompiler::Compile(Source, Options);
}

FString ExtrudePolygonTest_Describe(const FPwModelCompileResult& Result)
{
    return FString::Printf(TEXT("success=%d diagnostics=[%s]"),
        Result.bSuccess ? 1 : 0, *JoinPwDiagnostics(Result.Diagnostics));
}

bool ExtrudePolygonTest_Refused(const FPwModelCompileResult& Result, const TCHAR* Fragment)
{
    for (const FPwDiagnostic& Diagnostic : Result.Diagnostics)
    {
        if (Diagnostic.Code == PwModelDiagnosticCodes::PWMODEL_OP_FAILED
            && Diagnostic.Message.Contains(Fragment))
        {
            return true;
        }
    }
    return false;
}

FString ExtrudePolygonTest_Doc(const TCHAR* Polygon, const TCHAR* Extra = TEXT(""))
{
    return FString::Printf(
        TEXT("pwmodel 0\npart p {\n    extrude_polygon polygon=%s height=40%s\n}\n"), Polygon, Extra);
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelExtrudePolygonBuildsTheOutlineTest,
    "PinWright.Model.ExtrudePolygon.EitherWindingBuildsAClosedOutwardPrismOnTheOutline",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelExtrudePolygonBuildsTheOutlineTest::RunTest(const FString& Parameters)
{
    // An L: 300 x 100 plus 100 x 200, area 50,000; at height 40 the volume is 2,000,000.
    const TCHAR* const Outlines[] = {
        TEXT("[(0, 0), (300, 0), (300, 100), (100, 100), (100, 300), (0, 300)]"),   // counter-clockwise
        TEXT("[(0, 300), (100, 300), (100, 100), (300, 100), (300, 0), (0, 0)]"),   // clockwise
    };

    for (const TCHAR* Outline : Outlines)
    {
        const FPwModelCompileResult Result = ExtrudePolygonTest_Validate(ExtrudePolygonTest_Doc(Outline));
        const FString Context = FString::Printf(TEXT("%s: %s"), Outline, *ExtrudePolygonTest_Describe(Result));
        if (!TestTrue(*FString::Printf(TEXT("compiles. %s"), *Context), Result.bSuccess)
            || !TestEqual(*FString::Printf(TEXT("one part. %s"), *Context), Result.Parts.Num(), 1))
        {
            continue;
        }

        const FPwModelPartInfo& Part = Result.Parts[0];
        TestTrue(*FString::Printf(TEXT("the prism is closed. %s"), *Context), Part.bMeshIsClosed);
        TestTrue(*FString::Printf(TEXT("faces outward whichever way the outline was walked (signed volume %.1f). %s"),
            Part.MeshSignedVolume, *Context), Part.MeshSignedVolume > 0.0);
        TestTrue(*FString::Printf(TEXT("encloses area x height (signed volume %.1f). %s"),
            Part.MeshSignedVolume, *Context), FMath::IsNearlyEqual(Part.MeshSignedVolume, 2000000.0, 2000.0));
        TestTrue(*FString::Printf(TEXT("stands on the outline as written, z 0..height (bounds %s). %s"),
            *Part.MeshBounds.ToString(), *Context),
            Part.MeshBounds.Min.Equals(FVector(0, 0, 0), 0.01) && Part.MeshBounds.Max.Equals(FVector(300, 300, 40), 0.01));
    }

    // at= moves the base, not the centre.
    {
        const FPwModelCompileResult Result = ExtrudePolygonTest_Validate(ExtrudePolygonTest_Doc(
            TEXT("[(0, 0), (100, 0), (100, 50)]"), TEXT(" at=(0, 0, 10)")));
        if (TestTrue(*FString::Printf(TEXT("placed prism compiles. %s"), *ExtrudePolygonTest_Describe(Result)),
                Result.bSuccess && Result.Parts.Num() == 1))
        {
            TestEqual(TEXT("at= z is the base"), Result.Parts[0].MeshBounds.Min.Z, 10.0, 0.01);
            TestEqual(TEXT("and the top is base + height"), Result.Parts[0].MeshBounds.Max.Z, 50.0, 0.01);
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelExtrudePolygonRefusesBadOutlinesTest,
    "PinWright.Model.ExtrudePolygon.RefusesANonSimpleOutlineAndANonPositiveHeight",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelExtrudePolygonRefusesBadOutlinesTest::RunTest(const FString& Parameters)
{
    struct FCase { const TCHAR* Polygon; const TCHAR* Extra; const TCHAR* Fragment; };
    const FCase Cases[] = {
        { TEXT("[(0, 0), (100, 100), (100, 0), (0, 100)]"), TEXT(""), TEXT("crosses") },           // bowtie
        { TEXT("[(0, 0), (100, 0), (100, 100), (0, 0)]"), TEXT(""), TEXT("same position") },       // closing point repeated
        { TEXT("[(0, 0), (100, 0), (200, 0)]"), TEXT(""), TEXT("no area") },                       // collinear
        { TEXT("[(0, 0), (100, 0), (100, 100)]"), TEXT(" scale=(1, 1, 1)"), nullptr },             // control: legal
    };

    for (const FCase& Case : Cases)
    {
        FString Source = ExtrudePolygonTest_Doc(Case.Polygon, Case.Extra);
        const FPwModelCompileResult Result = ExtrudePolygonTest_Validate(Source);
        if (!Case.Fragment)
        {
            TestTrue(*FString::Printf(TEXT("the control outline compiles. %s"), *ExtrudePolygonTest_Describe(Result)),
                Result.bSuccess);
            continue;
        }
        TestFalse(*FString::Printf(TEXT("%s is refused. %s"), Case.Polygon, *ExtrudePolygonTest_Describe(Result)),
            Result.bSuccess);
        TestTrue(*FString::Printf(TEXT("%s is refused naming why ('%s'). %s"), Case.Polygon, Case.Fragment,
            *ExtrudePolygonTest_Describe(Result)), ExtrudePolygonTest_Refused(Result, Case.Fragment));
    }

    const FPwModelCompileResult Flat = ExtrudePolygonTest_Validate(
        TEXT("pwmodel 0\npart p {\n    extrude_polygon polygon=[(0, 0), (100, 0), (100, 100)] height=0\n}\n"));
    TestFalse(*FString::Printf(TEXT("height=0 is refused. %s"), *ExtrudePolygonTest_Describe(Flat)), Flat.bSuccess);
    TestTrue(*FString::Printf(TEXT("naming the height. %s"), *ExtrudePolygonTest_Describe(Flat)),
        ExtrudePolygonTest_Refused(Flat, TEXT("height must be positive")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelAuthoredPathCeilingTest,
    "PinWright.Model.Compiler.AuthoredSweepPathIsNotBoundedByTheRpcSampler",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelAuthoredPathCeilingTest::RunTest(const FString& Parameters)
{
    // A straight path along +X, one frame per line - which also exercises a long multi-line list
    // through the whole compiler, not just the parser.
    const auto Document = [](int32 Frames)
    {
        FString Source = TEXT("pwmodel 0\npart p {\n    procedural_mesh\n")
            TEXT("    sweep profile=[(5, 5), (-5, 5), (-5, -5), (5, -5)] path=[\n");
        for (int32 Index = 0; Index < Frames; ++Index)
        {
            Source += FString::Printf(TEXT("        (%d, 0, 0, 0, 0, 0)%s\n"), Index * 2,
                Index + 1 < Frames ? TEXT(",") : TEXT(""));
        }
        Source += TEXT("    ]\n}\n");
        return Source;
    };

    const FPwModelCompileResult Long = ExtrudePolygonTest_Validate(Document(600));
    if (TestTrue(*FString::Printf(TEXT("a 600-frame path compiles (the old ceiling was 257). %s"),
            *ExtrudePolygonTest_Describe(Long)), Long.bSuccess && Long.Parts.Num() == 1))
    {
        TestEqual(TEXT("and reaches its last frame"), Long.Parts[0].MeshBounds.Max.X, 1198.0, 0.01);
    }

    const FPwModelCompileResult TooLong = ExtrudePolygonTest_Validate(Document(4097));
    TestFalse(*FString::Printf(TEXT("4097 frames is refused. %s"), *ExtrudePolygonTest_Describe(TooLong)),
        TooLong.bSuccess);
    TestTrue(*FString::Printf(TEXT("naming the bound. %s"), *ExtrudePolygonTest_Describe(TooLong)),
        ExtrudePolygonTest_Refused(TooLong, TEXT("bounded at 4096")));
    return true;
}
