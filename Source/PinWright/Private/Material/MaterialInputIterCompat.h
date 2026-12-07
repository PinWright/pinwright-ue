// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

// ForEachExpressionInput: lambda wrapper over FExpressionInputIterator with early break.
//
// Usage:
//   ForEachExpressionInput(Expr, [&](FExpressionInput* Input, int32 Index) -> bool
//   {
//       // ... process Input / Index ...
//       return false; // continue; return true to break early
//   });
//
// The lambda must return bool: false == continue, true == break early.

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "MaterialExpressionIO.h"

template <typename Fn>
void ForEachExpressionInput(UMaterialExpression* Expression, Fn Func)
{
    if (!Expression)
    {
        return;
    }

    for (FExpressionInputIterator It{ Expression }; It; ++It)
    {
        if (Func(It.Input, It.Index))
        {
            break;
        }
    }
}
