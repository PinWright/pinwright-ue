// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

// Reflected fixture exposing a TOptional<T> UPROPERTY (FOptionalProperty) for the two
// OptInt tests in TestAssetDumpNumericAndSmartPointerProperties.cpp.
#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "TestAssetDumpOptionalFixture.generated.h"

UCLASS()
class UTestAssetDumpOptionalFixture : public UObject
{
    GENERATED_BODY()

public:
    UPROPERTY()
    TOptional<int32> OptInt;
};
