// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once


#include "Animation/AnimBlueprint.h"
#include "Animation/AnimInstance.h"
#include "Engine/SkeletalMesh.h"
#include "Factories/AnimBlueprintFactory.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Tests/IrCore/IrTestFixture.h"
#include "Tests/TestUtils.h"

namespace AGIRTestFixtures
{
// MoverExamples ABP_Manny: two state machines over cached poses, TargetSkeleton SK_Mannequin.
// Callers gate with PINWRIGHT_SKIP_IF_MANNEQUIN_MISSING(PwMannequinFixture::AnimBPPath).
inline UAnimBlueprint* LoadMannequinAnimBP()
{
    return LoadObject<UAnimBlueprint>(nullptr, PwMannequinFixture::AnimBPPath);
}

inline UAnimBlueprint* CreateFreshAnimBlueprint(const FString& PackagePath, USkeleton* Skeleton)
{
    UAnimBlueprint* NewBP = IrTest::CreateFactoryAssetAtPath<UAnimBlueprint, UAnimBlueprintFactory>(
        PackagePath,
        [Skeleton](UAnimBlueprintFactory& Factory)
        {
            Factory.TargetSkeleton = Skeleton;
            Factory.ParentClass = UAnimInstance::StaticClass();
        });
    if (!NewBP)
    {
        return nullptr;
    }

    FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(NewBP);
    return NewBP;
}
} // namespace AGIRTestFixtures
