// Copyright (c) 2026 Alexander Penkin. MIT License.

// Validation cost on models with thousands of connected components.
//
// A five-part model of 2,649 disjoint boxes (32k triangles) ran the editor to 78 GB and a kill.
// The cross-part UV check ran one FindAllSelfIntersections over the whole UV mesh and STORED
// every overlapping triangle pair before keeping only cross-part ones. Box UVs do not depend on
// placement, so every box shares UV space with every other and the record count was O(T^2).
// Single parts never reached it: the check returns early below two parts. The floating
// check also built and sorted every component pair, O(N^2) memory.
//
// The first test is that shape at 2,400 boxes. It asserts the cross-part overlap is still
// reported and that the dense grid is still one spatial island, so it fails if either check
// gets faster by measuring less. The second pins the floating distances on a small known
// layout. They must still be measured to the main island after the far component-pair queries
// were dropped.
#include "Misc/AutomationTest.h"

#include "HAL/PlatformMemory.h"
#include "HAL/PlatformTime.h"
#include "Model/PwModelCompiler.h"
#include "Model/PwModelDiagnostic.h"
#include "Tests/TestUtils.h"

namespace
{
FPwModelCompileResult PwManyComponentsTest_Validate(const FString& Source)
{
    FPwModelCompileOptions Options;
    Options.bValidateOnly = true;
    Options.bSave = false;
    return FPwModelCompiler::Compile(Source, Options);
}

int32 PwManyComponentsTest_CountCode(const TArray<FPwDiagnostic>& Diagnostics, const TCHAR* Code)
{
    int32 Count = 0;
    for (const FPwDiagnostic& Diagnostic : Diagnostics)
    {
        Count += Diagnostic.Code == Code ? 1 : 0;
    }
    return Count;
}

// Rows x columns of 2 x 2 x 20 boxes on a 2.2 pitch: 0.2 gaps, inside the 0.005 floating
// tolerance of a ~77 radius model, so the grid stays one island while every box is its own
// connected component.
void PwManyComponentsTest_AppendGrid(FString& Source, int32 Rows, int32 Columns)
{
    for (int32 Row = 0; Row < Rows; ++Row)
    {
        for (int32 Column = 0; Column < Columns; ++Column)
        {
            Source += FString::Printf(TEXT("    box size=(2, 2, 20) at=(%.1f, %.1f, 0)\n"),
                Column * 2.2, Row * 2.2);
        }
    }
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelManyComponentsBoundedTest,
    "PinWright.Model.Report.ManyComponentModelValidatesInBoundedTimeAndMemory",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPwModelManyComponentsBoundedTest::RunTest(const FString& Parameters)
{
    constexpr int32 Columns = 50;
    constexpr int32 BigRows = 40;
    constexpr int32 SmallParts = 4;
    constexpr int32 SmallRows = 2;
    constexpr int32 ExpectedBoxes = Columns * (BigRows + SmallParts * SmallRows);

    FString Source = TEXT("pwmodel 0\npart big {\n");
    PwManyComponentsTest_AppendGrid(Source, BigRows, Columns);
    Source += TEXT("}\n");
    for (int32 Part = 0; Part < SmallParts; ++Part)
    {
        // Each small part continues the grid in +Y with the same 0.2 gap.
        Source += FString::Printf(TEXT("part small_%d at=(0, %.1f, 0) {\n"),
            Part, BigRows * 2.2 + Part * SmallRows * 2.2);
        PwManyComponentsTest_AppendGrid(Source, SmallRows, Columns);
        Source += TEXT("}\n");
    }

    const FPlatformMemoryStats Before = FPlatformMemory::GetStats();
    const double Start = FPlatformTime::Seconds();
    const FPwModelCompileResult Result = PwManyComponentsTest_Validate(Source);
    const double Elapsed = FPlatformTime::Seconds() - Start;
    const FPlatformMemoryStats After = FPlatformMemory::GetStats();

    // The process peak only moves if this run set a new one. When it did, the new peak minus
    // the pre-run working set bounds what the validate added. When it did not, growth was
    // below an older peak and this reads 0. The bound is loose: it catches a quadratic store
    // (tens of GB) and nothing near the real footprint.
    const uint64 PeakGrowth = After.PeakUsedPhysical > Before.PeakUsedPhysical
        ? After.PeakUsedPhysical - FMath::Min(Before.UsedPhysical, After.PeakUsedPhysical)
        : 0;
    AddInfo(FString::Printf(TEXT("%d boxes validated in %.2f s, peak growth %.1f MB"),
        ExpectedBoxes, Elapsed, PeakGrowth / (1024.0 * 1024.0)));

    TestTrue(*FString::Printf(TEXT("the model validates. diagnostics=[%s]"),
        *JoinPwDiagnostics(Result.Diagnostics)), Result.bSuccess);
    TestEqual(TEXT("every box is its own connected component"),
        Result.MeshComponentCount, ExpectedBoxes);
    TestTrue(*FString::Printf(TEXT("validation finishes within 60 s (took %.2f s)"), Elapsed),
        Elapsed < 60.0);
    TestTrue(*FString::Printf(TEXT("validation adds under 4 GB at peak (%.1f MB)"),
        PeakGrowth / (1024.0 * 1024.0)), PeakGrowth < 4ull * 1024 * 1024 * 1024);

    // Pruning must not lose links: 0.2 gaps under a ~0.38 tolerance make the grid one island.
    TestTrue(TEXT("floating geometry was measured"), Result.FloatingGeometry.bMeasured);
    TestEqual(TEXT("the touching grid is one spatial island"),
        Result.FloatingGeometry.IslandCount, 1);
    TestEqual(TEXT("nothing in the grid is floating"),
        Result.FloatingGeometry.UnsuppressedCount, 0);
    TestEqual(TEXT("no floating diagnostic"),
        PwManyComponentsTest_CountCode(Result.Diagnostics,
            PwModelDiagnosticCodes::PWMODEL_FLOATING_COMPONENT), 0);

    // The early exit must still find the overlap: every box carries the same UVs, so every
    // part pair overlaps in UV space and the warning names all five parts.
    const FPwDiagnostic* UVOverlap = nullptr;
    for (const FPwDiagnostic& Diagnostic : Result.Diagnostics)
    {
        if (Diagnostic.Code == PwModelDiagnosticCodes::PWMODEL_UV_OVERLAP_ACROSS_PARTS)
        {
            UVOverlap = &Diagnostic;
            break;
        }
    }
    if (TestNotNull(TEXT("the shared box UVs are reported as a cross-part overlap"), UVOverlap))
    {
        TestTrue(*FString::Printf(TEXT("the overlap names every part: %s"), *UVOverlap->Message),
            UVOverlap->Message.Contains(TEXT("big"))
            && UVOverlap->Message.Contains(TEXT("small_0"))
            && UVOverlap->Message.Contains(TEXT("small_3")));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelFloatingDistanceToMainIslandTest,
    "PinWright.Model.Report.FloatingNearestDistanceIsMeasuredToTheMainIsland",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPwModelFloatingDistanceToMainIslandTest::RunTest(const FString& Parameters)
{
    // Four 10 cm cubes along X. A and B have a 0.1 gap, C and D likewise, and B to C is 79.9.
    // The bounding-sphere radius is about 60.5, so the tolerance is about 0.30: two islands,
    // {A, B} the main one. C is 79.9 from B and D is 90.0 from B, the distances to the main
    // island. C-D is 0.1, which the nearest metric must not report for either.
    const FPwModelCompileResult Result = PwManyComponentsTest_Validate(
        TEXT("pwmodel 0\n")
        TEXT("part body {\n")
        TEXT("    box size=(10, 10, 10) at=(0, 0, 0)\n")
        TEXT("    box size=(10, 10, 10) at=(10.1, 0, 0)\n")
        TEXT("    box size=(10, 10, 10) at=(100, 0, 0)\n")
        TEXT("    box size=(10, 10, 10) at=(110.1, 0, 0)\n")
        TEXT("}\n"));

    TestTrue(TEXT("floating geometry was measured"), Result.FloatingGeometry.bMeasured);
    TestEqual(TEXT("two spatial islands"), Result.FloatingGeometry.IslandCount, 2);
    TestEqual(TEXT("two floating components"), Result.FloatingGeometry.UnsuppressedCount, 2);
    TestEqual(TEXT("one floating diagnostic"),
        PwManyComponentsTest_CountCode(Result.Diagnostics,
            PwModelDiagnosticCodes::PWMODEL_FLOATING_COMPONENT), 1);

    TArray<double> Distances;
    for (const MeshAudit::FFloatingComponent& Floating : Result.FloatingGeometry.Components)
    {
        Distances.Add(Floating.NearestDistance);
    }
    Distances.Sort();
    TestEqual(TEXT("two floating rows"), Distances.Num(), 2);
    if (Distances.Num() == 2)
    {
        TestTrue(*FString::Printf(TEXT("the nearer floating cube is 79.9 from the body (%g)"),
            Distances[0]), FMath::IsNearlyEqual(Distances[0], 79.9, 1.0e-3));
        TestTrue(*FString::Printf(TEXT("the farther floating cube is 90.0 from the body (%g)"),
            Distances[1]), FMath::IsNearlyEqual(Distances[1], 90.0, 1.0e-3));
    }
    return true;
}
