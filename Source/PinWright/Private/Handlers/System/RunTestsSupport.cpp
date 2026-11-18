// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Handlers/System/RunTestsSupport.h"

#include "AutomationControllerSettings.h"
#include "Dom/JsonValue.h"
#include "HAL/PlatformOutputDevices.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"

namespace PinWrightRunTests
{
    namespace
    {
        FCriticalSection ControllerDelegateStatsMutex;
        FControllerDelegateStats ControllerDelegateStats;

#if WITH_DEV_AUTOMATION_TESTS
        bool bHoldControllerJobForTests = false;
        TFunction<void()> HeldControllerJobCompletion;
#endif

        bool TryParseRunTestsNumberBetween(
            const FString& Line,
            const TCHAR* Prefix,
            const TCHAR* Suffix,
            int32& OutValue)
        {
            const int32 PrefixIndex = Line.Find(Prefix, ESearchCase::IgnoreCase);
            if (PrefixIndex == INDEX_NONE)
            {
                return false;
            }

            const int32 NumberIndex = PrefixIndex + FCString::Strlen(Prefix);
            const int32 SuffixIndex = Line.Find(Suffix, ESearchCase::IgnoreCase,
                                                ESearchDir::FromStart, NumberIndex);
            if (SuffixIndex <= NumberIndex)
            {
                return false;
            }

            const FString Digits = Line.Mid(NumberIndex, SuffixIndex - NumberIndex).TrimStartAndEnd();
            if (Digits.IsEmpty())
            {
                return false;
            }
            for (const TCHAR Character : Digits)
            {
                if (!FChar::IsDigit(Character))
                {
                    return false;
                }
            }

            OutValue = FCString::Atoi(*Digits);
            return true;
        }

        bool IsRunTestsArgumentEcho(const FString& Line)
        {
            return Line.Contains(TEXT("Command Line:"), ESearchCase::IgnoreCase) ||
                   Line.Contains(TEXT("commandline="), ESearchCase::IgnoreCase) ||
                   Line.Contains(TEXT("-TestExit"), ESearchCase::IgnoreCase) ||
                   Line.Contains(TEXT("-ExecCmds"), ESearchCase::IgnoreCase);
        }
    }

    uint64 FRunLeaseState::TryAcquire()
    {
        FScopeLock Lock(&Mutex);
        if (ActiveGeneration != 0)
        {
            return 0;
        }

        ActiveGeneration = NextGeneration++;
        if (NextGeneration == 0)
        {
            NextGeneration = 1;
        }
        return ActiveGeneration;
    }

    bool FRunLeaseState::IsOwner(uint64 Generation) const
    {
        FScopeLock Lock(&Mutex);
        return Generation != 0 && ActiveGeneration == Generation;
    }

    bool FRunLeaseState::Release(uint64 Generation)
    {
        FScopeLock Lock(&Mutex);
        if (Generation == 0 || ActiveGeneration != Generation)
        {
            return false;
        }

        ActiveGeneration = 0;
        return true;
    }

    FRunLeaseState& GetProcessRunLeaseState()
    {
        static FRunLeaseState State;
        return State;
    }

    double ClampIsolatedChildTimeoutSeconds(double RequestedSeconds)
    {
        if (!FMath::IsFinite(RequestedSeconds))
        {
            return DefaultIsolatedChildTimeoutSeconds;
        }
        return FMath::Clamp(
            RequestedSeconds,
            MinIsolatedChildTimeoutSeconds,
            MaxIsolatedChildTimeoutSeconds);
    }

    EIsolatedChildPollResult PollIsolatedChild(
        double StartedSeconds,
        double TimeoutSeconds,
        double NowSeconds,
        bool bHasExited)
    {
        if (bHasExited)
        {
            return EIsolatedChildPollResult::Exited;
        }
        return NowSeconds - StartedSeconds >= TimeoutSeconds
            ? EIsolatedChildPollResult::TimedOut
            : EIsolatedChildPollResult::Running;
    }

    bool ParseRunTestsFilter(const FString& Filter, TArray<FAutomatedTestFilter>& OutFilters,
                             FString& OutError)
    {
        OutFilters.Reset();
        OutError.Reset();

        TArray<FString> Arguments;
        Filter.ParseIntoArray(Arguments, TEXT("+"), /*bCullEmpty=*/true);
        bool bAnyPattern = false;
        for (const FString& RawArgument : Arguments)
        {
            FString Argument = RawArgument.TrimStartAndEnd();
            if (Argument.IsEmpty())
            {
                // The engine turns a blank pattern into one that matches every test; a stray
                // '+' must not widen a run to the whole suite.
                continue;
            }
            bAnyPattern = true;
            if (Argument.StartsWith(TEXT("StartsWith:")))
            {
                FString Prefix = Argument.RightChop(FCString::Strlen(TEXT("StartsWith:"))).TrimStart();
                if (!Prefix.EndsWith(TEXT(".")))
                {
                    Prefix += TEXT(".");
                }
                OutFilters.Add(FAutomatedTestFilter(Prefix, /*InMatchFromStart=*/true, /*InMatchFromEnd=*/false));
            }
            else if (Argument.StartsWith(TEXT("Group:")))
            {
                const FString GroupName = Argument.RightChop(FCString::Strlen(TEXT("Group:"))).TrimStart();
                bool bFoundGroup = false;
                for (const FAutomatedTestGroup& Group : GetDefault<UAutomationControllerSettings>()->Groups)
                {
                    if (Group.Name == GroupName)
                    {
                        bFoundGroup = true;
                        OutFilters.Append(Group.Filters);
                    }
                }
                // The console logs an unknown group and runs the other patterns; a typo there
                // silently narrows the run, so it is refused here.
                if (!bFoundGroup)
                {
                    OutError = FString::Printf(
                        TEXT("filter pattern 'Group:%s' names no automation group in the ")
                        TEXT("automation-controller settings"), *GroupName);
                    return false;
                }
            }
            else
            {
                const bool bFromStart = Argument.StartsWith(TEXT("^"));
                if (bFromStart)
                {
                    Argument.RightChopInline(1);
                }
                const bool bFromEnd = Argument.EndsWith(TEXT("$"));
                if (bFromEnd)
                {
                    Argument.LeftChopInline(1);
                }
                OutFilters.Add(FAutomatedTestFilter(Argument, bFromStart, bFromEnd));
            }
        }
        if (!bAnyPattern)
        {
            OutError = TEXT("filter contains no test-name patterns");
            return false;
        }
        return true;
    }

    void NoteControllerDelegateBound()
    {
        FScopeLock Lock(&ControllerDelegateStatsMutex);
        ++ControllerDelegateStats.Bound;
        ++ControllerDelegateStats.Active;
    }

    void NoteControllerDelegateUnbound()
    {
        FScopeLock Lock(&ControllerDelegateStatsMutex);
        ++ControllerDelegateStats.Unbound;
        ControllerDelegateStats.Active = FMath::Max(0, ControllerDelegateStats.Active - 1);
    }

    FControllerDelegateStats GetControllerDelegateStats()
    {
        FScopeLock Lock(&ControllerDelegateStatsMutex);
        return ControllerDelegateStats;
    }

#if WITH_DEV_AUTOMATION_TESTS
    FScopedControllerJobHold::FScopedControllerJobHold()
    {
        FScopeLock Lock(&ControllerDelegateStatsMutex);
        check(!bHoldControllerJobForTests);
        check(!HeldControllerJobCompletion);
        bHoldControllerJobForTests = true;
    }

    FScopedControllerJobHold::~FScopedControllerJobHold()
    {
        CompleteHeldJob();
        FScopeLock Lock(&ControllerDelegateStatsMutex);
        bHoldControllerJobForTests = false;
        HeldControllerJobCompletion = nullptr;
    }

    bool FScopedControllerJobHold::CompleteHeldJob()
    {
        TFunction<void()> Completion;
        {
            FScopeLock Lock(&ControllerDelegateStatsMutex);
            Completion = MoveTemp(HeldControllerJobCompletion);
        }
        if (!Completion)
        {
            return false;
        }
        Completion();
        return true;
    }

    bool ShouldHoldControllerJobForTests()
    {
        FScopeLock Lock(&ControllerDelegateStatsMutex);
        return bHoldControllerJobForTests;
    }

    void RegisterHeldControllerJobCompletionForTests(TFunction<void()> Completion)
    {
        FScopeLock Lock(&ControllerDelegateStatsMutex);
        check(bHoldControllerJobForTests);
        check(!HeldControllerJobCompletion);
        HeldControllerJobCompletion = MoveTemp(Completion);
    }
#endif

    FLogVerdict EvaluateAutomationLog(const FString& LogText)
    {
        FLogVerdict Result;
        TArray<FString> Lines;
        LogText.ParseIntoArrayLines(Lines, /*bCullEmpty=*/false);

        int32 LastTestLine = INDEX_NONE;
        int32 TerminalMarkerLine = INDEX_NONE;
        bool bFatal = false;

        for (int32 LineIndex = 0; LineIndex < Lines.Num(); ++LineIndex)
        {
            const FString& Line = Lines[LineIndex];
            if (Line.Contains(TEXT("Test Started."), ESearchCase::IgnoreCase))
            {
                ++Result.Started;
                LastTestLine = LineIndex;
            }
            if (Line.Contains(TEXT("Test Completed."), ESearchCase::IgnoreCase))
            {
                LastTestLine = LineIndex;
                if (Line.Contains(TEXT("Result={Success}"), ESearchCase::IgnoreCase))
                {
                    ++Result.Succeeded;
                }
                else if (Line.Contains(TEXT("Result={Fail}"), ESearchCase::IgnoreCase))
                {
                    ++Result.Failed;
                }
            }

            int32 Found = 0;
            if (!IsRunTestsArgumentEcho(Line) &&
                Line.Contains(TEXT("LogAutomationCommandLine"), ESearchCase::IgnoreCase) &&
                TryParseRunTestsNumberBetween(Line, TEXT("Found "), TEXT(" automation test"), Found))
            {
                Result.Found = Found;
            }

            int32 Performed = 0;
            if (!IsRunTestsArgumentEcho(Line) &&
                Line.Contains(TEXT("LogAutomationCommandLine"), ESearchCase::IgnoreCase) &&
                TryParseRunTestsNumberBetween(
                    Line,
                    TEXT("Automation Test Queue Empty "),
                    TEXT(" tests performed"),
                    Performed))
            {
                Result.Performed = Performed;
                TerminalMarkerLine = LineIndex;
            }

            bFatal |= Line.Contains(TEXT("Fatal error:"), ESearchCase::IgnoreCase) ||
                      Line.Contains(TEXT("Assertion failed:"), ESearchCase::IgnoreCase) ||
                      Line.Contains(TEXT("Unhandled Exception:"), ESearchCase::IgnoreCase) ||
                      Line.Contains(TEXT("CrashContext runtime-xml"), ESearchCase::IgnoreCase);
            if (Line.Contains(TEXT("PINWRIGHT_ASSERTIONS_SKIPPED"), ESearchCase::CaseSensitive))
            {
                ++Result.Skipped;
            }
        }

        Result.bTerminalMarker = TerminalMarkerLine != INDEX_NONE &&
                                 TerminalMarkerLine > LastTestLine;
        const int32 Finished = Result.Succeeded + Result.Failed;
        Result.bCountsReconciled = Result.Started == Finished &&
                                   Result.Found != INDEX_NONE &&
                                   Result.Performed != INDEX_NONE &&
                                   Result.Performed == Finished &&
                                   Result.Performed == Result.Found;

        if (bFatal)
        {
            Result.Verdict = ELogVerdict::Crashed;
        }
        else if (!Result.bTerminalMarker || !Result.bCountsReconciled)
        {
            Result.Verdict = ELogVerdict::DidNotComplete;
        }
        else if (Result.Performed == 0)
        {
            Result.Verdict = ELogVerdict::NoTests;
        }
        else if (Result.Failed > 0)
        {
            Result.Verdict = ELogVerdict::CompletedWithFailures;
        }
        else if (Result.Skipped > 0)
        {
            Result.Verdict = ELogVerdict::CompletedWithSkips;
        }
        else
        {
            Result.Verdict = ELogVerdict::CompletedClean;
        }
        return Result;
    }

    const TCHAR* LogVerdictToString(ELogVerdict Verdict)
    {
        switch (Verdict)
        {
        case ELogVerdict::CompletedClean:         return TEXT("COMPLETED_CLEAN");
        case ELogVerdict::CompletedWithFailures: return TEXT("COMPLETED_WITH_FAILURES");
        case ELogVerdict::CompletedWithSkips:    return TEXT("COMPLETED_WITH_SKIPS");
        case ELogVerdict::NoTests:               return TEXT("NO_TESTS");
        case ELogVerdict::DidNotComplete:        return TEXT("DID_NOT_COMPLETE");
        case ELogVerdict::Crashed:               return TEXT("CRASHED");
        }
        return TEXT("DID_NOT_COMPLETE");
    }

    bool SplitIsolatedGroups(const FString& Filter, TArray<FString>& OutGroups, FString& OutError)
    {
        OutGroups.Reset();
        OutError.Reset();

        TArray<FString> Groups;
        Filter.ParseIntoArray(Groups, TEXT("+"), /*bCullEmpty=*/false);
        for (FString& Group : Groups)
        {
            Group.TrimStartAndEndInline();
            if (Group.IsEmpty())
            {
                OutError = TEXT("filter contains an empty '+'-separated group");
                return false;
            }
            if (Group.Contains(TEXT(",")) || Group.Contains(TEXT(";")) ||
                Group.Contains(TEXT("\"")))
            {
                OutError = TEXT("isolated group filters must not contain quotes or ExecCmds separators");
                return false;
            }
            for (const TCHAR Character : Group)
            {
                if (FChar::IsControl(Character))
                {
                    OutError = TEXT("isolated group filters must not contain control characters");
                    return false;
                }
            }
            OutGroups.AddUnique(Group);
        }

        if (OutGroups.IsEmpty())
        {
            OutError = TEXT("isolateGroups requires a non-empty filter");
            return false;
        }
        return true;
    }

    FString ResolveCommandletExecutable()
    {
        const FString EditorExecutable = FPlatformProcess::ExecutablePath();
        const FString BaseName = FPaths::GetBaseFilename(EditorExecutable);
        if (BaseName.EndsWith(TEXT("-Cmd"), ESearchCase::IgnoreCase))
        {
            return EditorExecutable;
        }

        const FString Extension = FPaths::GetExtension(EditorExecutable, /*bIncludeDot=*/true);
        const FString Candidate = FPaths::Combine(
            FPaths::GetPath(EditorExecutable), BaseName + TEXT("-Cmd") + Extension);
        return FPaths::FileExists(Candidate) ? Candidate : EditorExecutable;
    }

    FString BuildIsolatedGroupCommandLine(
        const FString& ProjectPath,
        const FString& GroupFilter,
        const FString& GroupLogPath)
    {
        const FString PrivateMonitorPath = FPaths::ChangeExtension(GroupLogPath, TEXT("jobs.jsonl"));
        return FString::Printf(
            TEXT("\"%s\" -ExecCmds=\"Automation RunTests %s,Quit\" ")
            TEXT("-TestExit=\"Automation Test Queue Empty\" -unattended -nopause -nosplash ")
            TEXT("-nosound -RenderOffscreen -nocefaccelpaint -RunningUnattendedScript -Multiprocess ")
            TEXT("-PinWrightIsolatedTestChild=\"%s\" -Abslog=\"%s\""),
            *ProjectPath,
            *GroupFilter,
            *PrivateMonitorPath,
            *GroupLogPath);
    }

    TArray<TSharedPtr<FJsonValue>> MakeStringJsonArray(const TArray<FString>& Values)
    {
        TArray<TSharedPtr<FJsonValue>> Out;
        Out.Reserve(Values.Num());
        for (const FString& Value : Values)
        {
            Out.Add(MakeShared<FJsonValueString>(Value));
        }
        return Out;
    }

    TSharedPtr<FJsonObject> MakeRunTestsResult(const TArray<FString>& RequestedTests,
                                               const TArray<FString>& ResolvedTests,
                                               const TArray<FString>& MissingTests,
                                               bool bHasErrors,
                                               const TArray<FTestOutcome>& Outcomes)
    {
        TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
        Result->SetBoolField(TEXT("has_errors"), bHasErrors);
        Result->SetArrayField(TEXT("requestedTests"), PinWrightRunTests::MakeStringJsonArray(RequestedTests));
        Result->SetArrayField(TEXT("resolvedTests"), PinWrightRunTests::MakeStringJsonArray(ResolvedTests));
        Result->SetArrayField(TEXT("missingTests"), PinWrightRunTests::MakeStringJsonArray(MissingTests));

        int32 Succeeded = 0;
        int32 Failed = 0;
        int32 Skipped = 0;
        int32 NotRun = 0;
        TArray<TSharedPtr<FJsonValue>> TestResults;
        for (const FTestOutcome& Outcome : Outcomes)
        {
            TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
            Entry->SetStringField(TEXT("name"), Outcome.Name);
            Entry->SetStringField(TEXT("state"), Outcome.State);
            if (Outcome.State == TEXT("success")) { ++Succeeded; }
            else if (Outcome.State == TEXT("fail"))
            {
                // Failed tests past the cap carry no errors key; failedErrorsTruncated says so.
                if (Failed++ < MaxFailedTestsWithErrors)
                {
                    TArray<FString> FirstErrors(Outcome.Errors.GetData(),
                        FMath::Min(Outcome.Errors.Num(), MaxErrorsPerFailedTest));
                    Entry->SetArrayField(TEXT("errors"), MakeStringJsonArray(FirstErrors));
                    Entry->SetBoolField(TEXT("errorsTruncated"),
                        Outcome.Errors.Num() > MaxErrorsPerFailedTest);
                }
            }
            else if (Outcome.State == TEXT("skipped")) { ++Skipped; }
            else { ++NotRun; }
            TestResults.Add(MakeShared<FJsonValueObject>(Entry));
        }
        Result->SetNumberField(TEXT("succeeded"), Succeeded);
        Result->SetNumberField(TEXT("failed"), Failed);
        Result->SetNumberField(TEXT("skipped"), Skipped);
        Result->SetNumberField(TEXT("notRun"), NotRun);
        Result->SetArrayField(TEXT("testResults"), TestResults);
        Result->SetBoolField(TEXT("failedErrorsTruncated"), Failed > MaxFailedTestsWithErrors);
        Result->SetStringField(TEXT("logPath"),
            FPaths::ConvertRelativePathToFull(FPlatformOutputDevices::GetAbsoluteLogFilename()));
        return Result;
    }
}
