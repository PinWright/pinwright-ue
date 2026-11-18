// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "Dom/JsonObject.h"

struct FAutomatedTestFilter;

namespace PinWrightRunTests
{
    inline constexpr double DefaultIsolatedChildTimeoutSeconds = 3600.0;
    inline constexpr double MinIsolatedChildTimeoutSeconds = 1.0;
    inline constexpr double MaxIsolatedChildTimeoutSeconds = 14400.0;

    class FRunLeaseState
    {
    public:
        // Returns zero while another generation owns the process-global automation controller.
        uint64 TryAcquire();
        bool IsOwner(uint64 Generation) const;
        bool Release(uint64 Generation);

    private:
        mutable FCriticalSection Mutex;
        uint64 NextGeneration = 1;
        uint64 ActiveGeneration = 0;
    };

    FRunLeaseState& GetProcessRunLeaseState();
    double ClampIsolatedChildTimeoutSeconds(double RequestedSeconds);

    enum class EIsolatedChildPollResult : uint8
    {
        Running,
        Exited,
        TimedOut
    };

    EIsolatedChildPollResult PollIsolatedChild(
        double StartedSeconds,
        double TimeoutSeconds,
        double NowSeconds,
        bool bHasExited);

    // Parses `filter` into the engine's own test filters exactly as the console's
    // `Automation RunTests` does (AutomationCommandline.cpp, GenerateTestNamesFromCommandLine):
    // '+' separates patterns; each is a case-insensitive substring of the full test name, '^'
    // anchors it at the start and '$' at the end, 'StartsWith:X' matches names under "X.", and
    // 'Group:Name' expands to that group's filters from the automation-controller settings (an
    // empty group contributes none). Matching is left to the engine (FAutomationGroupFilter
    // through IAutomationControllerManager::SetFilter). False + OutError when the filter holds no
    // pattern at all or names a group that does not exist.
    bool ParseRunTestsFilter(const FString& Filter, TArray<FAutomatedTestFilter>& OutFilters,
                             FString& OutError);

    struct FControllerDelegateStats
    {
        int32 Bound = 0;
        int32 Unbound = 0;
        int32 Active = 0;
    };

    void NoteControllerDelegateBound();
    void NoteControllerDelegateUnbound();
    FControllerDelegateStats GetControllerDelegateStats();

#if WITH_DEV_AUTOMATION_TESTS
    class FScopedControllerJobHold
    {
    public:
        FScopedControllerJobHold();
        ~FScopedControllerJobHold();
        FScopedControllerJobHold(const FScopedControllerJobHold&) = delete;
        FScopedControllerJobHold& operator=(const FScopedControllerJobHold&) = delete;

        bool CompleteHeldJob();
    };

    bool ShouldHoldControllerJobForTests();
    void RegisterHeldControllerJobCompletionForTests(TFunction<void()> Completion);
#endif

    enum class ELogVerdict : uint8
    {
        CompletedClean,
        CompletedWithFailures,
        CompletedWithSkips,
        NoTests,
        DidNotComplete,
        Crashed
    };

    struct FLogVerdict
    {
        ELogVerdict Verdict = ELogVerdict::DidNotComplete;
        int32 Found = INDEX_NONE;
        int32 Started = 0;
        int32 Succeeded = 0;
        int32 Failed = 0;
        int32 Skipped = 0;
        int32 Performed = INDEX_NONE;
        bool bTerminalMarker = false;
        bool bCountsReconciled = false;
    };

    FLogVerdict EvaluateAutomationLog(const FString& LogText);
    const TCHAR* LogVerdictToString(ELogVerdict Verdict);

    bool SplitIsolatedGroups(const FString& Filter, TArray<FString>& OutGroups, FString& OutError);
    FString ResolveCommandletExecutable();
    FString BuildIsolatedGroupCommandLine(
        const FString& ProjectPath,
        const FString& GroupFilter,
        const FString& LogPath);

    // One enabled test's controller state after the run: "success", "fail", "skipped",
    // "notRun" or "inProcess" (EAutomationState). Errors holds a failed test's error messages
    // in report order.
    struct FTestOutcome
    {
        FString Name;
        FString State;
        TArray<FString> Errors;
    };

    // A failed test's testResults entry lists its first MaxErrorsPerFailedTest errors; only the
    // first MaxFailedTestsWithErrors failed tests list any, so a mass failure stays readable.
    constexpr int32 MaxErrorsPerFailedTest = 3;
    constexpr int32 MaxFailedTestsWithErrors = 20;

    // Terminal result of every in-process run (exact names, filter, RunAll). Its keys are named
    // in the system.run_tests registration summary; PinWright.system.run_tests.SummaryNamesResultKeys
    // pins the two together. Counts are tallied from Outcomes: notRun includes inProcess.
    // logPath is this editor's log, where every test's full output is.
    TArray<TSharedPtr<FJsonValue>> MakeStringJsonArray(const TArray<FString>& Values);
    TSharedPtr<FJsonObject> MakeRunTestsResult(const TArray<FString>& RequestedTests,
                                               const TArray<FString>& ResolvedTests,
                                               const TArray<FString>& MissingTests,
                                               bool bHasErrors,
                                               const TArray<FTestOutcome>& Outcomes);
}
