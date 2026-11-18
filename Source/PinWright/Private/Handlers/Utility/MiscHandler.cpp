// Copyright (c) 2026 Alexander Penkin. MIT License.

// MiscHandler.cpp - Migrated from PinWright_MiscHandlers.cpp
// Miscellaneous handlers: post-process volumes, cameras and actor CDO replication
// (set_replication); misc.set_game_speed is in the PinWrightRuntime module

#include "Handlers/HandlerRegistration.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ErrorCodes.h"
#include "Utils/DerivedStateReport.h"
#include "PinWrightHelpers.h"
#include "PinWrightSubsystem.h"

#include "Editor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "CineCameraActor.h"
#include "CineCameraComponent.h"
#include "Engine/PostProcessVolume.h"
#include "Components/PostProcessComponent.h"
#include "Kismet/GameplayStatics.h"
#include "GameFramework/WorldSettings.h"
#include "UnrealClient.h"
#include "Engine/LevelStreaming.h"
#include "Compat/EngineVersionCompat.h"
#include "Components/SplineComponent.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SCS_Node.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_FunctionEntry.h"

#if __has_include("Subsystems/EditorActorSubsystem.h")
#include "Subsystems/EditorActorSubsystem.h"
#elif __has_include("EditorActorSubsystem.h")
#include "EditorActorSubsystem.h"
#endif

#if __has_include("Settings/LevelEditorPlaySettings.h")
#include "Settings/LevelEditorPlaySettings.h"
#endif


DEFINE_LOG_CATEGORY_STATIC(LogMcpMiscHandlers, Log, All);

namespace MiscHelpers
{
    UWorld* GetEditorWorld()
    {
        if (GEditor)
            return GEditor->GetEditorWorldContext().World();
        return nullptr;
    }

    // Writes a camera's field of view where it survives a reload, and returns false (after
    // sending the error) when it cannot. On a UCineCameraComponent FieldOfView is derived:
    // RecalcDerivedData (PostLoad, PostEditChangeProperty, SetCurrentFocalLength) clamps
    // CurrentFocalLength to LensSettings and recomputes FieldOfView from it, which is why the
    // engine hides SetFieldOfView on that class. So the write goes through the focal length:
    // the engine's own SetFieldOfView override back-solves it from the filmback (squeeze and
    // crop included) without clamping, and SetCurrentFocalLength then runs RecalcDerivedData.
    // A focal length the lens cannot reach is refused rather than clamped into another FOV
    // (docs/rpc-design.md §5a). Callers report the FOV read back off the component.
    bool ApplyCameraFov(FHandlerContext& Ctx, ACameraActor* Camera, double FOV)
    {
        UCameraComponent* CamComp = Camera->GetCameraComponent();
        UCineCameraComponent* CineComp = Cast<UCineCameraComponent>(CamComp);
        if (!CineComp)
        {
            if (CamComp)
                CamComp->SetFieldOfView(static_cast<float>(FOV));
            return true;
        }

        const float PrevFieldOfView = CineComp->FieldOfView;
        const float PrevFocalLength = CineComp->CurrentFocalLength;
        CineComp->SetFieldOfView(static_cast<float>(FOV));
        const float FocalLength = CineComp->CurrentFocalLength;
        // RecalcDerivedData's own bounds (it first raises Max to Min). The 0.001 mm slack lets a
        // FOV read back off a prime lens round-trip through the float back-solve.
        const float MinFocal = CineComp->LensSettings.MinFocalLength;
        const float MaxFocal = FMath::Max(MinFocal, CineComp->LensSettings.MaxFocalLength);
        if (FocalLength < MinFocal - 0.001f || FocalLength > MaxFocal + 0.001f)
        {
            // SetFieldOfView wrote only these two fields; put them back.
            CineComp->FieldOfView = PrevFieldOfView;
            CineComp->CurrentFocalLength = PrevFocalLength;

            const FString Explanation = FString::Printf(
                TEXT("fov %g on cine camera '%s' needs a focal length of %g mm, outside its lens range [%g, %g] mm. "
                     "A cine camera's FieldOfView is derived from CurrentFocalLength clamped to LensSettings, "
                     "so the engine would clamp it on the next load or edit and render a different FOV. "
                     "Widen LensSettings.MinFocalLength/MaxFocalLength on its CineCameraComponent with property.set, "
                     "or pass an fov the lens can reach. Nothing was changed."),
                FOV, *Camera->GetActorLabel(), FocalLength, MinFocal, MaxFocal);
            TSharedPtr<FJsonObject> ErrorData = MakeShared<FJsonObject>();
            ErrorData->SetStringField(TEXT("cameraName"), Camera->GetActorLabel());
            ErrorData->SetNumberField(TEXT("requestedFov"), FOV);
            ErrorData->SetNumberField(TEXT("requiredFocalLength"), FocalLength);
            ErrorData->SetNumberField(TEXT("minFocalLength"), MinFocal);
            ErrorData->SetNumberField(TEXT("maxFocalLength"), MaxFocal);
            PinWright::DerivedState::AddDerivedWriteReport(
                ErrorData,
                TEXT("FieldOfView"),
                TEXT("UCineCameraComponent::CurrentFocalLength clamped to LensSettings.MinFocalLength/MaxFocalLength"),
                TEXT("property.set"),
                Explanation);
            Ctx.SendError(ErrorCodes::ERR_DERIVED_PROPERTY, Explanation, ErrorData);
            return false;
        }

        CineComp->SetCurrentFocalLength(FocalLength);
        return true;
    }

    // The FOV the component holds after the write (for a cine camera, the one RecalcDerivedData
    // derived), plus the authoritative focal length on a cine camera.
    void AddCameraFovReadBack(const TSharedPtr<FJsonObject>& Response, ACameraActor* Camera)
    {
        if (UCameraComponent* CamComp = Camera->GetCameraComponent())
        {
            Response->SetNumberField(TEXT("fov"), CamComp->FieldOfView);
            if (UCineCameraComponent* CineComp = Cast<UCineCameraComponent>(CamComp))
                Response->SetNumberField(TEXT("focalLength"), CineComp->CurrentFocalLength);
        }
    }
}

// ---- misc.create_post_process_volume ----
REGISTER_RPC_HANDLER("misc.create_post_process_volume", "misc", "Spawn an APostProcessVolume actor in the active level. Use property.set on the resulting actor to configure post-process settings.",
    RPC_PARAMS(
        RPC_PARAM_OPT("volumeName", "string", "Label for the volume (default PostProcessVolume)"),
        RPC_PARAM_OPT("location", "object", "Location {x, y, z}"),
        RPC_PARAM_OPT("extent", "object", "Extent {x, y, z}"),
        RPC_PARAM_OPT("unbound", "boolean", "Whether the volume is unbound"),
        RPC_PARAM_OPT("blendRadius", "number", "Blend radius"),
        RPC_PARAM_OPT("blendWeight", "number", "Blend weight"),
        RPC_PARAM_OPT("priority", "number", "Volume priority"),
        RPC_PARAM_OPT("settings", "object", "Post-process settings: bloomIntensity, exposureCompensation, saturation, contrast, vignetteIntensity")
    ))
{
    FString VolumeName = Ctx.GetString(TEXT("volumeName"), TEXT("PostProcessVolume"));
    FVector Location = Ctx.GetVector(TEXT("location"), FVector::ZeroVector);
    FVector Extent = Ctx.GetVector(TEXT("extent"), FVector(1000.0f, 1000.0f, 500.0f));
    bool bUnbound = Ctx.GetBool(TEXT("unbound"), false);
    double BlendRadius = Ctx.GetNumber(TEXT("blendRadius"), 100.0);
    double BlendWeight = Ctx.GetNumber(TEXT("blendWeight"), 1.0);
    double Priority = Ctx.GetNumber(TEXT("priority"), 0.0);

    UWorld* World = MiscHelpers::GetEditorWorld();
    if (!World)
    {
        Ctx.SendError(ErrorCodes::ERR_NO_WORLD, TEXT("Editor world not available"));
        return true;
    }

    FActorSpawnParameters SpawnParams;
    SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

    APostProcessVolume* Volume = World->SpawnActor<APostProcessVolume>(Location, FRotator::ZeroRotator, SpawnParams);
    if (!Volume)
    {
        Ctx.SendError(ErrorCodes::ERR_SPAWN_FAILED, TEXT("Failed to spawn PostProcessVolume"));
        return true;
    }

    Volume->SetActorLabel(VolumeName);
    Volume->bUnbound = bUnbound;
    Volume->BlendRadius = static_cast<float>(BlendRadius);
    Volume->BlendWeight = static_cast<float>(BlendWeight);
    Volume->Priority = static_cast<float>(Priority);

    auto* Payload = Ctx.GetRawPayload().Get();
    if (Payload->HasField(TEXT("settings")))
    {
        const TSharedPtr<FJsonObject>* SettingsPtr = nullptr;
        if (Payload->TryGetObjectField(TEXT("settings"), SettingsPtr) && SettingsPtr)
        {
            FPostProcessSettings& Settings = Volume->Settings;

            double Bloom;
            if ((*SettingsPtr)->TryGetNumberField(TEXT("bloomIntensity"), Bloom))
            {
                Settings.bOverride_BloomIntensity = true;
                Settings.BloomIntensity = static_cast<float>(Bloom);
            }
            double Exposure;
            if ((*SettingsPtr)->TryGetNumberField(TEXT("exposureCompensation"), Exposure))
            {
                Settings.bOverride_AutoExposureBias = true;
                Settings.AutoExposureBias = static_cast<float>(Exposure);
            }
            double Saturation;
            if ((*SettingsPtr)->TryGetNumberField(TEXT("saturation"), Saturation))
            {
                Settings.bOverride_ColorSaturation = true;
                Settings.ColorSaturation = FVector4(Saturation, Saturation, Saturation, 1.0f);
            }
            double Contrast;
            if ((*SettingsPtr)->TryGetNumberField(TEXT("contrast"), Contrast))
            {
                Settings.bOverride_ColorContrast = true;
                Settings.ColorContrast = FVector4(Contrast, Contrast, Contrast, 1.0f);
            }
            double VignetteIntensity;
            if ((*SettingsPtr)->TryGetNumberField(TEXT("vignetteIntensity"), VignetteIntensity))
            {
                Settings.bOverride_VignetteIntensity = true;
                Settings.VignetteIntensity = static_cast<float>(VignetteIntensity);
            }
        }
    }

    World->MarkPackageDirty();

    TSharedPtr<FJsonObject> ResponseJson = MakeShared<FJsonObject>();
    ResponseJson->SetStringField(TEXT("volumeName"), Volume->GetActorLabel());
    ResponseJson->SetStringField(TEXT("volumePath"), Volume->GetPathName());
    ResponseJson->SetBoolField(TEXT("unbound"), bUnbound);
    ResponseJson->SetNumberField(TEXT("blendRadius"), BlendRadius);
    ResponseJson->SetNumberField(TEXT("priority"), Priority);
    AddActorVerification(ResponseJson, Volume);
    Ctx.SendSuccess(ResponseJson);
    return true;
}

// ---- misc.create_camera ----
REGISTER_RPC_HANDLER("misc.create_camera", "misc", "Spawn an ACameraActor (or, with cine=true / cameraClass=\"cine\", an ACineCameraActor) in the active level. fov follows misc.set_camera_fov's rules, including its DERIVED_PROPERTY refusal on a cine camera (nothing is spawned then); the response fov is read back off the camera component.",
    RPC_PARAMS(
        RPC_PARAM_OPT("cameraName", "string", "Label for the camera"),
        RPC_PARAM_OPT("location", "object", "Location {x, y, z}"),
        RPC_PARAM_OPT("rotation", "object", "Rotation {pitch, yaw, roll}"),
        RPC_PARAM_OPT("fov", "number", "Horizontal field of view in degrees (default 90 for a plain camera; a cine camera keeps its lens's FOV when omitted)"),
        RPC_PARAM_OPT("cine", "boolean", "Spawn an ACineCameraActor (cinematic camera with filmback/focus/exposure) instead of a plain ACameraActor"),
        RPC_PARAM_OPT("cameraClass", "string", "Camera variant to spawn: \"camera\" (default) or \"cine\" (ACineCameraActor). Alias for cine=true")
    ))
{
    FString CameraName = Ctx.GetString(TEXT("cameraName"), TEXT("Camera"));
    FVector Location = Ctx.GetVector(TEXT("location"), FVector::ZeroVector);
    FRotator Rotation = Ctx.GetRotator(TEXT("rotation"), FRotator::ZeroRotator);
    double FOV = Ctx.GetNumber(TEXT("fov"), 90.0);

    // The advertised "(or CineCameraActor)" variant is opt-in via either cine=true
    // or cameraClass="cine"/"cinecamera"/"cinecameraactor" (the camelCase selector
    // a caller naturally reaches for). Without an opt-in we keep the historical
    // plain ACameraActor so existing callers are unaffected.
    const FString CameraClass = Ctx.GetString(TEXT("cameraClass")).TrimStartAndEnd().ToLower();
    const bool bCine = Ctx.GetBool(TEXT("cine"), false)
        || CameraClass == TEXT("cine")
        || CameraClass == TEXT("cinecamera")
        || CameraClass == TEXT("cinecameraactor");

    UWorld* World = MiscHelpers::GetEditorWorld();
    if (!World)
    {
        Ctx.SendError(ErrorCodes::ERR_NO_WORLD, TEXT("Editor world not available"));
        return true;
    }

    FActorSpawnParameters SpawnParams;
    SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

    // ACineCameraActor derives from ACameraActor, so a base pointer covers both
    // spawn paths and the shared label/FOV/response code below stays single-source.
    ACameraActor* Camera = bCine
        ? World->SpawnActor<ACineCameraActor>(Location, Rotation, SpawnParams)
        : World->SpawnActor<ACameraActor>(Location, Rotation, SpawnParams);
    if (!Camera)
    {
        Ctx.SendError(ErrorCodes::ERR_SPAWN_FAILED, TEXT("Failed to spawn camera actor"));
        return true;
    }

    Camera->SetActorLabel(CameraName);
    // A cine camera's FOV comes from its lens; the plain-camera default of 90 is not a request.
    // A fresh spawn still holds UCameraComponent's 90 in FieldOfView until RecalcDerivedData runs
    // (measured: 90 read back on a lens that gives ~37.5), so derive it before reading it back.
    const bool bHasFov = Ctx.GetRawPayload().IsValid() && Ctx.GetRawPayload()->HasField(TEXT("fov"));
    if (bCine && !bHasFov)
    {
        if (UCineCameraComponent* CineComp = Cast<UCineCameraComponent>(Camera->GetCameraComponent()))
            CineComp->SetCurrentFocalLength(CineComp->CurrentFocalLength);
    }
    else if (!MiscHelpers::ApplyCameraFov(Ctx, Camera, FOV))
    {
        World->EditorDestroyActor(Camera, /*bShouldModifyLevel=*/false);
        return true;
    }

    World->MarkPackageDirty();

    TSharedPtr<FJsonObject> ResponseJson = MakeShared<FJsonObject>();
    ResponseJson->SetStringField(TEXT("cameraName"), Camera->GetActorLabel());
    ResponseJson->SetStringField(TEXT("cameraPath"), Camera->GetPathName());
    MiscHelpers::AddCameraFovReadBack(ResponseJson, Camera);
    // The spawned variant is reported by the shared "actorClass" field that
    // AddActorVerification emits next (CameraActor vs CineCameraActor) — a more
    // precise single source of truth than a separate bool, so no "cine" field here.
    AddActorVerification(ResponseJson, Camera);
    Ctx.SendSuccess(ResponseJson);
    return true;
}

// ---- misc.set_camera_fov ----
REGISTER_RPC_HANDLER("misc.set_camera_fov", "misc", "Set the horizontal field of view (degrees) of an existing camera actor's camera component. On a CineCameraActor the FOV is derived from the focal length, so the write goes through SetCurrentFocalLength (converted via the filmback) and an FOV whose focal length is outside LensSettings Min/MaxFocalLength is refused with DERIVED_PROPERTY naming the range. The response fov (and focalLength on a cine camera) is read back off the component.",
    RPC_PARAMS(
        RPC_PARAM_REQ("cameraName", "string", "Camera actor label or name"),
        RPC_PARAM_OPT("fov", "number", "Field of view (default 90)")
    ))
{
    FString CameraName = Ctx.GetString(TEXT("cameraName"));
    double FOV = Ctx.GetNumber(TEXT("fov"), 90.0);

    if (CameraName.IsEmpty())
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, TEXT("cameraName is required"));
        return true;
    }

    UWorld* World = MiscHelpers::GetEditorWorld();
    if (!World)
    {
        Ctx.SendError(ErrorCodes::ERR_NO_WORLD, TEXT("Editor world not available"));
        return true;
    }

    ACameraActor* Camera = nullptr;
    for (TActorIterator<ACameraActor> It(World); It; ++It)
    {
        if (It->GetActorLabel().Equals(CameraName, ESearchCase::IgnoreCase) ||
            It->GetName().Equals(CameraName, ESearchCase::IgnoreCase))
        {
            Camera = *It;
            break;
        }
    }

    if (!Camera)
    {
        Ctx.SendError(ErrorCodes::ERR_NOT_FOUND,
            FString::Printf(TEXT("Camera not found: %s"), *CameraName));
        return true;
    }

    if (!MiscHelpers::ApplyCameraFov(Ctx, Camera, FOV))
        return true;

    World->MarkPackageDirty();

    TSharedPtr<FJsonObject> ResponseJson = MakeShared<FJsonObject>();
    ResponseJson->SetStringField(TEXT("cameraName"), Camera->GetActorLabel());
    MiscHelpers::AddCameraFovReadBack(ResponseJson, Camera);
    Ctx.SendSuccess(ResponseJson);
    return true;
}

// ---- misc.set_replication ----
REGISTER_RPC_HANDLER("misc.set_replication", "misc", "Set bReplicates and bReplicateMovement on the actor CDO of an Actor Blueprint asset (non-Actor Blueprints are refused with INVALID_BLUEPRINT_CLASS). Asset-level change; marks the Blueprint modified, does not compile or save. Response flags are read back from the CDO.",
    RPC_PARAMS(
        RPC_PARAM_REQ("blueprintPath", "path", "Blueprint asset path"),
        RPC_PARAM_OPT("replicates", "boolean", "Enable replication (default true)"),
        RPC_PARAM_OPT("replicateMovement", "boolean", "Enable movement replication (default true)")
    ))
{
    FString BlueprintPath = Ctx.GetString(TEXT("blueprintPath"));
    bool bReplicates = Ctx.GetBool(TEXT("replicates"), true);
    bool bReplicateMovement = Ctx.GetBool(TEXT("replicateMovement"), true);

    if (BlueprintPath.IsEmpty())
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, TEXT("blueprintPath is required"));
        return true;
    }

    UBlueprint* Blueprint = LoadObject<UBlueprint>(nullptr, *BlueprintPath);
    if (!Blueprint)
    {
        Ctx.SendError(ErrorCodes::ERR_NOT_FOUND,
            FString::Printf(TEXT("Blueprint not found: %s"), *BlueprintPath));
        return true;
    }

    if (!Blueprint->GeneratedClass)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_BLUEPRINT, TEXT("Blueprint has no generated class"));
        return true;
    }

    // Replication flags live on AActor only: refuse any other base class before touching the
    // Blueprint, rather than dirtying it and echoing the request as if it had been applied.
    AActor* CDO = Cast<AActor>(Blueprint->GeneratedClass->GetDefaultObject());
    if (!CDO)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_BLUEPRINT_CLASS,
            FString::Printf(TEXT("Blueprint %s generates %s, which is not an Actor class; replication flags exist only on Actor Blueprints. Nothing was modified."),
                *BlueprintPath, *Blueprint->GeneratedClass->GetPathName()));
        return true;
    }

    Blueprint->Modify();
    CDO->SetReplicates(bReplicates);
    CDO->SetReplicateMovement(bReplicateMovement);
    FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);

    // Read the flags back off the CDO, not from the request.
    TSharedPtr<FJsonObject> ResponseJson = MakeShared<FJsonObject>();
    ResponseJson->SetStringField(TEXT("blueprintPath"), BlueprintPath);
    ResponseJson->SetBoolField(TEXT("replicates"), CDO->GetIsReplicated());
    ResponseJson->SetBoolField(TEXT("replicateMovement"), CDO->IsReplicatingMovement());
    AddAssetVerification(ResponseJson, Blueprint);
    Ctx.SendSuccess(ResponseJson);
    return true;
}

