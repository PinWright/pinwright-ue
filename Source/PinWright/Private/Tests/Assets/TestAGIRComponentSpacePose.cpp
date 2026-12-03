// Copyright (c) 2026 Alexander Penkin. MIT License.

// Regression for the AGIR pose wire that assumed every upstream output pin is named "Pose".
// LocalToComponentSpace names its output "ComponentPose", so `ComponentPose: %cs` on the next
// component-space node failed with AGIR_INVALID_PIN_REFERENCE and the link had to be made by hand.
// Counterfactual: looking the upstream pin up by the name "Pose" again fails the compile assertion.

#include "Misc/AutomationTest.h"

#include "AGIR/AGIRCompiler.h"
#include "AnimGraphNode_Base.h"
#include "Animation/AnimBlueprint.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "Handlers/Animation/AnimGraphConstructionUtils.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "TestAGIRFixtures.h"
#include "Tests/Gameplay/TestAnimationFixtures.h"
#include "Tests/TestUtils.h"

namespace AGIRComponentSpacePoseTest
{
// By class name: the engine node classes are not exported for Cast<> from this module.
UEdGraphNode* FindAnimNodeByClassName(UEdGraph* Graph, const TCHAR* ClassName)
{
    if (!Graph)
    {
        return nullptr;
    }
    for (UEdGraphNode* Node : Graph->Nodes)
    {
        if (Node && Node->GetClass()->GetName() == ClassName)
        {
            return Node;
        }
    }
    return nullptr;
}

// The node on the far end of InputPinName, or null when the pin is missing or unlinked.
UEdGraphNode* LinkedUpstream(UEdGraphNode* Node, const TCHAR* InputPinName)
{
    UEdGraphPin* Pin = Node ? Node->FindPin(FName(InputPinName), EGPD_Input) : nullptr;
    return (Pin && Pin->LinkedTo.Num() == 1 && Pin->LinkedTo[0]) ? Pin->LinkedTo[0]->GetOwningNode() : nullptr;
}
} // namespace AGIRComponentSpacePoseTest

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAGIRComponentSpacePoseWireTest,
    "PinWright.AGIR.ComponentSpacePose.WiresLocalToComponentOutput",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAGIRComponentSpacePoseWireTest::RunTest(const FString& Parameters)
{
    using namespace AGIRComponentSpacePoseTest;

    PinWrightAnimationTestFixtures::FRegisteredAnimationFixture AnimationFixture;
    if (!TestTrue(TEXT("skeleton fixture created"), AnimationFixture.Create(TEXT("AGIRCsPose")))) return false;

    const FString TargetPath = FString::Printf(TEXT("/Game/PinWrightTests/ABP_AGIR_CsPose_%s"),
        *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    ON_SCOPE_EXIT
    {
        CleanupTestAsset(TargetPath);
    };

    UAnimBlueprint* TargetBP = AGIRTestFixtures::CreateFreshAnimBlueprint(TargetPath, AnimationFixture.Skeleton);
    if (!TestNotNull(TEXT("target AnimBlueprint created"), TargetBP)) return false;

    // The NPC chain this was found on: LocalToComponent -> TwoBoneIK -> ComponentToLocal.
    const FString AGIRText = TEXT(
        "entry anim_graph AnimGraph {\n"
        "    %cs = call `/Script/AnimGraph.AnimGraphNode_LocalToComponentSpace`\n"
        "    %ik = call `/Script/AnimGraph.AnimGraphNode_TwoBoneIK`(ComponentPose: %cs)\n"
        "    %ls = call `/Script/AnimGraph.AnimGraphNode_ComponentToLocalSpace`(ComponentPose: %ik)\n"
        "    output %ls\n"
        "}\n");

    FAGIRCompileOptions Options;
    Options.Context = TargetBP->GetPathName();
    Options.Mode = EAGIRCompileMode::Replace;
    Options.bRunLayout = false;
    Options.bSave = false;

    const FAGIRCompileResult CompileResult = FAGIRCompiler::Compile(AGIRText, Options);
    if (!TestTrue(FString::Printf(TEXT("compile succeeds (errorCode='%s', message='%s')"),
            *CompileResult.ErrorCode, *CompileResult.ErrorMessage), CompileResult.bSuccess))
    {
        return false;
    }

    UEdGraph* Graph = AnimGraphConstructionUtils::GetAnimGraphFromBlueprint(TargetBP);
    UEdGraphNode* ToComponent = FindAnimNodeByClassName(Graph, TEXT("AnimGraphNode_LocalToComponentSpace"));
    UEdGraphNode* TwoBoneIK = FindAnimNodeByClassName(Graph, TEXT("AnimGraphNode_TwoBoneIK"));
    UEdGraphNode* ToLocal = FindAnimNodeByClassName(Graph, TEXT("AnimGraphNode_ComponentToLocalSpace"));
    if (!TestNotNull(TEXT("LocalToComponentSpace node created"), ToComponent)
        || !TestNotNull(TEXT("TwoBoneIK node created"), TwoBoneIK)
        || !TestNotNull(TEXT("ComponentToLocalSpace node created"), ToLocal))
    {
        return false;
    }

    TestTrue(TEXT("TwoBoneIK.ComponentPose is linked to LocalToComponentSpace.ComponentPose"),
        LinkedUpstream(TwoBoneIK, TEXT("ComponentPose")) == ToComponent);
    TestTrue(TEXT("ComponentToLocalSpace.ComponentPose is linked to TwoBoneIK.Pose"),
        LinkedUpstream(ToLocal, TEXT("ComponentPose")) == TwoBoneIK);
    return true;
}
