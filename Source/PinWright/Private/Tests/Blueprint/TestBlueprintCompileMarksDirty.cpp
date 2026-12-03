// Copyright (c) 2026 Alexander Penkin. MIT License.

// Regression: blueprint.compile left the package clean because the engine restores the
// pre-compile dirty flag, so a compile that absorbed a class change (a parent's new UPROPERTY)
// was followed by an asset.save answering alreadyCurrent over stale bytes until force:true.
// Counterfactual: removing the MarkPackageDirty in the blueprint.compile handler fails the
// "dirty after blueprint.compile" and "plain save writes" assertions.

#include "Misc/AutomationTest.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Dom/JsonObject.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "GameFramework/Actor.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "State/PluginState.h"
#include "UObject/Package.h"
#include "Utils/AssetUtils.h"

#include "Tests/TestUtils.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBlueprintCompileMarksPackageDirtyTest,
    "PinWright.blueprint.compile.MarksPackageDirtySoPlainSaveWrites",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FBlueprintCompileMarksPackageDirtyTest::RunTest(const FString& Parameters)
{
    const FString PackagePath = FString::Printf(TEXT("/Game/PinWrightTests/BP_CompileDirty_%s"),
        *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    ON_SCOPE_EXIT { CleanupTestAsset(PackagePath); };

    UPackage* Package = CreatePackage(*PackagePath);
    UBlueprint* BP = Package ? FKismetEditorUtilities::CreateBlueprint(
        AActor::StaticClass(), Package, FName(*FPackageName::GetLongPackageAssetName(PackagePath)),
        BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass()) : nullptr;
    if (!TestNotNull(TEXT("Blueprint created in a /Game package"), BP))
    {
        return false;
    }
    FAssetRegistryModule::AssetCreated(BP);

    // The plain save below must not land inside the throttle window opened by this first save.
    double& ThrottleSeconds = FPluginState::Get().SaveThrottle().ThrottleSecondsRef();
    const double PreviousThrottleSeconds = ThrottleSeconds;
    ThrottleSeconds = 0.0;
    ON_SCOPE_EXIT { ThrottleSeconds = PreviousThrottleSeconds; };

    if (!TestTrue(TEXT("first forced save is durable"), SaveAssetToDiskReportingPresence(BP, /*bForce=*/true))
        || !TestFalse(TEXT("package clean after the first save"), Package->IsDirty()))
    {
        return false;
    }

    // The engine behaviour the handler compensates for; if this ever dirties, the test proves nothing.
    FKismetEditorUtilities::CompileBlueprint(
        BP, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
    TestFalse(TEXT("precondition: the engine compile restores the clean flag"), Package->IsDirty());

    FTestResponseCapture Compile;
    TSharedPtr<FJsonObject> CompilePayload = MakeShared<FJsonObject>();
    CompilePayload->SetStringField(TEXT("path"), BP->GetPathName());
    TestTrue(TEXT("blueprint.compile handler found"),
        InvokeHandlerWithCapture(TEXT("blueprint.compile"), CompilePayload, Compile));
    if (!TestTrue(TEXT("blueprint.compile succeeded"), Compile.bSuccess && Compile.Result.IsValid()))
    {
        return false;
    }
    TestTrue(TEXT("package dirty after blueprint.compile"), Package->IsDirty());

    FTestResponseCapture Save;
    TSharedPtr<FJsonObject> SavePayload = MakeShared<FJsonObject>();
    SavePayload->SetStringField(TEXT("assetPath"), PackagePath);
    TestTrue(TEXT("asset.save handler found"), InvokeHandlerWithCapture(TEXT("asset.save"), SavePayload, Save));
    FString SaveState;
    TestTrue(TEXT("asset.save reports a saveState"),
        Save.Result.IsValid() && Save.Result->TryGetStringField(TEXT("saveState"), SaveState));
    TestEqual(TEXT("a plain save after the compile writes"), SaveState, FString(TEXT("written")));
    TestFalse(TEXT("package clean after the plain save"), Package->IsDirty());
    return true;
}
