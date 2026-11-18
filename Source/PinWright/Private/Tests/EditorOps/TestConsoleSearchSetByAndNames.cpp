// Copyright (c) 2026 Alexander Penkin. MIT License.

// system.console.search: the per-variable `setBy` priority field and the exact `names` batch read.
// Plants private cvars (names no stock cvar can collide with) and drives the production handler.
#include "Misc/AutomationTest.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/HandlerRegistration.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/IConsoleManager.h"
#include "Tests/TestUtils.h"

namespace ConsoleSearchSetByAndNamesTest
{
    // Fully unregisters (bKeepState=false) the planted cvar on scope exit, including early-out
    // assertion paths, so a re-run re-registers a fresh object rather than reviving the old value
    // and set-by priority.
    struct FPlantedCvar
    {
        IConsoleVariable* Var = nullptr;
        FPlantedCvar(const TCHAR* Name, int32 Value)
        {
            Var = IConsoleManager::Get().RegisterConsoleVariable(Name, Value, TEXT("console.search setBy/names probe"), ECVF_Default);
        }
        ~FPlantedCvar()
        {
            if (Var)
            {
                IConsoleManager::Get().UnregisterConsoleObject(Var, /*bKeepState=*/false);
            }
        }
    };

    const TCHAR* const SetByProbeName = TEXT("EAGatewayTest.ConsoleSearchSetByProbe");
    const TCHAR* const NamesProbeName = TEXT("EAGatewayTest.ConsoleSearchNamesProbe");
    const TCHAR* const MissingName = TEXT("EAGatewayTest.ConsoleSearchNoSuchCvar");
}

// #241: a variable row must say which priority its value is held at, or a caller cannot tell a
// pinned value (a lower-priority Set() is silently discarded) from a free one. Pre-fix rows had no
// `setBy` at all.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FConsoleSearchSetByReportedTest,
    "PinWright.system.console.search.SetByReported",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FConsoleSearchSetByReportedTest::RunTest(const FString& Parameters)
{
    using namespace ConsoleSearchSetByAndNamesTest;
    FPlantedCvar Planted(SetByProbeName, 3);
    if (!TestNotNull(TEXT("planted cvar registered"), Planted.Var))
    {
        return true;
    }

    auto SearchRow = [this](const TSharedPtr<FJsonObject>& Payload) -> TSharedPtr<FJsonObject>
    {
        FTestResponseCapture Capture;
        TestTrue(TEXT("handler found"), InvokeHandlerWithCapture(TEXT("system.console.search"), Payload, Capture));
        TestTrue(TEXT("search succeeded"), Capture.bSuccess);
        return Capture.Result.IsValid()
            ? JsonArrayFindObjectByStringField(Capture.Result, TEXT("results"), TEXT("name"), SetByProbeName)
            : nullptr;
    };

    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("query"), SetByProbeName);
    TSharedPtr<FJsonObject> Row = SearchRow(Payload);
    if (!TestTrue(TEXT("probe row present"), Row.IsValid())) return true;
    TestEqual(TEXT("fresh cvar is held at Constructor"), Row->GetStringField(TEXT("setBy")), FString(TEXT("Constructor")));

    Planted.Var->Set(TEXT("9"), ECVF_SetByCode);
    Row = SearchRow(Payload);
    if (!TestTrue(TEXT("probe row present after Set"), Row.IsValid())) return true;
    TestEqual(TEXT("setBy follows the write's priority"), Row->GetStringField(TEXT("setBy")), FString(TEXT("Code")));

    // setBy is a projectable column: fields=["setBy"] keeps it, namesOnly keeps it too.
    TArray<TSharedPtr<FJsonValue>> Fields;
    Fields.Add(MakeShared<FJsonValueString>(TEXT("name")));
    Fields.Add(MakeShared<FJsonValueString>(TEXT("setBy")));
    Payload->SetArrayField(TEXT("fields"), Fields);
    Row = SearchRow(Payload);
    if (!TestTrue(TEXT("projected row present"), Row.IsValid())) return true;
    TestTrue(TEXT("fields=[name,setBy] keeps setBy"), Row->HasField(TEXT("setBy")));
    TestFalse(TEXT("fields=[name,setBy] drops currentValue"), Row->HasField(TEXT("currentValue")));

    Payload->RemoveField(TEXT("fields"));
    Payload->SetBoolField(TEXT("namesOnly"), true);
    Row = SearchRow(Payload);
    if (!TestTrue(TEXT("namesOnly row present"), Row.IsValid())) return true;
    TestTrue(TEXT("namesOnly keeps setBy"), Row->HasField(TEXT("setBy")));
    return true;
}

// #240: reading known cvars must be one exact call, not one substring search per name. `names`
// returns one row per requested name, in request order, with found:false for a miss. Pre-fix,
// `names` did not exist and the missing `query` was refused.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FConsoleSearchNamesExactReadTest,
    "PinWright.system.console.search.NamesExactBatchRead",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FConsoleSearchNamesExactReadTest::RunTest(const FString& Parameters)
{
    using namespace ConsoleSearchSetByAndNamesTest;
    FPlantedCvar Planted(NamesProbeName, 5);
    if (!TestNotNull(TEXT("planted cvar registered"), Planted.Var))
    {
        return true;
    }
    Planted.Var->Set(TEXT("6"), ECVF_SetByConsole);

    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    TArray<TSharedPtr<FJsonValue>> Names;
    Names.Add(MakeShared<FJsonValueString>(MissingName));
    Names.Add(MakeShared<FJsonValueString>(FString(NamesProbeName).ToLower()));
    Payload->SetArrayField(TEXT("names"), Names);

    FTestResponseCapture Capture;
    TestTrue(TEXT("handler found"), InvokeHandlerWithCapture(TEXT("system.console.search"), Payload, Capture));
    if (!TestTrue(TEXT("names read succeeded"), Capture.bSuccess) || !Capture.Result.IsValid()) return true;

    const TArray<TSharedPtr<FJsonValue>>& Rows = Capture.Result->GetArrayField(TEXT("results"));
    if (!TestEqual(TEXT("one row per requested name"), Rows.Num(), 2)) return true;
    TestEqual(TEXT("totalMatches counts found names"), Capture.Result->GetNumberField(TEXT("totalMatches")), 1.0);

    const TSharedPtr<FJsonObject> Miss = Rows[0]->AsObject();
    TestEqual(TEXT("rows keep request order (miss first)"), Miss->GetStringField(TEXT("name")), FString(MissingName));
    TestFalse(TEXT("miss reports found:false"), Miss->GetBoolField(TEXT("found")));
    TestFalse(TEXT("miss carries no value"), Miss->HasField(TEXT("currentValue")));

    const TSharedPtr<FJsonObject> Hit = Rows[1]->AsObject();
    TestTrue(TEXT("case-insensitive exact hit reports found:true"), Hit->GetBoolField(TEXT("found")));
    TestEqual(TEXT("hit reports the registered spelling, not the request's"), Hit->GetStringField(TEXT("name")), FString(NamesProbeName));
    TestEqual(TEXT("hit carries the live value"), Hit->GetStringField(TEXT("currentValue")), FString(TEXT("6")));
    TestEqual(TEXT("hit carries setBy"), Hit->GetStringField(TEXT("setBy")), FString(TEXT("Console")));
    TestEqual(TEXT("hit kind"), Hit->GetStringField(TEXT("kind")), FString(TEXT("variable")));
    return true;
}

// The body (not the dispatcher's required-param gate) enforces exactly one of query / names.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FConsoleSearchQueryOrNamesTest,
    "PinWright.system.console.search.QueryXorNamesEnforced",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FConsoleSearchQueryOrNamesTest::RunTest(const FString& Parameters)
{
    using namespace ConsoleSearchSetByAndNamesTest;
    auto ExpectRejected = [this](const TCHAR* What, const TSharedPtr<FJsonObject>& Payload)
    {
        FTestResponseCapture Capture;
        TestTrue(FString::Printf(TEXT("%s: handler found"), What), InvokeHandlerWithCapture(TEXT("system.console.search"), Payload, Capture));
        TestFalse(FString::Printf(TEXT("%s: rejected"), What), Capture.bSuccess);
        TestEqual(FString::Printf(TEXT("%s: error code"), What), Capture.ErrorCode, FString(TEXT("INVALID_ARGUMENT")));
    };

    ExpectRejected(TEXT("neither"), MakeShared<FJsonObject>());

    TArray<TSharedPtr<FJsonValue>> Names;
    Names.Add(MakeShared<FJsonValueString>(MissingName));
    TSharedPtr<FJsonObject> Both = MakeShared<FJsonObject>();
    Both->SetStringField(TEXT("query"), TEXT("r."));
    Both->SetArrayField(TEXT("names"), Names);
    ExpectRejected(TEXT("both"), Both);

    TSharedPtr<FJsonObject> Empty = MakeShared<FJsonObject>();
    Empty->SetArrayField(TEXT("names"), TArray<TSharedPtr<FJsonValue>>());
    ExpectRejected(TEXT("empty names"), Empty);
    return true;
}
