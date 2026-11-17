// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Dispatch/WorldPrecondition.h"

#include "Dispatch/SafePoint.h"
#include "Handlers/ErrorCodes.h"
#include "Handlers/Editor/PieWorldSelector.h"
#include "Handlers/HandlerContext.h"
#include "Dispatch/PinWrightWorld.h"

#include "Dom/JsonObject.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "UObject/Package.h"

namespace PinWrightWorldPrecondition
{
namespace
{
    UWorld* ResolvePieAwareWorld()
    {
        return PinWright::GetTargetWorld();
    }

    // The world a mutating verb targets by default: the editor world in the editor (never PIE),
    // the game world in a game process.
    UWorld* ResolveDefaultWorld()
    {
        return PinWright::IsGameProcess() ? PinWright::GetTargetWorld() : PinWright::GetEditorWorldOrNull();
    }

    bool UsesPieAwareWorld(const FString& Method)
    {
        return Method.Equals(TEXT("effect.spawn_niagara"), ESearchCase::IgnoreCase) ||
            Method.StartsWith(TEXT("ui."), ESearchCase::IgnoreCase);
    }

    FString GetWorldPackageId(const UWorld* World)
    {
        return World && World->GetOutermost()
            ? World->GetOutermost()->GetName()
            : FString();
    }
}

UWorld* SelectScreenshotWorld(
    const bool bHasGameViewport, UWorld* GameViewportWorld, UWorld* EditorWorld)
{
    return bHasGameViewport ? GameViewportWorld : EditorWorld;
}

ESelectorTarget ResolveSelectorTarget(const FString& Method, const TSharedPtr<FJsonObject>& Params,
    const TArray<PieWorldSelector::FPieContextInfo>& Contexts, int32& OutIndex)
{
    OutIndex = INDEX_NONE;
    // The verbs that resolve `world` through ResolveGameWorld. Other families' `world` params have
    // their own grammars ('auto'/'editor'/'pie', 'preview', ...) and keep the family default.
    if (!Method.Equals(TEXT("editor.screenshot"), ESearchCase::IgnoreCase)
        && !Method.StartsWith(TEXT("ui."), ESearchCase::IgnoreCase))
    {
        return ESelectorTarget::Default;
    }
    // Only an explicit selector moves the target. Omitted, every such verb's default (the sole PIE
    // world, else no PIE) is already the family default, and a ui.* verb that declares no `world`
    // never reaches here with one (the dispatcher refuses the undeclared key first).
    FString Selector;
    if (!Params.IsValid() || !Params->TryGetStringField(TEXT("world"), Selector)
        || Selector.TrimStartAndEnd().IsEmpty())
    {
        return ESelectorTarget::Default;
    }
    FString ErrorCode;
    FString ErrorMessage;
    if (!PieWorldSelector::ResolveGameWorld(Selector, Contexts, OutIndex, ErrorCode, ErrorMessage))
    {
        return ESelectorTarget::SelectorFailed;
    }
    return OutIndex == INDEX_NONE ? ESelectorTarget::Default : ESelectorTarget::Pie;
}

UWorld* ResolveTargetWorldForMethod(const FString& Method)
{
    if (Method.Equals(TEXT("editor.screenshot"), ESearchCase::IgnoreCase))
    {
        // Same branch test as the handler's capture: the game/PIE viewport whenever it exists.
        const UGameViewportClient* GameViewport = GEngine ? GEngine->GameViewport.Get() : nullptr;
        return SelectScreenshotWorld(GameViewport != nullptr,
            GameViewport ? GameViewport->GetWorld() : nullptr,
            ResolveDefaultWorld());
    }
    if (UsesPieAwareWorld(Method))
    {
        return ResolvePieAwareWorld();
    }
    return ResolveDefaultWorld();
}

bool IsMutatingMethod(const FString& Method)
{
    // The dispatcher owns the registration flag. Keep this symbol as a narrow
    // compatibility answer for legacy callers without consulting any leaf-name
    // heuristic; only the explicit safe-point effect table can answer here.
    return PinWrightSafePoint::IsTickUnsafeMethod(Method);
}

FString GetActiveWorldId()
{
    const UWorld* World = ResolveTargetWorldForMethod(TEXT(""));
    return World ? World->GetPathName() : FString();
}

FString GetWorldIdForMethod(const FString& Method)
{
    const UWorld* World = ResolveTargetWorldForMethod(Method);
    return World ? World->GetPathName() : FString();
}

namespace
{
    bool ValidateExpectedWorld(
        const FString& Method,
        const TSharedPtr<FJsonObject>& Params,
        const TFunction<void(const FString&, const FString&, const TSharedPtr<FJsonObject>&)>& SendError)
    {
        if (!Params.IsValid() || !Params->HasField(ParamName))
        {
            return true;
        }

        FString ExpectedWorld;
        if (!Params->TryGetStringField(ParamName, ExpectedWorld) || ExpectedWorld.IsEmpty())
        {
            TSharedPtr<FJsonObject> Details = MakeShared<FJsonObject>();
            Details->SetStringField(TEXT("world"), GetWorldIdForMethod(Method));
            SendError(ErrorCodes::ERR_INVALID_PARAMS,
                TEXT("expectWorld must be a non-empty world object path or package path"),
                Details);
            return false;
        }

        const TArray<PieWorldSelector::FPieContextInfo> Contexts = PieWorldSelector::GatherPieContexts();
        int32 PieIndex = INDEX_NONE;
        const ESelectorTarget SelectorTarget = ResolveSelectorTarget(Method, Params, Contexts, PieIndex);
        if (SelectorTarget == ESelectorTarget::SelectorFailed)
        {
            return true;
        }
        const UWorld* TargetWorld = SelectorTarget == ESelectorTarget::Pie
            ? Contexts[PieIndex].World
            : ResolveTargetWorldForMethod(Method);
        const FString ActualWorld = TargetWorld ? TargetWorld->GetPathName() : FString();
        const FString ActualPackage = GetWorldPackageId(TargetWorld);
        if (ExpectedWorld.Equals(ActualWorld, ESearchCase::IgnoreCase) ||
            ExpectedWorld.Equals(ActualPackage, ESearchCase::IgnoreCase))
        {
            return true;
        }

        TSharedPtr<FJsonObject> Details = MakeShared<FJsonObject>();
        Details->SetStringField(TEXT("expectedWorld"), ExpectedWorld);
        Details->SetStringField(TEXT("world"), ActualWorld);
        SendError(ErrorCodes::ERR_WORLD_MISMATCH,
            FString::Printf(
                TEXT("World precondition failed: expected '%s', but the target world is '%s'"),
                *ExpectedWorld, ActualWorld.IsEmpty() ? TEXT("<none>") : *ActualWorld),
            Details);
        return false;
    }
}

bool Validate(FHandlerContext& Ctx, const TSharedPtr<FJsonObject>& Params)
{
    return ValidateExpectedWorld(Ctx.GetMethod(), Params,
        [&Ctx](const FString& ErrorCode, const FString& Message,
               const TSharedPtr<FJsonObject>& Details)
        {
            Ctx.SendError(ErrorCode, Message, Details);
        });
}

bool Validate(FAsyncResponseToken& Token, const TSharedPtr<FJsonObject>& Params)
{
    return ValidateExpectedWorld(Token.Method, Params,
        [&Token](const FString& ErrorCode, const FString& Message,
                 const TSharedPtr<FJsonObject>& Details)
        {
            Token.SendError(ErrorCode, Message, Details);
        });
}

void AddWorldField(const TSharedPtr<FJsonObject>& Result)
{
    AddWorldField(Result, FString());
}

void AddWorldField(const TSharedPtr<FJsonObject>& Result, const FString& Method)
{
    // A handler-set `world` wins and is not compared to the resolved path: handlers document it in
    // their own vocabulary (editor.console_command echoes its PIE selector, level.add_sublevel the
    // short world name), so a mismatch is normal output, not a broken invariant.
    if (!Result.IsValid() || Result->HasField(TEXT("world")))
    {
        return;
    }
    Result->SetStringField(TEXT("world"), GetWorldIdForMethod(Method));
}
}
