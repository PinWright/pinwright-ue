// Copyright (c) 2026 Alexander Penkin. MIT License.

// Regression tests for B-scs-template-edits-do-not: blueprint.scs.set_transform and
// blueprint.scs.set_property (local and inherited-override) wrote the component template in
// place and compiled, but never carried the new default to placed instances. The compile's
// reinstancing keeps each SCS component's values as a delta against its archetype, so an
// instance still holding the OLD default came back with it, indistinguishable from an
// authored override.
//
// GROUND TRUTH IS THE PLACED ACTOR AFTER THE VERB RETURNS. The verb compiles and reinstances,
// so the actors are re-found by label and read after that. Each test places two instances:
// one left at the default (must take the new value) and one with its own value (must keep
// it - the editor's propagation rule). The old default is never the component-class default,
// so a delta against either the template or the class CDO carries the stale value.
//
// Actors are normal level actors (not RF_Transient) inside FScopedEditorWorldActorGuard,
// because the verbs survey and reinstance the editor world's placed actors.

#include "Misc/AutomationTest.h"
#include "Tests/TestUtils.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Tests/TestWorldUtils.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"

namespace
{
    // File-unique prefixes: Unity builds merge sibling Tests/Blueprint files.
    const TCHAR* const ScsPropagationBodyName = TEXT("Body");
    const TCHAR* const ScsPropagationDefaultLabel = TEXT("PW_ScsPropagation_AtDefault");
    const TCHAR* const ScsPropagationOverrideLabel = TEXT("PW_ScsPropagation_Overridden");
    const FVector ScsPropagationOrigin(0.0, 0.0, 17000.0);

    const FVector ScsPropagationOldLocation(0.0, 0.0, 50.0);
    const FVector ScsPropagationNewLocation(0.0, 0.0, 100.0);
    const FVector ScsPropagationOverrideLocation(0.0, 0.0, 500.0);
    const int32 ScsPropagationOldPriority = 3;
    const int32 ScsPropagationNewPriority = 7;
    const int32 ScsPropagationOverridePriority = 11;

    FString MakeScsPropagationAssetPath(const TCHAR* Stem)
    {
        return FString::Printf(TEXT("/Game/PinWrightTests/__PW_GatewayTests/%s_%s"),
            Stem, *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    }

    void CleanupScsPropagationAsset(const FString& PackagePath)
    {
        const FString AssetName = FPackageName::GetLongPackageAssetName(PackagePath);
        UPackage* ExistingPackage = FindPackage(nullptr, *PackagePath);
        UObject* ExistingObject = ExistingPackage
            ? FindObject<UObject>(ExistingPackage, *AssetName)
            : nullptr;

        if (ExistingPackage)
        {
            FAssetRegistryModule::PackageDeleted(ExistingPackage);
            ExistingPackage->ClearFlags(RF_Standalone | RF_Public);
            ExistingPackage->SetDirtyFlag(false);
            ExistingPackage->MarkAsGarbage();
        }
        if (ExistingObject)
        {
            ExistingObject->ClearFlags(RF_Standalone | RF_Public);
            ExistingObject->RemoveFromRoot();
            ExistingObject->MarkAsGarbage();
        }
        CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
    }

    UBlueprint* CreateScsPropagationBlueprint(UClass* ParentClass, const FString& PackagePath)
    {
        UPackage* Package = CreatePackage(*PackagePath);
        if (!Package)
        {
            return nullptr;
        }
        Package->SetFlags(RF_Transient);
        return FKismetEditorUtilities::CreateBlueprint(
            ParentClass,
            Package,
            FName(*FPackageName::GetLongPackageAssetName(PackagePath)),
            BPTYPE_Normal,
            UBlueprint::StaticClass(),
            UBlueprintGeneratedClass::StaticClass());
    }

    // Root (scene) -> Body (static mesh), compiled. Body is a CHILD on purpose: an actor's
    // root keeps its relative transform from the actor's placement, so only a non-root
    // component shows whether a template transform reached the instance.
    UBlueprint* MakeScsPropagationFixture(FAutomationTestBase& Test, const FString& PackagePath)
    {
        UBlueprint* Blueprint = CreateScsPropagationBlueprint(AActor::StaticClass(), PackagePath);
        if (!Blueprint || !Blueprint->SimpleConstructionScript)
        {
            Test.AddError(TEXT("fixture blueprint could not be created"));
            return nullptr;
        }

        USimpleConstructionScript* SCS = Blueprint->SimpleConstructionScript;
        USCS_Node* RootNode = SCS->CreateNode(USceneComponent::StaticClass(), TEXT("Root"));
        USCS_Node* BodyNode = SCS->CreateNode(UStaticMeshComponent::StaticClass(),
                                              ScsPropagationBodyName);
        if (!RootNode || !BodyNode)
        {
            Test.AddError(TEXT("fixture SCS nodes could not be created"));
            return nullptr;
        }
        SCS->AddNode(RootNode);
        RootNode->AddChildNode(BodyNode);

        UStaticMeshComponent* BodyTemplate = Cast<UStaticMeshComponent>(BodyNode->ComponentTemplate);
        if (!BodyTemplate)
        {
            Test.AddError(TEXT("fixture Body template missing"));
            return nullptr;
        }
        BodyTemplate->SetRelativeLocation_Direct(ScsPropagationOldLocation);
        BodyTemplate->TranslucencySortPriority = ScsPropagationOldPriority;

        FKismetEditorUtilities::CompileBlueprint(Blueprint);
        return Blueprint;
    }

    UStaticMeshComponent* FindScsPropagationBody(AActor* Actor)
    {
        if (!Actor)
        {
            return nullptr;
        }
        for (UActorComponent* Component : Actor->GetComponents())
        {
            if (Component && Component->GetFName() == ScsPropagationBodyName)
            {
                return Cast<UStaticMeshComponent>(Component);
            }
        }
        return nullptr;
    }

    // A normal (non-transient) level actor of Class, labelled for re-finding after the
    // verb's reinstancing replaced it.
    UStaticMeshComponent* PlaceScsPropagationInstance(FAutomationTestBase& Test, UClass* Class,
                                                      const FString& Label, double OffsetX)
    {
        UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
        if (!World || !Class)
        {
            Test.AddError(TEXT("no editor world or no compiled class to place"));
            return nullptr;
        }
        FActorSpawnParameters SpawnParams;
        SpawnParams.SpawnCollisionHandlingOverride =
            ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
        AActor* Actor = World->SpawnActor<AActor>(Class,
            ScsPropagationOrigin + FVector(OffsetX, 0.0, 0.0), FRotator::ZeroRotator, SpawnParams);
        if (!Actor)
        {
            Test.AddError(TEXT("fixture class did not spawn"));
            return nullptr;
        }
        Actor->SetActorLabel(Label);
        UStaticMeshComponent* Body = FindScsPropagationBody(Actor);
        if (!Body)
        {
            Test.AddError(TEXT("placed actor carries no Body component"));
            return nullptr;
        }
        Test.TestTrue(TEXT("Body is not the placed actor's root"),
            Body != Actor->GetRootComponent());
        return Body;
    }

    UStaticMeshComponent* RefindScsPropagationBody(UBlueprint* Blueprint, const FString& Label)
    {
        UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
        if (!World || !Blueprint || !Blueprint->GeneratedClass)
        {
            return nullptr;
        }
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            if (It->GetClass() == Blueprint->GeneratedClass && It->GetActorLabel() == Label)
            {
                return FindScsPropagationBody(*It);
            }
        }
        return nullptr;
    }

    bool RunScsPropagationVerb(FAutomationTestBase& Test, const TCHAR* Method,
                               const TSharedPtr<FJsonObject>& Payload, int32& OutInstancesUpdated)
    {
        // Placed instances exist, so the verb must be told reinstancing is accepted.
        Payload->SetBoolField(TEXT("allowReinstancing"), true);
        FTestResponseCapture Capture;
        if (!Test.TestTrue(*FString::Printf(TEXT("%s handler found"), Method),
                InvokeHandlerWithCapture(Method, Payload, Capture)))
        {
            return false;
        }
        if (!Test.TestTrue(*FString::Printf(TEXT("%s succeeded"), Method), Capture.bSuccess))
        {
            return false;
        }
        OutInstancesUpdated = -1;
        Test.TestTrue(TEXT("response reports instancesUpdated"),
            Capture.Result.IsValid() &&
            Capture.Result->TryGetNumberField(TEXT("instancesUpdated"), OutInstancesUpdated));
        return true;
    }

    TSharedPtr<FJsonObject> MakeScsPropagationPriorityPayload(const FString& BlueprintPath)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("blueprintPath"), BlueprintPath);
        Payload->SetStringField(TEXT("componentName"), ScsPropagationBodyName);
        Payload->SetStringField(TEXT("propertyName"), TEXT("TranslucencySortPriority"));
        Payload->SetNumberField(TEXT("propertyValue"), ScsPropagationNewPriority);
        return Payload;
    }

    void TestScsPropagationPriorities(FAutomationTestBase& Test, UBlueprint* Blueprint)
    {
        UStaticMeshComponent* AtDefault = RefindScsPropagationBody(Blueprint, ScsPropagationDefaultLabel);
        UStaticMeshComponent* Overridden = RefindScsPropagationBody(Blueprint, ScsPropagationOverrideLabel);
        if (!Test.TestNotNull(TEXT("instance at the default re-found after reinstancing"), AtDefault) ||
            !Test.TestNotNull(TEXT("overridden instance re-found after reinstancing"), Overridden))
        {
            return;
        }
        Test.TestEqual(TEXT("instance at the old default took the new default"),
            AtDefault->TranslucencySortPriority, ScsPropagationNewPriority);
        Test.TestEqual(TEXT("overridden instance kept its own value"),
            Overridden->TranslucencySortPriority, ScsPropagationOverridePriority);
    }
}

// ============================================================================
// set_transform: the non-root Body's RelativeLocation reaches the placed instance left at
// the default; the instance that moved its Body keeps its location.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FScsSetTransformPropagatesToPlacedInstancesTest,
    "PinWright.blueprint.scs.set_transform.PropagatesToPlacedInstances",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FScsSetTransformPropagatesToPlacedInstancesTest::RunTest(const FString& Parameters)
{
    const FString BPPath = MakeScsPropagationAssetPath(TEXT("BP_ScsPropagationTransform"));
    ON_SCOPE_EXIT { CleanupScsPropagationAsset(BPPath); };
    FScopedEditorWorldActorGuard WorldGuard;

    UBlueprint* Blueprint = MakeScsPropagationFixture(*this, BPPath);
    if (!Blueprint)
    {
        return false;
    }

    UStaticMeshComponent* AtDefault = PlaceScsPropagationInstance(
        *this, Blueprint->GeneratedClass, ScsPropagationDefaultLabel, 0.0);
    UStaticMeshComponent* Overridden = PlaceScsPropagationInstance(
        *this, Blueprint->GeneratedClass, ScsPropagationOverrideLabel, 300.0);
    if (!AtDefault || !Overridden)
    {
        return false;
    }
    TestEqual(TEXT("placed Body starts at the old template location"),
        AtDefault->GetRelativeLocation(), ScsPropagationOldLocation);
    Overridden->SetRelativeLocation(ScsPropagationOverrideLocation);

    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("blueprintPath"), BPPath);
    Payload->SetStringField(TEXT("componentName"), ScsPropagationBodyName);
    TArray<TSharedPtr<FJsonValue>> Location;
    Location.Add(MakeShared<FJsonValueNumber>(ScsPropagationNewLocation.X));
    Location.Add(MakeShared<FJsonValueNumber>(ScsPropagationNewLocation.Y));
    Location.Add(MakeShared<FJsonValueNumber>(ScsPropagationNewLocation.Z));
    Payload->SetArrayField(TEXT("location"), Location);

    int32 InstancesUpdated = -1;
    if (!RunScsPropagationVerb(*this, TEXT("blueprint.scs.set_transform"), Payload, InstancesUpdated))
    {
        return false;
    }
    TestEqual(TEXT("exactly the instance at the default was updated"), InstancesUpdated, 1);

    AtDefault = RefindScsPropagationBody(Blueprint, ScsPropagationDefaultLabel);
    Overridden = RefindScsPropagationBody(Blueprint, ScsPropagationOverrideLabel);
    if (!TestNotNull(TEXT("instance at the default re-found after reinstancing"), AtDefault) ||
        !TestNotNull(TEXT("overridden instance re-found after reinstancing"), Overridden))
    {
        return false;
    }
    TestEqual(TEXT("instance at the old default took the new location"),
        AtDefault->GetRelativeLocation(), ScsPropagationNewLocation);
    TestEqual(TEXT("overridden instance kept its own location"),
        Overridden->GetRelativeLocation(), ScsPropagationOverrideLocation);
    return true;
}

// ============================================================================
// set_property on a local SCS template: same rule for a plain reflection store.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FScsSetPropertyPropagatesToPlacedInstancesTest,
    "PinWright.blueprint.scs.set_property.PropagatesToPlacedInstances",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FScsSetPropertyPropagatesToPlacedInstancesTest::RunTest(const FString& Parameters)
{
    const FString BPPath = MakeScsPropagationAssetPath(TEXT("BP_ScsPropagationProperty"));
    ON_SCOPE_EXIT { CleanupScsPropagationAsset(BPPath); };
    FScopedEditorWorldActorGuard WorldGuard;

    UBlueprint* Blueprint = MakeScsPropagationFixture(*this, BPPath);
    if (!Blueprint)
    {
        return false;
    }

    UStaticMeshComponent* AtDefault = PlaceScsPropagationInstance(
        *this, Blueprint->GeneratedClass, ScsPropagationDefaultLabel, 0.0);
    UStaticMeshComponent* Overridden = PlaceScsPropagationInstance(
        *this, Blueprint->GeneratedClass, ScsPropagationOverrideLabel, 300.0);
    if (!AtDefault || !Overridden)
    {
        return false;
    }
    TestEqual(TEXT("placed Body starts at the old template priority"),
        AtDefault->TranslucencySortPriority, ScsPropagationOldPriority);
    Overridden->TranslucencySortPriority = ScsPropagationOverridePriority;

    int32 InstancesUpdated = -1;
    if (!RunScsPropagationVerb(*this, TEXT("blueprint.scs.set_property"),
            MakeScsPropagationPriorityPayload(BPPath), InstancesUpdated))
    {
        return false;
    }
    TestEqual(TEXT("exactly the instance at the default was updated"), InstancesUpdated, 1);
    TestScsPropagationPriorities(*this, Blueprint);
    return true;
}

// ============================================================================
// set_property on a component inherited from a parent Blueprint: the write lands on the
// child's override template, and the child's placed instances follow the same rule.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FScsSetPropertyInheritedPropagatesToPlacedInstancesTest,
    "PinWright.blueprint.scs.set_property.InheritedOverridePropagatesToPlacedInstances",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FScsSetPropertyInheritedPropagatesToPlacedInstancesTest::RunTest(const FString& Parameters)
{
    const FString ParentPath = MakeScsPropagationAssetPath(TEXT("BP_ScsPropagationParent"));
    const FString ChildPath = MakeScsPropagationAssetPath(TEXT("BP_ScsPropagationChild"));
    ON_SCOPE_EXIT
    {
        CleanupScsPropagationAsset(ChildPath);
        CleanupScsPropagationAsset(ParentPath);
    };
    FScopedEditorWorldActorGuard WorldGuard;

    UBlueprint* ParentBP = MakeScsPropagationFixture(*this, ParentPath);
    if (!ParentBP || !ParentBP->GeneratedClass)
    {
        return false;
    }
    UBlueprint* ChildBP = CreateScsPropagationBlueprint(ParentBP->GeneratedClass, ChildPath);
    if (!TestNotNull(TEXT("child blueprint created"), ChildBP))
    {
        return false;
    }
    FKismetEditorUtilities::CompileBlueprint(ChildBP);

    UStaticMeshComponent* AtDefault = PlaceScsPropagationInstance(
        *this, ChildBP->GeneratedClass, ScsPropagationDefaultLabel, 0.0);
    UStaticMeshComponent* Overridden = PlaceScsPropagationInstance(
        *this, ChildBP->GeneratedClass, ScsPropagationOverrideLabel, 300.0);
    if (!AtDefault || !Overridden)
    {
        return false;
    }
    TestEqual(TEXT("placed child Body starts at the inherited priority"),
        AtDefault->TranslucencySortPriority, ScsPropagationOldPriority);
    Overridden->TranslucencySortPriority = ScsPropagationOverridePriority;

    int32 InstancesUpdated = -1;
    if (!RunScsPropagationVerb(*this, TEXT("blueprint.scs.set_property"),
            MakeScsPropagationPriorityPayload(ChildPath), InstancesUpdated))
    {
        return false;
    }
    TestEqual(TEXT("exactly the child instance at the default was updated"), InstancesUpdated, 1);
    TestScsPropagationPriorities(*this, ChildBP);
    return true;
}
