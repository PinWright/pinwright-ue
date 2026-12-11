// Copyright (c) 2026 Alexander Penkin. MIT License.

// toolset.*: Epic's Unreal MCP toolsets, reached by reflection and never switched on by PinWright.
//
// Two halves, so the suite measures something on every host:
//   - without the registry (the default on 5.8), the verbs must refuse with PLUGIN_DISABLED and
//     a message naming the plugins to enable and where; a host with the registry enabled skips it;
//   - the wiki page for a toolset is rendered from Epic's schema shape, measured on a fixed schema.
// The query tool's read-only check and the caller id its calls carry run in Python without the
// registry, so they are measured on every host too.

#include "Misc/AutomationTest.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Handlers/Toolset/UnrealToolsets.h"
#include "IPythonScriptPlugin.h"
#include "Misc/EngineVersionComparison.h"
#include "PinWrightRpcLibrary.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "State/ClientActivity.h"
#include "Tests/TestSkipReporting.h"

namespace UnrealToolsetsTests
{
    TSharedPtr<FJsonObject> Parse(const FString& Text)
    {
        TSharedPtr<FJsonObject> Object;
        const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Text);
        FJsonSerializer::Deserialize(Reader, Object);
        return Object;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealToolsetsUnavailableTest,
    "PinWright.toolset.registry.UnavailableNamesPluginsToEnable",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUnrealToolsetsUnavailableTest::RunTest(const FString& Parameters)
{
    using namespace UnrealToolsetsTests;
    if (UnrealToolsets::IsAvailable())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("toolset-registry-enabled"),
            TEXT("Epic's ToolsetRegistry is enabled in this editor; the refusal is measured on a host without it."));
        return true;
    }
    for (const TCHAR* Call : {TEXT("toolset.list"), TEXT("toolset.describe"), TEXT("toolset.call")})
    {
        const FString Params = FString(Call) == TEXT("toolset.describe") ? TEXT("{\"names\":[\"x\"]}")
            : FString(Call) == TEXT("toolset.call") ? TEXT("{\"toolName\":\"a.b\"}") : TEXT("{}");
        const TSharedPtr<FJsonObject> Answer = Parse(UPinWrightRpcLibrary::Call(Call, Params));
        if (!TestTrue(FString::Printf(TEXT("%s answered JSON"), Call), Answer.IsValid()))
        {
            return false;
        }
        TestFalse(FString::Printf(TEXT("%s fails"), Call), Answer->GetBoolField(TEXT("success")));
        TestEqual(FString::Printf(TEXT("%s code"), Call), Answer->GetStringField(TEXT("code")), FString(TEXT("PLUGIN_DISABLED")));
        const FString Message = Answer->GetStringField(TEXT("error"));
        for (const TCHAR* Needle : {TEXT("ModelContextProtocol"), TEXT("ToolsetRegistry"), TEXT("EditorToolset"),
                 TEXT("Edit > Plugins"), TEXT(".uproject")})
        {
            TestTrue(FString::Printf(TEXT("%s message names %s"), Call, Needle), Message.Contains(Needle));
        }
    }
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealToolsetsWikiPageTest,
    "PinWright.toolset.wiki.PageListsToolsModesAndParams",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUnrealToolsetsWikiPageTest::RunTest(const FString& Parameters)
{
    using namespace UnrealToolsetsTests;
    // Epic's schema shape: 5.9 tools carry annotations.accessMode, 5.8 tools none.
    const TSharedPtr<FJsonObject> Toolset = Parse(TEXT(R"({
        "name": "demo.Tools", "version": "1.0", "description": "Demo toolset.",
        "tools": [
            {"name": "demo.Tools.get_actor", "description": "Find an actor | by label.",
             "annotations": {"accessMode": "read"},
             "inputSchema": {"type": "object", "required": ["label"],
                "properties": {"label": {"type": "string", "description": "Actor label."},
                               "limit": {"type": ["integer", "null"], "description": "At most\nthis many."}}}},
            {"name": "demo.Tools.reset", "description": "Reset everything.",
             "inputSchema": {"type": "object", "properties": {}}}
        ]})"));
    if (!TestTrue(TEXT("fixture parses"), Toolset.IsValid()))
    {
        return false;
    }
    const FString Page = UnrealToolsets::RenderToolsetPage(Toolset);
    TestTrue(TEXT("title"), Page.StartsWith(TEXT("# demo.Tools\n\nDemo toolset.\n\nVersion: 1.0.")));
    TestTrue(TEXT("tool heading"), Page.Contains(TEXT("\n## demo.Tools.get_actor\n\nFind an actor | by label.\n\nAccess mode: read\n")));
    TestTrue(TEXT("required param row"), Page.Contains(TEXT("| `label` | string | yes | Actor label. |")));
    TestTrue(TEXT("optional param row, union type, newline folded"),
        Page.Contains(TEXT("| `limit` | integer \\| null | no | At most this many. |")));
    TestTrue(TEXT("undeclared access mode and no params"),
        Page.Contains(TEXT("\n## demo.Tools.reset\n\nReset everything.\n\nAccess mode: not declared\n\nNo parameters.\n")));
    return true;
}

// pinwright.PinWright.query's check (pinwright._answer with read_only): a method marked read-only
// runs; a writer, an arbitrary-code runner and an unmarked new verb are refused before they run.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealToolsetsQueryReadOnlyTest,
    "PinWright.toolset.registry.QueryRunsOnlyReadOnlyMethods",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUnrealToolsetsQueryReadOnlyTest::RunTest(const FString& Parameters)
{
    using namespace UnrealToolsetsTests;
    const FString Script =
        TEXT("import json, unreal, pinwright\n")
        TEXT("def query(method):\n")
        TEXT("    try:\n")
        TEXT("        return type(json.loads(pinwright._answer(method, '', True))).__name__\n")
        TEXT("    except pinwright.Error as error:\n")
        TEXT("        return error.code\n")
        TEXT("unreal.log('PINWRIGHT_QUERY_PROBE ' + json.dumps({method: query(method) for method in\n")
        TEXT("    ['system.identity', 'actor.spawn', 'python.execute', '_test.beta']}))\n");

    const TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
    Params->SetStringField(TEXT("code"), Script);
    FString ParamsJson;
    const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&ParamsJson);
    FJsonSerializer::Serialize(Params, Writer);

    const FString AnswerText = UPinWrightRpcLibrary::Call(TEXT("python.execute"), ParamsJson);
    const TSharedPtr<FJsonObject> Answer = Parse(AnswerText);
    if (!TestTrue(TEXT("answer is JSON"), Answer.IsValid()))
    {
        return false;
    }
    const FString Code = Answer->HasField(TEXT("code")) ? Answer->GetStringField(TEXT("code")) : FString();
    if (Code == TEXT("PYTHON_NOT_AVAILABLE") || Code == TEXT("PYTHON_INIT_FAILED"))
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("python-interpreter-unavailable"),
            FString::Printf(TEXT("python.execute answered %s"), *Code));
        return true;
    }
    if (!TestTrue(TEXT("python.execute answered inline"),
                  Answer->GetBoolField(TEXT("success")) && !Answer->HasField(TEXT("pending"))))
    {
        AddError(AnswerText);
        return false;
    }

    FString Log;
    for (const TSharedPtr<FJsonValue>& Entry : Answer->GetObjectField(TEXT("result"))->GetArrayField(TEXT("log")))
    {
        Log += Entry->AsObject()->GetStringField(TEXT("output")) + TEXT("\n");
    }
    FString Probe;
    if (!TestTrue(TEXT("probe line logged"), Log.Split(TEXT("PINWRIGHT_QUERY_PROBE "), nullptr, &Probe)))
    {
        AddError(Log);
        return false;
    }
    Probe.Split(TEXT("\n"), &Probe, nullptr);
    const TSharedPtr<FJsonObject> Seen = Parse(Probe);
    if (!TestTrue(TEXT("probe is JSON"), Seen.IsValid()))
    {
        return false;
    }
    TestEqual(TEXT("a read-only method runs and answers its result"),
              Seen->GetStringField(TEXT("system.identity")), FString(TEXT("dict")));
    for (const TCHAR* Refused : {TEXT("actor.spawn"), TEXT("python.execute"), TEXT("_test.beta")})
    {
        TestEqual(FString::Printf(TEXT("%s is refused"), Refused), Seen->GetStringField(Refused),
                  FString(TEXT("NOT_READ_ONLY")));
    }
    return true;
}

// pinwright.PinWright's calls reach editor.quit's in-use guard as client unreal-mcp, so
// `pinwright_cli.py stop` is refused naming it; other pinwright calls as pinwright-python, and a
// call with no id as the anonymous caller. Run from Python directly: inside python.execute a call
// is nested and counts as that request's caller.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealToolsetsCallerIdTest,
    "PinWright.toolset.registry.CallsAreRecordedAsUnrealMcp",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FUnrealToolsetsCallerIdTest::RunTest(const FString& Parameters)
{
    IPythonScriptPlugin* Python = IPythonScriptPlugin::Get();
    if (!Python || !Python->IsPythonAvailable())
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("python-interpreter-unavailable"),
            TEXT("PythonScriptPlugin is not loaded or not available"));
        return true;
    }
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 6, 0)
    if (!Python->IsPythonInitialized())
    {
        Python->ForceEnablePythonAtRuntime();
    }
#endif

    ClientActivity::ResetForTests();
    ON_SCOPE_EXIT { ClientActivity::ResetForTests(); };

    // What editor.quit from another client would report: "<lastClient> <lastMethod>".
    const auto LastClient = [this, Python](const TCHAR* Command)
    {
        if (!Python->ExecPythonCommand(Command))
        {
            AddError(FString::Printf(TEXT("Python failed: %s"), Command));
            return FString();
        }
        ClientActivity::FActivity Other;
        return ClientActivity::GetMostRecentOtherClient(TEXT("pinwright-cli"), Other)
            ? Other.ClientId + TEXT(" ") + Other.Method
            : FString(TEXT("<none>"));
    };

    TestEqual(TEXT("a pinwright.PinWright tool call is client unreal-mcp"),
        LastClient(TEXT("import pinwright; pinwright._answer('system.identity', '', True)")),
        FString(TEXT("unreal-mcp system.identity")));
    TestEqual(TEXT("a plain pinwright call is client pinwright-python"),
        LastClient(TEXT("import pinwright; pinwright.call('_test.beta')")),
        FString(TEXT("pinwright-python _test.beta")));
    TestEqual(TEXT("no client_id is the anonymous caller"),
        LastClient(TEXT("import unreal; unreal.PinWrightRpcLibrary.call('_test.beta', '')")),
        FString(TEXT(" _test.beta")));
    return true;
}
