// Copyright (c) 2026 Alexander Penkin. MIT License.

// editor.screenshot: the game-safe verb of the editor module's ViewportHandler.cpp, which keeps the
// viewport-camera verbs and installs the level-editor fallback (ScreenshotLevelFallback.h).

#include "Handlers/HandlerRegistration.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ParamSpec.h"
#include "Handlers/ErrorCodes.h"
#include "Handlers/Editor/PieWorldSelector.h"
#include "Handlers/Editor/ScreenshotLevelFallback.h"
#include "Handlers/Render/CaptureExposure.h"
#include "Handlers/Render/CaptureShots.h"
#include "Utils/CaptureReadinessGate.h"
#include "Utils/OnScreenMessageSurvey.h"
#include "Utils/RenderingAvailability.h"
#include "Utils/JsonUtils.h"
#include "Utils/ScreenshotUtils.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Misc/Paths.h"
#include "UnrealClient.h"

namespace PinWrightScreenshotLevelFallback
{
    // Constant-initialised, so the editor module's static-init Set() never races a dynamic init here.
    static FCaptureFn GScreenshotLevelFallbackCapture = nullptr;

    void Set(FCaptureFn Fn)
    {
        GScreenshotLevelFallbackCapture = Fn;
    }

    FCaptureFn Get()
    {
        return GScreenshotLevelFallbackCapture;
    }
}

namespace PinWrightEditorScreenshot
{
    // One game/PIE viewport capture: the readiness gate, the readback, and the response object.
    // Shared by the single shot and every entry of `shots`, so a batch is N of exactly this.
    // On failure OutResult carries the gate's evidence when there is any.
    static bool CaptureGameShot(UGameViewportClient* GameViewport, const FString& OutPath,
        const PinWrightScreenshotUtils::FGameViewportCaptureOptions& CaptureOptions,
        const PinWrightRenderCapture::FExposurePin& Exposure,
        const PieWorldSelector::FPieContextInfo& Pie, bool bPieViewport,
        TSharedPtr<FJsonObject>& OutResult, FString& OutErrorCode)
    {
        // Before the readback, but sampled at the LIVE pose: an aimed capture (location/rotation)
        // moves the view inside CaptureGameViewportToPngFile, after this drain, so materials first
        // seen from the aimed pose are not gated here and the aimed frame gets no warm-up. The flush
        // half runs inside that call, at the last point before its three readback branches, and
        // comes back on the metadata.
        PinWrightCaptureReadiness::FReadinessResult Readiness = PinWrightCaptureReadiness::DrainBeforeReadback();
        if (Readiness.ShouldRefuseReadback())
        {
            // The job registry keeps the payload on a failed ticket, so the evidence and the reason
            // stay readable through system.job_status while the error code stays greppable.
            OutResult = MakeShared<FJsonObject>();
            PinWrightCaptureReadiness::AddReadinessFields(Readiness, OutResult);
            OutResult->SetStringField(TEXT("message"), PinWrightCaptureReadiness::MakeRefusalMessage(Readiness));
            OutErrorCode = ErrorCodes::ERR_CAPTURE_NOT_READY;
            return false;
        }

        int32 Width = 0, Height = 0;
        PinWrightScreenshotUtils::FGameViewportCaptureMetadata Metadata;
        if (!PinWrightScreenshotUtils::CaptureGameViewportToPngFile(
                OutPath, Width, Height, OutErrorCode, nullptr, &CaptureOptions, &Metadata))
        {
            return false;
        }

        auto R = MakeShared<FJsonObject>();
        R->SetNumberField(TEXT("width"),  Width);
        R->SetNumberField(TEXT("height"), Height);
        R->SetStringField(TEXT("path"),   OutPath);
        R->SetStringField(TEXT("captureSource"), TEXT("gameViewport"));
        // The captured viewport's world, so the response never names a different PIE instance.
        if (const UWorld* CapturedWorld = GameViewport->GetWorld())
        {
            R->SetStringField(TEXT("world"), CapturedWorld->GetPathName());
        }
        if (bPieViewport)
        {
            R->SetNumberField(TEXT("pieInstance"), Pie.PieInstance);
            R->SetStringField(TEXT("kind"), PieWorldSelector::ClassifyNetMode(Pie.NetMode));
        }
        R->SetBoolField(TEXT("fixedSize"), CaptureOptions.OutputSize != FIntPoint::ZeroValue);
        R->SetStringField(TEXT("captureMode"), CaptureOptions.bHideUi
            ? TEXT("sceneOnlyUiHidden")
            : (Metadata.bUsedOffscreenComposite
                ? TEXT("fixedSizeScenePlusUmg")
                : (Metadata.bUsedNativeBackBuffer
                    ? TEXT("nativeBackBuffer")
                    : TEXT("sceneOnlyFallback"))));
        R->SetBoolField(TEXT("uiHidden"), Metadata.bUiHidden);
        if (Metadata.bUiHidden)
        {
            R->SetNumberField(TEXT("hudsHidden"), Metadata.HudsHidden);
        }
        R->SetNumberField(TEXT("dpiScale"), Metadata.DpiScale);
        if (Metadata.bUsedOffscreenComposite)
        {
            // Measured per browser in the off-screen pass, so an image missing the web UI says so.
            TArray<TSharedPtr<FJsonValue>> Omitted;
            for (const FString& Type : Metadata.OmittedWidgets)
            {
                Omitted.Add(MakeShared<FJsonValueString>(Type));
            }
            R->SetArrayField(TEXT("omittedWidgets"), Omitted);
            if (Omitted.Num() > 0)
            {
                R->SetStringField(TEXT("warning"), FString::Printf(
                    TEXT("%d visible web browser view(s) (CEF) contributed no pixels to this "
                         "fixed-size composite, so web UI on screen is missing from the image. "
                         "Capture without width/height (captureMode nativeBackBuffer) to include it."),
                    Omitted.Num()));
            }
        }
        R->SetBoolField(TEXT("viewportRestored"), Metadata.bViewportRestored);

        TSharedPtr<FJsonObject> ExposureInfo = MakeShared<FJsonObject>();
        ExposureInfo->SetStringField(TEXT("mode"),
            PinWrightRenderCapture::ExposureModeKey(Exposure.Mode));
        ExposureInfo->SetBoolField(TEXT("pinRequested"), Exposure.WantsPin());
        ExposureInfo->SetBoolField(TEXT("pinned"), Metadata.bExposureApplied);
        ExposureInfo->SetBoolField(TEXT("restored"), Metadata.bExposureRestored);
        ExposureInfo->SetNumberField(TEXT("viewCount"), Metadata.ExposureViewCount);
        if (Metadata.ExposureViewCount > 0)
        {
            // Read off the drawn view (the family override the renderer received and the view
            // state's eye-adaptation readback), never echoed from the request. Same field
            // contract as the level path's viewport.exposure block.
            ExposureInfo->SetBoolField(TEXT("fixed"), Metadata.bFamilyExposureFixed);
            float AdaptedGain = 0.0f;
            const TCHAR* AdaptedSource = TEXT("readback");
            if (Metadata.bFamilyExposureFixed)
            {
                ExposureInfo->SetNumberField(TEXT("ev100"), Metadata.FamilyFixedEv100);
                AdaptedGain = PinWrightRenderCapture::Ev100ToExposureGain(Metadata.FamilyFixedEv100);
                AdaptedSource = TEXT("fixedPin");
            }
            else
            {
                AdaptedGain = Metadata.ReadbackExposureGain;
            }
            const bool bAdaptedMeasured = AdaptedGain > 0.0f;
            ExposureInfo->SetBoolField(TEXT("adaptedMeasured"), bAdaptedMeasured);
            if (bAdaptedMeasured)
            {
                ExposureInfo->SetNumberField(TEXT("adapted"), AdaptedGain);
                ExposureInfo->SetNumberField(TEXT("ev100Equivalent"),
                    PinWrightRenderCapture::ExposureGainToEv100(AdaptedGain));
                ExposureInfo->SetStringField(TEXT("adaptedSource"), AdaptedSource);
            }
            else
            {
                ExposureInfo->SetStringField(TEXT("adaptedReadbackPending"),
                    TEXT("The game viewport's view state has no completed eye-adaptation "
                         "readback yet, so no measured `adapted` / `ev100Equivalent` is "
                         "available. Let PIE draw a few frames and capture again."));
            }
        }
        if (Exposure.WantsPin())
        {
            ExposureInfo->SetNumberField(TEXT("ev100Requested"), Exposure.Ev100);
        }
        R->SetObjectField(TEXT("exposure"), ExposureInfo);
        if (Metadata.bAimRequested)
        {
            // Measured on the view the frame was drawn from; a miss already failed the capture
            // with CAPTURE_CAMERA_NOT_APPLIED.
            TSharedPtr<FJsonObject> Aim = MakeShared<FJsonObject>();
            Aim->SetBoolField(TEXT("applied"), Metadata.bAimApplied);
            Aim->SetObjectField(TEXT("location"),
                PinWrightRenderCapture::MakeVectorObject(Metadata.ViewLocation));
            Aim->SetObjectField(TEXT("rotation"),
                PinWrightRenderCapture::MakeRotatorObject(Metadata.ViewRotation));
            R->SetObjectField(TEXT("aim"), Aim);
        }
        if (Metadata.bLensMeasured)
        {
            // Read off the drawn view's projection matrix, never echoed from the request; a lens
            // that did not land already failed the capture with CAPTURE_CAMERA_NOT_APPLIED.
            TSharedPtr<FJsonObject> Lens = MakeShared<FJsonObject>();
            Lens->SetNumberField(TEXT("hfovDeg"), Metadata.MeasuredLens.HFovDeg);
            Lens->SetNumberField(TEXT("vfovDeg"), Metadata.MeasuredLens.VFovDeg);
            TSharedPtr<FJsonObject> Pp = MakeShared<FJsonObject>();
            Pp->SetNumberField(TEXT("cx"), Metadata.MeasuredLens.PrincipalPoint.X);
            Pp->SetNumberField(TEXT("cy"), Metadata.MeasuredLens.PrincipalPoint.Y);
            Lens->SetObjectField(TEXT("principalPoint"), Pp);
            Lens->SetNumberField(TEXT("viewWidth"), Metadata.ViewSize.X);
            Lens->SetNumberField(TEXT("viewHeight"), Metadata.ViewSize.Y);
            Lens->SetBoolField(TEXT("requested"), CaptureOptions.Lens.IsSet());
            if (CaptureOptions.Lens.FovDeg.IsSet())
            {
                Lens->SetNumberField(TEXT("fovRequested"), CaptureOptions.Lens.FovDeg.GetValue());
                Lens->SetStringField(TEXT("fovAxis"), PinWrightCaptureShots::FovAxisName(CaptureOptions.Lens.FovAxis));
            }
            R->SetObjectField(TEXT("lens"), Lens);
        }

        // The game/PIE path publishes no FViewportCaptureOutput, so it carries the two
        // frame-state blocks on a `viewport` object of its own: what was still compiling when
        // this readback went out, and what text the engine drew into the pixels.
        Readiness.bReadbackFlushed = Metadata.bReadbackFlushed;
        const TSharedPtr<FJsonObject> ViewportBlock = MakeShared<FJsonObject>();
        PinWrightCaptureReadiness::AddReadinessFields(Readiness, ViewportBlock);
        PinWrightOnScreenMessages::AddOnScreenMessageFields(
            PinWrightOnScreenMessages::Survey(), ViewportBlock);
        R->SetObjectField(TEXT("viewport"), ViewportBlock);
        OutResult = R;
        return true;
    }

    // A `width`/`height` pair on Obj: both or neither, inside the game-viewport bounds.
    static bool ParseSize(const TSharedPtr<FJsonObject>& Obj, FIntPoint& InOutSize, FString& OutErrMsg)
    {
        const bool bHasWidth = Obj.IsValid() && Obj->HasField(TEXT("width"));
        const bool bHasHeight = Obj.IsValid() && Obj->HasField(TEXT("height"));
        if (bHasWidth != bHasHeight)
        {
            OutErrMsg = TEXT("width and height must be supplied together, or both omitted");
            return false;
        }
        if (!bHasWidth)
        {
            return true;
        }
        double W = 0.0;
        double H = 0.0;
        Obj->TryGetNumberField(TEXT("width"), W);
        Obj->TryGetNumberField(TEXT("height"), H);
        const FIntPoint Size(static_cast<int32>(W), static_cast<int32>(H));
        const int64 RequestedPixels = static_cast<int64>(Size.X) * static_cast<int64>(Size.Y);
        if (Size.X <= 0 || Size.Y <= 0
            || Size.X > PinWrightScreenshotUtils::MaxGameViewportCaptureDimension
            || Size.Y > PinWrightScreenshotUtils::MaxGameViewportCaptureDimension
            || RequestedPixels > PinWrightScreenshotUtils::MaxGameViewportCapturePixels)
        {
            OutErrMsg = FString::Printf(TEXT("width and height must be in (0, %d] and total at most %lld pixels"),
                PinWrightScreenshotUtils::MaxGameViewportCaptureDimension,
                static_cast<long long>(PinWrightScreenshotUtils::MaxGameViewportCapturePixels));
            return false;
        }
        InOutSize = Size;
        return true;
    }

    struct FShot
    {
        FString Name;
        TOptional<FVector> Location;
        TOptional<FRotator> Rotation;
        PinWrightCaptureShots::FLensRequest Lens;
        FIntPoint Size = FIntPoint::ZeroValue;
    };
}

// ---- editor.screenshot ----
REGISTER_RPC_HANDLER("editor.screenshot", "editor", "Capture a PNG screenshot into Saved/Screenshots/. Uses the game/PIE viewport when one exists (in multi-instance PIE, the one `world` selects); otherwise falls back to the active level-editor viewport (editor only; a -game process without a game viewport answers NO_VIEWPORT). Optional paired width/height render an exact-size frame; on the game viewport this includes Slate/UMG at the requested UIScaleCurve value unless ui:false. On the game viewport, fov/fovAxis/principalPoint set the lens for the shot and the response reports the measured hfov/vfov; shots[] captures a list of poses in one call. Runs as a synchronously-completed tracked job: the response is sent after the PNG is written and carries the result plus ticket_id. Filename is sanitised against path traversal.",
    RPC_PARAMS(
        RPC_PARAM_OPT("filename", "filepath", "Output filename inside Saved/Screenshots/. Auto-generated as 'Screenshot_<timestamp>.png' when empty. The .png extension is appended if missing. Not with shots (each shot has its own `name`)."),
        RPC_PARAM_OPT("width", "number", "Exact output width in pixels. Must be supplied together with height; omit both for the live viewport size. With shots, the default for every shot."),
        RPC_PARAM_OPT("height", "number", "Exact output height in pixels. Must be supplied together with width; omit both for the live viewport size. With shots, the default for every shot."),
        RPC_PARAM_OPT("exposure", "object|number", PINWRIGHT_EXPOSURE_PARAM_DESC),
        RPC_PARAM_OPT("location", "object", "Camera location {x, y, z} for this shot only. On the game/PIE viewport it replaces the local player's view point for the capture draw (nothing persistent moves); on the Level Editor fallback it is the capture camera, restored afterwards. Omitted: the current camera's location. Not with shots."),
        RPC_PARAM_OPT("rotation", "object", "Camera rotation {pitch, yaw, roll} for this shot only, with the same scope as location. Omitted: the current camera's rotation. Not with shots."),
        RPC_PARAM_OPT("fov", "number", "Game/PIE viewport only: field of view in degrees, in (0, 180), on the axis fovAxis names, for this shot only. Written into the drawn view's projection matrix, so the camera's aspect-ratio axis constraint and letterboxing do not change it. The response's lens block reports the measured hfovDeg/vfovDeg; a miss beyond 0.01 degrees fails with CAPTURE_CAMERA_NOT_APPLIED. With shots, the default for every shot."),
        RPC_PARAM_OPT("fovAxis", "string", "Which image axis fov spans: 'horizontal', 'vertical' or 'major' (default; the longer axis, horizontal on a landscape frame)."),
        RPC_PARAM_OPT("principalPoint", "object", "Game/PIE viewport only: off-centre principal point {cx, cy} in output pixels, origin at the image's top-left corner, x right, y down (the OpenCV cx, cy; centred is width/2, height/2). Applied as an off-axis projection, so no pixels are cropped or resampled; reported back as lens.principalPoint. With shots, the default for every shot."),
        RPC_PARAM_DEF("ui", "boolean", "false: leave the game UI out of the image (no Slate/UMG composite; every local AHUD's bShowHUD is off for the capture draw and restored after it). captureMode reports sceneOnlyUiHidden. On the Level Editor fallback there is no game UI, so it changes nothing.", "true"),
        RPC_PARAM_OPT("shots", "array", "Game/PIE viewport only: capture a list of poses in one call, each an object {name?, pose, fov?, fovAxis?, principalPoint?, width?, height?}. The pose is ONE of: location/rotation; eye + target (+ up, default {0,0,1}), UE world cm; matrixWorld (4 rows of 4 numbers, translation in the last column) + convention 'blender' (Blender camera matrix_world: metres, Z-up right-handed world, camera looks down local -Z with +Y up; mapped to UE as (x, -y, z) * 100) or 'ue' (columns: camera forward, right, up in UE world; translation in cm). Top-level fov/fovAxis/principalPoint/width/height/exposure/ui apply to every shot unless the shot overrides them. Every shot is attempted; the response carries shots[] (each the single-shot result plus name and index, or error and message) and failedCount, and the job fails with the first shot's error code when any shot failed."),
        RPC_PARAM_OPT("outputFolder", "string", "With shots: write them into Saved/Screenshots/<outputFolder>/. One folder name of at most 64 letters, digits, '_' or '-'."),
        RPC_PARAM_OPT("maxShots", "integer", PINWRIGHT_MAX_SHOTS_PARAM_DESC " Here a live-size shot is costed at the game viewport's current size."),
        RPC_PARAM_OPT("world", "string", "PIE instance whose game viewport to capture, same grammar as editor.console_command: 'server', 'client', 'client:N' (1-based), 'pie:N' (raw PIEInstance). Omitted: the only PIE world, or the level-editor fallback when PIE is not running; TARGET_AMBIGUOUS when several PIE worlds run (listen server + clients). The response echoes pieInstance and kind.")
    ))
{
  using namespace PinWrightEditorScreenshot;

  if (!PinWrightRendering::RequireRenderer(Ctx))
  {
      return true;
  }

  const FString RequestedFilename = Ctx.GetString(TEXT("filename"));
  const TSharedPtr<FJsonObject> Payload = Ctx.GetRawPayload();
  FString ParseErrorCode;
  FString ParseErrorMessage;

  FIntPoint RequestedSize = FIntPoint::ZeroValue;
  if (!ParseSize(Payload, RequestedSize, ParseErrorMessage))
  {
      Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, ParseErrorMessage);
      return true;
  }

  PinWrightRenderCapture::FExposurePin Exposure;
  if (!PinWrightRenderCapture::ParseExposurePin(
          Payload, Exposure, ParseErrorCode, ParseErrorMessage))
  {
      Ctx.SendError(ParseErrorCode, ParseErrorMessage);
      return true;
  }

  TOptional<FVector> AimLocation;
  TOptional<FRotator> AimRotation;
  if (Payload.IsValid()
      && ((Payload->HasField(TEXT("location")) && !Payload->HasTypedField<EJson::Object>(TEXT("location")))
          || (Payload->HasField(TEXT("rotation")) && !Payload->HasTypedField<EJson::Object>(TEXT("rotation")))))
  {
      Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
          TEXT("location must be an object {x, y, z} and rotation an object {pitch, yaw, roll}"));
      return true;
  }
  if (Payload.IsValid() && Payload->HasField(TEXT("location")))
  {
      AimLocation = Ctx.GetVector(TEXT("location"));
  }
  if (Payload.IsValid() && Payload->HasField(TEXT("rotation")))
  {
      AimRotation = Ctx.GetRotator(TEXT("rotation"));
  }
  if ((AimLocation.IsSet() && AimLocation->ContainsNaN())
      || (AimRotation.IsSet() && AimRotation->ContainsNaN()))
  {
      Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("location and rotation must be finite"));
      return true;
  }

  PinWrightCaptureShots::FLensRequest Lens;
  if (!PinWrightCaptureShots::ParseLens(Payload, Lens, ParseErrorCode, ParseErrorMessage))
  {
      Ctx.SendError(ParseErrorCode, ParseErrorMessage);
      return true;
  }
  const bool bHideUi = !Ctx.GetBool(TEXT("ui"), true);

  // ---- shots[]: parsed whole before anything is captured, so a bad entry captures nothing ----
  const bool bShots = Payload.IsValid() && Payload->HasField(TEXT("shots"));
  TArray<FShot> Shots;
  const FString OutputFolder = Ctx.GetString(TEXT("outputFolder"));
  if (!bShots && Payload.IsValid() && (Payload->HasField(TEXT("outputFolder")) || Payload->HasField(TEXT("maxShots"))))
  {
      Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("outputFolder and maxShots apply only with shots."));
      return true;
  }
  if (bShots)
  {
      const TArray<TSharedPtr<FJsonValue>>* ShotValues = Ctx.GetArray(TEXT("shots"));
      if (!ShotValues || ShotValues->Num() == 0)
      {
          Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("shots must be a non-empty array of shot objects"));
          return true;
      }
      if (AimLocation.IsSet() || AimRotation.IsSet() || !RequestedFilename.IsEmpty())
      {
          Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
              TEXT("location, rotation and filename are per shot when shots is given: put them in each shot (pose, name)."));
          return true;
      }
      int32 MaxShots = 0;
      if (!PinWrightCameraFrame::ParseMaxShots(Payload, MaxShots, ParseErrorCode, ParseErrorMessage))
      {
          Ctx.SendError(ParseErrorCode, ParseErrorMessage);
          return true;
      }
      if (ShotValues->Num() > MaxShots)
      {
          Ctx.SendError(ErrorCodes::ERR_TOO_MANY_SHOTS, FString::Printf(
              TEXT("%d shots exceed maxShots %d. Raise maxShots (up to %d) or split the list."),
              ShotValues->Num(), MaxShots, PinWrightCameraFrame::GMaxShotsCeiling));
          return true;
      }
      if (!PinWrightCaptureShots::IsValidOutputFolder(OutputFolder))
      {
          Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
              TEXT("outputFolder '%s' must be one folder name of at most 64 letters, digits, '_' or '-'."),
              *OutputFolder));
          return true;
      }
      static const TArray<FString> ShotKeys = {
          TEXT("name"), TEXT("location"), TEXT("rotation"), TEXT("eye"), TEXT("target"), TEXT("up"),
          TEXT("matrixWorld"), TEXT("convention"), TEXT("fov"), TEXT("fovAxis"), TEXT("principalPoint"),
          TEXT("width"), TEXT("height")};
      for (int32 Index = 0; Index < ShotValues->Num(); ++Index)
      {
          const TSharedPtr<FJsonObject>* ShotObj = nullptr;
          TArray<FString> Unknown;
          FString ShotError;
          FShot& Shot = Shots.AddDefaulted_GetRef();
          Shot.Lens = Lens;
          Shot.Size = RequestedSize;
          if (!(*ShotValues)[Index].IsValid() || !(*ShotValues)[Index]->TryGetObject(ShotObj) || !ShotObj)
          {
              ShotError = TEXT("is not an object");
          }
          else if (!RejectUnknownKeys(*ShotObj, ShotKeys, Unknown, ERejectUnknownKeysMode::AllSorted))
          {
              ShotError = FString::Printf(TEXT("has unknown key(s) [%s]; valid: [%s]"),
                  *FString::Join(Unknown, TEXT(", ")), *FString::Join(ShotKeys, TEXT(", ")));
          }
          else if (PinWrightCaptureShots::ParsePose(*ShotObj, Shot.Location, Shot.Rotation, ParseErrorCode, ShotError)
              && PinWrightCaptureShots::ParseLens(*ShotObj, Shot.Lens, ParseErrorCode, ShotError)
              && ParseSize(*ShotObj, Shot.Size, ShotError))
          {
              (*ShotObj)->TryGetStringField(TEXT("name"), Shot.Name);
          }
          if (!ShotError.IsEmpty())
          {
              Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
                  FString::Printf(TEXT("shots[%d] %s"), Index, *ShotError));
              return true;
          }
      }
  }

  // The `world` selector, resolved like the ui.* runtime verbs (PieWorldSelector::ResolveGameWorld).
  // GEngine->GameViewport follows whichever PIE instance ticked or was clicked last, so in
  // multi-instance PIE it is not a choice: the selected world's own viewport is captured instead.
  const FString WorldSelector = Ctx.GetString(TEXT("world"));
  const TArray<PieWorldSelector::FPieContextInfo> PieContexts = PieWorldSelector::GatherPieContexts();
  int32 PieIndex = INDEX_NONE;
  FString WorldErrorCode;
  FString WorldErrorMessage;
  if (!PieWorldSelector::ResolveGameWorld(WorldSelector, PieContexts, PieIndex, WorldErrorCode, WorldErrorMessage))
  {
      Ctx.SendError(WorldErrorCode, WorldErrorMessage);
      return true;
  }
  PieWorldSelector::FPieContextInfo Pie;
  UGameViewportClient* PieGameViewport = nullptr;
  if (PieIndex != INDEX_NONE)
  {
      Pie = PieContexts[PieIndex];
      const FWorldContext* PieWorldContext = GEngine->GetWorldContextFromWorld(Pie.World);
      PieGameViewport = PieWorldContext ? PieWorldContext->GameViewport.Get() : nullptr;
      // An explicitly named instance with no viewport (a dedicated server) must not fall back to
      // the level editor: that is a different world than the one asked for.
      if (!PieGameViewport && !WorldSelector.TrimStartAndEnd().IsEmpty())
      {
          Ctx.SendError(ErrorCodes::ERR_NO_VIEWPORT, FString::Printf(
              TEXT("PIE world pie:%d (%s) has no game viewport to capture (a dedicated server renders none)."),
              Pie.PieInstance, PieWorldSelector::ClassifyNetMode(Pie.NetMode)));
          return true;
      }
  }

  // The lens and the shot list drive the game viewport's view; the Level Editor fallback has its
  // own camera verb for them.
  UGameViewportClient* const EntryGameViewport = PieGameViewport
      ? PieGameViewport
      : (GEngine ? GEngine->GameViewport.Get() : nullptr);
  if (!EntryGameViewport && (Lens.IsSet() || bShots))
  {
      Ctx.SendError(ErrorCodes::ERR_NO_VIEWPORT,
          TEXT("fov, fovAxis, principalPoint and shots apply to a game/PIE viewport, and none is running. "
               "Start PIE (editor.play) or a -game process, or capture the editor world with "
               "render.capture_open_level (fov, shots)."));
      return true;
  }
  if (bShots)
  {
      // The time bound camera.orbit_shots applies, on the largest shot of the list.
      FIntPoint Largest = FIntPoint::ZeroValue;
      const FIntPoint LiveSize = EntryGameViewport->Viewport ? EntryGameViewport->Viewport->GetSizeXY() : FIntPoint(1920, 1080);
      for (const FShot& Shot : Shots)
      {
          const FIntPoint Size = Shot.Size != FIntPoint::ZeroValue ? Shot.Size : LiveSize;
          Largest = FIntPoint(FMath::Max(Largest.X, Size.X), FMath::Max(Largest.Y, Size.Y));
      }
      FString CostError;
      if (!PinWrightCameraFrame::CheckShotSetCost(Shots.Num(), Largest.X, Largest.Y, false, CostError))
      {
          Ctx.SendError(ErrorCodes::ERR_TOO_MANY_SHOTS, CostError);
          return true;
      }
  }

  FString Filename;
  const FString OutPath = bShots
      ? FString()
      : PinWrightScreenshotUtils::MakeScreenshotOutputPath(RequestedFilename, TEXT("Screenshot"), FString(), Filename);

  FJobBindArgs Args;
  Args.Method = TEXT("editor.screenshot");
  Args.StartedPayload = MakeShared<FJsonObject>();
  Args.StartedPayload->SetStringField(TEXT("requested_path"), bShots
      ? FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()) / TEXT("Screenshots") / OutputFolder
      : OutPath);
  // The capture below runs inline and writes the PNG before OnComplete. Reply after it, so a
  // success response means the file is already on disk (B-editor-screenshot-returns-before-png-exists).
  Args.bCompletesInBind = true;

  Args.BindNativeDelegate =
      [OutPath, RequestedFilename, RequestedSize, Exposure, AimLocation, AimRotation, Lens, bHideUi,
       Shots, bShots, OutputFolder, Pie, PieGameViewport](FJobOnComplete OnComplete)
  {
      // Bound inside this synchronously-completed job (bCompletesInBind), so the viewport resolved
      // at handler entry is still the live one.
      UGameViewportClient* const GameViewport = PieGameViewport
          ? PieGameViewport
          : (GEngine ? GEngine->GameViewport.Get() : nullptr);
      if (!GameViewport)
      {
          // No game/PIE viewport: the editor module captures the active level-editor viewport
          // (Handlers/Editor/ScreenshotLevelFallback.h); a game process has none to fall back to.
          if (const PinWrightScreenshotLevelFallback::FCaptureFn Fallback = PinWrightScreenshotLevelFallback::Get())
          {
              Fallback(RequestedFilename, RequestedSize, Exposure, AimLocation, AimRotation, OnComplete);
          }
          else
          {
              OnComplete(false, nullptr, ErrorCodes::ERR_NO_VIEWPORT);
          }
          return;
      }
      // Game/PIE viewport active. The async FScreenshotRequest +
      // OnScreenshotCaptured delegate does not reliably fire under PIE-in-editor,
      // which left this job hung in "running" forever. Capture synchronously via
      // the shared game-viewport->PNG path (the same mechanism ui.screenshot uses
      // on this exact viewport) and complete the job in-line — no async wait, no
      // watchdog.
      PinWrightScreenshotUtils::FGameViewportCaptureOptions CaptureOptions;
      CaptureOptions.OutputSize = RequestedSize;
      CaptureOptions.bPinExposure = Exposure.WantsPin();
      CaptureOptions.ExposureEv100 = Exposure.Ev100;
      CaptureOptions.bObserveExposure =
          Exposure.Mode == PinWrightRenderCapture::EExposureRequestMode::Auto;
      CaptureOptions.AimLocation = AimLocation;
      CaptureOptions.AimRotation = AimRotation;
      CaptureOptions.Lens = Lens;
      CaptureOptions.bHideUi = bHideUi;
      CaptureOptions.GameViewport = GameViewport;
      const bool bPieViewport = Pie.World && PieGameViewport;

      if (!bShots)
      {
          TSharedPtr<FJsonObject> Result;
          FString ErrorCode;
          const bool bOk = PinWrightEditorScreenshot::CaptureGameShot(
              GameViewport, OutPath, CaptureOptions, Exposure, Pie, bPieViewport, Result, ErrorCode);
          OnComplete(bOk, Result, ErrorCode);
          return;
      }

      // Every shot is attempted, so one bad pose does not cost the rest of a review set.
      TArray<TSharedPtr<FJsonValue>> ShotResults;
      FString FirstError;
      int32 Failed = 0;
      for (int32 Index = 0; Index < Shots.Num(); ++Index)
      {
          const PinWrightEditorScreenshot::FShot& Shot = Shots[Index];
          PinWrightScreenshotUtils::FGameViewportCaptureOptions ShotOptions = CaptureOptions;
          ShotOptions.OutputSize = Shot.Size;
          ShotOptions.AimLocation = Shot.Location;
          ShotOptions.AimRotation = Shot.Rotation;
          ShotOptions.Lens = Shot.Lens;
          FString ShotFilename;
          const FString ShotPath = PinWrightScreenshotUtils::MakeScreenshotOutputPath(Shot.Name,
              FString::Printf(TEXT("Shot_%03d"), Index), OutputFolder, ShotFilename);
          TSharedPtr<FJsonObject> Result;
          FString ErrorCode;
          if (!PinWrightEditorScreenshot::CaptureGameShot(
                  GameViewport, ShotPath, ShotOptions, Exposure, Pie, bPieViewport, Result, ErrorCode))
          {
              ++Failed;
              FirstError = FirstError.IsEmpty() ? ErrorCode : FirstError;
              if (!Result.IsValid())
              {
                  Result = MakeShared<FJsonObject>();
              }
              Result->SetStringField(TEXT("error"), ErrorCode);
              Result->SetStringField(TEXT("requestedPath"), ShotPath);
          }
          Result->SetNumberField(TEXT("index"), Index);
          Result->SetStringField(TEXT("name"), Shot.Name.IsEmpty() ? FPaths::GetBaseFilename(ShotFilename) : Shot.Name);
          ShotResults.Add(MakeShared<FJsonValueObject>(Result));
      }
      TSharedPtr<FJsonObject> Combined = MakeShared<FJsonObject>();
      Combined->SetArrayField(TEXT("shots"), ShotResults);
      Combined->SetNumberField(TEXT("shotCount"), Shots.Num());
      Combined->SetNumberField(TEXT("failedCount"), Failed);
      Combined->SetStringField(TEXT("captureSource"), TEXT("gameViewport"));
      Combined->SetStringField(TEXT("outputFolder"),
          FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()) / TEXT("Screenshots") / OutputFolder);
      OnComplete(Failed == 0, Combined, FirstError);
  };
  Ctx.StartJob(Args);
  return true;
}
