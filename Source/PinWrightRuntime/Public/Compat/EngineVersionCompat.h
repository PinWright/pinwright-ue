// Copyright (c) 2026 Alexander Penkin. MIT License.

// EngineVersionCompat.h
// Pulls in the engine's version-comparison macros and back-fills the ones that are
// missing on older engines so the plugin can use a single comparison vocabulary on
// UE 5.5-5.9. Include this instead of "Misc/EngineVersionComparison.h" wherever the
// UE_VERSION_* macros are used.
//
// Through UE 5.5, Misc/EngineVersionComparison.h defines only UE_VERSION_NEWER_THAN and
// UE_VERSION_OLDER_THAN; UE_VERSION_NEWER_THAN_OR_EQUAL was added in 5.6. We define it
// here on engines that lack it, reusing the engine's own UE_GREATER_SORT / ENGINE_*_VERSION
// machinery so the result matches the 5.6+ definition exactly (tiebreaker = true).

#pragma once

#include "Misc/EngineVersionComparison.h"

#ifndef UE_VERSION_NEWER_THAN_OR_EQUAL
#define UE_VERSION_NEWER_THAN_OR_EQUAL(MajorVersion, MinorVersion, PatchVersion) \
    UE_GREATER_SORT(ENGINE_MAJOR_VERSION, MajorVersion, UE_GREATER_SORT(ENGINE_MINOR_VERSION, MinorVersion, UE_GREATER_SORT(ENGINE_PATCH_VERSION, PatchVersion, true)))
#endif

// UE 5.8 removed the ResetLoaders call from UObject::Rename and deprecated
// REN_ForceNoResetLoaders; REN_AllowPackageLinkerMismatch is the 5.8 spelling for
// "intentionally leave the package linker referencing the old names". Pre-5.8 keeps
// the old flag so Rename still skips the ResetLoaders it would otherwise run.
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 8, 0)
#define MCP_REN_NO_RESET_LOADERS REN_AllowPackageLinkerMismatch
#else
#define MCP_REN_NO_RESET_LOADERS REN_ForceNoResetLoaders
#endif

// UE 5.8 deprecated the FCoreDelegates::OnPostEngineInit static member in favor of the
// GetOnPostEngineInit() accessor (which does not exist on older engines). Expands to the
// delegate reference on every supported engine.
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 8, 0)
#define MCP_ON_POST_ENGINE_INIT FCoreDelegates::GetOnPostEngineInit()
#else
#define MCP_ON_POST_ENGINE_INIT FCoreDelegates::OnPostEngineInit
#endif

// ForEachObjectWithPackage's `bool bIncludeNestedObjects` parameter was deprecated in
// UE 5.8 in favor of the EGetObjectsFlags enum (which does not exist on older engines).
// This constant spells "exclude nested objects" on every supported engine.
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 8, 0)
#define MCP_FOREACH_EXCLUDE_NESTED_OBJECTS EGetObjectsFlags::None
#else
#define MCP_FOREACH_EXCLUDE_NESTED_OBJECTS false
#endif

// Through UE 5.7, UDataLayerInstance shadows UObject::GetFName() with a private override and the
// instance name is read through the public GetDataLayerFName(). UE 5.8 dropped the private
// shadow and deprecated GetDataLayerFName in favour of GetFName.
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 8, 0)
#define MCP_DATA_LAYER_INSTANCE_FNAME(Instance) ((Instance)->GetFName())
#else
#define MCP_DATA_LAYER_INSTANCE_FNAME(Instance) ((Instance)->GetDataLayerFName())
#endif

// UE 5.8 reduced FSoundWaveProxy to a handle on the wave's published FSoundWaveData: USoundWave
// gained GetSoundWaveProxy() (CreateSoundWaveProxy() is deprecated there) and the proxy's
// GetSoundWaveData() was renamed GetSoundWaveDataRef(). Both spellings reach the same
// FSoundWaveData; the expansion is a shared pointer pre-5.8 and a shared reference from 5.8, so
// bind it with `auto`.
// Pre-5.8 the wave's cached Proxy is a TSharedPtr that starts null and stays null whenever
// FApp::CanEverRenderAudio() is false (-nosound), which CreateSoundWaveProxy() returns as-is, so
// going through the wave's accessor dereferences null under an audio-less automation run. From
// 5.8 that member is a TSharedRef and cannot be null. Construct the proxy directly instead: it
// takes a handle on the wave's own FSoundWaveData, the object UpdatePlatformData() publishes to.
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 8, 0)
#define MCP_SOUND_WAVE_DATA(Wave) ((Wave)->GetSoundWaveProxy()->GetSoundWaveDataRef())
#else
#define MCP_SOUND_WAVE_DATA(Wave) (FSoundWaveProxy(Wave).GetSoundWaveData())
#endif

// FViewport::AsSceneViewport() arrived in UE 5.8. Before that, the game viewport's FSceneViewport
// is reached through UGameViewportClient::GetGameViewport(); it is the same object the client's
// Viewport points at whenever that viewport is a scene viewport, so the identity test reproduces
// the 5.8 accessor's "null unless this really is an FSceneViewport" contract. Expands to an
// FSceneViewport* and requires Slate/SceneViewport.h at the call site.
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 8, 0)
#define MCP_GAME_SCENE_VIEWPORT(Client) \
    ((Client)->Viewport ? (Client)->Viewport->AsSceneViewport() : nullptr)
#else
#define MCP_GAME_SCENE_VIEWPORT(Client) \
    (static_cast<FViewport*>((Client)->GetGameViewport()) == (Client)->Viewport \
        ? (Client)->GetGameViewport() : nullptr)
#endif

// IGameLayerManager::AsWidget() arrived in UE 5.8, where SGameLayerManager implements it as
// SharedThis(this). Before that the interface has no widget accessor, so recover the widget with
// the same side-cast: SGameLayerManager is the engine's only implementation and derives from both
// SCompoundWidget and IGameLayerManager. Expands to a TSharedRef<SWidget>-convertible value and
// requires Slate/SGameLayerManager.h at the call site.
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 8, 0)
#define MCP_GAME_LAYER_MANAGER_WIDGET(ManagerPtr) ((ManagerPtr)->AsWidget())
#else
#define MCP_GAME_LAYER_MANAGER_WIDGET(ManagerPtr) \
    (StaticCastSharedPtr<SGameLayerManager>(ManagerPtr).ToSharedRef())
#endif

// FOverlapResult::GetItemIndex() arrived in UE 5.7, when the engine stopped gating the stored
// item index on the component's bMultiBodyOverlap at fill time and deferred that decision to the
// accessor. Through 5.6 the public ItemIndex member already carries the gated value
// (CollisionConversions.cpp: `OutOverlap.ItemIndex = OwnerComponent->bMultiBodyOverlap ?
// BodyInst->InstanceBodyIndex : INDEX_NONE`), so reading the member pre-5.7 yields exactly what
// the 5.7+ accessor returns: the per-body index for a multi-body component, INDEX_NONE otherwise.
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 7, 0)
#define MCP_OVERLAP_ITEM_INDEX(Overlap) ((Overlap).GetItemIndex())
#else
#define MCP_OVERLAP_ITEM_INDEX(Overlap) ((Overlap).ItemIndex)
#endif
