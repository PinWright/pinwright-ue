// Copyright (c) 2026 Alexander Penkin. MIT License.

// landscape.create heightmapPath / layers / scale / rotation, and landscape.edit's sample-count
// contract (HEIGHT_DATA_SIZE_MISMATCH) and heightmapPath region writes.
//
// Counterfactuals:
//  * ImportsHeightmapAndLayers: without the import path the landscape is flat 32768 and has no
//    target layers, so the independent height readback and the weight counts fail; without the
//    scale/rotation plumbing the actor keeps (128,128,256) and yaw 0.
//  * RefusesHeightmapThatCannotFit: a resample-or-pad fallback would spawn an actor, which the
//    "no actor with this label" checks catch; each refusal asserts its own code.
//  * RefusesHeightDataSizeMismatch: the old code filled the region with heightData[0] and
//    returned success; the readback proves nothing was written.
//  * WritesHeightmapFileIntoRegion: the region sized from the image and placed at minX/minY is
//    read back sample for sample.

#include "Misc/AutomationTest.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Editor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/FileManager.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Landscape.h"
#include "LandscapeEdit.h"
#include "LandscapeInfo.h"
#include "LandscapeLayerInfoObject.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Runtime/Launch/Resources/Version.h"
#include "UObject/Package.h"
#include "Tests/TestSkipReporting.h"
#include "Tests/TestUtils.h"
#include "Tests/TestWorldUtils.h"

namespace PinWrightLandscapeImportTest
{
    // Scratch files live under Saved/, never /Game; removed by the holder's destructor.
    struct FScratchFiles
    {
        FString Dir;
        FScratchFiles()
            : Dir(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("PinWrightTests")
                / FString::Printf(TEXT("LandscapeImport_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits))))
        {
            IFileManager::Get().MakeDirectory(*Dir, true);
        }
        ~FScratchFiles() { IFileManager::Get().DeleteDirectory(*Dir, false, true); }
    };

    bool WritePng(const FString& Path, const void* Data, int64 Bytes, int32 W, int32 H, int32 BitDepth)
    {
        IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>("ImageWrapper");
        TSharedPtr<IImageWrapper> Png = Module.CreateImageWrapper(EImageFormat::PNG);
        if (!Png.IsValid() || !Png->SetRaw(Data, Bytes, W, H, ERGBFormat::Gray, BitDepth))
        {
            return false;
        }
        return FFileHelper::SaveArrayToFile(Png->GetCompressed(), *Path);
    }

    bool WriteHeightPng(const FString& Path, const TArray<uint16>& Heights, int32 W, int32 H)
    {
        return WritePng(Path, Heights.GetData(), Heights.Num() * sizeof(uint16), W, H, 16);
    }

    bool WriteMaskPng(const FString& Path, const TArray<uint8>& Weights, int32 W, int32 H)
    {
        return WritePng(Path, Weights.GetData(), Weights.Num(), W, H, 8);
    }

    TArray<uint16> MakeHeights(int32 W, int32 H, uint16 Base)
    {
        TArray<uint16> Heights;
        Heights.SetNumUninitialized(W * H);
        for (int32 Y = 0; Y < H; ++Y)
        {
            for (int32 X = 0; X < W; ++X)
            {
                Heights[Y * W + X] = static_cast<uint16>(Base + X * 100 + Y * 37);
            }
        }
        return Heights;
    }

    // In-memory layer info under the scratch root; CleanupTestAsset on destruction, which runs
    // after the world guard declared later has removed the landscape referencing it.
    struct FLayerInfoFixture
    {
        TArray<FString> Packages;
        ~FLayerInfoFixture()
        {
            for (const FString& Package : Packages) { CleanupTestAsset(Package); }
        }
        ULandscapeLayerInfoObject* Create(const TCHAR* LayerName)
        {
            const FString AssetName = FString::Printf(TEXT("LI_%s_%s"), LayerName, *FGuid::NewGuid().ToString(EGuidFormats::Digits));
            const FString PackagePath = FString::Printf(TEXT("/Game/PinWrightTests/LandscapeImport/%s"), *AssetName);
            UPackage* Package = CreatePackage(*PackagePath);
            ULandscapeLayerInfoObject* Info = Package
                ? NewObject<ULandscapeLayerInfoObject>(Package, FName(*AssetName), RF_Public | RF_Standalone)
                : nullptr;
            if (!Info)
            {
                return nullptr;
            }
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 7, 0)
            Info->SetLayerName(FName(LayerName), /*bInModify=*/false);
            Info->SetBlendMethod(ELandscapeTargetLayerBlendMethod::FinalWeightBlending, /*bInModify=*/false);
#else
            PRAGMA_DISABLE_DEPRECATION_WARNINGS
            Info->LayerName = FName(LayerName);
            PRAGMA_ENABLE_DEPRECATION_WARNINGS
            Info->bNoWeightBlend = false;
#endif
            FAssetRegistryModule::AssetCreated(Info);
            Packages.Add(PackagePath);
            return Info;
        }
    };

    ALandscape* FindByLabel(UWorld* World, const FString& Label)
    {
        for (TActorIterator<ALandscape> It(World); It; ++It)
        {
            if (It->GetActorLabel().Equals(Label, ESearchCase::IgnoreCase)) { return *It; }
        }
        return nullptr;
    }

    TSharedRef<FTestResponseCapture> Invoke(FAutomationTestBase& Test, const TCHAR* Method, const TSharedPtr<FJsonObject>& Payload)
    {
        TSharedRef<FTestResponseCapture> Capture = MakeShared<FTestResponseCapture>();
        Test.TestTrue(FString::Printf(TEXT("%s is registered"), Method), InvokeHandlerWithSharedCapture(Method, Payload, Capture));
        PumpUntilCaptured(*Capture, /*TimeoutSeconds=*/120.0);
        return Capture;
    }

    TArray<uint16> ReadHeights(ALandscape* Landscape, int32 MinX, int32 MinY, int32 MaxX, int32 MaxY)
    {
        TArray<uint16> Out;
        ULandscapeInfo* Info = Landscape ? Landscape->GetLandscapeInfo() : nullptr;
        if (!Info) { return Out; }
        Out.SetNumZeroed((MaxX - MinX + 1) * (MaxY - MinY + 1));
        FLandscapeEditDataInterface Read(Info, false);
        Read.GetHeightData(MinX, MinY, MaxX, MaxY, Out.GetData(), 0);
        return Out;
    }

    TSharedPtr<FJsonObject> Region(int32 MinX, int32 MinY, int32 MaxX = -1, int32 MaxY = -1)
    {
        TSharedPtr<FJsonObject> R = MakeShared<FJsonObject>();
        R->SetNumberField(TEXT("minX"), MinX);
        R->SetNumberField(TEXT("minY"), MinY);
        if (MaxX >= 0) { R->SetNumberField(TEXT("maxX"), MaxX); }
        if (MaxY >= 0) { R->SetNumberField(TEXT("maxY"), MaxY); }
        return R;
    }

    // A flat 8x8-vertex landscape (one 7-quad component) for the edit tests.
    ALandscape* CreateSmallFlat(FAutomationTestBase& Test, UWorld* World, const FString& Label)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("name"), Label);
        Payload->SetNumberField(TEXT("componentsX"), 1);
        Payload->SetNumberField(TEXT("componentsY"), 1);
        Payload->SetNumberField(TEXT("quadsPerComponent"), 7);
        const TSharedRef<FTestResponseCapture> Capture = Invoke(Test, TEXT("landscape.create"), Payload);
        Test.TestTrue(FString::Printf(TEXT("fixture landscape.create succeeded (%s)"), *Capture->Message), Capture->bSuccess);
        return Capture->bSuccess ? FindByLabel(World, Label) : nullptr;
    }
}

// ============================================================================
// heightmapPath + layers + scale + rotation import, read back independently.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLandscapeCreateImportsHeightmapAndLayersTest,
    "PinWright.landscape.create.ImportsHeightmapAndLayers",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FLandscapeCreateImportsHeightmapAndLayersTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightLandscapeImportTest;
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!World)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-editor-world"), TEXT("Editor world not available"));
        return true;
    }
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this))
    {
        return true;
    }

    FScratchFiles Files;
    FLayerInfoFixture LayerInfos;
    ULandscapeLayerInfoObject* Grass = LayerInfos.Create(TEXT("pwgrass"));
    ULandscapeLayerInfoObject* Dirt = LayerInfos.Create(TEXT("pwdirt"));
    if (!TestNotNull(TEXT("grass layer info"), Grass) || !TestNotNull(TEXT("dirt layer info"), Dirt))
    {
        return false;
    }
    FScopedEditorWorldActorGuard WorldGuard;

    // 64x64 samples: (64 - 1) = 63 = one 63-quad component, the importer's own first choice.
    constexpr int32 Size = 64;
    const TArray<uint16> Heights = MakeHeights(Size, Size, 20000);
    TArray<uint8> GrassMask, DirtMask;
    GrassMask.SetNumUninitialized(Size * Size);
    DirtMask.SetNumUninitialized(Size * Size);
    for (int32 i = 0; i < Size * Size; ++i)
    {
        GrassMask[i] = (i % Size) < Size / 2 ? 255 : 0;
        DirtMask[i] = 255 - GrassMask[i];
    }
    const FString HeightPath = Files.Dir / TEXT("height.png");
    const FString GrassPath = Files.Dir / TEXT("mask_grass.png");
    const FString DirtPath = Files.Dir / TEXT("mask_dirt.png");
    if (!TestTrue(TEXT("fixture PNGs written"), WriteHeightPng(HeightPath, Heights, Size, Size)
            && WriteMaskPng(GrassPath, GrassMask, Size, Size) && WriteMaskPng(DirtPath, DirtMask, Size, Size)))
    {
        return false;
    }

    const FString Label = FString::Printf(TEXT("PW_Import_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("name"), Label);
    Payload->SetStringField(TEXT("heightmapPath"), HeightPath);
    TSharedPtr<FJsonObject> Scale = MakeShared<FJsonObject>();
    Scale->SetNumberField(TEXT("x"), 50.0);
    Scale->SetNumberField(TEXT("y"), 50.0);
    Scale->SetNumberField(TEXT("z"), 20.0);
    Payload->SetObjectField(TEXT("scale"), Scale);
    TArray<TSharedPtr<FJsonValue>> Rotation;
    Rotation.Add(MakeShared<FJsonValueNumber>(0.0));
    Rotation.Add(MakeShared<FJsonValueNumber>(30.0));
    Rotation.Add(MakeShared<FJsonValueNumber>(0.0));
    Payload->SetArrayField(TEXT("rotation"), Rotation);
    TArray<TSharedPtr<FJsonValue>> Layers;
    const TArray<TPair<ULandscapeLayerInfoObject*, FString>> LayerFiles = {{Grass, GrassPath}, {Dirt, DirtPath}};
    for (const TPair<ULandscapeLayerInfoObject*, FString>& Pair : LayerFiles)
    {
        TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
        Entry->SetStringField(TEXT("layerInfoPath"), Pair.Key->GetPathName());
        Entry->SetStringField(TEXT("maskPath"), Pair.Value);
        Layers.Add(MakeShared<FJsonValueObject>(Entry));
    }
    Payload->SetArrayField(TEXT("layers"), Layers);

    const TSharedRef<FTestResponseCapture> Capture = Invoke(*this, TEXT("landscape.create"), Payload);
    if (!TestTrue(FString::Printf(TEXT("import succeeded (%s: %s)"), *Capture->ErrorCode, *Capture->Message), Capture->bSuccess)
        || !Capture->Result.IsValid())
    {
        return false;
    }
    const TSharedPtr<FJsonObject>& Result = Capture->Result;
    TestEqual(TEXT("componentsX fitted from the image"), static_cast<int32>(Result->GetNumberField(TEXT("componentsX"))), 1);
    TestEqual(TEXT("quadsPerComponent fitted from the image"), static_cast<int32>(Result->GetNumberField(TEXT("quadsPerComponent"))), 63);

    const TSharedPtr<FJsonObject>* HeightmapJson = nullptr;
    if (TestTrue(TEXT("response carries heightmap{}"), Result->TryGetObjectField(TEXT("heightmap"), HeightmapJson)))
    {
        TestEqual(TEXT("heightmap.width"), static_cast<int32>((*HeightmapJson)->GetNumberField(TEXT("width"))), Size);
        TestTrue(TEXT("heightmap.heightsVerified"), (*HeightmapJson)->GetBoolField(TEXT("heightsVerified")));
        TestEqual(TEXT("heightmap.componentsChosenFrom"), (*HeightmapJson)->GetStringField(TEXT("componentsChosenFrom")), FString(TEXT("image")));
    }
    const TArray<TSharedPtr<FJsonValue>>* LayersJson = nullptr;
    if (TestTrue(TEXT("response carries layers[]"), Result->TryGetArrayField(TEXT("layers"), LayersJson))
        && TestEqual(TEXT("two layers reported"), LayersJson->Num(), 2))
    {
        for (const TSharedPtr<FJsonValue>& Value : *LayersJson)
        {
            const TSharedPtr<FJsonObject> Layer = Value->AsObject();
            const FString Name = Layer->GetStringField(TEXT("name"));
            TestTrue(FString::Printf(TEXT("layer %s registered"), *Name), Layer->GetBoolField(TEXT("registered")));
            TestEqual(FString::Printf(TEXT("layer %s source texels"), *Name),
                static_cast<int32>(Layer->GetNumberField(TEXT("sourceTexelsWithWeight"))), Size * Size / 2);
            TestEqual(FString::Printf(TEXT("layer %s weighted texels read back"), *Name),
                static_cast<int32>(Layer->GetNumberField(TEXT("texelsWithWeight"))), Size * Size / 2);
        }
    }

    // Independent of the response: the actor, its transform and its heightmap.
    ALandscape* Landscape = FindByLabel(World, Label);
    if (!TestNotNull(TEXT("imported landscape exists"), Landscape))
    {
        return false;
    }
    TestTrue(TEXT("scale applied"), Landscape->GetActorScale3D().Equals(FVector(50.0, 50.0, 20.0), 1e-3));
    TestTrue(TEXT("yaw applied"), FMath::IsNearlyEqual(Landscape->GetActorRotation().Yaw, 30.0, 1e-3));
    const TArray<uint16> ReadBack = ReadHeights(Landscape, 0, 0, Size - 1, Size - 1);
    if (TestEqual(TEXT("height readback size"), ReadBack.Num(), Heights.Num()))
    {
        int32 Mismatches = 0;
        for (int32 i = 0; i < Heights.Num(); ++i) { Mismatches += ReadBack[i] != Heights[i] ? 1 : 0; }
        TestEqual(TEXT("every imported height matches the file"), Mismatches, 0);
        TestEqual(TEXT("sample (5,7) is the file's (row-major, no Y flip)"),
            static_cast<int32>(ReadBack[7 * Size + 5]), static_cast<int32>(Heights[7 * Size + 5]));
    }
    ULandscapeInfo* Info = Landscape->GetLandscapeInfo();
    if (TestNotNull(TEXT("landscape info"), Info))
    {
        TArray<uint8> GrassRead;
        GrassRead.SetNumZeroed(Size * Size);
        FLandscapeEditDataInterface Read(Info, false);
        Read.GetWeightDataFast(Grass, 0, 0, Size - 1, Size - 1, GrassRead.GetData(), 0);
        TestEqual(TEXT("grass weight at x=3 (left half)"), static_cast<int32>(GrassRead[10 * Size + 3]), 255);
        TestEqual(TEXT("grass weight at x=60 (right half)"), static_cast<int32>(GrassRead[10 * Size + 60]), 0);
    }
    return true;
}

// ============================================================================
// Sizes that do not fit are refused before anything spawns.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLandscapeCreateRefusesUnfittableHeightmapTest,
    "PinWright.landscape.create.RefusesHeightmapThatCannotFit",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FLandscapeCreateRefusesUnfittableHeightmapTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightLandscapeImportTest;
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!World)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-editor-world"), TEXT("Editor world not available"));
        return true;
    }

    FScratchFiles Files;
    FLayerInfoFixture LayerInfos;
    ULandscapeLayerInfoObject* Grass = LayerInfos.Create(TEXT("pwgrass"));
    FScopedEditorWorldActorGuard WorldGuard;

    const FString Fits = Files.Dir / TEXT("h64.png");
    const FString Unfittable = Files.Dir / TEXT("h65.png");
    const FString SmallMask = Files.Dir / TEXT("mask32.png");
    TArray<uint8> Mask;
    Mask.Init(255, 32 * 32);
    if (!TestTrue(TEXT("fixture PNGs written"), WriteHeightPng(Fits, MakeHeights(64, 64, 30000), 64, 64)
            && WriteHeightPng(Unfittable, MakeHeights(65, 65, 30000), 65, 65) && WriteMaskPng(SmallMask, Mask, 32, 32))
        || !TestNotNull(TEXT("layer info"), Grass))
    {
        return false;
    }

    auto Expect = [&](const TCHAR* What, const FString& Code, TFunctionRef<void(FJsonObject&)> Fill) -> TSharedPtr<FJsonObject>
    {
        const FString Label = FString::Printf(TEXT("PW_ImportRefused_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("name"), Label);
        Fill(*Payload);
        const TSharedRef<FTestResponseCapture> Capture = Invoke(*this, TEXT("landscape.create"), Payload);
        TestFalse(FString::Printf(TEXT("%s: refused"), What), Capture->bSuccess);
        TestEqual(FString::Printf(TEXT("%s: code (%s)"), What, *Capture->Message), Capture->ErrorCode, Code);
        TestNull(FString::Printf(TEXT("%s: no actor spawned"), What), FindByLabel(World, Label));
        return Capture->Result;
    };

    const TSharedPtr<FJsonObject> Unfit = Expect(TEXT("65x65"), TEXT("LANDSCAPE_IMPORT_UNFITTABLE"),
        [&](FJsonObject& P) { P.SetStringField(TEXT("heightmapPath"), Unfittable); });
    TestTrue(TEXT("65x65 refusal names nearest sizes"), Unfit.IsValid() && Unfit->HasField(TEXT("nearestSizes")));

    const TSharedPtr<FJsonObject> Mismatch = Expect(TEXT("64x64 with componentsX 2"), TEXT("LANDSCAPE_IMPORT_SIZE_MISMATCH"),
        [&](FJsonObject& P) { P.SetStringField(TEXT("heightmapPath"), Fits); P.SetNumberField(TEXT("componentsX"), 2); });
    TestTrue(TEXT("fixed-layout refusal lists validLayouts"), Mismatch.IsValid() && Mismatch->HasField(TEXT("validLayouts")));

    auto LayerEntry = [&](const FString& InfoPath, const FString& MaskPath)
    {
        TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
        Entry->SetStringField(TEXT("layerInfoPath"), InfoPath);
        Entry->SetStringField(TEXT("maskPath"), MaskPath);
        return TArray<TSharedPtr<FJsonValue>>{MakeShared<FJsonValueObject>(Entry)};
    };
    Expect(TEXT("32x32 mask on a 64x64 heightmap"), TEXT("LANDSCAPE_IMPORT_SIZE_MISMATCH"), [&](FJsonObject& P)
    {
        P.SetStringField(TEXT("heightmapPath"), Fits);
        P.SetArrayField(TEXT("layers"), LayerEntry(Grass->GetPathName(), SmallMask));
    });
    Expect(TEXT("missing layer info"), TEXT("ASSET_NOT_FOUND"), [&](FJsonObject& P)
    {
        P.SetStringField(TEXT("heightmapPath"), Fits);
        P.SetArrayField(TEXT("layers"), LayerEntry(TEXT("/Game/PinWrightTests/LandscapeImport/LI_DoesNotExist"), SmallMask));
    });
    Expect(TEXT("missing heightmap file"), TEXT("FILE_NOT_FOUND"),
        [&](FJsonObject& P) { P.SetStringField(TEXT("heightmapPath"), Files.Dir / TEXT("nope.png")); });
    Expect(TEXT("sizeX with heightmapPath"), TEXT("INVALID_ARGUMENT"),
        [&](FJsonObject& P) { P.SetStringField(TEXT("heightmapPath"), Fits); P.SetNumberField(TEXT("sizeX"), 5000); });
    Expect(TEXT("layers without heightmapPath"), TEXT("INVALID_ARGUMENT"),
        [&](FJsonObject& P) { P.SetArrayField(TEXT("layers"), LayerEntry(Grass->GetPathName(), SmallMask)); });
    Expect(TEXT("zero scale"), TEXT("INVALID_ARGUMENT"), [&](FJsonObject& P)
    {
        TArray<TSharedPtr<FJsonValue>> ZeroY;
        ZeroY.Add(MakeShared<FJsonValueNumber>(1.0));
        ZeroY.Add(MakeShared<FJsonValueNumber>(0.0));
        ZeroY.Add(MakeShared<FJsonValueNumber>(1.0));
        P.SetArrayField(TEXT("scale"), ZeroY);
    });
    return true;
}

// ============================================================================
// landscape.edit set: a wrong sample count is refused and writes nothing.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLandscapeEditRefusesHeightDataSizeMismatchTest,
    "PinWright.landscape.edit.RefusesHeightDataSizeMismatch",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FLandscapeEditRefusesHeightDataSizeMismatchTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightLandscapeImportTest;
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!World)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-editor-world"), TEXT("Editor world not available"));
        return true;
    }
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this))
    {
        return true;
    }
    FScopedEditorWorldActorGuard WorldGuard;
    const FString Label = FString::Printf(TEXT("PW_EditSize_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    ALandscape* Landscape = CreateSmallFlat(*this, World, Label);
    if (!TestNotNull(TEXT("fixture landscape"), Landscape))
    {
        return false;
    }
    const TArray<uint16> Before = ReadHeights(Landscape, 0, 0, 3, 3);

    auto Edit = [&](TArray<TSharedPtr<FJsonValue>> Data)
    {
        TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
        Payload->SetStringField(TEXT("landscapeName"), Label);
        Payload->SetStringField(TEXT("operation"), TEXT("set"));
        Payload->SetObjectField(TEXT("region"), Region(0, 0, 3, 3));
        Payload->SetArrayField(TEXT("heightData"), Data);
        return Invoke(*this, TEXT("landscape.edit"), Payload);
    };
    TArray<TSharedPtr<FJsonValue>> Fifteen;
    for (int32 i = 0; i < 15; ++i) { Fifteen.Add(MakeShared<FJsonValueNumber>(40000.0)); }

    const TSharedRef<FTestResponseCapture> Short = Edit(Fifteen);
    TestFalse(TEXT("15 samples for a 4x4 region is refused"), Short->bSuccess);
    TestEqual(TEXT("code"), Short->ErrorCode, FString(TEXT("HEIGHT_DATA_SIZE_MISMATCH")));
    const TSharedPtr<FJsonObject>* Expected = nullptr;
    if (Short->Result.IsValid() && TestTrue(TEXT("data.expected present"), Short->Result->TryGetObjectField(TEXT("expected"), Expected)))
    {
        TestEqual(TEXT("expected.count"), static_cast<int32>((*Expected)->GetNumberField(TEXT("count"))), 16);
        TestEqual(TEXT("got"), static_cast<int32>(Short->Result->GetNumberField(TEXT("got"))), 15);
    }

    TArray<TSharedPtr<FJsonValue>> Fractional = Fifteen;
    Fractional.Add(MakeShared<FJsonValueNumber>(1.5));
    const TSharedRef<FTestResponseCapture> Bad = Edit(Fractional);
    TestEqual(TEXT("a fractional sample is INVALID_ARGUMENT"), Bad->ErrorCode, FString(TEXT("INVALID_ARGUMENT")));

    TestTrue(TEXT("nothing was written"), ReadHeights(Landscape, 0, 0, 3, 3) == Before);
    return true;
}

// ============================================================================
// landscape.edit heightmapPath: the image lands at region.minX/minY, sized from the image.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLandscapeEditWritesHeightmapFileTest,
    "PinWright.landscape.edit.WritesHeightmapFileIntoRegion",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FLandscapeEditWritesHeightmapFileTest::RunTest(const FString& Parameters)
{
    using namespace PinWrightLandscapeImportTest;
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!World)
    {
        PinWrightTestSkip::SkipAssertions(*this, TEXT("no-editor-world"), TEXT("Editor world not available"));
        return true;
    }
    if (PinWrightTestSkip::SkipIfRenderingUnavailable(*this))
    {
        return true;
    }
    FScratchFiles Files;
    FScopedEditorWorldActorGuard WorldGuard;
    const FString Label = FString::Printf(TEXT("PW_EditFile_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
    ALandscape* Landscape = CreateSmallFlat(*this, World, Label);
    const FString Patch = Files.Dir / TEXT("patch.png");
    const TArray<uint16> PatchHeights = MakeHeights(4, 4, 40000);
    if (!TestNotNull(TEXT("fixture landscape"), Landscape)
        || !TestTrue(TEXT("patch PNG written"), WriteHeightPng(Patch, PatchHeights, 4, 4)))
    {
        return false;
    }

    TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
    Payload->SetStringField(TEXT("landscapeName"), Label);
    Payload->SetStringField(TEXT("heightmapPath"), Patch);
    Payload->SetObjectField(TEXT("region"), Region(2, 3));
    const TSharedRef<FTestResponseCapture> Capture = Invoke(*this, TEXT("landscape.edit"), Payload);
    TestTrue(FString::Printf(TEXT("edit from file succeeded (%s)"), *Capture->Message), Capture->bSuccess);
    TestTrue(TEXT("region (2,3)-(5,6) holds the image"), ReadHeights(Landscape, 2, 3, 5, 6) == PatchHeights);

    // A region that does not match the image is refused.
    TSharedPtr<FJsonObject> Wrong = MakeShared<FJsonObject>();
    Wrong->SetStringField(TEXT("landscapeName"), Label);
    Wrong->SetStringField(TEXT("heightmapPath"), Patch);
    Wrong->SetObjectField(TEXT("region"), Region(0, 0, 1, 1));
    const TSharedRef<FTestResponseCapture> Refused = Invoke(*this, TEXT("landscape.edit"), Wrong);
    TestEqual(TEXT("image/region mismatch code"), Refused->ErrorCode, FString(TEXT("HEIGHT_DATA_SIZE_MISMATCH")));
    return true;
}
