// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Handlers/Drive/DriveOsInput.h"

#include "Handlers/Drive/DriveOsInputWindows.h"
#include "Handlers/ErrorCodes.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "GenericPlatform/GenericApplication.h"
#include "GenericPlatform/GenericWindow.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeExit.h"
#include "Widgets/SWindow.h"

DEFINE_LOG_CATEGORY_STATIC(LogPinWrightDriveOsInput, Log, All);

#if PLATFORM_LINUX
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <unistd.h>
#endif

// File-local helpers live in a uniquely-named namespace (not an anonymous one): the
// plugin's Unity build merges translation units, and a distinct namespace keeps these
// from colliding with same-named helpers in sibling drive units.
namespace DriveOsInputLocal
{
    // Timings ported verbatim from the scratch XTEST injector that reproduced the
    // CommonUI capture bug where Slate injection could not. They are what makes the
    // gesture look like a hand to SDL: 24 motion steps ~8 ms apart, a pause before the
    // press, a real ~80 ms button hold, and a pause after the release so the app has
    // pumped the whole sequence before the settle loop samples it.
    constexpr int32 MotionSteps = 24;

    void Fail(FDriveInjectFailure& Out, const TCHAR* Code, const FString& Message,
        TSharedPtr<FJsonObject> Details = nullptr)
    {
        Out.Code = Code;
        Out.Message = Message;
        Out.Details = MoveTemp(Details);
    }

#if PLATFORM_LINUX

    // The pacing half of those timings; X11-only, so they sit inside the guard where the
    // only code that sleeps on them lives.
    constexpr int32 MotionStepMs = 8;
    constexpr int32 MotionSettleMs = 60;
    constexpr int32 PressHoldMs = 80;
    constexpr int32 ReleaseSettleMs = 120;

    // Opaque Xlib types: this file never dereferences either, so it needs no X11 headers
    // and therefore no include path or link dependency.
    using XDisplay = void*;
    using XWindow = unsigned long;
    using XAtom = unsigned long;
    using XErrorHandler = int (*)(XDisplay, void*);

    // Deepest window nesting the ownership descent follows; real stacks are 1-3 deep.
    constexpr int32 MaxDescent = 16;

    // The Xlib/XTEST entry points this file calls, resolved once. The display
    // connection is opened once and deliberately never closed: it is one socket held for
    // the editor's lifetime, and reopening it per click would cost more than it saves.
    struct FX11Api
    {
        XDisplay Display = nullptr;
        int (*Flush)(XDisplay) = nullptr;
        XWindow (*DefaultRootWindow)(XDisplay) = nullptr;
        int (*QueryPointer)(XDisplay, XWindow, XWindow*, XWindow*, int*, int*, int*, int*, unsigned int*) = nullptr;
        int (*FakeMotionEvent)(XDisplay, int, int, int, unsigned long) = nullptr;
        int (*FakeButtonEvent)(XDisplay, unsigned int, int, unsigned long) = nullptr;
        int (*TranslateCoordinates)(XDisplay, XWindow, XWindow, int, int, int*, int*, XWindow*) = nullptr;
        int (*GetWindowProperty)(XDisplay, XWindow, XAtom, long, long, int, XAtom,
            XAtom*, int*, unsigned long*, unsigned long*, unsigned char**) = nullptr;
        int (*FetchName)(XDisplay, XWindow, char**) = nullptr;
        int (*Free)(void*) = nullptr;
        XErrorHandler (*SetErrorHandler)(XErrorHandler) = nullptr;
        int (*GrabPointer)(XDisplay, XWindow, int, unsigned int, int, int, XWindow, unsigned long, unsigned long) = nullptr;
        int (*UngrabPointer)(XDisplay, unsigned long) = nullptr;
        int (*GrabKeyboard)(XDisplay, XWindow, int, int, int, unsigned long) = nullptr;
        int (*UngrabKeyboard)(XDisplay, unsigned long) = nullptr;
        int (*Sync)(XDisplay, int) = nullptr;
        unsigned char (*KeysymToKeycode)(XDisplay, unsigned long) = nullptr;
        int (*DisplayKeycodes)(XDisplay, int*, int*) = nullptr;
        unsigned long* (*GetKeyboardMapping)(XDisplay, unsigned int, int, int*) = nullptr;
        int (*ChangeKeyboardMapping)(XDisplay, int, int, unsigned long*, int) = nullptr;
        int (*FakeKeyEvent)(XDisplay, unsigned int, int, unsigned long) = nullptr;
        XAtom NetWmPid = 0;

        // Caller-facing reason the API is unusable; empty once Display is open.
        FString Error;
        bool bLoaded = false;

        bool IsValid() const { return Display != nullptr; }
    };

    void LoadApi(FX11Api& Api)
    {
        void* Xlib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        void* Xtst = dlopen("libXtst.so.6", RTLD_LAZY | RTLD_LOCAL);
        if (!Xlib || !Xtst)
        {
            Api.Error = TEXT("OS input needs libX11.so.6 and libXtst.so.6; one of them could not be loaded (is this an X11 session?).");
            return;
        }

        XDisplay (*OpenDisplay)(const char*) = reinterpret_cast<XDisplay (*)(const char*)>(dlsym(Xlib, "XOpenDisplay"));
        Api.Flush = reinterpret_cast<decltype(Api.Flush)>(dlsym(Xlib, "XFlush"));
        Api.DefaultRootWindow = reinterpret_cast<decltype(Api.DefaultRootWindow)>(dlsym(Xlib, "XDefaultRootWindow"));
        Api.QueryPointer = reinterpret_cast<decltype(Api.QueryPointer)>(dlsym(Xlib, "XQueryPointer"));
        Api.FakeMotionEvent = reinterpret_cast<decltype(Api.FakeMotionEvent)>(dlsym(Xtst, "XTestFakeMotionEvent"));
        Api.FakeButtonEvent = reinterpret_cast<decltype(Api.FakeButtonEvent)>(dlsym(Xtst, "XTestFakeButtonEvent"));
        Api.TranslateCoordinates = reinterpret_cast<decltype(Api.TranslateCoordinates)>(dlsym(Xlib, "XTranslateCoordinates"));
        Api.GetWindowProperty = reinterpret_cast<decltype(Api.GetWindowProperty)>(dlsym(Xlib, "XGetWindowProperty"));
        Api.FetchName = reinterpret_cast<decltype(Api.FetchName)>(dlsym(Xlib, "XFetchName"));
        Api.Free = reinterpret_cast<decltype(Api.Free)>(dlsym(Xlib, "XFree"));
        Api.SetErrorHandler = reinterpret_cast<decltype(Api.SetErrorHandler)>(dlsym(Xlib, "XSetErrorHandler"));
        Api.GrabPointer = reinterpret_cast<decltype(Api.GrabPointer)>(dlsym(Xlib, "XGrabPointer"));
        Api.UngrabPointer = reinterpret_cast<decltype(Api.UngrabPointer)>(dlsym(Xlib, "XUngrabPointer"));
        Api.GrabKeyboard = reinterpret_cast<decltype(Api.GrabKeyboard)>(dlsym(Xlib, "XGrabKeyboard"));
        Api.UngrabKeyboard = reinterpret_cast<decltype(Api.UngrabKeyboard)>(dlsym(Xlib, "XUngrabKeyboard"));
        Api.Sync = reinterpret_cast<decltype(Api.Sync)>(dlsym(Xlib, "XSync"));
        Api.KeysymToKeycode = reinterpret_cast<decltype(Api.KeysymToKeycode)>(dlsym(Xlib, "XKeysymToKeycode"));
        Api.DisplayKeycodes = reinterpret_cast<decltype(Api.DisplayKeycodes)>(dlsym(Xlib, "XDisplayKeycodes"));
        Api.GetKeyboardMapping = reinterpret_cast<decltype(Api.GetKeyboardMapping)>(dlsym(Xlib, "XGetKeyboardMapping"));
        Api.ChangeKeyboardMapping = reinterpret_cast<decltype(Api.ChangeKeyboardMapping)>(dlsym(Xlib, "XChangeKeyboardMapping"));
        Api.FakeKeyEvent = reinterpret_cast<decltype(Api.FakeKeyEvent)>(dlsym(Xtst, "XTestFakeKeyEvent"));
        XAtom (*InternAtom)(XDisplay, const char*, int) = reinterpret_cast<XAtom (*)(XDisplay, const char*, int)>(dlsym(Xlib, "XInternAtom"));

        if (!OpenDisplay || !Api.Flush || !Api.DefaultRootWindow || !Api.QueryPointer
            || !Api.FakeMotionEvent || !Api.FakeButtonEvent || !Api.TranslateCoordinates
            || !Api.GetWindowProperty || !Api.FetchName || !Api.Free || !Api.SetErrorHandler || !InternAtom
            || !Api.GrabPointer || !Api.UngrabPointer || !Api.GrabKeyboard || !Api.UngrabKeyboard
            || !Api.Sync || !Api.KeysymToKeycode || !Api.DisplayKeycodes || !Api.GetKeyboardMapping
            || !Api.ChangeKeyboardMapping || !Api.FakeKeyEvent)
        {
            Api.Error = TEXT("libX11 / libXtst loaded but an expected symbol is missing; OS input is unavailable.");
            return;
        }

        // NULL reads DISPLAY from the editor's own environment, so the events go to the
        // display the editor is rendering to.
        Api.Display = OpenDisplay(nullptr);
        if (!Api.Display)
        {
            Api.Error = TEXT("XOpenDisplay(NULL) failed: this process has no X display (DISPLAY unset, or access denied).");
            return;
        }
        Api.NetWmPid = InternAtom(Api.Display, "_NET_WM_PID", /*only_if_exists*/ 0);
    }

    FX11Api& GetApi()
    {
        static FX11Api Api;
        if (!Api.bLoaded)
        {
            Api.bLoaded = true;
            LoadApi(Api);
        }
        return Api;
    }

    // Flush the queued events to the server, then wait: the pacing IS the point, a burst
    // the server delivers in one go is not what a moving hand produces.
    void FlushAndWait(FX11Api& Api, int32 Ms)
    {
        Api.Flush(Api.Display);
        FPlatformProcess::Sleep(static_cast<float>(Ms) / 1000.0f);
    }

    bool QueryPointerPos(FX11Api& Api, FIntPoint& Out)
    {
        const XWindow Root = Api.DefaultRootWindow(Api.Display);
        XWindow RootReturn = 0;
        XWindow ChildReturn = 0;
        int RootX = 0;
        int RootY = 0;
        int WinX = 0;
        int WinY = 0;
        unsigned int Mask = 0;
        if (!Api.QueryPointer(Api.Display, Root, &RootReturn, &ChildReturn, &RootX, &RootY, &WinX, &WinY, &Mask))
        {
            return false;
        }
        Out = FIntPoint(RootX, RootY);
        return true;
    }

    // Xlib's default error handler exits the process, and a window can vanish between the
    // descent's round trips (a splash closing). The descent runs under this handler, so a
    // BadWindow just fails that one request instead of taking the editor down.
    int IgnoreXError(XDisplay, void*)
    {
        return 0;
    }

    // A window's _NET_WM_PID, or 0 when it has none (or vanished).
    uint32 ReadPid(FX11Api& Api, XWindow Window)
    {
        XAtom Type = 0;
        int Format = 0;
        unsigned long Count = 0;
        unsigned long After = 0;
        unsigned char* Data = nullptr;
        uint32 Pid = 0;
        // 6 = XA_CARDINAL, 0 = Success. Format-32 items come back as C longs.
        if (Api.GetWindowProperty(Api.Display, Window, Api.NetWmPid, 0, 1, /*delete*/ 0, 6,
                &Type, &Format, &Count, &After, &Data) == 0 && Data)
        {
            if (Format == 32 && Count == 1)
            {
                Pid = static_cast<uint32>(*reinterpret_cast<unsigned long*>(Data));
            }
            Api.Free(Data);
        }
        return Pid;
    }

    // OS_INPUT_BUSY when another injector outlasted the wait, INPUT_FAILED when the lock file
    // itself could not be used. True when the lock is held.
    bool LockHeldOrFail(const FDriveOsInput::FDisplayLock& Lock, const FString& LockPath, FDriveInjectFailure& Out)
    {
        if (Lock.IsHeld())
        {
            return true;
        }
        TSharedPtr<FJsonObject> Details = MakeShared<FJsonObject>();
        Details->SetStringField(TEXT("lock_file"), LockPath);
        Details->SetNumberField(TEXT("holder_pid"), Lock.HolderPid);
        Fail(Out, Lock.bTimedOut ? ErrorCodes::ERR_OS_INPUT_BUSY : ErrorCodes::ERR_INPUT_FAILED, Lock.Error, Details);
        return false;
    }

    // Whether another X client holds the pointer (or keyboard) grab: try to take it on the
    // root from this connection and give it straight back. A successful probe costs the
    // window under the pointer a NotifyGrab/NotifyUngrab crossing (or focus) pair, which SDL
    // ignores. GrabModeAsync = 1, CurrentTime = 0, GrabSuccess = 0.
    bool IsGrabbedByAnother(FX11Api& Api, bool bPointer)
    {
        const XWindow Root = Api.DefaultRootWindow(Api.Display);
        const int Status = bPointer
            ? Api.GrabPointer(Api.Display, Root, /*owner_events*/ 0, /*event_mask*/ 0, 1, 1, /*confine_to*/ 0, /*cursor*/ 0, 0)
            : Api.GrabKeyboard(Api.Display, Root, /*owner_events*/ 0, 1, 1, 0);
        if (Status == 0)
        {
            bPointer ? Api.UngrabPointer(Api.Display, 0) : Api.UngrabKeyboard(Api.Display, 0);
            Api.Flush(Api.Display);
        }
        // AlreadyGrabbed = 1, GrabFrozen = 4. GrabNotViewable / GrabInvalidTime cannot
        // happen for the root at CurrentTime.
        return Status == 1 || Status == 4;
    }

    // SDL's own view: a window grab, or relative mouse mode on the input-focus window (SDL
    // implements that as a confining XGrabPointer). Resolved from the process's global scope,
    // where ApplicationCore exports SDL; unset when an entry point is missing (an older SDL).
    using FSdlGetWindow = void* (*)();
    using FSdlGetRelative = bool (*)(void*);
    using FSdlSetRelative = bool (*)(void*, bool);

    FSdlGetRelative SdlGetRelative()
    {
        static const FSdlGetRelative GetRelative = reinterpret_cast<FSdlGetRelative>(dlsym(RTLD_DEFAULT, "SDL_GetWindowRelativeMouseMode"));
        return GetRelative;
    }

    // The SDL window behind this process's grab, null when SDL holds none. False when an entry
    // point is missing (an older SDL).
    bool SdlGrabWindow(void*& OutWindow)
    {
        static const FSdlGetWindow GetGrabbedWindow = reinterpret_cast<FSdlGetWindow>(dlsym(RTLD_DEFAULT, "SDL_GetGrabbedWindow"));
        static const FSdlGetWindow GetKeyboardFocus = reinterpret_cast<FSdlGetWindow>(dlsym(RTLD_DEFAULT, "SDL_GetKeyboardFocus"));
        const FSdlGetRelative GetRelative = SdlGetRelative();
        if (!GetGrabbedWindow || !GetKeyboardFocus || !GetRelative)
        {
            return false;
        }
        void* Focus = GetKeyboardFocus();
        OutWindow = GetGrabbedWindow();
        if (!OutWindow && Focus && GetRelative(Focus))
        {
            OutWindow = Focus;
        }
        return true;
    }

    TOptional<bool> SdlHoldsGrab()
    {
        void* Window = nullptr;
        if (!SdlGrabWindow(Window))
        {
            return {};
        }
        return Window != nullptr;
    }

    // Whether the engine itself has the mouse in high-precision (SDL relative) mode.
    bool EngineHighPrecisionMouse()
    {
        return FSlateApplication::IsInitialized() && FSlateApplication::Get().GetPlatformApplication().IsValid()
            && FSlateApplication::Get().GetPlatformApplication()->IsUsingHighPrecisionMouseMode();
    }

    // This editor's visible Slate window whose native window is SDL window Sdl.
    TSharedPtr<SWindow> SlateWindowOfSdl(void* Sdl)
    {
        if (!Sdl || !FSlateApplication::IsInitialized())
        {
            return nullptr;
        }
        TArray<TSharedRef<SWindow>> Windows;
        FSlateApplication::Get().GetAllVisibleWindowsOrdered(Windows);
        for (const TSharedRef<SWindow>& Window : Windows)
        {
            if (Window->GetNativeWindow().IsValid() && Window->GetNativeWindow()->GetOSWindowHandle() == Sdl)
            {
                return Window;
            }
        }
        return nullptr;
    }

    // SDL3 keeps relative mouse mode per window and re-applies it, with a confining pointer grab,
    // whenever that window takes keyboard focus. The engine tracks it as one global flag, and
    // FLinuxApplication::SetHighPrecisionMouseMode(false, nullptr) clears that flag without
    // touching SDL (LinuxApplication.cpp:1575-1582; Slate calls it so when a modal window opens,
    // SlateApplication.cpp:2215). The window keeps relative mode nobody asked for: focusing it
    // grabs the pointer, no Slate widget holds capture, and Shift+F1 or pointer motion release
    // nothing (#436). True, after clearing that mode, when the focused window had it while the
    // engine reports no high-precision mouse.
    // The window ClearStaleRelativeMode last cleared, until TakeClearedStaleRelativeMode reads it.
    TSharedPtr<FJsonObject> GClearedStaleRelativeMode;

    bool ClearStaleRelativeMode()
    {
        static const FSdlGetWindow GetKeyboardFocus = reinterpret_cast<FSdlGetWindow>(dlsym(RTLD_DEFAULT, "SDL_GetKeyboardFocus"));
        static const FSdlSetRelative SetRelative = reinterpret_cast<FSdlSetRelative>(dlsym(RTLD_DEFAULT, "SDL_SetWindowRelativeMouseMode"));
        const FSdlGetRelative GetRelative = SdlGetRelative();
        void* Focus = GetKeyboardFocus ? GetKeyboardFocus() : nullptr;
        if (!Focus || !GetRelative || !SetRelative || !GetRelative(Focus) || EngineHighPrecisionMouse())
        {
            return false;
        }
        if (!SetRelative(Focus, false))   // SDL ungrabs and XSyncs its own connection
        {
            return false;
        }
        const TSharedPtr<SWindow> Window = SlateWindowOfSdl(Focus);
        const FString Title = Window.IsValid() ? Window->GetTitle().ToString() : FString();
        UE_LOG(LogPinWrightDriveOsInput, Warning,
            TEXT("Cleared SDL relative mouse mode on window '%s': the engine reports no high-precision mouse, so the pointer grab it made was stale (#436)."),
            *Title);
        GClearedStaleRelativeMode = MakeShared<FJsonObject>();
        GClearedStaleRelativeMode->SetStringField(TEXT("title"), Title);
        GClearedStaleRelativeMode->SetNumberField(TEXT("window_id"),
            Window.IsValid() ? static_cast<double>(FDriveOsInput::XWindowIdOf(Window->GetNativeWindow())) : 0.0);
        return true;
    }

    // {title, window_id, world, sdl_relative_mode, engine_high_precision} for the window behind this
    // editor's SDL grab; null when SDL holds none or names no visible window.
    TSharedPtr<FJsonObject> DescribeOwnGrabWindow()
    {
        void* Sdl = nullptr;
        const TSharedPtr<SWindow> Window = SdlGrabWindow(Sdl) ? SlateWindowOfSdl(Sdl) : nullptr;
        if (!Window.IsValid() || !GEngine)
        {
            return nullptr;
        }
        TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
        Out->SetStringField(TEXT("title"), Window->GetTitle().ToString());
        Out->SetNumberField(TEXT("window_id"), static_cast<double>(FDriveOsInput::XWindowIdOf(Window->GetNativeWindow())));
        Out->SetField(TEXT("world"), MakeShared<FJsonValueNull>());
        for (const FWorldContext& Context : GEngine->GetWorldContexts())
        {
            if (Context.WorldType == EWorldType::PIE && Context.GameViewport && Context.GameViewport->GetWindow() == Window)
            {
                Out->SetStringField(TEXT("world"), FString::Printf(TEXT("pie:%d"), Context.PIEInstance));
                break;
            }
        }
        Out->SetBoolField(TEXT("sdl_relative_mode"), SdlGetRelative()(Sdl));
        Out->SetBoolField(TEXT("engine_high_precision"), EngineHighPrecisionMouse());
        return Out;
    }

    // The bytes a file gained past Offset, or empty when it could not be read.
    FString ReadFileFrom(const FString& Path, int64 Offset)
    {
        FILE* File = fopen(TCHAR_TO_UTF8(*Path), "rb");
        if (!File)
        {
            return FString();
        }
        TArray<ANSICHAR> Bytes;
        if (fseeko(File, Offset, SEEK_SET) == 0)
        {
            ANSICHAR Chunk[65536];
            size_t Read = 0;
            while ((Read = fread(Chunk, 1, sizeof(Chunk), File)) > 0)
            {
                Bytes.Append(Chunk, static_cast<int32>(Read));
            }
        }
        fclose(File);
        Bytes.Add('\0');
        return UTF8_TO_TCHAR(Bytes.GetData());
    }

    // The pointer-grab holder an Xorg grab dump named, or why none was named.
    struct FGrabHolder
    {
        bool bNamed = false;
        uint32 Pid = 0;
        FString Cmdline;
        FString LogPath;
        FString Reason;     // when !bNamed: what stopped the dump from naming one
        bool bAttempted = false;   // XF86LogGrabInfo was pressed (the costly part ran)
    };

    // X has no request that names a grab's owner, but XKB's XF86LogGrabInfo action makes an
    // Xorg server print every active grab, with each holder's pid and command line, to its log.
    // Press that keysym through XTEST, bound to a spare keycode for the press when the keymap
    // has none (as `xdotool key` does), and parse the dump from the log that grew. On a GNOME
    // desktop the dump stalls the X server ~0.4 s and appends ~600 KB to its log (most of it
    // the passive-grab list), and the bind and unbind make every X client reload its keymap,
    // so the caller rate-limits it.
    FGrabHolder DumpGrabHolder(FX11Api& Api)
    {
        FGrabHolder Out;
        if (FDriveOsInput::SessionType() == TEXT("wayland"))
        {
            Out.Reason = TEXT("this is a Wayland session, and XWayland writes no grab dump");
            return Out;
        }
        const TArray<FString> Logs = FDriveOsInput::XorgLogCandidates(
            FPlatformMisc::GetEnvironmentVariable(TEXT("DISPLAY")),
            FPlatformMisc::GetEnvironmentVariable(TEXT("XDG_DATA_HOME")),
            FPlatformMisc::GetEnvironmentVariable(TEXT("HOME")));
        TArray<int64> Sizes;
        for (const FString& Log : Logs)
        {
            Sizes.Add(IFileManager::Get().FileSize(*Log));
        }
        if (!Sizes.ContainsByPredicate([](int64 Size) { return Size >= 0; }))
        {
            Out.Reason = FString::Printf(TEXT("no Xorg log of this display exists (%s; an Xvfb or Xephyr server writes none)"),
                *FString::Join(Logs, TEXT(", ")));
            return Out;
        }

        // A server error must not reach Xlib's default handler, which exits the process.
        const XErrorHandler Previous = Api.SetErrorHandler(&IgnoreXError);
        constexpr unsigned long LogGrabInfoKeysym = 0x1008FE25;   // XF86XK_LogGrabInfo
        unsigned int Keycode = Api.KeysymToKeycode(Api.Display, LogGrabInfoKeysym);
        const bool bScratch = Keycode == 0;
        if (bScratch)
        {
            int Min = 0;
            int Max = 0;
            int PerKeycode = 0;
            Api.DisplayKeycodes(Api.Display, &Min, &Max);
            unsigned long* Map = Api.GetKeyboardMapping(Api.Display, static_cast<unsigned int>(Min), Max - Min + 1, &PerKeycode);
            for (int Code = Max; Map && Code >= Min && Keycode == 0; --Code)
            {
                bool bUnbound = true;
                for (int Index = 0; Index < PerKeycode; ++Index)
                {
                    bUnbound &= Map[(Code - Min) * PerKeycode + Index] == 0;
                }
                Keycode = bUnbound ? static_cast<unsigned int>(Code) : 0;
            }
            if (Map)
            {
                Api.Free(Map);
            }
            if (Keycode == 0)
            {
                Api.SetErrorHandler(Previous);
                Out.Reason = TEXT("the keymap has no spare keycode to bind XF86LogGrabInfo to");
                return Out;
            }
            unsigned long Bound[2] = { LogGrabInfoKeysym, LogGrabInfoKeysym };
            Api.ChangeKeyboardMapping(Api.Display, static_cast<int>(Keycode), 2, Bound, 1);
            Api.Sync(Api.Display, 0);
        }
        Out.bAttempted = true;
        Api.FakeKeyEvent(Api.Display, Keycode, /*is_press*/ 1, 0);
        Api.FakeKeyEvent(Api.Display, Keycode, /*is_press*/ 0, 0);
        Api.Sync(Api.Display, 0);

        // The server runs the key's action when it processes its input queue, not by the time
        // XSync returns, so poll. Only the active-grab section is needed, and it ends long
        // before the passive-grab list does.
        FString Dump;
        const double Deadline = FPlatformTime::Seconds() + 1.0;
        while (Dump.IsEmpty() && FPlatformTime::Seconds() < Deadline)
        {
            FPlatformProcess::Sleep(0.02f);
            for (int32 Index = 0; Index < Logs.Num() && Dump.IsEmpty(); ++Index)
            {
                const int64 From = FMath::Max<int64>(Sizes[Index], 0);
                if (IFileManager::Get().FileSize(*Logs[Index]) > From)
                {
                    const FString Grown = ReadFileFrom(Logs[Index], From);
                    if (Grown.Contains(TEXT("End list of active device grabs")))
                    {
                        Dump = Grown;
                        Out.LogPath = Logs[Index];
                    }
                }
            }
        }

        // Unbind only now: an unbind processed before the queued press would leave it no action.
        if (bScratch)
        {
            unsigned long Unbound[2] = { 0, 0 };
            Api.ChangeKeyboardMapping(Api.Display, static_cast<int>(Keycode), 2, Unbound, 1);
            Api.Sync(Api.Display, 0);
        }
        Api.SetErrorHandler(Previous);

        if (Dump.IsEmpty())
        {
            Out.Reason = FString::Printf(TEXT("no Xorg log of this display (%s) took the XF86LogGrabInfo dump within 1 s"),
                *FString::Join(Logs, TEXT(", ")));
        }
        else if (FDriveOsInput::ParseGrabHolder(Dump, Out.Pid, Out.Cmdline))
        {
            Out.bNamed = true;
        }
        else
        {
            Out.Reason = FString::Printf(TEXT("the X server's grab dump (%s) lists no client holding the core pointer"), *Out.LogPath);
        }
        return Out;
    }

    // Retries must not repeat the dump's stall, log growth and keymap reloads: a refusal
    // within this window of the last dump reuses its result, a failed one included.
    constexpr double GrabDumpCooldownSeconds = 30.0;

    // Under a pointer grab every real event goes to the grabber: motion is clamped to its
    // confine window and a press never reaches the target, with no error anywhere. True,
    // filling OutFailure with POINTER_GRABBED, when another client holds one.
    bool RefuseIfPointerGrabbed(FX11Api& Api, FDriveInjectFailure& OutFailure)
    {
        if (!IsGrabbedByAnother(Api, /*bPointer*/ true))
        {
            return false;
        }
        // A grab from relative mode the engine no longer wants is released, not refused: the
        // activation of the target's own window re-applies it (#436).
        if (ClearStaleRelativeMode() && !IsGrabbedByAnother(Api, /*bPointer*/ true))
        {
            return false;
        }
        const TOptional<bool> bOurs = SdlHoldsGrab();
        TSharedPtr<FJsonObject> Details = MakeShared<FJsonObject>();
        if (bOurs.IsSet())
        {
            Details->SetBoolField(TEXT("held_by_this_editor"), bOurs.GetValue());
        }
        else
        {
            Details->SetField(TEXT("held_by_this_editor"), MakeShared<FJsonValueNull>());
        }
        FString Advice = TEXT("Release the game's mouse capture (Shift+F1 with X focus on the editor, or stop PIE), or use the Slate path (omit os_input).");
        if (const TSharedPtr<FJsonObject> GrabWindow = bOurs.Get(false) ? DescribeOwnGrabWindow() : nullptr)
        {
            const uint64 WindowId = static_cast<uint64>(GrabWindow->GetNumberField(TEXT("window_id")));
            FString World;
            GrabWindow->TryGetStringField(TEXT("world"), World);
            Details->SetObjectField(TEXT("grab_window"), GrabWindow);
            const FString Where = FString::Printf(TEXT("The grab is SDL's on window 0x%llx '%s'%s"),
                WindowId, *GrabWindow->GetStringField(TEXT("title")), World.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" (PIE %s)"), *World));
            // SDL grabs only for its keyboard-focus window, so that window is focused already.
            Advice = GrabWindow->GetBoolField(TEXT("engine_high_precision"))
                ? Where + TEXT(", a game viewport that captured the mouse. Release it with a held Shift+F1 (it has the editor's keyboard focus already) or stop PIE; or use the Slate path (omit os_input).")
                : Where + TEXT(", which the engine does not track as a capture (its high-precision mouse is off), so Shift+F1 does not release it. Stop PIE, or use the Slate path (omit os_input).");
        }
        if (!bOurs.Get(false))
        {
            // Callers hold the display lock, which serializes this cache within the process too.
            // Only a pressed dump is cached: the failures before the press cost nothing to redo.
            static FGrabHolder Cached;
            static double DumpedAt = 0.0;
            static bool bCached = false;
            FGrabHolder Holder;
            double Age = 0.0;
            if (bCached && FPlatformTime::Seconds() - DumpedAt < GrabDumpCooldownSeconds)
            {
                Holder = Cached;
                Age = FPlatformTime::Seconds() - DumpedAt;
            }
            else
            {
                Holder = DumpGrabHolder(Api);
                if (Holder.bAttempted)
                {
                    Cached = Holder;
                    DumpedAt = FPlatformTime::Seconds();
                    bCached = true;
                }
            }
            Details->SetNumberField(TEXT("holder_dump_age_s"), Age);
            const FString Ago = Age < 1.0 ? FString()
                : FString::Printf(TEXT(" This comes from a grab dump taken %.0f s ago, reused for up to %.0f s; the holder may have changed since."),
                    Age, GrabDumpCooldownSeconds);
            if (Holder.bNamed)
            {
                Details->SetNumberField(TEXT("holder_pid"), Holder.Pid);
                Details->SetStringField(TEXT("holder_cmdline"), Holder.Cmdline);
                Advice = FString::Printf(TEXT("The X server's grab dump (%s) names the holder: pid %u '%s'.%s %s"),
                    *Holder.LogPath, Holder.Pid, *Holder.Cmdline, *Ago,
                    *FDriveOsInput::GrabHolderHint(Holder.Pid, Holder.Cmdline, FPlatformProcess::GetCurrentProcessId()));
            }
            else
            {
                Details->SetField(TEXT("holder_pid"), MakeShared<FJsonValueNull>());
                Details->SetField(TEXT("holder_cmdline"), MakeShared<FJsonValueNull>());
                Advice = FString::Printf(TEXT("Its holder could not be named: %s.%s Find it on a screenshot of the display, or with `xdotool key XF86LogGrabInfo` and the X server's log, and release it there."),
                    *Holder.Reason, *Ago);
            }
        }
        Fail(OutFailure, ErrorCodes::ERR_POINTER_GRABBED,
            FString::Printf(TEXT("Another X client holds an active pointer grab on this display (%s), so real input would go to the grabber, not the target. Nothing was moved or pressed. %s"),
                !bOurs.IsSet() ? TEXT("this editor's SDL state is unreadable")
                    : bOurs.GetValue() ? TEXT("this editor's SDL holds it: a captured game viewport in relative mouse mode")
                    : TEXT("not this editor's SDL"),
                *Advice),
            Details);
        return true;
    }

    // The motion half of MoveTo, for a caller that already holds the display lock.
    bool MoveUnlocked(const FVector2D& ScreenPos, FDriveInjectFailure& OutFailure)
    {
        FX11Api& Api = GetApi();
        if (!Api.IsValid())
        {
            Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED, Api.Error);
            return false;
        }

        if (RefuseIfPointerGrabbed(Api, OutFailure))
        {
            return false;
        }

        FIntPoint From;
        if (!QueryPointerPos(Api, From))
        {
            Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED,
                TEXT("XQueryPointer failed; the pointer position could not be read, so no motion path was sent."));
            return false;
        }

        const FIntPoint To(FMath::RoundToInt(ScreenPos.X), FMath::RoundToInt(ScreenPos.Y));
        for (const FIntPoint& Step : FDriveOsInput::ComputeMotionPath(From, To))
        {
            // Screen -1 = the screen the pointer is already on; 0 = CurrentTime.
            Api.FakeMotionEvent(Api.Display, -1, Step.X, Step.Y, 0);
            FlushAndWait(Api, MotionStepMs);
        }
        FlushAndWait(Api, MotionSettleMs);
        return true;
    }

    FString ReadTitle(FX11Api& Api, XWindow Window)
    {
        char* Name = nullptr;
        FString Title;
        if (Api.FetchName(Api.Display, Window, &Name) && Name)
        {
            Title = UTF8_TO_TCHAR(Name);
            Api.Free(Name);
        }
        return Title;
    }

    // The mapped windows containing the point, from the root's child down, top of the stacking
    // order first at each level: the windows the X server routes a real press through. The
    // caller installs IgnoreXError, since a window can vanish between the round trips.
    TArray<XWindow> WindowPathAt(FX11Api& Api, const FVector2D& ScreenPos)
    {
        const XWindow Root = Api.DefaultRootWindow(Api.Display);
        const int X = FMath::RoundToInt(ScreenPos.X);
        const int Y = FMath::RoundToInt(ScreenPos.Y);
        TArray<XWindow> Path;
        XWindow Parent = Root;
        for (int32 Depth = 0; Depth < MaxDescent; ++Depth)
        {
            int ChildX = 0;
            int ChildY = 0;
            XWindow Child = 0;
            if (!Api.TranslateCoordinates(Api.Display, Root, Parent, X, Y, &ChildX, &ChildY, &Child) || Child == 0)
            {
                break;
            }
            Path.Add(Child);
            Parent = Child;
        }
        return Path;
    }

    // ---- Keyboard ----

    // After each character or key: SDL takes a release followed within 2 ms by a press of the
    // same keycode for X autorepeat, so a doubled letter sent back to back would arrive as one
    // press and a repeat.
    constexpr int32 KeyStepMs = 8;
    constexpr unsigned int XkbUseCoreKbd = 0x0100;
    constexpr unsigned int LockMask = 1u << 1;
    constexpr unsigned long ShiftKeysym = 0xffe1;          // Shift_L
    constexpr unsigned long Level3Keysym = 0xfe03;         // ISO_Level3_Shift (AltGr)

    // XKBlib entry points, resolved once from libX11 (which always carries them) and kept out of
    // FX11Api so a missing one cannot make the mouse path unavailable.
    struct FXkbApi
    {
        unsigned long (*KeycodeToKeysym)(XDisplay, unsigned int, int, int) = nullptr;
        int (*LockGroup)(XDisplay, unsigned int, unsigned int) = nullptr;
        int (*LockModifiers)(XDisplay, unsigned int, unsigned int, unsigned int) = nullptr;
        int (*GetState)(XDisplay, unsigned int, void*) = nullptr;
        XDisplay (*OpenDisplay)(const char*) = nullptr;
        int (*CloseDisplay)(XDisplay) = nullptr;
        int (*DisplayKeycodes)(XDisplay, int*, int*) = nullptr;

        bool IsValid() const
        {
            return KeycodeToKeysym && LockGroup && LockModifiers && GetState && OpenDisplay && CloseDisplay && DisplayKeycodes;
        }
    };

    const FXkbApi& GetXkb()
    {
        static const FXkbApi Xkb = []()
        {
            FXkbApi Out;
            if (void* Xlib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL))
            {
                Out.KeycodeToKeysym = reinterpret_cast<decltype(Out.KeycodeToKeysym)>(dlsym(Xlib, "XkbKeycodeToKeysym"));
                Out.LockGroup = reinterpret_cast<decltype(Out.LockGroup)>(dlsym(Xlib, "XkbLockGroup"));
                Out.LockModifiers = reinterpret_cast<decltype(Out.LockModifiers)>(dlsym(Xlib, "XkbLockModifiers"));
                Out.GetState = reinterpret_cast<decltype(Out.GetState)>(dlsym(Xlib, "XkbGetState"));
                Out.OpenDisplay = reinterpret_cast<decltype(Out.OpenDisplay)>(dlsym(Xlib, "XOpenDisplay"));
                Out.CloseDisplay = reinterpret_cast<decltype(Out.CloseDisplay)>(dlsym(Xlib, "XCloseDisplay"));
                Out.DisplayKeycodes = reinterpret_cast<decltype(Out.DisplayKeycodes)>(dlsym(Xlib, "XDisplayKeycodes"));
            }
            return Out;
        }();
        return Xkb;
    }

    // One os_input keyboard injection: the live XKB keymap, the user's locked group and Caps Lock,
    // and the keys it holds down. The destructor releases every held key, then restores the group
    // and Caps Lock, so no return path leaves the keyboard changed. The caller holds the display
    // lock and has IgnoreXError installed.
    struct FXKeyboard
    {
        FX11Api& Api;
        const FXkbApi& Xkb;
        TArray<uint32> Keymap;
        int32 MinKeycode = 0;
        int32 ActiveGroup = 0;
        int32 MaxLevel = 0;
        unsigned int ShiftCode = 0;
        unsigned int Level3Code = 0;
        unsigned int ControlCode = 0;
        unsigned int AltCode = 0;
        unsigned int SuperCode = 0;
        unsigned int UserLockedMods = 0;
        bool bValid = false;

        // The focus HasFocus last read, for the refusal.
        uint64 Focus = 0;
        uint32 FocusPid = 0;
        FString FocusTitle;

        explicit FXKeyboard(FX11Api& InApi)
            : Api(InApi), Xkb(GetXkb())
        {
            if (!Xkb.IsValid())
            {
                return;
            }
            // XkbStateRec (XKBlib.h): group @0, locked_group @1, locked_mods @9; 18 bytes. A round
            // trip, so it is the server's state now.
            uint8 State[32] = {};
            if (Xkb.GetState(Api.Display, XkbUseCoreKbd, State) != 0)
            {
                return;
            }
            ActiveGroup = State[0];
            UserGroup = LockedGroup = State[1];
            UserLockedMods = State[9];
            // The keymap is read on a fresh connection: Xlib's cached copy on the long-lived one was
            // seen to keep a group a setxkbmap had removed (the connection reads no events), and the
            // core keysym-to-keycode cache never refreshes there at all.
            const XDisplay Fresh = Xkb.OpenDisplay(nullptr);
            if (!Fresh)
            {
                return;
            }
            int Min = 0;
            int Max = 0;
            Xkb.DisplayKeycodes(Fresh, &Min, &Max);
            MinKeycode = Min;
            constexpr int32 PerKey = FDriveOsInput::XkbGroups * FDriveOsInput::XkbLevels;
            Keymap.SetNumZeroed(FMath::Max(Max - Min + 1, 0) * PerKey);
            for (int32 Keycode = Min; Keycode <= Max; ++Keycode)
            {
                for (int32 Group = 0; Group < FDriveOsInput::XkbGroups; ++Group)
                {
                    for (int32 Level = 0; Level < FDriveOsInput::XkbLevels; ++Level)
                    {
                        Keymap[(Keycode - Min) * PerKey + Group * FDriveOsInput::XkbLevels + Level] =
                            static_cast<uint32>(Xkb.KeycodeToKeysym(Fresh, static_cast<unsigned int>(Keycode), Group, Level));
                    }
                }
            }
            Xkb.CloseDisplay(Fresh);
            ShiftCode = KeycodeOf(ShiftKeysym);
            Level3Code = KeycodeOf(Level3Keysym);
            ControlCode = KeycodeOf(0xffe3);   // Control_L
            AltCode = KeycodeOf(0xffe9);       // Alt_L
            SuperCode = KeycodeOf(0xffeb);     // Super_L
            MaxLevel = ShiftCode == 0 ? 1 : (Level3Code == 0 ? 2 : FDriveOsInput::XkbLevels);
            bValid = true;
        }

        ~FXKeyboard()
        {
            ReleaseHeld();
            if (bValid && LockedGroup != UserGroup)
            {
                Xkb.LockGroup(Api.Display, XkbUseCoreKbd, static_cast<unsigned int>(UserGroup));
            }
            if (bCapsUnlocked)
            {
                Xkb.LockModifiers(Api.Display, XkbUseCoreKbd, LockMask, LockMask);
            }
            Api.Sync(Api.Display, 0);
        }

        // The keycode carrying Keysym unshifted in any group, 0 when none does.
        unsigned int KeycodeOf(uint32 Keysym) const
        {
            FDriveOsInput::FXkbKey Key;
            return FDriveOsInput::FindKeysym(Keymap, MinKeycode, ActiveGroup, 1, Keysym, Key) ? static_cast<unsigned int>(Key.Keycode) : 0;
        }

        // Caps Lock flips the level of letters, so text is typed with it unlocked.
        void UnlockCaps()
        {
            if ((UserLockedMods & LockMask) != 0 && !bCapsUnlocked)
            {
                Xkb.LockModifiers(Api.Display, XkbUseCoreKbd, LockMask, 0);
                bCapsUnlocked = true;
            }
        }

        // Lock Group for the next key; each key event carries the group it was sent in.
        void UseGroup(int32 Group)
        {
            if (Group != LockedGroup)
            {
                Xkb.LockGroup(Api.Display, XkbUseCoreKbd, static_cast<unsigned int>(Group));
                LockedGroup = Group;
            }
        }

        // Whether keys go to this editor now: the X input focus is a window stamped with this
        // process's _NET_WM_PID. Reads the focus into Focus / FocusPid / FocusTitle.
        bool HasFocus()
        {
            Focus = FDriveOsInput::XInputFocus();
            FocusPid = Focus > 1 ? ReadPid(Api, static_cast<XWindow>(Focus)) : 0;
            FocusTitle = Focus > 1 ? ReadTitle(Api, static_cast<XWindow>(Focus)) : FString();
            return FDriveOsInput::IsKeyboardFocusOwn(Focus, FocusPid, FPlatformProcess::GetCurrentProcessId());
        }

        // Press Keycode, only while HasFocus. False, pressing nothing, otherwise.
        bool PressGated(unsigned int Keycode)
        {
            if (!HasFocus())
            {
                return false;
            }
            Api.FakeKeyEvent(Api.Display, Keycode, /*is_press*/ 1, 0);
            Held.Add(Keycode);
            return true;
        }

        void Release(unsigned int Keycode)
        {
            Api.FakeKeyEvent(Api.Display, Keycode, /*is_press*/ 0, 0);
        }

        // Release every key PressGated pressed, last first. Ungated: a release types nothing, and
        // skipping one would leave the key down for every application on the display.
        void ReleaseHeld()
        {
            for (int32 Index = Held.Num() - 1; Index >= 0; --Index)
            {
                Release(Held[Index]);
            }
            Held.Reset();
            Api.Flush(Api.Display);
        }

        // Keep the held keys down past this call (drive.key action:down).
        void KeepHeld()
        {
            Held.Reset();
        }

        // Shift for level 2, ISO_Level3_Shift for 3, both for 4.
        TArray<unsigned int> LevelModifiers(int32 Level) const
        {
            TArray<unsigned int> Out;
            if ((Level & 1) != 0)
            {
                Out.Add(ShiftCode);
            }
            if ((Level & 2) != 0)
            {
                Out.Add(Level3Code);
            }
            return Out;
        }

    private:
        int32 UserGroup = 0;
        int32 LockedGroup = 0;
        bool bCapsUnlocked = false;
        TArray<unsigned int> Held;
    };

    // The INPUT_FAILED a keyboard injection answers when XKB cannot be read.
    void FailNoXkb(FDriveInjectFailure& Out)
    {
        Fail(Out, ErrorCodes::ERR_INPUT_FAILED,
            TEXT("The X server's XKB keyboard state or keymap could not be read (XkbGetState failed, a second connection for the keymap could not be opened, or libX11 lacks XKB), so no key was sent. Omit os_input to use the Slate path."));
    }

#endif // PLATFORM_LINUX
}

using namespace DriveOsInputLocal;

// ────────────────────────────────────────────────────────────────────────────
// Pure helpers (no X11 dependency)
// ────────────────────────────────────────────────────────────────────────────

TArray<FIntPoint> FDriveOsInput::ComputeMotionPath(const FIntPoint& From, const FIntPoint& To)
{
    TArray<FIntPoint> Path;
    Path.Reserve(MotionSteps);
    for (int32 Step = 1; Step <= MotionSteps; ++Step)
    {
        // Integer interpolation against the ORIGINAL endpoints (not the previous step),
        // so rounding cannot drift and the last point is exactly To.
        Path.Add(FIntPoint(
            From.X + (To.X - From.X) * Step / MotionSteps,
            From.Y + (To.Y - From.Y) * Step / MotionSteps));
    }
    return Path;
}

bool FDriveOsInput::IsPointOwnedBy(const TArray<uint32>& PathPids, uint32 SelfPid, int32& OutOwnerIndex)
{
    OutOwnerIndex = PathPids.FindLastByPredicate([](uint32 Pid) { return Pid != 0; });
    return OutOwnerIndex != INDEX_NONE && PathPids[OutOwnerIndex] == SelfPid;
}

bool FDriveOsInput::TopChanged(const TArray<uint64>& Before, const TArray<uint64>& After)
{
    return Before.IsEmpty() || After.IsEmpty() || Before[0] != After[0];
}

FString FDriveOsInput::SessionTypeFor(const FString& WaylandDisplay, const FString& XdgSessionType)
{
    return !WaylandDisplay.IsEmpty() || XdgSessionType.Equals(TEXT("wayland"), ESearchCase::IgnoreCase)
        ? TEXT("wayland")
        : TEXT("x11");
}

FString FDriveOsInput::SessionType()
{
    return SessionTypeFor(FPlatformMisc::GetEnvironmentVariable(TEXT("WAYLAND_DISPLAY")),
        FPlatformMisc::GetEnvironmentVariable(TEXT("XDG_SESSION_TYPE")));
}

FString FDriveOsInput::LockPathFor(const FString& Display, uint32 Uid)
{
    // "host:display.screen": everything after the last ':' up to the '.' names the display.
    FString Key = Display;
    int32 Colon = INDEX_NONE;
    if (Key.FindLastChar(TEXT(':'), Colon))
    {
        const int32 Dot = Key.Find(TEXT("."), ESearchCase::CaseSensitive, ESearchDir::FromStart, Colon);
        if (Dot != INDEX_NONE)
        {
            Key.LeftInline(Dot);
        }
    }
    for (int32 Index = 0; Index < Key.Len(); ++Index)
    {
        if (!FChar::IsAlnum(Key[Index]))
        {
            Key[Index] = TEXT('_');
        }
    }
    return FString::Printf(TEXT("/tmp/pinwright-os-input-%u-%s.lock"), Uid, *Key);
}

int32 FDriveOsInput::ButtonToXButton(EDriveMouseButton Button)
{
    // X numbers the middle button 2 and the right button 3 — the opposite order from
    // EDriveMouseButton, so this mapping is never an identity shift.
    switch (Button)
    {
        case EDriveMouseButton::Middle: return 2;
        case EDriveMouseButton::Right:  return 3;
        case EDriveMouseButton::Left:
        default:                        return 1;
    }
}

int32 FDriveOsInput::NormalizeVirtualDeskCoord(int32 Pixel, int32 Origin, int32 Extent)
{
    if (Extent <= 0)
    {
        return 0;
    }
    // Windows maps a normalized n back to Origin + (n * Extent) >> 16, so the smallest n that
    // lands on Pixel is ceil((Pixel - Origin) * 65536 / Extent). The naive (Pixel - Origin) *
    // 65535 / Extent rounds down and lands one pixel short across most of the desktop.
    const int64 Offset = FMath::Clamp<int64>(static_cast<int64>(Pixel) - Origin, 0, Extent - 1);
    return static_cast<int32>(FMath::Min<int64>((Offset * 65536 + Extent - 1) / Extent, 65535));
}

TArray<FString> FDriveOsInput::XorgLogCandidates(const FString& Display, const FString& XdgDataHome, const FString& Home)
{
    // "host:display.screen" -> "display".
    int32 Colon = INDEX_NONE;
    if (!Display.FindLastChar(TEXT(':'), Colon))
    {
        return {};
    }
    FString Number = Display.Mid(Colon + 1);
    int32 Dot = INDEX_NONE;
    if (Number.FindChar(TEXT('.'), Dot))
    {
        Number.LeftInline(Dot);
    }
    if (Number.IsEmpty() || !Number.IsNumeric())
    {
        return {};
    }
    // A rootless Xorg (the GNOME default) logs under $XDG_DATA_HOME/xorg, falling back to
    // ~/.local/share/xorg; a root one under /var/log.
    const FString File = FString::Printf(TEXT("Xorg.%s.log"), *Number);
    TArray<FString> Logs;
    if (!XdgDataHome.IsEmpty())
    {
        Logs.Add(XdgDataHome / TEXT("xorg") / File);
    }
    else if (!Home.IsEmpty())
    {
        Logs.Add(Home / TEXT(".local/share/xorg") / File);
    }
    Logs.Add(FString(TEXT("/var/log")) / File);
    return Logs;
}

bool FDriveOsInput::ParseGrabHolder(const FString& Dump, uint32& OutPid, FString& OutCmdline)
{
    // "Active grab 0x200000 (xi2) on device 'Virtual core pointer' (2):", then
    // "      client pid 2134 /usr/bin/gnome-shell ". The passive grabs listed after the
    // "End list of active device grabs" line name clients too and must not match.
    TArray<FString> Lines;
    Dump.ParseIntoArrayLines(Lines);
    const FString ClientPid = TEXT("client pid ");
    for (int32 Index = 0; Index + 1 < Lines.Num(); ++Index)
    {
        if (Lines[Index].Contains(TEXT("End list of active device grabs")))
        {
            return false;
        }
        if (!Lines[Index].Contains(TEXT("Active grab ")) || !Lines[Index].Contains(TEXT("on device 'Virtual core pointer'")))
        {
            continue;
        }
        const int32 At = Lines[Index + 1].Find(ClientPid);
        if (At == INDEX_NONE)
        {
            return false;
        }
        const FString Rest = Lines[Index + 1].Mid(At + ClientPid.Len());
        int32 Digits = 0;
        while (Digits < Rest.Len() && FChar::IsDigit(Rest[Digits]))
        {
            ++Digits;
        }
        if (Digits == 0)
        {
            return false;
        }
        OutPid = static_cast<uint32>(FCString::Strtoui64(*Rest.Left(Digits), nullptr, 10));
        OutCmdline = Rest.Mid(Digits).TrimStartAndEnd();
        return true;
    }
    return false;
}

FString FDriveOsInput::GrabHolderHint(uint32 Pid, const FString& Cmdline, uint32 SelfPid)
{
    if (Pid == SelfPid)
    {
        return TEXT("That is this editor process, on an X connection other than SDL's: code inside the editor (a plugin or tool) grabbed the pointer. End that grab or restart the editor.");
    }
    if (Cmdline.Contains(TEXT("UnrealEditor")))
    {
        return TEXT("Another Unreal editor holds it: a captured game viewport in relative mouse mode. Its owner releases it with Shift+F1 or by stopping PIE; do not kill that editor.");
    }
    if (Cmdline.Contains(TEXT("gnome-shell")))
    {
        return TEXT("GNOME Shell grabs the pointer for a system-modal dialog (an 'Authentication required' keyring or polkit prompt), the Activities overview, or an open shell menu. Dismiss it (Escape, or answer the prompt) and retry.");
    }
    return TEXT("Release it in that application (close its menu, dialog or drag) and retry.");
}

const TCHAR* FDriveOsInput::InputPathLabel()
{
#if PLATFORM_WINDOWS
    return TEXT("os_win32");
#else
    return TEXT("os_x11");
#endif
}

bool FDriveOsInput::FindKeysym(const TArray<uint32>& Keymap, int32 MinKeycode, int32 ActiveGroup, int32 MaxLevel,
    uint32 Keysym, FXkbKey& Out)
{
    if (Keysym == 0)
    {
        return false;
    }
    const uint32 CodePoint = KeysymToCodePoint(Keysym);
    constexpr int32 PerKey = XkbGroups * XkbLevels;
    const int32 Keys = Keymap.Num() / PerKey;
    const int32 Active = FMath::Clamp(ActiveGroup, 0, XkbGroups - 1);
    for (int32 Pass = 0; Pass < XkbGroups; ++Pass)
    {
        // The active group first, then the others in order.
        const int32 Group = Pass == 0 ? Active : (Pass <= Active ? Pass - 1 : Pass);
        for (int32 Level = 0; Level < FMath::Min(MaxLevel, XkbLevels); ++Level)
        {
            for (int32 Key = 0; Key < Keys; ++Key)
            {
                const uint32 Entry = Keymap[Key * PerKey + Group * XkbLevels + Level];
                if (Entry != 0 && (Entry == Keysym || (CodePoint != 0 && KeysymToCodePoint(Entry) == CodePoint)))
                {
                    Out.Keycode = MinKeycode + Key;
                    Out.Group = Group;
                    Out.Level = Level;
                    return true;
                }
            }
        }
    }
    return false;
}

uint32 FDriveOsInput::KeysymToCodePoint(uint32 Keysym)
{
    // keysymdef.h's U+ comments for 0x6a1-0x6ff, in keysym order (the KOI8 layout of the block).
    static const uint16 Cyrillic[] = {
        0x0452, 0x0453, 0x0451, 0x0454, 0x0455, 0x0456, 0x0457, 0x0458, 0x0459, 0x045A, 0x045B, 0x045C,
        0x0491, 0x045E, 0x045F, 0x2116, 0x0402, 0x0403, 0x0401, 0x0404, 0x0405, 0x0406, 0x0407, 0x0408,
        0x0409, 0x040A, 0x040B, 0x040C, 0x0490, 0x040E, 0x040F, 0x044E, 0x0430, 0x0431, 0x0446, 0x0434,
        0x0435, 0x0444, 0x0433, 0x0445, 0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F,
        0x044F, 0x0440, 0x0441, 0x0442, 0x0443, 0x0436, 0x0432, 0x044C, 0x044B, 0x0437, 0x0448, 0x044D,
        0x0449, 0x0447, 0x044A, 0x042E, 0x0410, 0x0411, 0x0426, 0x0414, 0x0415, 0x0424, 0x0413, 0x0425,
        0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F, 0x042F, 0x0420, 0x0421, 0x0422,
        0x0423, 0x0416, 0x0412, 0x042C, 0x042B, 0x0417, 0x0428, 0x042D, 0x0429, 0x0427, 0x042A };
    static_assert(UE_ARRAY_COUNT(Cyrillic) == 0x6ff - 0x6a1 + 1, "one entry per legacy Cyrillic keysym");
    if ((Keysym >= 0x20 && Keysym <= 0x7e) || (Keysym >= 0xa0 && Keysym <= 0xff))
    {
        return Keysym;
    }
    if (Keysym >= 0x01000020 && Keysym <= 0x0110ffff)
    {
        const uint32 CodePoint = Keysym - 0x01000000;
        return CodePoint >= 0x7f && CodePoint < 0xa0 ? 0 : CodePoint;
    }
    if (Keysym >= 0x6a1 && Keysym <= 0x6ff)
    {
        return Cyrillic[Keysym - 0x6a1];
    }
    return 0;
}

uint32 FDriveOsInput::CodePointToKeysym(uint32 CodePoint)
{
    if (CodePoint == '\n' || CodePoint == '\r')
    {
        return 0xff0d;   // Return
    }
    if (CodePoint == '\t')
    {
        return 0xff09;   // Tab
    }
    if ((CodePoint >= 0x20 && CodePoint <= 0x7e) || (CodePoint >= 0xa0 && CodePoint <= 0xff))
    {
        return CodePoint;
    }
    if (CodePoint < 0x20 || (CodePoint >= 0x7f && CodePoint < 0xa0) || CodePoint > 0x10ffff)
    {
        return 0;
    }
    return 0x01000000 | CodePoint;
}

bool FDriveOsInput::KeyToOsKey(const FKey& Key, uint32& OutKeysym, uint32& OutVk, bool& bOutShift)
{
    const FString Name = Key.GetFName().ToString();
    bOutShift = false;
    // A..Z, Zero..Nine, NumPadZero..NumPadNine, F1..F12: X keysyms and VKs run in order.
    if (Name.Len() == 1 && Name[0] >= TEXT('A') && Name[0] <= TEXT('Z'))
    {
        OutKeysym = TEXT('a') + (Name[0] - TEXT('A'));
        OutVk = Name[0];
        return true;
    }
    static const TCHAR* const Digits[] = { TEXT("Zero"), TEXT("One"), TEXT("Two"), TEXT("Three"), TEXT("Four"),
        TEXT("Five"), TEXT("Six"), TEXT("Seven"), TEXT("Eight"), TEXT("Nine") };
    for (uint32 Digit = 0; Digit < 10; ++Digit)
    {
        if (Name == Digits[Digit])
        {
            OutKeysym = TEXT('0') + Digit;
            OutVk = TEXT('0') + Digit;
            return true;
        }
        if (Name == FString(TEXT("NumPad")) + Digits[Digit])
        {
            OutKeysym = 0xffb0 + Digit;   // KP_0
            OutVk = 0x60 + Digit;         // VK_NUMPAD0
            return true;
        }
    }
    if (Name.Len() >= 2 && Name.Len() <= 3 && Name[0] == TEXT('F') && Name.RightChop(1).IsNumeric())
    {
        const int32 Number = FCString::Atoi(*Name.RightChop(1));
        if (Number >= 1 && Number <= 12)
        {
            OutKeysym = 0xffbe + (Number - 1);   // F1
            OutVk = 0x70 + (Number - 1);         // VK_F1
            return true;
        }
    }

    struct FRow { const TCHAR* Name; uint32 Keysym; uint32 Vk; bool bShift; };
    // US positions for the punctuation keys (VK_OEM_*); a shifted symbol is Shift + its base key.
    static const FRow Rows[] = {
        { TEXT("BackSpace"), 0xff08, 0x08, false }, { TEXT("Tab"), 0xff09, 0x09, false },
        { TEXT("Enter"), 0xff0d, 0x0d, false }, { TEXT("Pause"), 0xff13, 0x13, false },
        { TEXT("CapsLock"), 0xffe5, 0x14, false }, { TEXT("Escape"), 0xff1b, 0x1b, false },
        { TEXT("SpaceBar"), 0x20, 0x20, false }, { TEXT("PageUp"), 0xff55, 0x21, false },
        { TEXT("PageDown"), 0xff56, 0x22, false }, { TEXT("End"), 0xff57, 0x23, false },
        { TEXT("Home"), 0xff50, 0x24, false }, { TEXT("Left"), 0xff51, 0x25, false },
        { TEXT("Up"), 0xff52, 0x26, false }, { TEXT("Right"), 0xff53, 0x27, false },
        { TEXT("Down"), 0xff54, 0x28, false }, { TEXT("Insert"), 0xff63, 0x2d, false },
        { TEXT("Delete"), 0xffff, 0x2e, false }, { TEXT("Multiply"), 0xffaa, 0x6a, false },
        { TEXT("Add"), 0xffab, 0x6b, false }, { TEXT("Subtract"), 0xffad, 0x6d, false },
        { TEXT("Decimal"), 0xffae, 0x6e, false }, { TEXT("Divide"), 0xffaf, 0x6f, false },
        { TEXT("NumLock"), 0xff7f, 0x90, false }, { TEXT("ScrollLock"), 0xff14, 0x91, false },
        { TEXT("LeftShift"), 0xffe1, 0xa0, false }, { TEXT("RightShift"), 0xffe2, 0xa1, false },
        { TEXT("LeftControl"), 0xffe3, 0xa2, false }, { TEXT("RightControl"), 0xffe4, 0xa3, false },
        { TEXT("LeftAlt"), 0xffe9, 0xa4, false }, { TEXT("RightAlt"), 0xffea, 0xa5, false },
        { TEXT("LeftCommand"), 0xffeb, 0x5b, false }, { TEXT("RightCommand"), 0xffec, 0x5c, false },
        { TEXT("Semicolon"), ';', 0xba, false }, { TEXT("Equals"), '=', 0xbb, false },
        { TEXT("Comma"), ',', 0xbc, false }, { TEXT("Hyphen"), '-', 0xbd, false },
        { TEXT("Period"), '.', 0xbe, false }, { TEXT("Slash"), '/', 0xbf, false },
        { TEXT("Tilde"), '`', 0xc0, false }, { TEXT("LeftBracket"), '[', 0xdb, false },
        { TEXT("Backslash"), '\\', 0xdc, false }, { TEXT("RightBracket"), ']', 0xdd, false },
        { TEXT("Apostrophe"), '\'', 0xde, false },
        { TEXT("Underscore"), '_', 0xbd, true }, { TEXT("Quote"), '"', 0xde, true },
        { TEXT("Colon"), ':', 0xba, true }, { TEXT("Exclamation"), '!', '1', true },
        { TEXT("Dollar"), '$', '4', true }, { TEXT("Caret"), '^', '6', true },
        { TEXT("Ampersand"), '&', '7', true }, { TEXT("Asterix"), '*', '8', true },
        { TEXT("LeftParantheses"), '(', '9', true }, { TEXT("RightParantheses"), ')', '0', true },
    };
    for (const FRow& Row : Rows)
    {
        if (Name == Row.Name)
        {
            OutKeysym = Row.Keysym;
            OutVk = Row.Vk;
            bOutShift = Row.bShift;
            return true;
        }
    }
    return false;
}

bool FDriveOsInput::IsKeyboardFocusOwn(uint64 FocusWindow, uint32 FocusPid, uint32 SelfPid)
{
    return FocusWindow > 1 && FocusPid != 0 && FocusPid == SelfPid;
}

void FDriveOsInput::FailKeyboardFocus(uint64 FocusWindow, uint32 FocusPid, const FString& FocusTitle, bool bKeyboardGrabbed,
    const FString& Typed, const FString& NotTyped, FDriveInjectFailure& OutFailure)
{
#if PLATFORM_WINDOWS
    const TCHAR* Recovery = TEXT("bring this editor to the foreground (click it or Alt+Tab to it; drive.click os_input:true on the field does it too), then retry (drive.type: with not_typed)");
#else
    const TCHAR* Recovery = TEXT("focus this editor (click it, or 'xdotool windowactivate <its window>' on its X display; a drive.click os_input:true on the field activates the field's window while this editor is the focused application), then retry (drive.type: with not_typed)");
#endif
    const FString Where = bKeyboardGrabbed
        ? FString(TEXT("Another X client holds a keyboard grab on this display, so every key goes to it"))
        : FocusWindow <= 1
        ? FString::Printf(TEXT("The keyboard focus is %s, not a window of this editor"), FocusWindow == 0 ? TEXT("None") : TEXT("PointerRoot"))
        : FString::Printf(TEXT("The keyboard focus is on window 0x%llx '%s' (pid %u), not this editor's"), FocusWindow, *FocusTitle, FocusPid);
    TSharedPtr<FJsonObject> Details = MakeShared<FJsonObject>();
    Details->SetNumberField(TEXT("focus_window_id"), static_cast<double>(FocusWindow));
    Details->SetStringField(TEXT("focus_window"), FocusTitle);
    Details->SetNumberField(TEXT("focus_pid"), FocusPid);
    Details->SetBoolField(TEXT("keyboard_grabbed"), bKeyboardGrabbed);
    Details->SetStringField(TEXT("typed"), Typed);
    Details->SetStringField(TEXT("not_typed"), NotTyped);
    Details->SetStringField(TEXT("recovery"), Recovery);
    Fail(OutFailure, ErrorCodes::ERR_TARGET_NOT_FOCUSED,
        FString::Printf(TEXT("%s, so the next key would go there; it was not pressed, and nothing after it. %s Recovery: %s."),
            *Where,
            Typed.IsEmpty() && NotTyped.IsEmpty() ? TEXT("")
                : *FString::Printf(TEXT("Typed %d of %d characters ('%s'); not typed: '%s'."),
                    Typed.Len(), Typed.Len() + NotTyped.Len(), *Typed, *NotTyped),
            Recovery),
        Details);
}

TArray<FDriveOsInput::FWinKeyEdge> FDriveOsInput::WinCharEdges(const FString& Text, int32 Index, int32& OutLen)
{
    TArray<FWinKeyEdge> Edges;
    OutLen = 1;
    if (!Text.IsValidIndex(Index))
    {
        return Edges;
    }
    const TCHAR Char = Text[Index];
    // "\r\n" is one Return; '\n', '\r' and '\t' press their keys, since a Unicode packet for a
    // control character is no key a widget acts on.
    if (Char == TEXT('\r') && Text.IsValidIndex(Index + 1) && Text[Index + 1] == TEXT('\n'))
    {
        OutLen = 2;
    }
    if (Char == TEXT('\n') || Char == TEXT('\r') || Char == TEXT('\t'))
    {
        const uint16 Vk = Char == TEXT('\t') ? 0x09 : 0x0d;   // VK_TAB, VK_RETURN
        Edges.Add({ Vk, 0, false });
        Edges.Add({ Vk, 0, true });
        return Edges;
    }
    const uint32 Unit = static_cast<uint32>(Char);
    if (Unit < 0x20 || (Unit >= 0x7f && Unit < 0xa0))
    {
        return Edges;   // another control character: nothing types it
    }
    // A surrogate pair is one character: both units down, then both up (SendInput's documented
    // shape for KEYEVENTF_UNICODE outside the BMP).
    const bool bPair = Unit >= 0xd800 && Unit < 0xdc00 && Text.IsValidIndex(Index + 1)
        && static_cast<uint32>(Text[Index + 1]) >= 0xdc00 && static_cast<uint32>(Text[Index + 1]) < 0xe000;
    if (bPair)
    {
        OutLen = 2;
        const uint16 Low = static_cast<uint16>(Text[Index + 1]);
        Edges.Add({ 0, static_cast<uint16>(Unit), false });
        Edges.Add({ 0, Low, false });
        Edges.Add({ 0, static_cast<uint16>(Unit), true });
        Edges.Add({ 0, Low, true });
        return Edges;
    }
    if (Unit >= 0xd800 && Unit < 0xe000)
    {
        return Edges;   // a lone surrogate is no character
    }
    Edges.Add({ 0, static_cast<uint16>(Unit), false });
    Edges.Add({ 0, static_cast<uint16>(Unit), true });
    return Edges;
}

TArray<FDriveOsInput::FWinKeyEdge> FDriveOsInput::WinChordEdges(uint32 Vk, bool bShift, EDriveModifierKeys Modifiers, EDriveKeyAction Action)
{
    // VK_LSHIFT, VK_LCONTROL, VK_LMENU, VK_LWIN, in the order FDriveInput::PressKey presses them.
    TArray<uint16> Held;
    if (bShift || EnumHasAnyFlags(Modifiers, EDriveModifierKeys::Shift)) { Held.Add(0xa0); }
    if (EnumHasAnyFlags(Modifiers, EDriveModifierKeys::Ctrl)) { Held.Add(0xa2); }
    if (EnumHasAnyFlags(Modifiers, EDriveModifierKeys::Alt)) { Held.Add(0xa4); }
    if (EnumHasAnyFlags(Modifiers, EDriveModifierKeys::Cmd)) { Held.Add(0x5b); }
    Held.Remove(static_cast<uint16>(Vk));   // the key is its own modifier (drive.key LeftShift)

    TArray<FWinKeyEdge> Edges;
    if (Action != EDriveKeyAction::Up)
    {
        for (const uint16 Modifier : Held)
        {
            Edges.Add({ Modifier, 0, false });
        }
        Edges.Add({ static_cast<uint16>(Vk), 0, false });
    }
    if (Action != EDriveKeyAction::Down)
    {
        Edges.Add({ static_cast<uint16>(Vk), 0, true });
        for (int32 Index = Held.Num() - 1; Index >= 0; --Index)
        {
            Edges.Add({ Held[Index], 0, true });
        }
    }
    return Edges;
}

// ────────────────────────────────────────────────────────────────────────────
// Injection
// ────────────────────────────────────────────────────────────────────────────

bool FDriveOsInput::IsAvailable(FString& OutError)
{
#if PLATFORM_LINUX
    FX11Api& Api = GetApi();
    OutError = Api.Error;
    return Api.IsValid();
#elif PLATFORM_WINDOWS
    return DriveOsInputWindows::IsAvailable(OutError);
#else
    OutError = TEXT("os_input is Linux/X11 and Windows only (it injects through XTEST / SendInput); this editor runs on neither. Omit os_input to use the Slate injection path.");
    return false;
#endif
}

bool FDriveOsInput::FindForeignWindowAt(const FVector2D& ScreenPos, FForeignWindow& Out)
{
#if PLATFORM_LINUX
    FX11Api& Api = GetApi();
    if (!Api.IsValid())
    {
        return false;
    }

    // The windows a real press at the point would be routed through, found BEFORE anything is
    // injected.
    const XWindow Root = Api.DefaultRootWindow(Api.Display);
    const XErrorHandler Previous = Api.SetErrorHandler(&IgnoreXError);
    const TArray<XWindow> Path = WindowPathAt(Api, ScreenPos);
    TArray<uint32> Pids;
    for (const XWindow Window : Path)
    {
        Pids.Add(ReadPid(Api, Window));
    }

    int32 OwnerIndex = INDEX_NONE;
    const bool bOwned = IsPointOwnedBy(Pids, FPlatformProcess::GetCurrentProcessId(), OwnerIndex);
    if (!bOwned)
    {
        const XWindow Occluder = OwnerIndex != INDEX_NONE ? Path[OwnerIndex] : (Path.Num() > 0 ? Path[0] : Root);
        Out.WindowId = Occluder;
        Out.Pid = OwnerIndex != INDEX_NONE ? Pids[OwnerIndex] : 0;
        Out.Title = ReadTitle(Api, Occluder);
    }
    Api.SetErrorHandler(Previous);
    return !bOwned;
#elif PLATFORM_WINDOWS
    return DriveOsInputWindows::FindForeignWindowAt(ScreenPos, Out);
#else
    (void)ScreenPos;
    (void)Out;
    return false;
#endif
}

uint64 FDriveOsInput::XWindowIdOf(const TSharedPtr<FGenericWindow>& Native)
{
#if PLATFORM_LINUX
    // Linux's OS handle is the SDL_Window; SDL3 publishes its X11 window as a window property
    // (SDL_video.h, SDL_PROP_WINDOW_X11_WINDOW_NUMBER), unset under Wayland or the dummy driver.
    // Resolved from the global scope, where ApplicationCore exports SDL, as SdlHoldsGrab does.
    using FGetProps = uint32 (*)(void*);
    using FGetNumber = int64 (*)(uint32, const char*, int64);
    static const FGetProps GetProps = reinterpret_cast<FGetProps>(dlsym(RTLD_DEFAULT, "SDL_GetWindowProperties"));
    static const FGetNumber GetNumber = reinterpret_cast<FGetNumber>(dlsym(RTLD_DEFAULT, "SDL_GetNumberProperty"));
    void* Sdl = Native.IsValid() ? Native->GetOSWindowHandle() : nullptr;
    if (!Sdl || !GetProps || !GetNumber)
    {
        return 0;
    }
    const uint32 Props = GetProps(Sdl);
    return Props ? static_cast<uint64>(GetNumber(Props, "SDL.window.x11.window", 0)) : 0;
#else
    (void)Native;
    return 0;
#endif
}

TArray<uint64> FDriveOsInput::XWindowPathAt(const FVector2D& ScreenPos)
{
    TArray<uint64> Out;
#if PLATFORM_LINUX
    FX11Api& Api = GetApi();
    if (Api.IsValid())
    {
        const XErrorHandler Previous = Api.SetErrorHandler(&IgnoreXError);
        for (const XWindow Window : WindowPathAt(Api, ScreenPos))
        {
            Out.Add(static_cast<uint64>(Window));
        }
        Api.SetErrorHandler(Previous);
    }
#else
    (void)ScreenPos;
#endif
    return Out;
}

bool FDriveOsInput::IsXWindowOnTopAt(const FVector2D& ScreenPos, uint64 WindowId)
{
    return WindowId != 0 && XWindowPathAt(ScreenPos).Contains(WindowId);
}

uint64 FDriveOsInput::XInputFocus()
{
#if PLATFORM_LINUX
    FX11Api& Api = GetApi();
    using FGetFocus = int (*)(XDisplay, XWindow*, int*);
    static void* const Xlib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    static const FGetFocus GetFocus = Xlib ? reinterpret_cast<FGetFocus>(dlsym(Xlib, "XGetInputFocus")) : nullptr;
    if (!Api.IsValid() || !GetFocus)
    {
        return 0;
    }
    XWindow Focus = 0;
    int Revert = 0;
    GetFocus(Api.Display, &Focus, &Revert);
    return static_cast<uint64>(Focus);
#else
    return 0;
#endif
}

bool FDriveOsInput::FocusXWindow(uint64 WindowId)
{
#if PLATFORM_LINUX
    FX11Api& Api = GetApi();
    using FSetFocus = int (*)(XDisplay, XWindow, int, unsigned long);
    static void* const Xlib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    static const FSetFocus SetFocus = Xlib ? reinterpret_cast<FSetFocus>(dlsym(Xlib, "XSetInputFocus")) : nullptr;
    if (!Api.IsValid() || !SetFocus || WindowId == 0)
    {
        return false;
    }
    // RevertToParent = 2, CurrentTime = 0. What SDL itself does to a shown window when no window
    // manager runs (SDL_x11window.c, X11_ShowWindow).
    const XErrorHandler Previous = Api.SetErrorHandler(&IgnoreXError);
    SetFocus(Api.Display, static_cast<XWindow>(WindowId), 2, 0);
    Api.Flush(Api.Display);
    Api.SetErrorHandler(Previous);
    return true;
#else
    (void)WindowId;
    return false;
#endif
}

bool FDriveOsInput::ActivateXWindow(uint64 WindowId)
{
#if PLATFORM_LINUX
    FX11Api& Api = GetApi();
    using FIntern = XAtom (*)(XDisplay, const char*, int);
    using FSend = int (*)(XDisplay, XWindow, int, long, void*);
    static void* const Xlib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    static const FIntern Intern = Xlib ? reinterpret_cast<FIntern>(dlsym(Xlib, "XInternAtom")) : nullptr;
    static const FSend Send = Xlib ? reinterpret_cast<FSend>(dlsym(Xlib, "XSendEvent")) : nullptr;
    if (!Api.IsValid() || !Intern || !Send || WindowId == 0)
    {
        return false;
    }
    // XClientMessageEvent on LP64: type@0, send_event@16, window@32, message_type@40, format@48,
    // data.l[5]@56; the XEvent union is 192 bytes. Source 2 (pager) with CurrentTime: mutter
    // honours it, where it declines SDL's application-source request from a background editor.
    alignas(8) uint8 Event[192] = {};
    const auto Put = [&Event](int32 Offset, auto Value) { FMemory::Memcpy(Event + Offset, &Value, sizeof(Value)); };
    Put(0, int32(33));                                       // ClientMessage
    Put(16, int32(1));                                       // send_event
    Put(32, static_cast<XWindow>(WindowId));
    Put(40, Intern(Api.Display, "_NET_ACTIVE_WINDOW", /*only_if_exists*/ 0));
    Put(48, int32(32));                                      // format
    Put(56, long(2));                                        // source indication: pager
    Put(64, long(0));                                        // CurrentTime
    const XErrorHandler Previous = Api.SetErrorHandler(&IgnoreXError);
    Send(Api.Display, Api.DefaultRootWindow(Api.Display), /*propagate*/ 0,
        (1L << 20) | (1L << 19), Event);                     // SubstructureRedirect | SubstructureNotify
    Api.Flush(Api.Display);
    Api.SetErrorHandler(Previous);
    return true;
#else
    (void)WindowId;
    return false;
#endif
}

TSharedPtr<FJsonObject> FDriveOsInput::TakeClearedStaleRelativeMode()
{
#if PLATFORM_LINUX
    return MoveTemp(GClearedStaleRelativeMode);
#else
    return nullptr;
#endif
}

bool FDriveOsInput::HasSdlRelativeMouseMode(const TSharedPtr<FGenericWindow>& Native)
{
#if PLATFORM_LINUX
    const FSdlGetRelative GetRelative = SdlGetRelative();
    void* Sdl = Native.IsValid() ? Native->GetOSWindowHandle() : nullptr;
    return GetRelative && Sdl && GetRelative(Sdl);
#else
    (void)Native;
    return false;
#endif
}

bool FDriveOsInput::HasSdlKeyboardFocus(const TSharedPtr<FGenericWindow>& Native)
{
#if PLATFORM_LINUX
    // SDL moves its keyboard focus when it pumps the X FocusIn, in the same pump the editor
    // handles it, so this says the editor has seen the focus change, not just the window manager.
    using FGetWindow = void* (*)();
    static const FGetWindow GetKeyboardFocus = reinterpret_cast<FGetWindow>(dlsym(RTLD_DEFAULT, "SDL_GetKeyboardFocus"));
    return GetKeyboardFocus && Native.IsValid() && GetKeyboardFocus() == Native->GetOSWindowHandle();
#else
    (void)Native;
    return false;
#endif
}

uint64 FDriveOsInput::XActiveWindow(bool* bOutWmReports)
{
    if (bOutWmReports)
    {
        *bOutWmReports = false;
    }
#if PLATFORM_LINUX
    FX11Api& Api = GetApi();
    using FIntern = XAtom (*)(XDisplay, const char*, int);
    static void* const Xlib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    static const FIntern Intern = Xlib ? reinterpret_cast<FIntern>(dlsym(Xlib, "XInternAtom")) : nullptr;
    if (!Api.IsValid() || !Intern)
    {
        return 0;
    }
    static const XAtom NetActiveWindow = Intern(Api.Display, "_NET_ACTIVE_WINDOW", /*only_if_exists*/ 0);
    XAtom Type = 0;
    int Format = 0;
    unsigned long Count = 0;
    unsigned long After = 0;
    unsigned char* Data = nullptr;
    uint64 Active = 0;
    // 33 = XA_WINDOW, 0 = Success. Format-32 items come back as C longs.
    if (Api.GetWindowProperty(Api.Display, Api.DefaultRootWindow(Api.Display), NetActiveWindow, 0, 1, /*delete*/ 0, 33,
            &Type, &Format, &Count, &After, &Data) == 0 && Data)
    {
        if (Format == 32 && Count == 1)
        {
            Active = static_cast<uint64>(*reinterpret_cast<unsigned long*>(Data));
        }
        Api.Free(Data);
    }
    // Type None: the root has no _NET_ACTIVE_WINDOW at all, i.e. no EWMH window manager runs
    // (a bare Xvfb / Xephyr from editor_start), as opposed to one reporting no active window.
    if (bOutWmReports)
    {
        *bOutWmReports = Type != 0;
    }
    return Active;
#else
    return 0;
#endif
}

bool FDriveOsInput::RaiseXWindow(uint64 WindowId)
{
#if PLATFORM_LINUX
    // From PinWright's own connection, so nothing sends _NET_ACTIVE_WINDOW: SDL_RaiseWindow does
    // (SDL_x11window.c X11_RaiseWindow, hint SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED), which can take
    // keyboard focus or, on GNOME, show an "is ready" notification (LinuxApplication.cpp, the engine
    // clears that hint around its own raise for this reason). A reparenting window manager receives
    // this restack as a ConfigureRequest and may decline it; whether it then still flags the window
    // as demanding attention is up to the window manager (not verified for mutter).
    FX11Api& Api = GetApi();
    using FRaise = int (*)(XDisplay, XWindow);
    static void* const Xlib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    static const FRaise Raise = Xlib ? reinterpret_cast<FRaise>(dlsym(Xlib, "XRaiseWindow")) : nullptr;
    if (!Api.IsValid() || !Raise || WindowId == 0)
    {
        return false;
    }
    const XErrorHandler Previous = Api.SetErrorHandler(&IgnoreXError);
    Raise(Api.Display, static_cast<XWindow>(WindowId));
    Api.Flush(Api.Display);
    Api.SetErrorHandler(Previous);
    return true;
#else
    (void)WindowId;
    return false;
#endif
}

bool FDriveOsInput::ProbeGrabs(FGrabState& Out)
{
#if PLATFORM_LINUX
    FX11Api& Api = GetApi();
    if (!Api.IsValid())
    {
        return false;
    }
    Out.bPointerGrabbed = IsGrabbedByAnother(Api, /*bPointer*/ true);
    Out.bKeyboardGrabbed = IsGrabbedByAnother(Api, /*bPointer*/ false);
    Out.bHeldByThisEditor = SdlHoldsGrab();
    Out.GrabWindow = DescribeOwnGrabWindow();
    return true;
#else
    (void)Out;
    return false;
#endif
}

FString FDriveOsInput::DisplayLockPath()
{
#if PLATFORM_LINUX
    return LockPathFor(FPlatformMisc::GetEnvironmentVariable(TEXT("DISPLAY")), static_cast<uint32>(getuid()));
#elif PLATFORM_WINDOWS
    return DriveOsInputWindows::LockName();
#else
    return FString();
#endif
}

FDriveOsInput::FDisplayLock::FDisplayLock(const FString& Path, double TimeoutSeconds)
{
#if PLATFORM_LINUX
    // O_NOFOLLOW: /tmp is a shared directory.
    Fd = open(TCHAR_TO_UTF8(*Path), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (Fd < 0)
    {
        Error = FString::Printf(TEXT("The os_input lock file '%s' could not be opened (errno %d); nothing was injected."), *Path, errno);
        return;
    }

    // Poll rather than block in flock: a blocking flock cannot time out.
    const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
    while (flock(Fd, LOCK_EX | LOCK_NB) != 0)
    {
        if (errno != EWOULDBLOCK && errno != EINTR)
        {
            Error = FString::Printf(TEXT("flock on the os_input lock file '%s' failed (errno %d); nothing was injected."), *Path, errno);
            close(Fd);
            Fd = -1;
            return;
        }
        if (FPlatformTime::Seconds() >= Deadline)
        {
            char Buf[16] = {};
            if (pread(Fd, Buf, sizeof(Buf) - 1, 0) > 0)
            {
                HolderPid = static_cast<uint32>(strtoul(Buf, nullptr, 10));
            }
            close(Fd);
            Fd = -1;
            bTimedOut = true;
            Error = FString::Printf(
                TEXT("Another os_input injection on this X display (pid %u) held the pointer lock '%s' for more than %.1f s, so nothing was injected. Retry once it finishes; a stuck holder releases the lock when its process exits."),
                HolderPid, *Path, TimeoutSeconds);
            return;
        }
        FPlatformProcess::Sleep(0.01f);
    }

    char Buf[16];
    const int Len = snprintf(Buf, sizeof(Buf), "%d\n", static_cast<int>(getpid()));
    // Best effort: a missing pid only makes a peer's timeout message say "pid 0".
    if (ftruncate(Fd, 0) == 0)
    {
        (void)!pwrite(Fd, Buf, Len, 0);
    }
#elif PLATFORM_WINDOWS
    Mutex = DriveOsInputWindows::AcquireLock(Path, TimeoutSeconds, bTimedOut, Error);
#else
    (void)Path;
    (void)TimeoutSeconds;
    Error = TEXT("The os_input display lock is Linux-only.");
#endif
}

FDriveOsInput::FDisplayLock::~FDisplayLock()
{
#if PLATFORM_LINUX
    if (Fd >= 0)
    {
        // Closing the last descriptor of the open file releases the flock.
        close(Fd);
    }
#elif PLATFORM_WINDOWS
    DriveOsInputWindows::ReleaseLock(Mutex);
#endif
}

bool FDriveOsInput::IsPointerAt(const FIntPoint& Target, FIntPoint& OutPointer)
{
#if PLATFORM_LINUX
    FX11Api& Api = GetApi();
    return Api.IsValid() && QueryPointerPos(Api, OutPointer) && OutPointer == Target;
#elif PLATFORM_WINDOWS
    return DriveOsInputWindows::IsPointerAt(Target, OutPointer);
#else
    (void)Target;
    (void)OutPointer;
    return false;
#endif
}

bool FDriveOsInput::CheckPointerFree(FDriveInjectFailure& OutFailure)
{
#if PLATFORM_LINUX
    const FString LockPath = DisplayLockPath();
    const FDisplayLock Lock(LockPath, LockTimeoutSeconds);
    if (!LockHeldOrFail(Lock, LockPath, OutFailure))
    {
        return false;
    }
    FX11Api& Api = GetApi();
    if (!Api.IsValid())
    {
        Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED, Api.Error);
        return false;
    }
    return !RefuseIfPointerGrabbed(Api, OutFailure);
#else
    (void)OutFailure;
    return true;
#endif
}

bool FDriveOsInput::IsActiveEnough(bool bWmReportsActive, uint64 Active, uint64 ActivationXWindow, bool bSdlFocus)
{
    return bSdlFocus && (!bWmReportsActive || Active == ActivationXWindow);
}

bool FDriveOsInput::MoveTo(const FVector2D& ScreenPos, FDriveInjectFailure& OutFailure)
{
    // A Slate-path hover hold forces the inactive-input flag; real input must not run under it.
    FDriveInput::ReleaseHoverHold();
#if PLATFORM_LINUX
    const FString LockPath = DisplayLockPath();
    const FDisplayLock Lock(LockPath, LockTimeoutSeconds);
    return LockHeldOrFail(Lock, LockPath, OutFailure) && MoveUnlocked(ScreenPos, OutFailure);
#elif PLATFORM_WINDOWS
    return DriveOsInputWindows::MoveTo(ScreenPos, OutFailure);
#else
    (void)ScreenPos;
    FString Error;
    IsAvailable(Error);
    Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED, Error);
    return false;
#endif
}

bool FDriveOsInput::ClickAt(const FVector2D& ScreenPos, EDriveMouseButton Button, FDriveInjectFailure& OutFailure)
{
    // A Slate-path hover hold forces the inactive-input flag; real input must not run under it.
    FDriveInput::ReleaseHoverHold();
#if PLATFORM_LINUX
    // One lock across motion, checks, press and release: no peer injector may move the
    // shared pointer between our motion and our press, or during the hold.
    const FString LockPath = DisplayLockPath();
    const FDisplayLock Lock(LockPath, LockTimeoutSeconds);
    if (!LockHeldOrFail(Lock, LockPath, OutFailure))
    {
        return false;
    }
    // The caller checked, this frame, that the target's X window is on this path; an unchanged
    // top-level window after the motion means it still is, whichever process a new window has.
    const TArray<uint64> PathBefore = XWindowPathAt(ScreenPos);
    // Likewise the active window: the caller waited for the target to be it (#432), and a press
    // into a window that lost it during the motion would only focus that window again.
    const uint64 ActiveBefore = XActiveWindow();
    if (!MoveUnlocked(ScreenPos, OutFailure))
    {
        return false;
    }

    if (!CheckPress(FIntPoint(FMath::RoundToInt(ScreenPos.X), FMath::RoundToInt(ScreenPos.Y)), OutFailure))
    {
        return false;
    }
    if (TopChanged(PathBefore, XWindowPathAt(ScreenPos)))
    {
        Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED,
            TEXT("A window was stacked over the target during the motion; the button was not pressed."));
        return false;
    }
    const uint64 ActiveAfter = XActiveWindow();
    if (ActiveAfter != ActiveBefore)
    {
        Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED,
            FString::Printf(TEXT("The active window changed during the motion (0x%llx to 0x%llx); a press now would only focus a window, so the button was not pressed. Retry."),
                ActiveBefore, ActiveAfter));
        return false;
    }

    FX11Api& Api = GetApi();
    const unsigned int XButton = static_cast<unsigned int>(ButtonToXButton(Button));
    Api.FakeButtonEvent(Api.Display, XButton, /*is_press*/ 1, 0);
    FlushAndWait(Api, PressHoldMs);
    Api.FakeButtonEvent(Api.Display, XButton, /*is_press*/ 0, 0);
    FlushAndWait(Api, ReleaseSettleMs);
    return true;
#elif PLATFORM_WINDOWS
    return DriveOsInputWindows::ClickAt(ScreenPos, Button, OutFailure);
#else
    (void)ScreenPos;
    (void)Button;
    FString Error;
    IsAvailable(Error);
    Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED, Error);
    return false;
#endif
}

bool FDriveOsInput::CheckPress(const FIntPoint& Target, FDriveInjectFailure& OutFailure)
{
    // The motion took ~0.25 s; a window raised over the point meanwhile must not get the press.
    FForeignWindow Foreign;
    if (FindForeignWindowAt(FVector2D(Target), Foreign))
    {
        Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED,
            FString::Printf(TEXT("X window 0x%llx '%s' (pid %u) was raised over the target during the motion; the button was not pressed."),
                Foreign.WindowId, *Foreign.Title, Foreign.Pid));
        return false;
    }

    // The lock only binds PinWright injectors; a human's mouse or a raw xdotool script can
    // still move the pointer, and a pointer grab can clamp the motion short of the target.
    // XTEST presses wherever the pointer IS, so check it is on the target right before.
    FIntPoint Pointer(0, 0);
    if (!IsPointerAt(Target, Pointer))
    {
        TSharedPtr<FJsonObject> Details = MakeShared<FJsonObject>();
        Details->SetNumberField(TEXT("x"), Target.X);
        Details->SetNumberField(TEXT("y"), Target.Y);
        Details->SetNumberField(TEXT("pointer_x"), Pointer.X);
        Details->SetNumberField(TEXT("pointer_y"), Pointer.Y);
        Fail(OutFailure, ErrorCodes::ERR_POINTER_MOVED,
            FString::Printf(TEXT("The pointer is at (%d, %d), not on the target (%d, %d), after the motion: another X client moved it, or a pointer grab confined it. The button was not pressed."),
                Pointer.X, Pointer.Y, Target.X, Target.Y),
            Details);
        return false;
    }
    return true;
}

TSharedPtr<FDriveOsInput::FDisplayLock> FDriveOsInput::BeginGesture(FIntPoint& OutPointer, FDriveInjectFailure& OutFailure)
{
    // A Slate-path hover hold forces the inactive-input flag; real input must not run under it.
    FDriveInput::ReleaseHoverHold();
#if PLATFORM_LINUX
    const FString LockPath = DisplayLockPath();
    TSharedPtr<FDisplayLock> Lock = MakeShared<FDisplayLock>(LockPath, LockTimeoutSeconds);
    FX11Api& Api = GetApi();
    if (!LockHeldOrFail(*Lock, LockPath, OutFailure))
    {
        return nullptr;
    }
    if (!Api.IsValid())
    {
        Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED, Api.Error);
        return nullptr;
    }
    if (RefuseIfPointerGrabbed(Api, OutFailure))
    {
        return nullptr;
    }
    if (!QueryPointerPos(Api, OutPointer))
    {
        Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED,
            TEXT("XQueryPointer failed; the pointer position could not be read, so nothing was injected."));
        return nullptr;
    }
    return Lock;
#elif PLATFORM_WINDOWS
    TSharedPtr<FDisplayLock> Lock = MakeShared<FDisplayLock>(DisplayLockPath(), LockTimeoutSeconds);
    return DriveOsInputWindows::BeginGesture(*Lock, OutPointer, OutFailure) ? Lock : nullptr;
#else
    (void)OutPointer;
    FString Error;
    IsAvailable(Error);
    Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED, Error);
    return nullptr;
#endif
}

void FDriveOsInput::SendMotion(const FIntPoint& Point)
{
#if PLATFORM_LINUX
    FX11Api& Api = GetApi();
    if (Api.IsValid())
    {
        Api.FakeMotionEvent(Api.Display, -1, Point.X, Point.Y, 0);
        Api.Flush(Api.Display);
    }
#elif PLATFORM_WINDOWS
    DriveOsInputWindows::SendMotion(Point);
#else
    (void)Point;
#endif
}

void FDriveOsInput::SendButton(EDriveMouseButton Button, bool bPress)
{
#if PLATFORM_LINUX
    FX11Api& Api = GetApi();
    if (Api.IsValid())
    {
        Api.FakeButtonEvent(Api.Display, static_cast<unsigned int>(ButtonToXButton(Button)), bPress ? 1 : 0, 0);
        Api.Flush(Api.Display);
    }
#elif PLATFORM_WINDOWS
    DriveOsInputWindows::SendButton(Button, bPress);
#else
    (void)Button;
    (void)bPress;
#endif
}

bool FDriveOsInput::TypeText(const FString& Text, FDriveInjectFailure& OutFailure)
{
    // A Slate-path hover hold forces the inactive-input flag; real input must not run under it.
    FDriveInput::ReleaseHoverHold();
#if PLATFORM_LINUX
    const FString LockPath = DisplayLockPath();
    const FDisplayLock Lock(LockPath, LockTimeoutSeconds);
    if (!LockHeldOrFail(Lock, LockPath, OutFailure))
    {
        return false;
    }
    FX11Api& Api = GetApi();
    if (!Api.IsValid())
    {
        Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED, Api.Error);
        return false;
    }
    // Declared before the keyboard, so its restores still run under the handler.
    const XErrorHandler Previous = Api.SetErrorHandler(&IgnoreXError);
    ON_SCOPE_EXIT { Api.SetErrorHandler(Previous); };
    FXKeyboard Keyboard(Api);
    if (!Keyboard.bValid)
    {
        FailNoXkb(OutFailure);
        return false;
    }

    // Every character is placed on a key before the first one is sent, so text with a character
    // the keymap lacks types nothing rather than a prefix.
    struct FPlanned { int32 Start; int32 Len; FXkbKey Key; };
    TArray<FPlanned> Plan;
    TArray<FString> Untypable;
    for (int32 Index = 0; Index < Text.Len();)
    {
        uint32 CodePoint = static_cast<uint32>(Text[Index]);
        int32 Len = 1;
        if (CodePoint == '\r' && Text.IsValidIndex(Index + 1) && Text[Index + 1] == TEXT('\n'))
        {
            Len = 2;   // "\r\n" is one Return
        }
        else if (CodePoint >= 0xd800 && CodePoint < 0xdc00 && Text.IsValidIndex(Index + 1)
            && static_cast<uint32>(Text[Index + 1]) >= 0xdc00 && static_cast<uint32>(Text[Index + 1]) < 0xe000)
        {
            CodePoint = 0x10000 + ((CodePoint - 0xd800) << 10) + (static_cast<uint32>(Text[Index + 1]) - 0xdc00);
            Len = 2;
        }
        FXkbKey Key;
        if (!FindKeysym(Keyboard.Keymap, Keyboard.MinKeycode, Keyboard.ActiveGroup, Keyboard.MaxLevel, CodePointToKeysym(CodePoint), Key))
        {
            Untypable.AddUnique(Text.Mid(Index, Len));
        }
        Plan.Add({ Index, Len, Key });
        Index += Len;
    }
    if (Untypable.Num() > 0)
    {
        TArray<TSharedPtr<FJsonValue>> List;
        for (const FString& Char : Untypable)
        {
            List.Add(MakeShared<FJsonValueString>(Char));
        }
        TSharedPtr<FJsonObject> Details = MakeShared<FJsonObject>();
        Details->SetArrayField(TEXT("untypable"), List);
        Fail(OutFailure, ErrorCodes::ERR_INVALID_ARGUMENT,
            FString::Printf(TEXT("No key in any layout group of this X display's keymap types '%s', so nothing was typed. Add a layout that has them as another group (setxkbmap -query lists the current ones; e.g. setxkbmap -layout us,ru, which changes the keymap for every application on that display, so prefer a private one from editor_start display:\"xvfb\"), or omit os_input to use the Slate path."),
                *FString::Join(Untypable, TEXT("', '"))),
            Details);
        return false;
    }
    if (IsGrabbedByAnother(Api, /*bPointer*/ false))
    {
        Keyboard.HasFocus();
        FailKeyboardFocus(Keyboard.Focus, Keyboard.FocusPid, Keyboard.FocusTitle, /*bKeyboardGrabbed*/ true, FString(), Text, OutFailure);
        return false;
    }

    Keyboard.UnlockCaps();
    for (const FPlanned& Char : Plan)
    {
        Keyboard.UseGroup(Char.Key.Group);
        bool bPressed = true;
        for (const unsigned int Modifier : Keyboard.LevelModifiers(Char.Key.Level))
        {
            bPressed = bPressed && Keyboard.PressGated(Modifier);
        }
        bPressed = bPressed && Keyboard.PressGated(static_cast<unsigned int>(Char.Key.Keycode));
        Keyboard.ReleaseHeld();
        if (!bPressed)
        {
            FailKeyboardFocus(Keyboard.Focus, Keyboard.FocusPid, Keyboard.FocusTitle, /*bKeyboardGrabbed*/ false,
                Text.Left(Char.Start), Text.Mid(Char.Start), OutFailure);
            return false;
        }
        FlushAndWait(Api, KeyStepMs);
    }
    return true;
#elif PLATFORM_WINDOWS
    return DriveOsInputWindows::TypeText(Text, OutFailure);
#else
    (void)Text;
    FString Error;
    IsAvailable(Error);
    Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED, Error);
    return false;
#endif
}

bool FDriveOsInput::SendKey(const FKey& Key, EDriveModifierKeys Modifiers, EDriveKeyAction Action, FDriveInjectFailure& OutFailure)
{
    // A Slate-path hover hold forces the inactive-input flag; real input must not run under it.
    FDriveInput::ReleaseHoverHold();
    uint32 Keysym = 0;
    uint32 Vk = 0;
    bool bShift = false;
    if (!KeyToOsKey(Key, Keysym, Vk, bShift))
    {
        Fail(OutFailure, ErrorCodes::ERR_INVALID_KEY,
            FString::Printf(TEXT("Key '%s' is not a keyboard key os_input can press. Omit os_input to inject it through Slate."), *Key.ToString()));
        return false;
    }
#if PLATFORM_LINUX
    (void)Vk;
    (void)bShift;   // X finds the level, and so the Shift, from the keymap
    const FString LockPath = DisplayLockPath();
    const FDisplayLock Lock(LockPath, LockTimeoutSeconds);
    if (!LockHeldOrFail(Lock, LockPath, OutFailure))
    {
        return false;
    }
    FX11Api& Api = GetApi();
    if (!Api.IsValid())
    {
        Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED, Api.Error);
        return false;
    }
    const XErrorHandler Previous = Api.SetErrorHandler(&IgnoreXError);
    ON_SCOPE_EXIT { Api.SetErrorHandler(Previous); };
    FXKeyboard Keyboard(Api);
    if (!Keyboard.bValid)
    {
        FailNoXkb(OutFailure);
        return false;
    }
    // By keysym in every group: Ctrl+A under a Cyrillic layout presses the A key in the group
    // that has 'a', which is what Slate's select-all matches.
    FXkbKey Found;
    if (!FindKeysym(Keyboard.Keymap, Keyboard.MinKeycode, Keyboard.ActiveGroup, Keyboard.MaxLevel, Keysym, Found))
    {
        Fail(OutFailure, ErrorCodes::ERR_INVALID_KEY,
            FString::Printf(TEXT("No key in any layout group of this X display's keymap carries key '%s' (keysym 0x%x), so nothing was pressed (setxkbmap -query lists the layouts). Omit os_input to inject it through Slate."),
                *Key.ToString(), Keysym));
        return false;
    }
    TArray<unsigned int> Chord;
    // Shift, Ctrl, Alt, Super, in FDriveInput::PressKey's order; then the level's own modifiers.
    const struct { EDriveModifierKeys Flag; unsigned int Code; const TCHAR* Name; } Mods[] = {
        { EDriveModifierKeys::Shift, Keyboard.ShiftCode, TEXT("Shift_L") },
        { EDriveModifierKeys::Ctrl, Keyboard.ControlCode, TEXT("Control_L") },
        { EDriveModifierKeys::Alt, Keyboard.AltCode, TEXT("Alt_L") },
        { EDriveModifierKeys::Cmd, Keyboard.SuperCode, TEXT("Super_L") },
    };
    for (const auto& Mod : Mods)
    {
        if (!EnumHasAnyFlags(Modifiers, Mod.Flag))
        {
            continue;
        }
        if (Mod.Code != 0 && Mod.Code != static_cast<unsigned int>(Found.Keycode))
        {
            Chord.AddUnique(Mod.Code);
        }
        if (Mod.Code == 0)
        {
            Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED,
                FString::Printf(TEXT("This X display's keymap has no %s key, so the modifier cannot be held; nothing was pressed."), Mod.Name));
            return false;
        }
    }
    for (const unsigned int Modifier : Keyboard.LevelModifiers(Found.Level))
    {
        if (Modifier != static_cast<unsigned int>(Found.Keycode))
        {
            Chord.AddUnique(Modifier);
        }
    }

    if (Action != EDriveKeyAction::Up && IsGrabbedByAnother(Api, /*bPointer*/ false))
    {
        Keyboard.HasFocus();
        FailKeyboardFocus(Keyboard.Focus, Keyboard.FocusPid, Keyboard.FocusTitle, /*bKeyboardGrabbed*/ true, FString(), FString(), OutFailure);
        return false;
    }

    Keyboard.UseGroup(Found.Group);
    if (Action != EDriveKeyAction::Up)
    {
        bool bPressed = true;
        for (const unsigned int Modifier : Chord)
        {
            bPressed = bPressed && Keyboard.PressGated(Modifier);
        }
        bPressed = bPressed && Keyboard.PressGated(static_cast<unsigned int>(Found.Keycode));
        if (!bPressed)
        {
            Keyboard.ReleaseHeld();
            FailKeyboardFocus(Keyboard.Focus, Keyboard.FocusPid, Keyboard.FocusTitle, /*bKeyboardGrabbed*/ false,
                FString(), FString(), OutFailure);
            return false;
        }
        if (Action == EDriveKeyAction::Down)
        {
            Keyboard.KeepHeld();   // released by a later action:up
        }
        Keyboard.ReleaseHeld();
    }
    else
    {
        // The up half of an earlier action:down: the key, then the chord in reverse.
        Keyboard.Release(static_cast<unsigned int>(Found.Keycode));
        for (int32 Index = Chord.Num() - 1; Index >= 0; --Index)
        {
            Keyboard.Release(Chord[Index]);
        }
    }
    FlushAndWait(Api, KeyStepMs);
    return true;
#elif PLATFORM_WINDOWS
    (void)Keysym;
    return DriveOsInputWindows::SendKey(Vk, bShift, Modifiers, Action, OutFailure);
#else
    (void)Modifiers;
    (void)Action;
    (void)Keysym;
    (void)Vk;
    (void)bShift;
    FString Error;
    IsAvailable(Error);
    Fail(OutFailure, ErrorCodes::ERR_INPUT_FAILED, Error);
    return false;
#endif
}
