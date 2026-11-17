// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

#include "CoreMinimal.h"
#include "Math/IntPoint.h"
#include "Math/Vector2D.h"

#include "Handlers/Drive/DriveInput.h"   // EDriveMouseButton

// OS-level mouse injection for the drive capability — the deliberate opposite of
// FDriveInput, which synthesizes the same gestures INSIDE Slate.
//
// FDriveInput enters at FSlateApplication::ProcessMouse*Event after moving the cursor
// with ICursor::SetPosition, and forces SetHandleDeviceInputWhenApplicationNotActive(true)
// while it does. That is the right trade for driving editor chrome, but it makes a whole
// class of behavior untestable: the OS and SDL layers are skipped entirely, so SDL mouse
// confinement (EMouseLockMode::LockOnCapture) and relative mode
// (UseHighPrecisionMouseMovement) never engage, and forcing the inactive-input flag
// perturbs every FSlateApplication::IsActive()-dependent path — which is exactly where a
// CommonUI mouse-capture bug lives.
//
// This class instead asks the X server to generate REAL pointer events (XTEST), so they
// arrive over the same X -> SDL -> engine route a human's mouse takes. It never touches
// FSlateApplication, ICursor, or the inactive-input flag.
//
// LINUX/X11 AND WINDOWS. libX11 / libXtst are resolved lazily with dlopen/dlsym so the module
// needs no new link dependency in PinWright.Build.cs. On Windows the entry points delegate to
// the SendInput backend in DriveOsInputWindows.cpp (input_path "os_win32"; written on Linux,
// not yet compiled or run on Windows). On every other platform each entry point fails with a
// caller-facing reason. Keys too (drive.type / drive.key os_input): TypeText and SendKey send
// real key events, each press only while this editor holds the keyboard focus.
//
// Every entry point BLOCKS the calling thread: the motion path and the button hold are
// paced with real sleeps, so a click costs roughly half a second.
class PINWRIGHTRUNTIME_API FDriveOsInput
{
public:
    // Whether OS-level injection is compiled in AND the X display could be opened. Fills
    // OutError with the caller-facing reason when it is not, so a handler can refuse the
    // request up front instead of failing deep inside the injection.
    static bool IsAvailable(FString& OutError);

    // Move the real pointer to ScreenPos (absolute desktop pixels, the space an element's
    // geometry.absolute already reports) along ComputeMotionPath. Blocks ~250 ms, plus up to
    // LockTimeoutSeconds waiting for another injector on this display (OS_INPUT_BUSY).
    // Refuses with POINTER_GRABBED, moving nothing, while any client holds an X pointer grab.
    static bool MoveTo(const FVector2D& ScreenPos, FDriveInjectFailure& OutFailure);

    // MoveTo, then a real button press held ~80 ms and released, all under the display lock.
    // Blocks ~450 ms. Refuses (no press) when a foreign window took the point during the
    // motion (INPUT_FAILED), or when the pointer is not on the target right before the press
    // (POINTER_MOVED: a human, a raw xdotool script, or a pointer grab moved or clamped it).
    static bool ClickAt(const FVector2D& ScreenPos, EDriveMouseButton Button, FDriveInjectFailure& OutFailure);

    // How long an injection waits for another process's injection on the same display.
    static constexpr double LockTimeoutSeconds = 5.0;

    // Cross-process exclusive lock serializing os_input on one X display. A display has ONE
    // core pointer, so two editors injecting at once interleave motion and presses and a
    // click lands wherever the other one left the pointer. flock on a per-display file; the
    // lock belongs to the open file, so two instances in one process exclude each other too.
    // The holder writes its pid into the file so a peer that times out can name it.
    // On Windows a named mutex per logon session instead (HolderPid stays 0: a mutex does not
    // record its owner). Elsewhere it is never held.
    class PINWRIGHTRUNTIME_API FDisplayLock
    {
    public:
        // Blocks up to TimeoutSeconds for the lock.
        FDisplayLock(const FString& Path, double TimeoutSeconds);
        ~FDisplayLock();
        FDisplayLock(const FDisplayLock&) = delete;
        FDisplayLock& operator=(const FDisplayLock&) = delete;

        bool IsHeld() const { return Fd >= 0 || Mutex != nullptr; }

        // When not held: whether another holder outlasted the timeout (vs. an I/O failure),
        // the pid that holder recorded (0 = unknown), and the caller-facing reason.
        bool bTimedOut = false;
        uint32 HolderPid = 0;
        FString Error;

    private:
        int32 Fd = -1;
        void* Mutex = nullptr;  // Windows: the owned named-mutex HANDLE
    };

    // The lock file for this editor's display ($DISPLAY and uid).
    static FString DisplayLockPath();

    // Whether the real pointer is exactly on Target; OutPointer receives where it is.
    // False when X is unavailable or the pointer cannot be read.
    static bool IsPointerAt(const FIntPoint& Target, FIntPoint& OutPointer);

    // The X window that would receive real pointer input at a point when it does NOT belong
    // to this process: a peer editor, a game or a desktop panel stacked over the target.
    struct FForeignWindow
    {
        uint64 WindowId = 0;
        uint32 Pid = 0;     // 0 when no window at the point names a _NET_WM_PID
        FString Title;
    };

    // True, filling Out, when the top-most X window at ScreenPos is not this editor's, so
    // XTEST input there would reach another application. False when this process owns the
    // point, and when X is unavailable (IsAvailable already refused os_input then).
    static bool FindForeignWindowAt(const FVector2D& ScreenPos, FForeignWindow& Out);

    // The X11 window id behind a native window (Linux, SDL on X11), 0 when there is none: other
    // platforms, Wayland, the dummy video driver of an offscreen editor.
    static uint64 XWindowIdOf(const TSharedPtr<class FGenericWindow>& Native);

    // True when X window WindowId is on the route a real press at ScreenPos takes, i.e. no other
    // window, of this editor or another process, is stacked over it there. False on other
    // platforms and when X is unavailable.
    static bool IsXWindowOnTopAt(const FVector2D& ScreenPos, uint64 WindowId);

    // The X windows a real press at ScreenPos is routed through, from the root's child down
    // (top of the stacking order at each level). Empty off Linux and when X is unavailable.
    static TArray<uint64> XWindowPathAt(const FVector2D& ScreenPos);

    // Asks X to raise WindowId from PinWright's own connection, without activating it (no
    // _NET_ACTIVE_WINDOW). The window manager restacks asynchronously and may decline. False when
    // the request could not be sent (other platforms, no X).
    static bool RaiseXWindow(uint64 WindowId);

    // The window the window manager reports as active (_NET_ACTIVE_WINDOW on the root), 0 when
    // it reports none or off Linux. bOutWmReports, when given, is false when the root has no
    // such property at all (no EWMH window manager, e.g. a bare Xvfb).
    static uint64 XActiveWindow(bool* bOutWmReports = nullptr);

    // Takes the display lock and refuses with POINTER_GRABBED (holder named as MoveTo does) while
    // another X client holds the pointer. True when the pointer is free; true off Linux.
    static bool CheckPointerFree(FDriveInjectFailure& OutFailure);

    // The window whose stale SDL relative mouse mode an os_input grab check cleared (#436) since the
    // last call, as {title, window_id}, and forgets it. Null when none was cleared.
    static TSharedPtr<class FJsonObject> TakeClearedStaleRelativeMode();

    // Whether SDL has relative mouse mode set on Native's window (Linux). SDL3 keeps it per window
    // and grabs the pointer while that window has keyboard focus. False off Linux.
    static bool HasSdlRelativeMouseMode(const TSharedPtr<class FGenericWindow>& Native);

    // Whether SDL's keyboard focus is Native's window (Linux), i.e. the editor has pumped that
    // window's FocusIn. False off Linux.
    static bool HasSdlKeyboardFocus(const TSharedPtr<class FGenericWindow>& Native);

    // Asks the window manager to activate (raise and focus) WindowId the way a pager does:
    // _NET_ACTIVE_WINDOW, source 2, CurrentTime. It moves keyboard focus, so callers use it only
    // while this editor is already the focused application. False when it could not be sent.
    static bool ActivateXWindow(uint64 WindowId);

    // Gives WindowId the X input focus directly (XSetInputFocus). Only for a display with no
    // window manager (a private Xvfb / Xephyr), where nothing else would move focus and no other
    // application can lose it. False when it could not be sent.
    static bool FocusXWindow(uint64 WindowId);

    // The X input focus window (XGetInputFocus): 0 for None, 1 for PointerRoot, else a window id.
    // 0 off Linux and when X is unavailable.
    static uint64 XInputFocus();

    // Active X grabs on this display. X does not say who holds a grab, so each flag is a
    // probe: PinWright's own X connection (a separate client from SDL's) tries XGrabPointer /
    // XGrabKeyboard on the root and releases at once; AlreadyGrabbed or GrabFrozen means
    // another client holds it. While the pointer is grabbed, real input goes to the grabber,
    // so an XTEST click lands nowhere near its target.
    struct FGrabState
    {
        bool bPointerGrabbed = false;
        bool bKeyboardGrabbed = false;
        // SDL in this process holds a grab (a window grab, or relative mouse mode on its
        // input-focus window, which SDL implements as a confining XGrabPointer). Unset when
        // this engine's SDL lacks the entry points to tell.
        TOptional<bool> bHeldByThisEditor;
        // The window behind SDL's grab: {title, window_id, world ("pie:N" or null),
        // sdl_relative_mode, engine_high_precision}. Null when SDL holds none.
        TSharedPtr<class FJsonObject> GrabWindow;
    };

    // False when X is unavailable (non-Linux, no display); Out is then left untouched.
    static bool ProbeGrabs(FGrabState& Out);

    // ---- Gesture primitives: FDriveOsGesture paces these across engine ticks ----

    // Take the display lock and run MoveTo's refusals before anything moves (OS_INPUT_BUSY,
    // POINTER_GRABBED, INPUT_FAILED). Null on refusal; otherwise the caller holds the returned
    // lock for the whole gesture, and OutPointer is where the real pointer is now. Does not block
    // beyond the lock wait.
    static TSharedPtr<FDisplayLock> BeginGesture(FIntPoint& OutPointer, FDriveInjectFailure& OutFailure);

    // ClickAt's refusals right before a press at Target: INPUT_FAILED when another process's
    // window took the point, POINTER_MOVED when the real pointer is not on it.
    static bool CheckPress(const FIntPoint& Target, FDriveInjectFailure& OutFailure);

    // One XTEST motion event / button edge, flushed at once. No checks and no pacing: the caller
    // holds BeginGesture's lock and checked the press with CheckPress.
    static void SendMotion(const FIntPoint& Point);
    static void SendButton(EDriveMouseButton Button, bool bPress);

    // ---- Keyboard (drive.type / drive.key os_input) ----
    //
    // Both take the display lock, refuse with TARGET_NOT_FOCUSED (FailKeyboardFocus) before any
    // key press while the keyboard focus is not this editor's (X: XGetInputFocus names a window
    // whose _NET_WM_PID is not this process, or another client holds a keyboard grab; Windows:
    // the foreground window is another process's), and always send the release of a key they
    // pressed, even after a refusal, so no key stays down. ~8 ms per key.
    //
    // X11 layouts: each character or key is looked up by keysym in every XKB group of the live
    // keymap (the active group first). When it sits in another group, that group is LOCKED for
    // the key and the user's locked group is restored before returning; the keymap itself is
    // never changed. Changing the keymap (xdotool's scratch-keycode rebinding) makes the client
    // translate every queued key with the last binding; a group lock does not, because each key
    // event carries its group in its state. A character on no group is refused up front.

    // Type Text: X11 by physical key as above (Shift / ISO_Level3_Shift for levels 2-4, Caps
    // Lock unlocked for the call and restored); Windows as KEYEVENTF_UNICODE characters, so any
    // layout types any character. '\n' and '\t' press Return and Tab. On a refusal OutFailure's
    // details carry typed (what went out) and not_typed (the rest).
    static bool TypeText(const FString& Text, FDriveInjectFailure& OutFailure);

    // Key's physical key with Modifiers held (a chord, as FDriveInput::PressKey), one edge or a
    // full press. A key whose symbol needs Shift (Underscore) gets it. INVALID_KEY when Key has no
    // OS key (KeyToOsKey) or, on X11, no key of the keymap carries it.
    static bool SendKey(const FKey& Key, EDriveModifierKeys Modifiers, EDriveKeyAction Action, FDriveInjectFailure& OutFailure);

    // ---- Pure helpers (no X11 dependency; unit-tested) ----

    // Where a keysym sits in an XKB keymap: the keycode, its group (0-3) and shift level (0-3).
    struct FXkbKey
    {
        int32 Keycode = 0;
        int32 Group = 0;
        int32 Level = 0;
    };
    static constexpr int32 XkbGroups = 4;
    static constexpr int32 XkbLevels = 4;

    // The key that types Keysym. Keymap holds XkbKeycodeToKeysym(keycode, group, level) at
    // [(keycode - MinKeycode) * XkbGroups * XkbLevels + group * XkbLevels + level], 0 for none.
    // ActiveGroup is searched first so the common case switches no group, then the others in
    // order; within a group the lowest level (fewest modifiers) wins, and levels at or above
    // MaxLevel are skipped (2 when the keymap has no ISO_Level3_Shift key). An entry matches by
    // keysym or by the character both keysyms stand for (legacy Cyrillic_em 0x6cd is U+043C).
    static bool FindKeysym(const TArray<uint32>& Keymap, int32 MinKeycode, int32 ActiveGroup, int32 MaxLevel,
        uint32 Keysym, FXkbKey& Out);

    // The Unicode code point a keysym types: Latin-1, Unicode keysyms (0x01000000 + code point)
    // and the legacy Cyrillic block (0x6a1-0x6ff). 0 for anything else: function keys, keypad
    // keys, and other legacy blocks, so text is never typed on a keypad key.
    static uint32 KeysymToCodePoint(uint32 Keysym);

    // The keysym for a code point: '\n' / '\r' Return, '\t' Tab, Latin-1 as itself, others as
    // their Unicode keysym. 0 for other control characters.
    static uint32 CodePointToKeysym(uint32 CodePoint);

    // The OS key behind an FKey: its X keysym, its Windows virtual-key code, and whether Windows
    // needs Shift for it (US positions: Underscore is Shift + VK_OEM_MINUS). False for keys with
    // no keyboard key (mouse, gamepad, touch).
    static bool KeyToOsKey(const FKey& Key, uint32& OutKeysym, uint32& OutVk, bool& bOutShift);

    // Whether keyboard input now goes to this editor: the focus window (X input focus, or the
    // Windows foreground window) is a real window owned by SelfPid. X's None (0) and PointerRoot
    // (1) are not.
    static bool IsKeyboardFocusOwn(uint64 FocusWindow, uint32 FocusPid, uint32 SelfPid);

    // The TARGET_NOT_FOCUSED refusal: where the focus is, and where typing stopped (Typed went
    // out, NotTyped did not).
    static void FailKeyboardFocus(uint64 FocusWindow, uint32 FocusPid, const FString& FocusTitle, bool bKeyboardGrabbed,
        const FString& Typed, const FString& NotTyped, FDriveInjectFailure& OutFailure);

    // One Windows SendInput key edge: a virtual key (Unicode 0), or a KEYEVENTF_UNICODE UTF-16 unit.
    struct FWinKeyEdge
    {
        uint16 Vk = 0;
        uint16 Unicode = 0;
        bool bUp = false;
    };

    // The edges that type the character at Text[Index]: a Unicode down/up (a surrogate pair is one
    // character, both units down then both up), or a VK_RETURN / VK_TAB press for '\n' ("\r\n"
    // too) and '\t'. Empty for another control character or a lone surrogate. OutLen is how many
    // TCHARs the character spans.
    static TArray<FWinKeyEdge> WinCharEdges(const FString& Text, int32 Index, int32& OutLen);

    // The edges of a key chord: the modifiers down (Shift, Ctrl, Alt, Win; Shift also when bShift),
    // the key down, the key up, the modifiers up in reverse. Action Down stops after the key's down
    // edge, Up sends only the up half.
    static TArray<FWinKeyEdge> WinChordEdges(uint32 Vk, bool bShift, EDriveModifierKeys Modifiers, EDriveKeyAction Action);

    // Interpolated pointer path from From to To in whole screen pixels. Excludes From and
    // ends exactly on To, so the app sees a hand-like sequence of motion deltas instead of
    // one teleport that confinement / relative mode would digest differently.
    static TArray<FIntPoint> ComputeMotionPath(const FIntPoint& From, const FIntPoint& To);

    // Lock file for a display: /tmp/pinwright-os-input-<uid>-<display>.lock. Fixed under /tmp
    // rather than $XDG_RUNTIME_DIR so two editors launched with different environments still
    // meet on one file. The screen suffix is dropped (":0" and ":0.0" share one pointer, so
    // they must share one lock).
    static FString LockPathFor(const FString& Display, uint32 Uid);

    // X button number for a drive button: left 1, middle 2, right 3.
    static int32 ButtonToXButton(EDriveMouseButton Button);

    // SendInput's MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK coordinate (0..65535) for a
    // virtual-desktop pixel, given the virtual screen's origin (SM_XVIRTUALSCREEN, negative when
    // a monitor sits left of / above the primary) and extent (SM_CXVIRTUALSCREEN). Pixels off
    // the desktop clamp to its edge.
    static int32 NormalizeVirtualDeskCoord(int32 Pixel, int32 Origin, int32 Extent);

    // The response's input_path for os_input on this platform: "os_win32" on Windows, else "os_x11".
    static const TCHAR* InputPathLabel();

    // Who owns input at a point, from the _NET_WM_PID values (0 = unset) of the X windows
    // containing it, outermost (the root's child) first. The DEEPEST window naming a pid
    // decides: a reparenting window manager's frame sits above the client window and may
    // carry the WM's own pid. Sets OutOwnerIndex to that window (INDEX_NONE when none names
    // a pid) and returns whether it is SelfPid; an unnamed point is never ours, because
    // SDL stamps _NET_WM_PID on every window it creates.
    static bool IsPointOwnedBy(const TArray<uint32>& PathPids, uint32 SelfPid, int32& OutOwnerIndex);

    // Whether the top-level X window at a point (the root's child, Path[0] of XWindowPathAt)
    // differs between two walks: a window was mapped or raised over the point in between. An
    // empty walk on either side counts as a change.
    static bool TopChanged(const TArray<uint64>& Before, const TArray<uint64>& After);

    // Whether a real press may go to the target now: SDL holds keyboard focus there (the editor
    // pumped the FocusIn) and, when a window manager reports an active window at all, that is the
    // target's activation window (its nearest non-menu ancestor; menus are override-redirect and
    // never active). Without a window manager (bWmReportsActive false) SDL focus alone decides.
    static bool IsActiveEnough(bool bWmReportsActive, uint64 Active, uint64 ActivationXWindow, bool bSdlFocus);

    // "wayland" when WAYLAND_DISPLAY is set or XDG_SESSION_TYPE is "wayland", else "x11". On a
    // Wayland desktop the editor's X display is XWayland, which passes IsAvailable, but whether
    // XTEST events, pointer grabs and confinement behave there is unverified (compositor-mediated).
    static FString SessionTypeFor(const FString& WaylandDisplay, const FString& XdgSessionType);

    // SessionTypeFor this editor's own environment.
    static FString SessionType();

    // The Xorg logs an XF86LogGrabInfo grab dump for Display (":0", "host:1.0") can land in:
    // $XDG_DATA_HOME/xorg (else $HOME/.local/share/xorg) for a rootless server, then /var/log.
    // Empty when Display names no display number.
    static TArray<FString> XorgLogCandidates(const FString& Display, const FString& XdgDataHome, const FString& Home);

    // The client holding the active grab on 'Virtual core pointer' in an Xorg grab dump (the
    // "Active grab ... on device 'Virtual core pointer'" line and the "client pid N cmdline"
    // line after it). False when the dump lists no such grab or names no client.
    static bool ParseGrabHolder(const FString& Dump, uint32& OutPid, FString& OutCmdline);

    // What to do about a pointer-grab holder: this editor (Pid == SelfPid), GNOME Shell
    // (a system-modal prompt, the overview or a shell menu), or any other application.
    static FString GrabHolderHint(uint32 Pid, const FString& Cmdline, uint32 SelfPid);
};
