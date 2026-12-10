// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Handlers/Render/CaptureShots.h"

#include "Dom/JsonValue.h"
#include "Math/RotationMatrix.h"

namespace PinWrightCaptureShots
{
    namespace
    {
        bool PwShotsReadVector(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Field, FVector& Out,
            FString& OutErrMsg)
        {
            const TSharedPtr<FJsonObject>* Vec = nullptr;
            double X = 0.0, Y = 0.0, Z = 0.0;
            if (!Obj->TryGetObjectField(Field, Vec) || !Vec
                || !(*Vec)->TryGetNumberField(TEXT("x"), X) || !(*Vec)->TryGetNumberField(TEXT("y"), Y)
                || !(*Vec)->TryGetNumberField(TEXT("z"), Z)
                || !FMath::IsFinite(X) || !FMath::IsFinite(Y) || !FMath::IsFinite(Z))
            {
                OutErrMsg = FString::Printf(TEXT("'%s' must be an object {x, y, z} of finite numbers."), Field);
                return false;
            }
            Out = FVector(X, Y, Z);
            return true;
        }

        bool PwShotsReadRotator(const TSharedPtr<FJsonObject>& Obj, FRotator& Out, FString& OutErrMsg)
        {
            const TSharedPtr<FJsonObject>* Rot = nullptr;
            double Pitch = 0.0, Yaw = 0.0, Roll = 0.0;
            if (!Obj->TryGetObjectField(TEXT("rotation"), Rot) || !Rot)
            {
                OutErrMsg = TEXT("'rotation' must be an object {pitch, yaw, roll}.");
                return false;
            }
            // Missing components are 0, as on the single-shot `rotation` parameter.
            (*Rot)->TryGetNumberField(TEXT("pitch"), Pitch);
            (*Rot)->TryGetNumberField(TEXT("yaw"), Yaw);
            (*Rot)->TryGetNumberField(TEXT("roll"), Roll);
            if (!FMath::IsFinite(Pitch) || !FMath::IsFinite(Yaw) || !FMath::IsFinite(Roll))
            {
                OutErrMsg = TEXT("'rotation' must be finite.");
                return false;
            }
            Out = FRotator(Pitch, Yaw, Roll);
            return true;
        }
    }

    bool ParseLens(const TSharedPtr<FJsonObject>& Obj, FLensRequest& InOut, FString& OutErrCode,
        FString& OutErrMsg)
    {
        OutErrCode = ErrorCodes::ERR_INVALID_ARGUMENT;
        if (!Obj.IsValid())
        {
            return true;
        }
        if (Obj->HasField(TEXT("fov")))
        {
            double Fov = 0.0;
            if (!Obj->TryGetNumberField(TEXT("fov"), Fov) || !(Fov > 0.0 && Fov < 180.0))
            {
                OutErrMsg = TEXT("'fov' must be a number of degrees in (0, 180).");
                return false;
            }
            InOut.FovDeg = Fov;
        }
        if (Obj->HasField(TEXT("fovAxis")))
        {
            FString Axis;
            Obj->TryGetStringField(TEXT("fovAxis"), Axis);
            Axis = Axis.ToLower();
            if (Axis == TEXT("horizontal")) { InOut.FovAxis = EFovAxis::Horizontal; }
            else if (Axis == TEXT("vertical")) { InOut.FovAxis = EFovAxis::Vertical; }
            else if (Axis == TEXT("major")) { InOut.FovAxis = EFovAxis::Major; }
            else
            {
                OutErrMsg = TEXT("'fovAxis' must be 'horizontal', 'vertical' or 'major'.");
                return false;
            }
        }
        if (Obj->HasField(TEXT("principalPoint")))
        {
            const TSharedPtr<FJsonObject>* Pp = nullptr;
            double Cx = 0.0, Cy = 0.0;
            if (!Obj->TryGetObjectField(TEXT("principalPoint"), Pp) || !Pp
                || !(*Pp)->TryGetNumberField(TEXT("cx"), Cx) || !(*Pp)->TryGetNumberField(TEXT("cy"), Cy)
                || !FMath::IsFinite(Cx) || !FMath::IsFinite(Cy))
            {
                OutErrMsg = TEXT("'principalPoint' must be an object {cx, cy} in output pixels.");
                return false;
            }
            InOut.PrincipalPoint = FVector2D(Cx, Cy);
        }
        return true;
    }

    bool LookAtRotation(const FVector& Eye, const FVector& Target, const FVector& Up, FRotator& OutRotation)
    {
        const FVector Forward = Target - Eye;
        if (Forward.IsNearlyZero() || Up.IsNearlyZero()
            || FVector::CrossProduct(Forward.GetUnsafeNormal(), Up.GetUnsafeNormal()).IsNearlyZero(1e-6))
        {
            return false;
        }
        OutRotation = FRotationMatrix::MakeFromXZ(Forward, Up).Rotator();
        return true;
    }

    bool MatrixWorldToPose(const double Rows[4][4], const FString& Convention, FVector& OutLocation,
        FRotator& OutRotation, FString& OutErr)
    {
        const auto Column = [&Rows](int32 C) { return FVector(Rows[0][C], Rows[1][C], Rows[2][C]); };
        FVector Forward;
        FVector Up;
        if (Convention.Equals(TEXT("blender"), ESearchCase::IgnoreCase))
        {
            // Blender world is right-handed with Y north; UE mirrors Y and works in centimetres.
            const auto ToUe = [](const FVector& V) { return FVector(V.X, -V.Y, V.Z); };
            Forward = ToUe(-Column(2));
            Up = ToUe(Column(1));
            OutLocation = ToUe(Column(3)) * 100.0;
        }
        else if (Convention.Equals(TEXT("ue"), ESearchCase::IgnoreCase))
        {
            Forward = Column(0);
            Up = Column(2);
            OutLocation = Column(3);
        }
        else
        {
            OutErr = FString::Printf(TEXT("Unknown convention '%s'. Valid: blender, ue."), *Convention);
            return false;
        }
        if (OutLocation.ContainsNaN()
            || !LookAtRotation(FVector::ZeroVector, Forward, Up, OutRotation))
        {
            OutErr = TEXT("matrixWorld has a degenerate or non-finite camera basis.");
            return false;
        }
        return true;
    }

    bool ParsePose(const TSharedPtr<FJsonObject>& Obj, TOptional<FVector>& OutLocation,
        TOptional<FRotator>& OutRotation, FString& OutErrCode, FString& OutErrMsg)
    {
        OutErrCode = ErrorCodes::ERR_INVALID_ARGUMENT;
        OutLocation.Reset();
        OutRotation.Reset();
        if (!Obj.IsValid())
        {
            return true;
        }
        const bool bDirect = Obj->HasField(TEXT("location")) || Obj->HasField(TEXT("rotation"));
        const bool bLookAt = Obj->HasField(TEXT("eye")) || Obj->HasField(TEXT("target")) || Obj->HasField(TEXT("up"));
        const bool bMatrix = Obj->HasField(TEXT("matrixWorld")) || Obj->HasField(TEXT("convention"));
        if (static_cast<int32>(bDirect) + static_cast<int32>(bLookAt) + static_cast<int32>(bMatrix) > 1)
        {
            OutErrMsg = TEXT("Give the pose ONE way: location/rotation, eye/target(/up), or matrixWorld/convention.");
            return false;
        }

        if (bLookAt)
        {
            FVector Eye, Target, Up(0.0, 0.0, 1.0);
            if (!PwShotsReadVector(Obj, TEXT("eye"), Eye, OutErrMsg)
                || !PwShotsReadVector(Obj, TEXT("target"), Target, OutErrMsg)
                || (Obj->HasField(TEXT("up")) && !PwShotsReadVector(Obj, TEXT("up"), Up, OutErrMsg)))
            {
                return false;
            }
            FRotator Rotation;
            if (!LookAtRotation(Eye, Target, Up, Rotation))
            {
                OutErrMsg = TEXT("eye and target must differ, and the view direction must not be parallel to up.");
                return false;
            }
            OutLocation = Eye;
            OutRotation = Rotation;
            return true;
        }

        if (bMatrix)
        {
            FString Convention;
            const TArray<TSharedPtr<FJsonValue>>* RowValues = nullptr;
            if (!Obj->TryGetStringField(TEXT("convention"), Convention) || Convention.IsEmpty())
            {
                OutErrMsg = TEXT("matrixWorld needs 'convention': 'blender' or 'ue'.");
                return false;
            }
            double Rows[4][4] = {};
            bool bShapeOk = Obj->TryGetArrayField(TEXT("matrixWorld"), RowValues) && RowValues
                && RowValues->Num() == 4;
            for (int32 R = 0; bShapeOk && R < 4; ++R)
            {
                const TArray<TSharedPtr<FJsonValue>>* Row = nullptr;
                bShapeOk = (*RowValues)[R].IsValid() && (*RowValues)[R]->TryGetArray(Row) && Row && Row->Num() == 4;
                for (int32 C = 0; bShapeOk && C < 4; ++C)
                {
                    bShapeOk = (*Row)[C].IsValid() && (*Row)[C]->TryGetNumber(Rows[R][C]) && FMath::IsFinite(Rows[R][C]);
                }
            }
            if (!bShapeOk)
            {
                OutErrMsg = TEXT("'matrixWorld' must be 4 rows of 4 finite numbers, translation in the last column.");
                return false;
            }
            FVector Location;
            FRotator Rotation;
            if (!MatrixWorldToPose(Rows, Convention, Location, Rotation, OutErrMsg))
            {
                return false;
            }
            OutLocation = Location;
            OutRotation = Rotation;
            return true;
        }

        if (Obj->HasField(TEXT("location")))
        {
            FVector Location;
            if (!PwShotsReadVector(Obj, TEXT("location"), Location, OutErrMsg))
            {
                return false;
            }
            OutLocation = Location;
        }
        if (Obj->HasField(TEXT("rotation")))
        {
            FRotator Rotation;
            if (!PwShotsReadRotator(Obj, Rotation, OutErrMsg))
            {
                return false;
            }
            OutRotation = Rotation;
        }
        return true;
    }

    void ResolveTangents(const FLensRequest& Lens, double Width, double Height, double& InOutTanX,
        double& InOutTanY)
    {
        if (!Lens.FovDeg.IsSet() || Width <= 0.0 || Height <= 0.0)
        {
            return;
        }
        const double Tan = FMath::Tan(FMath::DegreesToRadians(Lens.FovDeg.GetValue()) * 0.5);
        const bool bHorizontal = Lens.FovAxis == EFovAxis::Horizontal
            || (Lens.FovAxis == EFovAxis::Major && Width >= Height);
        InOutTanX = bHorizontal ? Tan : Tan * Width / Height;
        InOutTanY = bHorizontal ? Tan * Height / Width : Tan;
    }

    bool ApplyLensToProjection(FMatrix& InOutProjection, const FLensRequest& Lens, int32 Width, int32 Height)
    {
        // A perspective matrix carries w = view depth (M[2][3] == 1, M[3][3] == 0).
        if (InOutProjection.M[3][3] != 0.0 || Width <= 0 || Height <= 0
            || InOutProjection.M[0][0] == 0.0 || InOutProjection.M[1][1] == 0.0)
        {
            return false;
        }
        double TanX = 1.0 / InOutProjection.M[0][0];
        double TanY = 1.0 / InOutProjection.M[1][1];
        ResolveTangents(Lens, Width, Height, TanX, TanY);
        InOutProjection.M[0][0] = 1.0 / TanX;
        InOutProjection.M[1][1] = 1.0 / TanY;
        if (Lens.PrincipalPoint.IsSet())
        {
            // ndc = x / (z tan) + M[2][0]; pixel x = (ndc + 1) / 2 * W, pixel y = (1 - ndc) / 2 * H.
            InOutProjection.M[2][0] = 2.0 * Lens.PrincipalPoint->X / Width - 1.0;
            InOutProjection.M[2][1] = 1.0 - 2.0 * Lens.PrincipalPoint->Y / Height;
        }
        return true;
    }

    FMeasuredLens MeasureLens(const FMatrix& Projection, int32 Width, int32 Height)
    {
        FMeasuredLens Out;
        if (Projection.M[0][0] != 0.0 && Projection.M[1][1] != 0.0)
        {
            Out.HFovDeg = FMath::RadiansToDegrees(2.0 * FMath::Atan(1.0 / Projection.M[0][0]));
            Out.VFovDeg = FMath::RadiansToDegrees(2.0 * FMath::Atan(1.0 / Projection.M[1][1]));
        }
        Out.PrincipalPoint = FVector2D((Projection.M[2][0] + 1.0) * 0.5 * Width,
            (1.0 - Projection.M[2][1]) * 0.5 * Height);
        return Out;
    }

    bool LensMatches(const FLensRequest& Lens, const FMeasuredLens& Measured, int32 Width, int32 Height)
    {
        if (Lens.FovDeg.IsSet())
        {
            const bool bHorizontal = Lens.FovAxis == EFovAxis::Horizontal
                || (Lens.FovAxis == EFovAxis::Major && Width >= Height);
            const double Got = bHorizontal ? Measured.HFovDeg : Measured.VFovDeg;
            if (FMath::Abs(Got - Lens.FovDeg.GetValue()) > 0.01)
            {
                return false;
            }
        }
        return !Lens.PrincipalPoint.IsSet()
            || FVector2D::Distance(Measured.PrincipalPoint, Lens.PrincipalPoint.GetValue()) <= 0.01;
    }

    FString FovAxisName(EFovAxis Axis)
    {
        switch (Axis)
        {
        case EFovAxis::Horizontal: return TEXT("horizontal");
        case EFovAxis::Vertical: return TEXT("vertical");
        default: return TEXT("major");
        }
    }

    bool IsValidOutputFolder(const FString& Folder)
    {
        if (Folder.Len() > 64)
        {
            return false;
        }
        for (const TCHAR C : Folder)
        {
            if (!FChar::IsAlnum(C) && C != TEXT('_') && C != TEXT('-'))
            {
                return false;
            }
        }
        return true;
    }
}
