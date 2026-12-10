// Copyright (c) 2026 Alexander Penkin. MIT License.

// material.compile_mgir retries a transient save failure (MGIRSaveRetry::Run).
//
// Seen live: the engine could not open its Saved/<package>.tmp for writing, compile_mgir
// answered MGIR_SAVE_FAILED, and the next save a second later succeeded. The policy is tested
// through a fake save because provoking a real temp-file open failure needs a filesystem fault
// the test cannot stage portably (an unwritable Saved/ would break every other test and the
// editor's own writes).
#include "Misc/AutomationTest.h"

#include "MGIR/MGIRCompiler.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwMgirSaveRetryPolicyTest,
    "PinWright.Material.CompileMgir.SaveRetry.RetriesOnlyTransientFailures",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwMgirSaveRetryPolicyTest::RunTest(const FString& Parameters)
{
    EAssetSaveState State;
    int32 Attempts = 0;

    // Fails twice, then lands: retried, success, 3 attempts.
    int32 Calls = 0;
    bool bSaved = MGIRSaveRetry::Run([&Calls](EAssetSaveState& S)
        {
            S = ++Calls < 3 ? EAssetSaveState::Failed : EAssetSaveState::Written;
            return S == EAssetSaveState::Written;
        }, State, Attempts, 0.0f);
    TestTrue(TEXT("a transient Failed then Written saves"), bSaved);
    TestEqual(TEXT("saveAttempts counts every call"), Attempts, 3);

    // Always fails: bounded at MaxAttempts.
    Calls = 0;
    bSaved = MGIRSaveRetry::Run([&Calls](EAssetSaveState& S) { ++Calls; S = EAssetSaveState::Failed; return false; },
        State, Attempts, 0.0f);
    TestFalse(TEXT("a persistent Failed gives up"), bSaved);
    TestEqual(TEXT("bounded at MaxAttempts"), Attempts, MGIRSaveRetry::MaxAttempts);
    TestEqual(TEXT("no call past the bound"), Calls, MGIRSaveRetry::MaxAttempts);

    // Deterministic refusals are never retried.
    for (const EAssetSaveState Refusal : { EAssetSaveState::BlockedByPie, EAssetSaveState::DiskStateDiverged,
                                           EAssetSaveState::NotPersistable })
    {
        Calls = 0;
        MGIRSaveRetry::Run([&Calls, Refusal](EAssetSaveState& S) { ++Calls; S = Refusal; return false; },
            State, Attempts, 0.0f);
        TestEqual(TEXT("a refusal is tried once"), Calls, 1);
        TestEqual(TEXT("and reported as one attempt"), Attempts, 1);
    }

    // First-try success: one attempt.
    bSaved = MGIRSaveRetry::Run([](EAssetSaveState& S) { S = EAssetSaveState::Written; return true; },
        State, Attempts, 0.0f);
    TestTrue(TEXT("a clean save"), bSaved);
    TestEqual(TEXT("is one attempt"), Attempts, 1);
    return true;
}
