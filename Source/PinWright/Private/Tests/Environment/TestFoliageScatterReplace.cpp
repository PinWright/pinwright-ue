// Copyright (c) 2026 Alexander Penkin. MIT License.

// foliage.add_instances replace:true and foliage.add_type's instance settings (cullDistance,
// collisionProfile, castShadow).
//
// Counterfactuals: without `replace` a re-run stacks (5 instances, not 2) and replacedCount is
// absent; a replace that cleared every type would empty the bystander type. Without the
// add_type settings the asset keeps CullDistance 0/0, the Default profile and CastShadow true,
// which is what the asset-side assertions read.

#include "Misc/AutomationTest.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Editor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FoliageType_InstancedStaticMesh.h"
#include "InstancedFoliage.h"
#include "InstancedFoliageActor.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"

namespace PinWrightFoliageScatterTest
{
    constexpr const TCHAR* CubeMeshPath = TEXT("/Engine/BasicShapes/Cube.Cube");
    constexpr const TCHAR* SaveFolder = TEXT("/Game/PinWrightTests/FoliageScatter");
    constexpr double ColX = 431100.0;
    constexpr double ColY = 377300.0;

    FString UniqueName(const TCHAR* Prefix)
    {
        return FString::Printf(TEXT("PWScatter_%s_%s"), Prefix, *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    }
    FString PackagePath(const FString& Name) { return FString::Printf(TEXT("%s/%s"), SaveFolder, *Name); }
    FString ObjectPath(const FString& Name) { return FString::Printf(TEXT("%s/%s.%s"), SaveFolder, *Name, *Name); }

    FTestResponseCapture Call(FAutomationTestBase& Test, const TCHAR* Method, const TSharedPtr<FJsonObject>& Payload)
    {
        FTestResponseCapture Capture;
        Test.TestTrue(FString::Printf(TEXT("%s is registered"), Method), InvokeHandlerWithCapture(Method, Payload, Capture));
        return Capture;
    }

    FTestResponseCapture AddType(FAutomationTestBase& Test, const FString& Name, TFunctionRef<void(FJsonObject&)> Extra)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("name"), Name);
        Payload->SetStringField(TEXT("meshPath"), CubeMeshPath);
        Payload->SetStringField(TEXT("savePath"), SaveFolder);
        Extra(*Payload);
        return Call(Test, TEXT("foliage.add_type"), Payload);
    }

    FTestResponseCapture AddInstances(FAutomationTestBase& Test, const FString& Name, int32 Count, double Y, bool bReplace)
    {
        TArray<TSharedPtr<FJsonValue>> Transforms;
        for (int32 i = 0; i < Count; ++i)
        {
            TSharedPtr<FJsonObject> Location = MakeShared<FJsonObject>();
            Location->SetNumberField(TEXT("x"), ColX + i * 300.0);
            Location->SetNumberField(TEXT("y"), Y);
            Location->SetNumberField(TEXT("z"), 0.0);
            TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
            Entry->SetObjectField(TEXT("location"), Location);
            Transforms.Add(MakeShared<FJsonValueObject>(Entry));
        }
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("foliageTypePath"), ObjectPath(Name));
        Payload->SetArrayField(TEXT("transforms"), Transforms);
        if (bReplace)
        {
            Payload->SetBoolField(TEXT("replace"), true);
        }
        return Call(Test, TEXT("foliage.add_instances"), Payload);
    }

    // Record and rendered counts over every foliage actor, read off the level, not a response.
    void CountInstances(UWorld* World, const UFoliageType* Type, int32& OutRecord, int32& OutRendered)
    {
        OutRecord = 0;
        OutRendered = 0;
        for (TActorIterator<AInstancedFoliageActor> It(World); It && Type; ++It)
        {
            if (FFoliageInfo* Info = It->FindInfo(Type))
            {
                OutRecord += Info->Instances.Num();
                if (const UHierarchicalInstancedStaticMeshComponent* Component = Info->GetComponent())
                {
                    OutRendered += Component->GetInstanceCount();
                }
            }
        }
    }

    void Discard(FAutomationTestBase& Test, const FString& Name)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("foliageTypePath"), ObjectPath(Name));
        Call(Test, TEXT("foliage.remove"), Payload);
        CleanupTestAsset(PackagePath(Name));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFoliageAddInstancesReplaceTest,
    "PinWright.foliage.add_instances.ReplaceSwapsThisTypesInstances",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FFoliageAddInstancesReplaceTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightFoliageScatterTest;
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!World)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-editor-world"), TEXT("Editor world not available"));
        return true;
    }

    const FString Target = UniqueName(TEXT("Target"));
    const FString Bystander = UniqueName(TEXT("Bystander"));
    ON_SCOPE_EXIT { Discard(*this, Target); Discard(*this, Bystander); };
    auto NoExtra = [](FJsonObject&) {};
    if (!TestTrue(TEXT("target type created"), AddType(*this, Target, NoExtra).bSuccess)
        || !TestTrue(TEXT("bystander type created"), AddType(*this, Bystander, NoExtra).bSuccess))
    {
        return true;
    }

    TestTrue(TEXT("first scatter"), AddInstances(*this, Target, 3, ColY, false).bSuccess);
    TestTrue(TEXT("bystander scatter"), AddInstances(*this, Bystander, 1, ColY + 2000.0, false).bSuccess);
    const FTestResponseCapture Replaced = AddInstances(*this, Target, 2, ColY + 1000.0, true);
    TestTrue(TEXT("replace scatter succeeded"), Replaced.bSuccess);
    double ReplacedCount = -1.0;
    TestTrue(TEXT("response carries replacedCount"),
        Replaced.Result.IsValid() && Replaced.Result->TryGetNumberField(TEXT("replacedCount"), ReplacedCount));
    TestEqual(TEXT("replacedCount is the first scatter's size"), static_cast<int32>(ReplacedCount), 3);

    const UFoliageType* TargetType = LoadObject<UFoliageType>(nullptr, *ObjectPath(Target));
    const UFoliageType* BystanderType = LoadObject<UFoliageType>(nullptr, *ObjectPath(Bystander));
    int32 Record = 0, Rendered = 0;
    CountInstances(World, TargetType, Record, Rendered);
    TestEqual(TEXT("target holds only the replacement (record)"), Record, 2);
    TestEqual(TEXT("target holds only the replacement (rendered)"), Rendered, 2);
    CountInstances(World, BystanderType, Record, Rendered);
    TestEqual(TEXT("bystander type untouched"), Record, 1);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFoliageAddTypeInstanceSettingsTest,
    "PinWright.foliage.add_type.WritesInstanceSettings",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FFoliageAddTypeInstanceSettingsTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightFoliageScatterTest;
    const FString Name = UniqueName(TEXT("Settings"));
    ON_SCOPE_EXIT { CleanupTestAsset(PackagePath(Name)); };

    const FTestResponseCapture Created = AddType(*this, Name, [](FJsonObject& P)
    {
        TSharedPtr<FJsonObject> Cull = MakeShared<FJsonObject>();
        Cull->SetNumberField(TEXT("min"), 100.0);
        Cull->SetNumberField(TEXT("max"), 5000.0);
        P.SetObjectField(TEXT("cullDistance"), Cull);
        P.SetStringField(TEXT("collisionProfile"), TEXT("NoCollision"));
        P.SetBoolField(TEXT("castShadow"), false);
    });
    if (!TestTrue(FString::Printf(TEXT("add_type succeeded (%s)"), *Created.Message), Created.bSuccess))
    {
        return true;
    }
    const UFoliageType* Type = LoadObject<UFoliageType>(nullptr, *ObjectPath(Name));
    if (!TestNotNull(TEXT("type addressable at savePath"), Type))
    {
        return true;
    }
    TestEqual(TEXT("CullDistance.Min written"), Type->CullDistance.Min, 100);
    TestEqual(TEXT("CullDistance.Max written"), Type->CullDistance.Max, 5000);
    TestTrue(TEXT("collision profile written"), Type->BodyInstance.GetCollisionProfileName() == FName(TEXT("NoCollision")));
    TestFalse(TEXT("CastShadow written"), static_cast<bool>(Type->CastShadow));
    TestEqual(TEXT("response reads back the profile"), Created.Result->GetStringField(TEXT("collisionProfile")), FString(TEXT("NoCollision")));
    TestFalse(TEXT("response reads back castShadow"), Created.Result->GetBoolField(TEXT("castShadow")));

    // A number is the max alone; bad values are refused before an asset is touched.
    const FString Bad = UniqueName(TEXT("Bad"));
    ON_SCOPE_EXIT { CleanupTestAsset(PackagePath(Bad)); };
    const FTestResponseCapture BadProfile = AddType(*this, Bad, [](FJsonObject& P) { P.SetStringField(TEXT("collisionProfile"), TEXT("NoSuchProfile_PW")); });
    TestEqual(TEXT("unknown collision profile refused"), BadProfile.ErrorCode, FString(TEXT("INVALID_ARGUMENT")));
    const FTestResponseCapture BadCull = AddType(*this, Bad, [](FJsonObject& P) { P.SetNumberField(TEXT("cullDistance"), -1.0); });
    TestEqual(TEXT("negative cull distance refused"), BadCull.ErrorCode, FString(TEXT("INVALID_ARGUMENT")));
    TestNull(TEXT("refused calls created no asset"), FindObject<UObject>(nullptr, *ObjectPath(Bad)));
    return true;
}
