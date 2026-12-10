// Copyright (c) 2026 Alexander Penkin. MIT License.

// The pure half of performance.run_benchmark: the metric table, the per-series summary and the
// budget check. Header-only so the editor module's tests reach it without an export.
//
// A budget names a result block and a statistic, `{gpuTimeMs: {p95: 33.3}}`, and passes when the
// measured value is at most the limit. It mirrors the result shape on purpose: one spelling for
// both, so a caller copies a block name from a result into a budget.
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Compat/JsonKeyCompat.h"

namespace PinWrightBenchmark
{

// Indices into Metrics(), same order.
enum EMetric : int32 { Frame, Gpu, Game, Render, Rhi, DrawCalls, Primitives, Memory, Count };

// `metrics` selector -> result block. `frame` is always measured: the window runs on frame time.
struct FMetricDef
{
    const TCHAR* Name;
    const TCHAR* Block;
};

inline TConstArrayView<FMetricDef> Metrics()
{
    static const FMetricDef Defs[] = {
        { TEXT("frame"), TEXT("frameTimeMs") },
        { TEXT("gpu"), TEXT("gpuTimeMs") },
        { TEXT("game"), TEXT("gameThreadMs") },
        { TEXT("render"), TEXT("renderThreadMs") },
        { TEXT("rhi"), TEXT("rhiThreadMs") },
        { TEXT("drawcalls"), TEXT("drawCalls") },
        { TEXT("primitives"), TEXT("primitives") },
        { TEXT("memory"), TEXT("memoryMB") },
    };
    return Defs;
}

inline int32 FindMetricByName(const FString& Name)
{
    for (int32 Index = 0; Index < Metrics().Num(); ++Index)
    {
        if (Name.Equals(Metrics()[Index].Name, ESearchCase::IgnoreCase))
        {
            return Index;
        }
    }
    return INDEX_NONE;
}

inline int32 FindMetricByBlock(const FString& Block)
{
    for (int32 Index = 0; Index < Metrics().Num(); ++Index)
    {
        if (Block == Metrics()[Index].Block)
        {
            return Index;
        }
    }
    return INDEX_NONE;
}

inline TConstArrayView<const TCHAR*> StatNames()
{
    static const TCHAR* const Names[] = {
        TEXT("min"), TEXT("p50"), TEXT("p95"), TEXT("p99"), TEXT("max"), TEXT("mean") };
    return Names;
}

// {min, p50, p95, p99, max, mean} of one series, or null when it is empty (the caller OMITS the
// block rather than publishing zeros). Nearest-rank percentiles (index = ceil(F * N) - 1, clamped),
// no interpolation: every published percentile is a sample that was actually observed.
inline TSharedPtr<FJsonObject> Summarize(TArray<double> Samples)
{
    if (Samples.Num() == 0)
    {
        return nullptr;
    }
    Samples.Sort();
    double Total = 0.0;
    for (const double Sample : Samples)
    {
        Total += Sample;
    }
    auto Percentile = [&Samples](double Fraction)
    {
        const int32 Index = FMath::Clamp(
            (int32)FMath::CeilToDouble(Fraction * (double)Samples.Num()) - 1, 0, Samples.Num() - 1);
        return Samples[Index];
    };
    TSharedPtr<FJsonObject> Block = MakeShared<FJsonObject>();
    Block->SetNumberField(TEXT("min"), Samples[0]);
    Block->SetNumberField(TEXT("p50"), Percentile(0.50));
    Block->SetNumberField(TEXT("p95"), Percentile(0.95));
    Block->SetNumberField(TEXT("p99"), Percentile(0.99));
    Block->SetNumberField(TEXT("max"), Samples.Last());
    Block->SetNumberField(TEXT("mean"), Total / (double)Samples.Num());
    return Block;
}

// Empty when Budget is well formed for the selected metrics, else why not. Checked before the
// window opens, so a typo is refused up front instead of failing the run at the end.
inline FString ValidateBudget(const FJsonObject& Budget, const TArray<bool>& Selected)
{
    for (const auto& BlockPair : Budget.Values)
    {
        const FString BlockName = EARGCompat::JsonKeyToString(BlockPair.Key);
        const int32 Metric = FindMetricByBlock(BlockName);
        if (Metric == INDEX_NONE)
        {
            TArray<FString> Blocks;
            for (const FMetricDef& Def : Metrics())
            {
                Blocks.Add(Def.Block);
            }
            return FString::Printf(TEXT("budget.%s is not a result block; use one of %s"),
                *BlockName, *FString::Join(Blocks, TEXT(", ")));
        }
        if (!Selected.IsValidIndex(Metric) || !Selected[Metric])
        {
            return FString::Printf(TEXT("budget.%s needs metric '%s', which metrics[] does not select"),
                *BlockName, Metrics()[Metric].Name);
        }
        const TSharedPtr<FJsonObject>* Limits = nullptr;
        if (!BlockPair.Value.IsValid() || !BlockPair.Value->TryGetObject(Limits) || !Limits->IsValid()
            || (*Limits)->Values.Num() == 0)
        {
            return FString::Printf(TEXT("budget.%s must be a non-empty object of {stat: limit}"),
                *BlockName);
        }
        for (const auto& LimitPair : (*Limits)->Values)
        {
            const FString StatName = EARGCompat::JsonKeyToString(LimitPair.Key);
            bool bKnown = false;
            for (const TCHAR* Stat : StatNames())
            {
                bKnown |= StatName == Stat;
            }
            double Limit = 0.0;
            if (!bKnown || !LimitPair.Value.IsValid() || !LimitPair.Value->TryGetNumber(Limit))
            {
                return FString::Printf(TEXT("budget.%s.%s must be one of min, p50, p95, p99, max, mean with a number limit"),
                    *BlockName, *StatName);
            }
        }
    }
    return FString();
}

// Every budget entry the result does not meet: {metric, stat, limit, measured} for a value over
// its limit, {metric, stat, limit, reason: "unmeasured"} for a block the run could not measure.
// An unmeasured block FAILS: a budget passed on missing data is the false success this check is for.
inline TArray<TSharedPtr<FJsonValue>> EvaluateBudget(const FJsonObject& Budget, const FJsonObject& Result)
{
    TArray<TSharedPtr<FJsonValue>> Failures;
    for (const auto& BlockPair : Budget.Values)
    {
        const TSharedPtr<FJsonObject>* Limits = nullptr;
        if (!BlockPair.Value.IsValid() || !BlockPair.Value->TryGetObject(Limits))
        {
            continue;
        }
        const FString BlockName = EARGCompat::JsonKeyToString(BlockPair.Key);
        const TSharedPtr<FJsonObject>* Measured = nullptr;
        const bool bMeasured = Result.TryGetObjectField(BlockName, Measured);
        for (const auto& LimitPair : (*Limits)->Values)
        {
            const FString StatName = EARGCompat::JsonKeyToString(LimitPair.Key);
            const double Limit = LimitPair.Value->AsNumber();
            double Value = 0.0;
            const bool bHasValue = bMeasured && (*Measured)->TryGetNumberField(StatName, Value);
            if (bHasValue && Value <= Limit)
            {
                continue;
            }
            TSharedPtr<FJsonObject> Failure = MakeShared<FJsonObject>();
            Failure->SetStringField(TEXT("metric"), BlockName);
            Failure->SetStringField(TEXT("stat"), StatName);
            Failure->SetNumberField(TEXT("limit"), Limit);
            if (bHasValue)
            {
                Failure->SetNumberField(TEXT("measured"), Value);
            }
            else
            {
                Failure->SetStringField(TEXT("reason"), TEXT("unmeasured"));
            }
            Failures.Add(MakeShared<FJsonValueObject>(Failure));
        }
    }
    return Failures;
}

} // namespace PinWrightBenchmark
