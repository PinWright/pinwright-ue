// Copyright (c) 2026 Alexander Penkin. MIT License.

// Copying widgets between Widget Blueprints goes through a file: widget.export_xml filePath writes
// the markup to disk and widget.import_xml filePath reads it back, so a large styled subtree never has
// to be retyped inline (F-no-typed-way-copy-widgets). The import takes xml OR filePath, exactly one,
// and both verbs refuse a filePath outside the project.
#include "Misc/AutomationTest.h"
#include "Tests/TestUtils.h"
#include "WidgetXmlTestHelpers.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Image.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "WidgetBlueprint.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace WidgetXmlFileTransferTestHelpers
{
    FTestResponseCapture Invoke(const TCHAR* Method, const TSharedPtr<FJsonObject>& Payload)
    {
        FTestResponseCapture Capture;
        InvokeHandlerWithCapture(Method, Payload, Capture);
        return Capture;
    }

    // A blueprint whose tree is one VerticalBox root named RootName.
    UWidgetBlueprint* MakeRootedBlueprint(const FString& Path, const TCHAR* RootName, UVerticalBox*& OutRoot)
    {
        UWidgetBlueprint* WBP = WidgetXmlTestHelpers::MakeOnDiskShapedWidgetBlueprint(Path);
        if (!WBP || !WBP->WidgetTree)
        {
            return nullptr;
        }
        OutRoot = WBP->WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), RootName);
        WBP->WidgetTree->RootWidget = OutRoot;
        return WBP;
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWidgetXmlFileCopyAcrossBlueprintsTest,
    "PinWright.widget.import_xml.FileCopyAcrossBlueprints",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FWidgetXmlFileCopyAcrossBlueprintsTest::RunTest(const FString& Parameters)
{
    using namespace WidgetXmlFileTransferTestHelpers;
    const FString SourcePath = WidgetXmlTestHelpers::MakeXmlTestAssetPath(TEXT("WBP_XmlFileSrc"));
    const FString TargetPath = WidgetXmlTestHelpers::MakeXmlTestAssetPath(TEXT("WBP_XmlFileTgt"));
    const FString RelFile = FString::Printf(TEXT("Saved/PinWright/Tests/WidgetXmlFile_%s.xml"),
        *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    const FString AbsFile = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / RelFile);
    ON_SCOPE_EXIT
    {
        IFileManager::Get().Delete(*AbsFile, /*RequireExists=*/false, /*EvenReadOnly=*/true);
    };

    // Source: SrcRoot > Field(VerticalBox) > {FieldBG(Image), FieldHint(TextBlock)}, styled.
    UVerticalBox* SrcRoot = nullptr;
    UWidgetBlueprint* SourceBP = MakeRootedBlueprint(SourcePath, TEXT("SrcRoot"), SrcRoot);
    if (!TestNotNull(TEXT("source blueprint allocated"), SourceBP))
    {
        return false;
    }
    UVerticalBox* Field = SourceBP->WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("Field"));
    UImage* SrcImage = SourceBP->WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("FieldBG"));
    UTextBlock* SrcText = SourceBP->WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("FieldHint"));
    SrcRoot->AddChild(Field);
    Field->AddChild(SrcImage);
    Field->AddChild(SrcText);
    SrcImage->SetColorAndOpacity(FLinearColor(0.2f, 0.4f, 0.6f, 0.8f));
    SrcText->SetText(FText::FromString(TEXT("Enter code")));
    FSlateFontInfo SrcFont = SrcText->GetFont();
    SrcFont.Size = 29;
    SrcText->SetFont(SrcFont);

    // Export the Field subtree to disk.
    TSharedPtr<FJsonObject> ExportPayload = MakeShared<FJsonObject>();
    ExportPayload->SetStringField(TEXT("widgetPath"), SourcePath);
    ExportPayload->SetStringField(TEXT("widgetName"), TEXT("Field"));
    ExportPayload->SetStringField(TEXT("filePath"), RelFile);
    FTestResponseCapture Export = Invoke(TEXT("widget.export_xml"), ExportPayload);
    if (!TestTrue(FString::Printf(TEXT("export to file succeeds (%s: %s)"), *Export.ErrorCode, *Export.Message),
            Export.bSuccess && Export.Result.IsValid()))
    {
        return false;
    }
    TestEqual(TEXT("export reports the absolute file path"), Export.Result->GetStringField(TEXT("path")), AbsFile);
    TestFalse(TEXT("export to file does not also inline the markup"), Export.Result->HasField(TEXT("xml")));
    FString OnDisk;
    TestTrue(TEXT("file written"), FFileHelper::LoadFileToString(OnDisk, *AbsFile));
    TestTrue(FString::Printf(TEXT("file holds the Field subtree: %s"), *OnDisk.Left(200)),
        OnDisk.Contains(TEXT("FieldBG")) && OnDisk.Contains(TEXT("FieldHint")));

    // The same path again is refused unless overwrite=true.
    FTestResponseCapture Again = Invoke(TEXT("widget.export_xml"), ExportPayload);
    TestEqual(TEXT("re-export to an existing file is refused"), Again.ErrorCode, FString(TEXT("ALREADY_EXISTS")));
    ExportPayload->SetBoolField(TEXT("overwrite"), true);
    FTestResponseCapture Overwrite = Invoke(TEXT("widget.export_xml"), ExportPayload);
    TestTrue(FString::Printf(TEXT("overwrite=true replaces it (%s: %s)"), *Overwrite.ErrorCode, *Overwrite.Message),
        Overwrite.bSuccess && Overwrite.Result.IsValid() && Overwrite.Result->GetBoolField(TEXT("replaced")));

    // Import the file into another blueprint, under its own root.
    UVerticalBox* TgtRoot = nullptr;
    UWidgetBlueprint* TargetBP = MakeRootedBlueprint(TargetPath, TEXT("TgtRoot"), TgtRoot);
    if (!TestNotNull(TEXT("target blueprint allocated"), TargetBP))
    {
        return false;
    }
    TSharedPtr<FJsonObject> ImportPayload = MakeShared<FJsonObject>();
    ImportPayload->SetStringField(TEXT("widgetPath"), TargetPath);
    ImportPayload->SetStringField(TEXT("mode"), TEXT("add"));
    ImportPayload->SetStringField(TEXT("widgetName"), TEXT("TgtRoot"));
    ImportPayload->SetStringField(TEXT("filePath"), RelFile);
    FTestResponseCapture Import = Invoke(TEXT("widget.import_xml"), ImportPayload);
    if (!TestTrue(FString::Printf(TEXT("import from file succeeds (%s: %s)"), *Import.ErrorCode, *Import.Message),
            Import.bSuccess && Import.Result.IsValid()))
    {
        return false;
    }
    TestEqual(TEXT("import reports the file it read"), Import.Result->GetStringField(TEXT("path")), AbsFile);

    UWidget* TgtField = TargetBP->WidgetTree->FindWidget(TEXT("Field"));
    UImage* TgtImage = Cast<UImage>(TargetBP->WidgetTree->FindWidget(TEXT("FieldBG")));
    UTextBlock* TgtText = Cast<UTextBlock>(TargetBP->WidgetTree->FindWidget(TEXT("FieldHint")));
    if (!TestTrue(TEXT("Field subtree built in the target"), TgtField && TgtImage && TgtText))
    {
        return false;
    }
    TestTrue(TEXT("Field placed under the target root"), TgtField->GetParent() == TgtRoot);
    TestTrue(TEXT("children keep their parent"), TgtImage->GetParent() == TgtField && TgtText->GetParent() == TgtField);
    TestTrue(TEXT("Image.ColorAndOpacity copied"),
        TgtImage->GetColorAndOpacity().Equals(SrcImage->GetColorAndOpacity(), 0.001f));
    TestEqual(TEXT("TextBlock.Text copied"), TgtText->GetText().ToString(), FString(TEXT("Enter code")));
    TestEqual(TEXT("TextBlock.Font size copied"), TgtText->GetFont().Size, SrcFont.Size);
    TestTrue(TEXT("source tree untouched"), SrcImage->GetParent() == Field && Field->GetParent() == SrcRoot);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWidgetXmlFileSourceRefusalsTest,
    "PinWright.widget.import_xml.FileSourceRefusals",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FWidgetXmlFileSourceRefusalsTest::RunTest(const FString& Parameters)
{
    using namespace WidgetXmlFileTransferTestHelpers;
    const FString WidgetPath = WidgetXmlTestHelpers::MakeXmlTestAssetPath(TEXT("WBP_XmlFileRefuse"));
    UVerticalBox* Root = nullptr;
    UWidgetBlueprint* WBP = MakeRootedBlueprint(WidgetPath, TEXT("RefuseRoot"), Root);
    if (!TestNotNull(TEXT("blueprint allocated"), WBP))
    {
        return false;
    }
    const FString Markup = TEXT("<VerticalBox name=\"Imported\" />");
    const FString MissingFile = FString::Printf(TEXT("Saved/PinWright/Tests/WidgetXmlMissing_%s.xml"),
        *FGuid::NewGuid().ToString(EGuidFormats::Digits));

    struct FCase { const TCHAR* Label; const TCHAR* Xml; FString FilePath; const TCHAR* Code; };
    const FCase Cases[] = {
        {TEXT("both xml and filePath"), *Markup, MissingFile, TEXT("INVALID_ARGUMENT")},
        {TEXT("neither xml nor filePath"), nullptr, FString(), TEXT("INVALID_ARGUMENT")},
        {TEXT("filePath escaping the project"), nullptr, TEXT("../WidgetXmlOutside.xml"), TEXT("SECURITY_VIOLATION")},
        {TEXT("filePath with a drive letter"), nullptr, TEXT("C:/WidgetXmlOutside.xml"), TEXT("SECURITY_VIOLATION")},
        {TEXT("filePath that does not exist"), nullptr, MissingFile, TEXT("FILE_NOT_FOUND")},
    };
    for (const FCase& Case : Cases)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("widgetPath"), WidgetPath);
        if (Case.Xml)
        {
            Payload->SetStringField(TEXT("xml"), Case.Xml);
        }
        if (!Case.FilePath.IsEmpty())
        {
            Payload->SetStringField(TEXT("filePath"), Case.FilePath);
        }
        FTestResponseCapture Capture = Invoke(TEXT("widget.import_xml"), Payload);
        TestFalse(FString::Printf(TEXT("import with %s is refused"), Case.Label), Capture.bSuccess);
        TestEqual(FString::Printf(TEXT("import with %s: error code (%s)"), Case.Label, *Capture.Message),
            Capture.ErrorCode, FString(Case.Code));
        TestTrue(FString::Printf(TEXT("import with %s leaves the tree alone"), Case.Label),
            WBP->WidgetTree->RootWidget == Root && !WBP->WidgetTree->FindWidget(TEXT("Imported")));
    }

    // export_xml refuses the same out-of-project paths before writing anything.
    for (const TCHAR* Outside : {TEXT("../WidgetXmlOutside.xml"), TEXT("C:/WidgetXmlOutside.xml")})
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("widgetPath"), WidgetPath);
        Payload->SetStringField(TEXT("filePath"), Outside);
        FTestResponseCapture Capture = Invoke(TEXT("widget.export_xml"), Payload);
        TestEqual(FString::Printf(TEXT("export to %s is refused (%s)"), Outside, *Capture.Message),
            Capture.ErrorCode, FString(TEXT("SECURITY_VIOLATION")));
    }
    return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
