// Copyright (c) 2026 Alexander Penkin. MIT License.

// Regression test for E-niagara-create-node-input-type-unverifiable: niagara.graph.create_node
// accepted payload.inputType for a NiagaraNodeInput and ignored it, so the input node stayed untyped
// while the call reported success.
//
// Counterfactual: drop the inputType branch in NiagaraGraphCreate::ApplyCreateNodePayload and the
// float input reads back untyped, and the unknown type is accepted instead of refused.

#include "Misc/AutomationTest.h"

#include "Handlers/Niagara/NiagaraEditTypes.h"
#include "Handlers/Niagara/NiagaraGraphCreateNodePayload.h"

#include "EdGraphSchema_Niagara.h"
#include "NiagaraNodeInput.h"
#include "NiagaraTypes.h"
#include "Dom/JsonObject.h"
#include "UObject/Package.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
    FNiagaraGraphCreateNodeInputTypeTest,
    "PinWright.niagara.graph.create_node.InputTypeIsAppliedOrRefused",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FNiagaraGraphCreateNodeInputTypeTest::RunTest(const FString& Parameters)
{
    // --- A known spelling types the input variable and the pin allocated from it ---
    {
        UNiagaraNodeInput* Node = NewObject<UNiagaraNodeInput>(GetTransientPackage());
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("inputType"), TEXT("float"));
        const FNiagaraEditError Err = NiagaraGraphCreate::ApplyCreateNodePayload(Node, Payload);
        TestFalse(TEXT("inputType 'float' is accepted"), Err.HasError());
        TestTrue(TEXT("input variable is typed float"), Node->Input.GetType() == FNiagaraTypeDefinition::GetFloatDef());

        // Finalize() runs AllocateDefaultPins; the "Input" pin is what create_node and graph.get read back.
        Node->AllocateDefaultPins();
        const UEdGraphPin* Pin = Node->FindPin(TEXT("Input"), EGPD_Output);
        TestNotNull(TEXT("Input output pin allocated"), Pin);
        if (Pin)
        {
            TestTrue(TEXT("Input pin reads back as float"),
                UEdGraphSchema_Niagara::PinToTypeDefinition(Pin) == FNiagaraTypeDefinition::GetFloatDef());
        }
    }

    // --- The canonical struct name niagara.inspect prints resolves too ---
    {
        UNiagaraNodeInput* Node = NewObject<UNiagaraNodeInput>(GetTransientPackage());
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("inputType"), TEXT("Vector3f"));
        const FNiagaraEditError Err = NiagaraGraphCreate::ApplyCreateNodePayload(Node, Payload);
        TestFalse(TEXT("inputType 'Vector3f' is accepted"), Err.HasError());
        TestTrue(TEXT("input variable is typed vec3"), Node->Input.GetType() == FNiagaraTypeDefinition::GetVec3Def());
    }

    // --- An unknown spelling is refused, not silently left untyped ---
    {
        UNiagaraNodeInput* Node = NewObject<UNiagaraNodeInput>(GetTransientPackage());
        const FNiagaraTypeDefinition DefaultType = Node->Input.GetType();
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("inputType"), TEXT("PinWrightNoSuchType_XYZZY"));
        const FNiagaraEditError Err = NiagaraGraphCreate::ApplyCreateNodePayload(Node, Payload);
        TestTrue(TEXT("unknown inputType is refused"), Err.HasError());
        TestEqual(TEXT("unknown inputType code"), Err.Code, FString(TEXT("INVALID_PARAMETER_TYPE")));
        TestTrue(TEXT("message names the value"), Err.Message.Contains(TEXT("PinWrightNoSuchType_XYZZY")));
        TestTrue(TEXT("message lists accepted spellings"), Err.Message.Contains(TEXT("float")));
        TestTrue(TEXT("refused inputType left the type unchanged"), Node->Input.GetType() == DefaultType);
    }

    return true;
}
