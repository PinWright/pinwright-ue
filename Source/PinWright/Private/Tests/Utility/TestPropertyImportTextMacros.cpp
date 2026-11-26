// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Misc/AutomationTest.h"
#include "Utils/PropertyImport.h"

#include "Components/TextBlock.h"
#include "Dom/JsonValue.h"
#include "Internationalization/Text.h"
#include "UObject/Package.h"
#include "UObject/TextProperty.h"
#include "UObject/UObjectGlobals.h"

// An FText that already has a namespace/key keeps that identity when set from an
// identity-less value, but must store the parsed payload of a text macro, not its syntax
// (LOCTEXT("k", "x") -> "x"). INVTEXT opts out of localization: it is stored
// culture-invariant whatever was there before. Drives ApplyJsonValueToProperty, the path
// property.set and widget.set share.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPropertyImportTextMacrosOnKeyedTextTest,
    "PinWright.utils.property_import.TextMacrosOnKeyedText",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPropertyImportTextMacrosOnKeyedTextTest::RunTest(const FString& Parameters)
{
    UTextBlock* Host = NewObject<UTextBlock>(GetTransientPackage());
    FTextProperty* TextProp = Host ? CastField<FTextProperty>(Host->GetClass()->FindPropertyByName(TEXT("Text"))) : nullptr;
    TestNotNull(TEXT("UTextBlock::Text property found"), TextProp);
    if (!TextProp)
    {
        return false;
    }

    const FString ExistingNamespace = TEXT("PwTextMacroNs");
    const FString ExistingKey = TEXT("PwTextMacroKey");
    const FText Keyed = FText::ChangeKey(FTextKey(*ExistingNamespace), FTextKey(*ExistingKey), FText::FromString(TEXT("Old")));

    // Resets the host to Initial, applies Input, and checks the stored source string,
    // identity and invariance.
    auto ApplyAndCheck = [&](const FText& Initial, const FString& Input, const FString& ExpectedSource,
                             const FString& ExpectedNamespace, const FString& ExpectedKey, bool bExpectInvariant)
    {
        TextProp->SetPropertyValue_InContainer(Host, Initial);

        FString Error;
        const bool bApplied = ApplyJsonValueToProperty(Host, TextProp, MakeShared<FJsonValueString>(Input), Error);
        TestTrue(FString::Printf(TEXT("%s applied: %s"), *Input, *Error), bApplied);

        const FText Stored = TextProp->GetPropertyValue_InContainer(Host);
        TestEqual(FString::Printf(TEXT("%s stores its source string"), *Input), Stored.ToString(), ExpectedSource);
        TestEqual(FString::Printf(TEXT("%s namespace"), *Input),
                  FTextInspector::GetNamespace(Stored).Get(FString()), ExpectedNamespace);
        TestEqual(FString::Printf(TEXT("%s key"), *Input),
                  FTextInspector::GetKey(Stored).Get(FString()), ExpectedKey);
        TestEqual(FString::Printf(TEXT("%s culture-invariant"), *Input), Stored.IsCultureInvariant(), bExpectInvariant);
        return Stored;
    };

    ApplyAndCheck(Keyed, TEXT("LOCTEXT(\"NoNsKey\", \"Loc Source\")"), TEXT("Loc Source"), ExistingNamespace, ExistingKey, false);
    ApplyAndCheck(Keyed, TEXT("Plain Value"), TEXT("Plain Value"), ExistingNamespace, ExistingKey, false);
    const FText Localized = ApplyAndCheck(Keyed,
        TEXT("NSLOCTEXT(\"PwNewNs\", \"PwNewKey\", \"New Source\")"), TEXT("New Source"), TEXT("PwNewNs"), TEXT("PwNewKey"), false);

    // Readback equality: the exported value re-applies to the same text and identity.
    FString Exported;
    TextProp->ExportTextItem_Direct(Exported, &Localized, nullptr, nullptr, PPF_None);
    ApplyAndCheck(Keyed, Exported, TEXT("New Source"), TEXT("PwNewNs"), TEXT("PwNewKey"), false);

    // INVTEXT replaces an existing identity and is accepted where nothing has one.
    const FText InvOverKeyed = ApplyAndCheck(Keyed, TEXT("INVTEXT(\"Fierce Mole\")"), TEXT("Fierce Mole"), FString(), FString(), true);
    ApplyAndCheck(FText::GetEmpty(), TEXT("INVTEXT(\"Fierce Mole\")"), TEXT("Fierce Mole"), FString(), FString(), true);

    FString InvExported;
    TextProp->ExportTextItem_Direct(InvExported, &InvOverKeyed, nullptr, nullptr, PPF_None);
    TestEqual(TEXT("Invariant text exports as INVTEXT"), InvExported, FString(TEXT("INVTEXT(\"Fierce Mole\")")));
    ApplyAndCheck(Keyed, InvExported, TEXT("Fierce Mole"), FString(), FString(), true);

    // Values with no identity of their own still need one to inherit.
    for (const TCHAR* Rejected : {TEXT("Plain Value"), TEXT("LOCTEXT(\"NoNsKey\", \"Loc Source\")")})
    {
        TextProp->SetPropertyValue_InContainer(Host, FText::GetEmpty());
        FString Error;
        TestFalse(FString::Printf(TEXT("%s rejected without an existing identity"), Rejected),
            ApplyJsonValueToProperty(Host, TextProp, MakeShared<FJsonValueString>(Rejected), Error));
    }
    return true;
}
