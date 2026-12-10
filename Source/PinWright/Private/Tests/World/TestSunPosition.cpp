// Copyright (c) 2026 Alexander Penkin. MIT License.

// environment.control.set_sun_position (gap audit 2026-12, gap 12): the NOAA solar position, the
// compass-to-light convention, and the verb aiming a named light or a light component.
#include "Misc/AutomationTest.h"
#include "Components/DirectionalLightComponent.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/DirectionalLight.h"
#include "Engine/StaticMeshActor.h"
#include "Handlers/Environment/SolarPosition.h"
#include "Misc/Guid.h"
#include "PinWrightHelpers.h"
#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"
#include "Tests/TestWorldUtils.h"

namespace TestSunPositionHelpers
{
    // Expected values: geometric noon / midnight elevation is 90 - |latitude - declination|
    // (declination +-23.44 at the solstices); azimuth at solar noon is due south north of the
    // subsolar latitude and due north south of it.
    FDateTime Utc(int32 Year, int32 Month, int32 Day, int32 Hour, int32 Minute)
    {
        return FDateTime(Year, Month, Day, Hour, Minute, 0);
    }

    bool InvokeSun(FAutomationTestBase& Test, const TSharedPtr<FJsonObject>& Payload, FTestResponseCapture& Capture)
    {
        return Test.TestTrue(TEXT("environment.control.set_sun_position is registered"),
            InvokeHandlerWithCapture(TEXT("environment.control.set_sun_position"), Payload, Capture));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSunPositionNoaaReferencesTest,
    "PinWright.environment.control.set_sun_position.NoaaSolarPositionAndLightConvention",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FSunPositionNoaaReferencesTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightSolar;
    using namespace TestSunPositionHelpers;

    // Greenwich, June solstice, 12:00 UTC: sun due south (solar noon is ~12:02), 90-51.48+23.44.
    const FSunAngles GreenwichNoon = SolarPosition(Utc(2026, 6, 21, 12, 0), 51.4769, -0.0005);
    TestTrue(TEXT("Greenwich June noon elevation ~61.96"), FMath::IsNearlyEqual(GreenwichNoon.ElevationDeg, 61.96, 0.3));
    TestTrue(TEXT("Greenwich June noon azimuth ~180 (south)"), FMath::IsNearlyEqual(GreenwichNoon.AzimuthDeg, 180.0, 1.5));

    // Greenwich, December solstice, midnight UTC: far below the horizon, due north.
    const FSunAngles GreenwichMidnight = SolarPosition(Utc(2026, 12, 21, 0, 0), 51.4769, -0.0005);
    TestTrue(TEXT("Greenwich December midnight elevation ~-61.96"),
        FMath::IsNearlyEqual(GreenwichMidnight.ElevationDeg, -61.96, 0.5));

    // Sydney, December solstice, local solar noon (~01:53 UTC): high and to the NORTH, the
    // southern-hemisphere case a sign error in latitude or azimuth gets wrong.
    const FSunAngles SydneyNoon = SolarPosition(Utc(2026, 12, 21, 1, 53), -33.87, 151.21);
    TestTrue(TEXT("Sydney December noon elevation ~79.6"), FMath::IsNearlyEqual(SydneyNoon.ElevationDeg, 79.57, 0.5));
    TestTrue(TEXT("Sydney December noon sun is to the north"),
        SydneyNoon.AzimuthDeg < 10.0 || SydneyNoon.AzimuthDeg > 350.0);

    // Equator, March equinox, 06:00 UTC: rising in the east.
    const FSunAngles Sunrise = SolarPosition(Utc(2026, 3, 20, 6, 0), 0.0, 0.0);
    TestTrue(TEXT("equinox sunrise azimuth ~90 (east)"), FMath::IsNearlyEqual(Sunrise.AzimuthDeg, 90.0, 1.5));
    TestTrue(TEXT("equinox sunrise elevation near the horizon"), FMath::Abs(Sunrise.ElevationDeg) < 3.0);

    // Convention: a sun in the east at 30 degrees, north = +X, shines towards -Y and down.
    FSunAngles East;
    East.AzimuthDeg = 90.0;
    East.ElevationDeg = 30.0;
    const FRotator Light = LightRotation(East, 0.0);
    TestTrue(TEXT("light pitch is -elevation"), FMath::IsNearlyEqual(Light.Pitch, -30.0, 1e-6));
    TestTrue(TEXT("light yaw is azimuth + 180"), FMath::IsNearlyEqual(Light.Yaw, -90.0, 1e-6));
    TestTrue(TEXT("the light travels away from the sun"),
        Light.Vector().Y < -0.5 && Light.Vector().Z < 0.0);
    TestTrue(TEXT("northYawDeg rotates the compass"),
        FMath::IsNearlyEqual(LightRotation(East, 90.0).Yaw, 0.0, 1e-6));
    TestTrue(TEXT("light yaw round-trips to azimuth"),
        FMath::IsNearlyEqual(AzimuthFromLightYaw(Light.Yaw, 0.0), 90.0, 1e-6));
    TestTrue(TEXT("light yaw round-trips with a north offset"),
        FMath::IsNearlyEqual(AzimuthFromLightYaw(LightRotation(East, 37.0).Yaw, 37.0), 90.0, 1e-6));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSunPositionRefusesAmbiguousInputTest,
    "PinWright.environment.control.set_sun_position.RefusesAmbiguousOrIncompleteInput",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FSunPositionRefusesAmbiguousInputTest::RunTest(const FString& Parameters)
{
    using namespace TestSunPositionHelpers;
    auto ExpectRefused = [this](const TCHAR* What, const TSharedPtr<FJsonObject>& Payload)
    {
        FTestResponseCapture Capture;
        InvokeSun(*this, Payload, Capture);
        TestFalse(*FString::Printf(TEXT("%s is refused"), What), Capture.bSuccess);
        TestEqual(*FString::Printf(TEXT("%s: INVALID_ARGUMENT"), What),
            Capture.ErrorCode, FString(TEXT("INVALID_ARGUMENT")));
    };

    ExpectRefused(TEXT("no direction at all"), MakeShared<FJsonObject>());

    TSharedPtr<FJsonObject> Both = MakeShared<FJsonObject>();
    Both->SetNumberField(TEXT("azimuthDeg"), 90.0);
    Both->SetNumberField(TEXT("elevationDeg"), 30.0);
    Both->SetStringField(TEXT("dateTimeUtc"), TEXT("2026-06-21T12:00:00Z"));
    ExpectRefused(TEXT("angles and a date-time together"), Both);

    TSharedPtr<FJsonObject> NoElevation = MakeShared<FJsonObject>();
    NoElevation->SetNumberField(TEXT("azimuthDeg"), 90.0);
    ExpectRefused(TEXT("an azimuth without elevation"), NoElevation);

    TSharedPtr<FJsonObject> NoPlace = MakeShared<FJsonObject>();
    NoPlace->SetStringField(TEXT("dateTimeUtc"), TEXT("2026-06-21T12:00:00Z"));
    ExpectRefused(TEXT("a date-time without latitude and longitude"), NoPlace);

    TSharedPtr<FJsonObject> BadDate = MakeShared<FJsonObject>();
    BadDate->SetStringField(TEXT("dateTimeUtc"), TEXT("midsummer"));
    BadDate->SetNumberField(TEXT("latitude"), 0.0);
    BadDate->SetNumberField(TEXT("longitude"), 0.0);
    ExpectRefused(TEXT("a date-time that is not ISO 8601"), BadDate);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSunPositionAimsNamedTargetsTest,
    "PinWright.environment.control.set_sun_position.AimsANamedLightOrLightComponent",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FSunPositionAimsNamedTargetsTest::RunTest(const FString& Parameters)
{
    using namespace TestSunPositionHelpers;
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!World)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-editor-world"),
            TEXT("Editor world not available; skipping set_sun_position targeting test."));
        return true;
    }
    FScopedEditorWorldActorGuard WorldGuard;
    const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);

    // A DirectionalLight actor named by label: the actor itself is rotated.
    const FString SunLabel = TEXT("PW_SunPosition_") + Suffix;
    ADirectionalLight* Sun = SpawnActorInActiveWorld<ADirectionalLight>(
        ADirectionalLight::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, SunLabel);
    if (!TestNotNull(TEXT("directional light spawned"), Sun))
    {
        return false;
    }
    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("actorName"), Sun->GetName());
    Payload->SetNumberField(TEXT("lightYawDeg"), 45.0);
    Payload->SetNumberField(TEXT("elevationDeg"), 10.0);
    FTestResponseCapture Capture;
    InvokeSun(*this, Payload, Capture);
    if (!TestTrue(TEXT("set_sun_position on the named light succeeded"), Capture.bSuccess && Capture.Result.IsValid()))
    {
        return false;
    }
    TestEqual(TEXT("the actor is the target"), Capture.Result->GetStringField(TEXT("target")), FString(TEXT("actor")));
    TestTrue(TEXT("lightYawDeg 45 is a sun at azimuth 225"),
        FMath::IsNearlyEqual(Capture.Result->GetNumberField(TEXT("azimuthDeg")), 225.0, 1e-6));
    const FRotator Stored = Sun->GetActorRotation();
    TestTrue(TEXT("the light's yaw is the light-travel yaw"), FMath::IsNearlyEqual(Stored.Yaw, 45.0, 1e-3));
    TestTrue(TEXT("the light's pitch is -elevation"), FMath::IsNearlyEqual(Stored.Pitch, -10.0, 1e-3));

    // Any other actor: its DirectionalLightComponent is rotated, the actor is not.
    AStaticMeshActor* Host = SpawnActorInActiveWorld<AStaticMeshActor>(
        AStaticMeshActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, TEXT("PW_SunHost_") + Suffix);
    if (!TestNotNull(TEXT("host actor spawned"), Host))
    {
        return false;
    }
    UDirectionalLightComponent* Component = NewObject<UDirectionalLightComponent>(Host, TEXT("PWSunComponent"));
    Component->SetupAttachment(Host->GetRootComponent());
    Component->RegisterComponent();
    Host->AddInstanceComponent(Component);

    TSharedPtr<FJsonObject> ComponentPayload = MakeShared<FJsonObject>();
    ComponentPayload->SetStringField(TEXT("actorName"), Host->GetName());
    ComponentPayload->SetNumberField(TEXT("azimuthDeg"), 90.0);
    ComponentPayload->SetNumberField(TEXT("elevationDeg"), 30.0);
    FTestResponseCapture ComponentCapture;
    InvokeSun(*this, ComponentPayload, ComponentCapture);
    if (!TestTrue(TEXT("set_sun_position on the host succeeded"),
            ComponentCapture.bSuccess && ComponentCapture.Result.IsValid()))
    {
        return false;
    }
    TestEqual(TEXT("the component is the target"),
        ComponentCapture.Result->GetStringField(TEXT("target")), FString(TEXT("component")));
    const FRotator ComponentRotation = Component->GetComponentRotation();
    TestTrue(TEXT("the component yaw is azimuth + 180"), FMath::IsNearlyEqual(ComponentRotation.Yaw, -90.0, 1e-3));
    TestTrue(TEXT("the component pitch is -elevation"), FMath::IsNearlyEqual(ComponentRotation.Pitch, -30.0, 1e-3));
    TestTrue(TEXT("the host actor itself is not turned"), Host->GetActorRotation().IsNearlyZero(1e-3));

    // An actor with no light at all is refused, not silently skipped.
    AStaticMeshActor* NoLight = SpawnActorInActiveWorld<AStaticMeshActor>(
        AStaticMeshActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, TEXT("PW_NoSun_") + Suffix);
    if (TestNotNull(TEXT("light-less actor spawned"), NoLight))
    {
        ComponentPayload->SetStringField(TEXT("actorName"), NoLight->GetName());
        FTestResponseCapture Refusal;
        InvokeSun(*this, ComponentPayload, Refusal);
        TestEqual(TEXT("an actor with no directional light is SUN_NOT_FOUND"),
            Refusal.ErrorCode, FString(TEXT("SUN_NOT_FOUND")));
    }
    return true;
}
