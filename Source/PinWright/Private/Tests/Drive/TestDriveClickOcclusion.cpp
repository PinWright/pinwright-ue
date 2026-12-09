// Copyright (c) 2026 Alexander Penkin. MIT License.

// drive.click must not report a benign settle outcome for a click that could never reach its
// target. Slate routes pointer input to whichever top-level window
// FSlateApplication::LocateWindowUnderMouse names for the point, which is not necessarily the
// target's own window: another top-level window stacked over it takes the click, and on Linux the
// platform's cached window-under-cursor keeps naming the window the pointer was over before the
// warp until SDL's enter event is pumped, so the first click into a different window is hit-tested
// in the old one. Both left the widget untouched while drive.click answered
// no_change_within_budget.
//
// Two live tests over uniquely-titled fixture windows, run across real engine frames so the
// platform can catch up with the warp exactly as it does for a real caller:
//
//  - OccludedTargetIsRefused (failure direction): a second window covers the target button, so the
//    click is refused with TARGET_OCCLUDED naming a window other than the target's, and the
//    button's OnClicked never fires. The refusal's recovery names editor.close_window.
//  - UncoveredTargetIsClicked (counterfactual): the same fixture without the cover is clicked
//    exactly once, so the routing gate does not refuse a reachable target.
//  - StackedSameRectByIndexIsRefused (failure direction): the target is addressed by window_index
//    and the cover sits at the target's exact rect, as floating tabs restored at one position are;
//    the press must not land on the cover while the settle loop watches the addressed window.
//
// On a visible X desktop each covered test first moves the windows after they map, activates the
// cover pager-style and waits until X shows it on top (PrepareCover, #433).
//  - OsInputOwnWindowIsRefused: os_input skips the routing wait, but another window of this
//    editor stacked over the target would still take the real X click, so the same covered
//    fixture is refused by Slate's window order, naming the cover, before any X event is sent.

#include "Misc/AutomationTest.h"

#include "Handlers/Drive/DriveEditorChrome.h"
#include "Handlers/Drive/DriveOsInput.h"
#include "Handlers/Drive/DriveTypes.h"

#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"

#include "Dom/JsonObject.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/Guid.h"
#include "Tests/AutomationCommon.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

namespace DriveClickOcclusionTest
{
    // One fixture: a target window holding a single button, optionally covered by a second window.
    struct FFixture
    {
        FString TargetTitle;
        FString CoverTitle;
        TSharedPtr<SWindow> TargetWindow;
        TSharedPtr<SWindow> CoverWindow;
        TSharedRef<int32> Clicks = MakeShared<int32>(0);
        FString ButtonHandle;
        TSharedRef<FTestResponseCapture> Capture = MakeShared<FTestResponseCapture>();
        double Deadline = 0.0;
        FVector2D TargetPosition = FVector2D::ZeroVector;
        FVector2D CoverPosition = FVector2D::ZeroVector;
        int32 PrepStep = 0;
        uint64 PrepFrame = 0;
        bool bClickStarted = false;

        ~FFixture()
        {
            if (!FSlateApplication::IsInitialized())
            {
                return;
            }
            FSlateApplication& SlateApp = FSlateApplication::Get();
            if (CoverWindow.IsValid())
            {
                SlateApp.RequestDestroyWindow(CoverWindow.ToSharedRef());
            }
            if (TargetWindow.IsValid())
            {
                SlateApp.RequestDestroyWindow(TargetWindow.ToSharedRef());
            }
            // RequestDestroyWindow only queues; tick so the next test does not enumerate them.
            SlateApp.Tick(ESlateTickType::All);
        }
    };

    TSharedPtr<SWindow> MakeWindow(const FString& Title, const FVector2D& Position, const FVector2D& Size,
        const TSharedRef<SWidget>& Content)
    {
        TSharedRef<SWindow> Window = SNew(SWindow)
            .Title(FText::FromString(Title))
            .ScreenPosition(Position)
            .ClientSize(Size)
            .FocusWhenFirstShown(false)
            // Top-most, so neither the host's top-most notification toasts nor its plugin windows
            // sit above the fixture in Slate's window order; a later top-most window is above an
            // earlier one, so the cover still covers the target.
            .IsTopmostWindow(true)
            .SupportsMaximize(false)
            .SupportsMinimize(false);
        Window->SetContent(Content);
        FSlateApplication::Get().AddWindow(Window, /*bShowImmediately=*/true);
        return Window;
    }

    // Builds the fixture and resolves the button's drive handle. Returns null (already reported as
    // a skip) when this host cannot show and walk a Slate window.
    // bCoverSameRect stacks the cover at the target's exact rect instead of overhanging it.
    TSharedPtr<FFixture> BuildFixture(FAutomationTestBase& Test, bool bCovered, bool bCoverSameRect = false)
    {
        if (!FSlateApplication::IsInitialized())
        {
            PinWrightTestSkip::SkipAssertions(Test, TEXT("slate_not_initialized"),
                TEXT("FSlateApplication is not initialized; the occlusion fixture cannot be built."));
            return nullptr;
        }

        TSharedPtr<FFixture> Fixture = MakeShared<FFixture>();
        const FString Guid = FGuid::NewGuid().ToString(EGuidFormats::Digits);
        Fixture->TargetTitle = FString::Printf(TEXT("PW_ClickOcclusion_Target_%s"), *Guid);
        Fixture->CoverTitle = FString::Printf(TEXT("PW_ClickOcclusion_Cover_%s"), *Guid);

        // Place the fixture clear of every window this editor already shows (the same placement as
        // the drive.weblive fixture), so no host window holds the target's center.
        TArray<TSharedRef<SWindow>> Visible;
        FSlateApplication::Get().GetAllVisibleWindowsOrdered(Visible);
        double ClearX = 420.0;
        for (const TSharedRef<SWindow>& Other : Visible)
        {
            ClearX = FMath::Max(ClearX, FVector2D(Other->GetPositionInScreen()).X + FVector2D(Other->GetSizeInScreen()).X + 80.0);
        }
        const FVector2D TargetPosition(ClearX, 320.0);
        Fixture->TargetPosition = TargetPosition;
        Fixture->CoverPosition = bCoverSameRect ? TargetPosition : TargetPosition - FVector2D(40.0, 40.0);

        const TSharedRef<int32> Clicks = Fixture->Clicks;
        Fixture->TargetWindow = MakeWindow(Fixture->TargetTitle, TargetPosition, FVector2D(360.0f, 200.0f),
            SNew(SButton)
            .OnClicked_Lambda([Clicks]() { ++(*Clicks); return FReply::Handled(); })
            [
                SNew(STextBlock).Text(FText::FromString(TEXT("PwOcclusionTargetButton")))
            ]);
        if (bCovered)
        {
            Fixture->CoverWindow = bCoverSameRect
                ? MakeWindow(Fixture->CoverTitle, TargetPosition, FVector2D(360.0f, 200.0f),
                    SNew(SBorder)[SNew(STextBlock).Text(FText::FromString(TEXT("PwOcclusionCover")))])
                // Larger than the target on every side, so the button's center is covered however
                // the platform frames the two windows.
                : MakeWindow(Fixture->CoverTitle, TargetPosition - FVector2D(40.0, 40.0), FVector2D(440.0f, 280.0f),
                SNew(SBorder)[SNew(STextBlock).Text(FText::FromString(TEXT("PwOcclusionCover")))]);
        }

        for (int32 Tick = 0; Tick < 8; ++Tick)
        {
            FSlateApplication::Get().Tick(ESlateTickType::All);
        }

        FDriveWindowSelector Selector;
        Selector.Title = Fixture->TargetTitle;
        TArray<FDriveElement> Elements;
        FString WindowTitle;
        FString ErrorCode;
        FString ErrorMessage;
        if (!FDriveEditorChrome::BuildElementList(Selector, Elements, WindowTitle, ErrorCode, ErrorMessage))
        {
            PinWrightTestSkip::SkipAssertions(Test, TEXT("fixture-window-not-enumerated"),
                FString::Printf(TEXT("The fixture window could not be walked: %s - %s"), *ErrorCode, *ErrorMessage));
            return nullptr;
        }
        for (const FDriveElement& Element : Elements)
        {
            // Skip the window's own title-bar buttons; the fixture button is the only other one.
            if (Element.Type == TEXT("SButton") && !Element.bGeometryStale
                && !Element.Handle.Contains(TEXT("SWindowTitleBar")))
            {
                Fixture->ButtonHandle = Element.Handle;
                break;
            }
        }
        if (Fixture->ButtonHandle.IsEmpty())
        {
            PinWrightTestSkip::SkipAssertions(Test, TEXT("fixture-button-not-painted"),
                TEXT("The fixture button was not listed with live geometry; this host did not paint the window."));
            return nullptr;
        }
        return Fixture;
    }

    enum class EPrep { Waiting, Ready, Skipped };

    // On a visible X desktop the window manager decides placement and stacking: mutter centered
    // both fixture windows and stacked the later, unfocused cover BELOW the focused target, so X
    // (whose window-under-cursor Slate routes by) had the target on top and the "covered" click
    // landed (#433). Move both windows once they are mapped (a move mutter honours), activate the
    // cover pager-style, and wait until X shows it on top and active at the button. With no X
    // window ids (offscreen) Slate's own order is all there is, and it already has the cover on top.
    EPrep PrepareCover(FAutomationTestBase& Test, FFixture& Fixture)
    {
        if (!Fixture.CoverWindow.IsValid())
        {
            return EPrep::Ready;
        }
        switch (Fixture.PrepStep)
        {
        case 0:
            Fixture.TargetWindow->MoveWindowTo(Fixture.TargetPosition);
            Fixture.CoverWindow->MoveWindowTo(Fixture.CoverPosition);
            Fixture.PrepFrame = GFrameCounter + 10;
            Fixture.PrepStep = 1;
            return EPrep::Waiting;
        case 1:
        {
            if (GFrameCounter < Fixture.PrepFrame)
            {
                return EPrep::Waiting;
            }
            const uint64 CoverX = FDriveOsInput::XWindowIdOf(Fixture.CoverWindow->GetNativeWindow());
            if (CoverX == 0 || FDriveOsInput::XWindowIdOf(Fixture.TargetWindow->GetNativeWindow()) == 0)
            {
                return EPrep::Ready;
            }
            FDriveOsInput::ActivateXWindow(CoverX);
            FDriveOsInput::RaiseXWindow(CoverX);
            Fixture.Deadline = FPlatformTime::Seconds() + 5.0;
            Fixture.PrepStep = 2;
            return EPrep::Waiting;
        }
        default:
        {
            const uint64 CoverX = FDriveOsInput::XWindowIdOf(Fixture.CoverWindow->GetNativeWindow());
            const FVector2D Center = FVector2D(Fixture.TargetWindow->GetPositionInScreen()) + FVector2D(Fixture.TargetWindow->GetSizeInScreen()) * 0.5;
            if (Fixture.PrepStep == 3)
            {
                return GFrameCounter < Fixture.PrepFrame ? EPrep::Waiting : EPrep::Ready;
            }
            if (FDriveOsInput::XActiveWindow() == CoverX && FDriveOsInput::IsXWindowOnTopAt(Center, CoverX))
            {
                // The editor's window-under-cursor cache did not follow a restack under a resting
                // pointer: after the same-rect cover was raised over it, the cache still named the
                // target (on a window leave LinuxApplication.cpp re-points it at SDL's mouse-focus
                // window, which had not moved), so Slate routed the click to the target.
                // Park the real pointer off both windows; the click's own warp then enters the
                // window X has on top, as a user's pointer arriving there would.
                FDriveInjectFailure MoveFailure;
                if (!FDriveOsInput::MoveTo(Fixture.TargetPosition - FVector2D(60.0, -100.0), MoveFailure))
                {
                    PinWrightTestSkip::SkipAssertions(Test, TEXT("pointer-not-parked"),
                        FString::Printf(TEXT("The real pointer could not be parked off the fixture: %s %s"), *MoveFailure.Code, *MoveFailure.Message));
                    return EPrep::Skipped;
                }
                Fixture.PrepFrame = GFrameCounter + 5;
                Fixture.PrepStep = 3;
                return EPrep::Waiting;
            }
            if (FPlatformTime::Seconds() > Fixture.Deadline)
            {
                PinWrightTestSkip::SkipAssertions(Test, TEXT("x-cover-not-observed"),
                    TEXT("The window manager never stacked the cover window over the target in X."));
                return EPrep::Skipped;
            }
            return EPrep::Waiting;
        }
        }
    }

    // Starts drive.click on the fixture's button; the response arrives on a later frame.
    // WindowIndex (when not INDEX_NONE) addresses the target by window_index instead of window_title.
    void StartClick(FAutomationTestBase& Test, FFixture& Fixture, bool bOsInput = false, int32 WindowIndex = INDEX_NONE)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("handle"), Fixture.ButtonHandle);
        if (bOsInput)
        {
            Payload->SetBoolField(TEXT("os_input"), true);
        }
        Payload->SetStringField(TEXT("surface"), TEXT("editor_chrome"));
        if (WindowIndex != INDEX_NONE)
        {
            Payload->SetNumberField(TEXT("window_index"), WindowIndex);
        }
        else
        {
            Payload->SetStringField(TEXT("window_title"), Fixture.TargetTitle);
        }
        Test.TestTrue(TEXT("drive.click handler found"),
            InvokeHandlerWithSharedCapture(TEXT("drive.click"), Payload, Fixture.Capture));
        Fixture.Deadline = FPlatformTime::Seconds() + 10.0;
    }

    // True once the response arrived or the wait expired (reported as an error).
    bool ResponseArrived(FAutomationTestBase& Test, const FFixture& Fixture)
    {
        if (Fixture.Capture->bWasCalled)
        {
            return true;
        }
        if (FPlatformTime::Seconds() > Fixture.Deadline)
        {
            Test.AddError(TEXT("drive.click never answered within 10 s."));
            return true;
        }
        return false;
    }
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FDriveClickOcclusionPoll, TFunction<bool()>, Poll);

bool FDriveClickOcclusionPoll::Update()
{
    return Poll();
}

// ============================================================================
// Failure direction: a covered target is refused, and nothing behind the cover is clicked.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDriveClickOccludedTargetIsRefusedTest,
    "PinWright.drive.click_occlusion.OccludedTargetIsRefused",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FDriveClickOccludedTargetIsRefusedTest::RunTest(const FString& Parameters)
{
    using namespace DriveClickOcclusionTest;

    TSharedPtr<FFixture> Fixture = BuildFixture(*this, /*bCovered=*/true);
    if (!Fixture.IsValid())
    {
        return true;
    }

    ADD_LATENT_AUTOMATION_COMMAND(FDriveClickOcclusionPoll([this, Fixture]() -> bool
    {
        if (!Fixture->bClickStarted)
        {
            const EPrep Prep = PrepareCover(*this, *Fixture);
            if (Prep == EPrep::Ready)
            {
                StartClick(*this, *Fixture);
                Fixture->bClickStarted = true;
            }
            return Prep == EPrep::Skipped;
        }
        if (!ResponseArrived(*this, *Fixture))
        {
            return false;
        }
        const FTestResponseCapture& Capture = *Fixture->Capture;
        TestFalse(TEXT("a click on a covered target is not reported as a success"), Capture.bSuccess);
        TestEqual(TEXT("the refusal is TARGET_OCCLUDED"), Capture.ErrorCode, FString(TEXT("TARGET_OCCLUDED")));
        TestEqual(TEXT("the covered button never received the click"), *Fixture->Clicks, 0);

        // The window named is whichever one the routing picked (the cover, or a window this host
        // stacks above both); what must hold is that it is not the target's own.
        FString Occluder;
        if (Capture.Result.IsValid() && Capture.Result->TryGetStringField(TEXT("occluding_window"), Occluder))
        {
            TestNotEqual(TEXT("the occluding window is not the target's own"), Occluder, Fixture->TargetTitle);
        }

        // E-no-verb-close-move-editor: the recovery names the verb that closes the occluder (it said
        // "close it" with no verb). A toast's recovery is editor.dismiss_notifications instead.
        FString OccluderType;
        FString Recovery;
        if (Capture.Result.IsValid() && Capture.Result->TryGetStringField(TEXT("occluding_window_type"), OccluderType)
            && OccluderType != TEXT("Notification"))
        {
            TestTrue(TEXT("the refusal carries a recovery"), Capture.Result->TryGetStringField(TEXT("recovery"), Recovery));
            TestTrue(TEXT("the recovery names editor.close_window"), Recovery.Contains(TEXT("editor.close_window {")));
            TestTrue(TEXT("the message names editor.close_window"), Capture.Message.Contains(TEXT("editor.close_window")));
        }
        return true;
    }));
    return true;
}

// ============================================================================
// Failure direction: a window stacked at the exact rect of a window addressed by window_index
// does not take the press (B-drive-chrome-click-hits-stacked-window).
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDriveClickStackedSameRectByIndexIsRefusedTest,
    "PinWright.drive.click_occlusion.StackedSameRectByIndexIsRefused",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FDriveClickStackedSameRectByIndexIsRefusedTest::RunTest(const FString& Parameters)
{
    using namespace DriveClickOcclusionTest;

    TSharedPtr<FFixture> Fixture = BuildFixture(*this, /*bCovered=*/true, /*bCoverSameRect=*/true);
    if (!Fixture.IsValid())
    {
        return true;
    }

    // Preconditions: both windows share one rect, and the target has a drive.list_windows index.
    if (!TestEqual(TEXT("the cover is stacked at the target's exact position"),
            FVector2D(Fixture->CoverWindow->GetPositionInScreen()), FVector2D(Fixture->TargetWindow->GetPositionInScreen()))
        || !TestEqual(TEXT("the cover has the target's exact size"),
            FVector2D(Fixture->CoverWindow->GetSizeInScreen()), FVector2D(Fixture->TargetWindow->GetSizeInScreen())))
    {
        return true;
    }
    ADD_LATENT_AUTOMATION_COMMAND(FDriveClickOcclusionPoll([this, Fixture]() -> bool
    {
        if (!Fixture->bClickStarted)
        {
            const EPrep Prep = PrepareCover(*this, *Fixture);
            if (Prep != EPrep::Ready)
            {
                return Prep == EPrep::Skipped;
            }
            // Resolved by title in the same frame as the click, which resolves window_index
            // synchronously, so a host toast opening later cannot shift the index under it.
            int32 TargetIndex = INDEX_NONE;
            for (const FDriveWindowInfo& Info : FDriveEditorChrome::ListWindows())
            {
                if (Info.Title == Fixture->TargetTitle)
                {
                    TargetIndex = Info.Index;
                }
            }
            if (!TestNotEqual(TEXT("drive.list_windows lists the target window"), TargetIndex, int32(INDEX_NONE)))
            {
                return true;
            }
            StartClick(*this, *Fixture, /*bOsInput=*/false, TargetIndex);
            Fixture->bClickStarted = true;
            return false;
        }
        if (!ResponseArrived(*this, *Fixture))
        {
            return false;
        }
        const FTestResponseCapture& Capture = *Fixture->Capture;
        TestFalse(TEXT("a press the stacked window would take is not reported as a settle outcome"), Capture.bSuccess);
        TestEqual(TEXT("the refusal is TARGET_OCCLUDED"), Capture.ErrorCode, FString(TEXT("TARGET_OCCLUDED")));
        TestEqual(TEXT("the addressed window's button never received the click"), *Fixture->Clicks, 0);

        // The refusal names the window that would have taken the press, never the addressed one.
        FString Occluder;
        TestTrue(TEXT("the refusal names the occluding window"),
            Capture.Result.IsValid() && Capture.Result->TryGetStringField(TEXT("occluding_window"), Occluder));
        TestNotEqual(TEXT("the occluding window is not the addressed one"), Occluder, Fixture->TargetTitle);
        return true;
    }));
    return true;
}

// ============================================================================
// Counterfactual: the same target without the cover is clicked exactly once.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDriveClickUncoveredTargetIsClickedTest,
    "PinWright.drive.click_occlusion.UncoveredTargetIsClicked",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FDriveClickUncoveredTargetIsClickedTest::RunTest(const FString& Parameters)
{
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this)) { return true; }
    using namespace DriveClickOcclusionTest;

    TSharedPtr<FFixture> Fixture = BuildFixture(*this, /*bCovered=*/false);
    if (!Fixture.IsValid())
    {
        return true;
    }

    StartClick(*this, *Fixture);
    ADD_LATENT_AUTOMATION_COMMAND(FDriveClickOcclusionPoll([this, Fixture]() -> bool
    {
        if (!ResponseArrived(*this, *Fixture))
        {
            return false;
        }
        const FTestResponseCapture& Capture = *Fixture->Capture;
        FString Occluder;
        if (!Capture.bSuccess && Capture.ErrorCode == TEXT("TARGET_OCCLUDED")
            && Capture.Result.IsValid() && Capture.Result->TryGetStringField(TEXT("occluding_window"), Occluder)
            && !Occluder.Contains(TEXT("PW_ClickOcclusion_")))
        {
            // A window this test does not own (the host's window manager stacked the unfocused
            // fixture under it) really does cover the button, so the refusal is correct here.
            PinWrightTestSkip::SkipAssertions(*this, TEXT("fixture-window-stacked-under-host-window"),
                FString::Printf(TEXT("The uncovered fixture sits under host window '%s'."), *Occluder));
            return true;
        }
        TestTrue(FString::Printf(TEXT("the uncovered click succeeds (error: %s %s)"), *Capture.ErrorCode, *Capture.Message),
            Capture.bSuccess);
        TestEqual(TEXT("the button received exactly one click"), *Fixture->Clicks, 1);
        return true;
    }));
    return true;
}

// ============================================================================
// os_input: this editor's own window over the target is refused before any X event.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDriveClickOsInputOwnWindowIsRefusedTest,
    "PinWright.drive.click_occlusion.OsInputOwnWindowIsRefused",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FDriveClickOsInputOwnWindowIsRefusedTest::RunTest(const FString& Parameters)
{
    using namespace DriveClickOcclusionTest;

    FString Unavailable;
    if (!FDriveOsInput::IsAvailable(Unavailable))
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-x-display"),
            FString::Printf(TEXT("os_input is unavailable on this host: %s"), *Unavailable));
        return true;
    }

    TSharedPtr<FFixture> Fixture = BuildFixture(*this, /*bCovered=*/true);
    if (!Fixture.IsValid())
    {
        return true;
    }

    ADD_LATENT_AUTOMATION_COMMAND(FDriveClickOcclusionPoll([this, Fixture]() -> bool
    {
        if (!Fixture->bClickStarted)
        {
            const EPrep Prep = PrepareCover(*this, *Fixture);
            if (Prep == EPrep::Ready)
            {
                StartClick(*this, *Fixture, /*bOsInput=*/true);
                Fixture->bClickStarted = true;
            }
            return Prep == EPrep::Skipped;
        }
        if (!ResponseArrived(*this, *Fixture))
        {
            return false;
        }
        const FTestResponseCapture& Capture = *Fixture->Capture;
        // The pointer-grab gate runs before the occlusion gates, so a foreign grab refuses first.
        FDriveOsInput::FGrabState Grabs;
        if (Capture.ErrorCode == TEXT("POINTER_GRABBED") && FDriveOsInput::ProbeGrabs(Grabs)
            && Grabs.bPointerGrabbed && !Grabs.bHeldByThisEditor.Get(true))
        {
            PinWrightTestSkip::SkipAssertions(*this, TEXT("x-grab-already-held"),
                FString::Printf(TEXT("another X client holds a pointer grab on this display, so os_input refused before the occlusion gate: %s"), *Capture.Message));
            return true;
        }
        TestFalse(TEXT("an os_input click on a covered target is not reported as a success"), Capture.bSuccess);
        TestEqual(TEXT("the refusal is TARGET_OCCLUDED"), Capture.ErrorCode, FString(TEXT("TARGET_OCCLUDED")));
        TestEqual(TEXT("the covered button never received the click"), *Fixture->Clicks, 0);

        // The own-window gate names the Slate window; the X gate (another process) would add a pid.
        FString Occluder;
        TestTrue(TEXT("the refusal names the occluding window"),
            Capture.Result.IsValid() && Capture.Result->TryGetStringField(TEXT("occluding_window"), Occluder));
        TestEqual(TEXT("the occluder is the fixture's cover window"), Occluder, Fixture->CoverTitle);
        TestFalse(TEXT("refused by this editor's window order, not by the foreign-X-window gate"),
            Capture.Result.IsValid() && Capture.Result->HasField(TEXT("occluding_pid")));
        return true;
    }));
    return true;
}
