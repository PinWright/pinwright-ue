// Copyright (c) 2026 Alexander Penkin. MIT License.

// asset.check_closure over a saved A -> B hard dependency.
//
// Counterfactuals: a walk that ignored dependencies would pass every case; one that matched
// roots as string prefixes would accept "/Game/PinWrightTests/__PW_Gateway" as covering
// "__PW_GatewayTests"; deny-after-allow would report B as clean in the deny case.

#include "Misc/AutomationTest.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/PackageName.h"
#include "Tests/TestUtils.h"
#include "Tests/Assets/AssetRefDirectionFixtures.h"

namespace PinWrightCheckClosureTest
{
    TArray<TSharedPtr<FJsonValue>> Strings(std::initializer_list<FString> Values)
    {
        TArray<TSharedPtr<FJsonValue>> Out;
        for (const FString& Value : Values) { Out.Add(MakeShared<FJsonValueString>(Value)); }
        return Out;
    }

    FTestResponseCapture Check(FAutomationTestBase& Test, const FString& Asset,
        const TArray<TSharedPtr<FJsonValue>>& Allowed, const TArray<TSharedPtr<FJsonValue>>& Deny)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("assetPaths"), Asset);
        Payload->SetArrayField(TEXT("allowedRoots"), Allowed);
        if (Deny.Num() > 0)
        {
            Payload->SetArrayField(TEXT("denyRoots"), Deny);
        }
        FTestResponseCapture Capture;
        Test.TestTrue(TEXT("asset.check_closure is registered"), InvokeHandlerWithCapture(TEXT("asset.check_closure"), Payload, Capture));
        return Capture;
    }

    // The offender row for Package, or null.
    TSharedPtr<FJsonObject> Offender(const FTestResponseCapture& Capture, const FString& Package)
    {
        const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
        if (Capture.Result.IsValid() && Capture.Result->TryGetArrayField(TEXT("offenders"), Rows))
        {
            for (const TSharedPtr<FJsonValue>& Row : *Rows)
            {
                if (Row->AsObject()->GetStringField(TEXT("package")) == Package) { return Row->AsObject(); }
            }
        }
        return nullptr;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetCheckClosureTest,
    "PinWright.asset.check_closure.ReportsOutsideDeniedAndCookCoverage",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAssetCheckClosureTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightCheckClosureTest;
    FString PathA, PathB;
    if (!AssetRefDirectionFixtures::BuildHardDependency(*this, TEXT("Closure"), PathA, PathB))
    {
        return true;
    }
    const FString Folder = FPackageName::GetLongPackagePath(PathA);

    // 1. Both inside the allowed folder: pass, closure holds A and B.
    {
        const FTestResponseCapture Capture = Check(*this, PathA, Strings({Folder, TEXT("/Engine")}), {});
        if (TestTrue(FString::Printf(TEXT("clean check succeeded (%s)"), *Capture.Message), Capture.bSuccess))
        {
            TestTrue(TEXT("clean closure passes"), Capture.Result->GetBoolField(TEXT("pass")));
            TestTrue(TEXT("closure walked A and B"), Capture.Result->GetNumberField(TEXT("packagesInClosure")) >= 2);
            const TArray<TSharedPtr<FJsonValue>>* Roots = nullptr;
            if (TestTrue(TEXT("roots[] present"), Capture.Result->TryGetArrayField(TEXT("roots"), Roots)) && Roots->Num() == 1)
            {
                TestFalse(TEXT("a scratch asset is not cook-rule covered"), (*Roots)[0]->AsObject()->GetBoolField(TEXT("cookRuleCovered")));
            }
        }
    }
    // 2. Only A allowed: B is outside, referenced by A.
    {
        const FTestResponseCapture Capture = Check(*this, PathA, Strings({PathA, TEXT("/Engine")}), {});
        TestTrue(TEXT("outside check succeeded"), Capture.bSuccess);
        const TSharedPtr<FJsonObject> Row = Offender(Capture, PathB);
        if (TestTrue(TEXT("B reported"), Row.IsValid()))
        {
            TestEqual(TEXT("B is outside"), Row->GetStringField(TEXT("reason")), FString(TEXT("outside")));
            const TArray<TSharedPtr<FJsonValue>>& Refs = Row->GetArrayField(TEXT("referencedBy"));
            TestTrue(TEXT("B is referenced by A"), Refs.Num() == 1 && Refs[0]->AsString() == PathA);
        }
        TestFalse(TEXT("outside closure fails"), Capture.Result.IsValid() && Capture.Result->GetBoolField(TEXT("pass")));
    }
    // 3. Deny wins over allow.
    {
        const FTestResponseCapture Capture = Check(*this, PathA, Strings({Folder, TEXT("/Engine")}), Strings({PathB}));
        const TSharedPtr<FJsonObject> Row = Offender(Capture, PathB);
        if (TestTrue(TEXT("denied B reported"), Row.IsValid()))
        {
            TestEqual(TEXT("B is denied"), Row->GetStringField(TEXT("reason")), FString(TEXT("denied")));
            TestEqual(TEXT("deny root named"), Row->GetStringField(TEXT("denyRoot")), PathB);
        }
    }
    // 4. A root is a folder, not a string prefix.
    {
        const FString Prefix = Folder.LeftChop(5);  // ".../__PW_GatewayTests" -> ".../__PW_Gateway"
        const FTestResponseCapture Capture = Check(*this, PathA, Strings({Prefix, TEXT("/Engine")}), {});
        TestTrue(TEXT("a string-prefix root does not cover A"), Offender(Capture, PathA).IsValid());
    }
    // 5. Refusals.
    {
        const FTestResponseCapture BadRoot = Check(*this, PathA, Strings({TEXT("Game/NoSlash")}), {});
        TestEqual(TEXT("a root without a leading slash is INVALID_ARGUMENT"), BadRoot.ErrorCode, FString(TEXT("INVALID_ARGUMENT")));
        const FTestResponseCapture Missing = Check(*this, TEXT("/Game/PinWrightTests/__PW_GatewayTests/NoSuchAsset_PW"), Strings({Folder}), {});
        TestEqual(TEXT("an unknown asset is ASSET_NOT_FOUND"), Missing.ErrorCode, FString(TEXT("ASSET_NOT_FOUND")));
    }

    CleanupTestAsset(PathA);
    CleanupTestAsset(PathB);
    return true;
}
