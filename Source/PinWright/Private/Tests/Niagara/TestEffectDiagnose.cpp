// Copyright (c) 2026 Alexander Penkin. MIT License.

// effect.diagnose: argument refusals happen before any target is resolved or spawned, a missing
// placed actor is an RPC error, and a transient systemPath run returns the measured report shape and
// leaves no actor and no dirtied level behind.

#include "Misc/AutomationTest.h"

#include "Dispatch/SafePoint.h"
#include "Handlers/ErrorCodes.h"
#include "Tests/Assets/NiagaraEditTestUtils.h"
#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"
#include "Tests/TestWorldUtils.h"
#include "Utils/RenderingAvailability.h"

#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "NiagaraActor.h"
#include "UObject/Package.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace PinWrightEffectDiagnoseTest
{
    const TCHAR* const Method = TEXT("effect.diagnose");

    int32 CountNiagaraActors(UWorld& World)
    {
        int32 Count = 0;
        for (TActorIterator<ANiagaraActor> It(&World); It; ++It)
        {
            ++Count;
        }
        return Count;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEffectDiagnoseContractTest,
    "PinWright.effect.diagnose.ContractAndRefusals",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FEffectDiagnoseContractTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightEffectDiagnoseTest;

    TestTrue(TEXT("effect.diagnose is registered"), IsHandlerRegistered(Method));
    TestTrue(TEXT("the manual-tick + render-flush verb is tick-unsafe"), PinWrightSafePoint::IsTickUnsafeMethod(Method));
    for (const TCHAR* Param : {TEXT("systemName"), TEXT("systemPath"), TEXT("spawnLocation"), TEXT("seconds"), TEXT("deltaTime")})
    {
        TestNotNull(*FString::Printf(TEXT("%s is declared"), Param), GetRegisteredParamSpec(Method, Param));
    }

    const auto Invoke = [this](const TSharedPtr<FJsonObject>& Payload, FTestResponseCapture& Response)
    {
        TestTrue(TEXT("the registered handler is invoked"), InvokeHandlerWithCapture(Method, Payload, Response));
    };

    if (!PinWrightRendering::IsAvailable())
    {
        // The failure direction this host can measure: the verb refuses instead of reporting.
        FTestResponseCapture Response;
        Invoke(MakeShared<FJsonObject>(), Response);
        TestFalse(TEXT("no renderer is not a success"), Response.bSuccess);
        TestEqual(TEXT("no renderer returns RENDERING_UNAVAILABLE"), Response.ErrorCode, FString(TEXT("RENDERING_UNAVAILABLE")));
        PinWrightTestSkip::SkipAssertions(*this, TEXT("null-rhi"),
            TEXT("argument refusals sit behind the renderer gate; run in mode 'offscreen' or 'visible'"));
        return true;
    }

    const auto ExpectRefusal = [&](const TCHAR* CaseName, const TSharedPtr<FJsonObject>& Payload, const TCHAR* Code)
    {
        FTestResponseCapture Response;
        Invoke(Payload, Response);
        TestFalse(*FString::Printf(TEXT("%s is refused"), CaseName), Response.bSuccess);
        TestEqual(*FString::Printf(TEXT("%s returns %s"), CaseName, Code), Response.ErrorCode, FString(Code));
    };

    ExpectRefusal(TEXT("neither systemName nor systemPath"), MakeShared<FJsonObject>(), ErrorCodes::ERR_INVALID_ARGUMENT);

    TSharedPtr<FJsonObject> Both = MakeShared<FJsonObject>();
    Both->SetStringField(TEXT("systemName"), TEXT("PwDiagnoseNoSuchActor"));
    Both->SetStringField(TEXT("systemPath"), NiagaraEditTestUtils::FixtureSystemAssetPath);
    ExpectRefusal(TEXT("both systemName and systemPath"), Both, ErrorCodes::ERR_INVALID_ARGUMENT);

    // Every time refusal names a label that does not exist, so a time check that ran AFTER target
    // resolution would surface SYSTEM_NOT_FOUND instead of INVALID_PARAMS.
    const auto MakeTimed = [](const TCHAR* Field, double Value)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("systemName"), TEXT("PwDiagnoseNoSuchActor"));
        Payload->SetNumberField(Field, Value);
        return Payload;
    };
    ExpectRefusal(TEXT("negative seconds"), MakeTimed(TEXT("seconds"), -0.5), ErrorCodes::ERR_INVALID_PARAMS);
    ExpectRefusal(TEXT("seconds above 60"), MakeTimed(TEXT("seconds"), 60.5), ErrorCodes::ERR_INVALID_PARAMS);
    ExpectRefusal(TEXT("non-finite seconds"), MakeTimed(TEXT("seconds"), std::numeric_limits<double>::infinity()), ErrorCodes::ERR_INVALID_PARAMS);
    ExpectRefusal(TEXT("sub-minimum deltaTime"), MakeTimed(TEXT("deltaTime"), 0.00001), ErrorCodes::ERR_INVALID_PARAMS);

    TSharedPtr<FJsonObject> SecondsAsString = MakeShared<FJsonObject>();
    SecondsAsString->SetStringField(TEXT("systemName"), TEXT("PwDiagnoseNoSuchActor"));
    SecondsAsString->SetStringField(TEXT("seconds"), TEXT("soon"));
    ExpectRefusal(TEXT("non-numeric seconds"), SecondsAsString, ErrorCodes::ERR_INVALID_PARAMS);

    ExpectRefusal(TEXT("an unknown placed label"), MakeTimed(TEXT("seconds"), 0.0), ErrorCodes::ERR_SYSTEM_NOT_FOUND);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEffectDiagnoseTransientRunTest,
    "PinWright.effect.diagnose.TransientSpawnReportShapeAndCleanup",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FEffectDiagnoseTransientRunTest::RunTest(const FString& Parameters)
{
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this)) { return true; }
    using namespace PinWrightEffectDiagnoseTest;

    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!World)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-editor-world"),
            TEXT("No editor world is open; effect.diagnose was not asserted"));
        return true;
    }

    FScopedEditorWorldActorGuard ActorGuard;
    UPackage* LevelPackage = World->GetOutermost();
    const bool bLevelWasDirty = LevelPackage && LevelPackage->IsDirty();
    const int32 ActorsBefore = CountNiagaraActors(*World);

    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("systemPath"), NiagaraEditTestUtils::FixtureSystemAssetPath);
    Payload->SetNumberField(TEXT("seconds"), 0.1);
    FTestResponseCapture Response;
    TestTrue(TEXT("effect.diagnose is invoked"), InvokeHandlerWithCapture(Method, Payload, Response));

    TestEqual(TEXT("the transient actor is destroyed"), CountNiagaraActors(*World), ActorsBefore);
    if (LevelPackage)
    {
        TestEqual(TEXT("the level dirty flag is as it was"), LevelPackage->IsDirty(), bLevelWasDirty);
    }
    if (!TestTrue(FString::Printf(TEXT("a stock system diagnoses successfully (%s: %s)"), *Response.ErrorCode, *Response.Message),
            Response.bSuccess && Response.Result.IsValid()))
    {
        return false;
    }
    const TSharedPtr<FJsonObject>& Result = Response.Result;
    bool bTransient = false;
    TestTrue(TEXT("transientSpawn is reported true"), Result->TryGetBoolField(TEXT("transientSpawn"), bTransient) && bTransient);

    const TSharedPtr<FJsonObject>* Simulation = nullptr;
    double Steps = 0.0;
    TestTrue(TEXT("the simulation block reports the steps it ran"),
        Result->TryGetObjectField(TEXT("simulation"), Simulation) && Simulation &&
        (*Simulation)->TryGetNumberField(TEXT("steps"), Steps) && Steps >= 1.0);

    const TSharedPtr<FJsonObject>* Component = nullptr;
    bool bRegistered = false;
    TestTrue(TEXT("the component block reports registration"),
        Result->TryGetObjectField(TEXT("component"), Component) && Component &&
        (*Component)->TryGetBoolField(TEXT("registered"), bRegistered) && bRegistered);

    for (const TCHAR* Block : {TEXT("scalability"), TEXT("bounds"), TEXT("unmeasured")})
    {
        TestTrue(*FString::Printf(TEXT("%s block is present"), Block), Result->HasTypedField<EJson::Object>(Block));
    }
    TestTrue(TEXT("findings is an array"), Result->HasTypedField<EJson::Array>(TEXT("findings")));

    const TArray<TSharedPtr<FJsonValue>>* Emitters = nullptr;
    if (!TestTrue(TEXT("emitters is a non-empty array"),
            Result->TryGetArrayField(TEXT("emitters"), Emitters) && Emitters && Emitters->Num() > 0))
    {
        return false;
    }
    for (const TSharedPtr<FJsonValue>& Value : *Emitters)
    {
        const TSharedPtr<FJsonObject> Emitter = Value.IsValid() ? Value->AsObject() : nullptr;
        if (!TestTrue(TEXT("each emitter row is an object"), Emitter.IsValid()))
        {
            continue;
        }
        const FString Name = Emitter->GetStringField(TEXT("name"));
        TestTrue(*FString::Printf(TEXT("%s reports a particle count"), *Name), Emitter->HasTypedField<EJson::Number>(TEXT("particleCount")));
        TestTrue(*FString::Printf(TEXT("%s says whether the count is exact"), *Name), Emitter->HasTypedField<EJson::Boolean>(TEXT("countExact")));
        TestTrue(*FString::Printf(TEXT("%s lists renderers"), *Name), Emitter->HasTypedField<EJson::Array>(TEXT("renderers")));
    }
    return true;
}

#endif
