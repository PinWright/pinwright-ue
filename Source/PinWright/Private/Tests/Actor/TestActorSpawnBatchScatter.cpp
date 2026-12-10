// Copyright (c) 2026 Alexander Penkin. MIT License.

// actor.spawn_batch: per-entry meshPath and tags, and replaceFolder.
//
// Counterfactuals: without per-entry meshPath a batch with no batch-level source is refused
// INVALID_PARAMS and a mixed batch spawns one mesh; without tags the actors carry none; without
// replaceFolder a re-run stacks (5 actors, not 2); a replace that ran before validation would
// empty the folder on the refused bad-mesh call.

#include "Misc/AutomationTest.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Components/StaticMeshComponent.h"
#include "Editor.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Misc/Guid.h"
#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"
#include "Tests/TestWorldUtils.h"

namespace PinWrightSpawnBatchScatterTest
{
    constexpr const TCHAR* Cube = TEXT("/Engine/BasicShapes/Cube.Cube");
    constexpr const TCHAR* Sphere = TEXT("/Engine/BasicShapes/Sphere.Sphere");

    TSharedPtr<FJsonValue> Entry(double X, const TCHAR* MeshPath = nullptr, TArray<FString> Tags = {})
    {
        TSharedPtr<FJsonObject> Location = MakeShared<FJsonObject>();
        Location->SetNumberField(TEXT("x"), 452000.0 + X);
        Location->SetNumberField(TEXT("y"), 391000.0);
        Location->SetNumberField(TEXT("z"), 0.0);
        TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
        Obj->SetObjectField(TEXT("location"), Location);
        if (MeshPath)
        {
            Obj->SetStringField(TEXT("meshPath"), MeshPath);
        }
        if (Tags.Num() > 0)
        {
            TArray<TSharedPtr<FJsonValue>> TagValues;
            for (const FString& Tag : Tags) { TagValues.Add(MakeShared<FJsonValueString>(Tag)); }
            Obj->SetArrayField(TEXT("tags"), TagValues);
        }
        return MakeShared<FJsonValueObject>(Obj);
    }

    TArray<AActor*> ActorsInFolder(UWorld* World, const FString& Folder)
    {
        TArray<AActor*> Out;
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            if (IsValid(*It) && It->GetFolderPath() == FName(*Folder)) { Out.Add(*It); }
        }
        return Out;
    }

    FTestResponseCapture Spawn(FAutomationTestBase& Test, const TSharedPtr<FJsonObject>& Payload)
    {
        FTestResponseCapture Capture;
        Test.TestTrue(TEXT("actor.spawn_batch is registered"), InvokeHandlerWithCapture(TEXT("actor.spawn_batch"), Payload, Capture));
        return Capture;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActorSpawnBatchPerEntryMeshAndTagsTest,
    "PinWright.actor.spawn_batch.PerEntryMeshAndTags",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FActorSpawnBatchPerEntryMeshAndTagsTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightSpawnBatchScatterTest;
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!World)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-editor-world"), TEXT("Editor world not available"));
        return true;
    }
    FScopedEditorWorldActorGuard WorldGuard;
    const FString Folder = FString::Printf(TEXT("PinWrightTests/Mixed_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));

    TArray<TSharedPtr<FJsonValue>> Transforms;
    Transforms.Add(Entry(0.0, Cube, {TEXT("pw_scatter"), TEXT("pw_cube")}));
    Transforms.Add(Entry(300.0, Sphere, {TEXT("pw_scatter")}));
    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetArrayField(TEXT("transforms"), Transforms);
    Payload->SetStringField(TEXT("folder"), Folder);

    const FTestResponseCapture Capture = Spawn(*this, Payload);
    TestTrue(FString::Printf(TEXT("mixed batch with no batch source succeeded (%s)"), *Capture.Message), Capture.bSuccess);

    const TArray<AActor*> Spawned = ActorsInFolder(World, Folder);
    TestEqual(TEXT("two actors"), Spawned.Num(), 2);
    int32 Cubes = 0, Spheres = 0;
    for (AActor* Actor : Spawned)
    {
        const AStaticMeshActor* MeshActor = Cast<AStaticMeshActor>(Actor);
        const UStaticMesh* Mesh = MeshActor && MeshActor->GetStaticMeshComponent() ? MeshActor->GetStaticMeshComponent()->GetStaticMesh() : nullptr;
        const FString MeshName = Mesh ? Mesh->GetName() : FString();
        TestTrue(FString::Printf(TEXT("%s carries pw_scatter"), *Actor->GetName()), Actor->Tags.Contains(FName(TEXT("pw_scatter"))));
        if (MeshName == TEXT("Cube"))
        {
            ++Cubes;
            TestTrue(TEXT("cube carries pw_cube"), Actor->Tags.Contains(FName(TEXT("pw_cube"))));
        }
        else if (MeshName == TEXT("Sphere"))
        {
            ++Spheres;
            TestFalse(TEXT("sphere does not carry pw_cube"), Actor->Tags.Contains(FName(TEXT("pw_cube"))));
        }
    }
    TestEqual(TEXT("one cube"), Cubes, 1);
    TestEqual(TEXT("one sphere"), Spheres, 1);

    // No batch source and an entry without meshPath: refused.
    TArray<TSharedPtr<FJsonValue>> Partial;
    Partial.Add(Entry(0.0, Cube));
    Partial.Add(Entry(300.0));
    TSharedPtr<FJsonObject> PartialPayload = MakeShared<FJsonObject>();
    PartialPayload->SetArrayField(TEXT("transforms"), Partial);
    TestEqual(TEXT("an entry with no mesh and no batch source is INVALID_PARAMS"),
        Spawn(*this, PartialPayload).ErrorCode, FString(TEXT("INVALID_PARAMS")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FActorSpawnBatchReplaceFolderTest,
    "PinWright.actor.spawn_batch.ReplaceFolderReplacesContents",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FActorSpawnBatchReplaceFolderTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightSpawnBatchScatterTest;
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!World)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-editor-world"), TEXT("Editor world not available"));
        return true;
    }
    FScopedEditorWorldActorGuard WorldGuard;
    const FString Folder = FString::Printf(TEXT("PinWrightTests/Replace_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    const FString SubFolder = Folder + TEXT("/Keep");

    auto Batch = [&](const FString& InFolder, int32 Count, bool bReplace, const TCHAR* EntryMesh = nullptr)
    {
        TArray<TSharedPtr<FJsonValue>> Transforms;
        for (int32 i = 0; i < Count; ++i) { Transforms.Add(Entry(i * 300.0, EntryMesh)); }
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("shape"), TEXT("CUBE"));
        Payload->SetArrayField(TEXT("transforms"), Transforms);
        Payload->SetStringField(TEXT("folder"), InFolder);
        if (bReplace) { Payload->SetBoolField(TEXT("replaceFolder"), true); }
        return Spawn(*this, Payload);
    };

    TestTrue(TEXT("first batch"), Batch(Folder, 3, false).bSuccess);
    TestTrue(TEXT("subfolder batch"), Batch(SubFolder, 1, false).bSuccess);

    // A bad entry mesh refuses the whole call before the folder is touched.
    const FTestResponseCapture Refused = Batch(Folder, 2, true, TEXT("/Game/PinWrightTests/NoSuchMesh_PW"));
    TestEqual(TEXT("bad entry meshPath refused"), Refused.ErrorCode, FString(TEXT("ASSET_LOAD_FAILED")));
    TestEqual(TEXT("refused replace left the folder alone"), ActorsInFolder(World, Folder).Num(), 3);

    const FTestResponseCapture Replaced = Batch(Folder, 2, true);
    TestTrue(FString::Printf(TEXT("replace batch succeeded (%s)"), *Replaced.Message), Replaced.bSuccess);
    double ReplacedCount = -1.0;
    TestTrue(TEXT("response carries replacedCount"),
        Replaced.Result.IsValid() && Replaced.Result->TryGetNumberField(TEXT("replacedCount"), ReplacedCount));
    TestEqual(TEXT("replacedCount"), static_cast<int32>(ReplacedCount), 3);
    TestEqual(TEXT("folder holds only the new batch"), ActorsInFolder(World, Folder).Num(), 2);
    TestEqual(TEXT("subfolder kept"), ActorsInFolder(World, SubFolder).Num(), 1);

    TSharedPtr<FJsonObject> NoFolder = MakeShared<FJsonObject>();
    NoFolder->SetStringField(TEXT("shape"), TEXT("CUBE"));
    TArray<TSharedPtr<FJsonValue>> One;
    One.Add(Entry(0.0));
    NoFolder->SetArrayField(TEXT("transforms"), One);
    NoFolder->SetBoolField(TEXT("replaceFolder"), true);
    TestEqual(TEXT("replaceFolder without folder is INVALID_PARAMS"), Spawn(*this, NoFolder).ErrorCode, FString(TEXT("INVALID_PARAMS")));
    return true;
}
