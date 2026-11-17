// Copyright (c) 2026 Alexander Penkin. MIT License.

// Routing of drive.type / drive.key os_input (#460) through the shared action flow:
//  - HandlelessKeyIsNotPointGated: a drive.key with no handle has no target point, so
//    FDriveActionCommon::RunAction must not run os_input's foreign-window gate on its zeroed
//    center (desktop 0,0, usually a panel or root that is not this editor's), which refused it
//    TARGET_OCCLUDED before the key's own keyboard-focus gate ran. A key with no keyboard key
//    reaches SendKey and answers INVALID_KEY without pressing anything, so nothing is typed.
//    It discriminates only where this editor does not own desktop (0,0) (a panel, the root).
//  - KeyboardGateSkipsPointerSteps: keys are not refused for a pointer grab (a PIE viewport's
//    mouse capture does not divert them) and never move the user's real pointer, but still wait
//    for the target's window to be active.
//  - WebRefusesOsInputForTypeAndKey: surface=web routes input through Slate into the browser, so
//    os_input there is refused INVALID_ARGUMENT before any browser lookup, not silently ignored.

#include "Misc/AutomationTest.h"

#include "Dom/JsonObject.h"
#include "Handlers/Drive/DriveActionCommon.h"
#include "Handlers/Drive/DriveOsInput.h"
#include "Handlers/ErrorCodes.h"
#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDriveKeyOsInputHandlelessNotPointGatedTest,
    "PinWright.drive.os_input_keys.HandlelessKeyIsNotPointGated",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FDriveKeyOsInputHandlelessNotPointGatedTest::RunTest(const FString& Parameters)
{
    FString Unavailable;
    if (!FDriveOsInput::IsAvailable(Unavailable))
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-x-display"),
            FString::Printf(TEXT("os_input is unavailable on this host: %s"), *Unavailable));
        return true;
    }
    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("surface"), TEXT("editor_chrome"));
    Payload->SetStringField(TEXT("key"), TEXT("Gamepad_FaceButton_Bottom"));
    Payload->SetBoolField(TEXT("os_input"), true);
    FTestResponseCapture Capture;
    TestTrue(TEXT("drive.key is registered"), InvokeHandlerWithCapture(TEXT("drive.key"), Payload, Capture));
    if (Capture.ErrorCode != ErrorCodes::ERR_INVALID_KEY && Capture.ErrorCode != ErrorCodes::ERR_TARGET_OCCLUDED)
    {
        // The editor_chrome sample failed before the injection (no live editor window to sample).
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-editor-chrome"),
            FString::Printf(TEXT("drive.key never reached the os_input gate: %s %s"), *Capture.ErrorCode, *Capture.Message));
        return true;
    }
    TestFalse(TEXT("a key with no keyboard key is not pressed"), Capture.bSuccess);
    TestNotEqual(TEXT("no point gate refused the handle-less key"), Capture.ErrorCode, FString(ErrorCodes::ERR_TARGET_OCCLUDED));
    TestEqual(TEXT("SendKey itself answered: INVALID_KEY"), Capture.ErrorCode, FString(ErrorCodes::ERR_INVALID_KEY));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDriveKeyOsInputWebRefusedTest,
    "PinWright.drive.os_input_keys.WebRefusesOsInputForTypeAndKey",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FDriveKeyOsInputWebRefusedTest::RunTest(const FString& Parameters)
{
    struct FCase { const TCHAR* Method; const TCHAR* Field; const TCHAR* Value; };
    const FCase Cases[] = { { TEXT("drive.type"), TEXT("text"), TEXT("abc") }, { TEXT("drive.key"), TEXT("key"), TEXT("Enter") } };
    for (const FCase& Case : Cases)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("surface"), TEXT("web"));
        Payload->SetStringField(TEXT("handle"), TEXT("#field"));
        Payload->SetStringField(Case.Field, Case.Value);
        Payload->SetBoolField(TEXT("os_input"), true);
        FTestResponseCapture Capture;
        TestTrue(FString::Printf(TEXT("%s is registered"), Case.Method), InvokeHandlerWithCapture(Case.Method, Payload, Capture));
        TestFalse(FString::Printf(TEXT("%s web + os_input is not accepted"), Case.Method), Capture.bSuccess);
        TestEqual(FString::Printf(TEXT("%s web + os_input is INVALID_ARGUMENT, before any browser lookup"), Case.Method),
            Capture.ErrorCode, FString(ErrorCodes::ERR_INVALID_ARGUMENT));
        TestTrue(FString::Printf(TEXT("%s names os_input"), Case.Method), Capture.Message.Contains(TEXT("os_input")));
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDriveKeyOsInputGateSkipsPointerStepsTest,
    "PinWright.drive.os_input_keys.KeyboardGateSkipsPointerSteps",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FDriveKeyOsInputGateSkipsPointerStepsTest::RunTest(const FString& Parameters)
{
    const FDriveActionCommon::FOsGatePlan Keys = FDriveActionCommon::PlanOsGate(/*bPress=*/true, /*bKeyboard=*/true);
    TestFalse(TEXT("keys are not refused for a pointer grab"), Keys.bCheckPointerGrab);
    TestFalse(TEXT("keys do not move the real pointer"), Keys.bMovePointer);
    TestTrue(TEXT("keys still wait for the target's window to be active"), Keys.bRequireActive);

    const FDriveActionCommon::FOsGatePlan Click = FDriveActionCommon::PlanOsGate(true, false);
    TestTrue(TEXT("a click refuses a pointer grab, moves the pointer and waits for activation"),
        Click.bCheckPointerGrab && Click.bMovePointer && Click.bRequireActive);
    const FDriveActionCommon::FOsGatePlan Hover = FDriveActionCommon::PlanOsGate(false, false);
    TestTrue(TEXT("a hover refuses a pointer grab and moves the pointer, without the activation wait"),
        Hover.bCheckPointerGrab && Hover.bMovePointer && !Hover.bRequireActive);
    return true;
}
