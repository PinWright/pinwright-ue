// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Handlers/ErrorCodes.h"

// Shot lists for the multi-shot capture verbs, in the runtime module so editor.screenshot (game-safe,
// it captures PIE and -game) and the editor-only render.capture_open_level share one parser.
//
//  * PinWrightCameraFrame: the `maxShots` budget and the shot-set cost bound. Moved here unchanged
//    from the editor module's CameraShotPlanUtils.h, which includes this header, so camera.orbit_shots
//    and its siblings keep calling them under the same names.
//  * PinWrightCaptureShots: one camera pose from location+rotation, eye+target(+up) or a
//    matrixWorld with its convention; the lens request (fov, fovAxis, principalPoint) and the pure
//    projection maths that applies and measures it; the `outputFolder` rule.

// The `maxShots` parameter's wire description, shared by the four multi-shot verbs so the budget
// means one thing everywhere (board F-multi-shot-ceiling-not-settable).
#define PINWRIGHT_MAX_SHOTS_PARAM_DESC \
    "Shot budget for this call: a plan larger than this is REFUSED with TOO_MANY_SHOTS before " \
    "anything is captured, never truncated. Default 24 (the bound these verbs have always had); " \
    "accepted up to 360. Binds on the total shot count, so on a verb with a time axis it is " \
    "instants x cameras. Cost is bounded separately: a set whose PREDICTED time (draws x (0.2 s " \
    "+ 0.112 s per megapixel), one draw per shot, two when subject coverage is measured, plus " \
    "one warm-up) exceeds 90 s is also refused with TOO_MANY_SHOTS, naming the predicted seconds, " \
    "because a call that outlives the 120 s response timeout keeps running with nobody " \
    "receiving its result. So size, not only count, decides how long a set can be. Each set " \
    "publishes its measured cost as poseSet.msPerShot. The value in force is echoed as " \
    "poseSet.maxPosesPerCall."

namespace PinWrightCameraFrame
{
    // DEFAULT shot budget per multi-shot call, and the value `maxShots` takes when omitted.
    //
    // THE BASIS, stated so the next person can argue it (board F-multi-shot-ceiling-not-settable).
    // 24 has no derivation: it is what camera.orbit_shots shipped with, kept as the default so no
    // existing call shape moves. What IS on record:
    //   * the viewport-resize assert class (FViewport::GetHitProxy, ProxyMap.Num() ==
    //     TestSizeX * TestSizeY) is driven by the capture SIZE VARYING, not by the shot count, and
    //     FPoseListCaptureRequest makes the size set-level, so a longer set at one size adds no new
    //     instance of it (48 back-to-back constant-size cycles ran clean, F-animated-capture-verbs);
    //   * the measured per-shot cost: 24 shots of a cube at 256 px took 4.84 s of wall time,
    //     ~0.2 s/shot including the warm-up and control frames
    //     (PinWright.camera.orbit_shots.OrbitSetStillAllowsTwentyFour, Linux Vulkan offscreen,
    //     2026-10-01). Every set now publishes its own cost as poseSet.msPerShot, so the number can
    //     be re-measured on any scene instead of inherited.
    constexpr int32 GMaxOrbitShots = 24;

    // HARD ceiling on a caller's `maxShots`: a one-degree turntable. This bounds the COUNT (files
    // written, response size), NOT the time - shot count alone cannot, because size goes up to
    // GMaxCaptureDimension and coverage doubles the draws. Time is bounded by CheckShotSetCost
    // below, on the cost driver, as §9 of docs/rpc-design.md requires. Above this a set is
    // refused with TOO_MANY_SHOTS.
    constexpr int32 GMaxShotsCeiling = 360;

    // Reads the optional `maxShots` budget: GMaxOrbitShots when absent, otherwise a whole number in
    // [1, GMaxShotsCeiling]. False with the error pair on anything else, so a typo is refused
    // rather than quietly falling back to the default.
    inline bool ParseMaxShots(const TSharedPtr<FJsonObject>& Payload, int32& OutMaxShots,
        FString& OutErrCode, FString& OutErrMsg)
    {
        OutMaxShots = GMaxOrbitShots;
        if (!Payload.IsValid() || !Payload->HasField(TEXT("maxShots")))
        {
            return true;
        }
        double Value = 0.0;
        if (!Payload->TryGetNumberField(TEXT("maxShots"), Value) || !FMath::IsFinite(Value) ||
            Value != FMath::FloorToDouble(Value) || Value < 1.0)
        {
            OutErrCode = ErrorCodes::ERR_INVALID_ARGUMENT;
            OutErrMsg = TEXT("maxShots must be a whole number of at least 1");
            return false;
        }
        if (Value > GMaxShotsCeiling)
        {
            OutErrCode = ErrorCodes::ERR_TOO_MANY_SHOTS;
            OutErrMsg = FString::Printf(
                TEXT("maxShots %.0f exceeds the hard ceiling of %d shots per call. Split the set."),
                Value, GMaxShotsCeiling);
            return false;
        }
        OutMaxShots = static_cast<int32>(Value);
        return true;
    }

    // The cost model the time bound is derived from (docs/rpc-design.md §9: bound a synchronous
    // verb on its cost driver, derive the bound from the response timeout, and state the predicted
    // cost in the refusal). Per DRAW = one camera move, frame, readback and PNG write:
    //   * GMeasuredSecondsPerDraw: 24 shots of a cube at 256 px took 4.84 s end to end, warm-up
    //     and control frames included, with no coverage draw (GMaxOrbitShots comment above);
    //   * GMeasuredSecondsPerMegapixel: the readback + PNG-encode term, borrowed from the slowest
    //     figure on record for that work (render.capture_ortho_tiles, OrthoTileCaptureUtils.h).
    // A measured subject coverage is a second full CaptureFrame per shot (PoseListCapture.cpp), so
    // it doubles the shot draws; the set's full-size warm-up frame (bWarmupShot, default on) is one
    // more draw, which is what dominates a few shots at a huge size.
    // ponytail: two-term linear model from two measurements on light scenes; a heavy subject can
    // run slower. Re-fit from poseSet.msPerShot if real sets start outliving the timeout.
    constexpr double GMeasuredSecondsPerDraw = 0.2;
    constexpr double GMeasuredSecondsPerMegapixel = 0.112;
    // 90 of the transport's 120 s response timeout: the rest is editor open, rig apply and
    // response encoding, which a set's own elapsedMs does not include.
    constexpr double GShotSetSecondsBudget = 90.0;

    inline int32 ShotSetDraws(int32 Shots, bool bMeasureCoverage)
    {
        return Shots * (bMeasureCoverage ? 2 : 1) + 1;
    }

    inline double PredictShotSetSeconds(int32 Shots, int32 Width, int32 Height, bool bMeasureCoverage)
    {
        const double Megapixels = static_cast<double>(Width) * static_cast<double>(Height) / 1048576.0;
        return static_cast<double>(ShotSetDraws(Shots, bMeasureCoverage)) *
            (GMeasuredSecondsPerDraw + Megapixels * GMeasuredSecondsPerMegapixel);
    }

    // The time bound every multi-shot verb applies once its plan and size are known, before
    // anything is opened or captured. False with the TOO_MANY_SHOTS message (predicted seconds
    // included) when the set would outlive the budget. bMeasureCoverage is whether a reference
    // draw will be PAID, not merely whether the flag is set.
    inline bool CheckShotSetCost(int32 Shots, int32 Width, int32 Height, bool bMeasureCoverage,
        FString& OutErrMsg)
    {
        const double Predicted = PredictShotSetSeconds(Shots, Width, Height, bMeasureCoverage);
        if (Predicted <= GShotSetSecondsBudget)
        {
            return true;
        }
        OutErrMsg = FString::Printf(
            TEXT("%d shots at %d x %d px%s are predicted to take ~%.0f s (%d draws incl. warm-up x (%.1f s + %.3f s/MP)), ")
            TEXT("over the %.0f s budget that keeps this synchronous call inside the 120 s response timeout. ")
            TEXT("Nothing was captured. Lower width/height%s, or split the set across calls."),
            Shots, Width, Height, bMeasureCoverage ? TEXT(" with subject coverage") : TEXT(""),
            Predicted, ShotSetDraws(Shots, bMeasureCoverage), GMeasuredSecondsPerDraw,
            GMeasuredSecondsPerMegapixel, GShotSetSecondsBudget,
            bMeasureCoverage ? TEXT(", pass measureCoverage:false") : TEXT(""));
        return false;
    }

}

namespace PinWrightCaptureShots
{
    // Which image axis `fov` spans. Major is the longer axis (horizontal on a landscape frame).
    enum class EFovAxis : uint8 { Horizontal, Vertical, Major };

    // A per-capture lens. Unset halves leave the player camera's projection alone.
    struct FLensRequest
    {
        TOptional<double> FovDeg;
        EFovAxis FovAxis = EFovAxis::Major;
        // Principal point in output pixels, origin at the image's top-left corner, x right, y down
        // (the OpenCV cx, cy). Centred is (width / 2, height / 2).
        TOptional<FVector2D> PrincipalPoint;

        bool IsSet() const { return FovDeg.IsSet() || PrincipalPoint.IsSet(); }
    };

    // The lens a drawn view actually carried, read off its projection matrix.
    struct FMeasuredLens
    {
        double HFovDeg = 0.0;
        double VFovDeg = 0.0;
        FVector2D PrincipalPoint = FVector2D::ZeroVector;
    };

    // Reads `fov`, `fovAxis` and `principalPoint` from Obj into InOut, leaving fields Obj does not
    // carry untouched (so a shot can override set-level defaults). False with INVALID_ARGUMENT on a
    // malformed value.
    PINWRIGHTRUNTIME_API bool ParseLens(const TSharedPtr<FJsonObject>& Obj, FLensRequest& InOut,
        FString& OutErrCode, FString& OutErrMsg);

    // One camera pose from exactly one of three spellings:
    //   location {x,y,z} and/or rotation {pitch,yaw,roll}: UE world, cm, degrees (unset halves stay unset);
    //   eye {x,y,z} + target {x,y,z} (+ up, default {0,0,1}): UE world, cm;
    //   matrixWorld (4 rows of 4 numbers, translation in the last column) + convention:
    //     "blender": Blender camera matrix_world - metres, right-handed Z-up world, the camera looks
    //       down its local -Z with +Y up; mapped to UE as (x, -y, z) * 100;
    //     "ue": columns are the camera's forward (X), right (Y) and up (Z) in UE world, translation in cm.
    PINWRIGHTRUNTIME_API bool ParsePose(const TSharedPtr<FJsonObject>& Obj, TOptional<FVector>& OutLocation,
        TOptional<FRotator>& OutRotation, FString& OutErrCode, FString& OutErrMsg);

    // Rotation that looks from Eye at Target with Up as the roll reference. False when Eye == Target
    // or the view direction is parallel to Up.
    PINWRIGHTRUNTIME_API bool LookAtRotation(const FVector& Eye, const FVector& Target, const FVector& Up,
        FRotator& OutRotation);

    // Pose from a 4x4 world matrix (Rows[r][c], translation in column 3). False on an unknown
    // convention or a degenerate basis.
    PINWRIGHTRUNTIME_API bool MatrixWorldToPose(const double Rows[4][4], const FString& Convention,
        FVector& OutLocation, FRotator& OutRotation, FString& OutErr);

    // Frustum half-angle tangents for a W x H view. InOut carry the current projection's values and
    // are replaced only where the lens sets them.
    PINWRIGHTRUNTIME_API void ResolveTangents(const FLensRequest& Lens, double Width, double Height,
        double& InOutTanX, double& InOutTanY);

    // Rewrites a perspective projection matrix (UE row-vector convention) so a W x H view draws the
    // requested lens: the half-angle terms from ResolveTangents and the principal-point shift.
    // Leaves near-plane terms untouched. False (matrix unchanged) for an orthographic matrix.
    PINWRIGHTRUNTIME_API bool ApplyLensToProjection(FMatrix& InOutProjection, const FLensRequest& Lens,
        int32 Width, int32 Height);

    // Reads the lens back off a perspective projection matrix for a W x H view.
    PINWRIGHTRUNTIME_API FMeasuredLens MeasureLens(const FMatrix& Projection, int32 Width, int32 Height);

    // True when Measured honours Lens: the requested fov on its axis within 0.01 degrees, and the
    // principal point within 0.01 px.
    PINWRIGHTRUNTIME_API bool LensMatches(const FLensRequest& Lens, const FMeasuredLens& Measured,
        int32 Width, int32 Height);

    PINWRIGHTRUNTIME_API FString FovAxisName(EFovAxis Axis);

    // `outputFolder`: one folder name of at most 64 letters, digits, '_' or '-' (empty is valid and
    // means "no subfolder"). Same rule as camera.orbit_shots.
    PINWRIGHTRUNTIME_API bool IsValidOutputFolder(const FString& Folder);
}
