// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Handlers/HandlerRegistration.h"
#include "Handlers/ParamSpec.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ErrorCodes.h"

#include "Handlers/Drive/DriveActionCommon.h"
#include "Handlers/Drive/DriveGameInput.h"
#include "Handlers/Drive/DriveHandlerCommon.h"
#include "Handlers/Drive/DriveInput.h"
#include "Handlers/Drive/DriveLiveResolver.h"
#include "Handlers/Drive/DriveOsGesture.h"
#include "Handlers/Drive/DriveOsInput.h"
#include "Handlers/Drive/DriveWebHandlers.h"

#include "Dom/JsonObject.h"
#include "InputCoreTypes.h"

// Web surface: all six drive.* action verbs (click / type / scroll / drag / hover / key)
// branch to the asynchronous FDriveWebHandlers path (CEF DOM round-trip + the web settle
// model) when surface=web. On the game/editor surfaces they stay on the synchronous
// FDriveActionCommon::RunAction settle path below. Web drag is DOM-element-to-element, so
// surface=web requires a to_handle (the coordinate to_x/to_y release point is game/editor only).
//
// The six asynchronous drive.* ACTION verbs. Each parses only its own input
// params and hands the right injection lambda to FDriveActionCommon::RunAction,
// which owns the re-resolve / settle / async-resolve flow. All of them also
// accept the common settle params (stable_ticks, quiet_budget_ms,
// settle_budget_ms, timeout_ms), an optional wait_for condition, the observe mode,
// full_diff, and include_journal / mark_cap / journal_since — those are read
// inside RunAction, so they are listed here for discovery only.
//
// DEFAULT RESPONSE SHAPE (compact): { outcome, changed, settled, condition_met,
// elapsed_ms, ticks, diff: <summary>, journal? }. observe defaults to none so no
// full element list / screenshot rides back unasked, and diff defaults to the compact
// summary (counts + 15-handle samples). observe=list / list+screenshot re-adds the
// observation; full_diff=true swaps the summary for the complete handle lists.

// Reusable settle/observe param descriptors so each verb's RPC_PARAMS stays
// focused on its own input. Expands to a comma-separated FParamSpec list inside
// the variadic RPC_PARAMS(...). RunAction reads these from Ctx; they are declared
// here for discovery only. Includes the editor-chrome window selector
// (window_title/title, window_index/index) that RunAction -> ParseWindowSelector
// consumes, so the dispatcher's param allowlist accepts a windowed action verb.
#define DRIVE_COMMON_ACTION_PARAMS \
    RPC_PARAM_DEF("surface", "string", "Surface to act on: game | editor_chrome | web | auto (default auto -> game).", "auto"), \
    RPC_PARAM_OPT("instance_name", "string", "Live UMG root selector: substring-matched against the backing widget name."), \
    RPC_PARAM_OPT("root_index", "integer", "Live UMG root selector: the Nth root (0-based). Takes precedence over instance_name."), \
    DRIVE_WORLD_SELECTOR_PARAM, \
    DRIVE_BROWSER_SELECTOR_PARAM, \
    DRIVE_WINDOW_SELECTOR_PARAMS, \
    RPC_PARAM_DEF("stable_ticks", "number", "Consecutive stable ticks required before the UI is considered settled (default 2).", "2"), \
    RPC_PARAM_DEF("quiet_budget_ms", "number", "Budget for the no-change phase before reporting a clean quiet, in ms (default 500).", "500"), \
    RPC_PARAM_DEF("settle_budget_ms", "number", "Budget for the overall settle phase, in ms (default 1500). A change seen late still gets stable_ticks more ticks, up to twice this budget.", "1500"), \
    RPC_PARAM_DEF("timeout_ms", "number", "Timeout for an explicit wait_for condition, in ms (default 5000).", "5000"), \
    RPC_PARAM_OPT("wait_for", "object", "Optional condition to wait for after the action instead of settle-on-change (same closed key set as drive.wait_for's condition)."), \
    RPC_PARAM_DEF("observe", "string", "Observation detail in the response: none | list | list+screenshot (default none -> compact result with no full element list/screenshot).", "none"), \
    RPC_PARAM_DEF("full_diff", "boolean", "Return the full appeared/disappeared/changed handle lists instead of the compact diff summary (default false).", "false"), \
    RPC_PARAM_DEF("include_journal", "boolean", "Attach a top-level journal delta since journal_since (default false).", "false"), \
    RPC_PARAM_DEF("mark_cap", "number", "Max interactables given a visible mark in the observation screenshot (default 50).", "50"), \
    RPC_PARAM_DEF("journal_since", "number", "Cursor to read journal from when include_journal is set (default 0).", "0")

// The os_input opt-in, declared only on the verbs that implement it (drive.click, drive.hover,
// drive.drag, drive.type, drive.key) so the dispatcher's allowlist refuses it everywhere else
// (drive.scroll).
#define DRIVE_OS_INPUT_PARAM \
    RPC_PARAM_DEF("os_input", "boolean", \
        "Inject through the OS instead of Slate: real X11/XTEST pointer events, so the input " \
        "traverses SDL mouse confinement (LockOnCapture) and relative mode the way a human's " \
        "mouse does, and nothing forces the Slate inactive-input flag (default false). " \
        "Linux/X11 and Windows (SendInput, input_path os_win32; the editor is brought to the " \
        "foreground before a press, FOREGROUND_LOCKED when Windows refuses) — INVALID_ARGUMENT " \
        "elsewhere, when no X display can be opened, or in an offscreen / nullrhi / commandlet " \
        "editor with no visible window. " \
        "TARGET_OCCLUDED, with nothing injected, when another window of this editor is on top " \
        "at the target by Slate's window order or, on X11, by X's stacking (occluding_window / " \
        "occluding_window_type; a PIE game-viewport window there is raised over instead, " \
        "pressing once X stacks the target's X window on top, ~1s at most, else raise_attempted), or " \
        "the top X window there belongs to another process (occluding_window / occluding_pid). " \
        "Serialized per X display across editors: OS_INPUT_BUSY (holder_pid) when another " \
        "injection holds the display for >5s; drive.click / drive.drag refuse with POINTER_MOVED, unpressed, " \
        "when the real pointer is not on the target right before the press. " \
        "POINTER_GRABBED (held_by_this_editor; grab_window names this editor's grabbing window; " \
        "holder_pid / holder_cmdline from the Xorg " \
        "grab dump, null when unreadable; holder_dump_age_s, as one dump is reused for 30s), " \
        "with nothing injected, while any X client " \
        "holds a pointer grab (drive.input_state os_grab shows it); a stale SDL relative mode on " \
        "this editor's focused window (the engine reports no high-precision mouse) is cleared instead. " \
        "A press (click, drag) of a target with an X window first waits, ~1s, until it is the " \
        "active window (a menu: its parent) with SDL keyboard focus, activating it only while " \
        "this editor is the focused application: INPUT_FAILED (target_window_id, " \
        "active_window_id, sdl_focus, recovery), nothing pressed, when it does not become " \
        "active; then moves the pointer in and waits ~1s for the editor to report it inside: " \
        "INPUT_FAILED, nothing pressed, when it does not; drive.click also refuses INPUT_FAILED " \
        "when the active window changes during the motion. Hover skips the active wait. " \
        "drive.type / drive.key send real key events instead (XTEST / SendInput); any focusing " \
        "click stays Slate's. Every key press first checks that the keyboard focus is this " \
        "editor's (X input focus on a window with this editor's _NET_WM_PID and no other client's " \
        "keyboard grab; Windows: the foreground window): TARGET_NOT_FOCUSED (focus_window_id, " \
        "focus_window, focus_pid, keyboard_grabbed, typed, not_typed, recovery) otherwise, and a " \
        "pressed key is always released. On X11 a character or key is pressed in whichever XKB " \
        "layout group carries it (the group locked for it, the user's group and Caps Lock restored " \
        "after; the keymap is never changed), so Cyrillic text types under a Latin layout and " \
        "ctrl+A selects all under a Cyrillic one; text with a character on no group is refused " \
        "INVALID_ARGUMENT (untypable) before any key. Windows types text as Unicode characters " \
        "(KEYEVENTF_UNICODE) and keys as virtual keys. ~8ms per key. " \
        "Blocks the editor for ~0.5s while the motion " \
        "path and button hold are paced. The response's input_path reports which path ran; " \
        "os_input results carry session (x11 | wayland), and on wayland (XWayland, delivery " \
        "unverified) a warning.", \
        "false")

namespace DriveActionHandlersLocal
{
    // Read the os_input opt-in and, when set, gate it on OS injection actually being
    // available on this host. Returns false AFTER sending the error when the caller asked
    // for a path this build/session cannot take — refusing up front rather than letting the
    // injection fail later as an opaque INPUT_FAILED.
    bool ResolveOsInput(FHandlerContext& Ctx, bool& bOutOsInput)
    {
        bOutOsInput = Ctx.GetBool(TEXT("os_input"), false);
        FString Error;
        if (bOutOsInput && !FDriveOsInput::IsAvailable(Error))
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, Error);
            return false;
        }
        return true;
    }

    // Parse a "+"/space/comma-separated modifier token list (shift/ctrl/alt/cmd).
    EDriveModifierKeys ParseModifiers(const FString& Spec)
    {
        EDriveModifierKeys Result = EDriveModifierKeys::None;
        if (Spec.IsEmpty())
        {
            return Result;
        }

        TArray<FString> Tokens;
        Spec.ParseIntoArray(Tokens, TEXT("+"), /*CullEmpty=*/true);
        if (Tokens.Num() <= 1)
        {
            // Fall back to whitespace/comma separators.
            Tokens.Reset();
            Spec.ParseIntoArrayWS(Tokens, TEXT(","), /*CullEmpty=*/true);
        }

        for (FString Token : Tokens)
        {
            Token.TrimStartAndEndInline();
            if (Token.Equals(TEXT("shift"), ESearchCase::IgnoreCase)) { Result |= EDriveModifierKeys::Shift; }
            else if (Token.Equals(TEXT("ctrl"), ESearchCase::IgnoreCase) || Token.Equals(TEXT("control"), ESearchCase::IgnoreCase)) { Result |= EDriveModifierKeys::Ctrl; }
            else if (Token.Equals(TEXT("alt"), ESearchCase::IgnoreCase)) { Result |= EDriveModifierKeys::Alt; }
            else if (Token.Equals(TEXT("cmd"), ESearchCase::IgnoreCase) || Token.Equals(TEXT("meta"), ESearchCase::IgnoreCase) || Token.Equals(TEXT("win"), ESearchCase::IgnoreCase)) { Result |= EDriveModifierKeys::Cmd; }
        }
        return Result;
    }

    EDriveKeyAction ParseKeyAction(const FString& Token)
    {
        if (Token.Equals(TEXT("down"), ESearchCase::IgnoreCase)) { return EDriveKeyAction::Down; }
        if (Token.Equals(TEXT("up"), ESearchCase::IgnoreCase))   { return EDriveKeyAction::Up; }
        return EDriveKeyAction::Press;
    }
}

using namespace DriveActionHandlersLocal;

// ============================================================================
// drive.click — move to an element's center and inject a mouse-button click.
// ============================================================================
REGISTER_RPC_HANDLER("drive.click", "drive",
    "Click a live UI element by handle (re-resolves the target, then settles before responding).",
    RPC_PARAMS(
        RPC_PARAM_REQ("handle", "string", "Handle of the element to click (from a drive.observe element)."),
        RPC_PARAM_DEF("button", "string", "Mouse button: left | right | middle (default left).", "left"),
        DRIVE_OS_INPUT_PARAM,
        DRIVE_COMMON_ACTION_PARAMS
    ))
{
    FString Handle;
    if (!Ctx.RequireString(TEXT("handle"), Handle)) return true;

    if (FDriveHandlerCommon::ResolveSurface(Ctx) == EDriveSurface::Web)
    {
        FDriveWebHandlers::ClickWeb(Ctx);
        return true;
    }

    bool bOsInput = false;
    if (!ResolveOsInput(Ctx, bOsInput)) return true;

    const EDriveMouseButton Button = FDriveInput::ParseMouseButton(Ctx.GetString(TEXT("button"), TEXT("left")));
    FDriveActionCommon::RunAction(Ctx, Handle,
        [Button, bOsInput](const FVector2D& Center, FDriveInjectFailure& Failure)
        {
            if (bOsInput)
            {
                return FDriveOsInput::ClickAt(Center, Button, Failure);
            }
            return FDriveInput::ClickAt(Center, Button);
        },
        bOsInput ? FDriveOsInput::InputPathLabel() : TEXT("slate"));
    return true;
}

// ============================================================================
// drive.hover — dispatch a real mouse-move to an element's center so hover fires.
// ============================================================================
REGISTER_RPC_HANDLER("drive.hover", "drive",
    "Hover a live UI element by handle (mouse-move to its center, then settle).",
    RPC_PARAMS(
        RPC_PARAM_REQ("handle", "string", "Handle of the element to hover."),
        DRIVE_OS_INPUT_PARAM,
        DRIVE_COMMON_ACTION_PARAMS
    ))
{
    FString Handle;
    if (!Ctx.RequireString(TEXT("handle"), Handle)) return true;

    if (FDriveHandlerCommon::ResolveSurface(Ctx) == EDriveSurface::Web)
    {
        FDriveWebHandlers::HoverWeb(Ctx);
        return true;
    }

    bool bOsInput = false;
    if (!ResolveOsInput(Ctx, bOsInput)) return true;

    FDriveActionCommon::RunAction(Ctx, Handle,
        [bOsInput](const FVector2D& Center, FDriveInjectFailure& Failure)
        {
            if (bOsInput)
            {
                return FDriveOsInput::MoveTo(Center, Failure);
            }
            return FDriveInput::HoverAt(Center);
        },
        bOsInput ? FDriveOsInput::InputPathLabel() : TEXT("slate"), nullptr, /*bPress=*/false);
    return true;
}

// ============================================================================
// drive.scroll — inject a mouse-wheel event at an element's center.
// ============================================================================
REGISTER_RPC_HANDLER("drive.scroll", "drive",
    "Scroll over a live UI element by handle (mouse-wheel at its center, then settle).",
    RPC_PARAMS(
        RPC_PARAM_REQ("handle", "string", "Handle of the element to scroll over."),
        RPC_PARAM_DEF("delta", "number", "Wheel delta; positive scrolls up (default 1).", "1"),
        DRIVE_COMMON_ACTION_PARAMS
    ))
{
    FString Handle;
    if (!Ctx.RequireString(TEXT("handle"), Handle)) return true;

    if (FDriveHandlerCommon::ResolveSurface(Ctx) == EDriveSurface::Web)
    {
        FDriveWebHandlers::ScrollWeb(Ctx);
        return true;
    }

    const float Delta = static_cast<float>(Ctx.GetNumber(TEXT("delta"), 1.0));
    FDriveActionCommon::RunAction(Ctx, Handle,
        [Delta](const FVector2D& Center, FDriveInjectFailure&) { return FDriveInput::ScrollAt(Center, Delta); });
    return true;
}

// ============================================================================
// drive.type — focus an element (click its center) then type a string into it.
// ============================================================================
REGISTER_RPC_HANDLER("drive.type", "drive",
    "Type text into a live UI element by handle (clicks to focus, then types, then settles).",
    RPC_PARAMS(
        RPC_PARAM_REQ("handle", "string", "Handle of the input element to type into."),
        RPC_PARAM_REQ("text", "string", "Text to type one character at a time."),
        DRIVE_OS_INPUT_PARAM,
        DRIVE_COMMON_ACTION_PARAMS
    ))
{
    FString Handle;
    if (!Ctx.RequireString(TEXT("handle"), Handle)) return true;
    FString Text;
    if (!Ctx.RequireString(TEXT("text"), Text)) return true;

    if (FDriveHandlerCommon::ResolveSurface(Ctx) == EDriveSurface::Web)
    {
        FDriveWebHandlers::TypeWeb(Ctx);
        return true;
    }

    bool bOsInput = false;
    if (!ResolveOsInput(Ctx, bOsInput)) return true;

    // Keys and characters go to whatever holds keyboard focus, so type only once the target holds
    // it. A field already focused is not clicked again: the click would clear a ctrl+A selection
    // and move the caret. A click that left focus on another widget is refused, not typed into it.
    // With os_input the focusing click stays Slate's, because the focus check after it must see its
    // effect in the same call; the characters are real key events.
    FDriveActionCommon::RunAction(Ctx, Handle,
        [Text, Handle, bOsInput](const FVector2D& Center, const TSharedPtr<SWidget>& Target, FDriveInjectFailure& Failure)
        {
            if (!Target.IsValid())
            {
                Failure.Code = ErrorCodes::ERR_TARGET_CHANGED;
                Failure.Message = FString::Printf(TEXT("Element '%s' is no longer live; nothing was typed."), *Handle);
                return false;
            }
            FString Focused;
            if (!FDriveInput::FocusForKeyboard(Target.ToSharedRef(), Center, Focused))
            {
                Failure.Code = ErrorCodes::ERR_TARGET_NOT_FOCUSED;
                Failure.Message = FString::Printf(
                    TEXT("Clicking element '%s' did not give it keyboard focus (focus is on %s), so nothing was typed. Something over the field takes the click, or the element is not a text input; drive.input_state shows the focused widget."),
                    *Handle, Focused.IsEmpty() ? TEXT("no widget") : *Focused);
                Failure.Details = MakeShared<FJsonObject>();
                Failure.Details->SetStringField(TEXT("handle"), Handle);
                Failure.Details->SetStringField(TEXT("focused_widget"), Focused);
                return false;
            }
            return bOsInput ? FDriveOsInput::TypeText(Text, Failure) : FDriveInput::TypeString(Text);
        },
        bOsInput ? FDriveOsInput::InputPathLabel() : nullptr, nullptr, /*bPress=*/true, /*bKeyboard=*/true);
    return true;
}

// ============================================================================
// drive.key — inject a key event (optionally focusing an element first).
// ============================================================================
REGISTER_RPC_HANDLER("drive.key", "drive",
    "Inject a key event to the focused widget; with a handle, clicks it to focus first.",
    RPC_PARAMS(
        RPC_PARAM_REQ("key", "string", "Key name to inject (e.g. Enter, Escape, A, SpaceBar)."),
        RPC_PARAM_OPT("handle", "string", "Optional element to click for focus before the key."),
        RPC_PARAM_OPT("modifiers", "string", "Modifier keys to hold, e.g. \"ctrl+shift\" (shift/ctrl/alt/cmd)."),
        RPC_PARAM_DEF("action", "string", "Key edge: press | down | up (default press).", "press"),
        DRIVE_OS_INPUT_PARAM,
        DRIVE_COMMON_ACTION_PARAMS
    ))
{
    FString KeyName;
    if (!Ctx.RequireString(TEXT("key"), KeyName)) return true;

    if (FDriveHandlerCommon::ResolveSurface(Ctx) == EDriveSurface::Web)
    {
        // Web key names are DOM key strings (e.g. "ArrowDown"), not FKeys, so branch before the
        // native FKey validation below; the bridge maps the key DOM-side.
        FDriveWebHandlers::KeyWeb(Ctx);
        return true;
    }

    const FKey Key(*KeyName);
    if (!EKeys::GetKeyDetails(Key).IsValid())
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_KEY,
            FString::Printf(TEXT("Unknown key name '%s'."), *KeyName));
        return true;
    }

    bool bOsInput = false;
    if (!ResolveOsInput(Ctx, bOsInput)) return true;

    const EDriveModifierKeys Modifiers = ParseModifiers(Ctx.GetString(TEXT("modifiers")));
    const EDriveKeyAction Action = ParseKeyAction(Ctx.GetString(TEXT("action"), TEXT("press")));

    // Handle is optional: when present we click to focus, when absent the key goes
    // to the currently focused widget. RunAction is told whether to expect a target.
    const FString Handle = Ctx.GetString(TEXT("handle"));
    const bool bHasHandle = !Handle.IsEmpty();

    // A chord's modifiers always reach Slate as key events and event flags; whether the platform
    // modifier state (FSlateApplication::GetModifierKeys) held them too is read back at the key's
    // down edge and reported, because handlers that read only that state see a bare key without it.
    // Real key events (os_input) reach Slate only on a later pump, so there is nothing to read back.
    const bool bReportPlatformModifiers =
        !bOsInput && Modifiers != EDriveModifierKeys::None && Action != EDriveKeyAction::Up;
    // On the game surface the Slate key is checked against the player's UPlayerInput: the key
    // goes wherever Slate focus is, so a success alone does not say gameplay bindings saw it.
    // Real key events (os_input) arrive on a later pump, so they cannot be measured here.
    const bool bReportPlayerInput = !bOsInput && FDriveHandlerCommon::ResolveSurface(Ctx) == EDriveSurface::Game;
    const FString WorldSelector = Ctx.GetString(TEXT("world"));
    const TSharedPtr<FJsonObject> InjectFields = (bReportPlatformModifiers || bReportPlayerInput)
        ? TSharedPtr<FJsonObject>(MakeShared<FJsonObject>()) : nullptr;

    FDriveActionCommon::RunAction(Ctx, Handle,
        [Key, Modifiers, Action, bHasHandle, InjectFields, bOsInput, bReportPlatformModifiers, bReportPlayerInput, WorldSelector]
        (const FVector2D& Center, FDriveInjectFailure& Failure)
        {
            if (bHasHandle)
            {
                FDriveInput::ClickAt(Center);
            }
            if (bOsInput)
            {
                return FDriveOsInput::SendKey(Key, Modifiers, Action, Failure);
            }
            FDriveGameInputTarget Player;
            FString UnusedCode;
            FString UnusedMessage;
            const EInputEvent Edge = Action == EDriveKeyAction::Up ? IE_Released : IE_Pressed;
            const int32 QueuedBefore = bReportPlayerInput
                && FDriveGameInput::ResolveTarget(WorldSelector, Player, UnusedCode, UnusedMessage)
                ? FDriveGameInput::CountQueuedKeyEvents(Player, Key, Edge) : INDEX_NONE;
            bool bPlatformHeld = false;
            const bool bInjected = FDriveInput::PressKey(Key, Modifiers, Action, &bPlatformHeld);
            // Slate dispatch is synchronous, so the player's queue already holds the key if it
            // got there; its next tick drains the queue, so this is the only moment to read it.
            if (bInjected && QueuedBefore != INDEX_NONE)
            {
                const bool bReached = FDriveGameInput::CountQueuedKeyEvents(Player, Key, Edge) > QueuedBefore;
                InjectFields->SetBoolField(TEXT("reached_player_input"), bReached);
                if (!bReached)
                {
                    const FString World = Player.PieInstance != INDEX_NONE
                        ? FString::Printf(TEXT("pie:%d"), Player.PieInstance)
                        : FString(Player.NetMode == NM_Client ? TEXT("client") : TEXT("server"));
                    InjectFields->SetStringField(TEXT("hint"), FString::Printf(
                        TEXT("The key went to the widget holding Slate keyboard focus (%s) and did not reach the UPlayerInput of the player in world '%s', so that player's input mappings and gameplay bindings did not see it. drive.key is the UI keystroke. For a gameplay key use editor.simulate_input {type:\"key_press\" (or key_down/key_up), key, target:\"game\", world}, which moves focus to the game viewport and reports delivery."),
                        *FDriveGameInput::DescribeKeyboardFocus(), *World));
                }
            }
            if (bReportPlatformModifiers)
            {
                InjectFields->SetBoolField(TEXT("modifiers_platform_held"), bPlatformHeld);
                if (!bPlatformHeld)
                {
                    InjectFields->SetStringField(TEXT("warning"),
                        TEXT("The modifiers reached Slate as key events and event flags, but the platform modifier state (FSlateApplication::GetModifierKeys) did not hold them: this platform application keeps its own state (Windows) or has none (Linux -RenderOffScreen). Handlers that read only that state, such as the PIE Shift+F1 mouse release, saw a bare key."));
                }
            }
            return bInjected;
        }, bOsInput ? FDriveOsInput::InputPathLabel() : nullptr, InjectFields, /*bPress=*/true, /*bKeyboard=*/true);
    return true;
}

// ============================================================================
// drive.drag — press at one element's center, drag to a second point, release.
// ============================================================================
REGISTER_RPC_HANDLER("drive.drag", "drive",
    "Drag from one live UI element to a second element or absolute point, then settle.",
    RPC_PARAMS(
        RPC_PARAM_REQ("handle", "string", "Handle of the element to drag from (the press point)."),
        RPC_PARAM_OPT("to_handle", "string", "Handle of the element to drag to; its center is the release point."),
        RPC_PARAM_OPT("to_x", "number", "Absolute screen X of the release point (used with to_y when to_handle is absent)."),
        RPC_PARAM_OPT("to_y", "number", "Absolute screen Y of the release point (used with to_x when to_handle is absent)."),
        RPC_PARAM_DEF("duration_ms", "number", "Drag duration spreading the interpolated moves, in ms (default 200).", "200"),
        DRIVE_OS_INPUT_PARAM,
        DRIVE_COMMON_ACTION_PARAMS
    ))
{
    FString FromHandle;
    if (!Ctx.RequireString(TEXT("handle"), FromHandle)) return true;

    if (FDriveHandlerCommon::ResolveSurface(Ctx) == EDriveSurface::Web)
    {
        // Web drag is DOM-element-to-element; DragWeb parses to_handle itself (to_x/to_y are
        // game/editor-only) and rejects a missing to_handle with INVALID_ARGUMENT.
        FDriveWebHandlers::DragWeb(Ctx);
        return true;
    }

    // Resolve the release point: a to_handle's live center, or literal to_x/to_y.
    FVector2D ToPoint = FVector2D::ZeroVector;
    const FString ToHandle = Ctx.GetString(TEXT("to_handle"));
    const TSharedPtr<FJsonObject>& Payload = Ctx.GetRawPayload();
    const bool bHasToCoords = Payload.IsValid()
        && Payload->HasField(TEXT("to_x")) && Payload->HasField(TEXT("to_y"));

    if (!ToHandle.IsEmpty())
    {
        const FDriveRootSelector Selector = FDriveHandlerCommon::ParseRootSelector(Ctx);
        const FDriveResolveResult Resolved = FDriveLiveResolver::ResolveHandle(Selector, ToHandle);
        if (Resolved.Status != EDriveResolveStatus::Found)
        {
            const TCHAR* Code = Resolved.Status == EDriveResolveStatus::Ambiguous
                ? ErrorCodes::ERR_TARGET_AMBIGUOUS
                : (Resolved.Status == EDriveResolveStatus::NotFound
                    ? ErrorCodes::ERR_TARGET_NOT_FOUND
                    : nullptr);
            // NoLiveUi carries the resolver's own specific code/message.
            Ctx.SendError(Code ? FString(Code) : Resolved.ErrorCode,
                Resolved.ErrorMessage.IsEmpty()
                    ? FString::Printf(TEXT("Could not resolve to_handle '%s'."), *ToHandle)
                    : Resolved.ErrorMessage);
            return true;
        }

        // The release target must pass the same gate as the press target (RunAction applies it
        // below). Without it a stale element's zeroed rect makes "its center" desktop (0,0), so
        // the drag would silently release in the corner of the screen instead of refusing.
        if (!FDriveActionCommon::IsActionable(Resolved.Element))
        {
            Ctx.SendError(ErrorCodes::ERR_TARGET_CHANGED,
                FString::Printf(
                    TEXT("Release target '%s' is no longer actionable (visible=%s, enabled=%s, geometry_stale=%s)."),
                    *ToHandle,
                    Resolved.Element.bVisible ? TEXT("true") : TEXT("false"),
                    Resolved.Element.bEnabled ? TEXT("true") : TEXT("false"),
                    Resolved.Element.bGeometryStale ? TEXT("true") : TEXT("false")));
            return true;
        }

        ToPoint = Resolved.Element.AbsolutePosition + Resolved.Element.AbsoluteSize * 0.5;
    }
    else if (bHasToCoords)
    {
        ToPoint = FVector2D(Ctx.GetNumber(TEXT("to_x")), Ctx.GetNumber(TEXT("to_y")));
    }
    else
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
            TEXT("drive.drag requires a release point: pass to_handle, or both to_x and to_y."));
        return true;
    }

    bool bOsInput = false;
    if (!ResolveOsInput(Ctx, bOsInput)) return true;

    const int32 DurationMs = Ctx.GetInt(TEXT("duration_ms"), 200);
    FDriveActionCommon::RunAction(Ctx, FromHandle,
        [ToPoint, DurationMs, bOsInput](const FVector2D& From, FDriveInjectFailure& Failure)
        {
            if (bOsInput)
            {
                // Left button, the default hold, then one pressed segment to the release point.
                const FIntPoint Release(FMath::RoundToInt(ToPoint.X), FMath::RoundToInt(ToPoint.Y));
                return FDriveOsGesture::RunBlocking(FIntPoint(FMath::RoundToInt(From.X), FMath::RoundToInt(From.Y)),
                    { Release }, EDriveMouseButton::Left, FDriveOsGesture::DefaultHoldMs, DurationMs, Failure);
            }
            return FDriveInput::DragFromTo(From, ToPoint, DurationMs);
        },
        bOsInput ? FDriveOsInput::InputPathLabel() : TEXT("slate"));
    return true;
}

#undef DRIVE_OS_INPUT_PARAM
#undef DRIVE_COMMON_ACTION_PARAMS
