// Copyright (c) 2026 Alexander Penkin. MIT License.

// image.contact_sheet - lay several image files out on one labelled grid PNG.
//
// The capture verbs write one PNG per view (render.capture_asset_preview views:'sides',
// camera.orbit_shots), which is the right unit for measuring and the wrong one for looking: a
// reviewer reads four or six files to judge one model. This joins them into one picture. Cells are
// the largest (scaled) input's size, inputs are centred, and each cell's pixel rectangle is
// reported so a mark found on the sheet maps back to its source file. Inputs are scaled down only
// when asked (maxCellEdge) or when the sheet would pass the pixel ceiling, and the scale is reported.

#include "Handlers/HandlerContext.h"
#include "Handlers/HandlerRegistration.h"
#include "Handlers/ParamSpec.h"
#include "Handlers/ErrorCodes.h"
#include "Handlers/Image/ImageOps.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/Paths.h"

namespace
{
    // One sheet is one decode per input plus one canvas; past this the call is a long game-thread
    // stall and an image no reader takes in at once.
    constexpr int32 PwContactSheetMaxImages = 64;
    constexpr int64 PwContactSheetMaxPixels = 8192ll * 8192ll;
}

REGISTER_RPC_HANDLER("image.contact_sheet", "image",
    "Compose several image files into one labelled grid PNG (a contact sheet), e.g. the per-view PNGs of render.capture_asset_preview views:'sides' or camera.orbit_shots, so one image shows every view.",
    RPC_PARAMS(
        RPC_PARAM_REQ("images", "array",
            "Image paths in cell order (row-major), or {path, label} objects. Absolute, or relative to the project directory. Any format FImageUtils decodes."),
        RPC_PARAM_OPT("columns", "integer",
            "Cells per row. Defaults to ceil(sqrt(N)): 4 images make a 2x2 sheet, 6 make 3x2."),
        RPC_PARAM_DEF("labels", "boolean",
            "Draw each cell's label (its `label`, else the file's base name) in the cell's top-left corner.", "true"),
        RPC_PARAM_OPT("maxCellEdge", "integer",
            "Downscale each input (aspect kept, never upscaled) so its long edge is at most this many pixels, right after it is decoded. Omitted: inputs keep their size. Either way, a sheet that would pass the 8192x8192-pixel ceiling is shrunk uniformly to fit instead of refused; cells[].scale reports the factor applied to each input."),
        RPC_PARAM_OPT("title", "string",
            "Text drawn in a band above the grid (the band adds height; cells[].y already includes it). Omitted: no band."),
        RPC_PARAM_OPT("outputPath", "filepath",
            "Where to write the sheet PNG; an existing file is replaced. Defaults to <ProjectSaved>/PinWright/image/sheets/<first input's base name>_sheet.png.")
    ))
{
    using namespace PinWrightImage;

    const TArray<TSharedPtr<FJsonValue>>* Inputs = Ctx.GetArray(TEXT("images"));
    if (!Inputs || Inputs->Num() == 0 || Inputs->Num() > PwContactSheetMaxImages)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, FString::Printf(
            TEXT("'images' needs 1 to %d image paths or {path, label} objects."), PwContactSheetMaxImages));
        return true;
    }

    const TOptional<int32> MaxCellEdge = Ctx.GetIntOr(TEXT("maxCellEdge"));
    if (!MaxCellEdge.IsSet() && Ctx.GetRawPayload().IsValid() && Ctx.GetRawPayload()->HasField(TEXT("maxCellEdge")))
    {
        return true; // GetIntOr already refused a non-integer.
    }
    if (MaxCellEdge.IsSet() && MaxCellEdge.GetValue() < 16)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, TEXT("'maxCellEdge' must be a whole number of at least 16."));
        return true;
    }
    // Scale one input by Factor (< 1), keeping at least one pixel per axis.
    const auto ScaleBitmap = [](FBitmap& Bitmap, double Factor, FString& OutErr)
    {
        FBitmap Scaled;
        if (!ResizeBitmap(Bitmap, FMath::Max(1, FMath::FloorToInt32(Bitmap.Width * Factor)),
                FMath::Max(1, FMath::FloorToInt32(Bitmap.Height * Factor)), Scaled, OutErr))
        {
            return false;
        }
        Bitmap = MoveTemp(Scaled);
        return true;
    };

    TArray<FBitmap> Bitmaps;
    TArray<FString> Paths;
    TArray<FString> Labels;
    TArray<FIntPoint> SourceSizes;
    int32 CellWidth = 0;
    int32 CellHeight = 0;
    for (const TSharedPtr<FJsonValue>& Input : *Inputs)
    {
        FString Path;
        FString Label;
        const TSharedPtr<FJsonObject>* Object = nullptr;
        if (Input.IsValid() && Input->TryGetObject(Object))
        {
            (*Object)->TryGetStringField(TEXT("path"), Path);
            (*Object)->TryGetStringField(TEXT("label"), Label);
        }
        else if (Input.IsValid())
        {
            Input->TryGetString(Path);
        }
        if (Path.IsEmpty())
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS,
                TEXT("Every 'images' entry is a path string or a {path, label} object with a non-empty path."));
            return true;
        }

        Path = ResolveInputPath(Path);
        FBitmap& Bitmap = Bitmaps.AddDefaulted_GetRef();
        FString ErrCode;
        FString ErrMsg;
        if (!LoadBitmap(Path, Bitmap, ErrCode, ErrMsg))
        {
            Ctx.SendError(ErrCode, ErrMsg);
            return true;
        }
        SourceSizes.Add(FIntPoint(Bitmap.Width, Bitmap.Height));
        // Scaled as soon as it is decoded, so a long list of large captures never holds every
        // full-size decode at once.
        const int32 LongEdge = FMath::Max(Bitmap.Width, Bitmap.Height);
        if (MaxCellEdge.IsSet() && LongEdge > MaxCellEdge.GetValue())
        {
            FString ScaleErr;
            if (!ScaleBitmap(Bitmap, static_cast<double>(MaxCellEdge.GetValue()) / LongEdge, ScaleErr))
            {
                Ctx.SendError(ErrorCodes::ERR_DECODE_FAILED, ScaleErr);
                return true;
            }
        }
        Paths.Add(Path);
        Labels.Add(Label.IsEmpty() ? FPaths::GetBaseFilename(Path) : Label);
        CellWidth = FMath::Max(CellWidth, Bitmap.Width);
        CellHeight = FMath::Max(CellHeight, Bitmap.Height);
    }

    const int32 Count = Bitmaps.Num();
    const int32 Columns = FMath::Clamp(
        Ctx.GetInt(TEXT("columns"), FMath::CeilToInt(FMath::Sqrt(static_cast<double>(Count)))), 1, Count);
    const int32 Rows = FMath::DivideAndRoundUp(Count, Columns);

    const FString Title = Ctx.GetString(TEXT("title"));
    PinWrightBitmapPaint::FLabelStyle TitleStyle;
    const int32 TitleBand = Title.IsEmpty()
        ? 0
        : PinWrightBitmapPaint::MeasureLabelTextHeight(TitleStyle.Scale) + 2 * TitleStyle.PlatePaddingPx + 8;

    // Over the ceiling: shrink every input by one factor so the sheet fits, instead of refusing.
    // The band does not scale, so the factor is retried down until the sheet fits.
    double FitScale = 1.0;
    const auto SheetPixelsAt = [&](double Scale)
    {
        return static_cast<int64>(FMath::Max(1, FMath::FloorToInt32(CellWidth * Scale))) * Columns
            * (static_cast<int64>(FMath::Max(1, FMath::FloorToInt32(CellHeight * Scale))) * Rows + TitleBand);
    };
    if (SheetPixelsAt(1.0) > PwContactSheetMaxPixels)
    {
        FitScale = FMath::Sqrt(static_cast<double>(PwContactSheetMaxPixels) / SheetPixelsAt(1.0));
        while (FitScale > 0.0 && SheetPixelsAt(FitScale) > PwContactSheetMaxPixels)
        {
            FitScale *= 0.99;
        }
        if (FitScale * FMath::Min(CellWidth, CellHeight) < 1.0)
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, FString::Printf(
                TEXT("A %dx%d sheet cannot fit the %lld-pixel ceiling even at one pixel per cell. Split the sheet."),
                Columns, Rows, PwContactSheetMaxPixels));
            return true;
        }
        CellWidth = 0;
        CellHeight = 0;
        for (FBitmap& Bitmap : Bitmaps)
        {
            FString ScaleErr;
            if (!ScaleBitmap(Bitmap, FitScale, ScaleErr))
            {
                Ctx.SendError(ErrorCodes::ERR_DECODE_FAILED, ScaleErr);
                return true;
            }
            CellWidth = FMath::Max(CellWidth, Bitmap.Width);
            CellHeight = FMath::Max(CellHeight, Bitmap.Height);
        }
    }

    FBitmap Sheet;
    FString Err;
    if (!MakeBitmap(CellWidth * Columns, CellHeight * Rows + TitleBand, FColor(32, 32, 32, 255), Sheet, Err))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, Err);
        return true;
    }

    if (TitleBand > 0)
    {
        PinWrightBitmapPaint::DrawLabel(Sheet.Surface(), Title, 4, 4, TitleStyle);
    }

    const bool bLabels = Ctx.GetBool(TEXT("labels"), true);
    TArray<TSharedPtr<FJsonValue>> Cells;
    for (int32 Index = 0; Index < Count; ++Index)
    {
        const FBitmap& Bitmap = Bitmaps[Index];
        const int32 CellX = (Index % Columns) * CellWidth;
        const int32 CellY = TitleBand + (Index / Columns) * CellHeight;
        const int32 X = CellX + (CellWidth - Bitmap.Width) / 2;
        const int32 Y = CellY + (CellHeight - Bitmap.Height) / 2;
        if (!BlitInto(Sheet, Bitmap, X, Y, Err))
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, Err);
            return true;
        }
        if (bLabels)
        {
            PinWrightBitmapPaint::DrawLabel(Sheet.Surface(), Labels[Index], CellX + 4, CellY + 4,
                PinWrightBitmapPaint::FLabelStyle());
        }

        TSharedPtr<FJsonObject> Cell = MakeShared<FJsonObject>();
        Cell->SetNumberField(TEXT("index"), Index);
        Cell->SetStringField(TEXT("source"), Paths[Index]);
        Cell->SetStringField(TEXT("label"), Labels[Index]);
        Cell->SetNumberField(TEXT("x"), X);
        Cell->SetNumberField(TEXT("y"), Y);
        Cell->SetNumberField(TEXT("width"), Bitmap.Width);
        Cell->SetNumberField(TEXT("height"), Bitmap.Height);
        Cell->SetNumberField(TEXT("sourceWidth"), SourceSizes[Index].X);
        Cell->SetNumberField(TEXT("sourceHeight"), SourceSizes[Index].Y);
        Cell->SetNumberField(TEXT("scale"), static_cast<double>(Bitmap.Width) / SourceSizes[Index].X);
        Cells.Add(MakeShared<FJsonValueObject>(Cell));
    }

    FString OutputPath = Ctx.GetString(TEXT("outputPath"));
    OutputPath = OutputPath.IsEmpty()
        ? ResolveOutputDir(FString(), TEXT("sheets")) /
            (SanitizeBaseName(FPaths::GetBaseFilename(Paths[0]), TEXT("sheet")) + TEXT("_sheet.png"))
        : ResolveInputPath(OutputPath);
    FString ErrCode;
    FString ErrMsg;
    if (!SaveBitmapPng(OutputPath, Sheet, ErrCode, ErrMsg))
    {
        Ctx.SendError(ErrCode, ErrMsg);
        return true;
    }

    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
    Result->SetStringField(TEXT("path"), OutputPath);
    Result->SetNumberField(TEXT("width"), Sheet.Width);
    Result->SetNumberField(TEXT("height"), Sheet.Height);
    Result->SetNumberField(TEXT("columns"), Columns);
    Result->SetNumberField(TEXT("rows"), Rows);
    Result->SetNumberField(TEXT("cellWidth"), CellWidth);
    Result->SetNumberField(TEXT("cellHeight"), CellHeight);
    Result->SetNumberField(TEXT("titleBandHeight"), TitleBand);
    Result->SetBoolField(TEXT("fitToCeiling"), FitScale < 1.0);
    Result->SetArrayField(TEXT("cells"), Cells);
    Ctx.SendSuccess(Result);
    return true;
}
