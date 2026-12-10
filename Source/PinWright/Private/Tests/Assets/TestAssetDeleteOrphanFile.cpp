// Copyright (c) 2026 Alexander Penkin. MIT License.

// AssetDeletePolicy::RemoveOrphanedPackageFile, the step that finishes a delete the engine
// reported but left on disk.
//
// The reported shape: asset.delete force:true on an unloaded scratch level
// (/Game/PinWrightScratch/a0a4/L_TerrainCheck). The delete loads the world, ForceDeleteObjects
// tears it down, CleanupAfterSuccessfulDelete sees a holder at that instant and silently keeps the
// .umap, and its own garbage collection then frees the holder and the package. The entry said
// memoryDiskDivergence with no holder named, and every retry loaded the world again and repeated
// it. The state the engine leaves behind is "file on disk, package not in memory", and that is
// what this test builds without depending on a GC: a copy of a saved level under a package name
// that was never loaded.
//
// The safety rules are asserted before the removal, each on a file that must survive: a loaded
// package (it may be an editor world or hold unsaved data) and a package that was dirty before the
// delete.

#include "Misc/AutomationTest.h"

#include "Tests/AutomationSuiteMaintenance.h"
#include "Tests/TestSkipReporting.h"
#include "Utils/AssetDeletePolicy.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Editor.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "ISourceControlModule.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectGlobals.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetDeleteOrphanedLevelFileTest,
    "PinWright.asset.delete.OrphanedLevelFileIsRemovedOnlyWhenUnloaded",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAssetDeleteOrphanedLevelFileTest::RunTest(const FString& /*Parameters*/)
{
    const FString Folder = FString::Printf(TEXT("%s/AssetDeleteOrphan_%s"),
        PinWrightSuiteMaintenance::ScratchRootPackagePath(),
        *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    const FString LoadedName = Folder + TEXT("/L_Loaded");
    const FString OrphanName = Folder + TEXT("/L_Orphan");

    FString LoadedFile;
    FString OrphanFile;
    if (!TestTrue(TEXT("fixture paths resolve to .umap filenames"),
            FPackageName::TryConvertLongPackageNameToFilename(
                LoadedName, LoadedFile, FPackageName::GetMapPackageExtension())
            && FPackageName::TryConvertLongPackageNameToFilename(
                OrphanName, OrphanFile, FPackageName::GetMapPackageExtension())))
    {
        return false;
    }
    LoadedFile = FPaths::ConvertRelativePathToFull(LoadedFile);
    OrphanFile = FPaths::ConvertRelativePathToFull(OrphanFile);

    IFileManager& Files = IFileManager::Get();
    IAssetRegistry& Registry =
        FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();

    UPackage* Package = CreatePackage(*LoadedName);
    UWorld* World = Package
        ? UWorld::CreateWorld(EWorldType::Inactive, /*bInformEngineOfWorld=*/false,
              TEXT("L_Loaded"), Package)
        : nullptr;
    if (!TestNotNull(TEXT("fixture level created"), World))
    {
        return false;
    }
    ON_SCOPE_EXIT
    {
        World->DestroyWorld(/*bInformEngineOfWorld=*/false);
        Package->SetDirtyFlag(false);
        Files.DeleteDirectory(*FPaths::GetPath(LoadedFile), /*RequireExists=*/false, /*Tree=*/true);
        Registry.ScanModifiedAssetFiles({LoadedFile, OrphanFile});
    };

    // UWorld::CreateWorld sets only RF_Transactional; SavePackage refuses an asset without the
    // top-level flags a saved map's world carries.
    World->SetFlags(RF_Public | RF_Standalone);
    FSavePackageArgs SaveArgs;
    SaveArgs.TopLevelFlags = RF_Standalone;
    SaveArgs.SaveFlags = SAVE_NoError;
    if (!TestTrue(TEXT("fixture level saved"), UPackage::SavePackage(Package, World, *LoadedFile, SaveArgs))
        || !TestEqual(TEXT("orphan copy written"),
               static_cast<int32>(Files.Copy(*OrphanFile, *LoadedFile)), static_cast<int32>(COPY_OK)))
    {
        return false;
    }
    Registry.ScanModifiedAssetFiles({OrphanFile});

    TArray<FAssetData> OrphanRows;
    Registry.GetAssetsByPackageName(FName(*OrphanName), OrphanRows, /*bIncludeOnlyOnDiskAssets=*/true);
    if (!TestTrue(TEXT("precondition: the orphan has a registry row"), OrphanRows.Num() > 0)
        || !TestNull(TEXT("precondition: the orphan package was never loaded"),
               FindPackage(nullptr, *OrphanName)))
    {
        return false;
    }

    FString Reason;

    // A loaded package keeps its file: it may be an editor world or hold unsaved data.
    TestFalse(TEXT("a loaded level's file is not removed"),
        AssetDeletePolicy::RemoveOrphanedPackageFile(LoadedName, /*bPackageWasDirtyBefore=*/false, Reason));
    TestTrue(TEXT("the loaded level's .umap is intact"), Files.FileSize(*LoadedFile) > 0);
    TestFalse(TEXT("keeping it is explained"), Reason.IsEmpty());

    // A package that was dirty before the delete keeps its file even once unloaded.
    TestFalse(TEXT("a package dirty before the delete keeps its file"),
        AssetDeletePolicy::RemoveOrphanedPackageFile(OrphanName, /*bPackageWasDirtyBefore=*/true, Reason));
    TestTrue(TEXT("the orphan .umap is intact"), Files.FileSize(*OrphanFile) > 0);
    TestFalse(TEXT("keeping it is explained"), Reason.IsEmpty());

    if (ISourceControlModule::Get().IsEnabled())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("source-control-enabled"),
            TEXT("the policy leaves files to source control, so the removal is not measured here"));
        return true;
    }

    // The engine's leftover: on disk, not in memory, clean. Removed, and its registry row with it.
    TestTrue(TEXT("an unloaded, clean package's left-over file is removed"),
        AssetDeletePolicy::RemoveOrphanedPackageFile(OrphanName, /*bPackageWasDirtyBefore=*/false, Reason));
    TestTrue(TEXT("no reason is given for a removal"), Reason.IsEmpty());
    TestTrue(TEXT("the orphan .umap is gone"), Files.FileSize(*OrphanFile) < 0);
    OrphanRows.Reset();
    Registry.GetAssetsByPackageName(FName(*OrphanName), OrphanRows, /*bIncludeOnlyOnDiskAssets=*/true);
    TestEqual(TEXT("the orphan's registry row is gone"), OrphanRows.Num(), 0);

    // Nothing left on disk: nothing to do and nothing to explain.
    TestFalse(TEXT("a package with no file reports no removal"),
        AssetDeletePolicy::RemoveOrphanedPackageFile(OrphanName, /*bPackageWasDirtyBefore=*/false, Reason));
    TestTrue(TEXT("and no reason"), Reason.IsEmpty());
    return true;
}

// ============================================================================
// A loaded level with unsaved changes is refused, forced or not
// ============================================================================

// force:true on the current editor world made ForceDeleteObjects swap to a new map first
// (ReloadEditorWorldForReferenceReplacementIfNecessary -> GEditor->NewMap), dropping that world's
// unsaved changes without a prompt. The policy now refuses with UNSAVED_CHANGES before anything is
// touched. Only the refusal is exercised: the destructive half would delete the editor world.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetDeleteDirtyEditorWorldRefusedTest,
    "PinWright.asset.delete.DirtyEditorWorldIsRefusedEvenWhenForced",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAssetDeleteDirtyEditorWorldRefusedTest::RunTest(const FString& /*Parameters*/)
{
    UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!TestNotNull(TEXT("an editor world is open"), EditorWorld))
    {
        return false;
    }
    UPackage* Package = EditorWorld->GetOutermost();
    const FString PackageName = Package->GetName();

    // Only on the suite's throwaway untitled map: should the gate regress, the force path below
    // really deletes the editor world, and that must never be a host project's map.
    if (!PackageName.StartsWith(TEXT("/Temp/")))
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("editor-world-not-untitled"),
            FString::Printf(TEXT("the editor world is '%s', not an untitled /Temp map, so a forced "
                                 "delete of it is not risked"), *PackageName));
        return true;
    }

    const bool bWasDirty = Package->IsDirty();
    Package->SetDirtyFlag(true);
    ON_SCOPE_EXIT { Package->SetDirtyFlag(bWasDirty); };

    const AssetDeletePolicy::FResult Result =
        AssetDeletePolicy::DeleteAsset(PackageName, /*bForce=*/true);

    TestTrue(TEXT("the delete is refused"), Result.bRefused);
    TestTrue(TEXT("as UNSAVED_CHANGES"), Result.bRefusedUnsavedChanges);
    TestFalse(TEXT("nothing is reported deleted"), Result.bDeleted);
    TestFalse(TEXT("the force path never ran"), Result.bForced);
    TestTrue(TEXT("the dirty world package is listed"), Result.DirtyPackages.Contains(PackageName));
    TestFalse(TEXT("the refusal explains itself"), Result.Message.IsEmpty());
    TestTrue(TEXT("the editor world is unchanged"),
        GEditor->GetEditorWorldContext().World() == EditorWorld && IsValid(EditorWorld));
    TestTrue(TEXT("its unsaved changes are still pending"), Package->IsDirty());
    return true;
}

// The gate itself: a clean loaded level and an unloaded package are not gated (they delete as
// before), a dirty loaded level is.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetDeleteDirtyWorldGateTest,
    "PinWright.asset.delete.OnlyDirtyLoadedLevelsAreGated",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAssetDeleteDirtyWorldGateTest::RunTest(const FString& /*Parameters*/)
{
    const FString Folder = FString::Printf(TEXT("%s/AssetDeleteGate_%s"),
        PinWrightSuiteMaintenance::ScratchRootPackagePath(),
        *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    const FString LevelName = Folder + TEXT("/L_Gate");

    UPackage* Package = CreatePackage(*LevelName);
    UWorld* World = Package
        ? UWorld::CreateWorld(EWorldType::Inactive, /*bInformEngineOfWorld=*/false,
              TEXT("L_Gate"), Package)
        : nullptr;
    if (!TestNotNull(TEXT("fixture level created"), World))
    {
        return false;
    }
    ON_SCOPE_EXIT
    {
        World->DestroyWorld(/*bInformEngineOfWorld=*/false);
        Package->SetDirtyFlag(false);
    };

    Package->SetDirtyFlag(false);
    TestEqual(TEXT("a clean loaded level is not gated"),
        AssetDeletePolicy::FindDirtyWorldPackages(LevelName).Num(), 0);

    Package->SetDirtyFlag(true);
    const TArray<FString> Dirty = AssetDeletePolicy::FindDirtyWorldPackages(LevelName);
    TestEqual(TEXT("a dirty loaded level is gated on its own package"), Dirty.Num(), 1);
    TestTrue(TEXT("and names it"), Dirty.Contains(LevelName));

    TestEqual(TEXT("an unloaded package is not gated"),
        AssetDeletePolicy::FindDirtyWorldPackages(Folder + TEXT("/L_NeverLoaded")).Num(), 0);
    return true;
}
