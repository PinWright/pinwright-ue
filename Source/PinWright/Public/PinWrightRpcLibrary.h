// Copyright (c) 2026 Alexander Penkin. MIT License.

// PinWrightRpcLibrary.h - every PinWright RPC method, callable from the editor's own Python.
//
// The Python front end is Content/Python/pinwright.py (`pinwright.actor.list()`); these two
// functions are what it calls. A call runs in-process through the same dispatcher the MCP
// transport feeds (UPinWrightRuntimeSubsystem::CallInProcess), so parameter validation, the
// tick-safety and Saving/GC deferrals, and every handler behave exactly as for an MCP caller;
// only the HTTP layer's auth, readiness and modal checks are absent, because there is no HTTP.
//
// Following PinWrightPackageLibrary: static and BlueprintCallable on a UBlueprintFunctionLibrary
// in an Editor module with LoadingPhase "Default", the ordinary route to
// `unreal.PinWrightRpcLibrary.<snake_case_name>()`. No out-parameters, for the reason recorded
// there (PyGenUtil folds them into an always-truthy tuple), so both functions return JSON text.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "PinWrightRpcLibrary.generated.h"

UCLASS()
class PINWRIGHT_API UPinWrightRpcLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    /**
     * Run one RPC method and return its answer as a JSON object:
     * {"success": true, "result": {...}} or
     * {"success": false, "error": "<message>", "code": "<ERROR_CODE>", "result": {...}?}.
     *
     * ParamsJson is the method's params object as JSON text; empty means {}.
     *
     * ClientId names the caller to editor.quit's in-use guard, as the X-PinWright-Client header
     * does for an HTTP caller: the pinwright module sends "pinwright-python", and its
     * pinwright.PinWright toolset (Epic's MCP server) "unreal-mcp". Empty is the anonymous caller.
     *
     * Never blocks the game thread. A method that has not answered when the call returns - one
     * the dispatcher deferred to a safe point, one that finishes in a later tick, or a
     * long-running job - comes back as {"success": true, "pending": true, "ticket": "<id>"}.
     * Poll it with Call("system.job_status", {"ticket_id": "<id>"}) on a later tick; waiting for
     * it inside the same call can never complete, because the work needs the game thread.
     *
     * A call made while an RPC is already running (a script inside python.execute) runs at once
     * inside that request instead of queueing behind it. Game thread only.
     */
    UFUNCTION(BlueprintCallable, Category = "PinWright|RPC")
    static FString Call(const FString& Method, const FString& ParamsJson, const FString& ClientId = TEXT(""));

    /**
     * Every registered method as JSON: {"methods": [{"name", "category", "summary", "mutating",
     * "readOnly", "params": [{"name", "type", "description", "required", "default"?, "aliases"?}]}]},
     * sorted by name.
     */
    UFUNCTION(BlueprintCallable, Category = "PinWright|RPC")
    static FString ListMethods();
};
