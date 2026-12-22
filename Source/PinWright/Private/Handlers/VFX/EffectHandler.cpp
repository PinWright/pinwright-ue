// Copyright (c) 2026 Alexander Penkin. MIT License.

// EffectHandler.cpp - Migrated from PinWright_EffectHandlers.cpp
// effect.set_niagara_parameter, effect.step_and_capture, effect.capture_sheet, effect.spawn_niagara (editor-only: the label
// lookup needs Handlers/Niagara/NiagaraInstanceUtils, the capture drives the level editor viewport,
// spawn waits on Niagara compiles). The game-safe effect.* verbs (debug shapes, activate/deactivate/
// advance, cleanup) moved to PinWrightRuntime Private/Handlers/VFX/EffectHandler.cpp.

#include "Handlers/HandlerRegistration.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/Niagara/NiagaraCompileVerdict.h"
#include "Handlers/Niagara/NiagaraCompileWait.h"
#include "Handlers/Niagara/NiagaraDumpBuilder.h"
#include "Handlers/ParamAliasUtils.h"
#include "Handlers/ParamSpec.h"
#include "Handlers/ErrorCodes.h"
#include "Handlers/Render/OpenLevelCapture.h"
#include "Handlers/VFX/EffectRuntimeUtils.h"
#include "Handlers/VFX/EffectSpawnTestHooks.h"
#include "Handlers/VFX/EffectContactSheet.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "PinWrightGlobals.h"
#include "PinWrightHelpers.h"
#include "PinWrightSubsystem.h"
#include "Utils/AssetUtils.h"
#include "Utils/ActorUtils.h"
#include "Utils/ScopedWorldTimeDilation.h"

#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "UObject/UnrealType.h"

#if __has_include("Subsystems/EditorActorSubsystem.h")
#include "Subsystems/EditorActorSubsystem.h"
#elif __has_include("EditorActorSubsystem.h")
#include "EditorActorSubsystem.h"
#endif
#if __has_include("NiagaraActor.h")
#include "NiagaraActor.h"
#endif
#if __has_include("NiagaraComponent.h")
#include "NiagaraComponent.h"
#endif
#if __has_include("NiagaraSystem.h")
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "Handlers/Niagara/NiagaraInstanceUtils.h"
#endif
#if __has_include("NiagaraEmitter.h")
#include "NiagaraEmitter.h"
#endif
#if __has_include("NiagaraScript.h")
#include "NiagaraScript.h"
#endif
#if __has_include("NiagaraDataInterface.h")
#include "NiagaraDataInterface.h"
#endif
#if __has_include("NiagaraSimulationStageBase.h")
#include "NiagaraSimulationStageBase.h"
#endif
#if __has_include("NiagaraRendererProperties.h")
#include "NiagaraRendererProperties.h"
#endif
#if __has_include("Engine/PointLight.h")
#include "Engine/PointLight.h"
#endif
#if __has_include("Engine/SpotLight.h")
#include "Engine/SpotLight.h"
#endif
#if __has_include("Engine/DirectionalLight.h")
#include "Engine/DirectionalLight.h"
#endif
#if __has_include("Engine/RectLight.h")
#include "Engine/RectLight.h"
#endif
#if __has_include("Components/LightComponent.h")
#include "Components/LightComponent.h"
#endif
#if __has_include("Components/PointLightComponent.h")
#include "Components/PointLightComponent.h"
#endif
#if __has_include("Components/SpotLightComponent.h")
#include "Components/SpotLightComponent.h"
#endif
#if __has_include("Components/RectLightComponent.h")
#include "Components/RectLightComponent.h"
#endif
#if __has_include("Components/DirectionalLightComponent.h")
#include "Components/DirectionalLightComponent.h"
#endif
#include "Utils/RenderingAvailability.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "NiagaraEffectType.h"
#include "NiagaraEmitterHandle.h"
#include "Handlers/Render/BitmapPaint.h"
#if __has_include("NiagaraSystemInstanceController.h")
#include "NiagaraComputeExecutionContext.h"
#include "NiagaraDataSet.h"
#include "NiagaraDataSetAccessor.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraPlatformSet.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraSystemInstanceController.h"
#endif

// ---------------------------------------------------------------------------
// Static helpers
// ---------------------------------------------------------------------------

// Parse scale from payload - supports array [x,y,z] or single number
static FVector ParseScale(const TSharedPtr<FJsonObject>& Payload)
{
    TArray<double> ScaleArr = {1, 1, 1};
    const TArray<TSharedPtr<FJsonValue>>* ScaleJsonArr = nullptr;
    if (Payload->TryGetArrayField(TEXT("scale"), ScaleJsonArr) && ScaleJsonArr && ScaleJsonArr->Num() >= 3)
    {
        ScaleArr[0] = (*ScaleJsonArr)[0]->AsNumber();
        ScaleArr[1] = (*ScaleJsonArr)[1]->AsNumber();
        ScaleArr[2] = (*ScaleJsonArr)[2]->AsNumber();
    }
    else if (Payload->TryGetNumberField(TEXT("scale"), ScaleArr[0]))
    {
        ScaleArr[1] = ScaleArr[2] = ScaleArr[0];
    }
    return FVector(ScaleArr[0], ScaleArr[1], ScaleArr[2]);
}


// Per-call options of step_and_capture that only effect.capture_sheet sets: a moving emitter whose
// path must continue across tiles of one run.
struct FEffectStepOptions
{
    FVector Velocity = FVector::ZeroVector;
    bool bRestoreLocation = true;
    // Continue the system as it is: no Activate call, so a burst that already completed stays
    // completed instead of being restarted by Activate(false).
    bool bContinue = false;
};

static bool EffectHandlerStepAndCapture(FHandlerContext& Ctx);
static bool EffectHandlerStepAndCaptureWith(FHandlerContext& Ctx, const FEffectStepOptions& Options);
static bool EffectHandlerSpawnNiagara(FHandlerContext& Ctx);
static bool EffectHandlerSetNiagaraParameter(FHandlerContext& Ctx);

// The editor world's actor by label, or with bAllowPie while PIE runs, the PIE world's: an
// ejected PIE viewport shows the game's own world (runtime-loaded content, game lighting).
static bool ResolveEffectTarget(const FString& SystemName, const bool bAllowPie,
    PinWrightEffectRuntime::FNiagaraTarget& OutTarget, FString& OutCode, FString& OutMessage)
{
    UWorld* PieWorld = bAllowPie && GEditor ? GEditor->PlayWorld.Get() : nullptr;
    if (!PieWorld)
    {
        return PinWrightEffectRuntime::ResolveTarget(SystemName, OutTarget, OutCode, OutMessage);
    }
    for (AActor* Actor : PinWrightEffectRuntime::GetWorldActors(*PieWorld))
    {
        if (Actor && PinWrightEffectRuntime::GetActorLabel(*Actor).Equals(SystemName, ESearchCase::IgnoreCase))
        {
            if (UNiagaraComponent* Component = Actor->FindComponentByClass<UNiagaraComponent>())
            {
                OutTarget.Actor = Actor;
                OutTarget.Component = Component;
                return true;
            }
        }
    }
    OutCode = ErrorCodes::ERR_SYSTEM_NOT_FOUND;
    OutMessage = FString::Printf(TEXT("Niagara system '%s' not found in the PIE world."), *SystemName);
    return false;
}

// ===========================================================================
// effect.set_niagara_parameter
// ===========================================================================
REGISTER_RPC_HANDLER("effect.set_niagara_parameter", "effect", "Set a parameter on a Niagara component",
    RPC_PARAMS(
        RPC_PARAM_OPT("systemName", "string", "Actor label of the Niagara system"),
        RPC_PARAM_REQ("parameterName", "string", "Name of the parameter to set"),
        RPC_PARAM_OPT("parameterType", "string", "Type: Float, Int, Bool, Vector2, Vector, Color (default Float)"),
        RPC_PARAM_OPT("value", "any", "Value to set: number, bool, [x,y] / {x,y}, [x,y,z] / {x,y,z}, or [r,g,b(,a)]"),
        RPC_PARAM_OPT("allowPieWorld", "boolean", "Find systemName in the running PIE world instead of the editor world.")
    ))
{
    return EffectHandlerSetNiagaraParameter(Ctx);
}

// Named so effect.capture_sheet can apply its `parameters` through the same checks.
static bool EffectHandlerSetNiagaraParameter(FHandlerContext& Ctx)
{
    const TSharedPtr<FJsonObject>& LocalPayload = Ctx.GetRawPayload();

    FString SystemName = Ctx.GetString(TEXT("systemName"));
    FString ParameterName = Ctx.GetString(TEXT("parameterName"));
    FString ParameterType = Ctx.GetString(TEXT("parameterType"));
    if (ParameterName.IsEmpty())
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("parameterName required"));
        return true;
    }
    if (ParameterType.IsEmpty())
        ParameterType = TEXT("Float");

    UE_LOG(LogPinWrightSubsystem, Verbose,
           TEXT("SetNiagaraParameter: Looking for actor '%s' to set param '%s'"),
           *SystemName, *ParameterName);

    if (!GEditor)
    {
        Ctx.SendError(ErrorCodes::ERR_EDITOR_NOT_AVAILABLE, TEXT("Editor not available"));
        return true;
    }
    UEditorActorSubsystem* ActorSS = GEditor->GetEditorSubsystem<UEditorActorSubsystem>();
    if (!ActorSS)
    {
        Ctx.SendError(ErrorCodes::ERR_EDITOR_ACTOR_SUBSYSTEM_MISSING, TEXT("EditorActorSubsystem not available"));
        return true;
    }

    const FName ParamName(*ParameterName);
    const TSharedPtr<FJsonValue> ValueField = LocalPayload->TryGetField(TEXT("value"));

    // allowPieWorld: the running PIE world's actors (effect.capture_sheet passes it through).
    UWorld* PieWorld = Ctx.GetBool(TEXT("allowPieWorld"), false) ? GEditor->PlayWorld.Get() : nullptr;
    TArray<AActor*> AllActors = PieWorld ? PinWrightEffectRuntime::GetWorldActors(*PieWorld) : ActorSS->GetAllLevelActors();
    bool bApplied = false;
    bool bActorFound = false;
    bool bComponentFound = false;
    bool bParameterExists = false;

    for (AActor* Actor : AllActors)
    {
        if (!Actor)
            continue;
        if (!Actor->GetActorLabel().Equals(SystemName, ESearchCase::IgnoreCase))
            continue;

        bActorFound = true;
        UNiagaraComponent* NiComp = Actor->FindComponentByClass<UNiagaraComponent>();
        if (!NiComp)
        {
            bComponentFound = false;
            break;
        }
        bComponentFound = true;

        // Reject names that aren't declared on the system. SetVariable* forwards to
        // OverrideParameters.SetParameterValue(..., bAdd=true), which silently CREATES an
        // entry for any unknown name, so without this check a typo'd / wrong-prefix /
        // wrong-type name would write nothing yet still report applied:true. A single
        // classification distinguishes a bad type from an unknown name for the error ladder
        // below, so neither needs to re-run the type allow-list.
        const PinWrightNiagara::EParameterLookup ParamLookup =
            PinWrightNiagara::ClassifyComponentParameter(NiComp, ParamName, ParameterType);
        if (ParamLookup != PinWrightNiagara::EParameterLookup::Found)
        {
            break;
        }
        bParameterExists = true;

        if (ParameterType.Equals(TEXT("Float"), ESearchCase::IgnoreCase))
        {
            double NumberValue = 0.0;
            bool bHasNumber = LocalPayload->TryGetNumberField(TEXT("value"), NumberValue);
            if (!bHasNumber && ValueField.IsValid())
            {
                if (ValueField->Type == EJson::Number)
                {
                    NumberValue = ValueField->AsNumber();
                    bHasNumber = true;
                }
                else if (ValueField->Type == EJson::Object)
                {
                    const TSharedPtr<FJsonObject> Obj = ValueField->AsObject();
                    if (Obj.IsValid())
                        bHasNumber = Obj->TryGetNumberField(TEXT("v"), NumberValue);
                }
            }
            if (bHasNumber)
            {
                NiComp->SetVariableFloat(ParamName, static_cast<float>(NumberValue));
                bApplied = true;
            }
        }
        else if (ParameterType.Equals(TEXT("Vector"), ESearchCase::IgnoreCase))
        {
            const TArray<TSharedPtr<FJsonValue>>* ArrValue = nullptr;
            const TSharedPtr<FJsonObject>* ObjValue = nullptr;
            if (LocalPayload->TryGetArrayField(TEXT("value"), ArrValue) && ArrValue && ArrValue->Num() >= 3)
            {
                const float X = static_cast<float>((*ArrValue)[0]->AsNumber());
                const float Y = static_cast<float>((*ArrValue)[1]->AsNumber());
                const float Z = static_cast<float>((*ArrValue)[2]->AsNumber());
                NiComp->SetVariableVec3(ParamName, FVector(X, Y, Z));
                bApplied = true;
            }
            else if (LocalPayload->TryGetObjectField(TEXT("value"), ObjValue) && ObjValue)
            {
                double VX = 0, VY = 0, VZ = 0;
                (*ObjValue)->TryGetNumberField(TEXT("x"), VX);
                (*ObjValue)->TryGetNumberField(TEXT("y"), VY);
                (*ObjValue)->TryGetNumberField(TEXT("z"), VZ);
                NiComp->SetVariableVec3(ParamName, FVector((float)VX, (float)VY, (float)VZ));
                bApplied = true;
            }
        }
        else if (ParameterType.Equals(TEXT("Color"), ESearchCase::IgnoreCase))
        {
            const TArray<TSharedPtr<FJsonValue>>* ArrValue = nullptr;
            if (LocalPayload->TryGetArrayField(TEXT("value"), ArrValue) && ArrValue && ArrValue->Num() >= 3)
            {
                const float R = static_cast<float>((*ArrValue)[0]->AsNumber());
                const float G = static_cast<float>((*ArrValue)[1]->AsNumber());
                const float B = static_cast<float>((*ArrValue)[2]->AsNumber());
                const float Alpha = ArrValue->Num() > 3 ? static_cast<float>((*ArrValue)[3]->AsNumber()) : 1.0f;
                NiComp->SetVariableLinearColor(ParamName, FLinearColor(R, G, B, Alpha));
                bApplied = true;
            }
        }
        else if (ParameterType.Equals(TEXT("Bool"), ESearchCase::IgnoreCase))
        {
            bool bValue = false;
            bool bHasBool = LocalPayload->TryGetBoolField(TEXT("value"), bValue);
            if (bHasBool)
            {
                NiComp->SetVariableBool(ParamName, bValue);
                bApplied = true;
            }
        }
        else if (ParameterType.Equals(TEXT("Int"), ESearchCase::IgnoreCase))
        {
            double NumberValue = 0.0;
            // A fractional value is not an int; refusing beats silently truncating 2.7 to 2.
            if (LocalPayload->TryGetNumberField(TEXT("value"), NumberValue) &&
                FMath::IsFinite(NumberValue) && NumberValue == FMath::RoundToDouble(NumberValue) &&
                FMath::Abs(NumberValue) <= static_cast<double>(MAX_int32))
            {
                NiComp->SetVariableInt(ParamName, static_cast<int32>(NumberValue));
                bApplied = true;
            }
        }
        else if (ParameterType.Equals(TEXT("Vector2"), ESearchCase::IgnoreCase))
        {
            const TArray<TSharedPtr<FJsonValue>>* ArrValue = nullptr;
            const TSharedPtr<FJsonObject>* ObjValue = nullptr;
            if (LocalPayload->TryGetArrayField(TEXT("value"), ArrValue) && ArrValue && ArrValue->Num() >= 2)
            {
                NiComp->SetVariableVec2(ParamName, FVector2D((*ArrValue)[0]->AsNumber(), (*ArrValue)[1]->AsNumber()));
                bApplied = true;
            }
            else if (LocalPayload->TryGetObjectField(TEXT("value"), ObjValue) && ObjValue)
            {
                double VX = 0, VY = 0;
                if ((*ObjValue)->TryGetNumberField(TEXT("x"), VX) && (*ObjValue)->TryGetNumberField(TEXT("y"), VY))
                {
                    NiComp->SetVariableVec2(ParamName, FVector2D(VX, VY));
                    bApplied = true;
                }
            }
        }

        break;
    }

    TSharedPtr<FJsonObject> Resp = MakeShared<FJsonObject>();
    Resp->SetBoolField(TEXT("success"), bApplied);
    Resp->SetBoolField(TEXT("applied"), bApplied);
    Resp->SetStringField(TEXT("actorName"), SystemName);
    Resp->SetStringField(TEXT("parameterName"), ParameterName);
    Resp->SetStringField(TEXT("parameterType"), ParameterType);

    if (bApplied)
    {
        Ctx.SendSuccess(Resp);
    }
    else
    {
        FString ErrMsg = TEXT("Niagara parameter not applied");
        FString ErrCode = ErrorCodes::ERR_SET_NIAGARA_PARAM_FAILED;
        if (!bActorFound)
        {
            ErrMsg = FString::Printf(TEXT("Actor '%s' not found"), *SystemName);
            ErrCode = ErrorCodes::ERR_ACTOR_NOT_FOUND;
        }
        else if (!bComponentFound)
        {
            ErrMsg = FString::Printf(TEXT("Actor '%s' has no Niagara component"), *SystemName);
            ErrCode = ErrorCodes::ERR_COMPONENT_NOT_FOUND;
        }
        else if (!PinWrightNiagara::IsSupportedRuntimeParameterType(ParameterType))
        {
            ErrMsg = FString::Printf(TEXT("Invalid parameter type: %s"), *ParameterType);
            ErrCode = ErrorCodes::ERR_INVALID_ARGUMENT;
        }
        else if (!bParameterExists)
        {
            ErrMsg = FString::Printf(
                TEXT("Niagara system on '%s' has no %s user parameter named '%s'"),
                *SystemName, *ParameterType, *ParameterName);
            ErrCode = ErrorCodes::ERR_PARAMETER_NOT_FOUND;
        }
        Ctx.SendError(ErrCode, ErrMsg);
    }
    return true;
}

// ===========================================================================
// effect.step_and_capture
// ===========================================================================
REGISTER_RPC_HANDLER("effect.step_and_capture", "effect",
    "Reset and activate a placed Niagara system, settle viewport exposure, freeze editor-world "
    "time, advance the system to one requested instant, capture that exact frame, and restore time.",
    RPC_PARAMS(
        RPC_PARAM_REQ_ALIAS("systemName", "string", "Actor label of the Niagara system (also accepts actorName)", "actorName"),
        RPC_PARAM_OPT("reset", "boolean", "Reset the Niagara system before sampling (default true)."),
        RPC_PARAM_OPT("seconds", "number", "Requested simulation age in seconds, up to 60. Mutually exclusive with frames."),
        RPC_PARAM_OPT("frames", "integer", "Whole simulation frames to advance, from 1 through 10000. Mutually exclusive with seconds; default 1."),
        RPC_PARAM_OPT("deltaTime", "number", "Seconds per simulation step. Default 1/60; the actual per-step delta must be at least 0.0001 seconds and frames * deltaTime must not exceed 60 seconds. With seconds, the uniform step is reduced when needed."),
        RPC_PARAM_OPT("filename", "filepath", "Output filename inside Saved/Screenshots/OpenLevel. The .png extension is appended if missing."),
        RPC_PARAM_OPT("width", "number", "Output width in pixels. Default 768."),
        RPC_PARAM_OPT("height", "number", "Output height in pixels. Default 768."),
        RPC_PARAM_OPT("location", "object", "Level viewport camera location {x, y, z}."),
        RPC_PARAM_OPT("rotation", "object", "Level viewport camera rotation {pitch, yaw, roll}."),
        RPC_PARAM_OPT("projectionMode", "string", "'perspective' (default) or 'orthographic'."),
        RPC_PARAM_OPT("fov", "number", "Perspective field of view in degrees. Default 50."),
        RPC_PARAM_OPT("allowBlank", "boolean", "Accept an intentionally near-uniform black frame. Default false."),
        FParamSpec{TEXT("orthoWidth"), TEXT("number"),
            TEXT("Orthographic frame width in world centimetres. Default 2000. Alias: orthoWorldWidth."),
            false, TEXT("2000"), TArray<FString>({TEXT("orthoWorldWidth")})},
        RPC_PARAM_OPT("viewDistanceScale", "number", "Scoped r.ViewDistanceScale override; omit to use the capture default."),
        RPC_PARAM_OPT("exposure", "object|number", PINWRIGHT_EXPOSURE_PARAM_DESC),
        RPC_PARAM_OPT("cleanRender", "boolean", PINWRIGHT_CLEAN_RENDER_PARAM_DESC),
        RPC_PARAM_OPT("hideEditorSprites", "boolean", PINWRIGHT_HIDE_EDITOR_SPRITES_PARAM_DESC),
        RPC_PARAM_OPT("viewMode", "string", PINWRIGHT_VIEW_MODE_PARAM_DESC),
        RPC_PARAM_OPT("subject", "object", "Optional world or actor framing subject, matching render.capture_open_level."),
        RPC_PARAM_OPT("velocity", "object", "Move the Niagara actor at this world velocity {x, y, z} (cm/s) while advancing, one step at a time, so a trail or a moving emitter is simulated as it would be in motion. The actor is put back where it started afterwards."),
        RPC_PARAM_OPT("allowPieWorld", "boolean", "Resolve systemName in the running PIE world and capture the ejected PIE level viewport (render.capture_open_level allowPieWorld). Default false: the editor world.")
    ))
{
    return EffectHandlerStepAndCapture(Ctx);
}

// Named so effect.capture_sheet can run one capture per tile through a response-capturing context.
static bool EffectHandlerStepAndCapture(FHandlerContext& Ctx)
{
    FEffectStepOptions Options;
    if (Ctx.GetRawPayload()->HasField(TEXT("velocity")))
    {
        FString Error;
        if (!PinWrightImage::ParseWorldPointField(Ctx.GetRawPayload(), TEXT("velocity"), Options.Velocity, Error))
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, TEXT("velocity: ") + Error);
            return true;
        }
    }
    return EffectHandlerStepAndCaptureWith(Ctx, Options);
}

static bool EffectHandlerStepAndCaptureWith(FHandlerContext& Ctx, const FEffectStepOptions& Options)
{
    if (!PinWrightRendering::RequireRenderer(Ctx))
    {
        return true;
    }

    const TSharedPtr<FJsonObject>& Payload = Ctx.GetRawPayload();
    FString SystemName = Ctx.GetString(TEXT("systemName"));
    if (SystemName.IsEmpty())
    {
        Payload->TryGetStringField(TEXT("actorName"), SystemName);
    }

    const bool bHasSeconds = Payload->HasField(TEXT("seconds"));
    const bool bHasFrames = Payload->HasField(TEXT("frames"));
    if (bHasSeconds && bHasFrames)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
            TEXT("seconds and frames are mutually exclusive; provide at most one time form"));
        return true;
    }

    const auto SendInvalidTimeParams = [&Ctx](const TCHAR* Reason)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS,
            FString::Printf(TEXT("%s %s"), Reason,
                *PinWrightEffectStepAndCaptureLimits::Describe()));
    };

    double RequestedSeconds = 0.0;
    double RequestedDeltaTime = 1.0 / 60.0;
    Payload->TryGetNumberField(TEXT("deltaTime"), RequestedDeltaTime);
    if (!FMath::IsFinite(RequestedDeltaTime) ||
        RequestedDeltaTime < PinWrightEffectStepAndCaptureLimits::MinActualStepDeltaSeconds)
    {
        SendInvalidTimeParams(TEXT("deltaTime is non-finite or below the supported minimum."));
        return true;
    }

    double RequestedSteps = 1.0;
    double StepDeltaSeconds = RequestedDeltaTime;
    FString TimeMode = TEXT("frames");
    if (bHasSeconds)
    {
        Payload->TryGetNumberField(TEXT("seconds"), RequestedSeconds);
        if (!(RequestedSeconds > 0.0) || !FMath::IsFinite(RequestedSeconds))
        {
            SendInvalidTimeParams(TEXT("seconds must be a finite number greater than zero."));
            return true;
        }
        if (RequestedSeconds > PinWrightEffectStepAndCaptureLimits::MaxSimulatedSeconds)
        {
            SendInvalidTimeParams(TEXT("seconds exceeds the supported total simulated duration."));
            return true;
        }

        const double StepRatio = RequestedSeconds / RequestedDeltaTime;
        const double RoundedStepRatio = FMath::RoundToDouble(StepRatio);
        const double RequiredSteps = FMath::IsNearlyEqual(StepRatio, RoundedStepRatio, 1e-9)
            ? RoundedStepRatio
            : FMath::CeilToDouble(StepRatio);
        RequestedSteps = FMath::Max(1.0, RequiredSteps);
        StepDeltaSeconds = RequestedSeconds / RequestedSteps;
        TimeMode = TEXT("seconds");
    }
    else
    {
        double RequestedFrames = 1.0;
        Payload->TryGetNumberField(TEXT("frames"), RequestedFrames);
        RequestedSteps = RequestedFrames;
        RequestedSeconds = StepDeltaSeconds * RequestedSteps;
    }

    PinWrightEffectStepAndCaptureLimits::FPreparedSimulation PreparedSimulation;
    FString ValidationError;
    if (!PinWrightEffectStepAndCaptureLimits::Prepare(
            RequestedSteps, StepDeltaSeconds, PreparedSimulation, ValidationError))
    {
        SendInvalidTimeParams(*ValidationError);
        return true;
    }
    const int32 Steps = PreparedSimulation.Steps;
    const float SimulationDeltaTime = PreparedSimulation.SimulationDeltaTime;

    PinWrightEffectRuntime::FNiagaraTarget Target;
    FString ErrorCode;
    FString ErrorMessage;
    if (!ResolveEffectTarget(
            SystemName, Ctx.GetBool(TEXT("allowPieWorld"), false), Target, ErrorCode, ErrorMessage))
    {
        Ctx.SendError(ErrorCode, ErrorMessage);
        return true;
    }

    UWorld* World = Target.Actor.IsValid() ? Target.Actor->GetWorld() : nullptr;
    FScopedWorldTimeDilation TimeGuard(World);
    if (!TimeGuard.IsAvailable())
    {
        Ctx.SendError(ErrorCodes::ERR_NO_WORLD_SETTINGS,
            TEXT("The Niagara actor's world has no WorldSettings"));
        return true;
    }

    const bool bReset = Ctx.GetBool(TEXT("reset"), true);
    PinWrightEffectRuntime::FAdvanceResult AdvanceResult;
    PinWrightRenderCapture::FViewportCaptureHooks Hooks;
    Hooks.BeforeWarmup = [&Target, bReset, &Options](FString& OutErrorCode, FString& OutErrorMessage)
    {
        if (Options.bContinue)
        {
            return true;
        }
        if (!PinWrightEffectRuntime::Activate(
                Target, bReset, OutErrorCode, OutErrorMessage))
        {
            return false;
        }
        UNiagaraComponent* Component = Target.Component.Get();
        if (!Component || !Component->IsActive())
        {
            OutErrorCode = ErrorCodes::ERR_ACTION_FAILED;
            OutErrorMessage = TEXT("Niagara system did not become active after reset/activation");
            return false;
        }
        return true;
    };
    AActor* MovingActor = Options.Velocity.IsZero() ? nullptr : Target.Actor.Get();
    const FVector MotionStart = MovingActor ? MovingActor->GetActorLocation() : FVector::ZeroVector;
    ON_SCOPE_EXIT
    {
        if (MovingActor && Options.bRestoreLocation && IsValid(MovingActor))
        {
            MovingActor->SetActorLocation(MotionStart);
        }
    };
    // The warm-up settle exists so auto exposure has converged before time stops. A pinned
    // exposure has nothing to converge; the frame mean then still moves because the effect
    // itself animates (a flash, spark streaks) while the warm-up draws, which is no reason to fail.
    PinWrightRenderCapture::FExposurePin ExposurePin;
    {
        FString IgnoredCode;
        FString IgnoredMessage;
        PinWrightRenderCapture::ParseExposurePin(Ctx.GetRawPayload(), ExposurePin, IgnoredCode, IgnoredMessage);
    }
    const bool bExposurePinned = ExposurePin.WantsPin();
    Hooks.BeforeFinalFrame =
        [&Target, &TimeGuard, &AdvanceResult, Steps, SimulationDeltaTime, MovingActor, &Options, bExposurePinned](
            const PinWrightRenderCapture::FViewportCaptureOutput& SettledCapture,
            FString& OutErrorCode, FString& OutErrorMessage)
    {
        if (!SettledCapture.bWarmupSettled && !bExposurePinned)
        {
            OutErrorCode = ErrorCodes::ERR_CAPTURE_FAILED;
            OutErrorMessage = TEXT("Viewport exposure did not settle before the world-time freeze (auto exposure; a bright, ")
                TEXT("animating effect in frame can keep the frame mean moving). Pin exposure, e.g. exposure: 0, to capture anyway.");
            return false;
        }
        if (!TimeGuard.Freeze())
        {
            OutErrorCode = ErrorCodes::ERR_NO_WORLD_SETTINGS;
            OutErrorMessage = TEXT("Failed to freeze the Niagara actor's world time");
            return false;
        }
        if (!MovingActor)
        {
            return PinWrightEffectRuntime::Advance(
                Target, Steps, SimulationDeltaTime, AdvanceResult,
                OutErrorCode, OutErrorMessage);
        }
        // One tick per move: Niagara derives the owner velocity from the transform change of
        // each tick, so moving once and advancing N steps would show a teleport, not motion.
        for (int32 Step = 0; Step < Steps; ++Step)
        {
            MovingActor->SetActorLocation(MovingActor->GetActorLocation() + Options.Velocity * SimulationDeltaTime);
            PinWrightEffectRuntime::FAdvanceResult StepResult;
            if (!PinWrightEffectRuntime::Advance(
                    Target, 1, SimulationDeltaTime, StepResult, OutErrorCode, OutErrorMessage))
            {
                return false;
            }
            AdvanceResult.SimulatedSeconds += StepResult.SimulatedSeconds;
            if (StepResult.bStoppedEarly && !AdvanceResult.bStoppedEarly)
            {
                AdvanceResult.bStoppedEarly = true;
                AdvanceResult.StopReason = StepResult.StopReason;
            }
        }
        return true;
    };
    Hooks.AfterFinalFrame = [&TimeGuard]()
    {
        TimeGuard.Restore();
    };

    const PinWrightOpenLevelCapture::FSuccessDecorator DecorateSuccess =
        [&Target, &TimeGuard, SystemName, bReset, TimeMode, Steps, SimulationDeltaTime,
            RequestedSeconds, &AdvanceResult, MovingActor, &Options](
            const PinWrightRenderCapture::FViewportCaptureOutput& Capture,
            const TSharedPtr<FJsonObject>& Result)
    {
        TSharedPtr<FJsonObject> Effect = MakeShared<FJsonObject>();
        Effect->SetStringField(TEXT("actorName"), SystemName);
        Effect->SetBoolField(TEXT("reset"), bReset);
        Effect->SetStringField(TEXT("timeMode"), TimeMode);
        Effect->SetNumberField(TEXT("steps"), Steps);
        Effect->SetNumberField(TEXT("deltaTime"), static_cast<double>(SimulationDeltaTime));
        Effect->SetNumberField(TEXT("sampledSeconds"), RequestedSeconds);
        Effect->SetNumberField(TEXT("requestedSeconds"), RequestedSeconds);
        Effect->SetNumberField(TEXT("simulatedSeconds"), AdvanceResult.SimulatedSeconds);
        if (AdvanceResult.bStoppedEarly)
        {
            Effect->SetBoolField(TEXT("stoppedEarly"), true);
            Effect->SetStringField(TEXT("stopReason"), AdvanceResult.StopReason);
        }
        Effect->SetBoolField(TEXT("exposureSettledBeforeFreeze"), Capture.bWarmupSettled);
        if (UNiagaraComponent* Component = Target.Component.Get())
        {
            Effect->SetBoolField(TEXT("active"), Component->IsActive());
            Effect->SetObjectField(TEXT("particles"), PinWrightEffectContactSheet::ReadParticles(*Component));
        }
        if (MovingActor)
        {
            Effect->SetObjectField(TEXT("velocity"), PinWrightImage::MakeVectorObject(Options.Velocity));
            Effect->SetObjectField(TEXT("emitterLocation"), PinWrightImage::MakeVectorObject(MovingActor->GetActorLocation()));
        }

        TSharedPtr<FJsonObject> WorldTime = MakeShared<FJsonObject>();
        WorldTime->SetNumberField(TEXT("before"), TimeGuard.GetOriginalTimeDilation());
        WorldTime->SetNumberField(TEXT("frozen"), TimeGuard.GetFrozenTimeDilation());
        WorldTime->SetBoolField(TEXT("restored"), TimeGuard.WasRestored());
        Effect->SetObjectField(TEXT("worldTimeDilation"), WorldTime);
        Result->SetObjectField(TEXT("effect"), Effect);
    };

    return PinWrightOpenLevelCapture::Handle(Ctx, Hooks, DecorateSuccess);
}

// ===========================================================================
// effect.spawn_niagara
// ===========================================================================
REGISTER_RPC_MUTATING_HANDLER("effect.spawn_niagara", "effect",
    "Spawn and activate a compiled Niagara system, then report the measured component state",
    RPC_PARAMS(
        RPC_PARAM_REQ("systemPath", "string", "Asset path to the Niagara system"),
        RPC_PARAM_OPT("location", "array|object", "Location [x,y,z] or {x,y,z}"),
        RPC_PARAM_OPT("rotation", "array", "Rotation [pitch,yaw,roll]"),
        RPC_PARAM_OPT("scale", "array|number", "Scale [x,y,z] or uniform"),
        RPC_PARAM_OPT("autoDestroy", "boolean", "Auto destroy after effect (default false)"),
        RPC_PARAM_OPT("attachToActor", "string", "Actor label to attach to"),
        RPC_PARAM_OPT_ALIAS("name", "string", "Actor label (also accepts actorName)", "actorName")
    ))
{
    return EffectHandlerSpawnNiagara(Ctx);
}

// Named so effect.capture_sheet can place a transient system with the same compile wait and checks.
static bool EffectHandlerSpawnNiagara(FHandlerContext& Ctx)
{
    const TSharedPtr<FJsonObject>& LocalPayload = Ctx.GetRawPayload();

    FString SystemPath = Ctx.GetString(TEXT("systemPath"));
    if (SystemPath.IsEmpty())
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("systemPath required"));
        return true;
    }

    FVector Loc = PinWrightEffectRuntime::ParseLocationFromPayload(LocalPayload, TEXT("location"));

    // Rotation
    TArray<double> RotArr = {0, 0, 0};
    const TArray<TSharedPtr<FJsonValue>>* RA = nullptr;
    if (LocalPayload->TryGetArrayField(TEXT("rotation"), RA) && RA && RA->Num() >= 3)
    {
        RotArr[0] = (*RA)[0]->AsNumber();
        RotArr[1] = (*RA)[1]->AsNumber();
        RotArr[2] = (*RA)[2]->AsNumber();
    }

    // Scale
    FVector Scale = ParseScale(LocalPayload);

    const bool bAutoDestroy = LocalPayload->HasField(TEXT("autoDestroy"))
        ? GetJsonBoolField(LocalPayload, TEXT("autoDestroy"))
        : false;
    FString AttachToActor;
    LocalPayload->TryGetStringField(TEXT("attachToActor"), AttachToActor);

    if (!GEditor)
    {
        Ctx.SendError(ErrorCodes::ERR_EDITOR_NOT_AVAILABLE, TEXT("Editor not available"));
        return true;
    }
    FString ResolvedWorldMode;
    UWorld* TargetWorld = McpActorUtils::ResolveQueryWorld(TEXT("auto"), ResolvedWorldMode);
    if (!TargetWorld)
    {
        Ctx.SendError(ErrorCodes::ERR_WORLD_NOT_FOUND, TEXT("No valid editor or PIE world available for spawn"));
        return true;
    }

    const FResolvedAsset ResolvedSystem = ResolveAsset(SystemPath, /*bLoadObject=*/true);
    if (!ResolvedSystem.Object)
    {
        Ctx.SendError(ErrorCodes::ERR_SYSTEM_NOT_FOUND,
            FString::Printf(TEXT("Niagara system asset not found: %s"), *SystemPath));
        return true;
    }
    UNiagaraSystem* System = Cast<UNiagaraSystem>(ResolvedSystem.Object);
    if (!System)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ASSET_TYPE,
            FString::Printf(TEXT("'%s' is a %s, but effect.spawn_niagara requires a NiagaraSystem"),
                *SystemPath, *ResolvedSystem.Object->GetClass()->GetName()));
        return true;
    }

    AActor* Parent = nullptr;
    if (!AttachToActor.IsEmpty())
    {
        Parent = McpActorUtils::FindActorByName(TargetWorld, AttachToActor);
        if (!Parent)
        {
            AActor* OtherWorldParent = McpActorUtils::FindActorByName(nullptr, AttachToActor);
            UWorld* OtherWorld = OtherWorldParent ? OtherWorldParent->GetWorld() : nullptr;
            if (OtherWorld && OtherWorld != TargetWorld)
            {
                TSharedPtr<FJsonObject> State = MakeShared<FJsonObject>();
                State->SetStringField(TEXT("requestedAttachmentParent"), AttachToActor);
                State->SetStringField(TEXT("targetWorld"), TargetWorld->GetPathName());
                State->SetStringField(TEXT("parentWorld"), OtherWorld->GetPathName());
                Ctx.SendError(ErrorCodes::ERR_ATTACH_FAILED,
                    TEXT("Requested attachment parent belongs to a different world"), State);
                return true;
            }
            Ctx.SendError(ErrorCodes::ERR_ACTOR_NOT_FOUND,
                FString::Printf(TEXT("Requested attachment parent not found: %s"), *AttachToActor));
            return true;
        }
        if (Parent->GetWorld() != TargetWorld)
        {
            Ctx.SendError(ErrorCodes::ERR_ATTACH_FAILED,
                TEXT("Requested attachment parent belongs to a different world"));
            return true;
        }
    }

    // Spawning is the demand that on-demand compilation defers to, so this wait may drain a
    // request that is only queued - UNiagaraComponent::Activate flushes the same one itself. A
    // system whose compile was deferred at load reports the request outstanding forever while
    // nothing is actively compiling, and refusing on it made the asset permanently unspawnable.
    const PinWrightNiagara::FCompileWaitOutcome CompileWait =
        PinWrightNiagara::WaitForSystemCompile(*System, /*bMayFlushRequestCompile=*/true);
    const TSharedPtr<FJsonObject> Compile = NiagaraDumpBuilder::BuildCompileDiagnosticsJson(System);
    const PinWrightNiagara::FCompileVerdict CompileVerdict =
        PinWrightNiagara::ReadCompileVerdict(Compile);
    // Measured with the predicate the refusal below is decided on. The diagnostics block reports
    // the GPU-inclusive queue, which is a wider question than whether this system can be run.
    const bool bCompilePending = PinWrightNiagara::HasPendingCompileWork(*System);
    const bool bCompileReady = PinWrightNiagara::IsSystemReadyAfterCompileWait(
        *System,
        CompileWait,
        CompileVerdict.Check == PinWrightNiagara::EScriptCompileCheck::Failed);
    FString CompileStatus = PinWrightNiagara::ScriptCompileCheckToString(CompileVerdict.Check);
    if (bCompileReady)
    {
        // On-demand compilation may leave duplicated script status fields uninitialized even
        // though Niagara's executable state is ready. Engine readiness is authoritative there.
        CompileStatus = TEXT("passed");
    }
    else if (CompileWait.bTimedOut)
    {
        CompileStatus = TEXT("timedOut");
    }
    else if (bCompilePending)
    {
        CompileStatus = TEXT("outstanding");
    }

    TSharedPtr<FJsonObject> CompileState = MakeShared<FJsonObject>();
    CompileState->SetStringField(TEXT("systemPath"), System->GetPathName());
    CompileState->SetStringField(TEXT("compileStatus"), CompileStatus);
    CompileState->SetBoolField(TEXT("compileWaited"), CompileWait.bWaited);
    CompileState->SetNumberField(TEXT("compileWaitedMs"), CompileWait.WaitedSeconds * 1000.0);
    CompileState->SetBoolField(TEXT("compileTimedOut"), CompileWait.bTimedOut);
    CompileState->SetBoolField(TEXT("outstandingCompilationRequests"), bCompilePending);
    CompileState->SetObjectField(TEXT("compile"), Compile);
    if (!bCompileReady)
    {
        FString Message = FString::Printf(
            TEXT("Niagara system '%s' is not compiled and ready to spawn (compileStatus=%s)"),
            *SystemPath, *CompileStatus);
        if (CompileVerdict.FailedScripts.Num() > 0)
        {
            Message += TEXT(": ") +
                PinWrightNiagara::DescribeScriptCompileFailure(CompileVerdict.FailedScripts[0]);
        }
        Ctx.SendError(ErrorCodes::ERR_SYSTEM_NOT_COMPILED, Message, CompileState);
        return true;
    }

    const FRotator SpawnRot(static_cast<float>(RotArr[0]), static_cast<float>(RotArr[1]), static_cast<float>(RotArr[2]));
    FActorSpawnParameters SpawnParams;
    SpawnParams.SpawnCollisionHandlingOverride =
        ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButAlwaysSpawn;
    AActor* Spawned = TargetWorld->SpawnActor<AActor>(
        ANiagaraActor::StaticClass(), Loc, SpawnRot, SpawnParams);
    if (!Spawned)
    {
        Ctx.SendError(ErrorCodes::ERR_SPAWN_FAILED, TEXT("Failed to spawn NiagaraActor"));
        return true;
    }

    UNiagaraComponent* NiComp = Spawned->FindComponentByClass<UNiagaraComponent>();
    if (!NiComp)
    {
        const bool bDestroyedAfterFailure = TargetWorld->DestroyActor(Spawned);
        TSharedPtr<FJsonObject> State = MakeShared<FJsonObject>();
        State->SetStringField(TEXT("systemPath"), System->GetPathName());
        State->SetBoolField(TEXT("componentFound"), false);
        State->SetBoolField(TEXT("active"), false);
        State->SetBoolField(TEXT("destroyedAfterFailure"), bDestroyedAfterFailure);
        Ctx.SendError(ErrorCodes::ERR_EFFECT_NOT_ACTIVE,
            TEXT("Spawned NiagaraActor has no Niagara component to activate"), State);
        return true;
    }

    // ANiagaraActor registers its component while spawning. SetAsset on that registered component
    // auto-activates it, so prepare it while unregistered and explicitly activate exactly once only
    // after every requested property and attachment has been applied.
    NiComp->UnregisterComponent();
    NiComp->SetAutoActivate(false);
    NiComp->SetAsset(System);
    NiComp->SetWorldScale3D(Scale);
    NiComp->SetAutoDestroy(bAutoDestroy);

    if (Parent && !Spawned->AttachToActor(Parent, FAttachmentTransformRules::KeepWorldTransform))
    {
        const bool bDestroyedAfterFailure = TargetWorld->DestroyActor(Spawned);
        TSharedPtr<FJsonObject> State = MakeShared<FJsonObject>();
        State->SetStringField(TEXT("requestedAttachmentParent"), AttachToActor);
        State->SetBoolField(TEXT("attached"), false);
        State->SetBoolField(TEXT("destroyedAfterFailure"), bDestroyedAfterFailure);
        Ctx.SendError(ErrorCodes::ERR_ATTACH_FAILED,
            FString::Printf(TEXT("Failed to attach Niagara actor to '%s'"), *AttachToActor), State);
        return true;
    }

    // Set actor label
    FString Name;
    LocalPayload->TryGetStringField(TEXT("name"), Name);
    if (Name.IsEmpty())
        LocalPayload->TryGetStringField(TEXT("actorName"), Name);

    if (!Name.IsEmpty())
    {
        Spawned->SetActorLabel(Name);
    }
    else
    {
        Spawned->SetActorLabel(FString::Printf(TEXT("Niagara_%lld"), FDateTime::Now().ToUnixTimestamp()));
    }

    NiComp->RegisterComponent();
    const FString ComponentPath = NiComp->GetPathName();
    NiComp->Activate(true);
#if WITH_DEV_AUTOMATION_TESTS
    if (PinWrightEffectSpawnTestHooks::ForceInactiveAfterActivation())
    {
        NiComp->DeactivateImmediate();
    }
#endif

    const bool bActorAlive = IsValid(Spawned);
    const bool bComponentAlive = IsValid(NiComp);
    const bool bAssignedSystem = bComponentAlive && NiComp->GetAsset() == System;
    const bool bActive = bComponentAlive && NiComp->IsActive();
    const FBoolProperty* AutoDestroyProperty =
        FindFProperty<FBoolProperty>(UNiagaraComponent::StaticClass(), TEXT("bAutoDestroy"));
    const bool bAutoDestroyMeasured = bComponentAlive && AutoDestroyProperty != nullptr;
    const bool bMeasuredAutoDestroy = bAutoDestroyMeasured &&
        AutoDestroyProperty->GetPropertyValue_InContainer(NiComp);
    const bool bAttached = bActorAlive && Parent && Spawned->GetAttachParentActor() == Parent;
    if (!bActorAlive || !bComponentAlive || !bAssignedSystem || !bActive || !bAutoDestroyMeasured ||
        bMeasuredAutoDestroy != bAutoDestroy ||
        (Parent && !bAttached))
    {
        TSharedPtr<FJsonObject> State = MakeShared<FJsonObject>();
        State->SetStringField(TEXT("systemPath"), System->GetPathName());
        State->SetStringField(TEXT("componentPath"), ComponentPath);
        State->SetBoolField(TEXT("componentAlive"), bComponentAlive);
        State->SetBoolField(TEXT("systemAssigned"), bAssignedSystem);
        State->SetBoolField(TEXT("active"), bActive);
        State->SetBoolField(TEXT("autoDestroy"), bMeasuredAutoDestroy);
        State->SetBoolField(TEXT("autoDestroyMeasured"), bAutoDestroyMeasured);
        State->SetBoolField(TEXT("attached"), bAttached);
        State->SetStringField(TEXT("compileStatus"), CompileStatus);
        const bool bDestroyedAfterFailure = !bActorAlive || TargetWorld->DestroyActor(Spawned);
        State->SetBoolField(TEXT("destroyedAfterFailure"), bDestroyedAfterFailure);
        Ctx.SendError(ErrorCodes::ERR_EFFECT_NOT_ACTIVE,
            TEXT("Spawned Niagara component did not reach the requested active state"), State);
        return true;
    }

    UE_LOG(LogPinWrightSubsystem, Display,
           TEXT("spawn_niagara: Spawned actor '%s' (ID: %u)"),
           *Spawned->GetActorLabel(), Spawned->GetUniqueID());

    TSharedPtr<FJsonObject> Resp = MakeShared<FJsonObject>();
    AddActorVerification(Resp, Spawned);
    Resp->SetStringField(TEXT("systemPath"), System->GetPathName());
    Resp->SetStringField(TEXT("componentPath"), ComponentPath);
    Resp->SetBoolField(TEXT("systemAssigned"), bAssignedSystem);
    Resp->SetBoolField(TEXT("active"), bActive);
    Resp->SetBoolField(TEXT("autoDestroy"), bMeasuredAutoDestroy);
    Resp->SetBoolField(TEXT("autoDestroyMeasured"), bAutoDestroyMeasured);
    Resp->SetBoolField(TEXT("attached"), bAttached);
    if (Parent)
    {
        Resp->SetStringField(TEXT("attachmentParent"), Parent->GetPathName());
    }
    Resp->SetStringField(TEXT("compileStatus"), CompileStatus);
    Resp->SetBoolField(TEXT("compileWaited"), CompileWait.bWaited);
    Resp->SetNumberField(TEXT("compileWaitedMs"), CompileWait.WaitedSeconds * 1000.0);
    Resp->SetBoolField(TEXT("compileTimedOut"), CompileWait.bTimedOut);
    Resp->SetBoolField(TEXT("outstandingCompilationRequests"), bCompilePending);
    Ctx.SendSuccess(Resp);
    return true;
}
// ===========================================================================
// effect.capture_sheet
// ===========================================================================
bool PinWrightEffectContactSheet::ComposeSheet(const TArray<PinWrightImage::FBitmap>& Tiles,
    const TArray<FString>& Labels, int32 Columns, PinWrightImage::FBitmap& Out, FString& OutError,
    const FIntPoint MinSheet)
{
    if (Tiles.Num() == 0 || !Tiles[0].IsValid())
    {
        OutError = TEXT("no valid tiles to compose");
        return false;
    }
    const int32 TileW = Tiles[0].Width;
    const int32 TileH = Tiles[0].Height;
    for (int32 i = 1; i < Tiles.Num(); ++i)
    {
        if (!Tiles[i].IsValid() || Tiles[i].Width != TileW || Tiles[i].Height != TileH)
        {
            OutError = FString::Printf(TEXT("tile %d is %dx%d, expected %dx%d"),
                i, Tiles[i].Width, Tiles[i].Height, TileW, TileH);
            return false;
        }
    }
    Columns = FMath::Clamp(Columns, 1, Tiles.Num());
    const int32 Rows = FMath::DivideAndRoundUp(Tiles.Num(), Columns);
    const int32 GridW = Columns * TileW + (Columns + 1) * GapPx;
    const int32 GridH = Rows * TileH + (Rows + 1) * GapPx;
    const int32 SheetW = FMath::Max(GridW, MinSheet.X);
    const int32 SheetH = FMath::Max(GridH, MinSheet.Y);
    if (!PinWrightImage::MakeBitmap(SheetW, SheetH, FColor(24, 24, 24, 255), Out, OutError))
    {
        return false;
    }
    const int32 OffsetX = (SheetW - GridW) / 2;
    const int32 OffsetY = (SheetH - GridH) / 2;
    // Label size follows tile size so a 768 px tile still reads at a glance.
    PinWrightBitmapPaint::FLabelStyle Style;
    Style.Scale = FMath::Clamp(TileH / 160, PinWrightBitmapPaint::DefaultLabelScale, 8);
    Style.PlatePaddingPx = Style.Scale * 2;
    for (int32 i = 0; i < Tiles.Num(); ++i)
    {
        const int32 X = OffsetX + GapPx + (i % Columns) * (TileW + GapPx);
        const int32 Y = OffsetY + GapPx + (i / Columns) * (TileH + GapPx);
        if (!PinWrightImage::BlitInto(Out, Tiles[i], X, Y, OutError))
        {
            return false;
        }
        if (Labels.IsValidIndex(i) && !Labels[i].IsEmpty())
        {
            PinWrightBitmapPaint::DrawLabel(Out.Surface(), Labels[i],
                X + Style.PlatePaddingPx + 2, Y + Style.PlatePaddingPx + 2, Style);
        }
    }
    return true;
}

bool PinWrightEffectContactSheet::ResizeFit(const PinWrightImage::FBitmap& Src, const int32 W, const int32 H,
    PinWrightImage::FBitmap& Out, FString& OutError)
{
    if (!Src.IsValid() || W < 1 || H < 1)
    {
        OutError = TEXT("nothing to resize");
        return false;
    }
    if (!PinWrightImage::MakeBitmap(W, H, FColor(24, 24, 24, 255), Out, OutError))
    {
        return false;
    }
    const double Scale = FMath::Min(static_cast<double>(W) / Src.Width, static_cast<double>(H) / Src.Height);
    const int32 DstW = FMath::Clamp(FMath::RoundToInt(Src.Width * Scale), 1, W);
    const int32 DstH = FMath::Clamp(FMath::RoundToInt(Src.Height * Scale), 1, H);
    const int32 OffX = (W - DstW) / 2;
    const int32 OffY = (H - DstH) / 2;
    const auto At = [&Src](const int32 X, const int32 Y) -> const FColor&
    {
        return Src.Pixels[FMath::Clamp(Y, 0, Src.Height - 1) * Src.Width + FMath::Clamp(X, 0, Src.Width - 1)];
    };
    for (int32 Y = 0; Y < DstH; ++Y)
    {
        const double SY = (Y + 0.5) / Scale - 0.5;
        const int32 Y0 = FMath::FloorToInt(SY);
        const double FY = SY - Y0;
        for (int32 X = 0; X < DstW; ++X)
        {
            const double SX = (X + 0.5) / Scale - 0.5;
            const int32 X0 = FMath::FloorToInt(SX);
            const double FX = SX - X0;
            const FColor& A = At(X0, Y0);
            const FColor& B = At(X0 + 1, Y0);
            const FColor& C = At(X0, Y0 + 1);
            const FColor& D = At(X0 + 1, Y0 + 1);
            const auto Mix = [FX, FY](const uint8 a, const uint8 b, const uint8 c, const uint8 d)
            {
                const double Top = a + (b - a) * FX;
                const double Bottom = c + (d - c) * FX;
                return static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Top + (Bottom - Top) * FY), 0, 255));
            };
            Out.Pixels[(OffY + Y) * W + OffX + X] =
                FColor(Mix(A.R, B.R, C.R, D.R), Mix(A.G, B.G, C.G, D.G), Mix(A.B, B.B, C.B, D.B), 255);
        }
    }
    return true;
}

int32 PinWrightEffectContactSheet::DrawBoundsOverlay(PinWrightImage::FBitmap& Tile, const FBox& Box,
    const FVector& Origin, const FVector& Location, const FRotator& Rotation, const double FovDeg)
{
    int32 Drawn = 0;
    const PinWrightBitmapPaint::FSurface Surface = Tile.Surface();
    const int32 Thickness = FMath::Max(1, Tile.Height / 360);
    if (Box.IsValid)
    {
        // Corner i takes max on X for bit 2, Y for bit 1, Z for bit 0; an edge flips one bit.
        FVector Corners[8];
        for (int32 i = 0; i < 8; ++i)
        {
            Corners[i] = FVector((i & 4) ? Box.Max.X : Box.Min.X, (i & 2) ? Box.Max.Y : Box.Min.Y, (i & 1) ? Box.Max.Z : Box.Min.Z);
        }
        static const int32 Edges[12][2] = {{0, 1}, {0, 2}, {0, 4}, {1, 3}, {1, 5}, {2, 3}, {2, 6}, {3, 7},
            {4, 5}, {4, 6}, {5, 7}, {6, 7}};
        const PinWrightBitmapPaint::FPaint Paint(FColor(255, 220, 0, 255));
        for (const auto& Edge : Edges)
        {
            FVector2D A;
            FVector2D B;
            if (ProjectPoint(Corners[Edge[0]], Location, Rotation, FovDeg, Tile.Width, Tile.Height, A) &&
                ProjectPoint(Corners[Edge[1]], Location, Rotation, FovDeg, Tile.Width, Tile.Height, B))
            {
                PinWrightBitmapPaint::DrawLine(Surface, FMath::RoundToInt(A.X), FMath::RoundToInt(A.Y),
                    FMath::RoundToInt(B.X), FMath::RoundToInt(B.Y), Thickness, Paint);
                ++Drawn;
            }
        }
    }
    FVector2D P;
    if (ProjectPoint(Origin, Location, Rotation, FovDeg, Tile.Width, Tile.Height, P))
    {
        const int32 Arm = FMath::Max(6, Tile.Height / 40);
        const PinWrightBitmapPaint::FPaint Paint(FColor(0, 255, 255, 255));
        const int32 X = FMath::RoundToInt(P.X);
        const int32 Y = FMath::RoundToInt(P.Y);
        PinWrightBitmapPaint::DrawLine(Surface, X - Arm, Y, X + Arm, Y, Thickness, Paint);
        PinWrightBitmapPaint::DrawLine(Surface, X, Y - Arm, X, Y + Arm, Thickness, Paint);
    }
    return Drawn;
}

FBox PinWrightEffectContactSheet::ReadComponentBounds(UNiagaraComponent& Component)
{
    return Component.CalcBounds(Component.GetComponentTransform()).GetBox();
}

FBox PinWrightEffectContactSheet::ReadParticleBounds(UNiagaraComponent& Component, int32& OutParticles, int32& OutGpuEmitters)
{
    FBox Box(ForceInit);
    OutParticles = 0;
    OutGpuEmitters = 0;
    const FNiagaraSystemInstanceControllerConstPtr Controller = Component.GetSystemInstanceController();
    FNiagaraSystemInstance* Instance = Controller.IsValid() ? Controller->GetSystemInstance_Unsafe() : nullptr;
    if (!Instance)
    {
        return Box;
    }
    static const FName PositionName(TEXT("Position"));
    for (const auto& EmitterRef : Instance->GetEmitters())
    {
        const FNiagaraEmitterInstance& Emitter = EmitterRef.Get();
        if (Emitter.IsDisabled() || Emitter.IsComplete())
        {
            continue;
        }
        // GPU particle positions never reach the CPU and Niagara has no GPU dynamic bounds: take the
        // emitter's own bounds (its fixed bounds, else what it caches), which are component-local.
        if (Emitter.GetGPUContext())
        {
            const FVersionedNiagaraEmitterData* EmitterData = Emitter.GetEmitterHandle().GetEmitterData();
            FBox Local = EmitterData && EmitterData->CalculateBoundsMode == ENiagaraEmitterCalculateBoundMode::Fixed
                ? EmitterData->FixedBounds : Emitter.GetBounds();
            if (Local.IsValid)
            {
                Box += Local.TransformBy(Component.GetComponentTransform());
                ++OutGpuEmitters;
            }
            continue;
        }
        const FNiagaraDataSet& Data = Emitter.GetParticleData();
        const FNiagaraDataBuffer* Current = Data.GetCurrentData();
        if (!Current || Current->GetNumInstances() == 0)
        {
            continue;
        }
        const FNiagaraDataSetReaderFloat<FNiagaraPosition> Reader =
            FNiagaraDataSetAccessor<FNiagaraPosition>::CreateReader(Data, PositionName);
        if (!Reader.IsValid())
        {
            continue;
        }
        const FNiagaraLWCConverter Converter = Instance->GetLWCConverter(Emitter.IsLocalSpace());
        const int32 Count = static_cast<int32>(Current->GetNumInstances());
        for (int32 i = 0; i < Count; ++i)
        {
            Box += Converter.ConvertSimulationPositionToWorld(Reader.GetSafe(i, FNiagaraPosition(ForceInitToZero)));
        }
        OutParticles += Count;
    }
    return Box;
}

FBox PinWrightEffectContactSheet::ReadBounds(UNiagaraComponent& Component)
{
    int32 Particles = 0;
    int32 GpuEmitters = 0;
    const FBox FromParticles = ReadParticleBounds(Component, Particles, GpuEmitters);
    return FromParticles.IsValid ? FromParticles : ReadComponentBounds(Component);
}

TSharedPtr<FJsonObject> PinWrightEffectContactSheet::ReadParticles(UNiagaraComponent& Component)
{
    TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
    const FNiagaraSystemInstanceControllerConstPtr Controller = Component.GetSystemInstanceController();
    FNiagaraSystemInstance* Instance = Controller.IsValid() ? Controller->GetSystemInstance_Unsafe() : nullptr;
    if (!Instance)
    {
        Out->SetStringField(TEXT("notMeasuredReason"), TEXT("no system instance"));
        return Out;
    }
    Out->SetNumberField(TEXT("systemAge"), Controller->GetAge());
    Out->SetBoolField(TEXT("complete"), Controller->IsComplete());
    int32 Total = 0;
    bool bAllExact = true;
    TArray<TSharedPtr<FJsonValue>> Emitters;
    for (const auto& EmitterRef : Instance->GetEmitters())
    {
        const FNiagaraEmitterInstance& Emitter = EmitterRef.Get();
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        Row->SetStringField(TEXT("name"), Emitter.GetEmitterHandle().GetName().ToString());
        const int32 Count = Emitter.GetNumParticles();
        bool bExact = true;
        // GetNumParticles reads the GPU count only once this fence has passed, else it returns
        // TotalSpawnedParticles, which ignores deaths.
        if (FNiagaraComputeExecutionContext* GpuContext = Emitter.GetGPUContext())
        {
            bExact = static_cast<uint32>(GpuContext->ParticleCountReadFence)
                <= static_cast<uint32>(GpuContext->ParticleCountWriteFence);
            Row->SetStringField(TEXT("simTarget"), TEXT("gpu"));
        }
        else
        {
            Row->SetStringField(TEXT("simTarget"), TEXT("cpu"));
        }
        Row->SetNumberField(TEXT("count"), Count);
        Row->SetBoolField(TEXT("countExact"), bExact);
        const ENiagaraExecutionState State = Emitter.GetExecutionState();
        Row->SetStringField(TEXT("state"), StaticEnum<ENiagaraExecutionState>()->GetNameStringByValue(static_cast<int64>(State)));
        Total += Count;
        bAllExact &= bExact;
        Emitters.Add(MakeShared<FJsonValueObject>(Row));
    }
    Out->SetNumberField(TEXT("total"), Total);
    Out->SetBoolField(TEXT("countExact"), bAllExact);
    Out->SetArrayField(TEXT("emitters"), Emitters);
    const auto AddBox = [&Out](const TCHAR* Field, const FBox& Box)
    {
        if (Box.IsValid)
        {
            TSharedPtr<FJsonObject> BoundsObj = MakeShared<FJsonObject>();
            BoundsObj->SetObjectField(TEXT("min"), PinWrightImage::MakeVectorObject(Box.Min));
            BoundsObj->SetObjectField(TEXT("max"), PinWrightImage::MakeVectorObject(Box.Max));
            BoundsObj->SetObjectField(TEXT("size"), PinWrightImage::MakeVectorObject(Box.GetSize()));
            Out->SetObjectField(Field, BoundsObj);
        }
    };
    // bounds: what culling uses (fixed bounds when the system sets them); particleBounds: where
    // the CPU particles are, plus each live GPU emitter's own bounds.
    AddBox(TEXT("bounds"), ReadComponentBounds(Component));
    int32 Measured = 0;
    int32 GpuEmitters = 0;
    AddBox(TEXT("particleBounds"), ReadParticleBounds(Component, Measured, GpuEmitters));
    Out->SetNumberField(TEXT("particleBoundsFrom"), Measured);
    Out->SetNumberField(TEXT("particleBoundsGpuEmitters"), GpuEmitters);
    return Out;
}

void PinWrightEffectContactSheet::FNiagaraQualityScope::Apply(UNiagaraSystem& InSystem, const int32 Quality)
{
    System = &InSystem;
    const auto Pin = [this, Quality](FNiagaraPlatformSet& Set)
    {
        Saved.Emplace(&Set, Set.OnOverrideQualityLevelDelegate);
        Set.OnOverrideQualityLevelDelegate.BindLambda([Quality]() { return Quality; });
    };
    Pin(InSystem.GetScalabilityPlatformSet());
    for (FNiagaraSystemScalabilityOverride& Override : InSystem.GetSystemScalabilityOverrides().Overrides)
    {
        Pin(Override.Platforms);
    }
    if (UNiagaraEffectType* EffectType = InSystem.GetEffectType())
    {
        for (FNiagaraSystemScalabilitySettings& Settings : EffectType->SystemScalabilitySettings.Settings)
        {
            Pin(Settings.Platforms);
        }
        for (FNiagaraEmitterScalabilitySettings& Settings : EffectType->EmitterScalabilitySettings.Settings)
        {
            Pin(Settings.Platforms);
        }
    }
    for (FNiagaraEmitterHandle& Handle : InSystem.GetEmitterHandles())
    {
        FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
        if (!Data)
        {
            continue;
        }
        Pin(Data->Platforms);
        for (FNiagaraEmitterScalabilityOverride& Override : Data->ScalabilityOverrides.Overrides)
        {
            Pin(Override.Platforms);
        }
        for (UNiagaraRendererProperties* Renderer : Data->GetRenderers())
        {
            if (Renderer)
            {
                Pin(Renderer->Platforms);
            }
        }
    }
    Refresh();
}

void PinWrightEffectContactSheet::FNiagaraQualityScope::Refresh() const
{
    // Platform sets cache IsActive per frame and systems cache emitter enable state; invalidate
    // both so this same call sees the new answer.
    FNiagaraPlatformSet::InvalidateCachedData();
    if (UNiagaraSystem* Sys = System.Get())
    {
        Sys->UpdateScalability();
    }
}

PinWrightEffectContactSheet::FNiagaraQualityScope::~FNiagaraQualityScope()
{
    for (TPair<FNiagaraPlatformSet*, FNiagaraPlatformSet::FOnOverrideQualityLevel>& Entry : Saved)
    {
        Entry.Key->OnOverrideQualityLevelDelegate = Entry.Value;
    }
    if (Saved.Num() > 0)
    {
        Refresh();
    }
}

namespace PinWrightEffectSheetArgs
{
    int32 ReadNiagaraQualityLevel()
    {
        const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("fx.Niagara.QualityLevel"));
        return CVar ? CVar->GetInt() : -1;
    }

    // "low".."cinematic" or 0..4.
    bool ParseQuality(const TSharedPtr<FJsonValue>& Value, int32& Out)
    {
        static const TCHAR* Names[] = {TEXT("low"), TEXT("medium"), TEXT("high"), TEXT("epic"), TEXT("cinematic")};
        double Number = 0.0;
        if (Value->TryGetNumber(Number))
        {
            Out = static_cast<int32>(Number);
            return Number == Out && Out >= 0 && Out <= 4;
        }
        const FString Text = Value->AsString();
        for (int32 i = 0; i < UE_ARRAY_COUNT(Names); ++i)
        {
            if (Text.Equals(Names[i], ESearchCase::IgnoreCase))
            {
                Out = i;
                return true;
            }
        }
        return false;
    }
}

REGISTER_RPC_HANDLER_TICK_UNSAFE("effect.capture_sheet", "effect",
    "Capture N instants of one Niagara system (placed, or spawned transiently from systemPath) and compose them into a labelled contact-sheet PNG: an N x N grid over a time range, from an orbit camera around the effect (or fitted to its measured bounds), one continuous run or a reset per tile, optional moving emitter, scoped effects quality, user parameters, a reference image tile and per-tile particle counts and bounds.",
    RPC_PARAMS(
        RPC_PARAM_OPT_ALIAS("systemName", "string", "Actor label of a placed Niagara system (also accepts actorName). Exactly one of systemName / systemPath.", "actorName"),
        RPC_PARAM_OPT("systemPath", "path", "NiagaraSystem asset to spawn transiently at spawnLocation for this call; the actor is destroyed afterwards. Exactly one of systemName / systemPath."),
        RPC_PARAM_OPT("spawnLocation", "object", "World location {x, y, z} for a systemPath spawn. Default origin."),
        RPC_PARAM_OPT("times", "array", "Simulation ages in seconds, one tile each (1..64 values, each > 0 and <= 60; increasing for timeline single). Default: duration * [0.1, 0.35, 0.8], labelled onset / peak / dissipation. Not with grid."),
        RPC_PARAM_DEF("duration", "number", "Effect duration in seconds used only to derive the default times and the default grid timeRange.", "2"),
        RPC_PARAM_OPT("grid", "integer", "N (1..8): N x N tiles at ages spread evenly over timeRange, N columns, sheet sized by sheetWidth / sheetHeight (default 1920 x 1080)."),
        RPC_PARAM_OPT("timeRange", "array", "[start, end] seconds for grid ages, 0 < start <= end <= 60. Default [duration / N^2, duration]."),
        RPC_PARAM_OPT("sheetWidth", "integer", "Whole-sheet width in pixels; tile size is derived. Default 1920 with grid. Not with width / height."),
        RPC_PARAM_OPT("sheetHeight", "integer", "Whole-sheet height in pixels; tile size is derived. Default 1080 with grid. Not with width / height."),
        RPC_PARAM_DEF("timeline", "string", "'single': one reset, then each tile continues the same run to its age (same particles, deterministic across tiles). 'reset': every tile resets and advances from zero.", "single"),
        RPC_PARAM_DEF("warmup", "boolean", "Capture the first instant once and discard it before the real tiles, so first-use GPU work (shaders, sim buffers) cannot blank tile 0.", "true"),
        RPC_PARAM_OPT("orbit", "object", "Camera relative to the effect, instead of location / rotation: {distance, yaw, pitch (camera rotation, degrees; default 0 / -15), targetOffset {x,y,z}, fitBounds (true, 'union' or 'tile': distance and focus from the effect's measured bounds over all tile ages), fill (with fitBounds, fraction of the tile the effect spans, 0.05-0.95, default 0.5)}. Follows a moving emitter."),
        RPC_PARAM_OPT("velocity", "object", "Move the emitter at this world velocity {x, y, z} (cm/s) while simulating, one step at a time; restored afterwards."),
        RPC_PARAM_OPT("effectsQuality", "string|integer", "Scoped effects scalability for the whole sheet: low|medium|high|epic|cinematic or 0..4; restored afterwards."),
        RPC_PARAM_OPT("parameters", "array", "User parameters set before the first tile, each {name, type, value} as effect.set_niagara_parameter (types Float, Int, Bool, Vector2, Vector, Color)."),
        RPC_PARAM_OPT("reference", "filepath", "Image (PNG/JPG) shown as the first tile, fitted to the tile size, and written as <filename>_ref.png for image.compare against any tile."),
        RPC_PARAM_DEF("referenceLabel", "string", "Caption of the reference tile.", "REF"),
        RPC_PARAM_DEF("drawBounds", "boolean", "Draw each tile's measured bounds box (yellow) and the emitter origin (cyan cross) on the sheet tiles. Perspective with a known camera only.", "false"),
        RPC_PARAM_OPT("labels", "array", "Tile captions, one string per time (3x5 font: letters, digits, . - : /). Default: onset/peak/dissipation for default times, else empty. The tile age is always appended."),
        RPC_PARAM_OPT("columns", "integer", "Tiles per sheet row. Default: N with grid, else all tiles in one row."),
        RPC_PARAM_OPT("filename", "filepath", "Base filename inside Saved/Screenshots/OpenLevel; tiles are <base>_tN.png and the sheet <base>_sheet.png. Default EffectSheet_<timestamp>."),
        RPC_PARAM_OPT("deltaTime", "number", "Seconds per simulation step, as effect.step_and_capture. Default 1/60."),
        RPC_PARAM_OPT("width", "number", "Tile width in pixels. Default 768."),
        RPC_PARAM_OPT("height", "number", "Tile height in pixels. Default 768."),
        RPC_PARAM_OPT("location", "object", "Level viewport camera location {x, y, z}. Not with orbit."),
        RPC_PARAM_OPT("rotation", "object", "Level viewport camera rotation {pitch, yaw, roll}. Not with orbit."),
        RPC_PARAM_OPT("projectionMode", "string", "'perspective' (default) or 'orthographic'."),
        RPC_PARAM_OPT("fov", "number", "Perspective field of view in degrees. Default 50."),
        RPC_PARAM_OPT("allowBlank", "boolean", "Accept an intentionally near-uniform black tile. Default false."),
        FParamSpec{TEXT("orthoWidth"), TEXT("number"),
            TEXT("Orthographic frame width in world centimetres. Default 2000. Alias: orthoWorldWidth."),
            false, TEXT("2000"), TArray<FString>({TEXT("orthoWorldWidth")})},
        RPC_PARAM_OPT("viewDistanceScale", "number", "Scoped r.ViewDistanceScale override; omit to use the capture default."),
        RPC_PARAM_OPT("exposure", "object|number", "Exposure pin, as effect.step_and_capture. Pin a fixed ev100 to make tiles comparable."),
        RPC_PARAM_OPT("cleanRender", "boolean", "Default true here (game show flag: no grid, gizmo, sprites or other editor overlays). " PINWRIGHT_CLEAN_RENDER_PARAM_DESC),
        RPC_PARAM_OPT("hideEditorSprites", "boolean", "Default true here. " PINWRIGHT_HIDE_EDITOR_SPRITES_PARAM_DESC),
        RPC_PARAM_OPT("viewMode", "string", "Scoped view mode for every tile, as effect.step_and_capture (shader_complexity, quad_overdraw, unlit, lighting_only, wireframe, ...)."),
        RPC_PARAM_OPT("allowPieWorld", "boolean", "Work in the running PIE world (systemName resolved there, systemPath spawned there) and capture the ejected PIE level viewport. Default false. Needed to review an effect in a world that only exists at runtime.")
    ))
{
    using namespace PinWrightEffectContactSheet;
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
    const auto Refuse = [&Ctx](const FString& Message)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, Message);
        return true;
    };

    // ---- times and labels ----
    TArray<double> Times;
    TArray<FString> Labels;
    const double Duration = Ctx.GetNumber(TEXT("duration"), 2.0);
    if (!(Duration > 0.0) || Duration > 60.0)
    {
        return Refuse(TEXT("duration must be in (0, 60] seconds"));
    }
    const bool bGrid = Payload->HasField(TEXT("grid"));
    int32 GridN = 0;
    if (bGrid)
    {
        GridN = Ctx.GetInt(TEXT("grid"));
        if (GridN < 1 || GridN > MaxGrid)
        {
            return Refuse(FString::Printf(TEXT("grid must be 1..%d"), MaxGrid));
        }
        if (Payload->HasField(TEXT("times")))
        {
            return Refuse(TEXT("grid and times are mutually exclusive"));
        }
        const int32 Count = GridN * GridN;
        double Start = Duration / Count;
        double End = Duration;
        if (const TArray<TSharedPtr<FJsonValue>>* Range = Ctx.GetArray(TEXT("timeRange")))
        {
            if (Range->Num() != 2 || !(*Range)[0]->TryGetNumber(Start) || !(*Range)[1]->TryGetNumber(End))
            {
                return Refuse(TEXT("timeRange must be [start, end] in seconds"));
            }
        }
        if (!(Start > 0.0) || End < Start || End > 60.0)
        {
            return Refuse(TEXT("timeRange must satisfy 0 < start <= end <= 60"));
        }
        Times = SpreadTimes(Count, Start, End);
    }
    else if (Payload->HasField(TEXT("timeRange")))
    {
        return Refuse(TEXT("timeRange needs grid"));
    }
    else if (!Payload->HasField(TEXT("times")))
    {
        for (const double Fraction : DefaultTimeFractions())
        {
            Times.Add(Duration * Fraction);
        }
        Labels = DefaultLabels();
    }
    else
    {
        const TArray<TSharedPtr<FJsonValue>>* TimesArray = Ctx.GetArray(TEXT("times"));
        if (!TimesArray || TimesArray->Num() < 1 || TimesArray->Num() > MaxTiles)
        {
            return Refuse(FString::Printf(TEXT("times must be an array of 1..%d numbers"), MaxTiles));
        }
        for (const TSharedPtr<FJsonValue>& Value : *TimesArray)
        {
            double Seconds = 0.0;
            if (!Value.IsValid() || !Value->TryGetNumber(Seconds) || !(Seconds > 0.0) || Seconds > 60.0)
            {
                return Refuse(TEXT("every times entry must be a number in (0, 60] seconds"));
            }
            Times.Add(Seconds);
        }
    }
    const FString Timeline = Ctx.GetString(TEXT("timeline"), TEXT("single")).ToLower();
    if (Timeline != TEXT("single") && Timeline != TEXT("reset"))
    {
        return Refuse(TEXT("timeline must be 'single' or 'reset'"));
    }
    const bool bSingle = Timeline == TEXT("single");
    for (int32 i = 1; bSingle && i < Times.Num(); ++i)
    {
        if (Times[i] <= Times[i - 1])
        {
            return Refuse(TEXT("timeline 'single' needs strictly increasing times (one run cannot go back); use timeline 'reset' for arbitrary order"));
        }
    }
    if (const TArray<TSharedPtr<FJsonValue>>* LabelArray = Ctx.GetArray(TEXT("labels")))
    {
        if (LabelArray->Num() != Times.Num())
        {
            return Refuse(FString::Printf(TEXT("labels has %d entries but there are %d times"), LabelArray->Num(), Times.Num()));
        }
        Labels.Reset();
        for (const TSharedPtr<FJsonValue>& Value : *LabelArray)
        {
            Labels.Add(Value.IsValid() ? Value->AsString() : FString());
        }
    }
    Labels.SetNum(Times.Num());
    for (int32 i = 0; i < Times.Num(); ++i)
    {
        // "T:" not a trailing "S": the 3x5 font draws S like 5, so "0.10S" read as 0.105.
        Labels[i] = FString::Printf(TEXT("%s T:%.2f"), *Labels[i], Times[i]).TrimStartAndEnd();
    }

    // ---- layout: tile size from width/height, or derived from a whole-sheet size ----
    const FString ReferencePath = Ctx.GetString(TEXT("reference"));
    const int32 TileCount = Times.Num() + (ReferencePath.IsEmpty() ? 0 : 1);
    const int32 Columns = Payload->HasField(TEXT("columns")) ? Ctx.GetInt(TEXT("columns")) : (bGrid ? GridN : TileCount);
    if (Columns < 1)
    {
        return Refuse(TEXT("columns must be >= 1"));
    }
    const int32 Rows = FMath::DivideAndRoundUp(TileCount, FMath::Min(Columns, TileCount));
    const bool bSheetSized = bGrid || Payload->HasField(TEXT("sheetWidth")) || Payload->HasField(TEXT("sheetHeight"));
    FIntPoint SheetSize = FIntPoint::ZeroValue;
    int32 TileW = static_cast<int32>(Ctx.GetNumber(TEXT("width"), 768));
    int32 TileH = static_cast<int32>(Ctx.GetNumber(TEXT("height"), 768));
    if (bSheetSized)
    {
        if (Payload->HasField(TEXT("width")) || Payload->HasField(TEXT("height")))
        {
            return Refuse(TEXT("width / height set the tile size and sheetWidth / sheetHeight (or grid) derive it; pass one form"));
        }
        SheetSize = FIntPoint(Ctx.GetInt(TEXT("sheetWidth"), DefaultSheetWidth), Ctx.GetInt(TEXT("sheetHeight"), DefaultSheetHeight));
        const FIntPoint Tile = TileSizeForSheet(SheetSize.X, SheetSize.Y, FMath::Min(Columns, TileCount), Rows);
        TileW = Tile.X;
        TileH = Tile.Y;
        if (TileW < 64 || TileH < 64)
        {
            return Refuse(FString::Printf(TEXT("a %dx%d sheet leaves %dx%d tiles for %d x %d; use a bigger sheet or fewer tiles (min 64 px)"),
                SheetSize.X, SheetSize.Y, TileW, TileH, FMath::Min(Columns, TileCount), Rows));
        }
    }

    // ---- camera, motion, quality ----
    const TSharedPtr<FJsonObject> Orbit = Ctx.GetObject(TEXT("orbit"));
    if (Orbit.IsValid() && (Payload->HasField(TEXT("location")) || Payload->HasField(TEXT("rotation"))))
    {
        return Refuse(TEXT("orbit places the camera; do not also pass location / rotation"));
    }
    FEffectStepOptions StepOptions;
    if (Payload->HasField(TEXT("velocity")))
    {
        FString Error;
        if (!PinWrightImage::ParseWorldPointField(Payload, TEXT("velocity"), StepOptions.Velocity, Error))
        {
            return Refuse(TEXT("velocity: ") + Error);
        }
    }
    const double Fov = Ctx.GetNumber(TEXT("fov"), 50.0);
    bool bFitBounds = false;
    bool bFitPerTile = false;
    double OrbitDistance = 0.0;
    double OrbitYaw = 0.0;
    double OrbitPitch = -15.0;
    double Fill = 0.5;
    FVector TargetOffset = FVector::ZeroVector;
    if (Orbit.IsValid())
    {
        if (const TSharedPtr<FJsonValue> FitValue = Orbit->TryGetField(TEXT("fitBounds")))
        {
            bool bFlag = false;
            const FString Mode = FitValue->Type == EJson::String ? FitValue->AsString().ToLower() : FString();
            // A string value also answers TryGetBool (as false), so test the type first.
            if (FitValue->Type == EJson::Boolean && FitValue->TryGetBool(bFlag))
            {
                bFitBounds = bFlag;
            }
            else if (Mode == TEXT("union") || Mode == TEXT("tile"))
            {
                bFitBounds = true;
                bFitPerTile = Mode == TEXT("tile");
            }
            else
            {
                return Refuse(TEXT("orbit.fitBounds must be true, false, 'union' or 'tile'"));
            }
        }
        Orbit->TryGetNumberField(TEXT("yaw"), OrbitYaw);
        Orbit->TryGetNumberField(TEXT("pitch"), OrbitPitch);
        Orbit->TryGetNumberField(TEXT("fill"), Fill);
        const bool bHasDistance = Orbit->TryGetNumberField(TEXT("distance"), OrbitDistance);
        if (Orbit->HasField(TEXT("targetOffset")))
        {
            FString Error;
            if (!PinWrightImage::ParseWorldPointField(Orbit, TEXT("targetOffset"), TargetOffset, Error))
            {
                return Refuse(TEXT("orbit.targetOffset: ") + Error);
            }
        }
        if (bFitBounds == bHasDistance)
        {
            return Refuse(TEXT("orbit needs exactly one of distance or fitBounds: true"));
        }
        if (bHasDistance && !(OrbitDistance > 0.0))
        {
            return Refuse(TEXT("orbit.distance must be > 0"));
        }
        if (!(Fill >= 0.05 && Fill <= 0.95))
        {
            return Refuse(TEXT("orbit.fill must be in [0.05, 0.95]"));
        }
    }
    int32 RequestedQuality = INDEX_NONE;
    if (const TSharedPtr<FJsonValue> QualityValue = Payload->TryGetField(TEXT("effectsQuality")))
    {
        if (!PinWrightEffectSheetArgs::ParseQuality(QualityValue, RequestedQuality))
        {
            return Refuse(TEXT("effectsQuality must be low|medium|high|epic|cinematic or 0..4"));
        }
    }
    const FString BaseName = PinWrightImage::SanitizeBaseName(Ctx.GetString(TEXT("filename")),
        FString::Printf(TEXT("EffectSheet_%s"), *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"))));

    // ---- optional transient spawn through effect.spawn_niagara (compile wait included) ----
    TWeakObjectPtr<AActor> SpawnedActor;
    bool bLevelWasDirty = false;
    UPackage* LevelPackage = nullptr;
    const bool bAllowPie = Ctx.GetBool(TEXT("allowPieWorld"), false);
    // effect.spawn_niagara spawns into PIE while PIE runs; without allowPieWorld the tiles would
    // look for that actor in the editor world and capture a frame without it.
    if (!SystemPath.IsEmpty() && !bAllowPie && GEditor && GEditor->PlayWorld)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
            TEXT("PIE is running, so a systemPath spawn would land in the PIE world: pass allowPieWorld:true (after editor.eject) to review it there, or stop PIE"));
        return true;
    }
    PinWrightEffectRuntime::FNiagaraTarget Target;
    if (!SystemPath.IsEmpty())
    {
        SystemName = FString::Printf(TEXT("PwEffectSheet_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short));
        if (UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr)
        {
            LevelPackage = EditorWorld->GetOutermost();
            bLevelWasDirty = LevelPackage && LevelPackage->IsDirty();
        }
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
        EffectHandlerSpawnNiagara(SpawnCtx);
        if (!SpawnCapture.bSuccess)
        {
            Ctx.SendError(SpawnCapture.ErrorCode, TEXT("Transient spawn failed: ") + SpawnCapture.Message, SpawnCapture.Result);
            return true;
        }
        // By the path the spawn reports, so the actor is found (and destroyed) in whichever world it landed.
        FString ComponentPath;
        if (SpawnCapture.Result.IsValid() && SpawnCapture.Result->TryGetStringField(TEXT("componentPath"), ComponentPath))
        {
            if (UNiagaraComponent* Spawned = FindObject<UNiagaraComponent>(nullptr, *ComponentPath))
            {
                Target.Component = Spawned;
                Target.Actor = Spawned->GetOwner();
                SpawnedActor = Target.Actor;
            }
        }
    }
    if (!Target.Component.IsValid())
    {
        FString Code;
        FString Message;
        if (!ResolveEffectTarget(SystemName, bAllowPie, Target, Code, Message))
        {
            Ctx.SendError(Code, Message);
            return true;
        }
    }
    AActor* TargetActor = Target.Actor.Get();
    UNiagaraComponent* TargetComponent = Target.Component.Get();
    const FVector StartLocation = TargetActor ? TargetActor->GetActorLocation() : FVector::ZeroVector;
    ON_SCOPE_EXIT
    {
        if (AActor* Actor = Target.Actor.Get())
        {
            if (!SpawnedActor.IsValid() && !StepOptions.Velocity.IsZero())
            {
                Actor->SetActorLocation(StartLocation);
            }
        }
        if (AActor* Actor = SpawnedActor.Get())
        {
            if (UWorld* World = Actor->GetWorld())
            {
                if (World->IsPlayInEditor())
                {
                    World->DestroyActor(Actor);
                }
                else
                {
                    World->EditorDestroyActor(Actor, /*bShouldModifyLevel=*/false);
                }
            }
            if (LevelPackage && !bLevelWasDirty)
            {
                LevelPackage->SetDirtyFlag(false);
            }
        }
    };

    // ---- scoped Niagara quality for this system (before the first reset, which re-instances it) ----
    PinWrightEffectContactSheet::FNiagaraQualityScope QualityScope;
    TSharedPtr<FJsonObject> QualityReport;
    if (RequestedQuality != INDEX_NONE)
    {
        UNiagaraSystem* System = TargetComponent ? TargetComponent->GetAsset() : nullptr;
        if (!System)
        {
            Ctx.SendError(ErrorCodes::ERR_SYSTEM_NOT_FOUND, TEXT("effectsQuality: the target component has no Niagara system"));
            return true;
        }
        QualityReport = MakeShared<FJsonObject>();
        QualityReport->SetNumberField(TEXT("requested"), RequestedQuality);
        QualityReport->SetNumberField(TEXT("globalNiagaraQualityLevel"), PinWrightEffectSheetArgs::ReadNiagaraQualityLevel());
        QualityScope.Apply(*System, RequestedQuality);
        QualityReport->SetNumberField(TEXT("platformSetsPinned"), QualityScope.Saved.Num());
        // Measured after the pin: what each emitter's platform set now answers.
        TSharedPtr<FJsonObject> Allowed = MakeShared<FJsonObject>();
        for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
        {
            if (const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData())
            {
                Allowed->SetBoolField(Handle.GetName().ToString(), Data->IsAllowedByScalability());
            }
        }
        QualityReport->SetObjectField(TEXT("emittersAllowed"), Allowed);
    }

    // ---- user parameters, through effect.set_niagara_parameter ----
    if (const TArray<TSharedPtr<FJsonValue>>* Params = Ctx.GetArray(TEXT("parameters")))
    {
        for (int32 i = 0; i < Params->Num(); ++i)
        {
            const TSharedPtr<FJsonObject> Param = (*Params)[i].IsValid() ? (*Params)[i]->AsObject() : nullptr;
            if (!Param.IsValid())
            {
                return Refuse(FString::Printf(TEXT("parameters[%d] must be {name, type, value}"), i));
            }
            TSharedPtr<FJsonObject> SetPayload = MakeShared<FJsonObject>();
            SetPayload->SetStringField(TEXT("systemName"), SystemName);
            SetPayload->SetBoolField(TEXT("allowPieWorld"), bAllowPie);
            SetPayload->SetStringField(TEXT("parameterName"), Param->GetStringField(TEXT("name")));
            SetPayload->SetStringField(TEXT("parameterType"),
                Param->HasField(TEXT("type")) ? Param->GetStringField(TEXT("type")) : FString(TEXT("Float")));
            if (const TSharedPtr<FJsonValue> Value = Param->TryGetField(TEXT("value")))
            {
                SetPayload->SetField(TEXT("value"), Value);
            }
            FResponseCapture SetCapture;
            FHandlerContext SetCtx = FHandlerContext::MakeContextWithCapture(
                Ctx.GetRequestId(), TEXT("effect.set_niagara_parameter"), SetPayload, Ctx.GetSubsystem(), &SetCapture);
            EffectHandlerSetNiagaraParameter(SetCtx);
            if (!SetCapture.bSuccess)
            {
                Ctx.SendError(SetCapture.ErrorCode, FString::Printf(TEXT("parameters[%d]: %s"), i, *SetCapture.Message), SetCapture.Result);
                return true;
            }
        }
    }

    // ---- fitBounds: one uncaptured run through every tile age, bounds relative to the emitter ----
    const double DeltaTime = Ctx.GetNumber(TEXT("deltaTime"), 1.0 / 60.0);
    const FRotator OrbitRotation(OrbitPitch, OrbitYaw, 0.0);
    // Per tile: focus relative to the emitter and camera distance. Union mode shares one of each.
    TArray<FVector> TileFocus;
    TArray<double> TileDistance;
    TileFocus.Init(TargetOffset, Times.Num());
    TileDistance.Init(OrbitDistance, Times.Num());
    TSharedPtr<FJsonObject> FitReport;
    if (bFitBounds)
    {
        if (!TargetComponent || DeltaTime < PinWrightEffectStepAndCaptureLimits::MinActualStepDeltaSeconds)
        {
            return Refuse(TEXT("fitBounds needs a live Niagara component and deltaTime >= 0.0001"));
        }
        FString Code;
        FString Message;
        TArray<FBox> Relative;
        FBox Union(ForceInit);
        FBox WorldUnion(ForceInit);
        double Age = 0.0;
        PinWrightEffectRuntime::Activate(Target, /*bReset=*/true, Code, Message);
        for (const double T : Times)
        {
            const int32 Steps = FMath::Max(0, FMath::RoundToInt((T - Age) / DeltaTime));
            for (int32 Step = 0; Step < Steps; ++Step)
            {
                if (TargetActor && !StepOptions.Velocity.IsZero())
                {
                    TargetActor->SetActorLocation(TargetActor->GetActorLocation() + StepOptions.Velocity * DeltaTime);
                }
                PinWrightEffectRuntime::FAdvanceResult Ignored;
                PinWrightEffectRuntime::Advance(Target, 1, static_cast<float>(DeltaTime), Ignored, Code, Message);
            }
            Age += Steps * DeltaTime;
            const FBox Box = ReadBounds(*TargetComponent);
            Relative.Add(Box.IsValid && TargetActor ? Box.ShiftBy(-TargetActor->GetActorLocation()) : FBox(ForceInit));
            Union += Relative.Last();
            WorldUnion += Box;
        }
        if (TargetActor)
        {
            TargetActor->SetActorLocation(StartLocation);
        }
        // Keep a 10 cm floor so a single-point burst still frames at a sane distance.
        const auto Pad = [](FBox Box) { return Box.ExpandBy(FVector(FMath::Max(0.0, 5.0 - Box.GetExtent().GetMin()))); };
        if (!Union.IsValid)
        {
            Ctx.SendError(ErrorCodes::ERR_BOUNDS_EMPTY,
                TEXT("fitBounds measured no bounds over the tile ages (nothing spawned, or bounds not computed); pass orbit.distance instead"));
            return true;
        }
        TArray<TSharedPtr<FJsonValue>> PerTile;
        for (int32 i = 0; i < Times.Num(); ++i)
        {
            // union: one fixed camera over everything the effect covers in world space, so tiles
            // are directly comparable and a moving emitter crosses the frame. tile: each tile
            // fitted to its own box, following the emitter.
            const FBox Box = Pad(bFitPerTile && Relative[i].IsValid ? Relative[i] : WorldUnion);
            const FVector EmitterAt = StartLocation + StepOptions.Velocity * Times[i];
            TileFocus[i] = TargetOffset + (bFitPerTile ? Box.GetCenter() : Box.GetCenter() - EmitterAt);
            TileDistance[i] = FitDistanceForBox(Box, OrbitRotation, Fov, TileW, TileH, Fill);
            PerTile.Add(MakeShared<FJsonValueNumber>(TileDistance[i]));
        }
        FitReport = MakeShared<FJsonObject>();
        FitReport->SetStringField(TEXT("mode"), bFitPerTile ? TEXT("tile") : TEXT("union"));
        FitReport->SetObjectField(TEXT("relativeMin"), PinWrightImage::MakeVectorObject(Union.Min));
        FitReport->SetObjectField(TEXT("relativeMax"), PinWrightImage::MakeVectorObject(Union.Max));
        FitReport->SetObjectField(TEXT("worldMin"), PinWrightImage::MakeVectorObject(WorldUnion.Min));
        FitReport->SetObjectField(TEXT("worldMax"), PinWrightImage::MakeVectorObject(WorldUnion.Max));
        FitReport->SetNumberField(TEXT("fill"), Fill);
        FitReport->SetArrayField(TEXT("distances"), PerTile);
    }

    // ---- tile payload shared by every tile ----
    TSharedPtr<FJsonObject> TileTemplate = MakeShared<FJsonObject>();
    for (const TPair<FString, TSharedPtr<FJsonValue>> Field : Payload->Values)
    {
        static const TSet<FString> SheetOnly = {TEXT("systemName"), TEXT("actorName"), TEXT("systemPath"),
            TEXT("spawnLocation"), TEXT("times"), TEXT("duration"), TEXT("labels"), TEXT("columns"),
            TEXT("filename"), TEXT("expectWorld"), TEXT("grid"), TEXT("timeRange"), TEXT("sheetWidth"),
            TEXT("sheetHeight"), TEXT("timeline"), TEXT("warmup"), TEXT("orbit"), TEXT("velocity"),
            TEXT("effectsQuality"), TEXT("parameters"), TEXT("reference"), TEXT("referenceLabel"), TEXT("drawBounds")};
        if (!SheetOnly.Contains(Field.Key))
        {
            TileTemplate->SetField(Field.Key, Field.Value);
        }
    }
    // Sheets review the effect, not the editor: the actor icon and its arrow sit on the emitter.
    if (!Payload->HasField(TEXT("hideEditorSprites")))
    {
        TileTemplate->SetBoolField(TEXT("hideEditorSprites"), true);
    }
    // Same reason for the grid, axis gizmo and other editor overlays: an effect sheet is a game view.
    if (!Payload->HasField(TEXT("cleanRender")))
    {
        TileTemplate->SetBoolField(TEXT("cleanRender"), true);
    }
    TileTemplate->SetStringField(TEXT("systemName"), SystemName);
    TileTemplate->SetNumberField(TEXT("width"), TileW);
    TileTemplate->SetNumberField(TEXT("height"), TileH);

    // Camera of tile i: the orbit around where the emitter is at that age, else what was passed.
    const auto TileCamera = [&](const double T, FVector& OutLocation, FRotator& OutRotation) -> bool
    {
        if (Orbit.IsValid())
        {
            const int32 Index = FMath::Max(0, Times.IndexOfByKey(T));
            OrbitCamera(StartLocation + StepOptions.Velocity * T + TileFocus[Index], TileDistance[Index], OrbitYaw, OrbitPitch,
                OutLocation, OutRotation);
            return true;
        }
        const TSharedPtr<FJsonObject> RotObj = Ctx.GetObject(TEXT("rotation"));
        FString Error;
        if (!Payload->HasField(TEXT("location")) || !RotObj.IsValid() ||
            !PinWrightImage::ParseWorldPointField(Payload, TEXT("location"), OutLocation, Error))
        {
            return false;
        }
        double P = 0, Y = 0, R = 0;
        RotObj->TryGetNumberField(TEXT("pitch"), P);
        RotObj->TryGetNumberField(TEXT("yaw"), Y);
        RotObj->TryGetNumberField(TEXT("roll"), R);
        OutRotation = FRotator(P, Y, R);
        return true;
    };

    // Runs one step_and_capture; Continue = carry on the current run from PrevAge.
    const auto RunTile = [&](const int32 Index, const double T, const double PrevAge, const bool bContinue,
        const FString& FileName, FResponseCapture& OutCapture)
    {
        TSharedPtr<FJsonObject> TilePayload = MakeShared<FJsonObject>();
        TilePayload->Values = TileTemplate->Values;
        TilePayload->SetBoolField(TEXT("reset"), !bContinue);
        TilePayload->SetNumberField(TEXT("seconds"), bContinue ? T - PrevAge : T);
        TilePayload->SetStringField(TEXT("filename"), FileName);
        FVector CamLocation;
        FRotator CamRotation;
        if (Orbit.IsValid() && TileCamera(T, CamLocation, CamRotation))
        {
            TilePayload->SetObjectField(TEXT("location"), PinWrightImage::MakeVectorObject(CamLocation));
            TSharedPtr<FJsonObject> Rot = MakeShared<FJsonObject>();
            Rot->SetNumberField(TEXT("pitch"), CamRotation.Pitch);
            Rot->SetNumberField(TEXT("yaw"), CamRotation.Yaw);
            Rot->SetNumberField(TEXT("roll"), 0.0);
            TilePayload->SetObjectField(TEXT("rotation"), Rot);
        }
        FEffectStepOptions Options = StepOptions;
        Options.bContinue = bContinue;
        // A continuing run must not snap the emitter back between tiles; the sheet restores it.
        Options.bRestoreLocation = false;
        if (!bContinue && TargetActor)
        {
            TargetActor->SetActorLocation(StartLocation);
        }
        FHandlerContext TileCtx = FHandlerContext::MakeContextWithCapture(
            Ctx.GetRequestId(), TEXT("effect.step_and_capture"), TilePayload, Ctx.GetSubsystem(), &OutCapture);
        EffectHandlerStepAndCaptureWith(TileCtx, Options);
        (void)Index;
    };

    // ---- warm-up: first-use GPU work makes the first capture of a run unreliable ----
    TSharedPtr<FJsonObject> WarmupReport;
    if (Ctx.GetBool(TEXT("warmup"), true))
    {
        FResponseCapture WarmCapture;
        RunTile(-1, Times[0], 0.0, false, BaseName + TEXT("_warmup.png"), WarmCapture);
        WarmupReport = MakeShared<FJsonObject>();
        WarmupReport->SetBoolField(TEXT("captured"), WarmCapture.bSuccess);
        if (WarmCapture.bSuccess && WarmCapture.Result.IsValid())
        {
            const FString WarmPath = FPaths::ConvertRelativePathToFull(WarmCapture.Result->GetStringField(TEXT("path")));
            WarmupReport->SetBoolField(TEXT("discarded"), IFileManager::Get().Delete(*WarmPath, false, true, true));
        }
        else
        {
            WarmupReport->SetStringField(TEXT("error"), WarmCapture.ErrorCode + TEXT(": ") + WarmCapture.Message);
        }
    }

    // ---- tiles ----
    // single: freeze the world between tiles so nothing ages the run outside the advances.
    FScopedWorldTimeDilation SheetTimeGuard(TargetActor ? TargetActor->GetWorld() : nullptr);
    const bool bDrawBounds = Ctx.GetBool(TEXT("drawBounds"), false);
    const bool bPerspective = !Ctx.GetString(TEXT("projectionMode"), TEXT("perspective")).Equals(TEXT("orthographic"), ESearchCase::IgnoreCase);
    TArray<PinWrightImage::FBitmap> Bitmaps;
    TArray<TSharedPtr<FJsonValue>> TileRows;
    FString SheetDir;
    double PrevAge = 0.0;
    int32 OverlaysDrawn = 0;
    for (int32 i = 0; i < Times.Num(); ++i)
    {
        const bool bContinue = bSingle && i > 0;
        FResponseCapture TileCapture;
        RunTile(i, Times[i], PrevAge, bContinue, FString::Printf(TEXT("%s_t%d.png"), *BaseName, i), TileCapture);
        PrevAge = Times[i];
        if (bSingle && i == 0)
        {
            SheetTimeGuard.Freeze();
        }
        if (!TileCapture.bSuccess || !TileCapture.Result.IsValid())
        {
            TSharedPtr<FJsonObject> Details = TileCapture.Result.IsValid() ? TileCapture.Result : MakeShared<FJsonObject>();
            Details->SetNumberField(TEXT("failedTile"), i);
            Details->SetNumberField(TEXT("failedSeconds"), Times[i]);
            Details->SetArrayField(TEXT("tiles"), TileRows);
            Ctx.SendError(TileCapture.ErrorCode.IsEmpty() ? FString(ErrorCodes::ERR_CAPTURE_FAILED) : TileCapture.ErrorCode,
                FString::Printf(TEXT("Tile %d (%.3f s) failed: %s"), i, Times[i], *TileCapture.Message), Details);
            return true;
        }
        const FString TilePath = FPaths::ConvertRelativePathToFull(TileCapture.Result->GetStringField(TEXT("path")));
        PinWrightImage::FBitmap& Bitmap = Bitmaps.AddDefaulted_GetRef();
        FString Code;
        FString Message;
        if (!PinWrightImage::LoadBitmap(TilePath, Bitmap, Code, Message))
        {
            Ctx.SendError(Code, FString::Printf(TEXT("Tile %d written but unreadable: %s"), i, *Message));
            return true;
        }
        SheetDir = FPaths::GetPath(TilePath);
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        Row->SetNumberField(TEXT("index"), i);
        Row->SetStringField(TEXT("label"), Labels[i]);
        Row->SetNumberField(TEXT("seconds"), Times[i]);
        Row->SetStringField(TEXT("path"), TilePath);
        const TSharedPtr<FJsonObject>* Effect = nullptr;
        if (TileCapture.Result->TryGetObjectField(TEXT("effect"), Effect) && Effect)
        {
            Row->SetObjectField(TEXT("effect"), *Effect);
        }
        const TSharedPtr<FJsonObject>* Stats = nullptr;
        if (TileCapture.Result->TryGetObjectField(TEXT("imageStats"), Stats) && Stats)
        {
            Row->SetObjectField(TEXT("imageStats"), *Stats);
        }
        FVector CamLocation;
        FRotator CamRotation;
        if (TileCamera(Times[i], CamLocation, CamRotation))
        {
            TSharedPtr<FJsonObject> Camera = MakeShared<FJsonObject>();
            Camera->SetObjectField(TEXT("location"), PinWrightImage::MakeVectorObject(CamLocation));
            Camera->SetObjectField(TEXT("rotation"), PinWrightImage::MakeVectorObject(FVector(CamRotation.Pitch, CamRotation.Yaw, CamRotation.Roll)));
            Row->SetObjectField(TEXT("camera"), Camera);
            // Where the effect landed in the frame, so framing is checked by number, not by eye.
            FBox2D Rect;
            if (bPerspective && TargetComponent && ProjectBox(ReadBounds(*TargetComponent), CamLocation, CamRotation, Fov, TileW, TileH, Rect))
            {
                TSharedPtr<FJsonObject> OnScreen = MakeShared<FJsonObject>();
                OnScreen->SetNumberField(TEXT("minX"), Rect.Min.X);
                OnScreen->SetNumberField(TEXT("minY"), Rect.Min.Y);
                OnScreen->SetNumberField(TEXT("maxX"), Rect.Max.X);
                OnScreen->SetNumberField(TEXT("maxY"), Rect.Max.Y);
                OnScreen->SetNumberField(TEXT("widthFraction"), (Rect.Max.X - Rect.Min.X) / TileW);
                OnScreen->SetNumberField(TEXT("heightFraction"), (Rect.Max.Y - Rect.Min.Y) / TileH);
                Row->SetObjectField(TEXT("boundsOnScreen"), OnScreen);
            }
            if (bDrawBounds && bPerspective && TargetComponent && TargetActor)
            {
                OverlaysDrawn += DrawBoundsOverlay(Bitmap, ReadBounds(*TargetComponent), TargetActor->GetActorLocation(),
                    CamLocation, CamRotation, Fov) > 0 ? 1 : 0;
            }
        }
        TileRows.Add(MakeShared<FJsonValueObject>(Row));
    }
    SheetTimeGuard.Restore();

    // ---- reference tile ----
    TSharedPtr<FJsonObject> ReferenceReport;
    if (!ReferencePath.IsEmpty())
    {
        PinWrightImage::FBitmap Source;
        PinWrightImage::FBitmap Fitted;
        FString Code;
        FString Message;
        const FString Resolved = PinWrightImage::ResolveInputPath(ReferencePath);
        if (!PinWrightImage::LoadBitmap(Resolved, Source, Code, Message))
        {
            Ctx.SendError(Code, TEXT("reference: ") + Message);
            return true;
        }
        FString Error;
        const FString RefOut = SheetDir / (BaseName + TEXT("_ref.png"));
        if (!ResizeFit(Source, Bitmaps[0].Width, Bitmaps[0].Height, Fitted, Error) ||
            !PinWrightImage::SaveBitmapPng(RefOut, Fitted, Code, Message))
        {
            Ctx.SendError(ErrorCodes::ERR_WRITE_FAILED, TEXT("reference: ") + Error + Message);
            return true;
        }
        ReferenceReport = MakeShared<FJsonObject>();
        ReferenceReport->SetStringField(TEXT("source"), Resolved);
        ReferenceReport->SetNumberField(TEXT("sourceWidth"), Source.Width);
        ReferenceReport->SetNumberField(TEXT("sourceHeight"), Source.Height);
        ReferenceReport->SetStringField(TEXT("path"), RefOut);
        Bitmaps.Insert(MoveTemp(Fitted), 0);
        Labels.Insert(Ctx.GetString(TEXT("referenceLabel"), TEXT("REF")), 0);
    }

    PinWrightImage::FBitmap Sheet;
    FString ComposeError;
    if (!ComposeSheet(Bitmaps, Labels, Columns, Sheet, ComposeError, SheetSize))
    {
        Ctx.SendError(ErrorCodes::ERR_CAPTURE_FAILED, TEXT("Contact sheet compose failed: ") + ComposeError);
        return true;
    }
    const FString SheetPath = SheetDir / (BaseName + TEXT("_sheet.png"));
    FString Code;
    FString Message;
    if (!PinWrightImage::SaveBitmapPng(SheetPath, Sheet, Code, Message))
    {
        Ctx.SendError(Code, Message);
        return true;
    }

    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
    Result->SetStringField(TEXT("path"), SheetPath);
    Result->SetNumberField(TEXT("width"), Sheet.Width);
    Result->SetNumberField(TEXT("height"), Sheet.Height);
    Result->SetNumberField(TEXT("tileWidth"), TileW);
    Result->SetNumberField(TEXT("tileHeight"), TileH);
    Result->SetNumberField(TEXT("columns"), FMath::Clamp(Columns, 1, Bitmaps.Num()));
    Result->SetNumberField(TEXT("rows"), FMath::DivideAndRoundUp(Bitmaps.Num(), FMath::Clamp(Columns, 1, Bitmaps.Num())));
    Result->SetStringField(TEXT("timeline"), Timeline);
    Result->SetStringField(TEXT("systemName"), SystemName);
    Result->SetBoolField(TEXT("transientSpawn"), !SystemPath.IsEmpty());
    if (!SystemPath.IsEmpty())
    {
        Result->SetStringField(TEXT("systemPath"), SystemPath);
    }
    if (WarmupReport.IsValid())
    {
        Result->SetObjectField(TEXT("warmup"), WarmupReport);
    }
    if (FitReport.IsValid())
    {
        Result->SetObjectField(TEXT("fitBounds"), FitReport);
    }
    if (QualityReport.IsValid())
    {
        Result->SetObjectField(TEXT("effectsQuality"), QualityReport);
    }
    if (ReferenceReport.IsValid())
    {
        Result->SetObjectField(TEXT("reference"), ReferenceReport);
    }
    if (bDrawBounds)
    {
        Result->SetNumberField(TEXT("boundsOverlays"), OverlaysDrawn);
        if (!bPerspective)
        {
            Result->SetStringField(TEXT("boundsOverlayWarning"), TEXT("bounds overlay is drawn for perspective tiles only"));
        }
        else if (!Orbit.IsValid() && !(Payload->HasField(TEXT("location")) && Payload->HasField(TEXT("rotation"))))
        {
            Result->SetStringField(TEXT("boundsOverlayWarning"), TEXT("no overlay: pass orbit or location + rotation so the camera is known"));
        }
    }
    Result->SetArrayField(TEXT("tiles"), TileRows);
    Ctx.SendSuccess(Result);
    return true;
}
