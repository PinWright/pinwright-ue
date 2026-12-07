// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

// The owned-PIE start every plugin test uses instead of the engine's FStartPIECommand.
//
// FStartPIECommand starts PIE under whatever GameMode the world or the project resolves to, so a
// plugin test ran the host's game inside it: on a Lyra-based host the GameMode loaded a front-end
// experience whose CommonUI switched input to Menu mode and swallowed the keys
// editor.simulate_input was measuring, and an earlier run crashed in a host pawn's
// ReceiveAsyncPhysicsTick (board B-simulate-input-pie-runs-host-gamemode).
// FRequestPlaySessionParams::GameModeOverride is written onto the PIE world's WorldSettings
// before the game instance starts (PlayLevel.cpp, CreateInnerProcessPIEGameInstance), so it holds
// on any editor map and never touches the editor world. AGameModeBase brings the engine's plain
// APlayerController, ADefaultPawn and AHUD. Level-placed actors of a host map still begin play.

#include "CoreMinimal.h"
#include "DynamicRHI.h"
#include "Editor/UnrealEdEngine.h"
#include "Engine/Engine.h"
#include "GameFramework/GameModeBase.h"
#include "HAL/IConsoleManager.h"
#include "LevelEditor.h"
#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"
#include "PlayInEditorDataTypes.h"
#include "Tests/AutomationEditorCommon.h"
#include "UnrealEdGlobals.h"

// Host editor plugins also react to PIE start, and the GameMode override cannot stop them.
// PixelStreaming2's editor module creates a PIE streamer on FEditorDelegates::PostPIEStarted when
// PixelStreaming2.Editor.AutoStreamPIE is on (the default), and that streamer's input handler logs
// this Error once because GEngine is a UEditorEngine, not a UGameEngine (RTCInputHandler.cpp).
// Declared as exactly one expected error per PIE start, only when that path is live, so every
// owned-PIE test measures the same thing and no test needs a blanket bSuppressLogErrors.
//
// "Live" mirrors the plugin's own gates. The editor module binds its PostPIEStarted hook only in
// InitEditorStreaming, which runs from PixelStreaming2RTC's OnReady; the RTC module never becomes
// ready unless the dynamic RHI is D3D11, D3D12, Vulkan or Metal (PixelStreaming2RTCModule.cpp,
// StartupModule, OpenGL on Android only). Under -NullRHI it returns there, so a headless suite
// logs nothing. Then OnBeginPIE returns early unless the AutoStreamPIE CVar is on.
inline bool IsPixelStreamingPieStreamerLive()
{
    const ERHIInterfaceType RHIType = GDynamicRHI ? RHIGetInterfaceType() : ERHIInterfaceType::Hidden;
    const bool bSupportedRHI = RHIType == ERHIInterfaceType::D3D11
        || RHIType == ERHIInterfaceType::D3D12
        || RHIType == ERHIInterfaceType::Vulkan
        || RHIType == ERHIInterfaceType::Metal;
    const IConsoleVariable* AutoStreamPie =
        IConsoleManager::Get().FindConsoleVariable(TEXT("PixelStreaming2.Editor.AutoStreamPIE"));
    return bSupportedRHI
        && FModuleManager::Get().IsModuleLoaded(TEXT("PixelStreaming2Editor"))
        && AutoStreamPie && AutoStreamPie->GetBool();
}

// A host with CommonUI enabled creates UCommonUIActionRouterBase for the PIE local player, and its
// Initialize logs this Error once when CommonUI.Debug.CheckGameViewportClientValid is on (the
// default before UE 5.9) and the engine's game viewport client is not a UCommonGameViewportClient
// (CommonUIActionRouterBase.cpp). CommonUI is an optional plugin here, so the class is found by path.
inline bool IsCommonUiViewportClientCheckLive()
{
    const IConsoleVariable* CheckValid =
        IConsoleManager::Get().FindConsoleVariable(TEXT("CommonUI.Debug.CheckGameViewportClientValid"));
    const UClass* CommonViewportClient =
        FindObject<UClass>(nullptr, TEXT("/Script/CommonUI.CommonGameViewportClient"));
    return CheckValid && CheckValid->GetBool() && CommonViewportClient && GEngine
        && GEngine->GameViewportClientClass && !GEngine->GameViewportClientClass->IsChildOf(CommonViewportClient);
}

inline void ExpectHostPieStartErrors(FAutomationTestBase& Test)
{
    if (IsPixelStreamingPieStreamerLive())
    {
        Test.AddExpectedErrorPlain(TEXT("Cannot set target window - GEngine is not valid."),
            EAutomationExpectedErrorFlags::Contains, 1);
    }
    if (IsCommonUiViewportClientCheckLive())
    {
        Test.AddExpectedErrorPlain(TEXT("Using CommonUI without a CommonGameViewportClient derived game viewport client."),
            EAutomationExpectedErrorFlags::Contains, 1);
    }
}

DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FStartHostNeutralPieCommand, FAutomationTestBase*, Test);

inline bool FStartHostNeutralPieCommand::Update()
{
    ExpectHostPieStartErrors(*Test);

    FLevelEditorModule& LevelEditorModule =
        FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));

    // Same request FStartPIECommand builds (AutomationEditorCommon.cpp), plus the override.
    FRequestPlaySessionParams Params;
    Params.DestinationSlateViewport = LevelEditorModule.GetFirstActiveViewport();
    Params.GameModeOverride = AGameModeBase::StaticClass();
    if (GUnrealEd->CheckForPlayerStart() == nullptr)
    {
        FAutomationEditorCommonUtils::SetPlaySessionStartToActiveViewport(Params);
    }
    GUnrealEd->RequestPlaySession(Params);
    return true;
}
