// Copyright (c) 2026 Alexander Penkin. MIT License.

// E-editor-screenshot-has-no-world: editor.screenshot and ui.screenshot captured GEngine->GameViewport,
// which in multi-instance PIE follows whichever instance ticked or was clicked last, with no way to
// pick one. Both now take the ui.* runtime verbs' `world` selector (PieWorldSelector::ResolveGameWorld;
// its omitted/ambiguous contract is unit-tested in PinWright.ui.pie_world.ResolveGameWorldContract)
// and capture the selected PIE world's own viewport. Multi-client PIE cannot be started in a headless
// suite, so this asserts the selector is routed with no PIE running and echoed on an owned
// single-instance PIE session.

#include "Misc/AutomationTest.h"

#include "Dispatch/WorldPrecondition.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "Handlers/Editor/PieWorldSelector.h"
#include "Handlers/ErrorCodes.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "State/JobRegistry.h"
#include "State/PluginState.h"
#include "Tests/AutomationEditorCommon.h"
#include "Tests/Drive/HostNeutralPie.h"
#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"
#include "Utils/PieState.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Layout/SBox.h"

namespace ScreenshotPieWorldSelectorTest
{
    struct FState
    {
        double Deadline = 0.0;
        double CleanupDeadline = 0.0;
        uint64 FirstFrame = 0;
    };

    // Runs editor.screenshot. Returns the completed ticket's result, or null with the error code
    // (a pre-job refusal or the failed ticket's) in OutError.
    TSharedPtr<FJsonObject> EditorScreenshot(FAutomationTestBase& Test, const TSharedPtr<FJsonObject>& Payload,
        FString& OutError)
    {
        FTestResponseCapture Capture;
        Test.TestTrue(TEXT("editor.screenshot handler is registered"),
            InvokeHandlerWithCapture(TEXT("editor.screenshot"), Payload, Capture));
        FString TicketId;
        if (Capture.Result.IsValid())
        {
            Capture.Result->TryGetStringField(TEXT("ticket_id"), TicketId);
        }
        FJobTicket Ticket;
        if (TicketId.IsEmpty() || !FPluginState::Get().GetJobRegistry().Get(TicketId, Ticket))
        {
            OutError = Capture.ErrorCode.IsEmpty() ? FString(TEXT("NO_TICKET")) : Capture.ErrorCode;
            return nullptr;
        }
        FString Path;
        if (Ticket.Result.IsValid() && Ticket.Result->TryGetStringField(TEXT("path"), Path) && !Path.IsEmpty())
        {
            IFileManager::Get().Delete(*Path, false, true);
        }
        if (Ticket.Status != TEXT("completed") || !Ticket.Result.IsValid())
        {
            OutError = Ticket.Error.IsEmpty() ? Capture.ErrorCode : Ticket.Error;
            return nullptr;
        }
        return Ticket.Result;
    }

    TSharedPtr<FJsonObject> MakePayload(const TCHAR* World)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("filename"),
            FString::Printf(TEXT("pw_world_selector_%s.png"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
        if (World)
        {
            Payload->SetStringField(TEXT("world"), World);
        }
        return Payload;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FScreenshotWorldSelectorRoutedTest,
    "PinWright.editor.screenshot.WorldSelector.RoutedWithoutPie",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FScreenshotWorldSelectorRoutedTest::RunTest(const FString& Parameters)
{
    using namespace ScreenshotPieWorldSelectorTest;
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this)) { return true; }
    if (!GEditor || GEditor->PlayWorld || GEditor->IsPlaySessionInProgress())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("preexisting_pie_session"),
            TEXT("The no-PIE routing assertions need an editor with no PIE session running."));
        return true;
    }

    // Before the fix both verbs ignored `world`: editor.screenshot captured the level editor (or the
    // ambient game viewport) and ui.screenshot answered NO_VIEWPORT.
    struct FCase
    {
        const TCHAR* World;
        const TCHAR* ExpectedCode;
    };
    const FCase Cases[] = {
        {TEXT("client:1"), TEXT("WORLD_NOT_FOUND")},
        {TEXT("pie:x"), TEXT("INVALID_ARGUMENT")},
        {TEXT("editor"), TEXT("INVALID_ARGUMENT")},
    };
    for (const TCHAR* Method : {TEXT("editor.screenshot"), TEXT("ui.screenshot")})
    {
        for (const FCase& Case : Cases)
        {
            FTestResponseCapture Capture;
            TestTrue(FString::Printf(TEXT("%s handler registered"), Method),
                InvokeHandlerWithCapture(Method, MakePayload(Case.World), Capture));
            TestFalse(FString::Printf(TEXT("%s world:'%s' without PIE does not succeed"), Method, Case.World),
                Capture.bSuccess);
            TestEqual(FString::Printf(TEXT("%s world:'%s' without PIE: %s"), Method, Case.World, Case.ExpectedCode),
                Capture.ErrorCode, FString(Case.ExpectedCode));
        }
    }
    return true;
}

DEFINE_LATENT_AUTOMATION_COMMAND_TWO_PARAMETER(FRunScreenshotSinglePieEcho,
    FAutomationTestBase*, Test, TSharedRef<ScreenshotPieWorldSelectorTest::FState>, State);

bool FRunScreenshotSinglePieEcho::Update()
{
    using namespace ScreenshotPieWorldSelectorTest;
    const TArray<PieWorldSelector::FPieContextInfo> Contexts = PieWorldSelector::GatherPieContexts();
    const FWorldContext* PieContext = Contexts.Num() == 1 && GEngine
        ? GEngine->GetWorldContextFromWorld(Contexts[0].World)
        : nullptr;
    UGameViewportClient* GameViewport = PieContext ? PieContext->GameViewport.Get() : nullptr;
    if (!GameViewport || !GameViewport->Viewport)
    {
        if (FPlatformTime::Seconds() < State->Deadline)
        {
            return false;
        }
        PinWrightTestSkip::SkipAssertions(*Test, TEXT("owned_pie_viewport_unavailable"),
            TEXT("The owned PIE session did not bring up one PIE world with a game viewport."));
        return true;
    }
    if (State->FirstFrame == 0)
    {
        State->FirstFrame = GFrameCounter;
    }
    if (GFrameCounter < State->FirstFrame + 10 && FPlatformTime::Seconds() < State->Deadline)
    {
        return false;
    }

    // A known non-black corner so an empty test map cannot read back as BLANK_CAPTURE.
    TSharedRef<SWidget> Marker = SNew(SBox)
        .HAlign(HAlign_Left).VAlign(VAlign_Top)
        [
            SNew(SBox).WidthOverride(32.0f).HeightOverride(32.0f)
            [
                SNew(SColorBlock).Color(FLinearColor::Green)
            ]
        ];
    GameViewport->AddViewportWidgetContent(Marker, 99999);
    ON_SCOPE_EXIT
    {
        GameViewport->RemoveViewportWidgetContent(Marker);
    };

    const PieWorldSelector::FPieContextInfo& Pie = Contexts[0];
    const FString ExpectedKind = PieWorldSelector::ClassifyNetMode(Pie.NetMode);
    const FString PieSelector = FString::Printf(TEXT("pie:%d"), Pie.PieInstance);

    // Omitted (the sole PIE world) and explicit: both capture that world's viewport and echo it.
    for (const TCHAR* World : {static_cast<const TCHAR*>(nullptr), *PieSelector})
    {
        const FString Label = World ? FString(World) : FString(TEXT("<omitted>"));
        TSharedPtr<FJsonObject> Payload = MakePayload(World);
        // Fixed size: the composite carries the Slate marker even where the native back-buffer grab
        // is unavailable and the scene-only fallback would read an empty map as blank.
        Payload->SetNumberField(TEXT("width"), 320);
        Payload->SetNumberField(TEXT("height"), 180);
        FString Error;
        const TSharedPtr<FJsonObject> Result = EditorScreenshot(*Test, Payload, Error);
        if (!Test->TestTrue(FString::Printf(TEXT("editor.screenshot world %s completes (%s)"), *Label, *Error),
                Result.IsValid()))
        {
            continue;
        }
        Test->TestEqual(FString::Printf(TEXT("editor.screenshot world %s used the game viewport"), *Label),
            Result->GetStringField(TEXT("captureSource")), FString(TEXT("gameViewport")));
        double PieInstance = -1.0;
        Test->TestTrue(FString::Printf(TEXT("editor.screenshot world %s echoes pieInstance"), *Label),
            Result->TryGetNumberField(TEXT("pieInstance"), PieInstance));
        Test->TestEqual(FString::Printf(TEXT("editor.screenshot world %s pieInstance"), *Label),
            static_cast<int32>(PieInstance), Pie.PieInstance);
        Test->TestEqual(FString::Printf(TEXT("editor.screenshot world %s kind"), *Label),
            Result->GetStringField(TEXT("kind")), ExpectedKind);
        Test->TestEqual(FString::Printf(TEXT("editor.screenshot world %s names the captured world"), *Label),
            Result->GetStringField(TEXT("world")), Pie.World->GetPathName());
    }

    {
        FString Error;
        EditorScreenshot(*Test, MakePayload(TEXT("client:1")), Error);
        Test->TestEqual(TEXT("editor.screenshot world:'client:1' with no client: WORLD_NOT_FOUND"),
            Error, FString(TEXT("WORLD_NOT_FOUND")));
    }

    {
        TSharedPtr<FJsonObject> Payload = MakePayload(*PieSelector);
        Payload->SetBoolField(TEXT("returnBase64"), false);
        FTestResponseCapture Capture;
        InvokeHandlerWithCapture(TEXT("ui.screenshot"), Payload, Capture);
        FString Path;
        if (Capture.Result.IsValid() && Capture.Result->TryGetStringField(TEXT("screenshotPath"), Path))
        {
            IFileManager::Get().Delete(*Path, false, true);
        }
        if (Capture.ErrorCode == TEXT("BLANK_CAPTURE") || Capture.ErrorCode == TEXT("CAPTURE_FAILED"))
        {
            PinWrightTestSkip::SkipAssertions(*Test, TEXT("ui_screenshot_no_pixels"),
                TEXT("ui.screenshot read no pixels from the PIE viewport; its echo half was not exercised."));
        }
        else if (Test->TestTrue(FString::Printf(TEXT("ui.screenshot world:'%s' succeeds (%s)"), *PieSelector,
                     *Capture.ErrorCode), Capture.bSuccess && Capture.Result.IsValid()))
        {
            double PieInstance = -1.0;
            Test->TestTrue(TEXT("ui.screenshot echoes pieInstance"),
                Capture.Result->TryGetNumberField(TEXT("pieInstance"), PieInstance));
            Test->TestEqual(TEXT("ui.screenshot pieInstance"), static_cast<int32>(PieInstance), Pie.PieInstance);
            Test->TestEqual(TEXT("ui.screenshot kind"), Capture.Result->GetStringField(TEXT("kind")), ExpectedKind);
        }
    }
    return true;
}

DEFINE_LATENT_AUTOMATION_COMMAND_TWO_PARAMETER(FCleanupScreenshotSinglePieEcho,
    FAutomationTestBase*, Test, TSharedRef<ScreenshotPieWorldSelectorTest::FState>, State);

bool FCleanupScreenshotSinglePieEcho::Update()
{
    if (!PinWrightPieState::IsPlayInEditorActive())
    {
        return true;
    }
    if (State->CleanupDeadline == 0.0)
    {
        State->CleanupDeadline = FPlatformTime::Seconds() + 15.0;
    }
    if (FPlatformTime::Seconds() >= State->CleanupDeadline)
    {
        Test->AddError(TEXT("Timed out waiting for the owned PIE session to stop."));
        return true;
    }
    return false;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FScreenshotWorldSelectorSinglePieEchoTest,
    "PinWright.editor.screenshot.WorldSelector.SinglePieEcho",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FScreenshotWorldSelectorSinglePieEchoTest::RunTest(const FString& Parameters)
{
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this)) { return true; }
    if (!GEditor || !FSlateApplication::IsInitialized() || !GEditor->GetActiveViewport())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("owned_pie_unavailable"),
            TEXT("Owned PIE requires GEditor, Slate and an active level viewport."));
        return true;
    }
    if (GEditor->PlayWorld || GEditor->IsPlaySessionInProgress())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("preexisting_pie_session"),
            TEXT("The test never borrows or stops ambient PIE."));
        return true;
    }

    const TSharedRef<ScreenshotPieWorldSelectorTest::FState> State =
        MakeShared<ScreenshotPieWorldSelectorTest::FState>();
    State->Deadline = FPlatformTime::Seconds() + 20.0;
    ADD_LATENT_AUTOMATION_COMMAND(FStartHostNeutralPieCommand(this));
    ADD_LATENT_AUTOMATION_COMMAND(FRunScreenshotSinglePieEcho(this, State));
    ADD_LATENT_AUTOMATION_COMMAND(FEndPlayMapCommand());
    ADD_LATENT_AUTOMATION_COMMAND(FCleanupScreenshotSinglePieEcho(this, State));
    return true;
}

// expectWorld on a verb with a `world` selector is compared against the world that selector picks,
// not the family default (GEngine->GameViewport's world for editor.screenshot, the PIE-first world
// for ui.*), and a refused selector leaves the error to the verb instead of reporting WORLD_MISMATCH.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FScreenshotWorldSelectorExpectWorldTest,
    "PinWright.world.precondition.ExpectWorldFollowsSelector",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FScreenshotWorldSelectorExpectWorldTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightWorldPrecondition;

    PieWorldSelector::FPieContextInfo Server;
    Server.PieInstance = 0;
    Server.NetMode = NM_ListenServer;
    PieWorldSelector::FPieContextInfo Client;
    Client.PieInstance = 1;
    Client.NetMode = NM_Client;
    const TArray<PieWorldSelector::FPieContextInfo> ListenPie = {Server, Client};

    auto Target = [&ListenPie](const TCHAR* Method, const TCHAR* World, int32& OutIndex)
    {
        TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
        Params->SetStringField(TEXT("expectWorld"), TEXT("/Temp/Untitled"));
        if (World)
        {
            Params->SetStringField(TEXT("world"), World);
        }
        return ResolveSelectorTarget(Method, Params, ListenPie, OutIndex);
    };

    int32 Index = INDEX_NONE;
    TestTrue(TEXT("ui.screenshot world:'client:1' targets the client"),
        Target(TEXT("ui.screenshot"), TEXT("client:1"), Index) == ESelectorTarget::Pie && Index == 1);
    TestTrue(TEXT("editor.screenshot world:'server' targets the server"),
        Target(TEXT("editor.screenshot"), TEXT("server"), Index) == ESelectorTarget::Pie && Index == 0);
    TestTrue(TEXT("ui.create_hud world:'pie:1' targets PIEInstance 1"),
        Target(TEXT("ui.create_hud"), TEXT("pie:1"), Index) == ESelectorTarget::Pie && Index == 1);
    TestTrue(TEXT("omitted world keeps the family default"),
        Target(TEXT("ui.screenshot"), nullptr, Index) == ESelectorTarget::Default);
    TestTrue(TEXT("a method outside the selector family keeps its default"),
        Target(TEXT("audio.play_sound"), TEXT("pie"), Index) == ESelectorTarget::Default);
    TestTrue(TEXT("unmatched selector: the verb reports it"),
        Target(TEXT("ui.screenshot"), TEXT("client:2"), Index) == ESelectorTarget::SelectorFailed);
    TestTrue(TEXT("'editor' selector: the verb reports it"),
        Target(TEXT("editor.screenshot"), TEXT("editor"), Index) == ESelectorTarget::SelectorFailed);

    // Through Validate with the live (no-PIE) contexts: a selector that matches nothing passes the
    // precondition (the verb answers WORLD_NOT_FOUND); before the fix this was WORLD_MISMATCH.
    if (GEditor && !GEditor->PlayWorld && !GEditor->IsPlaySessionInProgress())
    {
        for (const bool bWithSelector : {true, false})
        {
            FTestResponseCapture Capture;
            TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
            FHandlerContext Ctx = FHandlerContext::MakeTestContextWithCapture(
                TEXT("pw-expectworld-selector"), TEXT("ui.screenshot"), Params, &Capture);
            Params->SetStringField(TEXT("expectWorld"), TEXT("/PinWrightNoSuchWorld/Map.Map"));
            if (bWithSelector)
            {
                Params->SetStringField(TEXT("world"), TEXT("client:1"));
            }
            const bool bPassed = Validate(Ctx, Params);
            if (bWithSelector)
            {
                TestTrue(TEXT("refused selector: precondition defers to the verb"), bPassed && !Capture.bWasCalled);
            }
            else
            {
                TestFalse(TEXT("omitted selector: expectWorld still checked"), bPassed);
                TestEqual(TEXT("omitted selector: WORLD_MISMATCH"), Capture.ErrorCode,
                    FString(ErrorCodes::ERR_WORLD_MISMATCH));
            }
        }
    }
    else
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("preexisting_pie_session"),
            TEXT("The Validate half needs an editor with no PIE session running."));
    }
    return true;
}
