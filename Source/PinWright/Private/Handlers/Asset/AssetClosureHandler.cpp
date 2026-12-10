// Copyright (c) 2026 Alexander Penkin. MIT License.

// asset.check_closure - does a set of assets stage cleanly? Walks the cooked (Game) hard
// reference closure from the given assets and reports every package that falls outside the
// allowed roots, inside a denied root, or does not exist, plus whether each input asset is
// covered by a cook rule. Generic: the roots are the caller's, nothing project-specific here.

#include "Handlers/HandlerRegistration.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ErrorCodes.h"
#include "PinWrightHelpers.h"
#include "Utils/AssetUtils.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Dom/JsonObject.h"
#include "Engine/AssetManager.h"
#include "Misc/PackageName.h"
#include "UObject/UnrealType.h"

namespace AssetClosure
{
    // A root is matched as a folder: "/Game/Park" covers "/Game/Park" and "/Game/Park/...",
    // never "/Game/Parking".
    static bool IsUnderRoot(const FString& PackageName, const FString& Root)
    {
        return PackageName.Equals(Root, ESearchCase::IgnoreCase)
            || PackageName.StartsWith(Root + TEXT("/"), ESearchCase::IgnoreCase);
    }

    static bool ReadRoots(const FHandlerContext& Ctx, const TCHAR* Field, bool bRequired, TArray<FString>& Out)
    {
        const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
        if (!Ctx.GetRawPayload()->TryGetArrayField(Field, Values) || !Values || Values->Num() == 0)
        {
            if (bRequired)
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
                    FString::Printf(TEXT("%s must be a non-empty array of content folders such as /Game/MyLevel."), Field));
                return false;
            }
            return true;
        }
        for (int32 i = 0; i < Values->Num(); ++i)
        {
            FString Root;
            if (!(*Values)[i].IsValid() || !(*Values)[i]->TryGetString(Root) || !Root.StartsWith(TEXT("/")) || Root.Len() < 2)
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
                    FString::Printf(TEXT("%s[%d] must be a content folder starting with '/', e.g. /Game/MyLevel."), Field, i));
                return false;
            }
            Root.RemoveFromEnd(TEXT("/"));
            Out.Add(Root);
        }
        return true;
    }

    // ProjectPackagingSettings lives in DeveloperToolSettings, which this module does not link;
    // the two cook lists are read by reflection. Returns package-path prefixes (directories)
    // and exact map package names.
    static void ReadPackagingCookLists(TArray<FString>& OutDirectories, TArray<FString>& OutMaps)
    {
        UClass* SettingsClass = FindObject<UClass>(nullptr, TEXT("/Script/DeveloperToolSettings.ProjectPackagingSettings"));
        const UObject* Settings = SettingsClass ? SettingsClass->GetDefaultObject() : nullptr;
        if (!Settings)
        {
            return;
        }
        auto ReadStructStrings = [&](const TCHAR* ArrayName, const TCHAR* MemberName, TArray<FString>& Out)
        {
            const FArrayProperty* ArrayProp = FindFProperty<FArrayProperty>(SettingsClass, ArrayName);
            const FStructProperty* Inner = ArrayProp ? CastField<FStructProperty>(ArrayProp->Inner) : nullptr;
            const FStrProperty* Member = Inner ? FindFProperty<FStrProperty>(Inner->Struct, MemberName) : nullptr;
            if (!Member)
            {
                return;
            }
            FScriptArrayHelper Helper(ArrayProp, ArrayProp->ContainerPtrToValuePtr<void>(Settings));
            for (int32 i = 0; i < Helper.Num(); ++i)
            {
                FString Value = Member->GetPropertyValue_InContainer(Helper.GetRawPtr(i));
                if (Value.IsEmpty())
                {
                    continue;
                }
                // Stored as a long package path, or relative to /Game.
                if (!Value.StartsWith(TEXT("/")))
                {
                    Value = TEXT("/Game/") + Value;
                }
                Value.RemoveFromEnd(TEXT("/"));
                Out.Add(FPackageName::ObjectPathToPackageName(Value));
            }
        };
        ReadStructStrings(TEXT("DirectoriesToAlwaysCook"), TEXT("Path"), OutDirectories);
        ReadStructStrings(TEXT("MapsToCook"), TEXT("FilePath"), OutMaps);
    }

    struct FOffender
    {
        FString Reason;
        FString Root;  // the deny root that matched, for denied
        TArray<FString> ReferencedBy;
        int32 ReferencedByCount = 0;
    };
}

REGISTER_RPC_HANDLER("asset.check_closure", "asset", "Check that a set of assets stages cleanly: walk their cooked hard-reference closure (asset registry Game|Hard package dependencies, /Script skipped) and report every package that is DENIED (under a denyRoots folder, deny wins), OUTSIDE (under no allowedRoots folder) or MISSING (referenced but not on disk), each with the packages that reference it. The walk follows packages inside the allowed roots only; an offender is reported, not expanded. Each input asset also reports cookRuleCovered - whether something makes the cook pick it up on its own: an AlwaysCook asset-manager rule, a DirectoriesToAlwaysCook folder or a MapsToCook entry. pass is true when there are no offenders. Read-only; nothing is loaded.",
    RPC_PARAMS(
        RPC_PARAM_REQ("assetPaths", "path|array", "Asset or package path, or an array of them: the closure's starting points. Each must resolve to an existing package (ASSET_NOT_FOUND otherwise)."),
        RPC_PARAM_REQ("allowedRoots", "array", "Content folders the closure may live in, e.g. [\"/Game/Skatepark\", \"/Engine\"]. Matched as folders: /Game/Park covers /Game/Park/... but not /Game/Parking."),
        RPC_PARAM_OPT("denyRoots", "array", "Content folders the closure must not touch even inside an allowed root, e.g. [\"/Game/Dev\"]. Deny wins over allow."),
        RPC_PARAM_OPT("maxOffenders", "integer", "Cap on offenders[] detail rows (default 200); offenderCount is always the true total.")
    ))
{
    using namespace AssetClosure;
    const TSharedPtr<FJsonObject> Payload = Ctx.GetRawPayload();

    TArray<FString> RequestedPaths;
    {
        FString Single;
        const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
        if (Payload->TryGetStringField(TEXT("assetPaths"), Single) && !Single.IsEmpty())
        {
            RequestedPaths.Add(Single);
        }
        else if (Payload->TryGetArrayField(TEXT("assetPaths"), Values) && Values)
        {
            for (int32 i = 0; i < Values->Num(); ++i)
            {
                FString Path;
                if (!(*Values)[i].IsValid() || !(*Values)[i]->TryGetString(Path) || Path.IsEmpty())
                {
                    Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(TEXT("assetPaths[%d] must be a non-empty asset path string."), i));
                    return true;
                }
                RequestedPaths.Add(Path);
            }
        }
        if (RequestedPaths.Num() == 0)
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("assetPaths must be an asset path or a non-empty array of them."));
            return true;
        }
    }

    TArray<FString> AllowedRoots, DenyRoots;
    if (!ReadRoots(Ctx, TEXT("allowedRoots"), true, AllowedRoots) || !ReadRoots(Ctx, TEXT("denyRoots"), false, DenyRoots))
    {
        return true;
    }
    int32 MaxOffenders = 200;
    Payload->TryGetNumberField(TEXT("maxOffenders"), MaxOffenders);
    MaxOffenders = FMath::Clamp(MaxOffenders, 0, 5000);

    TArray<FName> RootPackages;
    for (const FString& Path : RequestedPaths)
    {
        const FResolvedAssetPackage Resolved = ResolveAssetPathToPackage(Path);
        if (!Resolved.bIsValid)
        {
            Ctx.SendError(ErrorCodes::ERR_ASSET_NOT_FOUND, FString::Printf(TEXT("assetPaths '%s': %s"), *Path, *Resolved.ErrorMessage));
            return true;
        }
        RootPackages.AddUnique(Resolved.PackageName);
    }

    IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry").Get();

    // Classifies a package once; returns the offence reason (empty when clean).
    TMap<FName, FString> Classification;
    TMap<FName, FString> DenyRootFor;
    auto Classify = [&](FName Package) -> const FString&
    {
        if (const FString* Known = Classification.Find(Package))
        {
            return *Known;
        }
        const FString Name = Package.ToString();
        FString Reason;
        for (const FString& Root : DenyRoots)
        {
            if (IsUnderRoot(Name, Root))
            {
                Reason = TEXT("denied");
                DenyRootFor.Add(Package, Root);
                break;
            }
        }
        if (Reason.IsEmpty() && !AllowedRoots.ContainsByPredicate([&](const FString& Root) { return IsUnderRoot(Name, Root); }))
        {
            Reason = TEXT("outside");
        }
        if (Reason.IsEmpty() && !FindPackage(nullptr, *Name) && !FPackageName::DoesPackageExist(Name))
        {
            Reason = TEXT("missing");
        }
        return Classification.Add(Package, Reason);
    };

    TMap<FName, FOffender> Offenders;
    TArray<FName> OffenderOrder;
    TSet<FName> Visited;
    TArray<FName> Queue;
    auto Note = [&](FName Package, FName Referrer)
    {
        const FString& Reason = Classify(Package);
        if (!Reason.IsEmpty())
        {
            FOffender* Offender = Offenders.Find(Package);
            if (!Offender)
            {
                Offender = &Offenders.Add(Package);
                Offender->Reason = Reason;
                if (const FString* Root = DenyRootFor.Find(Package)) { Offender->Root = *Root; }
                OffenderOrder.Add(Package);
            }
            if (!Referrer.IsNone())
            {
                ++Offender->ReferencedByCount;
                if (Offender->ReferencedBy.Num() < 8) { Offender->ReferencedBy.Add(Referrer.ToString()); }
            }
            return;  // reported, not expanded
        }
        if (!Visited.Contains(Package))
        {
            Visited.Add(Package);
            Queue.Add(Package);
        }
    };

    for (const FName& Root : RootPackages)
    {
        Note(Root, NAME_None);
    }
    const UE::AssetRegistry::FDependencyQuery GameHard(
        UE::AssetRegistry::EDependencyQuery::Game | UE::AssetRegistry::EDependencyQuery::Hard);
    for (int32 Head = 0; Head < Queue.Num(); ++Head)
    {
        const FName Package = Queue[Head];
        TArray<FName> Dependencies;
        Registry.GetDependencies(Package, Dependencies, UE::AssetRegistry::EDependencyCategory::Package, GameHard);
        for (const FName& Dependency : Dependencies)
        {
            if (Dependency.ToString().StartsWith(TEXT("/Script/")))
            {
                continue;  // native code, not content
            }
            Note(Dependency, Package);
        }
    }

    // Cook coverage of each input: does something make the cook pick it up on its own?
    TArray<FString> AlwaysCookDirs, MapsToCook;
    ReadPackagingCookLists(AlwaysCookDirs, MapsToCook);
    const UEnum* CookRuleEnum = StaticEnum<EPrimaryAssetCookRule>();
    TArray<TSharedPtr<FJsonValue>> RootsJson;
    int32 UncoveredRoots = 0;
    for (const FName& Root : RootPackages)
    {
        const FString Name = Root.ToString();
        TSharedPtr<FJsonObject> RootJson = MakeShared<FJsonObject>();
        RootJson->SetStringField(TEXT("package"), Name);
        FString CoveredBy;
        if (UAssetManager::IsInitialized())
        {
            const EPrimaryAssetCookRule Rule = UAssetManager::Get().GetPackageCookRule(Root);
            RootJson->SetStringField(TEXT("cookRule"), CookRuleEnum
                ? CookRuleEnum->GetNameStringByValue(static_cast<int64>(Rule)) : FString::FromInt(static_cast<int32>(Rule)));
            if (Rule == EPrimaryAssetCookRule::AlwaysCook)
            {
                CoveredBy = TEXT("assetManagerAlwaysCook");
            }
        }
        for (const FString& Dir : AlwaysCookDirs)
        {
            if (CoveredBy.IsEmpty() && IsUnderRoot(Name, Dir))
            {
                CoveredBy = FString::Printf(TEXT("directoriesToAlwaysCook:%s"), *Dir);
            }
        }
        if (CoveredBy.IsEmpty() && MapsToCook.ContainsByPredicate([&](const FString& Map) { return Map.Equals(Name, ESearchCase::IgnoreCase); }))
        {
            CoveredBy = TEXT("mapsToCook");
        }
        RootJson->SetBoolField(TEXT("cookRuleCovered"), !CoveredBy.IsEmpty());
        if (!CoveredBy.IsEmpty())
        {
            RootJson->SetStringField(TEXT("coveredBy"), CoveredBy);
        }
        else
        {
            ++UncoveredRoots;
        }
        RootsJson.Add(MakeShared<FJsonValueObject>(RootJson));
    }

    int32 Denied = 0, Outside = 0, Missing = 0;
    TArray<TSharedPtr<FJsonValue>> OffendersJson;
    for (const FName& Package : OffenderOrder)
    {
        const FOffender& Offender = Offenders[Package];
        Denied += Offender.Reason == TEXT("denied") ? 1 : 0;
        Outside += Offender.Reason == TEXT("outside") ? 1 : 0;
        Missing += Offender.Reason == TEXT("missing") ? 1 : 0;
        if (OffendersJson.Num() >= MaxOffenders)
        {
            continue;
        }
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        Row->SetStringField(TEXT("package"), Package.ToString());
        Row->SetStringField(TEXT("reason"), Offender.Reason);
        if (!Offender.Root.IsEmpty())
        {
            Row->SetStringField(TEXT("denyRoot"), Offender.Root);
        }
        TArray<TSharedPtr<FJsonValue>> Refs;
        for (const FString& Ref : Offender.ReferencedBy) { Refs.Add(MakeShared<FJsonValueString>(Ref)); }
        Row->SetArrayField(TEXT("referencedBy"), Refs);
        Row->SetNumberField(TEXT("referencedByCount"), Offender.ReferencedByCount);
        OffendersJson.Add(MakeShared<FJsonValueObject>(Row));
    }

    TSharedPtr<FJsonObject> Resp = MakeShared<FJsonObject>();
    Resp->SetBoolField(TEXT("pass"), OffenderOrder.Num() == 0);
    Resp->SetNumberField(TEXT("packagesInClosure"), Visited.Num());
    Resp->SetNumberField(TEXT("offenderCount"), OffenderOrder.Num());
    Resp->SetNumberField(TEXT("deniedCount"), Denied);
    Resp->SetNumberField(TEXT("outsideCount"), Outside);
    Resp->SetNumberField(TEXT("missingCount"), Missing);
    Resp->SetArrayField(TEXT("offenders"), OffendersJson);
    Resp->SetBoolField(TEXT("offendersTruncated"), OffendersJson.Num() < OffenderOrder.Num());
    Resp->SetArrayField(TEXT("roots"), RootsJson);
    Resp->SetBoolField(TEXT("cookRuleCovered"), UncoveredRoots == 0);
    Ctx.SendSuccess(Resp);
    return true;
}
