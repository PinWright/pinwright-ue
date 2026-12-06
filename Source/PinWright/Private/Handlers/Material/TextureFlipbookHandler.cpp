// Copyright (c) 2026 Alexander Penkin. MIT License.

// texture.assemble_flipbook: N frame images -> one SubUV atlas PNG (and optionally a UTexture2D with
// SubUV-friendly settings), plus an optional optical-flow motion-vector atlas for SubUV blending.

#include "Handlers/HandlerRegistration.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ParamSpec.h"
#include "Handlers/ErrorCodes.h"
#include "Handlers/PackagePathCompose.h"
#include "Handlers/Asset/TextureSourceMipLock.h"
#include "Handlers/Material/FlipbookAssembly.h"
#include "Handlers/Material/TextureAssetHelpers.h"
#include "PinWrightHelpers.h"
#include "Utils/AssetUtils.h"
#include "Utils/PathUtils.h"

#include "Async/ParallelFor.h"
#include "Dom/JsonObject.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"

using PinWrightImage::FBitmap;

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------
bool PinWrightFlipbook::ResolveGrid(int32 Frames, int32 RequestedRows, int32 RequestedCols, int32& OutRows, int32& OutCols)
{
    if (Frames < 1)
    {
        return false;
    }
    OutRows = RequestedRows;
    OutCols = RequestedCols;
    if (OutRows <= 0 && OutCols <= 0)
    {
        OutCols = FMath::CeilToInt(FMath::Sqrt(static_cast<double>(Frames)));
        OutRows = FMath::DivideAndRoundUp(Frames, OutCols);
    }
    else if (OutRows <= 0)
    {
        OutRows = FMath::DivideAndRoundUp(Frames, OutCols);
    }
    else if (OutCols <= 0)
    {
        OutCols = FMath::DivideAndRoundUp(Frames, OutRows);
    }
    return static_cast<int64>(OutRows) * OutCols >= Frames;
}

void PinWrightFlipbook::Resample(const FBitmap& Src, int32 W, int32 H, FBitmap& Out)
{
    Out.Width = W;
    Out.Height = H;
    Out.Pixels.SetNumUninitialized(W * H);
    if (Src.Width == W && Src.Height == H)
    {
        Out.Pixels = Src.Pixels;
        return;
    }
    const double Sx = static_cast<double>(Src.Width) / W;
    const double Sy = static_cast<double>(Src.Height) / H;
    const bool bBox = Sx > 1.0 || Sy > 1.0;
    for (int32 Y = 0; Y < H; ++Y)
    {
        for (int32 X = 0; X < W; ++X)
        {
            FVector4f Sum(0, 0, 0, 0);
            if (bBox)
            {
                const int32 X0 = FMath::Clamp(FMath::FloorToInt(X * Sx), 0, Src.Width - 1);
                const int32 Y0 = FMath::Clamp(FMath::FloorToInt(Y * Sy), 0, Src.Height - 1);
                const int32 X1 = FMath::Clamp(FMath::CeilToInt((X + 1) * Sx), X0 + 1, Src.Width);
                const int32 Y1 = FMath::Clamp(FMath::CeilToInt((Y + 1) * Sy), Y0 + 1, Src.Height);
                for (int32 V = Y0; V < Y1; ++V)
                {
                    for (int32 U = X0; U < X1; ++U)
                    {
                        const FColor& C = Src.Pixels[V * Src.Width + U];
                        Sum += FVector4f(C.R, C.G, C.B, C.A);
                    }
                }
                Sum = Sum * (1.0f / static_cast<float>((X1 - X0) * (Y1 - Y0)));
            }
            else
            {
                const double Fx = FMath::Clamp((X + 0.5) * Sx - 0.5, 0.0, Src.Width - 1.0);
                const double Fy = FMath::Clamp((Y + 0.5) * Sy - 0.5, 0.0, Src.Height - 1.0);
                const int32 X0 = FMath::FloorToInt(Fx);
                const int32 Y0 = FMath::FloorToInt(Fy);
                const int32 X1 = FMath::Min(X0 + 1, Src.Width - 1);
                const int32 Y1 = FMath::Min(Y0 + 1, Src.Height - 1);
                const float Tx = static_cast<float>(Fx - X0);
                const float Ty = static_cast<float>(Fy - Y0);
                auto Px = [&Src](int32 U, int32 V)
                {
                    const FColor& C = Src.Pixels[V * Src.Width + U];
                    return FVector4f(C.R, C.G, C.B, C.A);
                };
                Sum = FMath::Lerp(FMath::Lerp(Px(X0, Y0), Px(X1, Y0), Tx), FMath::Lerp(Px(X0, Y1), Px(X1, Y1), Tx), Ty);
            }
            Out.Pixels[Y * W + X] = FColor(
                static_cast<uint8>(FMath::RoundToInt(Sum.X)), static_cast<uint8>(FMath::RoundToInt(Sum.Y)),
                static_cast<uint8>(FMath::RoundToInt(Sum.Z)), static_cast<uint8>(FMath::RoundToInt(Sum.W)));
        }
    }
}

static bool FlipbookCheckLayout(int32 Frames, int32 Rows, int32 Cols, int32 CellW, int32 CellH, int32 Padding, FString& OutError)
{
    if (Frames < 1 || Rows < 1 || Cols < 1 || static_cast<int64>(Rows) * Cols < Frames)
    {
        OutError = FString::Printf(TEXT("%d frames do not fit a %d x %d grid"), Frames, Rows, Cols);
        return false;
    }
    if (Padding < 0 || CellW - 2 * Padding < 1 || CellH - 2 * Padding < 1)
    {
        OutError = FString::Printf(TEXT("cell %dx%d leaves no room for padding %d"), CellW, CellH, Padding);
        return false;
    }
    if (static_cast<int64>(CellW) * Cols > PinWrightFlipbook::MaxAtlasSize || static_cast<int64>(CellH) * Rows > PinWrightFlipbook::MaxAtlasSize)
    {
        OutError = FString::Printf(TEXT("atlas %lldx%lld exceeds %d"), static_cast<int64>(CellW) * Cols,
            static_cast<int64>(CellH) * Rows, PinWrightFlipbook::MaxAtlasSize);
        return false;
    }
    return true;
}

// Writes Inner (CellW-2P x CellH-2P) into cell Index of Out, repeating its edge pixels across the padding ring.
static void FlipbookPlaceCell(FBitmap& Out, const FBitmap& Inner, int32 Index, int32 Cols, int32 CellW, int32 CellH, int32 Padding)
{
    const int32 Ox = (Index % Cols) * CellW;
    const int32 Oy = (Index / Cols) * CellH;
    for (int32 Y = 0; Y < CellH; ++Y)
    {
        const int32 Sy = FMath::Clamp(Y - Padding, 0, Inner.Height - 1);
        for (int32 X = 0; X < CellW; ++X)
        {
            const int32 Sx = FMath::Clamp(X - Padding, 0, Inner.Width - 1);
            Out.Pixels[(Oy + Y) * Out.Width + Ox + X] = Inner.Pixels[Sy * Inner.Width + Sx];
        }
    }
}

bool PinWrightFlipbook::AssembleAtlas(const TArray<FBitmap>& Frames, int32 Rows, int32 Cols,
    int32 CellW, int32 CellH, int32 Padding, FBitmap& Out, FString& OutError)
{
    if (!FlipbookCheckLayout(Frames.Num(), Rows, Cols, CellW, CellH, Padding, OutError)
        || !PinWrightImage::MakeBitmap(Cols * CellW, Rows * CellH, FColor(0, 0, 0, 0), Out, OutError))
    {
        return false;
    }
    for (int32 i = 0; i < Frames.Num(); ++i)
    {
        FBitmap Inner;
        Resample(Frames[i], CellW - 2 * Padding, CellH - 2 * Padding, Inner);
        FlipbookPlaceCell(Out, Inner, i, Cols, CellW, CellH, Padding);
    }
    return true;
}

void PinWrightFlipbook::ComputeFlow(const FBitmap& A, const FBitmap& B, int32 BlockSize, int32 SearchRadius,
    TArray<FVector2f>& OutFlow)
{
    const int32 W = A.Width;
    const int32 H = A.Height;
    OutFlow.Init(FVector2f::ZeroVector, W * H);
    if (!A.IsValid() || B.Width != W || B.Height != H || BlockSize < 1)
    {
        return;
    }
    // Luma weighted by alpha: transparent-background and black-background flipbooks both read as
    // "no signal" outside the effect.
    auto Intensity = [](const FBitmap& Bmp, TArray<float>& Out)
    {
        Out.SetNumUninitialized(Bmp.Pixels.Num());
        for (int32 i = 0; i < Bmp.Pixels.Num(); ++i)
        {
            const FColor& C = Bmp.Pixels[i];
            Out[i] = (0.2126f * C.R + 0.7152f * C.G + 0.0722f * C.B) * (C.A / 255.0f);
        }
    };
    TArray<float> IA;
    TArray<float> IB;
    Intensity(A, IA);
    Intensity(B, IB);

    const int32 BlocksX = FMath::DivideAndRoundUp(W, BlockSize);
    const int32 BlocksY = FMath::DivideAndRoundUp(H, BlockSize);
    const int32 Side = 2 * SearchRadius + 1;
    TArray<FVector2f> BlockFlow;
    BlockFlow.Init(FVector2f::ZeroVector, BlocksX * BlocksY);
    TArray<float> Costs;
    Costs.SetNumUninitialized(Side * Side);
    for (int32 By = 0; By < BlocksY; ++By)
    {
        for (int32 Bx = 0; Bx < BlocksX; ++Bx)
        {
            const int32 X0 = Bx * BlockSize;
            const int32 Y0 = By * BlockSize;
            const int32 X1 = FMath::Min(X0 + BlockSize, W);
            const int32 Y1 = FMath::Min(Y0 + BlockSize, H);
            double Energy = 0.0;
            for (int32 Y = Y0; Y < Y1; ++Y)
            {
                for (int32 X = X0; X < X1; ++X)
                {
                    Energy += IA[Y * W + X];
                }
            }
            // Mean intensity below 1/255 of white: nothing to track.
            if (Energy < (X1 - X0) * (Y1 - Y0) * 1.0)
            {
                continue;
            }
            float Best = TNumericLimits<float>::Max();
            float Worst = 0.0f;
            int32 BestDx = 0;
            int32 BestDy = 0;
            for (int32 Dy = -SearchRadius; Dy <= SearchRadius; ++Dy)
            {
                for (int32 Dx = -SearchRadius; Dx <= SearchRadius; ++Dx)
                {
                    float Cost = 0.0f;
                    for (int32 Y = Y0; Y < Y1; ++Y)
                    {
                        const int32 Yb = FMath::Clamp(Y + Dy, 0, H - 1);
                        for (int32 X = X0; X < X1; ++X)
                        {
                            Cost += FMath::Abs(IA[Y * W + X] - IB[Yb * W + FMath::Clamp(X + Dx, 0, W - 1)]);
                        }
                    }
                    Costs[(Dy + SearchRadius) * Side + Dx + SearchRadius] = Cost;
                    Worst = FMath::Max(Worst, Cost);
                    // Ties keep the smaller displacement, so a flat block reads as still.
                    if (Cost < Best || (Cost == Best && Dx * Dx + Dy * Dy < BestDx * BestDx + BestDy * BestDy))
                    {
                        Best = Cost;
                        BestDx = Dx;
                        BestDy = Dy;
                    }
                }
            }
            if (Worst - Best <= KINDA_SMALL_NUMBER)
            {
                continue;
            }
            auto SubPixel = [](float Cm, float C0, float Cp)
            {
                const float Denom = Cm - 2.0f * C0 + Cp;
                return Denom > KINDA_SMALL_NUMBER ? FMath::Clamp(0.5f * (Cm - Cp) / Denom, -0.5f, 0.5f) : 0.0f;
            };
            const int32 Cx = BestDx + SearchRadius;
            const int32 Cy = BestDy + SearchRadius;
            float Fx = static_cast<float>(BestDx);
            float Fy = static_cast<float>(BestDy);
            if (Cx > 0 && Cx < Side - 1)
            {
                Fx += SubPixel(Costs[Cy * Side + Cx - 1], Best, Costs[Cy * Side + Cx + 1]);
            }
            if (Cy > 0 && Cy < Side - 1)
            {
                Fy += SubPixel(Costs[(Cy - 1) * Side + Cx], Best, Costs[(Cy + 1) * Side + Cx]);
            }
            BlockFlow[By * BlocksX + Bx] = FVector2f(Fx, Fy);
        }
    }

    // Bilinear between block centres.
    for (int32 Y = 0; Y < H; ++Y)
    {
        const float Gy = FMath::Clamp((Y + 0.5f) / BlockSize - 0.5f, 0.0f, static_cast<float>(BlocksY - 1));
        const int32 Y0 = FMath::FloorToInt(Gy);
        const int32 Y1 = FMath::Min(Y0 + 1, BlocksY - 1);
        const float Ty = Gy - Y0;
        for (int32 X = 0; X < W; ++X)
        {
            const float Gx = FMath::Clamp((X + 0.5f) / BlockSize - 0.5f, 0.0f, static_cast<float>(BlocksX - 1));
            const int32 X0 = FMath::FloorToInt(Gx);
            const int32 X1 = FMath::Min(X0 + 1, BlocksX - 1);
            const float Tx = Gx - X0;
            const FVector2f Top = FMath::Lerp(BlockFlow[Y0 * BlocksX + X0], BlockFlow[Y0 * BlocksX + X1], Tx);
            const FVector2f Bottom = FMath::Lerp(BlockFlow[Y1 * BlocksX + X0], BlockFlow[Y1 * BlocksX + X1], Tx);
            OutFlow[Y * W + X] = FMath::Lerp(Top, Bottom, Ty);
        }
    }
}

bool PinWrightFlipbook::AssembleMotionVectorAtlas(const TArray<FBitmap>& Frames, int32 Rows, int32 Cols,
    int32 CellW, int32 CellH, int32 Padding, bool bLoop, FBitmap& Out, float& OutStrength, FString& OutError)
{
    OutStrength = 0.0f;
    if (!FlipbookCheckLayout(Frames.Num(), Rows, Cols, CellW, CellH, Padding, OutError)
        || !PinWrightImage::MakeBitmap(Cols * CellW, Rows * CellH, FColor(128, 128, 0, 255), Out, OutError))
    {
        return false;
    }
    const int32 InnerW = CellW - 2 * Padding;
    const int32 InnerH = CellH - 2 * Padding;
    const double Scale = FMath::Min(1.0, static_cast<double>(FlowMaxSide) / FMath::Max(InnerW, InnerH));
    const int32 FlowW = FMath::Max(1, FMath::RoundToInt(InnerW * Scale));
    const int32 FlowH = FMath::Max(1, FMath::RoundToInt(InnerH * Scale));
    const int32 Block = FMath::Clamp(FMath::Max(FlowW, FlowH) / 16, 2, 8);
    const int32 Radius = FMath::Clamp(FMath::Max(FlowW, FlowH) / 8, 2, 16);

    TArray<FBitmap> Small;
    Small.SetNum(Frames.Num());
    ParallelFor(Frames.Num(), [&](int32 i) { Resample(Frames[i], FlowW, FlowH, Small[i]); });
    TArray<TArray<FVector2f>> Flows;
    Flows.SetNum(Frames.Num());
    ParallelFor(Frames.Num(), [&](int32 i)
    {
        const int32 Next = i + 1 < Frames.Num() ? i + 1 : (bLoop && Frames.Num() > 1 ? 0 : INDEX_NONE);
        if (Next == INDEX_NONE)
        {
            Flows[i].Init(FVector2f::ZeroVector, FlowW * FlowH);
            return;
        }
        ComputeFlow(Small[i], Small[Next], Block, Radius, Flows[i]);
    });

    // Pixels -> frame UV units.
    for (TArray<FVector2f>& Flow : Flows)
    {
        for (FVector2f& V : Flow)
        {
            V.X /= FlowW;
            V.Y /= FlowH;
            OutStrength = FMath::Max(OutStrength, FMath::Max(FMath::Abs(V.X), FMath::Abs(V.Y)));
        }
    }
    const float Encode = OutStrength > KINDA_SMALL_NUMBER ? 0.5f / OutStrength : 0.0f;
    for (int32 i = 0; i < Frames.Num(); ++i)
    {
        FBitmap Inner;
        Inner.Width = InnerW;
        Inner.Height = InnerH;
        Inner.Pixels.SetNumUninitialized(InnerW * InnerH);
        for (int32 Y = 0; Y < InnerH; ++Y)
        {
            const int32 Fy = FMath::Min(Y * FlowH / InnerH, FlowH - 1);
            for (int32 X = 0; X < InnerW; ++X)
            {
                const FVector2f V = Flows[i][Fy * FlowW + FMath::Min(X * FlowW / InnerW, FlowW - 1)];
                Inner.Pixels[Y * InnerW + X] = FColor(
                    static_cast<uint8>(FMath::RoundToInt(FMath::Clamp(0.5f + V.X * Encode, 0.0f, 1.0f) * 255.0f)),
                    static_cast<uint8>(FMath::RoundToInt(FMath::Clamp(0.5f + V.Y * Encode, 0.0f, 1.0f) * 255.0f)),
                    0, 255);
            }
        }
        FlipbookPlaceCell(Out, Inner, i, Cols, CellW, CellH, Padding);
    }
    return true;
}

bool PinWrightFlipbook::NaturalLess(const FString& A, const FString& B)
{
    int32 I = 0;
    int32 J = 0;
    while (I < A.Len() && J < B.Len())
    {
        if (FChar::IsDigit(A[I]) && FChar::IsDigit(B[J]))
        {
            uint64 Na = 0;
            uint64 Nb = 0;
            while (I < A.Len() && FChar::IsDigit(A[I])) { Na = Na * 10 + (A[I++] - TEXT('0')); }
            while (J < B.Len() && FChar::IsDigit(B[J])) { Nb = Nb * 10 + (B[J++] - TEXT('0')); }
            if (Na != Nb)
            {
                return Na < Nb;
            }
            continue;
        }
        const TCHAR Ca = FChar::ToLower(A[I++]);
        const TCHAR Cb = FChar::ToLower(B[J++]);
        if (Ca != Cb)
        {
            return Ca < Cb;
        }
    }
    return (A.Len() - I) < (B.Len() - J);
}

// ---------------------------------------------------------------------------
// Import
// ---------------------------------------------------------------------------
namespace TextureFlipbookHandlerHelpers
{
    static bool DestinationFree(const FString& Path, const FString& Name, FString& OutObjectPath, FString& OutError)
    {
        FString PackagePath;
        if (!PinWrightComposeAssetPackagePath(NormalizeContentAssetPath(SanitizeProjectRelativePath(Path)),
                SanitizeAssetName(Name), PackagePath, OutError))
        {
            return false;
        }
        OutObjectPath = PackagePath + TEXT(".") + SanitizeAssetName(Name);
        if (FPackageName::DoesPackageExist(PackagePath) || StaticFindObject(UObject::StaticClass(), nullptr, *OutObjectPath))
        {
            OutError = FString::Printf(TEXT("Asset '%s' already exists; pick another name or delete it first"), *OutObjectPath);
            return false;
        }
        return true;
    }

    static UTexture2D* ImportAtlas(const FString& Path, const FString& Name, const FBitmap& Bitmap,
        TextureCompressionSettings Compression, bool bSRGB, bool bMips, bool bSave,
        const TSharedPtr<FJsonObject>& OutInfo, FString& OutErrorCode, FString& OutError)
    {
        UTexture2D* Texture = PinWrightTextureAssets::CreateEmptyTexture(
            SanitizeProjectRelativePath(Path), SanitizeAssetName(Name), Bitmap.Width, Bitmap.Height,
            /*bHDR=*/false, OutErrorCode, OutError);
        if (!Texture)
        {
            return nullptr;
        }
        {
            TextureSourceMip::FScopedMipLock MipLock(Texture, TEXT("output"), /*bReadOnly=*/false);
            if (!MipLock.IsValid())
            {
                OutErrorCode = ErrorCodes::ERR_CREATE_FAILED;
                OutError = MipLock.GetError();
                return nullptr;
            }
            // FColor's in-memory order is B,G,R,A - exactly the TSF_BGRA8 source layout.
            FMemory::Memcpy(MipLock.GetWriteData(), Bitmap.Pixels.GetData(), Bitmap.Pixels.Num() * sizeof(FColor));
        }
        Texture->CompressionSettings = Compression;
        Texture->SRGB = bSRGB;
        Texture->LODGroup = TEXTUREGROUP_Effects;
        Texture->MipGenSettings = bMips ? TMGS_FromTextureGroup : TMGS_NoMipmaps;
        Texture->AddressX = TA_Clamp;
        Texture->AddressY = TA_Clamp;
        Texture->UpdateResource();
        PinWrightTextureAssets::McpSaveTextureToDisk(OutInfo, Texture, bSave);
        OutInfo->SetStringField(TEXT("assetPath"), Texture->GetPathName());
        OutInfo->SetStringField(TEXT("compression"),
            StaticEnum<TextureCompressionSettings>()->GetNameStringByValue(Texture->CompressionSettings));
        OutInfo->SetBoolField(TEXT("srgb"), Texture->SRGB);
        OutInfo->SetStringField(TEXT("lodGroup"),
            StaticEnum<TextureGroup>()->GetNameStringByValue(Texture->LODGroup));
        OutInfo->SetStringField(TEXT("mipGen"),
            StaticEnum<TextureMipGenSettings>()->GetNameStringByValue(Texture->MipGenSettings));
        OutInfo->SetStringField(TEXT("address"), TEXT("Clamp"));
        AddAssetVerification(OutInfo, Texture);
        return Texture;
    }
}

REGISTER_RPC_HANDLER_TICK_UNSAFE("texture.assemble_flipbook", "Texture",
    "Assemble N frame images into one SubUV flipbook atlas PNG (rows x columns, optional edge-repeat padding and target size), optionally import it as a UTexture2D with SubUV settings (Effects LOD group, clamp, no mips by default, BC7 or BC4), and optionally write a second atlas of per-frame optical-flow motion vectors for SubUV motion-vector blending.",
    RPC_PARAMS(
        RPC_PARAM_OPT("frames", "array", "Frame image paths in playback order (PNG/JPG/TGA/EXR; absolute or project-relative). Exactly one of frames / folder."),
        RPC_PARAM_OPT("folder", "filepath", "Folder of frames; files matching pattern are natural-sorted (frame2 before frame10). Exactly one of frames / folder."),
        RPC_PARAM_DEF("pattern", "string", "Wildcard for folder.", "*.png"),
        RPC_PARAM_OPT("rows", "integer", "Grid rows. Default derived: columns = ceil(sqrt(N)), rows = ceil(N / columns)."),
        RPC_PARAM_OPT("columns", "integer", "Grid columns. Default derived as above."),
        RPC_PARAM_DEF("padding", "integer", "Pixels of edge-repeat border inside every cell, so bilinear taps and mips do not bleed into the neighbour cell. The frame is scaled to fit inside.", "0"),
        RPC_PARAM_OPT("cellWidth", "integer", "Cell width in pixels. Default atlasWidth / columns, else the first frame's width."),
        RPC_PARAM_OPT("cellHeight", "integer", "Cell height in pixels. Default atlasHeight / rows, else the first frame's height."),
        RPC_PARAM_OPT("atlasWidth", "integer", "Target atlas width; must divide by columns. Ignored when cellWidth is given."),
        RPC_PARAM_OPT("atlasHeight", "integer", "Target atlas height; must divide by rows. Ignored when cellHeight is given."),
        RPC_PARAM_OPT("outputPath", "filepath", "Atlas PNG path. Default Saved/PinWright/image/flipbook/<name>.png. The motion-vector atlas is written beside it as <base>_MV.png."),
        RPC_PARAM_OPT("name", "string", "Texture asset name. When given the atlas is also imported as a UTexture2D at path/name (and <name>_MV for motion vectors). An existing asset is refused, not replaced."),
        RPC_PARAM_DEF("path", "path", "Destination package folder for the imported texture(s).", "/Game/Textures"),
        RPC_PARAM_DEF("compression", "string", "BC7 (colour + alpha), BC4 (single channel, TC_Alpha, from source R), Default (BC1/BC3) or Uncompressed (RGBA8).", "BC7"),
        RPC_PARAM_DEF("bc4Source", "string", "For BC4: which channel of the frames goes to R before import: red, alpha or luma. The PNG keeps the original colours.", "red"),
        RPC_PARAM_DEF("srgb", "boolean", "sRGB flag of the colour texture (BC4 is always linear).", "true"),
        RPC_PARAM_DEF("mips", "string", "none (TMGS_NoMipmaps: no cell bleed at distance) or group (the Effects LOD group's mip settings; pair with padding).", "none"),
        RPC_PARAM_DEF("motionVectors", "boolean", "Also build the motion-vector atlas (block-matching optical flow, frame i -> i+1; RG 0.5-centred; decode uv = (rg*2-1)*strength). Imported as linear BC7 <name>_MV when name is given.", "false"),
        RPC_PARAM_DEF("loop", "boolean", "Motion vector of the last frame points to frame 0 instead of being zero.", "false"),
        RPC_PARAM_DEF("save", "boolean", "Save imported assets to disk.", "true")
    ))
{
    using namespace TextureFlipbookHandlerHelpers;
    const TSharedPtr<FJsonObject>& Payload = Ctx.GetRawPayload();

    // ---- frames ----
    TArray<FString> FramePaths;
    const TArray<TSharedPtr<FJsonValue>>* FrameArray = Ctx.GetArray(TEXT("frames"));
    const FString Folder = Ctx.GetString(TEXT("folder"));
    if ((FrameArray != nullptr) == !Folder.IsEmpty())
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("Pass exactly one of frames or folder"));
        return true;
    }
    if (FrameArray)
    {
        for (const TSharedPtr<FJsonValue>& Value : *FrameArray)
        {
            FramePaths.Add(PinWrightImage::ResolveInputPath(Value.IsValid() ? Value->AsString() : FString()));
        }
    }
    else
    {
        const FString Dir = PinWrightImage::ResolveInputPath(Folder);
        TArray<FString> Names;
        IFileManager::Get().FindFiles(Names, *(Dir / Ctx.GetString(TEXT("pattern"), TEXT("*.png"))), true, false);
        Names.Sort([](const FString& A, const FString& B) { return PinWrightFlipbook::NaturalLess(A, B); });
        for (const FString& Name : Names)
        {
            FramePaths.Add(Dir / Name);
        }
    }
    if (FramePaths.Num() < 1 || FramePaths.Num() > PinWrightFlipbook::MaxFrames)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("Found %d frames; need 1..%d"), FramePaths.Num(), PinWrightFlipbook::MaxFrames));
        return true;
    }

    // ---- options, validated before any decode or asset work ----
    const FString CompressionName = Ctx.GetString(TEXT("compression"), TEXT("BC7"));
    TextureCompressionSettings Compression = TC_BC7;
    if (CompressionName.Equals(TEXT("BC4"), ESearchCase::IgnoreCase)) { Compression = TC_Alpha; }
    else if (CompressionName.Equals(TEXT("Default"), ESearchCase::IgnoreCase)) { Compression = TC_Default; }
    else if (CompressionName.Equals(TEXT("Uncompressed"), ESearchCase::IgnoreCase)) { Compression = TC_EditorIcon; }
    else if (!CompressionName.Equals(TEXT("BC7"), ESearchCase::IgnoreCase))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("Unknown compression '%s'; expected BC7, BC4, Default or Uncompressed"), *CompressionName));
        return true;
    }
    const FString Bc4Source = Ctx.GetString(TEXT("bc4Source"), TEXT("red")).ToLower();
    if (Bc4Source != TEXT("red") && Bc4Source != TEXT("alpha") && Bc4Source != TEXT("luma"))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("bc4Source must be red, alpha or luma"));
        return true;
    }
    const FString Mips = Ctx.GetString(TEXT("mips"), TEXT("none")).ToLower();
    if (Mips != TEXT("none") && Mips != TEXT("group"))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("mips must be none or group"));
        return true;
    }
    const bool bMotion = Ctx.GetBool(TEXT("motionVectors"), false);
    const FString AssetName = Ctx.GetString(TEXT("name"));
    const FString AssetPath = Ctx.GetString(TEXT("path"), TEXT("/Game/Textures"));
    if (!AssetName.IsEmpty())
    {
        FString ObjectPath;
        FString Error;
        if (!DestinationFree(AssetPath, AssetName, ObjectPath, Error)
            || (bMotion && !DestinationFree(AssetPath, AssetName + TEXT("_MV"), ObjectPath, Error)))
        {
            Ctx.SendError(Error.Contains(TEXT("already exists")) ? ErrorCodes::ERR_ASSET_ALREADY_EXISTS : ErrorCodes::ERR_INVALID_ARGUMENT, Error);
            return true;
        }
    }

    // ---- decode ----
    TArray<FBitmap> Frames;
    Frames.SetNum(FramePaths.Num());
    for (int32 i = 0; i < FramePaths.Num(); ++i)
    {
        FString Code;
        FString Message;
        if (!PinWrightImage::LoadBitmap(FramePaths[i], Frames[i], Code, Message))
        {
            Ctx.SendError(Code, FString::Printf(TEXT("frame %d: %s"), i, *Message));
            return true;
        }
    }

    // ---- layout ----
    int32 Rows = 0;
    int32 Cols = 0;
    if (!PinWrightFlipbook::ResolveGrid(Frames.Num(), Ctx.GetInt(TEXT("rows")), Ctx.GetInt(TEXT("columns")), Rows, Cols))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("%d frames do not fit rows=%d columns=%d"), Frames.Num(), Ctx.GetInt(TEXT("rows")), Ctx.GetInt(TEXT("columns"))));
        return true;
    }
    auto ResolveCell = [&Ctx, &Payload](const TCHAR* CellKey, const TCHAR* AtlasKey, int32 Count, int32 FrameSize, int32& Out, FString& Error)
    {
        if (Payload->HasField(CellKey))
        {
            Out = Ctx.GetInt(CellKey);
            return true;
        }
        if (Payload->HasField(AtlasKey))
        {
            const int32 Atlas = Ctx.GetInt(AtlasKey);
            if (Atlas < Count || Atlas % Count != 0)
            {
                Error = FString::Printf(TEXT("%s %d does not divide into %d cells"), AtlasKey, Atlas, Count);
                return false;
            }
            Out = Atlas / Count;
            return true;
        }
        Out = FrameSize;
        return true;
    };
    int32 CellW = 0;
    int32 CellH = 0;
    FString LayoutError;
    const int32 Padding = Ctx.GetInt(TEXT("padding"), 0);
    if (!ResolveCell(TEXT("cellWidth"), TEXT("atlasWidth"), Cols, Frames[0].Width, CellW, LayoutError)
        || !ResolveCell(TEXT("cellHeight"), TEXT("atlasHeight"), Rows, Frames[0].Height, CellH, LayoutError))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, LayoutError);
        return true;
    }

    FBitmap Atlas;
    if (!PinWrightFlipbook::AssembleAtlas(Frames, Rows, Cols, CellW, CellH, Padding, Atlas, LayoutError))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, LayoutError);
        return true;
    }

    FString OutputPath = Ctx.GetString(TEXT("outputPath"));
    const FString BaseName = PinWrightImage::SanitizeBaseName(AssetName,
        FString::Printf(TEXT("Flipbook_%s"), *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"))));
    OutputPath = OutputPath.IsEmpty()
        ? PinWrightImage::ResolveOutputDir(FString(), TEXT("flipbook")) / (BaseName + TEXT(".png"))
        : ResolveProjectFilePath(OutputPath);
    if (!OutputPath.EndsWith(TEXT(".png"), ESearchCase::IgnoreCase))
    {
        OutputPath += TEXT(".png");
    }
    FString Code;
    FString Message;
    if (!PinWrightImage::SaveBitmapPng(OutputPath, Atlas, Code, Message))
    {
        Ctx.SendError(Code, Message);
        return true;
    }

    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
    Result->SetStringField(TEXT("atlasPath"), OutputPath);
    Result->SetNumberField(TEXT("width"), Atlas.Width);
    Result->SetNumberField(TEXT("height"), Atlas.Height);
    Result->SetNumberField(TEXT("rows"), Rows);
    Result->SetNumberField(TEXT("columns"), Cols);
    Result->SetNumberField(TEXT("cellWidth"), CellW);
    Result->SetNumberField(TEXT("cellHeight"), CellH);
    Result->SetNumberField(TEXT("padding"), Padding);
    Result->SetNumberField(TEXT("frameCount"), Frames.Num());
    Result->SetNumberField(TEXT("emptyCells"), Rows * Cols - Frames.Num());
    TSharedPtr<FJsonObject> SubUV = MakeShared<FJsonObject>();
    SubUV->SetNumberField(TEXT("subImageSizeX"), Cols);
    SubUV->SetNumberField(TEXT("subImageSizeY"), Rows);
    Result->SetObjectField(TEXT("subUV"), SubUV);
    TArray<TSharedPtr<FJsonValue>> FrameRows;
    for (const FString& Path : FramePaths)
    {
        FrameRows.Add(MakeShared<FJsonValueString>(Path));
    }
    Result->SetArrayField(TEXT("frames"), FrameRows);

    FBitmap MotionAtlas;
    if (bMotion)
    {
        float Strength = 0.0f;
        if (!PinWrightFlipbook::AssembleMotionVectorAtlas(Frames, Rows, Cols, CellW, CellH, Padding,
                Ctx.GetBool(TEXT("loop"), false), MotionAtlas, Strength, LayoutError))
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, LayoutError);
            return true;
        }
        const FString MotionPath = FPaths::GetPath(OutputPath) / (FPaths::GetBaseFilename(OutputPath) + TEXT("_MV.png"));
        if (!PinWrightImage::SaveBitmapPng(MotionPath, MotionAtlas, Code, Message))
        {
            Ctx.SendError(Code, Message);
            return true;
        }
        TSharedPtr<FJsonObject> Motion = MakeShared<FJsonObject>();
        Motion->SetStringField(TEXT("path"), MotionPath);
        Motion->SetNumberField(TEXT("strength"), Strength);
        Motion->SetStringField(TEXT("encoding"),
            TEXT("R = 0.5 + 0.5*u/strength, G = 0.5 + 0.5*v/strength; u, v = displacement from frame i to frame i+1 in frame-UV units, +v = image down"));
        Result->SetObjectField(TEXT("motionVectors"), Motion);
    }

    // ---- import ----
    if (!AssetName.IsEmpty())
    {
        FBitmap ToImport = Atlas;
        const bool bBc4 = Compression == TC_Alpha;
        if (bBc4 && Bc4Source != TEXT("red"))
        {
            for (FColor& C : ToImport.Pixels)
            {
                const uint8 V = Bc4Source == TEXT("alpha") ? C.A
                    : static_cast<uint8>(FMath::RoundToInt(0.2126f * C.R + 0.7152f * C.G + 0.0722f * C.B));
                C = FColor(V, V, V, 255);
            }
        }
        const bool bSave = Ctx.GetBool(TEXT("save"), true);
        TSharedPtr<FJsonObject> Asset = MakeShared<FJsonObject>();
        if (!ImportAtlas(AssetPath, AssetName, ToImport, Compression, !bBc4 && Ctx.GetBool(TEXT("srgb"), true),
                Mips == TEXT("group"), bSave, Asset, Code, Message))
        {
            Ctx.SendError(Code.IsEmpty() ? FString(ErrorCodes::ERR_CREATE_FAILED) : Code, Message, Result);
            return true;
        }
        Result->SetObjectField(TEXT("texture"), Asset);
        if (bMotion)
        {
            TSharedPtr<FJsonObject> MotionAsset = MakeShared<FJsonObject>();
            if (!ImportAtlas(AssetPath, AssetName + TEXT("_MV"), MotionAtlas, TC_BC7, /*bSRGB=*/false,
                    Mips == TEXT("group"), bSave, MotionAsset, Code, Message))
            {
                Ctx.SendError(Code.IsEmpty() ? FString(ErrorCodes::ERR_CREATE_FAILED) : Code, Message, Result);
                return true;
            }
            Result->SetObjectField(TEXT("motionVectorTexture"), MotionAsset);
        }
    }
    Ctx.SendSuccess(Result);
    return true;
}
