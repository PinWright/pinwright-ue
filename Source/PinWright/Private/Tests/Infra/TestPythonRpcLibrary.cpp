// Copyright (c) 2026 Alexander Penkin. MIT License.

// UPinWrightRpcLibrary: every RPC method callable from the editor's own Python, in-process.
//
// The three paths a call can take, each measured through the live subsystem's dispatcher:
//   - answered inline: the JSON {success, result} comes back from the same call;
//   - deferred (the safe-point gate parks a tick-unsafe verb): a pending ticket comes back and
//     system.job_status reports the real answer once the dispatcher drains it;
//   - nested inside a running request (a python.execute script importing `pinwright`): the
//     call must run at once. Queued behind the request that is waiting for it, it would only
//     ever come back pending, which is the deadlock this path exists to avoid.

#include "Misc/AutomationTest.h"

#include "Dispatch/RpcDispatcher.h"
#include "Dispatch/SafePoint.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "PinWrightRpcLibrary.h"
#include "PinWrightRuntimeSubsystem.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Tests/TestSkipReporting.h"

namespace PythonRpcLibraryTests
{
    TSharedPtr<FJsonObject> ParseAnswer(const FString& Text)
    {
        TSharedPtr<FJsonObject> Object;
        const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Text);
        FJsonSerializer::Deserialize(Reader, Object);
        return Object;
    }

    TSharedPtr<FJsonObject> CallParsed(const FString& Method, const FString& ParamsJson)
    {
        return ParseAnswer(UPinWrightRpcLibrary::Call(Method, ParamsJson));
    }

    struct FScopedForcedUnsafeTickUnsafeMethod
    {
        explicit FScopedForcedUnsafeTickUnsafeMethod(const FString& Method)
        {
            PinWrightSafePoint::SetExtraTickUnsafeMethodForTests(Method);
            PinWrightSafePoint::SetForcedUnsafeForTests(true);
        }
        ~FScopedForcedUnsafeTickUnsafeMethod()
        {
            PinWrightSafePoint::SetForcedUnsafeForTests(false);
            PinWrightSafePoint::SetExtraTickUnsafeMethodForTests(FString());
        }
    };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPythonRpcLibraryInlineCallTest,
    "PinWright.python.rpc_library.InlineCallReturnsResultOrError",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPythonRpcLibraryInlineCallTest::RunTest(const FString& Parameters)
{
    using namespace PythonRpcLibraryTests;

    const TSharedPtr<FJsonObject> Ok = CallParsed(TEXT("_test.beta"), FString());
    if (!TestTrue(TEXT("answer is JSON"), Ok.IsValid()))
    {
        return false;
    }
    TestTrue(TEXT("success"), Ok->GetBoolField(TEXT("success")));
    TestFalse(TEXT("not pending"), Ok->HasField(TEXT("pending")));
    const TSharedPtr<FJsonObject>* Result = nullptr;
    TestTrue(TEXT("result object"), Ok->TryGetObjectField(TEXT("result"), Result) && Result);
    if (Result)
    {
        TestEqual(TEXT("the handler's own answer"), (*Result)->GetStringField(TEXT("message")),
                  FString(TEXT("beta ok")));
    }

    const TSharedPtr<FJsonObject> Unknown = CallParsed(TEXT("_test.no_such_method"), TEXT("{}"));
    TestFalse(TEXT("unknown method fails"), Unknown->GetBoolField(TEXT("success")));
    TestEqual(TEXT("dispatcher's own code"), Unknown->GetStringField(TEXT("code")),
              FString(TEXT("UNKNOWN_ACTION")));

    const TSharedPtr<FJsonObject> BadParam = CallParsed(TEXT("_test.beta"), TEXT("{\"x\": 1}"));
    TestEqual(TEXT("params are validated as for MCP callers"),
              BadParam->GetStringField(TEXT("code")), FString(TEXT("UNKNOWN_PARAMS")));

    const TSharedPtr<FJsonObject> BadJson = CallParsed(TEXT("_test.beta"), TEXT("{not json"));
    TestEqual(TEXT("params that are not JSON"), BadJson->GetStringField(TEXT("code")),
              FString(TEXT("INVALID_JSON")));

    const TSharedPtr<FJsonObject> Listed = ParseAnswer(UPinWrightRpcLibrary::ListMethods());
    bool bFoundAlpha = false;
    const TArray<TSharedPtr<FJsonValue>>* Methods = nullptr;
    if (Listed.IsValid() && Listed->TryGetArrayField(TEXT("methods"), Methods) && Methods)
    {
        for (const TSharedPtr<FJsonValue>& Value : *Methods)
        {
            const TSharedPtr<FJsonObject> Method = Value->AsObject();
            if (Method.IsValid() && Method->GetStringField(TEXT("name")) == TEXT("_test.alpha"))
            {
                bFoundAlpha = true;
                TestEqual(TEXT("summary from the registry"), Method->GetStringField(TEXT("summary")),
                          FString(TEXT("Test handler alpha")));
                TestEqual(TEXT("params from the registry"),
                          Method->GetArrayField(TEXT("params")).Num(), 2);
                TestFalse(TEXT("mutating flag"), Method->GetBoolField(TEXT("mutating")));
            }
        }
    }
    TestTrue(TEXT("list_methods carries _test.alpha"), bFoundAlpha);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPythonRpcLibraryDeferredCallTest,
    "PinWright.python.rpc_library.DeferredCallReturnsPollableTicket",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPythonRpcLibraryDeferredCallTest::RunTest(const FString& Parameters)
{
    using namespace PythonRpcLibraryTests;

    UPinWrightRuntimeSubsystem* Subsystem = UPinWrightRuntimeSubsystem::Get();
    if (!TestNotNull(TEXT("runtime subsystem"), Subsystem) ||
        !TestTrue(TEXT("dispatcher"), Subsystem->GetDispatcher().IsValid()))
    {
        return false;
    }

    FString Ticket;
    {
        FScopedForcedUnsafeTickUnsafeMethod Unsafe(TEXT("_test.beta"));
        const TSharedPtr<FJsonObject> Pending = CallParsed(TEXT("_test.beta"), FString());
        TestTrue(TEXT("success"), Pending->GetBoolField(TEXT("success")));
        TestTrue(TEXT("pending, not answered"), Pending->GetBoolField(TEXT("pending")));
        Ticket = Pending->GetStringField(TEXT("ticket"));
        TestFalse(TEXT("ticket"), Ticket.IsEmpty());

        const TSharedPtr<FJsonObject> Running = CallParsed(TEXT("system.job_status"),
            FString::Printf(TEXT("{\"ticket_id\": \"%s\"}"), *Ticket));
        TestEqual(TEXT("still running while the gate holds it"),
                  Running->GetObjectField(TEXT("result"))->GetStringField(TEXT("status")),
                  FString(TEXT("running")));
        // job_status's own answer for a running job has a job envelope's shape; it is an
        // answer, not another pending call (a poll that returned Pending would never end).
        TestFalse(TEXT("job_status answers inline, not pending"), Running->HasField(TEXT("pending")));
    }

    // The ticker drain the dispatcher would run at its next safe point.
    Subsystem->GetDispatcher()->ProcessPendingRequests();

    const TSharedPtr<FJsonObject> Done = CallParsed(TEXT("system.job_status"),
        FString::Printf(TEXT("{\"ticket_id\": \"%s\"}"), *Ticket));
    const TSharedPtr<FJsonObject> Status = Done->GetObjectField(TEXT("result"));
    TestEqual(TEXT("completed once drained"), Status->GetStringField(TEXT("status")),
              FString(TEXT("completed")));
    TestEqual(TEXT("the handler's answer is the job result"),
              Status->GetObjectField(TEXT("result"))->GetStringField(TEXT("message")),
              FString(TEXT("beta ok")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPythonRpcLibraryNestedCallTest,
    "PinWright.python.rpc_library.CallInsidePythonExecuteRunsAtOnce",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPythonRpcLibraryNestedCallTest::RunTest(const FString& Parameters)
{
    using namespace PythonRpcLibraryTests;

    // pinwright.Pending would mean the nested call was queued behind this python.execute.
    const FString Script =
        TEXT("import json, unreal, pinwright\n")
        TEXT("beta = pinwright._test.beta()\n")
        TEXT("try:\n")
        TEXT("    pinwright._test.alpha()\n")
        TEXT("    code = 'none'\n")
        TEXT("except pinwright.Error as error:\n")
        TEXT("    code = error.code\n")
        TEXT("unreal.log('PINWRIGHT_RPC_PROBE ' + json.dumps({\n")
        TEXT("    'beta': beta.get('message') if isinstance(beta, dict) else repr(beta),\n")
        TEXT("    'missing': code,\n")
        TEXT("    'listed': [m['name'] for m in pinwright.methods('_test.alpha')]}))\n");

    const TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
    Params->SetStringField(TEXT("code"), Script);
    FString ParamsJson;
    const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&ParamsJson);
    FJsonSerializer::Serialize(Params, Writer);

    const FString AnswerText = UPinWrightRpcLibrary::Call(TEXT("python.execute"), ParamsJson);
    const TSharedPtr<FJsonObject> Answer = ParseAnswer(AnswerText);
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
    if (!TestTrue(TEXT("probe line logged"), Log.Split(TEXT("PINWRIGHT_RPC_PROBE "), nullptr, &Probe)))
    {
        AddError(Log);
        return false;
    }
    Probe.Split(TEXT("\n"), &Probe, nullptr);
    const TSharedPtr<FJsonObject> Seen = ParseAnswer(Probe);
    if (!TestTrue(TEXT("probe is JSON"), Seen.IsValid()))
    {
        return false;
    }
    TestEqual(TEXT("nested call answered in the same script"), Seen->GetStringField(TEXT("beta")),
              FString(TEXT("beta ok")));
    TestEqual(TEXT("nested failure raises pinwright.Error with the dispatcher's code"),
              Seen->GetStringField(TEXT("missing")), FString(TEXT("MISSING_REQUIRED_PARAM")));
    TestEqual(TEXT("pinwright.methods reads the registry"),
              Seen->GetArrayField(TEXT("listed")).Num(), 1);
    return true;
}
