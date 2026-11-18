// Copyright (c) 2026 Alexander Penkin. MIT License.

// widget.remove_animation_binding, widget.remove_widget and a widget.import_xml replace that drops
// a widget must remove EVERY animation binding of that widget: the AnimationBindings entries
// (including a stale one with no possessable), the MovieScene possessables (including one with no
// AnimationBindings entry), and every MovieScene folder reference to them, nested folders
// included. A folder reference left behind makes the engine warn on every load until the asset is
// re-saved. The removal is one undoable transaction.

#include "Misc/AutomationTest.h"
#include "Tests/TestUtils.h"
#include "Tests/Widget/WidgetTestFixtures.h"

#include "Animation/WidgetAnimation.h"
#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetBlueprintGeneratedClass.h"
#include "Blueprint/WidgetTree.h"
#include "Components/CanvasPanel.h"
#include "Components/TextBlock.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "MovieScene.h"
#include "MovieSceneBinding.h"
#include "MovieSceneFolder.h"
#include "UObject/Package.h"
#include "WidgetBlueprint.h"

namespace TestWidgetAnimationBindingRemovalHelpers
{
    const TCHAR* const AnimName = TEXT("Fade");

    struct FFixture
    {
        FString WidgetPath;
        UWidgetBlueprint* WBP = nullptr;
        UWidgetAnimation* Animation = nullptr;
        UMovieSceneFolder* IntroFolder = nullptr;
        UMovieSceneFolder* NestedFolder = nullptr;
        FGuid TargetLive;
        FGuid TargetStaleEntry;
        FGuid TargetOrphanPossessable;
        FGuid Other;
    };

    void AddEntry(UWidgetAnimation* Animation, const FGuid& Guid, const TCHAR* WidgetName)
    {
        FWidgetAnimationBinding Binding;
        Binding.AnimationGuid = Guid;
        Binding.WidgetName = FName(WidgetName);
        Animation->AnimationBindings.Add(Binding);
    }

    UMovieSceneFolder* AddFolder(UMovieScene* MovieScene, UMovieSceneFolder* Parent)
    {
        UMovieSceneFolder* Folder = NewObject<UMovieSceneFolder>(MovieScene, NAME_None, RF_Transactional);
        if (Parent)
        {
            Parent->AddChildFolder(Folder);
        }
        else
        {
            MovieScene->AddRootFolder(Folder);
        }
        return Folder;
    }

    // RootCanvas { Group { Target }, Other }. Animation "Fade" binds Target three ways - a live
    // binding, a stale AnimationBindings entry with no possessable (listed first, as in the
    // duplicated-asset report), and a possessable with no entry - plus one live binding to Other.
    // Folders: Intro { TargetLive, Other }, Outro { Nested { TargetOrphanPossessable } }.
    bool BuildFixture(FAutomationTestBase& Test, const TCHAR* Prefix, FFixture& Out)
    {
        // A real (CreateBlueprint) widget blueprint, not the uncompiled transient stub: undo runs
        // FBlueprintUndoRedoHandler::PostUndo, which dereferences GeneratedClass, and the handlers'
        // structural recompile must see the same GUID invariants a real asset does.
        Out.WidgetPath = WidgetTestFixtures::MakeWidgetAssetPath(Prefix);
        UPackage* Package = CreatePackage(*Out.WidgetPath);
        if (!Test.TestNotNull(TEXT("package created"), Package))
        {
            return false;
        }
        Package->SetFlags(RF_Transient);
        Out.WBP = Cast<UWidgetBlueprint>(FKismetEditorUtilities::CreateBlueprint(
            UUserWidget::StaticClass(), Package,
            FName(*FPackageName::GetLongPackageAssetName(Out.WidgetPath)),
            BPTYPE_Normal, UWidgetBlueprint::StaticClass(), UWidgetBlueprintGeneratedClass::StaticClass()));
        if (!Test.TestNotNull(TEXT("widget blueprint created"), Out.WBP) || !Out.WBP->WidgetTree
            || !Test.TestNotNull(TEXT("widget blueprint has a generated class"), Out.WBP->GeneratedClass.Get()))
        {
            return false;
        }

        UCanvasPanel* Root = WidgetTestFixtures::AddCanvasRoot(Out.WBP);
        UCanvasPanel* Group = Out.WBP->WidgetTree->ConstructWidget<UCanvasPanel>(
            UCanvasPanel::StaticClass(), FName(TEXT("Group")));
        if (!Test.TestNotNull(TEXT("root allocated"), Root) || !Test.TestNotNull(TEXT("group allocated"), Group))
        {
            return false;
        }
        Root->AddChild(Group);
        WidgetTestFixtures::RegisterWidgetVariable(Out.WBP, Group->GetFName());
        if (!Test.TestNotNull(TEXT("target allocated"), WidgetTestFixtures::AddTextBlockToPanel(Out.WBP, Group, TEXT("Target")))
            || !Test.TestNotNull(TEXT("other allocated"), WidgetTestFixtures::AddTextBlockToPanel(Out.WBP, Root, TEXT("Other"))))
        {
            return false;
        }

        Out.Animation = NewObject<UWidgetAnimation>(Out.WBP, FName(AnimName), RF_Transactional);
        Out.Animation->MovieScene = NewObject<UMovieScene>(Out.Animation, FName(AnimName), RF_Transactional);
        UMovieScene* MovieScene = Out.Animation->MovieScene;
        MovieScene->SetDisplayRate(FFrameRate(30, 1));
        MovieScene->SetPlaybackRange(TRange<FFrameNumber>(FFrameNumber(0), FFrameNumber(30)));
        Out.WBP->Animations.Add(Out.Animation);
        WidgetTestFixtures::RegisterWidgetVariable(Out.WBP, FName(AnimName));

        Out.TargetStaleEntry = FGuid::NewGuid();
        Out.TargetLive = MovieScene->AddPossessable(TEXT("Target"), UTextBlock::StaticClass());
        Out.TargetOrphanPossessable = MovieScene->AddPossessable(TEXT("Target"), UTextBlock::StaticClass());
        Out.Other = MovieScene->AddPossessable(TEXT("Other"), UTextBlock::StaticClass());
        AddEntry(Out.Animation, Out.TargetStaleEntry, TEXT("Target"));
        AddEntry(Out.Animation, Out.TargetLive, TEXT("Target"));
        AddEntry(Out.Animation, Out.Other, TEXT("Other"));

        Out.IntroFolder = AddFolder(MovieScene, nullptr);
        Out.IntroFolder->AddChildObjectBinding(Out.TargetLive);
        Out.IntroFolder->AddChildObjectBinding(Out.Other);
        UMovieSceneFolder* Outro = AddFolder(MovieScene, nullptr);
        Out.NestedFolder = AddFolder(MovieScene, Outro);
        Out.NestedFolder->AddChildObjectBinding(Out.TargetOrphanPossessable);

        return Test.TestEqual(TEXT("fixture has three MovieScene bindings"),
            static_cast<const UMovieScene*>(MovieScene)->GetBindings().Num(), 3);
    }

    bool AnyFolderReferences(UMovieSceneFolder* Folder, const FGuid& Guid)
    {
        if (!Folder)
        {
            return false;
        }
        if (Folder->GetChildObjectBindings().Contains(Guid))
        {
            return true;
        }
        for (UMovieSceneFolder* Child : Folder->GetChildFolders())
        {
            if (AnyFolderReferences(Child, Guid))
            {
                return true;
            }
        }
        return false;
    }

    bool AnyFolderReferences(UMovieScene* MovieScene, const FGuid& Guid)
    {
        for (UMovieSceneFolder* Folder : MovieScene->GetRootFolders())
        {
            if (AnyFolderReferences(Folder, Guid))
            {
                return true;
            }
        }
        return false;
    }

    // Everything Target owned is gone; Other's binding and folder reference are untouched.
    void TestOnlyOtherRemains(FAutomationTestBase& Test, const FFixture& Fixture)
    {
        UMovieScene* MovieScene = Fixture.Animation->GetMovieScene();
        Test.TestEqual(TEXT("one MovieScene binding remains"),
            static_cast<const UMovieScene*>(MovieScene)->GetBindings().Num(), 1);
        Test.TestEqual(TEXT("one possessable remains"), MovieScene->GetPossessableCount(), 1);
        Test.TestNotNull(TEXT("Other's possessable remains"), MovieScene->FindPossessable(Fixture.Other));
        Test.TestEqual(TEXT("one AnimationBindings entry remains"), Fixture.Animation->AnimationBindings.Num(), 1);
        Test.TestTrue(TEXT("the remaining entry is Other's"),
            Fixture.Animation->AnimationBindings.Num() == 1
                && Fixture.Animation->AnimationBindings[0].AnimationGuid == Fixture.Other);
        for (const FGuid& Guid : {Fixture.TargetLive, Fixture.TargetStaleEntry, Fixture.TargetOrphanPossessable})
        {
            Test.TestFalse(*FString::Printf(TEXT("no folder references removed binding %s"), *Guid.ToString()),
                AnyFolderReferences(MovieScene, Guid));
        }
        Test.TestTrue(TEXT("Intro folder still references Other"),
            Fixture.IntroFolder->GetChildObjectBindings().Contains(Fixture.Other));
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWidgetRemoveAnimationBindingEveryBindingTest,
    "PinWright.widget.remove_animation_binding.RemovesEveryWidgetBindingAndFolderRef",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FWidgetRemoveAnimationBindingEveryBindingTest::RunTest(const FString& Parameters)
{
    using namespace TestWidgetAnimationBindingRemovalHelpers;
    FFixture Fixture;
    ON_SCOPE_EXIT
    {
        if (Fixture.WBP)
        {
            Fixture.WBP->GetOutermost()->SetDirtyFlag(false);
        }
        if (!Fixture.WidgetPath.IsEmpty())
        {
            CleanupTestAsset(Fixture.WidgetPath);
        }
    };
    if (!BuildFixture(*this, TEXT("WBP_RemoveAnimBinding"), Fixture))
    {
        return false;
    }

    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("widgetPath"), Fixture.WidgetPath);
    Payload->SetStringField(TEXT("animationName"), AnimName);
    Payload->SetStringField(TEXT("widgetName"), TEXT("Target"));

    FTestResponseCapture Capture;
    TestTrue(TEXT("widget.remove_animation_binding handler found"),
        InvokeHandlerWithCapture(TEXT("widget.remove_animation_binding"), Payload, Capture));
    TestTrue(TEXT("removal succeeds"), Capture.bSuccess);
    if (!Capture.Result.IsValid())
    {
        return false;
    }

    const TArray<TSharedPtr<FJsonValue>>* RemovedGuids = nullptr;
    TestTrue(TEXT("removedBindingGuids returned"), Capture.Result->TryGetArrayField(TEXT("removedBindingGuids"), RemovedGuids));
    TestEqual(TEXT("all three Target bindings reported removed"), RemovedGuids ? RemovedGuids->Num() : 0, 3);
    TestEqual(TEXT("remainingForWidget is zero"), Capture.Result->GetIntegerField(TEXT("remainingForWidget")), 0);
    TestEqual(TEXT("remainingBindings counts MovieScene bindings (what get_animation_info lists)"),
        Capture.Result->GetIntegerField(TEXT("remainingBindings")),
        static_cast<const UMovieScene*>(Fixture.Animation->GetMovieScene())->GetBindings().Num());
    TestEqual(TEXT("both folder references dropped"), Capture.Result->GetIntegerField(TEXT("removedFolderReferences")), 2);
    TestOnlyOtherRemains(*this, Fixture);

    // The animation, MovieScene and folders were all Modify()'d inside the transaction.
    TestTrue(TEXT("undo succeeds"), GEditor && GEditor->UndoTransaction(/*bCanRedo=*/false));
    UMovieScene* MovieScene = Fixture.Animation->GetMovieScene();
    TestEqual(TEXT("undo restores the AnimationBindings entries"), Fixture.Animation->AnimationBindings.Num(), 3);
    TestEqual(TEXT("undo restores the possessables"), MovieScene->GetPossessableCount(), 3);
    TestTrue(TEXT("undo restores the Intro folder reference"),
        Fixture.IntroFolder->GetChildObjectBindings().Contains(Fixture.TargetLive));
    TestTrue(TEXT("undo restores the nested folder reference"),
        Fixture.NestedFolder->GetChildObjectBindings().Contains(Fixture.TargetOrphanPossessable));

    // An unknown GUID is refused rather than reported as removed.
    TSharedPtr<FJsonObject> UnknownPayload = MakeShared<FJsonObject>();
    UnknownPayload->SetStringField(TEXT("widgetPath"), Fixture.WidgetPath);
    UnknownPayload->SetStringField(TEXT("animationName"), AnimName);
    UnknownPayload->SetStringField(TEXT("bindingGuid"), FGuid::NewGuid().ToString());
    InvokeHandlerWithCapture(TEXT("widget.remove_animation_binding"), UnknownPayload, Capture);
    TestFalse(TEXT("unknown bindingGuid is refused"), Capture.bSuccess);
    TestEqual(TEXT("unknown bindingGuid error code"), Capture.ErrorCode, FString(TEXT("BINDING_NOT_FOUND")));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWidgetRemoveWidgetCascadeAnimationBindingsTest,
    "PinWright.widget.remove_widget.CascadeAnimationBindings",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FWidgetRemoveWidgetCascadeAnimationBindingsTest::RunTest(const FString& Parameters)
{
    using namespace TestWidgetAnimationBindingRemovalHelpers;
    FFixture Fixture;
    ON_SCOPE_EXIT
    {
        if (Fixture.WBP)
        {
            Fixture.WBP->GetOutermost()->SetDirtyFlag(false);
        }
        if (!Fixture.WidgetPath.IsEmpty())
        {
            CleanupTestAsset(Fixture.WidgetPath);
        }
    };
    if (!BuildFixture(*this, TEXT("WBP_RemoveWidgetAnimBinding"), Fixture))
    {
        return false;
    }

    // Removing Group removes its descendant Target, so Target's bindings must go too.
    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("widgetPath"), Fixture.WidgetPath);
    Payload->SetStringField(TEXT("widgetName"), TEXT("Group"));

    FTestResponseCapture Capture;
    TestTrue(TEXT("widget.remove_widget handler found"),
        InvokeHandlerWithCapture(TEXT("widget.remove_widget"), Payload, Capture));
    TestTrue(TEXT("removal succeeds"), Capture.bSuccess);
    if (!Capture.Result.IsValid())
    {
        return false;
    }

    TestEqual(TEXT("cascadedAnimationBindingsRemoved counts the descendant's three bindings"),
        Capture.Result->GetIntegerField(TEXT("cascadedAnimationBindingsRemoved")), 3);
    TestOnlyOtherRemains(*this, Fixture);
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWidgetImportXmlReplaceCascadeAnimationBindingsTest,
    "PinWright.widget.import_xml.ReplaceCascadesAnimationBindings",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FWidgetImportXmlReplaceCascadeAnimationBindingsTest::RunTest(const FString& Parameters)
{
    using namespace TestWidgetAnimationBindingRemovalHelpers;
    FFixture Fixture;
    ON_SCOPE_EXIT
    {
        if (Fixture.WBP)
        {
            Fixture.WBP->GetOutermost()->SetDirtyFlag(false);
        }
        if (!Fixture.WidgetPath.IsEmpty())
        {
            CleanupTestAsset(Fixture.WidgetPath);
        }
    };
    if (!BuildFixture(*this, TEXT("WBP_ImportXmlAnimBinding"), Fixture))
    {
        return false;
    }

    auto ReplaceGroup = [&](const TCHAR* Xml, FTestResponseCapture& Capture)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("widgetPath"), Fixture.WidgetPath);
        Payload->SetStringField(TEXT("mode"), TEXT("replace"));
        Payload->SetStringField(TEXT("targetName"), TEXT("Group"));
        Payload->SetStringField(TEXT("xml"), Xml);
        InvokeHandlerWithCapture(TEXT("widget.import_xml"), Payload, Capture);
        return Capture.bSuccess && Capture.Result.IsValid();
    };

    // Re-creating Target under the same name keeps its bindings: UMG resolves them by name.
    FTestResponseCapture Capture;
    if (!TestTrue(TEXT("same-name replace succeeds"),
        ReplaceGroup(TEXT("<CanvasPanel name=\"Group\"><TextBlock name=\"Target\" /></CanvasPanel>"), Capture)))
    {
        AddError(Capture.ErrorCode + TEXT(": ") + Capture.Message);
        return false;
    }
    TestEqual(TEXT("same-name replace removes no animation binding"),
        Capture.Result->GetIntegerField(TEXT("cascadedAnimationBindingsRemoved")), 0);
    TestEqual(TEXT("all three MovieScene bindings survive"),
        static_cast<const UMovieScene*>(Fixture.Animation->GetMovieScene())->GetBindings().Num(), 3);
    TestEqual(TEXT("both AnimationBindings entries for Target survive"), Fixture.Animation->AnimationBindings.Num(), 3);

    // Markup that drops Target removes all of its bindings and folder references.
    if (!TestTrue(TEXT("renaming replace succeeds"),
        ReplaceGroup(TEXT("<CanvasPanel name=\"Group\"><TextBlock name=\"Renamed\" /></CanvasPanel>"), Capture)))
    {
        AddError(Capture.ErrorCode + TEXT(": ") + Capture.Message);
        return false;
    }
    TestEqual(TEXT("cascadedAnimationBindingsRemoved counts the dropped widget's three bindings"),
        Capture.Result->GetIntegerField(TEXT("cascadedAnimationBindingsRemoved")), 3);
    TestOnlyOtherRemains(*this, Fixture);
    // The compiler walks every widget outered to the WidgetTree (ForEachSourceWidget); a dropped
    // widget left there has no variable GUID and trips "Widget [Target] was added but did not get a GUID".
    TestNull(TEXT("the dropped widget is no longer outered to the WidgetTree"),
        StaticFindObjectFast(UWidget::StaticClass(), Fixture.WBP->WidgetTree, FName(TEXT("Target"))));
    return true;
}
