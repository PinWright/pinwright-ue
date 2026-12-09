// Copyright (c) 2026 Alexander Penkin. MIT License.

// Regression test for `output` lines in an MGIR function block leaving every FunctionOutput at
// SortPriority 0. A material function call orders its output pins by SortPriority with an unstable
// sort, so `%call[1]` in a caller could name the first `output` line instead of the second.
// Measured before the fix: a function declaring `output Color` (float4) then `output N` (float3)
// compiled, and its caller's `%tri.a` failed with "Not enough components in float3 for component
// mask 0001" because output 0 was N.
//
// Counterfactual: drop the SortPriority assignment in FMGIRExpressionEmitter::WireRootOutput and
// DeclarationOrderIsTheOutputOrder fails on the per-output priority checks.
#include "Misc/AutomationTest.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "IrCore/IrTextUtils.h"
#include "MGIR/MGIRCompiler.h"
#include "MGIR/MGIRDecompiler.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialFunction.h"
#include "Tests/IrCore/IrTestFixture.h"
#include "UObject/Package.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMGIRFunctionOutputOrderTest,
    "PinWright.material.mgir.FunctionOutputs.DeclarationOrderIsTheOutputOrder",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FMGIRFunctionOutputOrderTest::RunTest(const FString& Parameters)
{
    IrTest::FScratchAsset Scratch(TEXT("MF_MGIROutputOrder"));
    UPackage* Package = CreatePackage(*Scratch.PackagePath);
    UMaterialFunction* Function = Package
        ? NewObject<UMaterialFunction>(Package, FName(*Scratch.AssetName), RF_Public | RF_Standalone)
        : nullptr;
    if (!TestNotNull(TEXT("scratch function created"), Function))
    {
        return false;
    }
    FAssetRegistryModule::AssetCreated(Function);

    // Names out of alphabetical order, so neither a name sort nor creation order can pass by accident.
    const TCHAR* Declared[] = { TEXT("Zeta"), TEXT("Alpha"), TEXT("Mid"), TEXT("Beta") };
    FString Text = FString::Printf(TEXT("entry function %s {\n    %%x = call %s(InputName: \"X\", InputType: \"Float1\")\n"),
        *FIrTextUtils::FormatNameToken(Function->GetPathName()),
        *FIrTextUtils::FormatNameToken(UMaterialExpressionFunctionInput::StaticClass()->GetPathName()));
    for (const TCHAR* Name : Declared)
    {
        Text += FString::Printf(TEXT("    output %s: %%x\n"), Name);
    }
    Text += TEXT("}");

    FMGIRCompileOptions Options;
    Options.bRunLayout = false;
    Options.bSave = false;
    const FMGIRCompileResult CompileResult = FMGIRCompiler::Compile(Text, Options);
    if (!TestTrue(FString::Printf(TEXT("compile succeeds (code='%s' msg='%s')"),
            *CompileResult.ErrorCode, *CompileResult.ErrorMessage), CompileResult.bSuccess))
    {
        return false;
    }

    for (const TObjectPtr<UMaterialExpression>& Expression : Function->GetExpressions())
    {
        if (const UMaterialExpressionFunctionOutput* Output = Cast<UMaterialExpressionFunctionOutput>(Expression))
        {
            int32 Index = INDEX_NONE;
            for (int32 i = 0; i < static_cast<int32>(UE_ARRAY_COUNT(Declared)); ++i)
            {
                if (Output->OutputName == FName(Declared[i]))
                {
                    Index = i;
                }
            }
            TestEqual(*FString::Printf(TEXT("output %s takes its declaration ordinal as SortPriority"),
                *Output->OutputName.ToString()), Output->SortPriority, Index);
        }
    }

    // What a caller sees: the pin list in index order.
    TArray<FFunctionExpressionInput> Inputs;
    TArray<FFunctionExpressionOutput> Outputs;
    Function->GetInputsAndOutputs(Inputs, Outputs);
    if (TestEqual(TEXT("every declared output is a pin"), Outputs.Num(), static_cast<int32>(UE_ARRAY_COUNT(Declared))))
    {
        for (int32 i = 0; i < Outputs.Num(); ++i)
        {
            TestEqual(*FString::Printf(TEXT("call output [%d] is the %d-th output line"), i, i),
                Outputs[i].ExpressionOutput->OutputName, FName(Declared[i]));
        }
    }

    // And the decompiler writes them back in that order, so the round trip keeps the indices.
    const FMGIRDecompileResult Decompiled = FMGIRDecompiler::DecompileFunction(Function);
    if (TestTrue(TEXT("decompile succeeds"), Decompiled.bSuccess))
    {
        int32 Previous = INDEX_NONE;
        for (const TCHAR* Name : Declared)
        {
            const int32 At = Decompiled.MGIRText.Find(FString::Printf(TEXT("output %s:"), Name));
            TestTrue(*FString::Printf(TEXT("decompiled output %s follows the previous one (text='%s')"),
                Name, *Decompiled.MGIRText), At > Previous);
            Previous = At;
        }
    }
    return true;
}
