// Copyright (c) 2026 Alexander Penkin. MIT License.

// toolset.*: Epic's Unreal MCP toolsets (ToolsetRegistry) through PinWright's own transport.
// The registry is found by reflection at call time (see UnrealToolsets.h); nothing here links
// against it, starts Epic's MCP server, or touches its port.

#include "Handlers/Toolset/UnrealToolsets.h"

#include "Catalog/WikiDiskGenerator.h"
#include "Compat/EngineVersionCompat.h"
#include "Containers/Ticker.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Handlers/ErrorCodes.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/HandlerRegistration.h"
#include "Handlers/ParamAliasUtils.h"
#include "IPythonScriptPlugin.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "State/JobRegistry.h"
#include "State/PluginState.h"
#include "UObject/Class.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

DEFINE_LOG_CATEGORY_STATIC(LogUnrealToolsets, Log, All);

namespace
{
    UClass* FindRegistryClass()
    {
        return FindObject<UClass>(nullptr, TEXT("/Script/ToolsetRegistry.ToolsetRegistry"));
    }

    // Calls a static UFUNCTION of the registry with string arguments set by parameter name
    // (any other parameter keeps its default, e.g. 5.9's ExecuteTool ParentCall), then hands
    // the parameter block to ReadResult before it is destroyed.
    bool CallRegistryFunction(const TCHAR* FunctionName, const TMap<FName, FString>& StringArgs,
        TFunctionRef<void(UFunction&, uint8*)> ReadResult)
    {
        UClass* RegistryClass = FindRegistryClass();
        UFunction* Function = RegistryClass ? RegistryClass->FindFunctionByName(FunctionName) : nullptr;
        if (!Function)
        {
            return false;
        }
        uint8* Parms = static_cast<uint8*>(FMemory_Alloca_Aligned(Function->ParmsSize, Function->GetMinAlignment()));
        Function->InitializeStruct(Parms);
        for (const TPair<FName, FString>& Arg : StringArgs)
        {
            if (FStrProperty* Property = FindFProperty<FStrProperty>(Function, Arg.Key))
            {
                Property->SetPropertyValue_InContainer(Parms, Arg.Value);
            }
        }
        RegistryClass->GetDefaultObject()->ProcessEvent(Function, Parms);
        ReadResult(*Function, Parms);
        Function->DestroyStruct(Parms);
        return true;
    }

    // Epic's async result object (UToolCallAsyncResultString on 5.8, UAsyncFunctionResultString
    // on 5.9): both carry bIsComplete, Error and Value under those names.
    struct FToolCallState
    {
        TStrongObjectPtr<UObject> Result;
        FString ToolName;
        FJobOnComplete OnComplete;

        bool IsComplete() const
        {
            const FBoolProperty* Property = FindFProperty<FBoolProperty>(Result->GetClass(), TEXT("bIsComplete"));
            return Property && Property->GetPropertyValue_InContainer(Result.Get());
        }

        FString ReadString(const TCHAR* Name) const
        {
            const FStrProperty* Property = FindFProperty<FStrProperty>(Result->GetClass(), Name);
            return Property ? Property->GetPropertyValue_InContainer(Result.Get()) : FString();
        }

        // {tool, result}: the tool's JSON value parsed when it parses, the raw text otherwise.
        TSharedPtr<FJsonObject> MakeResult(const FString& Value) const
        {
            TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
            Out->SetStringField(TEXT("tool"), ToolName);
            TSharedPtr<FJsonValue> Parsed;
            const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Value);
            if (!Value.IsEmpty() && FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid())
            {
                Out->SetField(TEXT("result"), Parsed);
            }
            else
            {
                Out->SetStringField(TEXT("result"), Value);
            }
            return Out;
        }
    };

    FString FirstSentence(const FString& Text)
    {
        FString Line = Text.TrimStartAndEnd();
        int32 Break = INDEX_NONE;
        if (Line.FindChar(TEXT('\n'), Break))
        {
            Line.LeftInline(Break);
        }
        const int32 Stop = Line.Find(TEXT(". "));
        if (Stop != INDEX_NONE)
        {
            Line.LeftInline(Stop + 1);
        }
        return Line.TrimEnd();
    }

    const TArray<TSharedPtr<FJsonValue>>* ToolsOf(const TSharedPtr<FJsonObject>& Toolset)
    {
        const TArray<TSharedPtr<FJsonValue>>* Tools = nullptr;
        return Toolset.IsValid() && Toolset->TryGetArrayField(TEXT("tools"), Tools) ? Tools : nullptr;
    }

    FString AccessModeOf(const TSharedPtr<FJsonObject>& Tool)
    {
        const TSharedPtr<FJsonObject>* Annotations = nullptr;
        FString Mode;
        if (Tool->TryGetObjectField(TEXT("annotations"), Annotations)
            && (*Annotations)->TryGetStringField(TEXT("accessMode"), Mode))
        {
            return Mode;
        }
        return TEXT("not declared");
    }

    FString TableCell(FString Text)
    {
        Text.ReplaceInline(TEXT("\r"), TEXT(""));
        Text.ReplaceInline(TEXT("\n"), TEXT(" "));
        Text.ReplaceInline(TEXT("|"), TEXT("\\|"));
        return Text.TrimStartAndEnd();
    }

    FString TypeOf(const TSharedPtr<FJsonObject>& Property)
    {
        FString Type;
        if (Property->TryGetStringField(TEXT("type"), Type))
        {
            return Type;
        }
        const TArray<TSharedPtr<FJsonValue>>* Types = nullptr;
        if (Property->TryGetArrayField(TEXT("type"), Types))
        {
            TArray<FString> Names;
            for (const TSharedPtr<FJsonValue>& Value : *Types)
            {
                Names.Add(Value->AsString());
            }
            return FString::Join(Names, TEXT(" | "));
        }
        return TEXT("object");
    }

    bool RequireRegistry(FHandlerContext& Ctx)
    {
        if (UnrealToolsets::IsAvailable())
        {
            return true;
        }
        Ctx.SendError(ErrorCodes::ERR_PLUGIN_DISABLED, UnrealToolsets::UnavailableMessage());
        return false;
    }
}

namespace UnrealToolsets
{
    bool IsAvailable()
    {
        bool bAvailable = false;
        CallRegistryFunction(TEXT("IsAvailable"), {}, [&bAvailable](UFunction& Function, uint8* Parms)
        {
            if (const FBoolProperty* Return = CastField<FBoolProperty>(Function.GetReturnProperty()))
            {
                bAvailable = Return->GetPropertyValue_InContainer(Parms);
            }
        });
        return bAvailable;
    }

    FString UnavailableMessage()
    {
        return TEXT("Epic's toolset registry is not loaded in this editor, so there are no Unreal MCP toolsets to list or call. "
            "Enable the 'Unreal MCP' plugin (ModelContextProtocol), or 'Toolset Registry' (ToolsetRegistry) plus a toolset "
            "plugin such as 'EditorToolset' (or 'All Toolsets'), in Edit > Plugins, or add them to the .uproject's Plugins "
            "list with \"Enabled\": true, then restart the editor. PinWright does not enable them itself.");
    }

    TArray<TSharedPtr<FJsonObject>> GetToolsetSchemas()
    {
        TArray<TSharedPtr<FJsonObject>> Toolsets;
        if (!IsAvailable())
        {
            return Toolsets;
        }
        FString SchemaText;
        CallRegistryFunction(TEXT("GetAllToolsetJsonSchemas"), {}, [&SchemaText](UFunction& Function, uint8* Parms)
        {
            if (const FStrProperty* Return = CastField<FStrProperty>(Function.GetReturnProperty()))
            {
                SchemaText = Return->GetPropertyValue_InContainer(Parms);
            }
        });
        TArray<TSharedPtr<FJsonValue>> Values;
        const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(SchemaText);
        if (FJsonSerializer::Deserialize(Reader, Values))
        {
            for (const TSharedPtr<FJsonValue>& Value : Values)
            {
                if (const TSharedPtr<FJsonObject> Object = Value.IsValid() ? Value->AsObject() : nullptr)
                {
                    Toolsets.Add(Object);
                }
            }
        }
        Toolsets.Sort([](const TSharedPtr<FJsonObject>& A, const TSharedPtr<FJsonObject>& B)
        {
            return A->GetStringField(TEXT("name")) < B->GetStringField(TEXT("name"));
        });
        return Toolsets;
    }

    FString RenderToolsetPage(const TSharedPtr<FJsonObject>& Toolset)
    {
        const FString Name = Toolset->GetStringField(TEXT("name"));
        FString Page = FString::Printf(TEXT("# %s\n\n"), *Name);
        FString Text;
        if (Toolset->TryGetStringField(TEXT("description"), Text) && !Text.TrimStartAndEnd().IsEmpty())
        {
            Page += Text.TrimStartAndEnd() + TEXT("\n\n");
        }
        if (Toolset->TryGetStringField(TEXT("version"), Text) && !Text.IsEmpty())
        {
            Page += FString::Printf(TEXT("Version: %s.\n\n"), *Text);
        }
        Page += TEXT("Epic toolset, written from the editor's ToolsetRegistry at startup. Call a tool with "
            "`toolset.call {\"toolName\": \"<tool>\", \"arguments\": {...}}`; `toolset.describe` returns its full JSON schema.\n");

        if (const TArray<TSharedPtr<FJsonValue>>* Tools = ToolsOf(Toolset))
        {
            for (const TSharedPtr<FJsonValue>& ToolValue : *Tools)
            {
                const TSharedPtr<FJsonObject> Tool = ToolValue.IsValid() ? ToolValue->AsObject() : nullptr;
                if (!Tool.IsValid())
                {
                    continue;
                }
                Page += FString::Printf(TEXT("\n## %s\n\n"), *Tool->GetStringField(TEXT("name")));
                if (Tool->TryGetStringField(TEXT("description"), Text) && !Text.TrimStartAndEnd().IsEmpty())
                {
                    Page += Text.TrimStartAndEnd() + TEXT("\n\n");
                }
                Page += FString::Printf(TEXT("Access mode: %s\n"), *AccessModeOf(Tool));

                const TSharedPtr<FJsonObject>* Input = nullptr;
                const TSharedPtr<FJsonObject>* Properties = nullptr;
                if (!Tool->TryGetObjectField(TEXT("inputSchema"), Input)
                    || !(*Input)->TryGetObjectField(TEXT("properties"), Properties)
                    || (*Properties)->Values.IsEmpty())
                {
                    Page += TEXT("\nNo parameters.\n");
                    continue;
                }
                TSet<FString> Required;
                const TArray<TSharedPtr<FJsonValue>>* RequiredValues = nullptr;
                if ((*Input)->TryGetArrayField(TEXT("required"), RequiredValues))
                {
                    for (const TSharedPtr<FJsonValue>& Value : *RequiredValues)
                    {
                        Required.Add(Value->AsString());
                    }
                }
                Page += TEXT("\n| Parameter | Type | Required | Description |\n|---|---|---|---|\n");
                for (const TPair<FString, TSharedPtr<FJsonValue>> Param : (*Properties)->Values)
                {
                    const TSharedPtr<FJsonObject> Spec = Param.Value.IsValid() ? Param.Value->AsObject() : nullptr;
                    FString Description;
                    if (Spec.IsValid())
                    {
                        Spec->TryGetStringField(TEXT("description"), Description);
                    }
                    Page += FString::Printf(TEXT("| `%s` | %s | %s | %s |\n"), *Param.Key,
                        Spec.IsValid() ? *TableCell(TypeOf(Spec)) : TEXT("object"),
                        Required.Contains(Param.Key) ? TEXT("yes") : TEXT("no"), *TableCell(Description));
                }
            }
        }
        return Page;
    }

    void WriteWikiPages()
    {
        const FString Dir = WikiDiskGenerator::OutputDirectory() / TEXT("unreal");
        // The folder is PinWright's alone, so a full rewrite is the whole stale-page story:
        // a toolset that went away (or a registry that is now disabled) leaves nothing behind.
        IFileManager::Get().DeleteDirectory(*Dir, /*RequireExists=*/false, /*Tree=*/true);
        const TArray<TSharedPtr<FJsonObject>> Toolsets = GetToolsetSchemas();
        if (Toolsets.IsEmpty())
        {
            return;
        }

        FString Index = TEXT("# Unreal MCP toolsets\n\nEpic's toolsets registered in this editor, one page each, "
            "written from the ToolsetRegistry at editor startup. List and call them with `toolset.list`, "
            "`toolset.describe` and `toolset.call` (see the `toolset` wiki page).\n\n");
        for (const TSharedPtr<FJsonObject>& Toolset : Toolsets)
        {
            const FString Name = Toolset->GetStringField(TEXT("name"));
            const TArray<TSharedPtr<FJsonValue>>* Tools = ToolsOf(Toolset);
            FString Description;
            Toolset->TryGetStringField(TEXT("description"), Description);
            Index += FString::Printf(TEXT("- [`%s`](%s.md) (%d tools): %s\n"), *Name, *Name,
                Tools ? Tools->Num() : 0, *FirstSentence(Description));
            FFileHelper::SaveStringToFile(RenderToolsetPage(Toolset), *(Dir / Name + TEXT(".md")),
                FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        }
        FFileHelper::SaveStringToFile(Index, *(Dir / TEXT("index.md")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        UE_LOG(LogUnrealToolsets, Log, TEXT("Wrote %d Unreal MCP toolset page(s) to %s"), Toolsets.Num(), *Dir);
    }

    void WriteWikiPagesAfterPythonStartup()
    {
        // UE 5.5 has no IsPythonInitialized(), and no ToolsetRegistry whose toolsets need the wait.
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 6, 0)
        IPythonScriptPlugin* Python = IPythonScriptPlugin::Get();
        if (Python && !Python->IsPythonInitialized())
        {
            Python->OnPythonInitialized().AddStatic(&WriteWikiPages);
            return;
        }
#endif
        WriteWikiPages();
    }
}

REGISTER_RPC_HANDLER("toolset.list", "toolset",
    "List Epic's Unreal MCP toolsets registered in this editor (the experimental ToolsetRegistry plugin): each toolset's name, description and its tools' names with one-line summaries. Fails with PLUGIN_DISABLED, naming the plugins to enable, when the registry is not loaded; PinWright enables none of them.",
    RPC_PARAMS())
{
    if (!RequireRegistry(Ctx))
    {
        return true;
    }
    TArray<TSharedPtr<FJsonValue>> Rows;
    for (const TSharedPtr<FJsonObject>& Toolset : UnrealToolsets::GetToolsetSchemas())
    {
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        FString Text;
        Row->SetStringField(TEXT("name"), Toolset->GetStringField(TEXT("name")));
        Toolset->TryGetStringField(TEXT("description"), Text);
        Row->SetStringField(TEXT("description"), Text.TrimStartAndEnd());
        TArray<TSharedPtr<FJsonValue>> Tools;
        if (const TArray<TSharedPtr<FJsonValue>>* Schemas = ToolsOf(Toolset))
        {
            for (const TSharedPtr<FJsonValue>& ToolValue : *Schemas)
            {
                const TSharedPtr<FJsonObject> Tool = ToolValue.IsValid() ? ToolValue->AsObject() : nullptr;
                if (!Tool.IsValid())
                {
                    continue;
                }
                TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
                Entry->SetStringField(TEXT("name"), Tool->GetStringField(TEXT("name")));
                Text.Reset();
                Tool->TryGetStringField(TEXT("description"), Text);
                Entry->SetStringField(TEXT("summary"), FirstSentence(Text));
                Tools.Add(MakeShared<FJsonValueObject>(Entry));
            }
        }
        Row->SetArrayField(TEXT("tools"), Tools);
        Rows.Add(MakeShared<FJsonValueObject>(Row));
    }
    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
    Result->SetNumberField(TEXT("count"), Rows.Num());
    Result->SetArrayField(TEXT("toolsets"), Rows);
    Ctx.SendSuccess(Result);
    return true;
}

REGISTER_RPC_HANDLER("toolset.describe", "toolset",
    "Full JSON schemas for Epic Unreal MCP toolsets or tools, by name. Each name is matched (case-insensitively) as a toolset first, then as a full tool name (<toolset>.<tool>). Returns {toolsets: {name: schema}, tools: {name: schema}, errors: {name: message}}.",
    RPC_PARAMS(
        RPC_PARAM_REQ("names", "array", "Toolset or tool names, as toolset.list prints them.")))
{
    const TArray<TSharedPtr<FJsonValue>>* Names = nullptr;
    if (!Ctx.RequireArray(TEXT("names"), Names) || !RequireRegistry(Ctx))
    {
        return true;
    }
    const TArray<TSharedPtr<FJsonObject>> Toolsets = UnrealToolsets::GetToolsetSchemas();
    TSharedPtr<FJsonObject> FoundToolsets = MakeShared<FJsonObject>();
    TSharedPtr<FJsonObject> FoundTools = MakeShared<FJsonObject>();
    TSharedPtr<FJsonObject> Errors = MakeShared<FJsonObject>();
    for (const TSharedPtr<FJsonValue>& NameValue : *Names)
    {
        const FString Name = NameValue.IsValid() ? NameValue->AsString() : FString();
        bool bFound = false;
        for (const TSharedPtr<FJsonObject>& Toolset : Toolsets)
        {
            if (Toolset->GetStringField(TEXT("name")).Equals(Name, ESearchCase::IgnoreCase))
            {
                FoundToolsets->SetObjectField(Toolset->GetStringField(TEXT("name")), Toolset);
                bFound = true;
                break;
            }
            if (const TArray<TSharedPtr<FJsonValue>>* Tools = ToolsOf(Toolset))
            {
                for (const TSharedPtr<FJsonValue>& ToolValue : *Tools)
                {
                    const TSharedPtr<FJsonObject> Tool = ToolValue.IsValid() ? ToolValue->AsObject() : nullptr;
                    if (Tool.IsValid() && Tool->GetStringField(TEXT("name")).Equals(Name, ESearchCase::IgnoreCase))
                    {
                        FoundTools->SetObjectField(Tool->GetStringField(TEXT("name")), Tool);
                        bFound = true;
                        break;
                    }
                }
            }
            if (bFound)
            {
                break;
            }
        }
        if (!bFound)
        {
            Errors->SetStringField(Name, TEXT("No toolset or tool by this name; toolset.list prints the registered names."));
        }
    }
    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
    Result->SetObjectField(TEXT("toolsets"), FoundToolsets);
    Result->SetObjectField(TEXT("tools"), FoundTools);
    Result->SetObjectField(TEXT("errors"), Errors);
    Ctx.SendSuccess(Result);
    return true;
}

// Tick-unsafe: a tool may run Python (every Python toolset does) or load and save assets on
// the handler's stack, the same shape as python.execute.
REGISTER_RPC_HANDLER_TICK_UNSAFE("toolset.call", "toolset",
    "Call one Epic Unreal MCP tool through the editor's ToolsetRegistry and return {tool, result} with the tool's JSON result. A tool that finishes later returns a system.job_status ticket. A tool's own failure is CALL_FAILED with Epic's message; no registry is PLUGIN_DISABLED.",
    RPC_PARAMS(
        RPC_PARAM_REQ_ALIAS("toolName", "string", "Full tool name <toolset>.<tool> as toolset.list prints it, or the bare tool name when toolsetName is given.", "tool_name"),
        RPC_PARAM_OPT_ALIAS("toolsetName", "string", "Toolset name, when toolName is the bare tool name.", "toolset_name"),
        RPC_PARAM_OPT("arguments", "object", "The tool's input object, matching its inputSchema. Default {}.")))
{
    FString ToolName = Ctx.GetStringFirstOf({TEXT("toolName"), TEXT("tool_name")});
    FString ToolsetName = Ctx.GetStringFirstOf({TEXT("toolsetName"), TEXT("toolset_name")});
    if (!RequireRegistry(Ctx))
    {
        return true;
    }
    if (ToolsetName.IsEmpty())
    {
        // Epic's own rule (FToolDescriptor::FromString): the toolset is everything before the last dot.
        if (!ToolName.Split(TEXT("."), &ToolsetName, &ToolName, ESearchCase::IgnoreCase, ESearchDir::FromEnd))
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, FString::Printf(
                TEXT("'%s' is not a full tool name: pass <toolset>.<tool> as toolset.list prints it, or give toolsetName."), *ToolName));
            return true;
        }
    }
    else
    {
        ToolName.RemoveFromStart(ToolsetName + TEXT("."));
    }

    FString ArgumentsJson = TEXT("{}");
    if (const TSharedPtr<FJsonObject> Arguments = Ctx.GetObject(TEXT("arguments")))
    {
        ArgumentsJson.Reset();
        const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
            TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&ArgumentsJson);
        FJsonSerializer::Serialize(Arguments.ToSharedRef(), Writer);
    }

    TSharedRef<FToolCallState> State = MakeShared<FToolCallState>();
    State->ToolName = ToolsetName + TEXT(".") + ToolName;
    CallRegistryFunction(TEXT("ExecuteTool"),
        {{TEXT("ToolsetName"), ToolsetName}, {TEXT("ToolName"), ToolName}, {TEXT("JsonInput"), ArgumentsJson}},
        [&State](UFunction& Function, uint8* Parms)
        {
            if (const FObjectPropertyBase* Return = CastField<FObjectPropertyBase>(Function.GetReturnProperty()))
            {
                State->Result.Reset(Return->GetObjectPropertyValue_InContainer(Parms));
            }
        });
    if (!State->Result.IsValid())
    {
        Ctx.SendError(ErrorCodes::ERR_CALL_FAILED, FString::Printf(
            TEXT("ToolsetRegistry.ExecuteTool returned no result object for '%s'."), *State->ToolName));
        return true;
    }

    if (State->IsComplete())
    {
        const FString Error = State->ReadString(TEXT("Error"));
        if (!Error.IsEmpty())
        {
            Ctx.SendError(ErrorCodes::ERR_CALL_FAILED, Error, State->MakeResult(FString()));
        }
        else
        {
            Ctx.SendSuccess(State->MakeResult(State->ReadString(TEXT("Value"))));
        }
        return true;
    }

    // Finishes later (Epic's async tools): a job ticket, completed from the core ticker.
    FJobBindArgs Args;
    Args.Method = Ctx.GetMethod();
    Args.StartedPayload = MakeShared<FJsonObject>();
    Args.StartedPayload->SetStringField(TEXT("tool"), State->ToolName);
    Args.StartedPayload->SetStringField(TEXT("message"), FString::Printf(
        TEXT("%s is still running; poll system.job_status for its result."), *State->ToolName));
    Args.BindNativeDelegate = [State](FJobOnComplete OnComplete)
    {
        State->OnComplete = MoveTemp(OnComplete);
        FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([State](float)
        {
            if (!State->IsComplete())
            {
                return true;
            }
            const FString Error = State->ReadString(TEXT("Error"));
            State->OnComplete(Error.IsEmpty(), State->MakeResult(Error.IsEmpty() ? State->ReadString(TEXT("Value")) : FString()), Error);
            return false;
        }));
    };
    Ctx.StartJob(Args);
    return true;
}
