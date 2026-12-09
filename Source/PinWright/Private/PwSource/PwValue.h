// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

#include "CoreMinimal.h"

enum class EPwValueType : uint8
{
    None,
    Number,
    Tuple,
    TupleList,
    String,
    Identifier,
    // `[[…], […]]`: a list whose elements are themselves lists. Each entry of Items is a
    // TupleList (or, in principle, a deeper NestedList; the param types decide what is legal).
    NestedList
};

struct FPwValue
{
    EPwValueType Type = EPwValueType::None;
    double Number = 0.0;
    TArray<double> Tuple;
    TArray<TArray<double>> TupleList;
    FString Text;
    // Type == NestedList only. Recursive rather than a third parallel member, so any depth
    // prints and validates from one function (docs/pwmodel-value-system.md, section 1).
    TArray<FPwValue> Items;
    int32 Line = 0;
    int32 Column = 0;
};

struct FPwOp
{
    FString OpName;
    TMap<FString, FPwValue> Params;
    TArray<FPwOp> Children;
    int32 Line = 0;
    int32 Column = 0;
};
