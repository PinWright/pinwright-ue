// Copyright (c) 2026 Alexander Penkin. MIT License.

// TestFoliagePaintTypeScale.cpp - regression coverage for
// B-foliage-paint-hardcodes-scale-and-zoffset.
//
// foliage.paint used to write DrawScale3D = 1 and ZOffset = 0 for every instance, so a type built
// with foliage.add_type {minScale: 0.5, maxScale: 1.5} painted a bed of identical plants and a
// type ZOffset range did nothing. The fix draws both the way FPotentialInstance::PlaceInstance
// does (GetRandomScale, ZOffset.Interpolate) and applies the offset along the instance's own up
// axis after placement - on the literal branch after the requested point, on the projecting
// branch after the seat. Before the fix every scale reads 1 (no spread), every ZOffset 0 (outside
// the fixture's range), and the response has no `scale` / `zOffset` blocks.
//
// Fixtures follow TestFoliagePaintTypeRotation.cpp: a type built through the real
// foliage.add_type verb under a GUID-suffixed name, a floor spawned through actor.spawn in an
// isolated far column, type-scoped teardown, requests through the production dispatcher.
#include "Misc/AutomationTest.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Dispatch/RpcDispatcher.h"
#include "Tests/Infra/DispatcherTestHelpers.h"
#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"
#include "Utils/ActorUtils.h"

#include "Editor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FoliageType.h"
#include "GameFramework/Actor.h"
#include "InstancedFoliage.h"
#include "InstancedFoliageActor.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"

// Named (not anonymous) namespace: Unity builds merge test translation units.
namespace FoliagePaintScaleTestHelpers
{
    constexpr const TCHAR* ScaleCubeMeshPath = TEXT("/Engine/BasicShapes/Cube.Cube");
    constexpr double ScaleCubeHalf = 50.0;

    // An isolated column, away from the other foliage / ground tests' columns.
    constexpr double ScaleColX = 426300.0;
    constexpr double ScaleColY = 318700.0;
    constexpr double ScaleFloorTopZ = 20000.0;
    constexpr double ScaleRequestZ = ScaleFloorTopZ + 800.0;

    constexpr float ScaleMin = 0.5f;
    constexpr float ScaleMax = 1.5f;
    constexpr float ZOffsetMin = 20.0f;
    constexpr float ZOffsetMax = 40.0f;

    constexpr int32 LiteralSamples = 12;
    constexpr int32 ProjectedSamples = 4;
    // Twelve uniform draws over [0.5, 1.5] all landing inside a 0.1 band is ~1e-10.
    constexpr double MinScaleSpread = 0.1;
    constexpr double PosTolerance = 1.0;

    inline FString ScaleUniqueName(const TCHAR* Prefix)
    {
        return FString::Printf(TEXT("PWFoliageScale_%s_%s"), Prefix,
            *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    }

    inline FString ScaleObjectPathFor(const FString& Name)
    {
        return FString::Printf(TEXT("/Game/Foliage/%s.%s"), *Name, *Name);
    }

    inline TSharedPtr<FJsonObject> ScaleVec3(double X, double Y, double Z)
    {
        TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
        Obj->SetNumberField(TEXT("x"), X);
        Obj->SetNumberField(TEXT("y"), Y);
        Obj->SetNumberField(TEXT("z"), Z);
        return Obj;
    }

    inline TArray<TSharedPtr<FJsonValue>> ScaleLocations(int32 Count)
    {
        TArray<TSharedPtr<FJsonValue>> Locations;
        for (int32 Index = 0; Index < Count; ++Index)
        {
            Locations.Add(MakeShared<FJsonValueObject>(ScaleVec3(
                ScaleColX - 120.0 + 60.0 * (Index % 5), ScaleColY - 120.0 + 60.0 * (Index / 5),
                ScaleRequestZ)));
        }
        return Locations;
    }

    inline void ScaleFlushPhysics(UWorld* World)
    {
        if (!World || World->bInTick)
        {
            return;
        }
        for (int32 Iteration = 0; Iteration < 2; ++Iteration)
        {
            World->Tick(LEVELTICK_All, 1.0f / 60.0f);
        }
    }

    inline TArray<FFoliageInstance> ScaleGatherInstances(UWorld* World, const UFoliageType* Type)
    {
        TArray<FFoliageInstance> Out;
        for (TActorIterator<AInstancedFoliageActor> It(World); It; ++It)
        {
            if (const FFoliageInfo* Info = It->FindInfo(Type))
            {
                Out.Append(Info->Instances);
            }
        }
        return Out;
    }

    inline bool ScalePaint(FAutomationTestBase& Test, FRpcDispatcher& Dispatcher,
        DispatcherTestHelpers::FSinkPtr& Sink, const FString& TypeName, int32 Count,
        bool bWithSurface, TSharedPtr<FJsonObject>& OutResult)
    {
        TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
        Params->SetStringField(TEXT("foliageTypePath"), ScaleObjectPathFor(TypeName));
        Params->SetArrayField(TEXT("locations"), ScaleLocations(Count));
        if (bWithSurface)
        {
            TSharedPtr<FJsonObject> Surface = MakeShared<FJsonObject>();
            Surface->SetStringField(TEXT("preset"), TEXT("any_solid"));
            Params->SetObjectField(TEXT("surface"), Surface);
        }
        bool bSuccess = false;
        FString ErrorCode;
        DispatcherTestHelpers::Dispatch(Dispatcher, Sink, TEXT("foliage.paint"),
            TEXT("req-foliage-paint-scale"), Params, bSuccess, OutResult, ErrorCode);
        Test.TestTrue(*FString::Printf(TEXT("foliage.paint (surface=%d) succeeds (error=%s)"),
            bWithSurface ? 1 : 0, *ErrorCode), bSuccess);
        return bSuccess && OutResult.IsValid();
    }

    inline void ScaleExpectInterval(FAutomationTestBase& Test, const TSharedPtr<FJsonObject>& Block,
        const TCHAR* Key, double Min, double Max)
    {
        const TSharedPtr<FJsonObject>* Interval = nullptr;
        if (!Test.TestTrue(*FString::Printf(TEXT("response echoes the type's %s range"), Key),
                Block.IsValid() && Block->TryGetObjectField(Key, Interval) && Interval))
        {
            return;
        }
        Test.TestEqual(*FString::Printf(TEXT("%s.min"), Key), (*Interval)->GetNumberField(TEXT("min")), Min, 1e-4);
        Test.TestEqual(*FString::Printf(TEXT("%s.max"), Key), (*Interval)->GetNumberField(TEXT("max")), Max, 1e-4);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFoliagePaintAppliesTypeScaleAndZOffsetTest,
    "PinWright.foliage.paint.AppliesTheTypesScaleAndZOffset",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FFoliagePaintAppliesTypeScaleAndZOffsetTest::RunTest(const FString& Parameters)
{
    using namespace FoliagePaintScaleTestHelpers;

    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!World)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no_editor_world"),
            TEXT("GEditor->GetEditorWorldContext().World() returned null; the foliage.paint "
                 "type-scale assertions were stepped over."));
        return true;
    }

    DispatcherTestHelpers::FSinkPtr Sink;
    FRpcDispatcher Dispatcher;
    DispatcherTestHelpers::MakeDispatcher(Sink, Dispatcher);

    const FString TypeName = ScaleUniqueName(TEXT("Type"));
    const FString FloorLabel = ScaleUniqueName(TEXT("Floor"));
    AActor* Floor = nullptr;
    ON_SCOPE_EXIT
    {
        TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
        Params->SetStringField(TEXT("foliageTypePath"), ScaleObjectPathFor(TypeName));
        bool bIgnored = false;
        FString IgnoredCode;
        DispatcherTestHelpers::Dispatch(Dispatcher, Sink, TEXT("foliage.remove"),
            TEXT("req-foliage-scale-cleanup"), Params, bIgnored, IgnoredCode);
        CleanupTestAsset(FString::Printf(TEXT("/Game/Foliage/%s"), *TypeName));
        if (Floor)
        {
            Floor->Destroy();
        }
    };

    // The type: uniform scale 0.5-1.5 through the real verb; flat (no align, fixed yaw, no pitch)
    // so the offset runs straight up and the expected Z is exact arithmetic.
    {
        TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
        Params->SetStringField(TEXT("name"), TypeName);
        Params->SetStringField(TEXT("meshPath"), ScaleCubeMeshPath);
        Params->SetNumberField(TEXT("minScale"), ScaleMin);
        Params->SetNumberField(TEXT("maxScale"), ScaleMax);
        Params->SetBoolField(TEXT("alignToNormal"), false);
        Params->SetBoolField(TEXT("randomYaw"), false);
        bool bSuccess = false;
        FString ErrorCode;
        DispatcherTestHelpers::Dispatch(Dispatcher, Sink, TEXT("foliage.add_type"),
            TEXT("req-foliage-scale-add-type"), Params, bSuccess, ErrorCode);
        if (!TestTrue(*FString::Printf(TEXT("foliage.add_type created the fixture (error=%s)"), *ErrorCode), bSuccess))
        {
            return true;
        }
    }
    UFoliageType* Type = LoadObject<UFoliageType>(nullptr, *ScaleObjectPathFor(TypeName));
    if (!TestNotNull(TEXT("the foliage type fixture loads back"), Type))
    {
        return true;
    }
    // foliage.add_type has no ZOffset parameter; the range lives on the type either way.
    Type->ZOffset = FFloatInterval(ZOffsetMin, ZOffsetMax);
    Type->RandomPitchAngle = 0.0f;

    // ---- Literal branch: no surface, the offset is applied from the requested point ----
    TSharedPtr<FJsonObject> Result;
    if (!ScalePaint(*this, Dispatcher, Sink, TypeName, LiteralSamples, /*bWithSurface*/ false, Result))
    {
        return true;
    }

    const TSharedPtr<FJsonObject>* ScaleBlock = nullptr;
    if (TestTrue(TEXT("the response carries a scale block"),
            Result->TryGetObjectField(TEXT("scale"), ScaleBlock) && ScaleBlock))
    {
        TestEqual(TEXT("scale.scaling names the type's mode"),
            (*ScaleBlock)->GetStringField(TEXT("scaling")), FString(TEXT("Uniform")));
        ScaleExpectInterval(*this, *ScaleBlock, TEXT("scaleX"), ScaleMin, ScaleMax);
    }
    ScaleExpectInterval(*this, Result, TEXT("zOffset"), ZOffsetMin, ZOffsetMax);

    TArray<FFoliageInstance> Stored = ScaleGatherInstances(World, Type);
    if (!TestEqual(TEXT("one stored instance per literal location"), Stored.Num(), LiteralSamples))
    {
        return true;
    }

    double LowestScale = TNumericLimits<double>::Max();
    double HighestScale = TNumericLimits<double>::Lowest();
    for (int32 Index = 0; Index < Stored.Num(); ++Index)
    {
        const FFoliageInstance& Inst = Stored[Index];
        const double S = Inst.DrawScale3D.X;
        LowestScale = FMath::Min(LowestScale, S);
        HighestScale = FMath::Max(HighestScale, S);
        TestTrue(*FString::Printf(TEXT("literal #%d: scale %.3f is inside the type's range"), Index, S),
            S >= ScaleMin - 1e-4 && S <= ScaleMax + 1e-4);
        TestTrue(*FString::Printf(TEXT("literal #%d: uniform scaling keeps the axes equal"), Index),
            FMath::IsNearlyEqual(Inst.DrawScale3D.Y, Inst.DrawScale3D.X)
                && FMath::IsNearlyEqual(Inst.DrawScale3D.Z, Inst.DrawScale3D.X));
        TestTrue(*FString::Printf(TEXT("literal #%d: zOffset %.3f is inside the type's range"), Index, Inst.ZOffset),
            Inst.ZOffset >= ZOffsetMin - 1e-4 && Inst.ZOffset <= ZOffsetMax + 1e-4);
        TestEqual(*FString::Printf(TEXT("literal #%d: Z is the request plus the scaled local offset"), Index),
            Inst.Location.Z, ScaleRequestZ + Inst.ZOffset * Inst.DrawScale3D.Z, 0.01);
    }
    TestTrue(*FString::Printf(TEXT("scales vary across the batch (%.3f..%.3f), not all 1"), LowestScale, HighestScale),
        HighestScale - LowestScale > MinScaleSpread);

    const TArray<TSharedPtr<FJsonValue>>* Placed = nullptr;
    if (TestTrue(TEXT("placed[] is present"), Result->TryGetArrayField(TEXT("placed"), Placed) && Placed && Placed->Num() > 0))
    {
        const TSharedPtr<FJsonObject> Row = (*Placed)[0]->AsObject();
        TestEqual(TEXT("placed[0].scaleZ is the scale actually written"),
            Row->GetNumberField(TEXT("scaleZ")), static_cast<double>(Stored[0].DrawScale3D.Z), 1e-4);
        TestEqual(TEXT("placed[0].zOffset is the offset actually written"),
            Row->GetNumberField(TEXT("zOffset")), static_cast<double>(Stored[0].ZOffset), 1e-4);
    }

    // ---- Projecting branch: the offset is applied after the seat ----
    {
        TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
        Params->SetStringField(TEXT("meshPath"), ScaleCubeMeshPath);
        Params->SetStringField(TEXT("actorName"), FloorLabel);
        Params->SetObjectField(TEXT("location"), ScaleVec3(ScaleColX, ScaleColY, ScaleFloorTopZ - ScaleCubeHalf));
        Params->SetObjectField(TEXT("scale"), ScaleVec3(8.0, 8.0, 1.0));
        bool bSuccess = false;
        FString ErrorCode;
        DispatcherTestHelpers::Dispatch(Dispatcher, Sink, TEXT("actor.spawn"),
            TEXT("req-foliage-scale-floor"), Params, bSuccess, ErrorCode);
        Floor = McpActorUtils::FindActorByName(World, FloorLabel);
        if (!TestNotNull(*FString::Printf(TEXT("the floor fixture spawned (error=%s)"), *ErrorCode), Floor))
        {
            return true;
        }
    }
    ScaleFlushPhysics(World);

    if (!ScalePaint(*this, Dispatcher, Sink, TypeName, ProjectedSamples, /*bWithSurface*/ true, Result))
    {
        return true;
    }
    Stored = ScaleGatherInstances(World, Type);
    if (!TestEqual(TEXT("one stored instance per projected location"), Stored.Num(), LiteralSamples + ProjectedSamples))
    {
        return true;
    }
    for (int32 Index = LiteralSamples; Index < Stored.Num(); ++Index)
    {
        const FFoliageInstance& Inst = Stored[Index];
        const double S = Inst.DrawScale3D.Z;
        TestTrue(*FString::Printf(TEXT("projected #%d: zOffset %.3f is inside the type's range"), Index, Inst.ZOffset),
            Inst.ZOffset >= ZOffsetMin - 1e-4 && Inst.ZOffset <= ZOffsetMax + 1e-4);
        // Seated underside on the floor (pivot at S * half-height), then the local offset on top.
        TestEqual(*FString::Printf(TEXT("projected #%d: Z is the seat plus the scaled local offset"), Index),
            Inst.Location.Z, ScaleFloorTopZ + S * (ScaleCubeHalf + Inst.ZOffset), PosTolerance);
    }
    return true;
}
