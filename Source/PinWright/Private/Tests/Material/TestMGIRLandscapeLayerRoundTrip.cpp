// Copyright (c) 2026 Alexander Penkin. MIT License.

// MGIR round trip of the landscape layer nodes: LandscapeLayerBlend (per-layer pins named
// "Layer <name>" / "Height <name>"), LandscapeLayerWeight, LandscapeLayerSample and
// LandscapeLayerCoords, through decompile -> compile -> decompile -> compile.
//
// Counterfactuals:
//  * Without the decompiler's pin-carrying struct-array export, Layers was written with each
//    FLayerBlendInput's LayerInput/HeightInput as Expression=<path into the SOURCE material>;
//    the "no LayerInput=" assertion fails and the recompiled layers point across packages.
//  * Without the quoted-name path, a layer whose name holds ':' decompiles to `Layer a:b: %n`,
//    which the argument splitter cuts at the first colon, and its wire is lost.

#include "Misc/AutomationTest.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "MGIR/MGIRCompiler.h"
#include "MGIR/MGIRDecompiler.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionLandscapeLayerBlend.h"
#include "Materials/MaterialExpressionLandscapeLayerCoords.h"
#include "Materials/MaterialExpressionLandscapeLayerSample.h"
#include "Materials/MaterialExpressionLandscapeLayerWeight.h"
#include "Tests/IrCore/IrTestFixture.h"
#include "UObject/Package.h"

namespace MGIRLandscapeLayerTest
{
template <typename T>
T* Add(UMaterial* Material, int32 X, int32 Y)
{
    T* Expression = NewObject<T>(Material, NAME_None, RF_Transactional);
    Expression->MaterialExpressionEditorX = X;
    Expression->MaterialExpressionEditorY = Y;
    Material->GetEditorOnlyData()->ExpressionCollection.AddExpression(Expression);
    return Expression;
}

UMaterialExpressionConstant3Vector* Color(UMaterial* Material, int32 Y, const FLinearColor& Value)
{
    UMaterialExpressionConstant3Vector* Constant = Add<UMaterialExpressionConstant3Vector>(Material, -900, Y);
    Constant->Constant = Value;
    return Constant;
}

FLayerBlendInput Layer(const TCHAR* Name, ELandscapeLayerBlendType Type)
{
    FLayerBlendInput Input;
    Input.LayerName = FName(Name);
    Input.BlendType = Type;
    return Input;
}

// Four blend layers (weight, weight, height, alpha with a const input), plus a weight, a sample
// and a coords node. Blend and weight drive BaseColor / Roughness; sample and coords stay
// unconnected (kept by the decompiler) so no output sees a type it would reject.
UMaterial* CreateSource(const IrTest::FScratchAsset& Scratch, const TCHAR* ColonLayerName)
{
    UPackage* Package = CreatePackage(*Scratch.PackagePath);
    UMaterial* Material = Package ? NewObject<UMaterial>(Package, FName(*Scratch.AssetName), RF_Public | RF_Standalone) : nullptr;
    if (!Material || !Material->GetEditorOnlyData())
    {
        return nullptr;
    }
    FAssetRegistryModule::AssetCreated(Material);

    UMaterialExpressionLandscapeLayerBlend* Blend = Add<UMaterialExpressionLandscapeLayerBlend>(Material, -400, 0);
    Blend->Layers.Add(Layer(TEXT("pwgrass"), LB_WeightBlend));
    Blend->Layers.Add(Layer(ColonLayerName ? ColonLayerName : TEXT("pwdirt"), LB_WeightBlend));
    Blend->Layers.Add(Layer(TEXT("pwasphalt"), LB_HeightBlend));
    FLayerBlendInput Concrete = Layer(TEXT("pwconcrete"), LB_AlphaBlend);
    Concrete.ConstLayerInput = FVector(0.25, 0.5, 0.75);
    Concrete.PreviewWeight = 0.5f;
    Blend->Layers.Add(Concrete);
    Blend->Layers[0].LayerInput.Connect(0, Color(Material, -300, FLinearColor(0.1f, 0.6f, 0.1f)));
    Blend->Layers[1].LayerInput.Connect(0, Color(Material, -150, FLinearColor(0.4f, 0.3f, 0.2f)));
    Blend->Layers[2].LayerInput.Connect(0, Color(Material, 0, FLinearColor(0.1f, 0.1f, 0.1f)));
    UMaterialExpressionConstant* Height = Add<UMaterialExpressionConstant>(Material, -900, 150);
    Height->R = 0.7f;
    Blend->Layers[2].HeightInput.Connect(0, Height);
    Material->GetEditorOnlyData()->BaseColor.Connect(0, Blend);

    UMaterialExpressionLandscapeLayerWeight* Weight = Add<UMaterialExpressionLandscapeLayerWeight>(Material, -400, 300);
    Weight->ParameterName = TEXT("pwgrass");
    Weight->Base.Connect(0, Add<UMaterialExpressionConstant>(Material, -900, 300));
    UMaterialExpressionConstant* WeightLayer = Add<UMaterialExpressionConstant>(Material, -900, 400);
    WeightLayer->R = 0.9f;
    Weight->Layer.Connect(0, WeightLayer);
    Material->GetEditorOnlyData()->Roughness.Connect(0, Weight);

    UMaterialExpressionLandscapeLayerSample* Sample = Add<UMaterialExpressionLandscapeLayerSample>(Material, -400, 500);
    Sample->ParameterName = TEXT("pwdirt");

    UMaterialExpressionLandscapeLayerCoords* Coords = Add<UMaterialExpressionLandscapeLayerCoords>(Material, -400, 650);
    Coords->MappingScale = 4.0f;
    return Material;
}

UMaterial* Hop(FAutomationTestBase& Test, UMaterial* From, const IrTest::FScratchAsset& FromScratch,
    const IrTest::FScratchAsset& ToScratch, FString& OutText)
{
    const FMGIRDecompileResult Decompiled = FMGIRDecompiler::DecompileMaterial(From);
    Test.TestTrue(TEXT("decompile succeeds"), Decompiled.bSuccess);
    if (!Decompiled.bSuccess)
    {
        return nullptr;
    }
    OutText = Decompiled.MGIRText;
    FMGIRCompileOptions Options;
    Options.bRunLayout = false;
    Options.bSave = false;
    const FMGIRCompileResult Compiled = FMGIRCompiler::Compile(
        IrTest::ReplaceScratchAssetName(Decompiled.MGIRText, FromScratch, ToScratch), Options);
    Test.TestTrue(FString::Printf(TEXT("compile succeeds (code='%s' msg='%s')\n%s"),
        *Compiled.ErrorCode, *Compiled.ErrorMessage, *Decompiled.MGIRText), Compiled.bSuccess);
    return Compiled.bSuccess ? LoadObject<UMaterial>(nullptr, *ToScratch.PackagePath) : nullptr;
}

template <typename T>
T* FindOne(UMaterial* Material)
{
    for (UMaterialExpression* Expression : Material->GetExpressions())
    {
        if (T* Typed = Cast<T>(Expression)) { return Typed; }
    }
    return nullptr;
}

// A wire must land on an expression of the recompiled material, never on the source's.
bool WiredInside(const FExpressionInput& Input, const UMaterial* Material)
{
    return Input.Expression && Input.Expression->GetTypedOuter<UMaterial>() == Material;
}
} // namespace MGIRLandscapeLayerTest

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMGIRLandscapeLayerRoundTripTest,
    "PinWright.material.mgir.LandscapeLayerNodes.RoundTripLayersAndWiring",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FMGIRLandscapeLayerRoundTripTest::RunTest(const FString& Parameters)
{
    using namespace MGIRLandscapeLayerTest;
    IrTest::FScratchAsset SourceScratch(TEXT("M_MGIRLandscapeLayerSource"));
    IrTest::FScratchAsset FirstScratch(TEXT("M_MGIRLandscapeLayerFirst"));
    IrTest::FScratchAsset SecondScratch(TEXT("M_MGIRLandscapeLayerSecond"));

    UMaterial* Source = CreateSource(SourceScratch, nullptr);
    if (!TestNotNull(TEXT("source material"), Source))
    {
        return false;
    }
    FString FirstText, SecondText;
    UMaterial* First = Hop(*this, Source, SourceScratch, FirstScratch, FirstText);
    UMaterial* Second = First ? Hop(*this, First, FirstScratch, SecondScratch, SecondText) : nullptr;
    if (!TestNotNull(TEXT("second compile"), Second))
    {
        return false;
    }

    // ConstLayerInput / ConstHeightInput are value fields that contain the pin names as
    // substrings; strip them before looking for the pin fields.
    const FString WithoutConstFields = FirstText.Replace(TEXT("ConstLayerInput="), TEXT(""))
        .Replace(TEXT("ConstHeightInput="), TEXT(""));
    TestFalse(TEXT("decompiled Layers carry no LayerInput"), WithoutConstFields.Contains(TEXT("LayerInput=")));
    TestFalse(TEXT("decompiled Layers carry no HeightInput"), WithoutConstFields.Contains(TEXT("HeightInput=")));
    TestTrue(TEXT("concrete's ConstLayerInput is exported"), FirstText.Contains(TEXT("ConstLayerInput=")));
    TestTrue(TEXT("layer wiring is a named pin"), FirstText.Contains(TEXT("Layer pwgrass:")));
    TestTrue(TEXT("height wiring is a named pin"), FirstText.Contains(TEXT("Height pwasphalt:")));

    UMaterialExpressionLandscapeLayerBlend* Blend = FindOne<UMaterialExpressionLandscapeLayerBlend>(Second);
    if (TestNotNull(TEXT("blend survived"), Blend) && TestEqual(TEXT("four layers"), Blend->Layers.Num(), 4))
    {
        TestTrue(TEXT("layer 0 name"), Blend->Layers[0].LayerName == FName(TEXT("pwgrass")));
        TestEqual(TEXT("layer 2 blend type"), static_cast<int32>(Blend->Layers[2].BlendType), static_cast<int32>(LB_HeightBlend));
        TestEqual(TEXT("layer 3 blend type"), static_cast<int32>(Blend->Layers[3].BlendType), static_cast<int32>(LB_AlphaBlend));
        TestTrue(TEXT("layer 3 const input kept"), Blend->Layers[3].ConstLayerInput.Equals(FVector(0.25, 0.5, 0.75), 1e-4));
        TestTrue(TEXT("layer 0 wired inside the recompiled material"), WiredInside(Blend->Layers[0].LayerInput, Second));
        TestTrue(TEXT("layer 1 wired inside the recompiled material"), WiredInside(Blend->Layers[1].LayerInput, Second));
        TestTrue(TEXT("layer 2 height wired inside the recompiled material"), WiredInside(Blend->Layers[2].HeightInput, Second));
        TestNull(TEXT("layer 3 stays unwired"), Blend->Layers[3].LayerInput.Expression);
        const UMaterialExpressionConstant* HeightConst = Cast<UMaterialExpressionConstant>(Blend->Layers[2].HeightInput.Expression);
        TestTrue(TEXT("height input is the 0.7 constant"), HeightConst && FMath::IsNearlyEqual(HeightConst->R, 0.7f));
    }
    UMaterialExpressionLandscapeLayerWeight* Weight = FindOne<UMaterialExpressionLandscapeLayerWeight>(Second);
    if (TestNotNull(TEXT("layer weight survived"), Weight))
    {
        TestTrue(TEXT("weight parameter"), Weight->ParameterName == FName(TEXT("pwgrass")));
        TestTrue(TEXT("weight Base wired"), WiredInside(Weight->Base, Second));
        TestTrue(TEXT("weight Layer wired"), WiredInside(Weight->Layer, Second));
    }
    UMaterialExpressionLandscapeLayerSample* Sample = FindOne<UMaterialExpressionLandscapeLayerSample>(Second);
    TestTrue(TEXT("layer sample parameter survived"), Sample && Sample->ParameterName == FName(TEXT("pwdirt")));
    UMaterialExpressionLandscapeLayerCoords* Coords = FindOne<UMaterialExpressionLandscapeLayerCoords>(Second);
    TestTrue(TEXT("layer coords mapping scale survived"), Coords && FMath::IsNearlyEqual(Coords->MappingScale, 4.0f));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMGIRLandscapeLayerQuotedPinTest,
    "PinWright.material.mgir.LandscapeLayerNodes.QuotedPinNameRoundTrips",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FMGIRLandscapeLayerQuotedPinTest::RunTest(const FString& Parameters)
{
    using namespace MGIRLandscapeLayerTest;
    IrTest::FScratchAsset SourceScratch(TEXT("M_MGIRLandscapeQuotedSource"));
    IrTest::FScratchAsset FirstScratch(TEXT("M_MGIRLandscapeQuotedFirst"));
    IrTest::FScratchAsset HandScratch(TEXT("M_MGIRLandscapeQuotedHand"));

    UMaterial* Source = CreateSource(SourceScratch, TEXT("pw:dirt"));
    if (!TestNotNull(TEXT("source material"), Source))
    {
        return false;
    }
    FString Text;
    UMaterial* First = Hop(*this, Source, SourceScratch, FirstScratch, Text);
    TestTrue(TEXT("the colon-bearing pin name is written quoted"), Text.Contains(TEXT("\"Layer pw:dirt\":")));
    UMaterialExpressionLandscapeLayerBlend* Blend = First ? FindOne<UMaterialExpressionLandscapeLayerBlend>(First) : nullptr;
    if (TestNotNull(TEXT("blend compiled"), Blend) && TestEqual(TEXT("four layers"), Blend->Layers.Num(), 4))
    {
        TestTrue(TEXT("colon layer name kept"), Blend->Layers[1].LayerName == FName(TEXT("pw:dirt")));
        TestTrue(TEXT("colon layer wired"), WiredInside(Blend->Layers[1].LayerInput, First));
    }

    // Hand-written: a quoted ordinary pin name binds the same as the bare one.
    const FString Hand = IrTest::ReplaceScratchAssetName(Text, SourceScratch, HandScratch)
        .Replace(TEXT("Layer pwgrass:"), TEXT("\"Layer pwgrass\":"));
    FMGIRCompileOptions Options;
    Options.bRunLayout = false;
    Options.bSave = false;
    const FMGIRCompileResult Compiled = FMGIRCompiler::Compile(Hand, Options);
    TestTrue(FString::Printf(TEXT("hand-quoted text compiles (%s)"), *Compiled.ErrorMessage), Compiled.bSuccess);
    UMaterial* HandMaterial = Compiled.bSuccess ? LoadObject<UMaterial>(nullptr, *HandScratch.PackagePath) : nullptr;
    UMaterialExpressionLandscapeLayerBlend* HandBlend = HandMaterial ? FindOne<UMaterialExpressionLandscapeLayerBlend>(HandMaterial) : nullptr;
    TestTrue(TEXT("hand-quoted pin wired"), HandBlend && HandBlend->Layers.Num() == 4 && WiredInside(HandBlend->Layers[0].LayerInput, HandMaterial));
    return true;
}
