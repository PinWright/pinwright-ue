// Copyright (c) 2026 Alexander Penkin. MIT License.

// niagara.create_effect_type / niagara.set_effect_type: UNiagaraEffectType assets (per-quality
// distance and instance culling, cull reaction, significance) and their assignment to a system.

#include "Handlers/HandlerRegistration.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ErrorCodes.h"
#include "Handlers/PackagePathCompose.h"
#include "PinWrightHelpers.h"
#include "Utils/AssetUtils.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Dom/JsonObject.h"
#include "Misc/PackageName.h"
#include "NiagaraEffectType.h"
#include "NiagaraPlatformSet.h"
#include "NiagaraSettings.h"
#include "NiagaraSystem.h"
#include "UObject/Package.h"

namespace NiagaraEffectTypeHandlerHelpers
{
    struct FEnumName
    {
        const TCHAR* Name;
        int32 Value;
    };

    // Engine identifiers plus the editor's display names (Kill, Kill and Clear, Asleep, ...).
    static const FEnumName CullReactions[] = {
        {TEXT("Deactivate"), (int32)ENiagaraCullReaction::Deactivate},
        {TEXT("Kill"), (int32)ENiagaraCullReaction::Deactivate},
        {TEXT("DeactivateImmediate"), (int32)ENiagaraCullReaction::DeactivateImmediate},
        {TEXT("KillAndClear"), (int32)ENiagaraCullReaction::DeactivateImmediate},
        {TEXT("DeactivateResume"), (int32)ENiagaraCullReaction::DeactivateResume},
        {TEXT("Asleep"), (int32)ENiagaraCullReaction::DeactivateResume},
        {TEXT("DeactivateImmediateResume"), (int32)ENiagaraCullReaction::DeactivateImmediateResume},
        {TEXT("AsleepAndClear"), (int32)ENiagaraCullReaction::DeactivateImmediateResume},
        {TEXT("PauseResume"), (int32)ENiagaraCullReaction::PauseResume},
        {TEXT("Pause"), (int32)ENiagaraCullReaction::PauseResume},
    };
    static const FEnumName UpdateFrequencies[] = {
        {TEXT("SpawnOnly"), (int32)ENiagaraScalabilityUpdateFrequency::SpawnOnly},
        {TEXT("Low"), (int32)ENiagaraScalabilityUpdateFrequency::Low},
        {TEXT("Medium"), (int32)ENiagaraScalabilityUpdateFrequency::Medium},
        {TEXT("High"), (int32)ENiagaraScalabilityUpdateFrequency::High},
        {TEXT("Continuous"), (int32)ENiagaraScalabilityUpdateFrequency::Continuous},
    };

    template <int32 N>
    static bool ParseEnum(const FString& In, const FEnumName (&Table)[N], int32& Out)
    {
        const FString Key = In.Replace(TEXT(" "), TEXT("")).Replace(TEXT("_"), TEXT(""));
        for (const FEnumName& Entry : Table)
        {
            if (Key.Equals(Entry.Name, ESearchCase::IgnoreCase))
            {
                Out = Entry.Value;
                return true;
            }
        }
        return false;
    }

    template <int32 N>
    static FString EnumName(int32 Value, const FEnumName (&Table)[N])
    {
        for (const FEnumName& Entry : Table)
        {
            if (Entry.Value == Value)
            {
                return Entry.Name;
            }
        }
        return FString::FromInt(Value);
    }

    template <int32 N>
    static FString EnumChoices(const FEnumName (&Table)[N])
    {
        TArray<FString> Names;
        for (const FEnumName& Entry : Table)
        {
            Names.Add(Entry.Name);
        }
        return FString::Join(Names, TEXT(", "));
    }

    // Niagara quality level names come from project settings (Low..Cinematic by default).
    static TArray<FString> QualityLevelNames()
    {
        TArray<FString> Names;
        for (const FText& Text : GetDefault<UNiagaraSettings>()->QualityLevels)
        {
            Names.Add(Text.ToString());
        }
        return Names;
    }

    // "quality" is a name, an index, or an array of either; absent means every quality level.
    static bool ParseQualityMask(const TSharedPtr<FJsonValue>& Value, int32& OutMask, FString& OutError)
    {
        OutMask = 0;
        if (!Value.IsValid())
        {
            return true;
        }
        const TArray<FString> Names = QualityLevelNames();
        TArray<TSharedPtr<FJsonValue>> Items;
        if (Value->Type == EJson::Array)
        {
            Items = Value->AsArray();
        }
        else
        {
            Items.Add(Value);
        }
        for (const TSharedPtr<FJsonValue>& Item : Items)
        {
            int32 Level = INDEX_NONE;
            if (Item->Type == EJson::Number)
            {
                Level = static_cast<int32>(Item->AsNumber());
            }
            else
            {
                const FString Name = Item->AsString();
                Level = Names.IndexOfByPredicate([&Name](const FString& N) { return N.Equals(Name, ESearchCase::IgnoreCase); });
            }
            if (Level < 0 || Level >= FMath::Max(Names.Num(), 1) || Level > 30)
            {
                OutError = FString::Printf(TEXT("Unknown quality level '%s'; this project's levels are %s (or 0..%d)"),
                    *Item->AsString(), *FString::Join(Names, TEXT(", ")), Names.Num() - 1);
                return false;
            }
            OutMask |= FNiagaraPlatformSet::CreateQualityLevelMask(Level);
        }
        return true;
    }

    static TArray<FString> MaskToNames(int32 Mask)
    {
        const TArray<FString> Names = QualityLevelNames();
        TArray<FString> Out;
        const int32 Full = Names.Num() > 0 ? (1 << Names.Num()) - 1 : 0;
        if (Mask == 0 || (Full != 0 && (Mask & Full) == Full))
        {
            Out.Add(TEXT("all"));
            return Out;
        }
        for (int32 Level = 0; Level < FMath::Max(Names.Num(), 1); ++Level)
        {
            if (Mask & (1 << Level))
            {
                Out.Add(Names.IsValidIndex(Level) ? Names[Level] : FString::FromInt(Level));
            }
        }
        return Out;
    }

    static TArray<TSharedPtr<FJsonValue>> ToJsonStrings(const TArray<FString>& In)
    {
        TArray<TSharedPtr<FJsonValue>> Out;
        for (const FString& S : In)
        {
            Out.Add(MakeShared<FJsonValueString>(S));
        }
        return Out;
    }

    // Read back from the asset, so the response reports what is stored, not what was asked.
    static TSharedPtr<FJsonObject> DescribeEffectType(const UNiagaraEffectType& EffectType)
    {
        TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
        Out->SetStringField(TEXT("effectTypePath"), EffectType.GetPathName());
        Out->SetStringField(TEXT("cullReaction"), EnumName((int32)EffectType.CullReaction, CullReactions));
        Out->SetStringField(TEXT("updateFrequency"), EnumName((int32)EffectType.UpdateFrequency, UpdateFrequencies));
        Out->SetBoolField(TEXT("allowCullingForLocalPlayers"), EffectType.bAllowCullingForLocalPlayers);
        const UNiagaraSignificanceHandler* Handler = EffectType.GetSignificanceHandler();
        Out->SetStringField(TEXT("significance"), Handler ? Handler->GetClass()->GetName() : TEXT("none"));
        TArray<TSharedPtr<FJsonValue>> Rows;
        for (const FNiagaraSystemScalabilitySettings& S : EffectType.GetSystemScalabilitySettings().Settings)
        {
            TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
            Row->SetArrayField(TEXT("quality"), ToJsonStrings(MaskToNames(S.Platforms.QualityLevelMask)));
            if (S.bCullByDistance) { Row->SetNumberField(TEXT("maxDistance"), S.MaxDistance); }
            if (S.bCullMaxInstanceCount) { Row->SetNumberField(TEXT("maxInstances"), S.MaxInstances); }
            if (S.bCullPerSystemMaxInstanceCount) { Row->SetNumberField(TEXT("maxSystemInstances"), S.MaxSystemInstances); }
            if (S.VisibilityCulling.bCullWhenNotRendered)
            {
                Row->SetNumberField(TEXT("maxTimeWithoutRender"), S.VisibilityCulling.MaxTimeWithoutRender);
            }
            if (S.VisibilityCulling.bCullByViewFrustum)
            {
                Row->SetNumberField(TEXT("maxTimeOutsideViewFrustum"), S.VisibilityCulling.MaxTimeOutsideViewFrustum);
            }
            Rows.Add(MakeShared<FJsonValueObject>(Row));
        }
        Out->SetArrayField(TEXT("systemScalability"), Rows);
        TArray<TSharedPtr<FJsonValue>> EmitterRows;
        for (const FNiagaraEmitterScalabilitySettings& S : EffectType.GetEmitterScalabilitySettings().Settings)
        {
            TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
            Row->SetArrayField(TEXT("quality"), ToJsonStrings(MaskToNames(S.Platforms.QualityLevelMask)));
            if (S.bScaleSpawnCount) { Row->SetNumberField(TEXT("spawnCountScale"), S.SpawnCountScale); }
            EmitterRows.Add(MakeShared<FJsonValueObject>(Row));
        }
        Out->SetArrayField(TEXT("emitterScalability"), EmitterRows);
        return Out;
    }
}

REGISTER_RPC_HANDLER("niagara.create_effect_type", "niagara",
    "Create a UNiagaraEffectType asset (scalability shared by every system that uses it): per-quality distance / instance-count / visibility culling, spawn-count scale, cull reaction, update frequency and significance handler. Assign it with niagara.set_effect_type.",
    RPC_PARAMS(
        RPC_PARAM_REQ("name", "string", "Bare asset name"),
        RPC_PARAM_REQ("savePath", "path", "Content folder to save the effect type in"),
        RPC_PARAM_DEF("cullReaction", "string", "What a culled system does: Deactivate (Kill), DeactivateImmediate (KillAndClear), DeactivateResume (Asleep), DeactivateImmediateResume (AsleepAndClear) or PauseResume (Pause).", "DeactivateImmediate"),
        RPC_PARAM_DEF("updateFrequency", "string", "How often scalability is re-checked: SpawnOnly, Low (1 s), Medium (0.5 s), High (0.25 s) or Continuous.", "SpawnOnly"),
        RPC_PARAM_DEF("significance", "string", "Significance handler used by instance-count culling: distance (closest to a camera wins), age (newest wins) or none.", "distance"),
        RPC_PARAM_DEF("allowCullingForLocalPlayers", "boolean", "Allow culling of effects owned by / attached to a locally controlled pawn.", "false"),
        RPC_PARAM_OPT("qualityLevels", "array", "One object per scalability row: {quality: name | index | [names] (omit = every level), maxDistance (cm), maxInstances (all systems of this type), maxSystemInstances (per system), maxTimeWithoutRender (s), maxTimeOutsideViewFrustum (s), spawnCountScale (emitter spawn multiplier)}. Only the given limits are enabled. Omitted: no culling rows (engine default).")
    ))
{
    using namespace NiagaraEffectTypeHandlerHelpers;
    FString Name;
    FString SavePath;
    if (!Ctx.RequireString(TEXT("name"), Name) || !Ctx.RequireString(TEXT("savePath"), SavePath))
    {
        return true;
    }

    int32 CullReaction = (int32)ENiagaraCullReaction::DeactivateImmediate;
    if (!ParseEnum(Ctx.GetString(TEXT("cullReaction"), TEXT("DeactivateImmediate")), CullReactions, CullReaction))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("cullReaction must be one of ") + EnumChoices(CullReactions));
        return true;
    }
    int32 UpdateFrequency = (int32)ENiagaraScalabilityUpdateFrequency::SpawnOnly;
    if (!ParseEnum(Ctx.GetString(TEXT("updateFrequency"), TEXT("SpawnOnly")), UpdateFrequencies, UpdateFrequency))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("updateFrequency must be one of ") + EnumChoices(UpdateFrequencies));
        return true;
    }
    const FString Significance = Ctx.GetString(TEXT("significance"), TEXT("distance")).ToLower();
    if (Significance != TEXT("distance") && Significance != TEXT("age") && Significance != TEXT("none"))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("significance must be distance, age or none"));
        return true;
    }

    // Parse every row before creating anything, so a bad row leaves no half-made asset.
    TArray<FNiagaraSystemScalabilitySettings> SystemRows;
    TArray<FNiagaraEmitterScalabilitySettings> EmitterRows;
    if (const TArray<TSharedPtr<FJsonValue>>* Levels = Ctx.GetArray(TEXT("qualityLevels")))
    {
        for (int32 i = 0; i < Levels->Num(); ++i)
        {
            const TSharedPtr<FJsonObject> Row = (*Levels)[i].IsValid() ? (*Levels)[i]->AsObject() : nullptr;
            if (!Row.IsValid())
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(TEXT("qualityLevels[%d] is not an object"), i));
                return true;
            }
            static const TSet<FString> Known = {TEXT("quality"), TEXT("maxDistance"), TEXT("maxInstances"),
                TEXT("maxSystemInstances"), TEXT("maxTimeWithoutRender"), TEXT("maxTimeOutsideViewFrustum"), TEXT("spawnCountScale")};
            for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : Row->Values)
            {
                if (!Known.Contains(Field.Key))
                {
                    Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
                        TEXT("qualityLevels[%d] has unknown key '%s'; known: %s"), i, *Field.Key,
                        *FString::Join(Known.Array(), TEXT(", "))));
                    return true;
                }
            }
            int32 Mask = 0;
            FString Error;
            if (!ParseQualityMask(Row->TryGetField(TEXT("quality")), Mask, Error))
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(TEXT("qualityLevels[%d]: %s"), i, *Error));
                return true;
            }
            FNiagaraSystemScalabilitySettings S;
            S.Platforms = Mask ? FNiagaraPlatformSet(Mask) : FNiagaraPlatformSet();
            double Number = 0.0;
            bool bAnySystemLimit = false;
            if (Row->TryGetNumberField(TEXT("maxDistance"), Number))
            {
                S.bCullByDistance = true;
                S.MaxDistance = static_cast<float>(Number);
                bAnySystemLimit = true;
            }
            if (Row->TryGetNumberField(TEXT("maxInstances"), Number))
            {
                S.bCullMaxInstanceCount = true;
                S.MaxInstances = static_cast<int32>(Number);
                bAnySystemLimit = true;
            }
            if (Row->TryGetNumberField(TEXT("maxSystemInstances"), Number))
            {
                S.bCullPerSystemMaxInstanceCount = true;
                S.MaxSystemInstances = static_cast<int32>(Number);
                bAnySystemLimit = true;
            }
            if (Row->TryGetNumberField(TEXT("maxTimeWithoutRender"), Number))
            {
                S.VisibilityCulling.bCullWhenNotRendered = true;
                S.VisibilityCulling.MaxTimeWithoutRender = static_cast<float>(Number);
                bAnySystemLimit = true;
            }
            if (Row->TryGetNumberField(TEXT("maxTimeOutsideViewFrustum"), Number))
            {
                S.VisibilityCulling.bCullByViewFrustum = true;
                S.VisibilityCulling.MaxTimeOutsideViewFrustum = static_cast<float>(Number);
                bAnySystemLimit = true;
            }
            if (bAnySystemLimit)
            {
                SystemRows.Add(S);
            }
            if (Row->TryGetNumberField(TEXT("spawnCountScale"), Number))
            {
                FNiagaraEmitterScalabilitySettings E;
                E.Platforms = S.Platforms;
                E.bScaleSpawnCount = true;
                E.SpawnCountScale = static_cast<float>(Number);
                EmitterRows.Add(E);
            }
        }
    }

    FString PackagePath = SavePath;
    PackagePath.RemoveFromEnd(TEXT("/"));
    FString ActualPackagePath;
    FString PathError;
    if (!PinWrightComposeAssetPackagePath(PackagePath, Name, ActualPackagePath, PathError))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, PathError + TEXT(" Pass a bare asset name in 'name' and the folder in 'savePath'."));
        return true;
    }
    if (FPackageName::DoesPackageExist(ActualPackagePath)
        || StaticFindObject(UObject::StaticClass(), nullptr, *(ActualPackagePath + TEXT(".") + Name)))
    {
        Ctx.SendError(ErrorCodes::ERR_ASSET_ALREADY_EXISTS, FString::Printf(
            TEXT("Asset '%s' already exists; pick another name or delete it first"), *ActualPackagePath));
        return true;
    }
    UPackage* Package = CreatePackage(*ActualPackagePath);
    UNiagaraEffectType* EffectType = Package
        ? NewObject<UNiagaraEffectType>(Package, FName(*Name), RF_Public | RF_Standalone | RF_Transactional)
        : nullptr;
    if (!EffectType)
    {
        Ctx.SendError(ErrorCodes::ERR_CREATE_FAILED, TEXT("Failed to create Niagara effect type"));
        return true;
    }
    EffectType->CullReaction = (ENiagaraCullReaction)CullReaction;
    EffectType->UpdateFrequency = (ENiagaraScalabilityUpdateFrequency)UpdateFrequency;
    EffectType->bAllowCullingForLocalPlayers = Ctx.GetBool(TEXT("allowCullingForLocalPlayers"), false);
    if (Significance == TEXT("distance"))
    {
        EffectType->SignificanceHandler = NewObject<UNiagaraSignificanceHandlerDistance>(EffectType);
    }
    else if (Significance == TEXT("age"))
    {
        EffectType->SignificanceHandler = NewObject<UNiagaraSignificanceHandlerAge>(EffectType);
    }
    EffectType->SystemScalabilitySettings.Settings = SystemRows;
    EffectType->EmitterScalabilitySettings.Settings = EmitterRows;
    Package->MarkPackageDirty();
    FAssetRegistryModule::AssetCreated(EffectType);
    const bool bSaved = SaveAssetToDiskReportingPresence(EffectType, /*bForce=*/true);

    TSharedPtr<FJsonObject> Resp = DescribeEffectType(*EffectType);
    Resp->SetBoolField(TEXT("saved"), bSaved);
    if (!bSaved)
    {
        Resp->SetBoolField(TEXT("pendingFlush"), true);
    }
    AddAssetVerification(Resp, EffectType);
    Ctx.SendSuccess(Resp);
    return true;
}

REGISTER_RPC_HANDLER("niagara.set_effect_type", "niagara",
    "Assign a UNiagaraEffectType to a Niagara system (or clear it), save the system, and read the assignment back.",
    RPC_PARAMS(
        RPC_PARAM_REQ("systemPath", "path", "NiagaraSystem asset"),
        RPC_PARAM_REQ("effectTypePath", "string", "NiagaraEffectType asset, or \"none\" to clear"),
        RPC_PARAM_DEF("save", "boolean", "Save the system to disk", "true")
    ))
{
    using namespace NiagaraEffectTypeHandlerHelpers;
    FString SystemPath;
    FString EffectTypePath;
    if (!Ctx.RequireString(TEXT("systemPath"), SystemPath) || !Ctx.RequireString(TEXT("effectTypePath"), EffectTypePath))
    {
        return true;
    }
    UNiagaraSystem* System = LoadObject<UNiagaraSystem>(nullptr, *SystemPath);
    if (!System)
    {
        Ctx.SendError(ErrorCodes::ERR_SYSTEM_NOT_FOUND, FString::Printf(TEXT("Niagara system not found: %s"), *SystemPath));
        return true;
    }
    UNiagaraEffectType* EffectType = nullptr;
    if (!EffectTypePath.Equals(TEXT("none"), ESearchCase::IgnoreCase))
    {
        EffectType = LoadObject<UNiagaraEffectType>(nullptr, *EffectTypePath);
        if (!EffectType)
        {
            Ctx.SendError(ErrorCodes::ERR_ASSET_NOT_FOUND, FString::Printf(TEXT("Niagara effect type not found: %s"), *EffectTypePath));
            return true;
        }
    }
    const UNiagaraEffectType* Previous = System->GetEffectType();
    System->SetEffectType(EffectType);
    System->MarkPackageDirty();
    const bool bSave = Ctx.GetBool(TEXT("save"), true);
    const bool bSaved = bSave && SaveAssetToDiskReportingPresence(System, /*bForce=*/true);

    const UNiagaraEffectType* Now = System->GetEffectType();
    if (Now != EffectType)
    {
        Ctx.SendError(ErrorCodes::ERR_ACTION_FAILED, TEXT("System effect type did not change"));
        return true;
    }
    TSharedPtr<FJsonObject> Resp = MakeShared<FJsonObject>();
    Resp->SetStringField(TEXT("systemPath"), System->GetPathName());
    Resp->SetStringField(TEXT("previousEffectType"), Previous ? Previous->GetPathName() : TEXT("none"));
    Resp->SetStringField(TEXT("effectType"), Now ? Now->GetPathName() : TEXT("none"));
    if (Now)
    {
        Resp->SetObjectField(TEXT("effectTypeSettings"), DescribeEffectType(*Now));
    }
    Resp->SetBoolField(TEXT("saved"), bSaved);
    AddAssetVerification(Resp, System);
    Ctx.SendSuccess(Resp);
    return true;
}
