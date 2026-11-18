// Copyright (c) 2026 Alexander Penkin. MIT License.

// blueprint.graph.find_nodes text matching: display titles match identifier-style queries
// with their spaces removed, and matchMode "phrase" matches the whole query inside one field
// instead of AND-ing whitespace-split terms across fields.

#include "Misc/AutomationTest.h"
#include "Tests/TestUtils.h"
#include "Tests/Bpir/CompilerTestUtils.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "EdGraph/EdGraph.h"
#include "K2Node_CustomEvent.h"
#include "Kismet2/BlueprintEditorUtils.h"

namespace
{
    // A custom event's ListView title is its raw name (UK2Node_CustomEvent::GetNodeTitle), so a
    // spaced name gives a spaced title on every engine version and localization setup.
    UK2Node_CustomEvent* AddSpacedCustomEvent(UEdGraph* Graph)
    {
        UK2Node_CustomEvent* Node = NewObject<UK2Node_CustomEvent>(Graph);
        Node->CustomFunctionName = TEXT("On Health Changed");
        Node->CreateNewGuid();
        Node->PostPlacedNewNode();
        Node->AllocateDefaultPins();
        Graph->AddNode(Node, /*bFromUI=*/false, /*bSelectNewNode=*/false);
        return Node;
    }

    // Runs find_nodes on the Blueprint; returns whether NodeId is among the matches.
    bool FindNodesHits(
        FAutomationTestBase& Test,
        UBlueprint* Blueprint,
        const TSharedPtr<FJsonObject>& Payload,
        const FString& NodeId,
        int32& OutMatchCount,
        FString& OutMatchMode)
    {
        Payload->SetStringField(TEXT("assetPath"), Blueprint->GetPathName());
        FTestResponseCapture Capture;
        Test.TestTrue(TEXT("find_nodes handler found"),
            InvokeHandlerWithCapture(TEXT("blueprint.graph.find_nodes"), Payload, Capture));
        Test.TestTrue(TEXT("find_nodes succeeded"), Capture.bSuccess);
        OutMatchCount = -1;
        OutMatchMode.Reset();
        if (!Capture.Result.IsValid())
        {
            Test.AddError(TEXT("find_nodes returned no result"));
            return false;
        }
        OutMatchCount = static_cast<int32>(Capture.Result->GetNumberField(TEXT("matchCount")));
        Capture.Result->TryGetStringField(TEXT("matchMode"), OutMatchMode);

        const TArray<TSharedPtr<FJsonValue>>* Matches = nullptr;
        if (!Capture.Result->TryGetArrayField(TEXT("matches"), Matches) || !Matches)
        {
            return false;
        }
        for (const TSharedPtr<FJsonValue>& Value : *Matches)
        {
            const TSharedPtr<FJsonObject> Match = Value.IsValid() ? Value->AsObject() : nullptr;
            FString MatchId;
            if (Match.IsValid() && Match->TryGetStringField(TEXT("nodeId"), MatchId) && MatchId == NodeId)
            {
                return true;
            }
        }
        return false;
    }
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBlueprintGraphFindNodesTitleIgnoresWhitespaceTest,
    "PinWright.blueprint.graph.find_nodes.TitleMatchIgnoresWhitespace",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FBlueprintGraphFindNodesTitleIgnoresWhitespaceTest::RunTest(const FString& Parameters)
{
    // Counterfactual: an identifier-style query never matched the spaced display title, so
    // "OnHealthChanged" restricted to nodeTitle found nothing for "On Health Changed".
    UBlueprint* Blueprint = CompilerTestUtils::CreateTransientTestBP(TEXT("FindNodesTitle"));
    UEdGraph* EventGraph = Blueprint ? FBlueprintEditorUtils::FindEventGraph(Blueprint) : nullptr;
    if (!TestNotNull(TEXT("Event graph exists"), EventGraph))
    {
        return true;
    }
    UK2Node_CustomEvent* EventNode = AddSpacedCustomEvent(EventGraph);
    TestEqual(TEXT("Fixture: ListView title is the spaced name"),
        EventNode->GetNodeTitle(ENodeTitleType::ListView).ToString(), FString(TEXT("On Health Changed")));

    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("query"), TEXT("OnHealthChanged"));
    TArray<TSharedPtr<FJsonValue>> SearchFields;
    SearchFields.Add(MakeShared<FJsonValueString>(TEXT("nodeTitle")));
    Payload->SetArrayField(TEXT("searchFields"), SearchFields);

    int32 MatchCount = 0;
    FString MatchMode;
    TestTrue(TEXT("Identifier-style query matches the spaced title"),
        FindNodesHits(*this, Blueprint, Payload, EventNode->NodeGuid.ToString(), MatchCount, MatchMode));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBlueprintGraphFindNodesPhraseModeTest,
    "PinWright.blueprint.graph.find_nodes.PhraseMatchMode",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FBlueprintGraphFindNodesPhraseModeTest::RunTest(const FString& Parameters)
{
    // Counterfactual: without a phrase mode, "phrase" fell back to contains, so
    // "Health OutputDelegate" matched by AND-ing "health" (title) with "outputdelegate"
    // (the event's delegate pin name).
    UBlueprint* Blueprint = CompilerTestUtils::CreateTransientTestBP(TEXT("FindNodesPhrase"));
    UEdGraph* EventGraph = Blueprint ? FBlueprintEditorUtils::FindEventGraph(Blueprint) : nullptr;
    if (!TestNotNull(TEXT("Event graph exists"), EventGraph))
    {
        return true;
    }
    UK2Node_CustomEvent* EventNode = AddSpacedCustomEvent(EventGraph);
    const FString EventId = EventNode->NodeGuid.ToString();

    int32 MatchCount = 0;
    FString MatchMode;

    TSharedPtr<FJsonObject> Split = MakeShared<FJsonObject>();
    Split->SetStringField(TEXT("query"), TEXT("Health OutputDelegate"));
    TestTrue(TEXT("Precondition: contains mode ANDs terms across fields"),
        FindNodesHits(*this, Blueprint, Split, EventId, MatchCount, MatchMode));

    TSharedPtr<FJsonObject> Phrase = MakeShared<FJsonObject>();
    Phrase->SetStringField(TEXT("query"), TEXT("Health OutputDelegate"));
    Phrase->SetStringField(TEXT("matchMode"), TEXT("phrase"));
    TestFalse(TEXT("Phrase spanning two fields does not match"),
        FindNodesHits(*this, Blueprint, Phrase, EventId, MatchCount, MatchMode));
    TestEqual(TEXT("Phrase spanning two fields matches nothing"), MatchCount, 0);
    TestEqual(TEXT("Response echoes matchMode phrase"), MatchMode, FString(TEXT("phrase")));

    TSharedPtr<FJsonObject> Title = MakeShared<FJsonObject>();
    Title->SetStringField(TEXT("query"), TEXT("health  changed"));
    Title->SetStringField(TEXT("matchMode"), TEXT("phrase"));
    TestTrue(TEXT("Phrase inside the title matches, whitespace-insensitive"),
        FindNodesHits(*this, Blueprint, Title, EventId, MatchCount, MatchMode));

    TSharedPtr<FJsonObject> Reversed = MakeShared<FJsonObject>();
    Reversed->SetStringField(TEXT("query"), TEXT("Changed Health"));
    Reversed->SetStringField(TEXT("matchMode"), TEXT("phrase"));
    TestFalse(TEXT("Reordered phrase does not match"),
        FindNodesHits(*this, Blueprint, Reversed, EventId, MatchCount, MatchMode));
    return true;
}
