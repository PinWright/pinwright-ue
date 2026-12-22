// Copyright (c) 2026 Alexander Penkin. MIT License.

// effect.diagnose: one call answering "why is this Niagara effect not visible?" with measured
// facts about the component, its scalability state, every emitter and renderer, the materials those
// renderers draw with, and the component bounds against the active level-viewport camera. Every
// finding is derived from a field in the same response; a field the engine does not expose is
// absent and named in `unmeasured` with the reason.

#include "Handlers/HandlerRegistration.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ParamAliasUtils.h"
#include "Handlers/ParamSpec.h"
#include "Handlers/ErrorCodes.h"
#include "Handlers/Editor/EditorHandlerUtils.h"
#include "Handlers/Material/MaterialCompileErrorCollector.h"
#include "Handlers/Niagara/NiagaraCompileWait.h"
#include "Handlers/VFX/EffectRuntimeUtils.h"
#include "Utils/PackageDirtyUtils.h"
#include "Utils/RenderingAvailability.h"

#include "ConvexVolume.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "EditorViewportClient.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "MaterialShaderType.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Math/InverseRotationMatrix.h"
#include "Math/PerspectiveMatrix.h"
#include "Math/TranslationMatrix.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "NiagaraComponent.h"
#include "NiagaraComputeExecutionContext.h"
#include "NiagaraEffectType.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraGpuComputeDispatchInterface.h"
#include "NiagaraMeshRendererProperties.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraRibbonRendererProperties.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraSystemInstanceController.h"
#include "RenderingThread.h"
#include "UnrealClient.h"
#include "UObject/Package.h"

// Named, not anonymous: Unity merges this TU with its VFX siblings.
namespace PinWrightEffectDiagnose
{
    constexpr double MaxSeconds = 60.0;

    const TCHAR* ExecutionStateName(ENiagaraExecutionState State)
    {
        switch (State)
        {
        case ENiagaraExecutionState::Active:        return TEXT("active");
        case ENiagaraExecutionState::Inactive:      return TEXT("inactive");
        case ENiagaraExecutionState::InactiveClear: return TEXT("inactiveClear");
        case ENiagaraExecutionState::Complete:      return TEXT("complete");
        case ENiagaraExecutionState::Disabled:      return TEXT("disabled");
        default:                                    return TEXT("unknown");
        }
    }

    const TCHAR* CullReactionName(ENiagaraCullReaction Reaction)
    {
        switch (Reaction)
        {
        case ENiagaraCullReaction::Deactivate:                return TEXT("deactivate");
        case ENiagaraCullReaction::DeactivateImmediate:       return TEXT("deactivateImmediate");
        case ENiagaraCullReaction::DeactivateResume:          return TEXT("deactivateResume");
        case ENiagaraCullReaction::DeactivateImmediateResume: return TEXT("deactivateImmediateResume");
        case ENiagaraCullReaction::PauseResume:               return TEXT("pauseResume");
        default:                                              return TEXT("unknown");
        }
    }

    const TCHAR* BoundsModeName(ENiagaraEmitterCalculateBoundMode Mode)
    {
        switch (Mode)
        {
        case ENiagaraEmitterCalculateBoundMode::Dynamic:      return TEXT("dynamic");
        case ENiagaraEmitterCalculateBoundMode::Fixed:        return TEXT("fixed");
        case ENiagaraEmitterCalculateBoundMode::Programmable: return TEXT("programmable");
        default:                                              return TEXT("unknown");
        }
    }

    TSharedPtr<FJsonObject> VectorJson(const FVector& V)
    {
        TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
        Out->SetNumberField(TEXT("x"), V.X);
        Out->SetNumberField(TEXT("y"), V.Y);
        Out->SetNumberField(TEXT("z"), V.Z);
        return Out;
    }

    TSharedPtr<FJsonObject> BoxJson(const FBox& Box)
    {
        TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
        Out->SetObjectField(TEXT("min"), VectorJson(Box.Min));
        Out->SetObjectField(TEXT("max"), VectorJson(Box.Max));
        return Out;
    }

    // Collects findings and the fields that could not be measured, both in response order.
    struct FReport
    {
        TArray<TSharedPtr<FJsonValue>> Findings;
        TSharedPtr<FJsonObject> Unmeasured = MakeShared<FJsonObject>();

        void Add(const TCHAR* Code, const FString& Message, const FString& Emitter = FString(), int32 Renderer = INDEX_NONE)
        {
            TSharedPtr<FJsonObject> Finding = MakeShared<FJsonObject>();
            Finding->SetStringField(TEXT("code"), Code);
            Finding->SetStringField(TEXT("message"), Message);
            if (!Emitter.IsEmpty())
            {
                Finding->SetStringField(TEXT("emitter"), Emitter);
            }
            if (Renderer != INDEX_NONE)
            {
                Finding->SetNumberField(TEXT("renderer"), Renderer);
            }
            Findings.Add(MakeShared<FJsonValueObject>(Finding));
        }

        void NotMeasured(const FString& Field, const FString& Reason)
        {
            Unmeasured->SetStringField(Field, Reason);
        }
    };

    bool TryReadCVarInt(const TCHAR* Name, int32& Out)
    {
        IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(Name);
        if (!Var)
        {
            return false;
        }
        Out = Var->GetInt();
        return true;
    }

    // The usage flag Niagara's renderer checks before drawing with a material
    // (FNiagaraRenderer*::IsMaterialValid -> CheckMaterialUsage_Concurrent). Renderers outside
    // these three classes draw no material of their own and have no flag to check.
    bool GetRequiredUsage(const UNiagaraRendererProperties& Renderer, EMaterialUsage& OutUsage, const TCHAR*& OutFlagName)
    {
        if (Renderer.IsA<UNiagaraSpriteRendererProperties>())
        {
            OutUsage = MATUSAGE_NiagaraSprites;
            OutFlagName = TEXT("bUsedWithNiagaraSprites");
            return true;
        }
        if (Renderer.IsA<UNiagaraRibbonRendererProperties>())
        {
            OutUsage = MATUSAGE_NiagaraRibbons;
            OutFlagName = TEXT("bUsedWithNiagaraRibbons");
            return true;
        }
        if (Renderer.IsA<UNiagaraMeshRendererProperties>())
        {
            OutUsage = MATUSAGE_NiagaraMeshParticles;
            OutFlagName = TEXT("bUsedWithNiagaraMeshParticles");
            return true;
        }
        return false;
    }

    TSharedPtr<FJsonObject> DescribeMaterial(UMaterialInterface* Material, const UNiagaraRendererProperties& Renderer,
        const FString& EmitterName, int32 RendererIndex, FReport& Report)
    {
        TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
        if (!Material)
        {
            // FNiagaraRenderer::Initialize swaps an invalid (null) material for the default surface material.
            Out->SetBoolField(TEXT("assigned"), false);
            Out->SetBoolField(TEXT("defaultMaterial"), true);
            Report.Add(TEXT("DEFAULT_MATERIAL"),
                TEXT("Renderer has no material; Niagara draws it with the engine default surface material."),
                EmitterName, RendererIndex);
            return Out;
        }

        Out->SetBoolField(TEXT("assigned"), true);
        Out->SetStringField(TEXT("path"), Material->GetPathName());
        UMaterial* BaseMaterial = Material->GetMaterial();
        const bool bDefault = BaseMaterial && BaseMaterial->IsDefaultMaterial();
        Out->SetBoolField(TEXT("defaultMaterial"), bDefault);
        if (bDefault)
        {
            Report.Add(TEXT("DEFAULT_MATERIAL"),
                FString::Printf(TEXT("Material '%s' resolves to an engine default material."), *Material->GetPathName()),
                EmitterName, RendererIndex);
        }
        Out->SetStringField(TEXT("blendMode"), GetBlendModeString(Material->GetBlendMode()));

        EMaterialUsage Usage = MATUSAGE_MAX;
        const TCHAR* FlagName = nullptr;
        if (BaseMaterial && GetRequiredUsage(Renderer, Usage, FlagName))
        {
            const bool bUsed = BaseMaterial->GetUsageByFlag(Usage);
            Out->SetStringField(TEXT("usageFlag"), FlagName);
            Out->SetBoolField(TEXT("usedWith"), bUsed);
            Out->SetBoolField(TEXT("autoSetUsageInEditor"), BaseMaterial->bAutomaticallySetUsageInEditor != 0);
            if (!bUsed)
            {
                Report.Add(TEXT("MATERIAL_MISSING_USAGE_FLAG"),
                    FString::Printf(TEXT("Base material '%s' has %s unset; the renderer substitutes the default material wherever the flag cannot be set at load (cooked builds, or bAutomaticallySetUsageInEditor off: %s)."),
                        *BaseMaterial->GetPathName(), FlagName,
                        BaseMaterial->bAutomaticallySetUsageInEditor ? TEXT("on") : TEXT("off")),
                    EmitterName, RendererIndex);
            }
        }

        if (const FMaterialResource* Resource = MaterialCompileErrorCollector::GetMaxRhiResource(Material))
        {
            TArray<TSharedPtr<FJsonValue>> Errors;
            for (const FString& Error : Resource->GetCompileErrors())
            {
                Errors.Add(MakeShared<FJsonValueString>(Error));
            }
            Out->SetArrayField(TEXT("compileErrors"), Errors);
            if (Errors.Num() > 0)
            {
                Report.Add(TEXT("MATERIAL_COMPILE_ERROR"),
                    FString::Printf(TEXT("Material '%s' has %d compile error(s) on the current shader platform; first: %s"),
                        *Material->GetPathName(), Errors.Num(), *Resource->GetCompileErrors()[0]),
                    EmitterName, RendererIndex);
            }
        }
        else
        {
            Report.NotMeasured(FString::Printf(TEXT("emitters.%s.renderers[%d].compileErrors"), *EmitterName, RendererIndex),
                TEXT("no material resource for the current shader platform"));
        }
        return Out;
    }

    // Distance and visibility of Bounds from the active level-editor viewport camera. The frustum is
    // rebuilt the way FEditorViewportClient::CalcSceneView does for a perspective view without a
    // constrained aspect ratio: ViewFOV is horizontal, Y multiplier = width / height, infinite far plane.
    TSharedPtr<FJsonObject> DescribeCamera(const FBoxSphereBounds& Bounds, FReport& Report,
        double& OutDistance, bool& bOutDistanceMeasured)
    {
        bOutDistanceMeasured = false;
        FEditorViewportClient* Client = EditorHandlerUtils::ResolveActiveLevelViewportClient();
        if (!Client)
        {
            Report.NotMeasured(TEXT("bounds.camera"), TEXT("no active level-editor viewport"));
            return nullptr;
        }
        const FVector CameraLocation = Client->GetViewLocation();
        const FRotator CameraRotation = Client->GetViewRotation();
        const FVector ToCenter = Bounds.Origin - CameraLocation;

        TSharedPtr<FJsonObject> Camera = MakeShared<FJsonObject>();
        Camera->SetObjectField(TEXT("location"), VectorJson(CameraLocation));
        TSharedPtr<FJsonObject> Rotation = MakeShared<FJsonObject>();
        Rotation->SetNumberField(TEXT("pitch"), CameraRotation.Pitch);
        Rotation->SetNumberField(TEXT("yaw"), CameraRotation.Yaw);
        Rotation->SetNumberField(TEXT("roll"), CameraRotation.Roll);
        Camera->SetObjectField(TEXT("rotation"), Rotation);
        Camera->SetStringField(TEXT("projectionMode"), Client->IsPerspective() ? TEXT("perspective") : TEXT("orthographic"));
        OutDistance = ToCenter.Size();
        bOutDistanceMeasured = true;
        Camera->SetNumberField(TEXT("distanceToCenter"), OutDistance);
        const bool bInFront = FVector::DotProduct(ToCenter, CameraRotation.Vector()) > 0.0;
        Camera->SetBoolField(TEXT("centerInFront"), bInFront);

        const FIntPoint Size = Client->Viewport ? Client->Viewport->GetSizeXY() : FIntPoint::ZeroValue;
        if (!Client->IsPerspective())
        {
            Report.NotMeasured(TEXT("bounds.camera.inFrustum"), TEXT("orthographic viewport"));
        }
        else if (Size.X <= 0 || Size.Y <= 0)
        {
            Report.NotMeasured(TEXT("bounds.camera.inFrustum"), TEXT("viewport has no size"));
        }
        else
        {
            const double HalfFov = FMath::DegreesToRadians(static_cast<double>(Client->ViewFOV)) * 0.5;
            const double NearPlane = Client->GetNearClipPlane();
            const FMatrix ViewMatrix = FTranslationMatrix(-CameraLocation) * FInverseRotationMatrix(CameraRotation) *
                FMatrix(FPlane(0, 0, 1, 0), FPlane(1, 0, 0, 0), FPlane(0, 1, 0, 0), FPlane(0, 0, 0, 1));
            const FMatrix Projection = FReversedZPerspectiveMatrix(HalfFov, HalfFov, 1.0,
                static_cast<double>(Size.X) / static_cast<double>(Size.Y), NearPlane, NearPlane);
            FConvexVolume Frustum;
            GetViewFrustumBounds(Frustum, ViewMatrix * Projection, /*bUseNearPlane=*/true);
            const bool bInFrustum = Frustum.IntersectBox(Bounds.Origin, Bounds.BoxExtent);
            Camera->SetBoolField(TEXT("inFrustum"), bInFrustum);
            Camera->SetNumberField(TEXT("horizontalFov"), Client->ViewFOV);
            if (!bInFrustum)
            {
                Report.Add(TEXT("OUT_OF_VIEW"), TEXT("Component bounds do not intersect the active level-viewport camera frustum."));
            }
            return Camera;
        }
        if (!bInFront)
        {
            Report.Add(TEXT("OUT_OF_VIEW"), TEXT("Component bounds centre is behind the active level-viewport camera."));
        }
        return Camera;
    }
}

REGISTER_RPC_HANDLER_TICK_UNSAFE("effect.diagnose", "effect",
    "Measure why a Niagara effect may not be visible: component, scalability, emitter, renderer, material and bounds/camera state, with findings derived from those measurements. Optionally resets and advances the effect first.",
    RPC_PARAMS(
        RPC_PARAM_OPT_ALIAS("systemName", "string", "Actor label of a placed Niagara system in the editor world (also accepts actorName). Exactly one of systemName / systemPath.", "actorName"),
        RPC_PARAM_OPT("systemPath", "path", "NiagaraSystem asset to spawn transiently at spawnLocation for this call; the actor is destroyed afterwards. Exactly one of systemName / systemPath."),
        RPC_PARAM_OPT("spawnLocation", "object", "World location {x, y, z} for a systemPath spawn. Default origin."),
        RPC_PARAM_OPT("seconds", "number", "Reset, activate and advance the effect by this many seconds (0..60, default 1) before measuring. 0 measures the current state without touching it."),
        RPC_PARAM_OPT("deltaTime", "number", "Seconds per simulation step. Default 1/60; the uniform step is reduced when needed and must stay at least 0.0001 seconds.")
    ))
{
    using namespace PinWrightEffectDiagnose;
    if (!PinWrightRendering::RequireRenderer(Ctx))
    {
        return true;
    }
    const TSharedPtr<FJsonObject>& Payload = Ctx.GetRawPayload();
    FString SystemName = Ctx.GetString(TEXT("systemName"));
    if (SystemName.IsEmpty())
    {
        SystemName = Ctx.GetString(TEXT("actorName"));
    }
    const FString SystemPath = Ctx.GetString(TEXT("systemPath"));
    if (SystemName.IsEmpty() == SystemPath.IsEmpty())
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("Pass exactly one of systemName or systemPath"));
        return true;
    }

    // ---- time arguments, validated before anything is resolved or spawned ----
    double Seconds = 1.0;
    if (Payload->HasField(TEXT("seconds")) &&
        (!Payload->TryGetNumberField(TEXT("seconds"), Seconds) || !FMath::IsFinite(Seconds) || Seconds < 0.0 || Seconds > MaxSeconds))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, TEXT("seconds must be a finite number in [0, 60]"));
        return true;
    }
    double DeltaTime = 1.0 / 60.0;
    if (Payload->HasField(TEXT("deltaTime")) &&
        (!Payload->TryGetNumberField(TEXT("deltaTime"), DeltaTime) || !FMath::IsFinite(DeltaTime) ||
            DeltaTime < PinWrightEffectStepAndCaptureLimits::MinActualStepDeltaSeconds))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, FString::Printf(TEXT("deltaTime is non-finite or below the supported minimum. %s"),
            *PinWrightEffectStepAndCaptureLimits::Describe()));
        return true;
    }
    PinWrightEffectStepAndCaptureLimits::FPreparedSimulation Prepared;
    if (Seconds > 0.0)
    {
        const double Ratio = Seconds / DeltaTime;
        const double Rounded = FMath::RoundToDouble(Ratio);
        const double Steps = FMath::Max(1.0, FMath::IsNearlyEqual(Ratio, Rounded, 1e-9) ? Rounded : FMath::CeilToDouble(Ratio));
        FString Error;
        if (!PinWrightEffectStepAndCaptureLimits::Prepare(Steps, Seconds / Steps, Prepared, Error))
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, FString::Printf(TEXT("%s %s"), *Error,
                *PinWrightEffectStepAndCaptureLimits::Describe()));
            return true;
        }
    }

    // ---- target: a placed actor, or a transient spawn through effect.spawn_niagara ----
    PinWrightEffectRuntime::FNiagaraTarget Target;
    TWeakObjectPtr<AActor> SpawnedActor;
    UPackage* LevelPackage = nullptr;
    bool bLevelWasDirty = false;
    ON_SCOPE_EXIT
    {
        if (AActor* Actor = SpawnedActor.Get())
        {
            if (UWorld* World = Actor->GetWorld())
            {
                World->EditorDestroyActor(Actor, /*bShouldModifyLevel=*/false);
            }
        }
        if (LevelPackage && !bLevelWasDirty)
        {
            LevelPackage->SetDirtyFlag(false);
        }
    };
    PinWright::PackageDirty::FScopedPackageDirtyRestore DirtyRestore;
    if (!SystemPath.IsEmpty())
    {
        const FHandlerRegistration* SpawnVerb = FAutoRegisterHandler::GetPendingRegistrations().FindByPredicate(
            [](const FHandlerRegistration& Reg) { return Reg.MethodName == TEXT("effect.spawn_niagara"); });
        if (!SpawnVerb)
        {
            Ctx.SendError(ErrorCodes::ERR_SPAWN_FAILED, TEXT("effect.spawn_niagara is not registered"));
            return true;
        }
        if (UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr)
        {
            LevelPackage = EditorWorld->GetOutermost();
            bLevelWasDirty = LevelPackage && LevelPackage->IsDirty();
        }
        SystemName = FString::Printf(TEXT("PwEffectDiagnose_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short));
        TSharedPtr<FJsonObject> SpawnPayload = MakeShared<FJsonObject>();
        SpawnPayload->SetStringField(TEXT("systemPath"), SystemPath);
        SpawnPayload->SetStringField(TEXT("name"), SystemName);
        if (TSharedPtr<FJsonObject> Location = Ctx.GetObject(TEXT("spawnLocation")))
        {
            SpawnPayload->SetObjectField(TEXT("location"), Location);
        }
        FResponseCapture SpawnCapture;
        FHandlerContext SpawnCtx = FHandlerContext::MakeContextWithCapture(
            Ctx.GetRequestId(), TEXT("effect.spawn_niagara"), SpawnPayload, Ctx.GetSubsystem(), &SpawnCapture);
        SpawnVerb->Func(SpawnCtx);
        if (!SpawnCapture.bSuccess || !SpawnCapture.Result.IsValid())
        {
            Ctx.SendError(SpawnCapture.ErrorCode.IsEmpty() ? FString(ErrorCodes::ERR_SPAWN_FAILED) : SpawnCapture.ErrorCode,
                TEXT("Transient spawn failed: ") + SpawnCapture.Message, SpawnCapture.Result);
            return true;
        }
        // By object path, not label: the spawn lands in the PIE world while PIE runs, which the
        // editor-world label lookup cannot see, and the actor must still be destroyed.
        UNiagaraComponent* Spawned = FindObject<UNiagaraComponent>(nullptr,
            *SpawnCapture.Result->GetStringField(TEXT("componentPath")));
        SpawnedActor = Spawned ? Spawned->GetOwner() : nullptr;
        if (!Spawned || !SpawnedActor.IsValid())
        {
            Ctx.SendError(ErrorCodes::ERR_SPAWN_FAILED, TEXT("Transient spawn reported success but its component was not found"));
            return true;
        }
        Target.Actor = SpawnedActor;
        Target.Component = Spawned;
    }
    else
    {
        FString Code;
        FString Message;
        if (!PinWrightEffectRuntime::ResolveTarget(SystemName, Target, Code, Message))
        {
            Ctx.SendError(Code, Message);
            return true;
        }
        DirtyRestore.Capture(Target.Actor.Get());
        if (const AActor* Actor = Target.Actor.Get())
        {
            DirtyRestore.Capture(Actor->GetLevel());
        }
    }

    UNiagaraComponent* Component = Target.Component.Get();
    AActor* Actor = Target.Actor.Get();
    UNiagaraSystem* System = Component ? Component->GetAsset() : nullptr;
    if (!Component || !Actor)
    {
        Ctx.SendError(ErrorCodes::ERR_COMPONENT_NOT_FOUND, TEXT("Niagara component is no longer available"));
        return true;
    }
    if (!System)
    {
        Ctx.SendError(ErrorCodes::ERR_SYSTEM_NOT_FOUND,
            FString::Printf(TEXT("Niagara component on '%s' has no system asset assigned"), *SystemName));
        return true;
    }

    FReport Report;
    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
    Result->SetStringField(TEXT("systemName"), SystemName);
    Result->SetStringField(TEXT("systemPath"), System->GetPathName());
    Result->SetBoolField(TEXT("transientSpawn"), !SystemPath.IsEmpty());

    // ---- simulation: reset + activate + advance, so the report describes the effect mid-life ----
    const bool bActiveBefore = Component->IsActive();
    TSharedPtr<FJsonObject> Simulation = MakeShared<FJsonObject>();
    Simulation->SetNumberField(TEXT("requestedSeconds"), Seconds);
    Simulation->SetBoolField(TEXT("reset"), Seconds > 0.0);
    if (Seconds > 0.0)
    {
        FString Code;
        FString Message;
        PinWrightEffectRuntime::FAdvanceResult Advance;
        if (!PinWrightEffectRuntime::Activate(Target, /*bReset=*/true, Code, Message) ||
            !PinWrightEffectRuntime::Advance(Target, Prepared.Steps, Prepared.SimulationDeltaTime, Advance, Code, Message))
        {
            Ctx.SendError(Code, Message);
            return true;
        }
        Simulation->SetNumberField(TEXT("steps"), Prepared.Steps);
        Simulation->SetNumberField(TEXT("deltaTime"), static_cast<double>(Prepared.SimulationDeltaTime));
        Simulation->SetNumberField(TEXT("simulatedSeconds"), Advance.SimulatedSeconds);
        if (Advance.bStoppedEarly)
        {
            Simulation->SetBoolField(TEXT("stoppedEarly"), true);
            Simulation->SetStringField(TEXT("stopReason"), Advance.StopReason);
            Report.Add(TEXT("SIMULATION_STOPPED_EARLY"), FString::Printf(
                TEXT("Advance simulated %.3f of %.3f s (stopReason=%s)."), Advance.SimulatedSeconds, Seconds, *Advance.StopReason));
        }
    }
    Result->SetObjectField(TEXT("simulation"), Simulation);

    // GPU particle counts are latent until the dispatcher's readback fence passes; same sequence
    // as niagara.simulate. FlushRenderingCommands is why this verb is tick-unsafe.
    const bool bHasGpu = PinWrightNiagara::HasGpuComputeSimulation(*System);
    const bool bGpuShadersPending = bHasGpu && System->HasOutstandingCompilationRequests(/*bIncludingGPUShaders=*/true);
    if (bHasGpu)
    {
        if (UWorld* World = Component->GetWorld())
        {
            if (FNiagaraGpuComputeDispatchInterface* GpuDispatch = FNiagaraGpuComputeDispatchInterface::Get(World))
            {
                World->SendAllEndOfFrameUpdates();
                GpuDispatch->FlushPendingTicks_GameThread();
                FlushRenderingCommands();
            }
        }
    }

    // ---- component ----
    FNiagaraSystemInstanceControllerConstPtr Controller = Component->GetSystemInstanceController();
    const bool bControllerValid = Controller.IsValid() && Controller->IsValid();
    FNiagaraSystemInstance* Instance = bControllerValid ? Controller->GetSystemInstance_Unsafe() : nullptr;

    TSharedPtr<FJsonObject> ComponentJson = MakeShared<FJsonObject>();
    ComponentJson->SetStringField(TEXT("path"), Component->GetPathName());
    ComponentJson->SetBoolField(TEXT("registered"), Component->IsRegistered());
    ComponentJson->SetBoolField(TEXT("visible"), Component->IsVisible());
    ComponentJson->SetBoolField(TEXT("hiddenInGame"), Component->bHiddenInGame != 0);
    ComponentJson->SetBoolField(TEXT("actorHiddenInEditor"), Actor->IsHiddenEd());
    ComponentJson->SetBoolField(TEXT("renderingEnabled"), Component->GetRenderingEnabled());
    ComponentJson->SetBoolField(TEXT("activeBefore"), bActiveBefore);
    ComponentJson->SetBoolField(TEXT("active"), Component->IsActive());
    ComponentJson->SetBoolField(TEXT("autoActivate"), Component->bAutoActivate != 0);
    ComponentJson->SetBoolField(TEXT("complete"), Component->IsComplete());
    ComponentJson->SetBoolField(TEXT("paused"), Component->IsPaused());
    ComponentJson->SetStringField(TEXT("executionState"), ExecutionStateName(Component->GetExecutionState()));
    ComponentJson->SetStringField(TEXT("requestedExecutionState"), ExecutionStateName(Component->GetRequestedExecutionState()));
    if (bControllerValid)
    {
        ComponentJson->SetNumberField(TEXT("age"), static_cast<double>(Controller->GetAge()));
    }
    else
    {
        Report.NotMeasured(TEXT("component.age"), TEXT("component has no live system instance"));
    }

    TSharedPtr<FJsonObject> Culling = MakeShared<FJsonObject>();
    Culling->SetBoolField(TEXT("allowScalability"), Component->GetAllowScalability());
    Culling->SetBoolField(TEXT("registeredWithScalabilityManager"), Component->IsRegisteredWithScalabilityManager());
    Culling->SetBoolField(TEXT("usingCullProxy"), Component->IsUsingCullProxy());
    bool bCulledByDistance = false;
#if WITH_NIAGARA_DEBUGGER
    if (Component->IsRegisteredWithScalabilityManager())
    {
        const FNiagaraScalabilityState& State = Component->DebugCachedScalabilityState;
        Culling->SetBoolField(TEXT("culled"), State.bCulled != 0);
        Culling->SetBoolField(TEXT("culledByDistance"), State.bCulledByDistance != 0);
        Culling->SetBoolField(TEXT("culledByInstanceCount"), State.bCulledByInstanceCount != 0);
        Culling->SetBoolField(TEXT("culledByVisibility"), State.bCulledByVisibility != 0);
        Culling->SetBoolField(TEXT("culledByGlobalBudget"), State.bCulledByGlobalBudget != 0);
        Culling->SetNumberField(TEXT("significance"), State.Significance);
        bCulledByDistance = State.bCulledByDistance != 0;
        if (State.bCulled && !bCulledByDistance)
        {
            Report.Add(TEXT("CULLED_BY_SCALABILITY"), FString::Printf(
                TEXT("Scalability manager culled the component (instanceCount=%d visibility=%d globalBudget=%d)."),
                static_cast<int32>(State.bCulledByInstanceCount), static_cast<int32>(State.bCulledByVisibility),
                static_cast<int32>(State.bCulledByGlobalBudget)));
        }
        if (bCulledByDistance)
        {
            Report.Add(TEXT("CULLED_BY_DISTANCE"), TEXT("Scalability manager culled the component by distance."));
        }
    }
    else
    {
        Report.NotMeasured(TEXT("component.culling.culled"), TEXT("component is not registered with the scalability manager"));
    }
#else
    Report.NotMeasured(TEXT("component.culling.culled"), TEXT("engine built without WITH_NIAGARA_DEBUGGER"));
#endif
    ComponentJson->SetObjectField(TEXT("culling"), Culling);
    Result->SetObjectField(TEXT("component"), ComponentJson);

    if (!Component->IsRegistered())
    {
        Report.Add(TEXT("COMPONENT_NOT_REGISTERED"), TEXT("Niagara component is not registered with its world."));
    }
    if (!Component->IsVisible())
    {
        Report.Add(TEXT("COMPONENT_HIDDEN"), TEXT("Niagara component visibility is off (IsVisible() == false)."));
    }
    if (Component->bHiddenInGame)
    {
        Report.Add(TEXT("HIDDEN_IN_GAME"), TEXT("Niagara component is hidden in game (bHiddenInGame); the editor viewport still draws it."));
    }
    if (Actor->IsHiddenEd())
    {
        Report.Add(TEXT("ACTOR_HIDDEN_IN_EDITOR"), TEXT("Owning actor is hidden in the editor."));
    }
    if (!Component->GetRenderingEnabled())
    {
        Report.Add(TEXT("RENDERING_DISABLED"), TEXT("Niagara component rendering is disabled (SetRenderingEnabled(false))."));
    }
    if (!Component->IsActive())
    {
        Report.Add(TEXT("NOT_ACTIVE"), TEXT("Niagara component is not active."));
    }
    if (Component->IsComplete())
    {
        Report.Add(TEXT("SYSTEM_COMPLETE"), FString::Printf(TEXT("System instance is complete (executionState=%s)."),
            ExecutionStateName(Component->GetExecutionState())));
    }
    if (!Component->bAutoActivate)
    {
        Report.Add(TEXT("NOT_AUTO_ACTIVATE"), TEXT("autoActivate is off; the effect plays only when something activates it."));
    }

    // ---- scalability ----
    TSharedPtr<FJsonObject> Scalability = MakeShared<FJsonObject>();
    int32 CVarValue = 0;
    if (TryReadCVarInt(TEXT("fx.Niagara.QualityLevel"), CVarValue))
    {
        Scalability->SetNumberField(TEXT("niagaraQualityLevel"), CVarValue);
    }
    else
    {
        Report.NotMeasured(TEXT("scalability.niagaraQualityLevel"), TEXT("console variable fx.Niagara.QualityLevel not registered"));
    }
    if (TryReadCVarInt(TEXT("sg.EffectsQuality"), CVarValue))
    {
        Scalability->SetNumberField(TEXT("effectsQuality"), CVarValue);
    }
    else
    {
        Report.NotMeasured(TEXT("scalability.effectsQuality"), TEXT("console variable sg.EffectsQuality not registered"));
    }
    const bool bSystemAllowed = System->IsAllowedByScalability();
    Scalability->SetBoolField(TEXT("systemAllowedAtQuality"), bSystemAllowed);
    if (!bSystemAllowed)
    {
        Report.Add(TEXT("SYSTEM_NOT_ALLOWED_AT_QUALITY"), TEXT("The system's platform set excludes the current platform / quality level."));
    }
    if (UNiagaraEffectType* EffectType = System->GetEffectType())
    {
        Scalability->SetStringField(TEXT("effectType"), EffectType->GetPathName());
        Scalability->SetStringField(TEXT("cullReaction"), CullReactionName(EffectType->CullReaction));
        Scalability->SetBoolField(TEXT("allowCullingForLocalPlayers"), EffectType->bAllowCullingForLocalPlayers);
        if (const UNiagaraSignificanceHandler* Handler = EffectType->GetSignificanceHandler())
        {
            Scalability->SetStringField(TEXT("significanceHandler"), Handler->GetClass()->GetName());
        }
        else
        {
            Scalability->SetField(TEXT("significanceHandler"), MakeShared<FJsonValueNull>());
        }
    }
    else
    {
        Scalability->SetField(TEXT("effectType"), MakeShared<FJsonValueNull>());
    }
    // Resolved for the active platform set and quality level (UNiagaraSystem::ResolveScalabilitySettings).
    const FNiagaraSystemScalabilitySettings& Settings = System->GetScalabilitySettings();
    TSharedPtr<FJsonObject> SettingsJson = MakeShared<FJsonObject>();
    SettingsJson->SetBoolField(TEXT("cullByDistance"), Settings.bCullByDistance != 0);
    SettingsJson->SetNumberField(TEXT("maxDistance"), Settings.MaxDistance);
    SettingsJson->SetBoolField(TEXT("cullMaxInstanceCount"), Settings.bCullMaxInstanceCount != 0);
    SettingsJson->SetNumberField(TEXT("maxInstances"), Settings.MaxInstances);
    SettingsJson->SetBoolField(TEXT("cullPerSystemMaxInstanceCount"), Settings.bCullPerSystemMaxInstanceCount != 0);
    SettingsJson->SetNumberField(TEXT("maxSystemInstances"), Settings.MaxSystemInstances);
    SettingsJson->SetBoolField(TEXT("cullWhenNotRendered"), Settings.VisibilityCulling.bCullWhenNotRendered != 0);
    SettingsJson->SetNumberField(TEXT("maxTimeWithoutRender"), Settings.VisibilityCulling.MaxTimeWithoutRender);
    SettingsJson->SetBoolField(TEXT("cullByViewFrustum"), Settings.VisibilityCulling.bCullByViewFrustum != 0);
    SettingsJson->SetNumberField(TEXT("maxTimeOutsideViewFrustum"), Settings.VisibilityCulling.MaxTimeOutsideViewFrustum);
    Scalability->SetObjectField(TEXT("settings"), SettingsJson);

    // ---- bounds and camera ----
    const FBoxSphereBounds& Bounds = Component->Bounds;
    TSharedPtr<FJsonObject> BoundsJson = BoxJson(Bounds.GetBox());
    BoundsJson->SetObjectField(TEXT("center"), VectorJson(Bounds.Origin));
    BoundsJson->SetNumberField(TEXT("sphereRadius"), Bounds.SphereRadius);
    BoundsJson->SetBoolField(TEXT("systemFixedBounds"), System->bFixedBounds != 0);
    BoundsJson->SetBoolField(TEXT("componentFixedBoundsOverride"), Component->GetSystemFixedBounds().IsValid != 0);
    if (Bounds.SphereRadius <= UE_KINDA_SMALL_NUMBER)
    {
        Report.Add(TEXT("BOUNDS_EMPTY"), TEXT("Component bounds have zero extent; the renderer culls zero-size bounds."));
    }
    double CameraDistance = 0.0;
    bool bCameraDistanceMeasured = false;
    if (TSharedPtr<FJsonObject> Camera = DescribeCamera(Bounds, Report, CameraDistance, bCameraDistanceMeasured))
    {
        BoundsJson->SetObjectField(TEXT("camera"), Camera);
    }
    Result->SetObjectField(TEXT("bounds"), BoundsJson);

    if (bCameraDistanceMeasured)
    {
        Scalability->SetNumberField(TEXT("cameraDistance"), CameraDistance);
        const bool bWithin = !Settings.bCullByDistance || CameraDistance <= Settings.MaxDistance;
        Scalability->SetBoolField(TEXT("withinMaxDistance"), bWithin);
        if (!bWithin && !bCulledByDistance)
        {
            Report.Add(TEXT("CULLED_BY_DISTANCE"), FString::Printf(
                TEXT("Camera is %.0f cm from the bounds centre, beyond the scalability maxDistance %.0f cm; distance culling removes it where scalability runs."),
                CameraDistance, Settings.MaxDistance));
        }
    }
    else
    {
        Report.NotMeasured(TEXT("scalability.withinMaxDistance"), TEXT("no camera distance"));
    }
    Result->SetObjectField(TEXT("scalability"), Scalability);

    // ---- emitters and renderers ----
    TArray<FNiagaraEmitterInstance*> EmitterInstances;
    if (Instance)
    {
        for (auto& EmitterRef : Instance->GetEmitters())
        {
            EmitterInstances.Add(&EmitterRef.Get());
        }
    }
    TArray<TSharedPtr<FJsonValue>> Emitters;
    const TArray<FNiagaraEmitterHandle>& Handles = System->GetEmitterHandles();
    for (int32 EmitterIndex = 0; EmitterIndex < Handles.Num(); ++EmitterIndex)
    {
        const FNiagaraEmitterHandle& Handle = Handles[EmitterIndex];
        const FString Name = Handle.GetName().ToString();
        TSharedPtr<FJsonObject> EmitterJson = MakeShared<FJsonObject>();
        EmitterJson->SetStringField(TEXT("name"), Name);
        EmitterJson->SetBoolField(TEXT("enabled"), Handle.GetIsEnabled());
        if (!Handle.GetIsEnabled())
        {
            Report.Add(TEXT("EMITTER_DISABLED"), TEXT("Emitter is disabled in the system."), Name);
        }

        const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
        if (Data)
        {
            const bool bAllowed = Data->IsAllowedByScalability();
            EmitterJson->SetBoolField(TEXT("allowedAtQuality"), bAllowed);
            if (!bAllowed)
            {
                Report.Add(TEXT("EMITTER_NOT_ALLOWED_AT_QUALITY"),
                    TEXT("Emitter's platform set excludes the current platform / quality level."), Name);
            }
            EmitterJson->SetStringField(TEXT("simTarget"), Data->SimTarget == ENiagaraSimTarget::GPUComputeSim ? TEXT("gpu") : TEXT("cpu"));
            EmitterJson->SetStringField(TEXT("calculateBoundsMode"), BoundsModeName(Data->CalculateBoundsMode));
        }
        else
        {
            Report.NotMeasured(FString::Printf(TEXT("emitters.%s.allowedAtQuality"), *Name), TEXT("emitter handle has no emitter data"));
        }
        EmitterJson->SetBoolField(TEXT("fixedBounds"),
            (Data && Data->CalculateBoundsMode == ENiagaraEmitterCalculateBoundMode::Fixed) ||
            Component->GetEmitterFixedBounds(Handle.GetName()).IsValid != 0);

        FNiagaraEmitterInstance* EmitterInstance = EmitterInstances.IsValidIndex(EmitterIndex) ? EmitterInstances[EmitterIndex] : nullptr;
        if (EmitterInstance)
        {
            const ENiagaraExecutionState State = EmitterInstance->GetExecutionState();
            const int32 Count = EmitterInstance->GetNumParticles();
            // FNiagaraEmitterInstance::GetNumParticles reads the GPU context only once the readback
            // fence has passed, and returns TotalSpawnedParticles otherwise.
            bool bExact = true;
            if (const FNiagaraComputeExecutionContext* GpuContext = EmitterInstance->GetGPUContext())
            {
                bExact = !bGpuShadersPending &&
                    static_cast<uint32>(GpuContext->ParticleCountReadFence) <= static_cast<uint32>(GpuContext->ParticleCountWriteFence);
            }
            EmitterJson->SetStringField(TEXT("executionState"), ExecutionStateName(State));
            EmitterJson->SetNumberField(TEXT("particleCount"), Count);
            EmitterJson->SetBoolField(TEXT("countExact"), bExact);
            if (Handle.GetIsEnabled() && State != ENiagaraExecutionState::Active)
            {
                Report.Add(TEXT("EMITTER_NOT_ACTIVE"), FString::Printf(TEXT("Emitter execution state is %s."), ExecutionStateName(State)), Name);
            }
            if (!bExact)
            {
                Report.Add(TEXT("GPU_COUNT_INEXACT"), FString::Printf(
                    TEXT("GPU particle count %d is not an exact readback (fence pending or GPU shaders still compiling)."), Count), Name);
            }
            else if (Count == 0 && Handle.GetIsEnabled())
            {
                Report.Add(TEXT("NO_PARTICLES"), TEXT("Emitter has 0 live particles."), Name);
            }
        }
        else
        {
            Report.NotMeasured(FString::Printf(TEXT("emitters.%s.particleCount"), *Name), TEXT("no live emitter instance"));
        }

        TArray<TSharedPtr<FJsonValue>> Renderers;
        if (Data)
        {
            const TArray<UNiagaraRendererProperties*>& RendererProps = Data->GetRenderers();
            if (RendererProps.Num() == 0 && Handle.GetIsEnabled())
            {
                Report.Add(TEXT("NO_RENDERERS"), TEXT("Emitter has no renderers; its particles are never drawn."), Name);
            }
            for (int32 RendererIndex = 0; RendererIndex < RendererProps.Num(); ++RendererIndex)
            {
                const UNiagaraRendererProperties* Renderer = RendererProps[RendererIndex];
                if (!Renderer)
                {
                    continue;
                }
                TSharedPtr<FJsonObject> RendererJson = MakeShared<FJsonObject>();
                RendererJson->SetNumberField(TEXT("index"), RendererIndex);
                RendererJson->SetStringField(TEXT("class"), Renderer->GetClass()->GetName());
                RendererJson->SetBoolField(TEXT("enabled"), Renderer->GetIsEnabled());
                const bool bSimTargetSupported = Renderer->IsSimTargetSupported(Data->SimTarget);
                RendererJson->SetBoolField(TEXT("simTargetSupported"), bSimTargetSupported);
                if (!Renderer->GetIsEnabled())
                {
                    Report.Add(TEXT("RENDERER_DISABLED"), FString::Printf(TEXT("%s is disabled."), *Renderer->GetClass()->GetName()), Name, RendererIndex);
                }
                if (!bSimTargetSupported)
                {
                    Report.Add(TEXT("RENDERER_SIM_TARGET_UNSUPPORTED"), FString::Printf(TEXT("%s does not support the emitter's %s simulation."),
                        *Renderer->GetClass()->GetName(), Data->SimTarget == ENiagaraSimTarget::GPUComputeSim ? TEXT("GPU") : TEXT("CPU")), Name, RendererIndex);
                }
                TArray<UMaterialInterface*> Materials;
                Renderer->GetUsedMaterials(EmitterInstance, Materials);
                TArray<TSharedPtr<FJsonValue>> MaterialRows;
                for (UMaterialInterface* Material : Materials)
                {
                    MaterialRows.Add(MakeShared<FJsonValueObject>(DescribeMaterial(Material, *Renderer, Name, RendererIndex, Report)));
                }
                RendererJson->SetArrayField(TEXT("materials"), MaterialRows);
                Renderers.Add(MakeShared<FJsonValueObject>(RendererJson));
            }
        }
        EmitterJson->SetArrayField(TEXT("renderers"), Renderers);
        Emitters.Add(MakeShared<FJsonValueObject>(EmitterJson));
    }
    Result->SetArrayField(TEXT("emitters"), Emitters);

    // Leave a placed effect the way it was found when it was not playing before the advance.
    if (SystemPath.IsEmpty() && Seconds > 0.0 && !bActiveBefore && Component->IsActive())
    {
        Component->DeactivateImmediate();
        Result->SetBoolField(TEXT("restoredInactive"), !Component->IsActive());
    }

    Result->SetArrayField(TEXT("findings"), Report.Findings);
    Result->SetObjectField(TEXT("unmeasured"), Report.Unmeasured);
    Ctx.SendSuccess(Result);
    return true;
}
