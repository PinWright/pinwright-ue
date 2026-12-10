// Copyright (c) 2026 Alexander Penkin. MIT License.

// Regression tests for compile_mgir touching its target before it knew the document compiles.
// The compiler created the target (new path) or emptied it (Append) and only then ran the
// instructions, so a document that failed half-way left an empty material registered at a new
// path, or an existing master emptied in memory for the next save to write to disk.
//
// The invalid document parses (the parser does not resolve references) and fails while wiring
// `output BaseColor: %missing`, after its constant has already been emitted - the half-way
// failure. Counterfactual: drop the RehearseBlock calls in MGIRCompiler.cpp and both tests fail:
// X's graph becomes the bad document's lone 0.9/0.1/0.1 constant, and Y exists as a material.
#include "Misc/AutomationTest.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "MGIR/MGIRCompiler.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Misc/PackageName.h"
#include "Tests/IrCore/IrTestFixture.h"
#include "UObject/Package.h"

namespace
{
FString FailingDocument(const FString& PackagePath)
{
    return FString::Printf(
        TEXT("entry material `%s` {\n")
        TEXT("    %%bad = constant Float3(0.9, 0.1, 0.1) @(0, 0)\n")
        TEXT("    output BaseColor: %%missing\n")
        TEXT("}\n"),
        *PackagePath);
}

FMGIRCompileOptions SavingAppend()
{
    FMGIRCompileOptions Options;
    Options.Mode = EMGIRCompileMode::Append;
    Options.bRunLayout = false;
    Options.bSave = true;
    return Options;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMGIRFailedCompileKeepsExistingGraphTest,
    "PinWright.material.mgir.FailedCompile.KeepsExistingGraph",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FMGIRFailedCompileKeepsExistingGraphTest::RunTest(const FString& Parameters)
{
    IrTest::FScratchAsset Scratch(TEXT("M_MGIRFailedCompileKeeps"));

    const FString SeedText = FString::Printf(
        TEXT("entry material `%s` {\n")
        TEXT("    %%seed = constant Float3(0.2, 0.4, 1.0) @(0, 0)\n")
        TEXT("    output BaseColor: %%seed\n")
        TEXT("}\n"),
        *Scratch.PackagePath);
    const FMGIRCompileResult Seed = FMGIRCompiler::Compile(SeedText, SavingAppend());
    if (!TestTrue(FString::Printf(TEXT("seed compiles (code='%s' msg='%s')"),
            *Seed.ErrorCode, *Seed.ErrorMessage), Seed.bSuccess))
    {
        return false;
    }

    UMaterial* Material = LoadObject<UMaterial>(nullptr, *Scratch.PackagePath);
    if (!TestNotNull(TEXT("seed material loads"), Material))
    {
        return false;
    }
    TestFalse(TEXT("seed save left the package clean"), Material->GetOutermost()->IsDirty());

    const FMGIRCompileResult Failed = FMGIRCompiler::Compile(FailingDocument(Scratch.PackagePath), SavingAppend());
    TestFalse(TEXT("the document with an unresolved reference fails"), Failed.bSuccess);
    TestEqual(TEXT("it fails while wiring, after the parse and after an expression was emitted"),
        Failed.ErrorCode, FString(TEXT("MGIR_SYMBOL_NOT_FOUND")));

    TArray<UMaterialExpression*> Expressions;
    for (UMaterialExpression* Expression : Material->GetExpressions())
    {
        if (Expression)
        {
            Expressions.Add(Expression);
        }
    }
    TestEqual(TEXT("X keeps exactly its one seed expression"), Expressions.Num(), 1);
    UMaterialExpressionConstant3Vector* Constant =
        Expressions.Num() == 1 ? Cast<UMaterialExpressionConstant3Vector>(Expressions[0]) : nullptr;
    if (TestNotNull(TEXT("X's expression is still the seed constant"), Constant))
    {
        TestEqual(TEXT("seed R kept"), Constant->Constant.R, 0.2f);
        TestEqual(TEXT("seed G kept"), Constant->Constant.G, 0.4f);
        TestEqual(TEXT("seed B kept"), Constant->Constant.B, 1.0f);
        const FExpressionInput* BaseColor = Material->GetExpressionInputForProperty(MP_BaseColor);
        TestTrue(TEXT("BaseColor still wired to the seed constant"),
            BaseColor && BaseColor->Expression == Constant);
    }
    TestFalse(TEXT("the failed compile did not dirty X"), Material->GetOutermost()->IsDirty());
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMGIRFailedCompileCreatesNothingTest,
    "PinWright.material.mgir.FailedCompile.CreatesNothing",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FMGIRFailedCompileCreatesNothingTest::RunTest(const FString& Parameters)
{
    // Owned by the fixture anyway, so a regression that does create Y is still cleaned up.
    IrTest::FScratchAsset Scratch(TEXT("M_MGIRFailedCompileNew"));
    const FString ObjectPath = Scratch.PackagePath + TEXT(".") + Scratch.AssetName;

    const FMGIRCompileResult Failed = FMGIRCompiler::Compile(FailingDocument(Scratch.PackagePath), SavingAppend());
    TestFalse(TEXT("the document with an unresolved reference fails"), Failed.bSuccess);
    TestEqual(TEXT("it fails while wiring, after the parse and after an expression was emitted"),
        Failed.ErrorCode, FString(TEXT("MGIR_SYMBOL_NOT_FOUND")));

    TestNull(TEXT("no material object exists at Y"), FindObject<UMaterial>(nullptr, *ObjectPath));
    TestFalse(TEXT("no package file exists at Y"), FPackageName::DoesPackageExist(Scratch.PackagePath));
    TestFalse(TEXT("the asset registry holds nothing at Y"),
        IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(ObjectPath)).IsValid());
    return true;
}
