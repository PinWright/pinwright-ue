// Copyright (c) 2026 Alexander Penkin. MIT License.

// GameFeaturesHandler.cpp — game_features.* namespace: read-only introspection of
// the Game Features subsystem (UGameFeaturesSubsystem).
//
// Game Feature plugins gate whole gameplay slices on Lyra-derived hosts. Without
// this surface an agent cannot see which GF plugins exist or what lifecycle state
// (Installed/Registered/Loaded/Active) each is in, so "why is this feature not
// running" debugging is blind. This is a distinct concern from game_framework.*
// (GameFrameworkHandler.cpp), which authors GameMode/GameState Blueprints and
// never touches the Game Features subsystem.
//
// Registration is UNCONDITIONAL so discovery lists game_features.* even where the
// GameFeatures plugin is not compiled into the running editor — only the handler
// body branches on the MCP_HAS_GAMEFEATURES gate. Build.cs soft-links the
// GameFeatures module via TryAddConditionalModule; the gate follows the presence
// of that module's public header. Mirrors the optional-engine-plugin pattern in
// Handlers/Water/WaterHandler.cpp.
//
// Scope: this file ships only the read-only `list` verb, whose enumeration is
// fully verifiable on any host (an empty array on a host that enables no GF
// plugins still proves the subsystem was queried and the response was shaped).
// State mutation (game_features.set_state) and per-plugin action readback
// (game_features.get_actions) are deferred: both need a GameFeatures-enabled
// host with a live GF plugin to exercise and verify.

#include "Handlers/HandlerRegistration.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ParamSpec.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/Engine.h"

// GameFeatures support — conditional on the subsystem's public header being reachable,
// which is true exactly when Build.cs soft-linked the GameFeatures module via
// TryAddConditionalModule. Drives the namespace body.
#if __has_include("GameFeaturesSubsystem.h")
#include "GameFeaturesSubsystem.h"
#include "GameFeatureTypes.h"
#define MCP_HAS_GAMEFEATURES 1

#else
#define MCP_HAS_GAMEFEATURES 0
#endif

// ---- game_features.list ----
REGISTER_RPC_HANDLER("game_features.list", "game_features",
    "List every registered Game Feature plugin with its URL and current lifecycle "
    "state (Installed/Registered/Loaded/Active, plus transition/error states). "
    "Read-only. The plugins array is empty on a host that enables no Game Feature "
    "plugins. Distinct from game_framework.* (GameMode/GameState authoring).",
    RPC_NO_PARAMS)
{
#if MCP_HAS_GAMEFEATURES
    UGameFeaturesSubsystem* GameFeatures = GEngine
        ? GEngine->GetEngineSubsystem<UGameFeaturesSubsystem>()
        : nullptr;
    if (!GameFeatures)
    {
        // The module is linked but the engine subsystem was not created — report it
        // honestly rather than fabricating an empty list (which would falsely imply
        // "zero GF plugins" when the truth is "could not query").
        Ctx.SendError(TEXT("GAME_FEATURES_NOT_AVAILABLE"),
            TEXT("GameFeatures engine subsystem is not available in this editor session."));
        return true;
    }

    TArray<TSharedPtr<FJsonValue>> Plugins;
    GameFeatures->ForEachGameFeature([&Plugins](FGameFeatureInfo&& Info)
    {
        TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
        Entry->SetStringField(TEXT("name"), Info.Name);
        Entry->SetStringField(TEXT("url"), Info.URL);
        Entry->SetStringField(TEXT("state"), UE::GameFeatures::ToString(Info.CurrentState));
        Entry->SetBoolField(TEXT("loadedAsBuiltIn"), Info.bLoadedAsBuiltIn);
        Plugins.Add(MakeShared<FJsonValueObject>(Entry));
    });

    TSharedPtr<FJsonObject> Resp = MakeShared<FJsonObject>();
    Resp->SetArrayField(TEXT("plugins"), Plugins);
    Resp->SetNumberField(TEXT("count"), Plugins.Num());
    Ctx.SendSuccess(Resp);
    return true;
#else
    Ctx.SendError(TEXT("GAME_FEATURES_NOT_AVAILABLE"),
        TEXT("GameFeatures module headers were not compiled into PinWright. Enable "
             "the GameFeatures plugin for this engine and rebuild."));
    return true;
#endif
}
