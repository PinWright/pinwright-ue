// Copyright (c) 2026 Alexander Penkin. MIT License.

// Analysis queries on the merged mesh (docs/pwmodel-format.md, "Analysis queries"): the part
// contact graph, clearance, horizontal sections and the part diff. Boxes with known extents, so
// every distance and area is exact arithmetic.
#include "Misc/AutomationTest.h"

#include "Model/PwModelAnalysis.h"
#include "Model/PwModelCompiler.h"
#include "Model/PwModelDiagnostic.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Handlers/ErrorCodes.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Tests/Infra/DispatcherTestHelpers.h"

namespace
{
// Uniquely prefixed: this module builds with bUseUnity = true.
//
// base: z 0..20 over x,y -50..50. post: on top of base (flush, z 20..70). peg: pushed through
// base's top face (z 5..35). far: 440 uu beyond base's +x face. ring: a 100 square with a 50
// square bore, z 100..120, clear of everything.
const TCHAR* AnalysisTest_Document =
    TEXT("pwmodel 0\n")
    TEXT("part base {\n    box size=(100, 100, 20) at=(0, 0, 10)\n}\n")
    TEXT("part post {\n    box size=(10, 10, 50) at=(0, 0, 45)\n}\n")
    TEXT("part peg {\n    box size=(10, 10, 30) at=(30, 0, 20)\n}\n")
    TEXT("part far {\n    box size=(20, 20, 20) at=(500, 0, 10)\n}\n")
    TEXT("part ring {\n    box size=(100, 100, 20) at=(0, 300, 110)\n")
    TEXT("    subtract {\n        box size=(50, 50, 40) at=(0, 300, 110)\n    }\n}\n");

FPwModelCompileResult AnalysisTest_Validate(const FPwModelCompileOptions& Base)
{
    FPwModelCompileOptions Options = Base;
    Options.bValidateOnly = true;
    Options.bSave = false;
    return FPwModelCompiler::Compile(AnalysisTest_Document, Options);
}

int32 AnalysisTest_Part(const FPwModelCompileResult& Result, const TCHAR* Name)
{
    return Result.Parts.IndexOfByPredicate([Name](const FPwModelPartInfo& Part) { return Part.PartName == Name; });
}

const FPwModelPartDistance* AnalysisTest_Contact(const FPwModelCompileResult& Result, const TCHAR* A, const TCHAR* B)
{
    const int32 IndexA = AnalysisTest_Part(Result, A);
    const int32 IndexB = AnalysisTest_Part(Result, B);
    return Result.Contacts.FindByPredicate([IndexA, IndexB](const FPwModelPartDistance& Contact)
    {
        return (Contact.PartA == IndexA && Contact.PartB == IndexB)
            || (Contact.PartA == IndexB && Contact.PartB == IndexA);
    });
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelAnalysisContactsTest,
    "PinWright.Model.Analysis.ContactGraphSeparatesTouchingCrossingAndApart",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelAnalysisContactsTest::RunTest(const FString& Parameters)
{
    const FPwModelCompileResult Unasked = AnalysisTest_Validate(FPwModelCompileOptions());
    TestTrue(*JoinPwDiagnostics(Unasked.Diagnostics), Unasked.bSuccess);
    TestEqual(TEXT("no graph unless asked"), Unasked.ContactTolerance, -1.0);
    TestEqual(TEXT("no graph unless asked: pairs"), Unasked.Contacts.Num(), 0);

    FPwModelCompileOptions Options;
    Options.bContacts = true;
    const FPwModelCompileResult Result = AnalysisTest_Validate(Options);
    if (!TestTrue(*JoinPwDiagnostics(Result.Diagnostics), Result.bSuccess))
    {
        return true;
    }
    TestTrue(TEXT("the tolerance is the floating check's"), Result.ContactTolerance > 0.0
        && FMath::IsNearlyEqual(Result.ContactTolerance, Result.FloatingGeometry.Tolerance));

    const FPwModelPartDistance* Flush = AnalysisTest_Contact(Result, TEXT("base"), TEXT("post"));
    if (TestNotNull(TEXT("base-post touch"), Flush))
    {
        TestEqual(TEXT("base-post distance"), Flush->Distance, 0.0, 1e-6);
        TestFalse(TEXT("a shared face is contact, not a crossing"), Flush->bIntersects);
    }
    const FPwModelPartDistance* Through = AnalysisTest_Contact(Result, TEXT("base"), TEXT("peg"));
    if (TestNotNull(TEXT("base-peg touch"), Through))
    {
        TestTrue(TEXT("a peg pushed through the top face crosses it"), Through->bIntersects);
    }
    TestNull(TEXT("far touches nothing"), AnalysisTest_Contact(Result, TEXT("base"), TEXT("far")));
    TestNull(TEXT("ring touches nothing"), AnalysisTest_Contact(Result, TEXT("base"), TEXT("ring")));
    TestEqual(TEXT("exactly the two touching pairs"), Result.Contacts.Num(), 2);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelAnalysisClearanceTest,
    "PinWright.Model.Analysis.ClearanceIsTheNearestGapAndAnUnknownPartIsAWarning",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelAnalysisClearanceTest::RunTest(const FString& Parameters)
{
    FPwModelCompileOptions Options;
    Options.ClearancePairs.Emplace(TEXT("post"), TEXT("far"));
    Options.ClearancePairs.Emplace(TEXT("post"), TEXT("farr"));
    const FPwModelCompileResult Result = AnalysisTest_Validate(Options);
    if (!TestTrue(*JoinPwDiagnostics(Result.Diagnostics), Result.bSuccess))
    {
        return true;
    }
    if (!TestEqual(TEXT("one answer; the unknown pair is skipped"), Result.Clearances.Num(), 1))
    {
        return true;
    }

    // post's +x face is at x 5 from z 20 up; far's -x face is at x 490 up to z 20.
    const FPwModelPartDistance& Gap = Result.Clearances[0];
    TestEqual(TEXT("post-far distance"), Gap.Distance, 485.0, 1e-6);
    TestFalse(TEXT("post-far apart"), Gap.bIntersects);
    TestEqual(TEXT("nearest point on post"), Gap.PointA.X, 5.0, 1e-6);
    TestEqual(TEXT("nearest point on far"), Gap.PointB.X, 490.0, 1e-6);
    TestEqual(TEXT("both at the shared height"), Gap.PointA.Z, 20.0, 1e-6);

    const FPwDiagnostic* Unknown = Result.Diagnostics.FindByPredicate([](const FPwDiagnostic& Diagnostic)
    {
        return Diagnostic.Code == PwModelDiagnosticCodes::PWMODEL_UNKNOWN_QUERY_PART;
    });
    if (TestNotNull(TEXT("unknown part warns"), Unknown))
    {
        TestTrue(TEXT("as a warning"), Unknown->Severity == EPwSeverity::Warning);
        TestTrue(TEXT("suggests the close name"), Unknown->Suggestions.Contains(TEXT("far")));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelAnalysisSectionTest,
    "PinWright.Model.Analysis.SectionCountsLoopsAndSubtractsTheBore",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelAnalysisSectionTest::RunTest(const FString& Parameters)
{
    FPwModelCompileOptions Options;
    Options.Sections.Add({10.0, TEXT("base")});
    Options.Sections.Add({110.0, TEXT("ring")});
    Options.Sections.Add({10.0, FString()});
    Options.Sections.Add({500.0, FString()});
    const FPwModelCompileResult Result = AnalysisTest_Validate(Options);
    if (!TestTrue(*JoinPwDiagnostics(Result.Diagnostics), Result.bSuccess)
        || !TestEqual(TEXT("four sections"), Result.Sections.Num(), 4))
    {
        return true;
    }

    const FPwModelSection& Base = Result.Sections[0];
    TestEqual(TEXT("base: one loop"), Base.Loops, 1);
    TestEqual(TEXT("base: closed"), Base.OpenChains, 0);
    TestEqual(TEXT("base: area"), Base.Area, 10000.0, 1e-3);
    TestEqual(TEXT("base: perimeter"), Base.Perimeter, 400.0, 1e-3);
    TestEqual(TEXT("base: bounds"), Base.Bounds.Max.X - Base.Bounds.Min.X, 100.0, 1e-6);

    const FPwModelSection& Ring = Result.Sections[1];
    TestEqual(TEXT("ring: outer and bore"), Ring.Loops, 2);
    TestEqual(TEXT("ring: closed"), Ring.OpenChains, 0);
    TestEqual(TEXT("ring: the bore is subtracted"), Ring.Area, 7500.0, 1e-3);
    TestEqual(TEXT("ring: perimeter"), Ring.Perimeter, 600.0, 1e-3);

    // Whole mesh at z 10 cuts base and the peg inside it: two shells, both counted.
    const FPwModelSection& Whole = Result.Sections[2];
    TestEqual(TEXT("whole: base, peg and far"), Whole.Loops, 3);
    TestEqual(TEXT("whole: base + peg + far"), Whole.Area, 10000.0 + 100.0 + 400.0, 1e-3);

    const FPwModelSection& Above = Result.Sections[3];
    TestEqual(TEXT("above everything: nothing"), Above.Segments, 0);
    TestEqual(TEXT("above everything: no area"), Above.Area, 0.0);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelAnalysisDiffTest,
    "PinWright.Model.Analysis.PartDiffReportsOnlyWhatMoved",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelAnalysisDiffTest::RunTest(const FString& Parameters)
{
    auto MakePart = [](const TCHAR* Name, int32 Triangles, double Volume, double MaxX)
    {
        FPwModelPartInfo Part;
        Part.PartName = Name;
        Part.MeshTriangleCount = Triangles;
        Part.bMeshIsClosed = true;
        Part.MeshSignedVolume = Volume;
        Part.MeshBounds = FBox(FVector(0.0), FVector(MaxX, 10.0, 10.0));
        return Part;
    };
    const TArray<FPwModelPartInfo> Before = {
        MakePart(TEXT("deck"), 12, 1000.0, 10.0),
        MakePart(TEXT("rail"), 48, 200.0, 50.0),
        MakePart(TEXT("old"), 12, 10.0, 1.0)};
    const TArray<FPwModelPartInfo> After = {
        MakePart(TEXT("deck"), 12, 1000.0 + 1e-7, 10.0 + 1e-5),
        MakePart(TEXT("rail"), 48, 300.0, 60.0),
        MakePart(TEXT("new"), 12, 10.0, 1.0)};

    const PwModelAnalysis::FPartDiff Diff = PwModelAnalysis::DiffParts(Before, After);
    TestEqual(TEXT("noise below tolerance is unchanged"), Diff.Unchanged, 1);
    TestEqual(TEXT("one changed"), Diff.Changed.Num(), 1);
    if (Diff.Changed.Num() == 1)
    {
        TestEqual(TEXT("the moved part"), Diff.Changed[0].Value.PartName, FString(TEXT("rail")));
        TestEqual(TEXT("before is kept"), Diff.Changed[0].Key.MeshSignedVolume, 200.0);
    }
    TestTrue(TEXT("added"), Diff.Added == TArray<FString>{TEXT("new")});
    TestTrue(TEXT("removed"), Diff.Removed == TArray<FString>{TEXT("old")});
    return true;
}

// The wire half: the options are read off model.validate, the blocks come back, and a second run
// of the same file reports only what moved.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwModelAnalysisHandlerTest,
    "PinWright.Model.Analysis.ValidateAnswersQueriesAndDiffsTheSameFile",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwModelAnalysisHandlerTest::RunTest(const FString& Parameters)
{
    const FString Dir = FPaths::ProjectSavedDir() / TEXT("PinWrightTests") / TEXT("ModelAnalysis")
        / FGuid::NewGuid().ToString(EGuidFormats::Digits);
    const FString Path = Dir / TEXT("analysis.pwmodel");
    ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*Dir, false, true); };

    FRpcDispatcher Dispatcher;
    DispatcherTestHelpers::FSinkPtr Sink;
    DispatcherTestHelpers::MakeDispatcher(Sink, Dispatcher);
    auto Validate = [&](const TSharedPtr<FJsonObject>& Payload, TSharedPtr<FJsonObject>& Result, FString& ErrorCode)
    {
        bool bSuccess = false;
        DispatcherTestHelpers::Dispatch(Dispatcher, Sink, TEXT("model.validate"), TEXT("t-analysis"), Payload,
            bSuccess, Result, ErrorCode);
        return bSuccess;
    };

    TSharedPtr<FJsonObject> Bad = MakeShared<FJsonObject>();
    Bad->SetStringField(TEXT("text"), AnalysisTest_Document);
    TArray<TSharedPtr<FJsonValue>> NotAPair;
    NotAPair.Add(MakeShared<FJsonValueString>(TEXT("base")));
    Bad->SetArrayField(TEXT("clearance"), NotAPair);
    TSharedPtr<FJsonObject> Result;
    FString ErrorCode;
    TestFalse(TEXT("a clearance entry that is not a pair is refused"), Validate(Bad, Result, ErrorCode));
    TestEqual(TEXT("as INVALID_PARAMS"), ErrorCode, FString(ErrorCodes::ERR_INVALID_PARAMS));

    if (!TestTrue(TEXT("fixture written"), FFileHelper::SaveStringToFile(FString(AnalysisTest_Document), *Path)))
    {
        return true;
    }
    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("filePath"), Path);
    Payload->SetBoolField(TEXT("contacts"), true);
    TArray<TSharedPtr<FJsonValue>> Names;
    Names.Add(MakeShared<FJsonValueString>(TEXT("post")));
    Names.Add(MakeShared<FJsonValueString>(TEXT("far")));
    TArray<TSharedPtr<FJsonValue>> Pairs;
    Pairs.Add(MakeShared<FJsonValueArray>(Names));
    Payload->SetArrayField(TEXT("clearance"), Pairs);
    TSharedPtr<FJsonObject> Section = MakeShared<FJsonObject>();
    Section->SetNumberField(TEXT("z"), 110.0);
    Section->SetStringField(TEXT("part"), TEXT("ring"));
    TArray<TSharedPtr<FJsonValue>> Sections;
    Sections.Add(MakeShared<FJsonValueObject>(Section));
    Payload->SetArrayField(TEXT("sections"), Sections);

    if (!TestTrue(TEXT("first validate"), Validate(Payload, Result, ErrorCode)))
    {
        return true;
    }
    TestEqual(TEXT("contact pairs"), Result->GetObjectField(TEXT("contacts"))->GetArrayField(TEXT("pairs")).Num(), 2);
    TestEqual(TEXT("clearance distance"),
        Result->GetArrayField(TEXT("clearance"))[0]->AsObject()->GetNumberField(TEXT("distance")), 485.0, 1e-6);
    TestEqual(TEXT("ring section area"),
        Result->GetArrayField(TEXT("sections"))[0]->AsObject()->GetNumberField(TEXT("area")), 7500.0, 1e-3);
    TestFalse(TEXT("no changes on the first run of a file"), Result->HasField(TEXT("changes")));

    // Widen far by 10 on +x: only far's bounds and volume move.
    FString Edited = AnalysisTest_Document;
    Edited.ReplaceInline(TEXT("box size=(20, 20, 20) at=(500, 0, 10)"), TEXT("box size=(30, 20, 20) at=(505, 0, 10)"));
    FFileHelper::SaveStringToFile(Edited, *Path);
    if (!TestTrue(TEXT("second validate"), Validate(Payload, Result, ErrorCode)))
    {
        return true;
    }
    const TSharedPtr<FJsonObject>* Changes = nullptr;
    if (!TestTrue(TEXT("changes reported"), Result->TryGetObjectField(TEXT("changes"), Changes)))
    {
        return true;
    }
    TestEqual(TEXT("four parts unchanged"), static_cast<int32>((*Changes)->GetNumberField(TEXT("unchanged"))), 4);
    const TArray<TSharedPtr<FJsonValue>>& Changed = (*Changes)->GetArrayField(TEXT("changed"));
    if (TestEqual(TEXT("one part changed"), Changed.Num(), 1))
    {
        const TSharedPtr<FJsonObject> Far = Changed[0]->AsObject();
        TestEqual(TEXT("it is far"), Far->GetStringField(TEXT("part")), FString(TEXT("far")));
        TestTrue(TEXT("its size moved"), Far->HasField(TEXT("size")));
        TestFalse(TEXT("its triangle count did not"), Far->HasField(TEXT("triangles")));
    }
    return true;
}
