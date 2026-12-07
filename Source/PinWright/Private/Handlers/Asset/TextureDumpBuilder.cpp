// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Handlers/Asset/TextureDumpBuilder.h"

#include "Compat/EngineVersionCompat.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "Engine/Texture2DArray.h"
#include "Engine/TextureCube.h"
#include "Engine/TextureCubeArray.h"
#include "Engine/TextureRenderTarget.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Interfaces/Interface_AsyncCompilation.h"
#include "Engine/VolumeTexture.h"
#include "PixelFormat.h"
#include "Handlers/Asset/TextureTextEmitter.h"
#include "Handlers/Asset/AssetDumpHandler.h"
#include "Utils/JsonSidecarRegistry.h"

namespace
{
    template <typename TEnum>
    void AddEnumField(TSharedPtr<FJsonObject>& Root, const TCHAR* FieldName, TEnum Value)
    {
        if (const UEnum* Enum = StaticEnum<TEnum>())
        {
            Root->SetStringField(FieldName, Enum->GetNameStringByValue(static_cast<int64>(Value)));
        }
    }

    void AddPixelFormatField(TSharedPtr<FJsonObject>& Root, EPixelFormat PixelFormat)
    {
        if (PixelFormat != PF_Unknown)
        {
            Root->SetStringField(TEXT("pixelFormat"), GetPixelFormatString(PixelFormat));
        }
    }

    bool TryAddConcretePixelFormat(TSharedPtr<FJsonObject>& Root, const UTexture* Texture)
    {
        if (const UTexture2D* Texture2D = Cast<UTexture2D>(Texture))
        {
            AddPixelFormatField(Root, Texture2D->GetPixelFormat(0));
            return Root->HasField(TEXT("pixelFormat"));
        }
        if (const UTextureCube* TextureCube = Cast<UTextureCube>(Texture))
        {
            AddPixelFormatField(Root, TextureCube->GetPixelFormat());
            return Root->HasField(TEXT("pixelFormat"));
        }
        if (const UTexture2DArray* Texture2DArray = Cast<UTexture2DArray>(Texture))
        {
            AddPixelFormatField(Root, Texture2DArray->GetPixelFormat());
            return Root->HasField(TEXT("pixelFormat"));
        }
        if (const UTextureCubeArray* TextureCubeArray = Cast<UTextureCubeArray>(Texture))
        {
            AddPixelFormatField(Root, TextureCubeArray->GetPixelFormat());
            return Root->HasField(TEXT("pixelFormat"));
        }
        if (const UVolumeTexture* VolumeTexture = Cast<UVolumeTexture>(Texture))
        {
            AddPixelFormatField(Root, VolumeTexture->GetPixelFormat());
            return Root->HasField(TEXT("pixelFormat"));
        }
        if (const UTextureRenderTarget* RenderTarget = Cast<UTextureRenderTarget>(Texture))
        {
            // The base-class GetFormat() resolves pixelFormat for every render-target kind.
            AddPixelFormatField(Root, RenderTarget->GetFormat());
            return Root->HasField(TEXT("pixelFormat"));
        }
        return false;
    }

    bool TryAddRenderTargetSource(TSharedPtr<FJsonObject>& Root, const UTextureRenderTarget* RenderTarget)
    {
        ETextureSourceFormat SourceFormat = TSF_Invalid;
        EPixelFormat PixelFormat = PF_Unknown;
        if (!RenderTarget->CanConvertToTexture(SourceFormat, PixelFormat, nullptr) || SourceFormat == TSF_Invalid)
        {
            return false;
        }

        TSharedPtr<FJsonObject> Source = MakeShared<FJsonObject>();
        Source->SetStringField(TEXT("sourceKind"), TEXT("renderTarget"));
        Source->SetNumberField(TEXT("x"), RenderTarget->GetSurfaceWidth());
        Source->SetNumberField(TEXT("y"), RenderTarget->GetSurfaceHeight());
        Source->SetNumberField(TEXT("z"), RenderTarget->GetSurfaceDepth());
        Source->SetNumberField(TEXT("slices"), RenderTarget->GetSurfaceArraySize());
        AddEnumField(Source, TEXT("format"), SourceFormat);
        if (PixelFormat != PF_Unknown)
        {
            Source->SetStringField(TEXT("pixelFormat"), GetPixelFormatString(PixelFormat));
        }
        Root->SetObjectField(TEXT("source"), Source);
        return true;
    }
}

bool TextureDumpBuilder::IsAsyncCompilationInProgress(
    const IInterface_AsyncCompilation* AsyncCompilation)
{
#if WITH_EDITOR
    return AsyncCompilation && AsyncCompilation->IsCompiling();
#else
    return false;
#endif
}

bool TextureDumpBuilder::IsCompiling(const UTexture* Texture)
{
#if WITH_EDITOR
    if (!Texture
        || !Texture->GetClass()->ImplementsInterface(UInterface_AsyncCompilation::StaticClass()))
    {
        return false;
    }

    const IInterface_AsyncCompilation* AsyncCompilation =
        Cast<IInterface_AsyncCompilation>(Texture);
    return IsAsyncCompilationInProgress(AsyncCompilation);
#else
    return false;
#endif
}

TSharedPtr<FJsonObject> TextureDumpBuilder::BuildTextureJson(const UTexture* Texture)
{
    if (!Texture)
    {
        return nullptr;
    }

    TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
    Root->SetStringField(TEXT("kind"), Texture->GetClass()->GetName());
    AddEnumField(Root, TEXT("textureClass"), Texture->GetTextureClass());

    TSharedPtr<FJsonObject> Size = MakeShared<FJsonObject>();
    Size->SetNumberField(TEXT("x"), Texture->GetSurfaceWidth());
    Size->SetNumberField(TEXT("y"), Texture->GetSurfaceHeight());
    Size->SetNumberField(TEXT("z"), Texture->GetSurfaceDepth());
    Root->SetObjectField(TEXT("size"), Size);
    Root->SetNumberField(TEXT("arraySize"), Texture->GetSurfaceArraySize());

    TryAddConcretePixelFormat(Root, Texture);

    AddEnumField(Root, TEXT("compressionSettings"), Texture->CompressionSettings.GetValue());
    AddEnumField(Root, TEXT("lodGroup"), Texture->LODGroup.GetValue());
    Root->SetNumberField(TEXT("lodBias"), Texture->LODBias);
    Root->SetBoolField(TEXT("srgb"), Texture->SRGB != 0);
    AddEnumField(Root, TEXT("mipGenSettings"), Texture->MipGenSettings.GetValue());
    Root->SetBoolField(TEXT("neverStream"), Texture->NeverStream != 0);
    Root->SetBoolField(TEXT("virtualTextureStreaming"), Texture->VirtualTextureStreaming != 0);
    AddEnumField(Root, TEXT("filter"), Texture->Filter.GetValue());
    // Address/wrap via the base UTexture virtual accessors (overridden by UTexture2D and
    // the other concrete classes) so the generic builder emits wrap for every texture kind
    // without a UTexture2D downcast; the base default is TA_Wrap for classes that don't store it.
    AddEnumField(Root, TEXT("addressX"), Texture->GetTextureAddressX());
    AddEnumField(Root, TEXT("addressY"), Texture->GetTextureAddressY());

    if (Texture->Source.IsValid())
    {
        TSharedPtr<FJsonObject> Source = MakeShared<FJsonObject>();
        Source->SetNumberField(TEXT("x"), static_cast<double>(Texture->Source.GetSizeX()));
        Source->SetNumberField(TEXT("y"), static_cast<double>(Texture->Source.GetSizeY()));
        Source->SetNumberField(TEXT("slices"), Texture->Source.GetNumSlices());
        AddEnumField(Source, TEXT("format"), Texture->Source.GetFormat());
        Root->SetObjectField(TEXT("source"), Source);
    }
    else if (const UTextureRenderTarget* RenderTarget = Cast<UTextureRenderTarget>(Texture))
    {
        TryAddRenderTargetSource(Root, RenderTarget);
    }

    return Root;
}

namespace
{
    UClass* GetTextureSidecarClass()
    {
        return UTexture::StaticClass();
    }

    TSharedPtr<FJsonObject> BuildTextureSidecar(UObject* Asset)
    {
        return TextureDumpBuilder::BuildTextureJson(Cast<UTexture>(Asset));
    }
}

REGISTER_DUMP_JSON_SIDECAR(TEXT("texture"), DumpFileNames::Texture,
    &GetTextureSidecarClass, &BuildTextureSidecar,
    DumpFileNames::TextureTxt, &TextureTextEmitter::BuildText,
    nullptr, 100);
