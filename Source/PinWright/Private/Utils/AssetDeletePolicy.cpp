// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Utils/AssetDeletePolicy.h"

#include "Utils/AssetUtils.h"
#include "PinWrightSubsystem.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AutoReimport/AssetSourceFilenameCache.h"
#include "EditorAssetLibrary.h"
#include "Compat/EngineVersionCompat.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/FileManager.h"
#include "ISourceControlModule.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "ObjectTools.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
// WeakObjectPtrTemplates.h declares TWeakObjectPtr but not its base FWeakObjectPtr; a
// strict-includes compile of this TU fails without the base header (same reason as
// Utils/PackageDirtyUtils.h).
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

// File-scope helper names are prefixed because Unity merges translation units.

// /Game/Foo/Bar.Bar -> /Game/Foo/Bar. Both forms reach the delete verbs.
static FString AssetDeletePolicy_PackageNameOf(const FString& AssetPath)
{
    FString PackageName = AssetPath;
    int32 DotIndex;
    if (PackageName.FindChar(TEXT('.'), DotIndex))
    {
        PackageName = PackageName.Left(DotIndex);
    }
    return PackageName;
}

// Names of every loaded package currently flagged dirty. Used only to bracket the force
// path, whose collateral the engine otherwise discards.
static void AssetDeletePolicy_CollectDirtyPackages(TSet<FString>& Out)
{
    for (TObjectIterator<UPackage> It; It; ++It)
    {
        if (IsValid(*It) && It->IsDirty())
        {
            Out.Add(It->GetName());
        }
    }
}

// Registry referencers of PackageName, self excluded, capped.
static void AssetDeletePolicy_CollectOnDiskReferencers(const FString& PackageName,
                                                      TArray<FString>& Out)
{
    IAssetRegistry& Registry =
        FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();

    TArray<FName> Referencers;
    Registry.GetReferencers(
        FName(*PackageName),
        Referencers,
        UE::AssetRegistry::EDependencyCategory::Package,
        UE::AssetRegistry::FDependencyQuery());

    for (const FName& Ref : Referencers)
    {
        const FString RefStr = Ref.ToString();
        if (RefStr == PackageName || Out.Num() >= AssetDeletePolicy::MaxReportedReferencers)
        {
            continue;
        }
        Out.AddUnique(RefStr);
    }
}

// Live holders of Asset, using the engine's own predicate over the ASSET OBJECT. This is
// the same call FAssetDeleteModel just made to refuse the delete, so the set reported is
// the set that blocked it. bInRequireReferencingProperties stays false: only the referencer
// objects are needed, and passing true re-runs the whole graph walk through IsReferenced()
// to fill in FProperty lists no payload here reports.
//
// A full FReferencerFinder walk over every live UObject - callers must keep it on the
// refusal path.
static void AssetDeletePolicy_CollectInMemoryReferencers(UObject* Asset, TArray<FString>& Out,
                                                        bool& bOutReferencedByUndo)
{
    if (!Asset)
    {
        return;
    }

    FReferencerInformationList Refs;
    bool bIsReferenced = false;
    ObjectTools::GatherObjectReferencersForDeletion(
        Asset, bIsReferenced, bOutReferencedByUndo, &Refs,
        /*bInRequireReferencingProperties=*/false);

    for (const FReferencerInformation& Ref : Refs.ExternalReferences)
    {
        if (Ref.Referencer && Out.Num() < AssetDeletePolicy::MaxReportedReferencers)
        {
            Out.AddUnique(Ref.Referencer->GetPathName());
        }
    }
}

// Shared refusal wording. Names what was NOT done as plainly as what was, because the whole
// point of the refusal is that the caller's referencers are still intact.
static FString AssetDeletePolicy_RefusalMessage(const FString& Subject, int32 OnDiskCount,
                                                int32 InMemoryCount, bool bReferencedByUndo)
{
    FString Message = FString::Printf(
        TEXT("'%s' is still referenced, so it was not deleted and nothing was changed: ")
        TEXT("%d package(s) reference it on disk and %d live object(s) hold it in memory. "),
        *Subject, OnDiskCount, InMemoryCount);

    if (OnDiskCount == 0 && InMemoryCount == 0)
    {
        Message = FString::Printf(
            TEXT("'%s' was not deleted and nothing was changed: the engine's safe delete ")
            TEXT("declined it and named no referencer. An open asset editor, a read-only ")
            TEXT("file, a level still using it, or an asset-registry scan in progress are ")
            TEXT("the causes that produce no referencer list. "),
            *Subject);
    }
    else if (bReferencedByUndo)
    {
        Message += TEXT("The transaction buffer is one of the holders (editor.undo history). ");
    }

    Message += TEXT(
        "Repoint or delete the referencers first, or pass force:true to delete anyway - "
        "force nulls every in-memory pointer to this asset editor-wide, irreversibly and "
        "without a transaction, and the .uasset can still survive that, leaving the "
        "referencers broken.");
    return Message;
}

void AssetDeletePolicy::DrainSourceFilenameCache()
{
#if !UE_VERSION_NEWER_THAN_OR_EQUAL(5, 8, 0)
    IAssetRegistry& Registry =
        FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    FAssetSourceFilenameCache::Get().GetAssetsPertainingToFile(Registry, FString());
#endif
}

TArray<FString> AssetDeletePolicy::FindDirtyWorldPackages(const FString& PackageName)
{
    TArray<FString> Dirty;
    UPackage* Package = FindPackage(nullptr, *AssetDeletePolicy_PackageNameOf(PackageName));
    const UWorld* World = Package ? UWorld::FindWorldInPackage(Package) : nullptr;
    if (!World)
    {
        return Dirty;
    }

    TArray<const ULevel*> Levels;
    Levels.Add(World->PersistentLevel);
    for (const ULevelStreaming* Streaming : World->GetStreamingLevels())
    {
        if (Streaming && Streaming->GetLoadedLevel())
        {
            Levels.AddUnique(Streaming->GetLoadedLevel());
        }
    }

    const auto AddIfDirty = [&Dirty](const UPackage* Candidate)
        {
            if (Candidate && Candidate->IsDirty())
            {
                Dirty.AddUnique(Candidate->GetName());
            }
        };
    for (const ULevel* Level : Levels)
    {
        if (!Level)
        {
            continue;
        }
        AddIfDirty(Level->GetOutermost());
        for (const AActor* Actor : Level->Actors)
        {
            if (Actor)
            {
                AddIfDirty(Actor->GetExternalPackage());
            }
        }
    }
    Dirty.Sort();
    return Dirty;
}

// The UNSAVED_CHANGES refusal, shared by both entry points. True when Result was filled.
static bool AssetDeletePolicy_RefuseDirtyWorlds(const FString& Subject,
                                               const TArray<FString>& PackageNames,
                                               AssetDeletePolicy::FResult& Result)
{
    for (const FString& Name : PackageNames)
    {
        for (const FString& Dirty : AssetDeletePolicy::FindDirtyWorldPackages(Name))
        {
            Result.DirtyPackages.AddUnique(Dirty);
        }
    }
    if (Result.DirtyPackages.IsEmpty())
    {
        return false;
    }
    Result.bRefused = true;
    Result.bRefusedUnsavedChanges = true;
    Result.Message = FString::Printf(
        TEXT("'%s' is a loaded level with unsaved changes in %s, so it was not deleted and nothing ")
        TEXT("was changed. Deleting it would drop those changes (force-deleting the current editor ")
        TEXT("world swaps to a new map first, without a prompt). Save them (level.save), or delete ")
        TEXT("with asset.delete discard:true to drop them."),
        *Subject, *FString::Join(Result.DirtyPackages, TEXT(", ")));
    return true;
}

bool AssetDeletePolicy::RemoveOrphanedPackageFile(const FString& PackageName,
                                                  bool bPackageWasDirtyBefore,
                                                  FString& OutKeptReason)
{
    OutKeptReason.Reset();

    FString Filename;
    if (!FPackageName::DoesPackageExist(PackageName, &Filename))
    {
        return false;
    }
    Filename = FPaths::ConvertRelativePathToFull(Filename);

    // Checked in this order so the reason names the first rule that keeps the file.
    if (bPackageWasDirtyBefore)
    {
        OutKeptReason = TEXT("the package held unsaved changes before the delete, so its file was kept");
        return false;
    }
    const UPackage* Package = FindPackage(nullptr, *PackageName);
    if (Package && IsValid(Package))
    {
        OutKeptReason = TEXT("the package is still loaded; inMemoryReferencers names what holds it");
        return false;
    }
    if (ISourceControlModule::Get().IsEnabled())
    {
        OutKeptReason = TEXT("source control is enabled; delete the file through it");
        return false;
    }
    if (!IFileManager::Get().Delete(*Filename, /*RequireExists=*/false, /*EvenReadOnly=*/false,
                                    /*Quiet=*/true))
    {
        OutKeptReason = TEXT("the file could not be removed (read-only or locked)");
        return false;
    }

    IAssetRegistry& Registry =
        FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    Registry.ScanModifiedAssetFiles({Filename});

    UE_LOG(LogPinWrightSubsystem, Log,
           TEXT("AssetDeletePolicy: the engine reported '%s' deleted but left '%s' with the package "
                "no longer loaded; removed the file."),
           *PackageName, *Filename);
    return true;
}

AssetDeletePolicy::FResult AssetDeletePolicy::DeleteAsset(const FString& AssetPath, bool bForce,
                                                         bool bDiscardUnsaved)
{
    FResult Result;

    // Measured before anything below can load the package: a package not in memory has no
    // unsaved changes, and one that was dirty must keep its file unless the caller discards them.
    const FString PackageName = AssetDeletePolicy_PackageNameOf(AssetPath);
    const UPackage* PackageBefore = FindPackage(nullptr, *PackageName);
    const bool bDirtyBefore = PackageBefore && PackageBefore->IsDirty() && !bDiscardUnsaved;

    if (!bDiscardUnsaved && AssetDeletePolicy_RefuseDirtyWorlds(AssetPath, {PackageName}, Result))
    {
        return Result;
    }

    if (bForce)
    {
        Result.bForced = true;

        TSet<FString> DirtyBefore;
        AssetDeletePolicy_CollectDirtyPackages(DirtyBefore);

        // The engine's force path, unchanged: UEditorAssetLibrary::DeleteAsset ->
        // UEditorAssetSubsystem::DeleteAsset -> ObjectTools::ForceDeleteObjects.
        Result.bDeleted = UEditorAssetLibrary::DeleteAsset(AssetPath);

        TSet<FString> DirtyAfter;
        AssetDeletePolicy_CollectDirtyPackages(DirtyAfter);
        for (const FString& Name : DirtyAfter)
        {
            if (!DirtyBefore.Contains(Name))
            {
                Result.DirtiedPackages.Add(Name);
            }
        }
        Result.DirtiedPackages.Sort();
        if (Result.bDeleted)
        {
            Result.bOrphanFileRemoved =
                RemoveOrphanedPackageFile(PackageName, bDirtyBefore, Result.OrphanFileKeptReason);
        }
        return Result;
    }

    UObject* Asset = ResolveAsset(AssetPath, /*bLoadObject=*/true).Object;
    if (!Asset)
    {
        Result.Message = FString::Printf(
            TEXT("'%s' could not be loaded, so nothing was deleted."), *AssetPath);
        return Result;
    }

    // Held weakly across the call: ObjectTools::DeleteObjects runs a CollectGarbage of its
    // own, and on the success path Asset is destroyed by it.
    const TWeakObjectPtr<UObject> WeakAsset(Asset);

    TArray<UObject*> ObjectsToDelete;
    ObjectsToDelete.Add(Asset);

    // CancelNotAllowed: an RPC has no user at the progress dialog, so consulting
    // GWarn->ReceivedUserCancel() could only ever produce a spurious abort.
    DrainSourceFilenameCache();
    const int32 NumDeleted = ObjectTools::DeleteObjects(
        ObjectsToDelete, /*bShowConfirmation=*/false,
        ObjectTools::EAllowCancelDuringDelete::CancelNotAllowed);
    if (NumDeleted > 0)
    {
        Result.bDeleted = true;
        Result.bOrphanFileRemoved =
            RemoveOrphanedPackageFile(PackageName, bDirtyBefore, Result.OrphanFileKeptReason);
        return Result;
    }

    // Refused, having mutated nothing. Name the holders so the caller can release them or
    // opt into force. Both walks run ONLY here.
    Result.bRefused = true;
    AssetDeletePolicy_CollectOnDiskReferencers(PackageName, Result.OnDiskReferencers);
    AssetDeletePolicy_CollectInMemoryReferencers(
        WeakAsset.Get(), Result.InMemoryReferencers, Result.bReferencedByUndo);
    Result.Message = AssetDeletePolicy_RefusalMessage(
        AssetPath, Result.OnDiskReferencers.Num(), Result.InMemoryReferencers.Num(),
        Result.bReferencedByUndo);
    return Result;
}

AssetDeletePolicy::FResult AssetDeletePolicy::DeleteDirectory(const FString& DirectoryPath,
                                                             bool bForce, bool bDiscardUnsaved)
{
    FResult Result;

    if (!bDiscardUnsaved)
    {
        TArray<FString> Contained;
        GetAssetPathsUnderDirectory(DirectoryPath, /*bRecursive=*/true, Contained);
        for (FString& Path : Contained)
        {
            Path = AssetDeletePolicy_PackageNameOf(Path);
        }
        if (AssetDeletePolicy_RefuseDirtyWorlds(DirectoryPath, Contained, Result))
        {
            return Result;
        }
    }

    if (bForce)
    {
        Result.bForced = true;

        TSet<FString> DirtyBefore;
        AssetDeletePolicy_CollectDirtyPackages(DirtyBefore);

        Result.bDeleted = UEditorAssetLibrary::DeleteDirectory(DirectoryPath);

        TSet<FString> DirtyAfter;
        AssetDeletePolicy_CollectDirtyPackages(DirtyAfter);
        for (const FString& Name : DirtyAfter)
        {
            if (!DirtyBefore.Contains(Name))
            {
                Result.DirtiedPackages.Add(Name);
            }
        }
        Result.DirtiedPackages.Sort();
        return Result;
    }

    // Gate the contents first. Calling UEditorAssetLibrary::DeleteDirectory up front would
    // force-delete everything inside the folder before anything could be checked.
    TArray<FString> Contents;
    if (!GetAssetPathsUnderDirectory(DirectoryPath, /*bRecursive=*/true, Contents))
    {
        Result.bRefused = true;
        Result.Message = FString::Printf(
            TEXT("Could not enumerate assets under '%s'; directory delete was refused."),
            *DirectoryPath);
        return Result;
    }

    TArray<UObject*> ObjectsToDelete;
    for (const FString& ContainedPath : Contents)
    {
        if (UObject* Asset = ResolveAsset(ContainedPath, /*bLoadObject=*/true).Object)
        {
            ObjectsToDelete.Add(Asset);
        }
    }

    // Weak copies survive DeleteObjects' internal CollectGarbage; the raw array does not.
    TArray<TWeakObjectPtr<UObject>> WeakContents;
    for (UObject* Asset : ObjectsToDelete)
    {
        WeakContents.Add(Asset);
    }

    if (ObjectsToDelete.Num() > 0)
    {
        DrainSourceFilenameCache();
        ObjectTools::DeleteObjects(ObjectsToDelete, /*bShowConfirmation=*/false,
            ObjectTools::EAllowCancelDuringDelete::CancelNotAllowed);
    }

    TArray<FString> Remaining;
    if (!GetAssetPathsUnderDirectory(DirectoryPath, /*bRecursive=*/true, Remaining))
    {
        Result.bRefused = true;
        Result.Message = FString::Printf(
            TEXT("Could not verify assets under '%s' after deletion; directory removal was "
                 "refused."),
            *DirectoryPath);
        return Result;
    }
    if (Remaining.Num() == 0)
    {
        // Empty now, so DeleteDirectory's own ForceDeleteObjects has nothing to force: it
        // only clears the registry path and removes the directory from disk.
        Result.bDeleted = UEditorAssetLibrary::DeleteDirectory(DirectoryPath);
        return Result;
    }

    // Something survived. Do NOT fall through to DeleteDirectory - it would force-delete
    // exactly the survivors this gate refused.
    Result.bRefused = true;
    for (const FString& SurvivorPath : Remaining)
    {
        AssetDeletePolicy_CollectOnDiskReferencers(
            AssetDeletePolicy_PackageNameOf(SurvivorPath), Result.OnDiskReferencers);
    }
    for (const TWeakObjectPtr<UObject>& WeakAsset : WeakContents)
    {
        bool bReferencedByUndo = false;
        AssetDeletePolicy_CollectInMemoryReferencers(
            WeakAsset.Get(), Result.InMemoryReferencers, bReferencedByUndo);
        Result.bReferencedByUndo = Result.bReferencedByUndo || bReferencedByUndo;
    }
    Result.Message = AssetDeletePolicy_RefusalMessage(
        DirectoryPath, Result.OnDiskReferencers.Num(), Result.InMemoryReferencers.Num(),
        Result.bReferencedByUndo);
    Result.Message += FString::Printf(
        TEXT(" %d asset(s) under this folder were kept; a folder is gated as one batch, so "
             "name individual paths to delete the rest."), Remaining.Num());
    return Result;
}
