// Copyright (c) 2026 Alexander Penkin. MIT License.

// ConsoleSearchHandler.cpp
// system.console.search — substring search (or exact `names` lookup) across the
// live IConsoleManager registry. Closes the discovery gap for the `editor.console_command` /
// `system.console_command` escape hatch (which are execute-only).

#include "Handlers/HandlerRegistration.h"
#include "Handlers/ParamSpec.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ParamAliasUtils.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

#include "HAL/IConsoleManager.h"

namespace
{
    // Maps the agent-relevant ECVF_* bits (single-bit flags only) onto stable
    // string tags. ECVF_SetByMask spans multiple bits and is not a property of
    // the object but of its last write, so it is published as its own `setBy`
    // row field (see BuildRow) rather than mixed into `flags`.
    TArray<TSharedPtr<FJsonValue>> FlagsToStrings(const IConsoleObject* Obj)
    {
        TArray<TSharedPtr<FJsonValue>> Out;
        if (!Obj)
        {
            return Out;
        }
        // Use IConsoleObject::TestFlags to keep the IConsoleManager abstraction
        // intact instead of round-tripping through GetFlags() + bit math.
        auto Push = [&Out, Obj](EConsoleVariableFlags Bit, const TCHAR* Name)
        {
            if (Obj->TestFlags(Bit))
            {
                Out.Add(MakeShared<FJsonValueString>(Name));
            }
        };
        Push(ECVF_Cheat,             TEXT("Cheat"));
        Push(ECVF_ReadOnly,          TEXT("ReadOnly"));
        Push(ECVF_RenderThreadSafe,  TEXT("RenderThreadSafe"));
        Push(ECVF_Scalability,       TEXT("Scalability"));
        Push(ECVF_ScalabilityGroup,  TEXT("ScalabilityGroup"));
        Push(ECVF_Preview,           TEXT("Preview"));
        Push(ECVF_ExcludeFromPreview,TEXT("ExcludeFromPreview"));
        Push(ECVF_Unregistered,      TEXT("Unregistered"));
        return Out;
    }

    // Which per-row columns the caller's projection keeps, resolved once per call.
    struct FColumns
    {
        bool bName, bKind, bHelp, bCurrentValue, bFlags, bSetBy;
    };

    // The one row shape both modes (substring search and exact `names` lookup) emit.
    TSharedPtr<FJsonObject> BuildRow(const FString& Name, IConsoleObject* Obj, const FColumns& Want)
    {
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        IConsoleVariable* Var = Obj->AsVariable();
        if (Want.bName)
        {
            Row->SetStringField(TEXT("name"), Name);
        }
        if (Want.bKind)
        {
            Row->SetStringField(TEXT("kind"), Var ? TEXT("variable") : TEXT("command"));
        }
        if (Want.bHelp)
        {
            const TCHAR* Help = Obj->GetHelp();
            Row->SetStringField(TEXT("help"), Help ? FString(Help) : FString());
        }
        if (Var && Want.bCurrentValue)
        {
            Row->SetStringField(TEXT("currentValue"), Var->GetString());
        }
        if (Var && Want.bSetBy)
        {
            // The priority the current value is held at ("Constructor", "Scalability",
            // "Console", ...), in the engine's own spelling: a Set() at a lower priority
            // is discarded by the engine, so this is what tells a caller a value is pinned.
            Row->SetStringField(TEXT("setBy"), ::GetConsoleVariableSetByName(
                static_cast<EConsoleVariableFlags>(Obj->GetFlags() & ECVF_SetByMask)));
        }
        if (Want.bFlags)
        {
            Row->SetArrayField(TEXT("flags"), FlagsToStrings(Obj));
        }
        return Row;
    }
}

REGISTER_RPC_HANDLER("system.console.search", "system.console",
    "Substring-search the live IConsoleManager registry for variables/commands matching `query`, or read known names exactly with `names` (one row per name, in order, found:false for misses). Returns name + kind + help + currentValue and setBy (variables only; setBy = the engine priority the value is held at, e.g. Constructor/Scalability/Console) + flags per row. A broad query at the default limit emits full multi-line help text per row and can exceed the inline display budget (spilling to a file); drop the fat help column inline with namesOnly=true (or fields=[...]), narrow the query, or lower limit. Closes the discovery gap for the console_command escape hatch.",
    RPC_PARAMS(
        RPC_PARAM_OPT("query", "string", "Case-insensitive substring matched against console object names. Non-empty after trim. Exactly one of query or names is required."),
        RPC_PARAM_OPT("names", "array", "Exact console object names to read in one call (case-insensitive registry lookup, no substring walk). Returns one row per name in input order with found:true/false; kind and limit are ignored. Exactly one of query or names is required."),
        RPC_PARAM_OPT("kind", "string", "Filter by object kind: 'variable' | 'command' | 'any'. Default 'any'."),
        RPC_PARAM_OPT("limit", "number", "Maximum rows in `results` (clamped to [1, 500]). Default 50. totalMatches always reports the full untruncated count so elision stays detectable."),
        RPC_PARAM_OPT_ALIAS("fields", "array|string", "Case-insensitive allow-list of per-row keys to return (valid keys: name, kind, help, currentValue, setBy, flags); e.g. [\"name\",\"currentValue\"] to drop the verbose help text. Omit for all keys. A single string is also accepted.", "field"),
        RPC_PARAM_OPT_ALIAS("namesOnly", "bool", "When true, drops the byte-dominating multi-line `help` string from every row (keeps name+kind+currentValue+setBy+flags) — shorthand for the common broad-discovery scan that overflows the inline budget. Snake_case names_only accepted. Ignored when fields is supplied.", "names_only")
    ))
{
    FString Query = Ctx.GetString(TEXT("query"));
    Query.TrimStartAndEndInline();
    const TArray<TSharedPtr<FJsonValue>>* NamesArr = Ctx.GetArray(TEXT("names"));
    if (NamesArr && !Query.IsEmpty())
    {
        Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("pass either query (substring search) or names (exact lookup), not both"));
        return true;
    }
    TArray<FString> Names;
    if (NamesArr)
    {
        for (const TSharedPtr<FJsonValue>& V : *NamesArr)
        {
            FString N;
            if (!V.IsValid() || !V->TryGetString(N) || N.TrimStartAndEnd().IsEmpty())
            {
                Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("names must be an array of non-empty strings"));
                return true;
            }
            Names.Add(N.TrimStartAndEnd());
        }
        if (Names.IsEmpty())
        {
            Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("names must not be empty"));
            return true;
        }
    }
    else if (Query.IsEmpty())
    {
        // Rejecting empty queries here prevents accidental full enumeration of
        // the (thousands-strong) registry through a missing/blank param.
        Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("query must be a non-empty string (or pass names for an exact lookup)"));
        return true;
    }

    FString Kind = Ctx.GetString(TEXT("kind"), TEXT("any")).ToLower();
    if (Kind != TEXT("variable") && Kind != TEXT("command") && Kind != TEXT("any"))
    {
        Ctx.SendError(TEXT("INVALID_ARGUMENT"),
            FString::Printf(TEXT("kind must be 'variable', 'command', or 'any' (got '%s')"), *Kind));
        return true;
    }

    int32 Limit = Ctx.GetInt(TEXT("limit"), 50);
    Limit = FMath::Clamp(Limit, 1, 500);

    // Per-row field projection: an explicit fields allow-list (array or bare
    // string) wins; otherwise namesOnly drops the byte-dominating multi-line
    // `help` text (the column that overflows a broad discovery scan into a file).
    // An empty set means "no projection" — the unprojected output is byte-identical
    // to the prior shape. Shared with actor.list via FHandlerContext::ReadFieldProjection;
    // the namesOnly column set (everything except the fat `help`) is the per-handler argument.
    const TSet<FString> Fields = Ctx.ReadFieldProjection(
        {TEXT("name"), TEXT("kind"), TEXT("currentvalue"), TEXT("setby"), TEXT("flags")});
    // Resolve each key to a bool once (the wanted-set never changes per row) instead
    // of probing the TSet — with a throwaway FString — for every emitted row. An empty
    // set means "no projection": want everything. The probe keys are lowercase to match
    // the lowercased set ReadFieldProjection returns.
    const bool bProject = Fields.Num() > 0;
    const auto Wants = [&Fields, bProject](const TCHAR* Key)
    {
        return !bProject || Fields.Contains(FString(Key));
    };
    const FColumns Want{Wants(TEXT("name")), Wants(TEXT("kind")), Wants(TEXT("help")),
        Wants(TEXT("currentvalue")), Wants(TEXT("flags")), Wants(TEXT("setby"))};

    if (!Names.IsEmpty())
    {
        // Exact lookup: one row per requested name, in request order. `name` and
        // `found` are always emitted so a projected row still says which name it
        // answers and whether it exists. A hit reports the registry's own spelling
        // (the same key the substring walk yields); a miss echoes the request.
        TArray<TSharedPtr<FJsonValue>> Rows;
        int32 Found = 0;
        for (const FString& N : Names)
        {
            IConsoleObject* Obj = IConsoleManager::Get().FindConsoleObject(*N, /*bTrackFrequentCalls=*/false);
            const FString RowName = Obj ? IConsoleManager::Get().FindConsoleObjectName(Obj) : N;
            TSharedPtr<FJsonObject> Row = Obj ? BuildRow(RowName, Obj, Want) : MakeShared<FJsonObject>();
            Row->SetStringField(TEXT("name"), RowName);
            Row->SetBoolField(TEXT("found"), Obj != nullptr);
            Found += Obj ? 1 : 0;
            Rows.Add(MakeShared<FJsonValueObject>(Row));
        }
        TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
        Result->SetArrayField(TEXT("results"), Rows);
        Result->SetNumberField(TEXT("totalMatches"), Found);
        Result->SetBoolField(TEXT("truncated"), false);
        Ctx.SendSuccess(Result);
        return true;
    }

    // Decode the kind filter once outside the closure so the per-row visitor
    // (potentially called thousands of times) tests cheap bools instead of
    // re-comparing strings.
    const bool bWantVariables = (Kind != TEXT("command"));
    const bool bWantCommands  = (Kind != TEXT("variable"));

    int32 TotalMatches = 0;
    // Buffer matched-and-built rows alongside their name so we can apply a
    // relevance sort (exact > prefix > substring, then by length, then lex)
    // before truncating to Limit. Sorting AFTER collection — instead of
    // limiting inside the visitor — is required so that an exact match like
    // `r.ScreenPercentage` is not dropped when it happens to be visited after
    // Limit prefix matches such as `r.ScreenPercentage.Default*`.
    struct FRow
    {
        FString Name;
        TSharedPtr<FJsonObject> Json;
    };
    TArray<FRow> Collected;

    FConsoleObjectVisitor Visitor = FConsoleObjectVisitor::CreateLambda(
        [&Collected, &TotalMatches, bWantVariables, bWantCommands, &Want]
        (const TCHAR* Name, IConsoleObject* Obj)
    {
        if (!Obj)
        {
            return;
        }

        const bool bIsVariable = Obj->AsVariable() != nullptr;
        const bool bIsCommand  = Obj->AsCommand() != nullptr;

        if (bIsVariable && !bWantVariables) return;
        if (bIsCommand  && !bWantCommands)  return;

        ++TotalMatches;

        // NameStr is always built — it backs the relevance sort below regardless of
        // whether the `name` column is projected into the emitted row.
        FString NameStr(Name);
        TSharedPtr<FJsonObject> Row = BuildRow(NameStr, Obj, Want);
        Collected.Add({ MoveTemp(NameStr), MoveTemp(Row) });
    });

    IConsoleManager::Get().ForEachConsoleObjectThatContains(Visitor, *Query);

    // Relevance ranking: tier 0 = exact name match (case-insensitive),
    // tier 1 = name starts with the query, tier 2 = anywhere else. Ties
    // broken by shorter name first, then lexicographically.
    auto RelevanceTier = [&Query](const FString& Name) -> int32
    {
        if (Name.Equals(Query, ESearchCase::IgnoreCase)) return 0;
        if (Name.StartsWith(Query, ESearchCase::IgnoreCase)) return 1;
        return 2;
    };
    Collected.Sort([&RelevanceTier](const FRow& A, const FRow& B)
    {
        const int32 TA = RelevanceTier(A.Name);
        const int32 TB = RelevanceTier(B.Name);
        if (TA != TB) return TA < TB;
        if (A.Name.Len() != B.Name.Len()) return A.Name.Len() < B.Name.Len();
        return A.Name.Compare(B.Name, ESearchCase::IgnoreCase) < 0;
    });

    const int32 Kept = FMath::Min(Collected.Num(), Limit);
    TArray<TSharedPtr<FJsonValue>> Rows;
    Rows.Reserve(Kept);
    for (int32 i = 0; i < Kept; ++i)
    {
        Rows.Add(MakeShared<FJsonValueObject>(Collected[i].Json));
    }

    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
    Result->SetArrayField(TEXT("results"), Rows);
    Result->SetNumberField(TEXT("totalMatches"), TotalMatches);
    Result->SetBoolField(TEXT("truncated"), TotalMatches > Rows.Num());

    Ctx.SendSuccess(Result);
    return true;
}
