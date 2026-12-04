// Copyright (c) 2026 Alexander Penkin. MIT License.

// B-drive-key-game-surface-does (#470): drive.key on the game surface goes to whatever holds
// Slate keyboard focus, and its response never said whether the key reached the player's
// UPlayerInput, so a key stopped by a focused widget read as a success to an agent driving
// gameplay. The response now carries reached_player_input, measured on the player's input queue,
// plus a hint naming editor.simulate_input when it is false.
//
// Both directions through the registered handler in an owned PIE: focus on a key-consuming widget
// in another window (false, hint, and the widget saw the key), then focus on the game viewport
// (true, no simulate_input hint). F10 has no debug exec binding on any supported engine.
#include "Misc/AutomationTest.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Button.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "Misc/Guid.h"
#include "Tests/AutomationEditorCommon.h"
#include "Tests/Bpir/TestWidgetWithStructBIE.h"
#include "Tests/Drive/HostNeutralPie.h"
#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"
#include "UObject/StrongObjectPtr.h"
#include "Utils/PieState.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"

namespace DriveKeyPlayerInputTestHelpers
{
    // A focusable widget that consumes every key, as a focused text field or menu does.
    class SKeySink : public SCompoundWidget
    {
    public:
        SLATE_BEGIN_ARGS(SKeySink) {}
        SLATE_END_ARGS()

        void Construct(const FArguments& InArgs)
        {
            ChildSlot[SNullWidget::NullWidget];
        }

        virtual bool SupportsKeyboardFocus() const override { return true; }

        virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& KeyEvent) override
        {
            ++DownCount;
            return FReply::Handled();
        }

        virtual FReply OnKeyUp(const FGeometry& MyGeometry, const FKeyEvent& KeyEvent) override
        {
            return FReply::Handled();
        }

        int32 DownCount = 0;
    };

    enum class EStep : uint8
    {
        CreateProbe,
        KeyToSink,
        AwaitSink,
        KeyToViewport,
        AwaitViewport,
        Done
    };

    struct FState
    {
        TStrongObjectPtr<UUserWidget> Probe;
        TWeakObjectPtr<UGameViewportClient> ViewportClient;
        FString ProbeName;
        TSharedPtr<SKeySink> Sink;
        TSharedPtr<SWindow> SinkWindow;
        TSharedPtr<FTestResponseCapture> Capture;
        EStep Step = EStep::CreateProbe;
        uint64 WaitUntilFrame = 0;
        double Deadline = 0.0;
        double CleanupDeadline = 0.0;
    };

    TSharedRef<FJsonObject> KeyPayload(const FState& State)
    {
        TSharedRef<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("key"), TEXT("F10"));
        Payload->SetStringField(TEXT("instance_name"), State.ProbeName);
        Payload->SetNumberField(TEXT("settle_budget_ms"), 300);
        Payload->SetNumberField(TEXT("quiet_budget_ms"), 100);
        return Payload;
    }

    void Finish(FState& State)
    {
        if (FSlateApplication::IsInitialized())
        {
            FSlateApplication& SlateApp = FSlateApplication::Get();
            SlateApp.ClearUserFocus(SlateApp.GetUserIndexForKeyboard(), EFocusCause::SetDirectly);
            if (State.SinkWindow.IsValid())
            {
                SlateApp.RequestDestroyWindow(State.SinkWindow.ToSharedRef());
            }
        }
        State.SinkWindow.Reset();
        State.Sink.Reset();
        // Outered to the PIE game instance: detach and drop BEFORE FEndPlayMapCommand.
        if (State.Probe.IsValid())
        {
            State.Probe->RemoveFromParent();
            State.Probe.Reset();
        }
        State.Step = EStep::Done;
    }

    // True once the answer is in and the call succeeded; false (after Finish) on timeout or error.
    bool AwaitAnswer(FAutomationTestBase& Test, FState& State, const TCHAR* What, bool& bOutDone)
    {
        bOutDone = false;
        if (!State.Capture->bWasCalled)
        {
            if (FPlatformTime::Seconds() < State.Deadline)
            {
                return false;
            }
            Test.AddError(FString::Printf(TEXT("%s: drive.key never answered within 10 s."), What));
            Finish(State);
            bOutDone = true;
            return false;
        }
        if (!Test.TestTrue(*FString::Printf(TEXT("%s: drive.key succeeds (%s %s)"), What,
                *State.Capture->ErrorCode, *State.Capture->Message), State.Capture->bSuccess && State.Capture->Result.IsValid()))
        {
            Finish(State);
            bOutDone = true;
            return false;
        }
        return true;
    }
}

DEFINE_LATENT_AUTOMATION_COMMAND_TWO_PARAMETER(FRunDriveKeyPlayerInputCommand,
    FAutomationTestBase*, Test, TSharedRef<DriveKeyPlayerInputTestHelpers::FState>, State);

bool FRunDriveKeyPlayerInputCommand::Update()
{
    using namespace DriveKeyPlayerInputTestHelpers;
    if (GFrameCounter < State->WaitUntilFrame)
    {
        return false;
    }
    FSlateApplication& SlateApp = FSlateApplication::Get();
    const int32 SlateUser = SlateApp.GetUserIndexForKeyboard();

    switch (State->Step)
    {
    case EStep::CreateProbe:
    {
        UGameViewportClient* Viewport = GEngine ? GEngine->GameViewport : nullptr;
        UWorld* World = Viewport ? Viewport->GetWorld() : nullptr;
        APlayerController* Player = World ? World->GetFirstPlayerController() : nullptr;
        if (!GEditor || !GEditor->PlayWorld || !Player || !Player->GetLocalPlayer() || !Player->PlayerInput)
        {
            if (FPlatformTime::Seconds() < State->Deadline)
            {
                return false;
            }
            PinWrightTestSkip::SkipAssertions(*Test, TEXT("owned_pie_player_input_unavailable"),
                TEXT("The owned PIE session did not bind a game viewport with a local player and a UPlayerInput."));
            Finish(*State);
            return true;
        }
        State->ViewportClient = Viewport;
        // A live UMG root makes the game surface drivable for a target-less key.
        State->ProbeName = FString::Printf(TEXT("PWDriveKeyPlayerInputProbe_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
        UUserWidget* Probe = CreateWidget<UUserWidget>(Player, UTestWidgetWithStructBIE::StaticClass(), FName(*State->ProbeName));
        if (!Probe || !Probe->WidgetTree)
        {
            Test->AddError(TEXT("Could not create the probe UUserWidget."));
            Finish(*State);
            return true;
        }
        Probe->WidgetTree->RootWidget =
            Probe->WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), FName(TEXT("PWDriveKeyPlayerInputProbeButton")));
        State->Probe.Reset(Probe);
        Probe->AddToViewport(900000);

        State->Sink = SNew(SKeySink);
        State->SinkWindow = SNew(SWindow)
            .ClientSize(FVector2D(100.0f, 80.0f))
            .FocusWhenFirstShown(false)
            .CreateTitleBar(false);
        State->SinkWindow->SetContent(State->Sink.ToSharedRef());
        SlateApp.AddWindow(State->SinkWindow.ToSharedRef(), /*bShowImmediately=*/true);
        State->Step = EStep::KeyToSink;
        State->WaitUntilFrame = GFrameCounter + 10;
        return false;
    }

    case EStep::KeyToSink:
    {
        if (!Test->TestTrue(TEXT("precondition: the key sink takes keyboard focus"),
                SlateApp.SetUserFocus(SlateUser, State->Sink, EFocusCause::SetDirectly)))
        {
            Finish(*State);
            return true;
        }
        State->Capture = MakeShared<FTestResponseCapture>();
        Test->TestTrue(TEXT("drive.key handler found"),
            InvokeHandlerWithSharedCapture(TEXT("drive.key"), KeyPayload(*State), State->Capture.ToSharedRef()));
        State->Deadline = FPlatformTime::Seconds() + 10.0;
        State->Step = EStep::AwaitSink;
        return false;
    }

    case EStep::AwaitSink:
    {
        bool bDone = false;
        if (!AwaitAnswer(*Test, *State, TEXT("focus on a key-consuming widget"), bDone))
        {
            return bDone;
        }
        const TSharedPtr<FJsonObject>& Result = State->Capture->Result;
        Test->TestTrue(TEXT("the focused widget received the key (ground truth: it stopped at Slate focus)"),
            State->Sink->DownCount >= 1);
        bool bReached = true;
        Test->TestTrue(TEXT("reached_player_input is reported and false"),
            Result->TryGetBoolField(TEXT("reached_player_input"), bReached) && !bReached);
        FString Hint;
        Test->TestTrue(TEXT("the hint points at editor.simulate_input with target game"),
            Result->TryGetStringField(TEXT("hint"), Hint)
            && Hint.Contains(TEXT("editor.simulate_input")) && Hint.Contains(TEXT("target:\"game\"")));
        Test->TestTrue(TEXT("the hint names the focused widget"), Hint.Contains(TEXT("SKeySink")));
        FString Outcome;
        Result->TryGetStringField(TEXT("outcome"), Outcome);
        if (Outcome == TEXT("no_change_within_budget"))
        {
            Test->TestTrue(TEXT("the settle hint survives next to the player-input hint"),
                Hint.Contains(TEXT("quiet_budget_ms")));
        }
        State->Step = EStep::KeyToViewport;
        return false;
    }

    case EStep::KeyToViewport:
    {
        UGameViewportClient* ViewportClient = State->ViewportClient.Get();
        const TSharedPtr<SViewport> ViewportWidget = ViewportClient ? ViewportClient->GetGameViewportWidget() : nullptr;
        if (!Test->TestTrue(TEXT("precondition: the PIE player has a game viewport widget"), ViewportWidget.IsValid()))
        {
            Finish(*State);
            return true;
        }
        SlateApp.SetUserFocus(SlateUser, ViewportWidget, EFocusCause::SetDirectly);
        Test->TestTrue(TEXT("drive.key handler found"),
            InvokeHandlerWithSharedCapture(TEXT("drive.key"), KeyPayload(*State), State->Capture.ToSharedRef()));
        State->Deadline = FPlatformTime::Seconds() + 10.0;
        State->Step = EStep::AwaitViewport;
        return false;
    }

    case EStep::AwaitViewport:
    {
        bool bDone = false;
        if (!AwaitAnswer(*Test, *State, TEXT("focus on the game viewport"), bDone))
        {
            return bDone;
        }
        const TSharedPtr<FJsonObject>& Result = State->Capture->Result;
        bool bReached = false;
        Test->TestTrue(TEXT("reached_player_input is reported and true"),
            Result->TryGetBoolField(TEXT("reached_player_input"), bReached) && bReached);
        FString Hint;
        Result->TryGetStringField(TEXT("hint"), Hint);
        Test->TestFalse(TEXT("no simulate_input hint when the key reached the player"),
            Hint.Contains(TEXT("editor.simulate_input")));
        Finish(*State);
        return true;
    }

    case EStep::Done:
    default:
        return true;
    }
}

DEFINE_LATENT_AUTOMATION_COMMAND_TWO_PARAMETER(FCleanupDriveKeyPlayerInputCommand,
    FAutomationTestBase*, Test, TSharedRef<DriveKeyPlayerInputTestHelpers::FState>, State);

bool FCleanupDriveKeyPlayerInputCommand::Update()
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDriveKeyPlayerInputReachTest,
    "PinWright.drive.key_player_input.ReportsWhetherTheKeyReachedThePlayer",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FDriveKeyPlayerInputReachTest::RunTest(const FString& Parameters)
{
    using DriveKeyPlayerInputTestHelpers::FState;
    if (!GEditor || !FSlateApplication::IsInitialized())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("editor_or_slate_unavailable"),
            TEXT("Owned PIE requires GEditor and Slate."));
        return true;
    }
    if (GEditor->PlayWorld || GEditor->IsPlaySessionInProgress())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("preexisting_pie_session"),
            TEXT("The test never borrows or stops ambient PIE."));
        return true;
    }
    if (!GEditor->GetActiveViewport())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("level_viewport_unavailable"),
            TEXT("PIE in the level viewport requires an active level viewport."));
        return true;
    }

    const TSharedRef<FState> State = MakeShared<FState>();
    State->Deadline = FPlatformTime::Seconds() + 20.0;
    ADD_LATENT_AUTOMATION_COMMAND(FStartHostNeutralPieCommand(this));
    ADD_LATENT_AUTOMATION_COMMAND(FRunDriveKeyPlayerInputCommand(this, State));
    ADD_LATENT_AUTOMATION_COMMAND(FEndPlayMapCommand());
    ADD_LATENT_AUTOMATION_COMMAND(FCleanupDriveKeyPlayerInputCommand(this, State));
    return true;
}
