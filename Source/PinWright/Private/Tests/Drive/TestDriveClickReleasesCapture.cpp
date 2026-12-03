// Copyright (c) 2026 Alexander Penkin. MIT License.

// A synthetic click must end the way a real one does: its release reports the button up.
// FDriveInput::ClickAt (drive.click, editor.simulate_input mouse_click) built both events from
// FSlateApplication::GetPressedMouseButtons() as it stood before each event, so the press listed
// no button and the release still listed the clicked one. A widget that captures the mouse on
// press and lets go only when no button is held, which is what FSceneViewport::OnMouseButtonUp
// does for a game viewport, then kept the capture, and the next click on a widget drawn over the
// viewport went to the viewport instead.
//
// The probe below follows that same rule in a fixture window, so the failure direction is the
// probe still holding the capture after ClickAt.

#include "Misc/AutomationTest.h"

#include "Handlers/Drive/DriveInput.h"
#include "Handlers/Drive/DriveTypes.h"
#include "Tests/TestSkipReporting.h"

#include "Framework/Application/SlateApplication.h"
#include "Misc/Guid.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SWindow.h"

namespace DriveClickReleaseCaptureTest
{
    // Captures on press; releases only when the release reports no button held.
    class SCaptureProbe : public SLeafWidget
    {
    public:
        SLATE_BEGIN_ARGS(SCaptureProbe) {}
        SLATE_END_ARGS()

        void Construct(const FArguments&) {}

        bool bSawDown = false;
        bool bSawUp = false;
        bool bDownReportedHeld = false;
        bool bUpReportedHeld = false;

        virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(200.0, 120.0); }

        virtual int32 OnPaint(const FPaintArgs&, const FGeometry&, const FSlateRect&,
            FSlateWindowElementList&, int32 LayerId, const FWidgetStyle&, bool) const override
        {
            return LayerId;
        }

        virtual FReply OnMouseButtonDown(const FGeometry&, const FPointerEvent& Event) override
        {
            bSawDown = true;
            bDownReportedHeld = Event.IsMouseButtonDown(Event.GetEffectingButton());
            return FReply::Handled().CaptureMouse(SharedThis(this));
        }

        virtual FReply OnMouseButtonUp(const FGeometry&, const FPointerEvent& Event) override
        {
            bSawUp = true;
            bUpReportedHeld = Event.IsMouseButtonDown(EKeys::LeftMouseButton)
                || Event.IsMouseButtonDown(EKeys::RightMouseButton)
                || Event.IsMouseButtonDown(EKeys::MiddleMouseButton);
            FReply Reply = FReply::Handled();
            if (!bUpReportedHeld)
            {
                Reply.ReleaseMouseCapture();
            }
            return Reply;
        }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDriveClickReleasesCaptureTest,
    "PinWright.drive.click_release.ReleaseReportsTheButtonUp",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FDriveClickReleasesCaptureTest::RunTest(const FString& Parameters)
{
    using namespace DriveClickReleaseCaptureTest;

    if (!FSlateApplication::IsInitialized())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("slate_not_initialized"),
            TEXT("FSlateApplication is not initialized; the click fixture cannot be built."));
        return true;
    }
    FSlateApplication& SlateApp = FSlateApplication::Get();

    // Clear of every window this editor already shows, so no host window holds the probe's center.
    TArray<TSharedRef<SWindow>> Visible;
    SlateApp.GetAllVisibleWindowsOrdered(Visible);
    double ClearX = 420.0;
    for (const TSharedRef<SWindow>& Other : Visible)
    {
        ClearX = FMath::Max(ClearX, FVector2D(Other->GetPositionInScreen()).X + FVector2D(Other->GetSizeInScreen()).X + 80.0);
    }

    const TSharedRef<SCaptureProbe> Probe = SNew(SCaptureProbe);
    const TSharedRef<SWindow> Window = SNew(SWindow)
        .Title(FText::FromString(FString::Printf(TEXT("PW_ClickRelease_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits))))
        .ScreenPosition(FVector2D(ClearX, 320.0))
        .ClientSize(FVector2D(320.0f, 200.0f))
        .FocusWhenFirstShown(false)
        .IsTopmostWindow(true)
        .SupportsMaximize(false)
        .SupportsMinimize(false);
    Window->SetContent(Probe);
    SlateApp.AddWindow(Window, /*bShowImmediately=*/true);
    ON_SCOPE_EXIT
    {
        if (Probe->HasMouseCapture())
        {
            SlateApp.ReleaseAllPointerCapture();
        }
        SlateApp.RequestDestroyWindow(Window);
        SlateApp.Tick(ESlateTickType::All);
    };

    // Paints the window, which is what puts the probe in its hit-test grid.
    for (int32 Tick = 0; Tick < 8; ++Tick)
    {
        SlateApp.Tick(ESlateTickType::All);
    }

    const FVector2D Center = Probe->GetTickSpaceGeometry().GetAbsolutePositionAtCoordinates(FVector2D(0.5, 0.5));
    TestTrue(TEXT("ClickAt injects"), FDriveInput::ClickAt(Center, EDriveMouseButton::Left));

    if (!Probe->bSawDown)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("fixture-probe-not-hit"),
            FString::Printf(TEXT("The press at (%.0f, %.0f) did not reach the fixture probe; this host did not route the click into the fixture window."), Center.X, Center.Y));
        return true;
    }
    TestTrue(TEXT("the press reports the clicked button held"), Probe->bDownReportedHeld);
    TestTrue(TEXT("the release reaches the captor"), Probe->bSawUp);
    TestFalse(TEXT("the release reports no button held"), Probe->bUpReportedHeld);
    TestFalse(TEXT("the probe no longer holds the mouse capture"), Probe->HasMouseCapture());
    return true;
}
