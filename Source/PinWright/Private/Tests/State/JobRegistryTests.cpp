// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Misc/AutomationTest.h"
#include "State/JobRegistry.h"

#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Internationalization/Regex.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Tests/TestUtils.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryStartTest,
    "PinWright.state.job_registry.Start",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryStartTest::RunTest(const FString& Parameters)
{
    FJobRegistry Reg(/*TtlSeconds=*/3600, /*ProgressMinIntervalMs=*/0, /*MonitorLog=*/nullptr);
    const FString Id = Reg.Start(TEXT("test.method"), MakeShared<FJsonObject>());
    TestFalse(TEXT("ticket id non-empty"), Id.IsEmpty());

    FJobTicket Ticket;
    TestTrue(TEXT("ticket retrievable"), Reg.Get(Id, Ticket));
    TestEqual(TEXT("status running"), Ticket.Status, FString(TEXT("running")));
    TestEqual(TEXT("method matches"), Ticket.Method, FString(TEXT("test.method")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryCompleteTest,
    "PinWright.state.job_registry.Complete",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryCompleteTest::RunTest(const FString& Parameters)
{
    FJobRegistry Reg(3600, 0, nullptr);
    const FString Id = Reg.Start(TEXT("foo"), MakeShared<FJsonObject>());

    auto Result = MakeShared<FJsonObject>();
    Result->SetNumberField(TEXT("count"), 42);
    Reg.Complete(Id, /*bSuccess=*/true, Result, FString());

    FJobTicket Ticket;
    TestTrue(TEXT("found"), Reg.Get(Id, Ticket));
    TestEqual(TEXT("completed"), Ticket.Status, FString(TEXT("completed")));
    TestTrue(TEXT("result preserved"), Ticket.Result.IsValid()
        && Ticket.Result->GetNumberField(TEXT("count")) == 42);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryFailTest,
    "PinWright.state.job_registry.Fail",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryFailTest::RunTest(const FString& Parameters)
{
    FJobRegistry Reg(3600, 0, nullptr);
    const FString Id = Reg.Start(TEXT("foo"), MakeShared<FJsonObject>());
    Reg.Complete(Id, /*bSuccess=*/false, nullptr, TEXT("BOOM"));

    FJobTicket Ticket;
    Reg.Get(Id, Ticket);
    TestEqual(TEXT("failed"), Ticket.Status, FString(TEXT("failed")));
    TestEqual(TEXT("error preserved"), Ticket.Error, FString(TEXT("BOOM")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryCancelTest,
    "PinWright.state.job_registry.Cancel",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryCancelTest::RunTest(const FString& Parameters)
{
    FJobRegistry Reg(3600, 0, nullptr);
    const FString Id = Reg.Start(TEXT("foo"), MakeShared<FJsonObject>());

    bool bCancelCalled = false;
    Reg.SetCancelCallback(Id, [&]() { bCancelCalled = true; });
    TestTrue(TEXT("cancel is honoured for a verb that registered a hook"),
        Reg.Cancel(Id) == EJobCancelResult::Requested);
    TestTrue(TEXT("callback fired"), bCancelCalled);

    FJobTicket Ticket;
    Reg.Get(Id, Ticket);
    TestEqual(TEXT("cancelled status"), Ticket.Status, FString(TEXT("cancelled")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryEvictTest,
    "PinWright.state.job_registry.Evict",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryEvictTest::RunTest(const FString& Parameters)
{
    FJobRegistry Reg(/*TtlSeconds=*/0, 0, nullptr);
    const FString Id = Reg.Start(TEXT("foo"), MakeShared<FJsonObject>());
    Reg.Complete(Id, true, MakeShared<FJsonObject>(), FString());
    Reg.EvictExpired(FDateTime::UtcNow() + FTimespan::FromSeconds(1));

    FJobTicket Ticket;
    TestFalse(TEXT("evicted"), Reg.Get(Id, Ticket));
    return true;
}

// ---------------------------------------------------------------------------
// Cancellation honesty. system.job_cancel used to answer {cancelled:true} for any ticket that
// happened to be in "running", whether or not anything could stop the work — 16 of 19 ticketed
// verbs register no cancel hook at all. That is the worst possible place for a false success,
// because cancelling is what an agent does IN RESPONSE TO A HANG: it reported "stopped", the
// agent proceeded believing the editor was idle, and one recorded run wrote ~19,700 more files.
//
// These tests assert the FAILURE direction — that an uncancellable job says so — plus the two
// state consequences that make the lie expensive rather than merely untidy.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryCancelUnsupportedTest,
    "PinWright.state.job_registry.CancelReportsUnsupportedWithoutHook",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryCancelUnsupportedTest::RunTest(const FString& Parameters)
{
    FJobRegistry Reg(3600, 0, nullptr);
    // No SetCancelCallback: this is the shape of level.build_lighting,
    // mrq.run_jobs, render.nanite_rebuild_mesh and the eleven other verbs that cannot be stopped.
    const FString Id = Reg.Start(TEXT("level.build_lighting"), MakeShared<FJsonObject>());

    TestTrue(TEXT("a verb with no cancel hook reports Unsupported, not success"),
        Reg.Cancel(Id) == EJobCancelResult::Unsupported);

    // Consequence 1: the ticket must NOT be marked cancelled. The work is still running, and a
    // ticket that reads "cancelled" is the same lie one layer down — system.job_status would
    // corroborate the false success the caller was just refused.
    FJobTicket Ticket;
    TestTrue(TEXT("ticket still retrievable"), Reg.Get(Id, Ticket));
    TestEqual(TEXT("an uncancellable job stays 'running'"),
        Ticket.Status, FString(TEXT("running")));

    // Consequence 2: because the ticket was left running, the job's REAL outcome still lands.
    // Complete() refuses to overwrite a terminal ticket, so the old flip-to-cancelled silently
    // discarded the result of every job it failed to stop.
    auto Result = MakeShared<FJsonObject>();
    Result->SetNumberField(TEXT("built"), 7);
    Reg.Complete(Id, true, Result, FString());
    TestTrue(TEXT("ticket retrievable after completion"), Reg.Get(Id, Ticket));
    TestEqual(TEXT("the real outcome is not discarded"),
        Ticket.Status, FString(TEXT("completed")));
    TestTrue(TEXT("the real result survives"),
        Ticket.Result.IsValid() && Ticket.Result->GetNumberField(TEXT("built")) == 7);
    return true;
}

// An unsupported cancel must be inspection-only: no observer event, no monitor-log line. A
// "cancelled" broadcast would make the SSE bridge terminate the caller's stream with
// JOB_CANCELLED (PinWrightSubsystem) for a job that is still running.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryCancelUnsupportedIsSilentTest,
    "PinWright.state.job_registry.UnsupportedCancelBroadcastsNothing",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryCancelUnsupportedIsSilentTest::RunTest(const FString& Parameters)
{
    FJobRegistry Reg(3600, 0, nullptr);
    TArray<FString> Events;
    Reg.OnJobEvent().AddLambda(
        [&Events](const FString&, const FString& Event,
                  const TSharedPtr<FJsonObject>&, const TSharedPtr<FJsonObject>&)
        {
            Events.Add(Event);
        });

    const FString Id = Reg.Start(TEXT("mrq.run_jobs"), MakeShared<FJsonObject>());
    TestTrue(TEXT("cancel is unsupported"), Reg.Cancel(Id) == EJobCancelResult::Unsupported);

    TestEqual(TEXT("only the 'started' event fired"), Events.Num(), 1);
    if (Events.Num() > 0)
    {
        TestEqual(TEXT("no 'cancelled' event"), Events[0], FString(TEXT("started")));
    }
    return true;
}

// The two remaining outcomes a bare bool also collapsed together. They need different
// recoveries: NotRunning means job_status has the answer, NotFound means it never will.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryCancelRejectionsTest,
    "PinWright.state.job_registry.CancelDistinguishesMissingFromTerminal",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryCancelRejectionsTest::RunTest(const FString& Parameters)
{
    FJobRegistry Reg(3600, 0, nullptr);

    TestTrue(TEXT("an unknown ticket id is NotFound"),
        Reg.Cancel(TEXT("j_does_not_exist")) == EJobCancelResult::NotFound);

    const FString Id = Reg.Start(TEXT("foo"), MakeShared<FJsonObject>());
    Reg.SetCancelCallback(Id, [](){});
    Reg.Complete(Id, true, MakeShared<FJsonObject>(), FString());
    TestTrue(TEXT("an already-terminal ticket is NotRunning"),
        Reg.Cancel(Id) == EJobCancelResult::NotRunning);

    // Cancelling twice must not double-fire the hook. Complete() clears the callback, and a
    // terminal ticket is refused before the hook is ever reached.
    int32 HookCalls = 0;
    const FString Id2 = Reg.Start(TEXT("bar"), MakeShared<FJsonObject>());
    Reg.SetCancelCallback(Id2, [&HookCalls](){ ++HookCalls; });
    TestTrue(TEXT("first cancel is honoured"),
        Reg.Cancel(Id2) == EJobCancelResult::Requested);
    TestTrue(TEXT("second cancel is NotRunning"),
        Reg.Cancel(Id2) == EJobCancelResult::NotRunning);
    TestEqual(TEXT("cancel hook fired exactly once"), HookCalls, 1);
    return true;
}

// Characterization of a SEPARATE, unfixed finding, pinned here so it cannot change by accident.
//
// EvictExpired skips tickets whose status is "running", and a running ticket's CompletedAt is
// never written, so there is no registry-level deadline that can retire one. A job whose
// completion delegate never fires therefore leaks a "running" ticket for the lifetime of the
// editor process. This was flagged as a suspected cause of tickets stuck in "running", but no
// live stuck ticket was ever demonstrated, and any deadline would have to be long enough not to
// kill a legitimate multi-hour Lightmass build — so the behaviour is deliberately left as-is and
// merely documented. If a deadline is ever added, this test is the thing that should be updated
// on purpose rather than discovered by surprise.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryRunningTicketSurvivesEvictionTest,
    "PinWright.state.job_registry.RunningTicketIsNeverEvicted",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryRunningTicketSurvivesEvictionTest::RunTest(const FString& Parameters)
{
    FJobRegistry Reg(/*TtlSeconds=*/0, 0, nullptr);
    const FString Id = Reg.Start(TEXT("foo"), MakeShared<FJsonObject>());
    // Far past any plausible TTL.
    Reg.EvictExpired(FDateTime::UtcNow() + FTimespan::FromDays(30));

    FJobTicket Ticket;
    TestTrue(TEXT("a running ticket survives eviction regardless of age"), Reg.Get(Id, Ticket));
    TestEqual(TEXT("and is still running"), Ticket.Status, FString(TEXT("running")));
    return true;
}

// Ticket ids used the GUID's leading 8 hex digits, which on Linux (UUIDv7) are
// timestamp bits: every job started in the same second got the same id, and the
// later Start overwrote the earlier ticket in the map.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistrySameSecondIdsAreDistinctTest,
    "PinWright.state.job_registry.SameSecondIdsAreDistinct",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FJobRegistrySameSecondIdsAreDistinctTest::RunTest(const FString& Parameters)
{
    FJobRegistry Reg(3600, 0, nullptr);
    TSet<FString> Ids;
    for (int32 Index = 0; Index < 16; ++Index)
    {
        Ids.Add(Reg.Start(TEXT("system.run_tests"), MakeShared<FJsonObject>()));
    }
    TestEqual(TEXT("16 back-to-back starts get 16 distinct ids"), Ids.Num(), 16);
    TestEqual(TEXT("and 16 tickets"), Reg.List().Num(), 16);
    return true;
}

// The SSE bridge answers a streamed job from the terminal event alone. Complete() used to
// pass the result only on success, so a failed job's evidence (which tests failed) never
// reached the caller.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryFailedEventCarriesResultTest,
    "PinWright.state.job_registry.FailedEventCarriesResult",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryFailedEventCarriesResultTest::RunTest(const FString& Parameters)
{
    FJobRegistry Reg(3600, 0, nullptr);
    FString Event;
    FString Error;
    TSharedPtr<FJsonObject> EventResult;
    Reg.OnJobEvent().AddLambda(
        [&](const FString&, const FString& InEvent,
            const TSharedPtr<FJsonObject>& Payload, const TSharedPtr<FJsonObject>& ResultOrNull)
        {
            Event = InEvent;
            EventResult = ResultOrNull;
            if (Payload.IsValid())
            {
                Payload->TryGetStringField(TEXT("error"), Error);
            }
        });

    const FString Id = Reg.Start(TEXT("system.run_tests"), MakeShared<FJsonObject>());
    auto Result = MakeShared<FJsonObject>();
    Result->SetNumberField(TEXT("failed"), 2);
    Reg.Complete(Id, /*bSuccess=*/false, Result, TEXT("TESTS_FAILED"));

    TestEqual(TEXT("terminal event"), Event, FString(TEXT("failed")));
    TestEqual(TEXT("error in the payload"), Error, FString(TEXT("TESTS_FAILED")));
    TestTrue(TEXT("failed event carries the job's result"),
        EventResult.IsValid() && EventResult->GetNumberField(TEXT("failed")) == 2);
    return true;
}

// What the streamed caller is told for each terminal shape. A registered job code is the code,
// anything else (a sentence, an unregistered UPPER_SNAKE string) is kept in the message under
// JOB_FAILED, and the reply always names the ticket.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryTerminalResponseNamesJobErrorTest,
    "PinWright.state.job_registry.TerminalResponseNamesJobError",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryTerminalResponseNamesJobErrorTest::RunTest(const FString& Parameters)
{
    const FString Ticket = TEXT("j_test_ticket");
    auto MakeErrorPayload = [](const TCHAR* Error)
    {
        auto Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("error"), Error);
        return Payload;
    };

    auto JobResult = MakeShared<FJsonObject>();
    JobResult->SetBoolField(TEXT("has_errors"), true);
    const FJobRegistry::FTerminalResponse Coded = FJobRegistry::MakeTerminalResponse(
        Ticket, TEXT("failed"), MakeErrorPayload(TEXT("NO_TESTS_MATCHED")), JobResult);
    TestFalse(TEXT("coded failure is not success"), Coded.bSuccess);
    TestEqual(TEXT("code-shaped error is the code"), Coded.ErrorCode, FString(TEXT("NO_TESTS_MATCHED")));
    TestTrue(TEXT("message names the ticket"), Coded.Message.Contains(Ticket));
    TestTrue(TEXT("result carries the job's fields"),
        Coded.Result.IsValid() && Coded.Result->GetBoolField(TEXT("has_errors")));
    TestEqual(TEXT("result carries ticket_id"),
        Coded.Result->GetStringField(TEXT("ticket_id")), Ticket);
    TestFalse(TEXT("the job's own result object is not mutated"), JobResult->HasField(TEXT("ticket_id")));

    const FJobRegistry::FTerminalResponse Sentence = FJobRegistry::MakeTerminalResponse(
        Ticket, TEXT("failed"), MakeErrorPayload(TEXT("Queue was unavailable when render started")), nullptr);
    TestEqual(TEXT("free-text error keeps the generic code"), Sentence.ErrorCode, FString(TEXT("JOB_FAILED")));
    TestTrue(TEXT("free-text error is kept in the message"),
        Sentence.Message.Contains(TEXT("Queue was unavailable when render started")));

    const FJobRegistry::FTerminalResponse Unregistered = FJobRegistry::MakeTerminalResponse(
        Ticket, TEXT("failed"), MakeErrorPayload(TEXT("SOME_UNREGISTERED_CODE")), nullptr);
    TestEqual(TEXT("an unregistered code-shaped error does not reach the wire as a code"),
        Unregistered.ErrorCode, FString(TEXT("JOB_FAILED")));
    TestTrue(TEXT("the unregistered string is kept in the message"),
        Unregistered.Message.Contains(TEXT("SOME_UNREGISTERED_CODE")));

    const FJobRegistry::FTerminalResponse Cancelled =
        FJobRegistry::MakeTerminalResponse(Ticket, TEXT("cancelled"), nullptr, nullptr);
    TestEqual(TEXT("cancel code"), Cancelled.ErrorCode, FString(TEXT("JOB_CANCELLED")));
    TestEqual(TEXT("cancelled reply names the ticket"),
        Cancelled.Result->GetStringField(TEXT("ticket_id")), Ticket);

    const FJobRegistry::FTerminalResponse Completed =
        FJobRegistry::MakeTerminalResponse(Ticket, TEXT("completed"), nullptr, JobResult);
    TestTrue(TEXT("completed is success"), Completed.bSuccess);
    TestTrue(TEXT("completed has no error code"), Completed.ErrorCode.IsEmpty());
    TestEqual(TEXT("completed reply names the ticket"),
        Completed.Result->GetStringField(TEXT("ticket_id")), Ticket);
    return true;
}

// MakeTerminalResponse puts a job's error on the wire as the code only when it is in the
// registry's job-completion list; a code a job completes with that is missing there degrades to
// JOB_FAILED. Source scan of every completion call whose LAST argument is a literal code
// (OnComplete/Completion/Finish/Resolve(false, ..., CODE) and Registry.Complete(Id, false, ...,
// CODE)): each must come back as its own code. A floor, not a proof: codes passed through a
// variable or a ternary are not seen.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FJobRegistryCompletionSiteCodesListedTest,
    "PinWright.state.job_registry.CompletionSiteCodesAreListed",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FJobRegistryCompletionSiteCodesListedTest::RunTest(const FString& Parameters)
{
    const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("PinWright"));
    if (!TestTrue(TEXT("plugin resolves"), Plugin.IsValid()))
    {
        return false;
    }
    TArray<FString> Files;
    const FString SourceDir = Plugin->GetBaseDir() / TEXT("Source");
    IFileManager::Get().FindFilesRecursive(Files, *SourceDir, TEXT("*.cpp"), true, false, false);
    IFileManager::Get().FindFilesRecursive(Files, *SourceDir, TEXT("*.h"), true, false, false);

    const FRegexPattern Pattern(TEXT(
        "\\b(?:Complete|OnComplete|InOnComplete|Completion|Resolve|Finish)\\s*\\(\\s*"
        "(?:[A-Za-z_][A-Za-z0-9_.>-]*\\s*,\\s*)?(?:/\\*[^*]*\\*/\\s*)?false\\s*,[^;]*?"
        "(?:TEXT\\(\\s*\"([A-Z][A-Z0-9_]+)\"\\s*\\)|ErrorCodes::ERR_([A-Z0-9_]+))\\s*\\)\\s*;"));
    int32 Sites = 0;
    for (const FString& File : Files)
    {
        if (File.Contains(TEXT("/Tests/")))
        {
            continue;
        }
        FString Raw;
        if (!FFileHelper::LoadFileToString(Raw, *File))
        {
            continue;
        }
        FRegexMatcher Matcher(Pattern, NeutralizeSourceText(Raw));
        while (Matcher.FindNext())
        {
            ++Sites;
            FString Code = Matcher.GetCaptureGroup(1);
            if (Code.IsEmpty())
            {
                Code = Matcher.GetCaptureGroup(2);
            }
            auto Payload = MakeShared<FJsonObject>();
            Payload->SetStringField(TEXT("error"), Code);
            const FJobRegistry::FTerminalResponse Response =
                FJobRegistry::MakeTerminalResponse(TEXT("j_scan"), TEXT("failed"), Payload, nullptr);
            TestEqual(FString::Printf(TEXT("%s (%s) reaches the caller as its own code"),
                    *Code, *FPaths::GetCleanFilename(File)),
                Response.ErrorCode, Code);
        }
    }
    // Liveness: an ICU-less build or a moved tree matches nothing and would pass vacuously.
    TestTrue(FString::Printf(TEXT("scan found completion sites (%d)"), Sites), Sites >= 10);
    return true;
}
