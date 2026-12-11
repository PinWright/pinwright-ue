// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

// Epic's Unreal MCP toolsets (the experimental ToolsetRegistry plugin), reached without a
// link-time dependency: PinWright.uplugin does not name ToolsetRegistry, ModelContextProtocol or
// any toolset plugin, because naming one (even as Optional) would switch it on. Everything here
// goes through UE reflection on /Script/ToolsetRegistry.ToolsetRegistry, so the module compiles
// and loads the same on engines that do not ship the plugin; the registry is simply absent there.
namespace UnrealToolsets
{
    // True when Epic's registry class is loaded in this editor and reports itself available.
    bool IsAvailable();

    // The PLUGIN_DISABLED message: which plugins to enable, and how. PinWright enables none.
    FString UnavailableMessage();

    // Every registered toolset's schema as Epic's GetAllToolsetJsonSchemas returns it
    // ([{name, version, description, tools: [{name, description, inputSchema, ...}]}]).
    // Empty when the registry is unavailable.
    TArray<TSharedPtr<FJsonObject>> GetToolsetSchemas();

    // Markdown for one toolset: each tool's name, description, access mode and parameters.
    FString RenderToolsetPage(const TSharedPtr<FJsonObject>& Toolset);

    // Writes <wiki output>/unreal/<toolset>.md plus unreal/index.md when the registry is
    // available; otherwise removes the unreal/ folder so no stale page outlives the plugin.
    void WriteWikiPages();

    // Runs WriteWikiPages once Python's start-up scripts have registered their toolsets
    // (IPythonScriptPlugin::OnPythonInitialized fires after every init_unreal.py), or at once
    // when Python is absent or already initialized.
    void WriteWikiPagesAfterPythonStartup();
}
