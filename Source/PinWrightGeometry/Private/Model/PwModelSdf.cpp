// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Model/PwModelSdf.h"

#include <limits>

#include "Algo/BinarySearch.h"
#include "Async/ParallelFor.h"
#include "Dom/JsonObject.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "DynamicMesh/MeshNormals.h"
#include "DynamicMesh/MeshTransforms.h"
#include "MeshConstraints.h"
#include "MeshSimplification.h"
#include "DynamicMesh/DynamicMeshAABBTree3.h"
#include "Distance/DistPoint3Triangle3.h"
#include "Intersection/IntrTriangle3Triangle3.h"
#include "Spatial/SpatialInterfaces.h"
#include "UDynamicMesh.h"

#include "Handlers/ErrorCodes.h"
#include "Model/PwModelDiagnostic.h"
#include "PwSource/PwDiagnostic.h"
#include "PwSource/PwValueRead.h"

// Named namespace rather than anonymous: this module builds with bUseUnity = true.
DEFINE_LOG_CATEGORY_STATIC(LogPwModelSdf, Log, All);

namespace PwModelSdfPrivate
{
using namespace UE::Geometry;
using GeometryOps::FOpResult;

// ---------------------------------------------------------------------------
// Vocabulary
// ---------------------------------------------------------------------------

const TCHAR* const FieldSuffixes[] = { TEXT(""), TEXT("_plane"), TEXT("_points"), TEXT("_grid") };

FPwModelParamSpec Param(const TCHAR* Name, EPwModelParamType Type, const TCHAR* Default, const TCHAR* Description,
                        bool bRequired = false)
{
    FPwModelParamSpec Spec;
    Spec.Name = Name;
    Spec.Type = Type;
    Spec.Default = Default;
    Spec.Description = Description;
    Spec.bRequired = bRequired;
    return Spec;
}

FPwModelParamSpec Param(const TCHAR* Name, EPwModelParamType Type, const TCHAR* Default, const TCHAR* Description,
                        bool bRequired, TArray<FString> AllowedValues)
{
    FPwModelParamSpec Spec = Param(Name, Type, Default, Description, bRequired);
    Spec.AllowedValues = MoveTemp(AllowedValues);
    return Spec;
}

FPwModelOpSpec SdfOp(const TCHAR* Name, const TCHAR* Description, TArray<FPwModelParamSpec> Params)
{
    FPwModelOpSpec Spec;
    Spec.Name = Name;
    Spec.Context = EPwModelOpContext::Sdf;
    Spec.Description = Description;
    Spec.Params = MoveTemp(Params);
    return Spec;
}

const TCHAR* const OutlineText =
    TEXT("Closed polygon [(x, y), ...] in the sdf's X-Y plane, at least 3 points, either winding; the last point joins the first. Inside is the even-odd fill.");

// How many of a field slot's four spellings the statement wrote.
int32 CountSlot(const FPwOp& Op, const TCHAR* Slot)
{
    int32 Count = 0;
    for (const TCHAR* Suffix : FieldSuffixes)
    {
        Count += Op.Params.Contains(FString(Slot) + Suffix) ? 1 : 0;
    }
    return Count;
}

// The first written spelling of a slot, for anchoring a diagnostic.
const FPwValue* FirstSpelling(const FPwOp& Op, const TCHAR* Slot)
{
    for (const TCHAR* Suffix : FieldSuffixes)
    {
        if (const FPwValue* Value = Op.Params.Find(FString(Slot) + Suffix))
        {
            return Value;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Fields
// ---------------------------------------------------------------------------

struct FGrid
{
    int32 Rows = 0;
    int32 Cols = 0;
    double X0 = 0.0;
    double Y0 = 0.0;
    double Cell = 1.0;
    TArray<double> Values; // row-major, row index along +Y, column along +X

    double Eval(double X, double Y) const
    {
        // Bilinear, coordinates clamped to the grid: samples outside take the edge value.
        const double CX = FMath::Clamp((X - X0) / Cell, 0.0, double(Cols - 1));
        const double CY = FMath::Clamp((Y - Y0) / Cell, 0.0, double(Rows - 1));
        const int32 C0 = FMath::Min(int32(CX), Cols - 1);
        const int32 R0 = FMath::Min(int32(CY), Rows - 1);
        const int32 C1 = FMath::Min(C0 + 1, Cols - 1);
        const int32 R1 = FMath::Min(R0 + 1, Rows - 1);
        const double TX = CX - C0;
        const double TY = CY - R0;
        const double A = FMath::Lerp(Values[R0 * Cols + C0], Values[R0 * Cols + C1], TX);
        const double B = FMath::Lerp(Values[R1 * Cols + C0], Values[R1 * Cols + C1], TX);
        return FMath::Lerp(A, B, TY);
    }
};

// Inverse-distance weights are 1 / max(d^2, IdwFloor): the distance is floored at 0.1 units.
constexpr double IdwFloor = 0.01;

struct FField
{
    enum class EType : uint8 { Absent, Constant, Plane, Points, Grid };
    EType Type = EType::Absent;
    double C = 0.0;
    FVector3d Plane = FVector3d::ZeroVector; // z0, gx, gy
    TArray<FVector3d> Points;
    TSharedPtr<FGrid> Grid;

    bool IsSet() const { return Type != EType::Absent; }

    double Eval(double X, double Y) const
    {
        switch (Type)
        {
        case EType::Constant: return C;
        case EType::Plane:    return Plane.X + Plane.Y * X + Plane.Z * Y;
        case EType::Grid:     return Grid->Eval(X, Y);
        case EType::Points:
        {
            double WSum = 0.0;
            double VSum = 0.0;
            for (const FVector3d& P : Points)
            {
                const double W = 1.0 / FMath::Max(FMath::Square(X - P.X) + FMath::Square(Y - P.Y), IdwFloor);
                WSum += W;
                VSum += W * P.Z;
            }
            return VSum / WSum;
        }
        default: return 0.0;
        }
    }
};

struct FOutline
{
    TArray<FVector2d> P;

    static double SegmentDistSq(double X, double Y, const FVector2d& A, const FVector2d& B)
    {
        const double DX = B.X - A.X;
        const double DY = B.Y - A.Y;
        const double L2 = DX * DX + DY * DY;
        const double T = L2 > 0.0 ? FMath::Clamp(((X - A.X) * DX + (Y - A.Y) * DY) / L2, 0.0, 1.0) : 0.0;
        return FMath::Square(X - (A.X + T * DX)) + FMath::Square(Y - (A.Y + T * DY));
    }

    // Distance to the boundary, positive inside (even-odd), negative outside. With PerPoint (one
    // value per point) also returns that value interpolated along the nearest segment.
    double Signed(double X, double Y, const TArray<double>* PerPoint = nullptr, double* OutValue = nullptr) const
    {
        bool bInside = false;
        double D2 = TNumericLimits<double>::Max();
        const int32 N = P.Num();
        for (int32 I = 0, J = N - 1; I < N; J = I++)
        {
            const FVector2d& A = P[J];
            const FVector2d& B = P[I];
            if ((A.Y > Y) != (B.Y > Y) && X < A.X + (Y - A.Y) * (B.X - A.X) / (B.Y - A.Y))
            {
                bInside = !bInside;
            }
            const double S2 = SegmentDistSq(X, Y, A, B);
            if (S2 < D2)
            {
                D2 = S2;
                if (PerPoint)
                {
                    const FVector2d E = B - A;
                    const double L2 = E.SquaredLength();
                    const double T = L2 > 0.0 ? FMath::Clamp(((X - A.X) * E.X + (Y - A.Y) * E.Y) / L2, 0.0, 1.0) : 0.0;
                    *OutValue = FMath::Lerp((*PerPoint)[J], (*PerPoint)[I], T);
                }
            }
        }
        const double D = FMath::Sqrt(D2);
        return bInside ? D : -D;
    }
};

double PolylineDistance(const TArray<FVector2d>& Path, double X, double Y)
{
    double D2 = TNumericLimits<double>::Max();
    for (int32 I = 1; I < Path.Num(); ++I)
    {
        D2 = FMath::Min(D2, FOutline::SegmentDistSq(X, Y, Path[I - 1], Path[I]));
    }
    return FMath::Sqrt(D2);
}

// ---------------------------------------------------------------------------
// Statement tree
// ---------------------------------------------------------------------------

enum class EKind : uint8 { Heightfield, Prism, Carve, Mound, Flat, Raise, Cradle, Wall, Box, Sphere, Capsule, Union, Subtract, Intersection, Cone, Level, Lift };

struct FNode;

// flat: one run of the flat's toe (a toe statement after it): the outside points whose nearest toe point lies in
// Select rise with these values instead of the flat's own; runs meet in a crisp line normal to the toe.
struct FFlatRun
{
    FOutline Select;
    double R = 0.0;
    bool bR = false;
    double RTop = 0.0;
    bool bRTop = false;
    FField ZTop;
    bool bZTop = false;
    bool bFlat = false;            // flat=true: no rise; the flat carries on for WMax, then the item has no effect
    double WMax = 1.0e12;
    double End = 0.0;              // flat=true: hand over to the neighbouring toe's rise within End of the run's free end
};

// One run of a carve's rim: the outline segments one wall profile carves from (segment I joins
// outline point I to point I + 1). Wall null: the carve's own profile.
struct FRun
{
    TArray<int32> Segments;
    const FNode* Wall = nullptr;
    TArray<int32> FreeStarts;  // segments whose start point ends the run (the previous segment is not in it)
    TArray<int32> FreeEnds;    // segments whose end point ends the run
};

// What a carve precomputes once per generate: outline arc lengths, the smoothed rim profile, the
// wall runs and the foot depth per lattice column.
struct FCarveCache
{
    TArray<double> SegStart;   // arc length of outline point I, walking the outline as written
    double Length = 0.0;
    TArray<double> Profile;    // rim_smooth: rim height every ProfileStep along the outline
    double ProfileStep = 0.0;
    TArray<FRun> Runs;         // with walls only
    TArray<const FNode*> Walls;
    double Voxel = 0.0;
    TArray<double> RimDepthS;  // rim_depth: control points' arc length along the outline, ascending
    TArray<double> RimDepthD;
    TArray<TArray<double>> RunFootDepth;   // run_feet: one foot field per run (empty for runs without one)
    TArray<TArray<double>> RunFootRadius;
    int32 NY = 0;              // foot: one value per lattice column, index I * NY + J
    TArray<double> FootDepth;
    TArray<double> FootRadius;
};

// A rolling-ball fillet over a grid: Close = closing_r(F u G), and Weight = 1 where the pair's closing adds to both
// surfaces' own closings (faded in over r/200 of that extra), 0 elsewhere; both bilinear between cells, Weight 0
// outside the grid. The surface is then (F u G) + Weight max(Close - (F u G), 0), with F u G exact at the point.
struct FFilletGrid
{
    double X0 = 0.0, Y0 = 0.0, Cell = 1.0;
    int32 NX = 0, NY = 0;
    TArray<float> Close;
    TArray<float> Weight;

    bool Eval(double X, double Y, double& OutClose, double& OutWeight) const
    {
        const double U = (X - X0) / Cell, V = (Y - Y0) / Cell;
        if (!(U >= 0.0 && V >= 0.0 && U <= NX - 1 && V <= NY - 1))
        {
            return false;
        }
        const int32 I = FMath::Min(int32(U), NX - 2), J = FMath::Min(int32(V), NY - 2);
        const double A = U - I, B = V - J;
        auto Lerp2 = [&](const TArray<float>& H)
        {
            auto At = [&](int32 Ii, int32 Jj) { return double(H[Ii * NY + Jj]); };
            return (1 - A) * ((1 - B) * At(I, J) + B * At(I, J + 1)) + A * ((1 - B) * At(I + 1, J) + B * At(I + 1, J + 1));
        };
        OutWeight = Lerp2(Weight);
        if (!(OutWeight > 0.0))
        {
            return false;
        }
        OutClose = Lerp2(Close);
        return true;
    }
};

struct FNode
{
    EKind Kind = EKind::Union;
    FField Z, Top, Bottom, Rim, Floor, Depth, Radius, Base;
    bool bReplace = false;
    double Grow = 0.0;             // prism: the solid stands this far outside the outline
    double Bank = 0.0;             // carve, raise, wall: slope in degrees
    bool bBank = false;
    double Edge = 0.0;
    TArray<double> RadiusPerPoint; // carve radius_outline, one per outline point
    TArray<FVector2d> RadiusByDepth; // carve radius_by_depth (depth, radius), ascending depth
    double StepRadius = 0.0;       // flat: rise radius; raise: foot radius; wall: toe fillet
    bool bStepRadius = false;      // raise, wall: radius= was written
    bool bWallCarve = true;        // wall carve=false: the run carves no wall of its own (its neighbours meet across it)
    double WallExt = 0.0;          // wall ext: vertical face of this height at the rim before the bank starts
    FField WallRim;                // wall rim…: this run's rim height instead of the carve's
    FField WallKnee;               // wall knee… (bank): the bank face starts at this level, a vertical face above it
    bool bBelow = false;           // raise foot=below: stands on the floor after the flats and the earlier raises
    TArray<FVector2d> ZAlong;      // raise z_along: crest height (u, z) by distance u along the path, ascending u
    bool bLate = false;            // raise late (roller): applied after the cones and cradles, standing on the floor after the flats
    FOutline RaiseMask;            // raise mask: no effect outside this outline (empty: everywhere)
    double ConeFootD = -1.0;       // cone foot_d (s_profile): the foot lands this far from the apex (< 0: off)
    TArray<FVector2d> ConeFootDByH;   // cone foot_d_by_height: (H, d), ascending H, linear and clamped
    bool bWallEndCut = false;      // wall end_cut: a bank adds nothing past the free ends of its run
    bool bLevelMin = false;        // level with=min: the parent surface is the lower of itself and this level
    double RadiusTop = 0.0;        // flat, raise: convex radius into the top of the step
    bool bRadiusTop = false;       // flat: radius_top= was written
    bool bOnFloor = false;         // raise foot=floor: stands on the floor after the flats
    FVector3d CradleAt = FVector3d::ZeroVector; // cradle: sphere centre
    FVector2d CradleOpen = FVector2d(1.0, 0.0);  // cradle: plan direction it opens to (unit)
    double CradleRadius = 0.0;     // cradle: inner sphere radius
    double CradleShell = 0.0;      // cradle: shell thickness (outer sphere radius - inner)
    double CradleFoot = 0.0;       // cradle: concave radius where the mound behind meets the floor
    bool bCradlePhi = false;       // cradle phi=: the back is an azimuth wedge instead of a half-plane
    FVector2d CradlePhi = FVector2d::ZeroVector; // cradle phi: (from, to) degrees CCW from +X
    double CradleLipOff = 0.0;     // cradle lip_off: the lip plane lies this far behind the centre
    bool bCradleOnSurface = false; // cradle foot=surface: the mound stands on the floor so far (raises, cones)
    bool bCradleMoundCap = false;  // cradle mound_cap: where the mound is the outer sphere it stops at the equator
    bool bCradleEnd = false;       // cradle end_deg: the mound ends in straight banks at the lip edges
    double CradleEndDeg = 0.0;
    bool bCradleInnerShell = false;// cradle inner=shell: behind the lip inside R the floor is the mid-shell sphere
    bool bCradleMouth = false;     // cradle mouth_*: a trough of radius R along open= that S-steps up to mouth_z_top
    double MouthFlat = 0.0, MouthR = 0.0, MouthRTop = 0.0, MouthZTop = 0.0;
    double Fillet = 0.0;           // raise / cone / cradle fillet: rolling-ball fillet of this radius into the floor so far
    TSharedPtr<struct FFilletGrid> FilletGrid;   // the pair's fill, prepared over the region (PrepareFillets)
    bool bCradleMoundAll = false;  // cradle mound_all: the mound goes all round; in front of the lip it stops at the equator
    double CradleBowlFlat = -1.0;  // cradle bowl_flat=: the lower bowl is a flat this wide plus side arcs (< 0: a sphere)
    TArray<FFlatRun> FlatRuns;     // flat: toe runs
    TArray<TPair<FVector2d, FVector2d>> NonFlatToe;   // flat: the outline pieces outside every flat=true run's select
    FField ZTop;                   // flat z_top: the rise is an S-step up to this level, no effect beyond its width
    bool bZTop = false;
    FVector3d ConeApex = FVector3d::ZeroVector;  // cone
    FVector2d ConeAxes = FVector2d(1.0, 1.0);    // cone: (a along angle, b across)
    double ConeBack = 1.0;         // cone a_back: semi-axis behind the apex
    double ConeAngle = 0.0;
    bool bConeZRef = false;
    double ConeZRef = 0.0;
    bool bConeSProfile = false;
    double WallToe = 0.0;          // wall toe: a radius run anchored at its toe line, this far inside the rim
    double WallDepth = 0.0;        // wall depth: a constant-depth radius run, no solid of its own past its toe

    // carve
    double Foot = 0.0;
    double FootBlur = 0.0;
    bool bFootFloor = false;
    bool bFootNone = false;        // foot_smooth=none: no blur, foot_blur only sets the hand-over widths
    double RimSmooth = 0.0;
    bool bRimAlong = true;         // rim_smooth_along: running median + Gaussian along the outline
    bool bFloorAboveRim = false;
    double Cap = 0.0;
    double RimBlend = 0.0;
    TSharedPtr<FCarveCache> Cache;
    double TransH = 0.0;           // carve trans_h: the transition covers at most this; the rest is a vertical extension
    bool bRunFeet = false;         // carve run_feet: each template / radius run samples its own foot
    TArray<FVector3d> RimDepth;    // carve rim_depth: (x, y, depth) along the rim
    FField RimDepthRef;            // carve rim_depth_ref: the level rim_depth counts from (unset: the rim)

    // Transition radius from the depth table, linear between rows and clamped at its ends.
    double RadiusAtDepth(double D) const
    {
        const TArray<FVector2d>& T = RadiusByDepth;
        if (D <= T[0].X)
        {
            return T[0].Y;
        }
        for (int32 I = 1; I < T.Num(); ++I)
        {
            if (D <= T[I].X)
            {
                return FMath::Lerp(T[I - 1].Y, T[I].Y, (D - T[I - 1].X) / FMath::Max(T[I].X - T[I - 1].X, UE_DOUBLE_SMALL_NUMBER));
            }
        }
        return T.Last().Y;
    }
    FOutline Outline;

    // mound, raise
    enum class EMoundShape : uint8 { Point, Path, Outline };
    EMoundShape MoundShape = EMoundShape::Point;
    FVector2d Point = FVector2d::ZeroVector;
    TArray<FVector2d> Path;
    double Height = 0.0;
    double Shoulder = 0.0;

    // box / sphere / capsule
    FVector3d A = FVector3d::ZeroVector;
    FVector3d B = FVector3d::ZeroVector;
    FVector3d HalfSize = FVector3d::ZeroVector;
    FTransform BoxFrame = FTransform::Identity;
    double ShapeRadius = 0.0;
    FBox Bounds = FBox(ForceInit);

    double Blend = 0.0;
    TArray<FNode> Children;

    // Plan distance to the mound's or raise's core: 0 inside an outline.
    double MoundDistance(double X, double Y) const
    {
        switch (MoundShape)
        {
        case EMoundShape::Point:   return FMath::Sqrt(FMath::Square(X - Point.X) + FMath::Square(Y - Point.Y));
        case EMoundShape::Path:    return PolylineDistance(Path, X, Y);
        default:                   return FMath::Max(-Outline.Signed(X, Y), 0.0);
        }
    }
    // Cosine-shouldered height: Height at the core, 0 at Shoulder beyond it.
    double MoundHeight(double D) const
    {
        const double S = FMath::Clamp(D / FMath::Max(Shoulder, UE_DOUBLE_SMALL_NUMBER), 0.0, 1.0);
        return Height * 0.5 * (1.0 + FMath::Cos(UE_DOUBLE_PI * S));
    }
};

// Height below the top of a straight bank of Deg degrees at distance D from its top line, down to
// H below it, with an optional toe fillet of radius R tangent to the slope and the level below:
// 0 at D <= 0, -H past the fillet.
double BankDrop(double D, double H, double Deg, double R)
{
    const double Th = FMath::DegreesToRadians(Deg);
    const double T = FMath::Tan(Th);
    D = FMath::Max(D, 0.0);
    H = FMath::Max(H, 1.0e-9);
    if (R <= 0.0)
    {
        return -FMath::Min(D * T, H);
    }
    const double Tan = R * FMath::Tan(Th / 2.0);
    const double C = H / T + Tan;
    double Out;
    if (D <= H / T - Tan * FMath::Cos(Th))
    {
        Out = -D * T;
    }
    else if (D >= C)
    {
        Out = -H;
    }
    else
    {
        Out = -H + R - FMath::Sqrt(FMath::Max(R * R - FMath::Square(C - D), 0.0));
    }
    return FMath::Clamp(Out, -H, 0.0);
}

// S-curve step of height H at distance D from its foot: a concave arc of radius R from the foot, a
// convex arc of RTop into the top, tangent where they meet, and a vertical between them when H
// exceeds R + RTop. H past the top. RTop = 0: the concave arc, then a crease.
double SRise(double D, double H, double R, double RTop)
{
    D = FMath::Max(D, 0.0);
    H = FMath::Max(H, 0.0);
    const double RS = FMath::Max(R + RTop, 1.0e-9);
    const double Th = FMath::Acos(FMath::Clamp(1.0 - H / RS, 0.0, 1.0));
    const double D1 = R * FMath::Sin(Th);
    const double W = RS * FMath::Sin(Th);
    if (D >= W)
    {
        return H;
    }
    if (D <= D1 - (H > RS ? 1.0e-9 : 0.0))
    {
        return R - FMath::Sqrt(FMath::Max(R * R - FMath::Square(FMath::Min(D, D1)), 0.0));
    }
    return H - (RTop - FMath::Sqrt(FMath::Max(RTop * RTop - FMath::Square(FMath::Max(W - D, 0.0)), 0.0)));
}

// Nearest point of an outline's boundary to (X, Y).
FVector2d NearestBoundaryPoint(const FOutline& O, double X, double Y)
{
    FVector2d Best(X, Y);
    double D2 = TNumericLimits<double>::Max();
    const int32 N = O.P.Num();
    for (int32 I = 0, J = N - 1; I < N; J = I++)
    {
        const FVector2d& A = O.P[J];
        const FVector2d E = O.P[I] - A;
        const double L2 = E.SquaredLength();
        const double T = L2 > 0.0 ? FMath::Clamp(((X - A.X) * E.X + (Y - A.Y) * E.Y) / L2, 0.0, 1.0) : 0.0;
        const FVector2d Q = A + T * E;
        const double Q2 = FMath::Square(X - Q.X) + FMath::Square(Y - Q.Y);
        if (Q2 < D2)
        {
            D2 = Q2;
            Best = Q;
        }
    }
    return Best;
}

// A rise far above anything: the flat has no effect at this point.
const double NoRise = 1.0e12;

// A toe point in a sliver between two runs' select polygons, within this of both, takes the nearer run (units;
// park_geo 2 cm).
constexpr double RunGap = 2.0;

// Rise of the flat's own step (Run = INDEX_NONE) or of a non-flat toe run at distance D outside the flat: z_top, an
// S-step up to z_top and no effect beyond the step's width; else up to the base level (radius_top: S-curve; neither:
// arc, then no effect).
double RunRise(const FNode& M, int32 Run, double X, double Y, double D, double Z, double Base)
{
    double R = M.StepRadius;
    bool bRTop = M.bRadiusTop;
    double RTop = M.RadiusTop;
    bool bZTop = M.bZTop;
    double ZTop = bZTop ? M.ZTop.Eval(X, Y) : 0.0;
    if (Run != INDEX_NONE)
    {
        const FFlatRun& T = M.FlatRuns[Run];
        R = T.bR ? T.R : R;
        if (T.bRTop)
        {
            bRTop = true;
            RTop = T.RTop;
        }
        if (T.bZTop)
        {
            bZTop = true;
            ZTop = T.ZTop.Eval(X, Y);
        }
    }
    if (!bZTop && !bRTop)
    {
        return D < R ? R - FMath::Sqrt(R * R - D * D) : NoRise;
    }
    const double Rt = bRTop ? RTop : 0.0;
    const double H = FMath::Max((bZTop ? ZTop : Base) - Z, 0.0);
    const double RS = FMath::Max(R + Rt, 1.0e-9);
    const double W = RS * FMath::Sin(FMath::Acos(FMath::Clamp(1.0 - H / RS, 0.0, 1.0)));
    const double Rise = SRise(D, H, R, Rt);
    return bZTop ? (D < W ? Rise : NoRise) : Rise;
}

// Rise of a flat with toe runs or z_top above its level Z at distance D outside it. The point takes the run whose
// select holds its nearest toe point Q; a Q in a sliver between two runs (within RunGap of both) takes the nearer.
// A flat=true run hands over to the rise of its neighbouring toe within End of its free end (1 - smoothstep), so the
// floor stays C1 across the run's end.
double PitRise(const FNode& M, double X, double Y, double D, double Z, double Base)
{
    int32 Run = INDEX_NONE;
    FVector2d Q(X, Y);
    if (D > 0.0 && M.FlatRuns.Num())
    {
        Q = NearestBoundaryPoint(M.Outline, X, Y);
        for (int32 K = 0; K < M.FlatRuns.Num() && Run == INDEX_NONE; ++K)
        {
            if (M.FlatRuns[K].Select.Signed(Q.X, Q.Y) > -1.0e-6)
            {
                Run = K;
            }
        }
        if (Run == INDEX_NONE && M.FlatRuns.Num() > 1)
        {
            double D1 = TNumericLimits<double>::Max(), D2 = D1;
            int32 Best = INDEX_NONE;
            for (int32 K = 0; K < M.FlatRuns.Num(); ++K)
            {
                const double Out = -M.FlatRuns[K].Select.Signed(Q.X, Q.Y);
                if (Out < D1)
                {
                    D2 = D1;
                    D1 = Out;
                    Best = K;
                }
                else if (Out < D2)
                {
                    D2 = Out;
                }
            }
            Run = D2 < RunGap ? Best : INDEX_NONE;
        }
    }
    if (Run == INDEX_NONE || !M.FlatRuns[Run].bFlat)
    {
        return RunRise(M, Run, X, Y, D, Z, Base);
    }
    const FFlatRun& T = M.FlatRuns[Run];
    if (!(D < T.WMax))
    {
        return NoRise;
    }
    if (!(T.End > 0.0) || M.NonFlatToe.IsEmpty())
    {
        return 0.0;
    }
    // Distance from Q to the toe outside every flat run, and the nearest point there.
    double U2 = TNumericLimits<double>::Max();
    FVector2d Qn = Q;
    for (const TPair<FVector2d, FVector2d>& Piece : M.NonFlatToe)
    {
        const FVector2d E = Piece.Value - Piece.Key;
        const double L2 = E.SquaredLength();
        const double Tq = L2 > 0.0 ? FMath::Clamp((Q - Piece.Key).Dot(E) / L2, 0.0, 1.0) : 0.0;
        const FVector2d C = Piece.Key + Tq * E;
        const double C2 = FVector2d::DistSquared(Q, C);
        if (C2 < U2)
        {
            U2 = C2;
            Qn = C;
        }
    }
    const double U = FMath::Sqrt(U2);
    if (!(U < T.End))
    {
        return 0.0;
    }
    int32 Next = INDEX_NONE;
    for (int32 K = 0; K < M.FlatRuns.Num() && Next == INDEX_NONE; ++K)
    {
        if (!M.FlatRuns[K].bFlat && M.FlatRuns[K].Select.Signed(Qn.X, Qn.Y) > -RunGap)
        {
            Next = K;
        }
    }
    const double Target = RunRise(M, Next, X, Y, D, Z, Base);
    if (!(Target < 0.5 * NoRise))
    {
        return 0.0;
    }
    const double Tt = FMath::Clamp(U / T.End, 0.0, 1.0);
    return (1.0 - Tt * Tt * (3.0 - 2.0 * Tt)) * Target;
}

// An elliptic cone (or S-profile hump) standing on the floor Bf after the flats: the higher of F and its surface.
using FUnion = TFunctionRef<double(double, double)>;
double MaxUnion(double A, double B) { return FMath::Max(A, B); }

// Piecewise linear in X over sorted (X, Y) rows, clamped past the ends.
double InterpRows(const TArray<FVector2d>& Rows, double X)
{
    if (Rows.Num() == 0)
    {
        return 0.0;
    }
    if (X <= Rows[0].X)
    {
        return Rows[0].Y;
    }
    for (int32 I = 1; I < Rows.Num(); ++I)
    {
        if (X <= Rows[I].X)
        {
            const double Span = Rows[I].X - Rows[I - 1].X;
            return Span > 0.0 ? FMath::Lerp(Rows[I - 1].Y, Rows[I].Y, (X - Rows[I - 1].X) / Span) : Rows[I].Y;
        }
    }
    return Rows.Last().Y;
}

// Distance along a polyline from its first vertex to its point nearest (X, Y).
double PathArcAt(const TArray<FVector2d>& P, double X, double Y)
{
    double Best = TNumericLimits<double>::Max(), Arc = 0.0, At = 0.0;
    for (int32 I = 0; I + 1 < P.Num(); ++I)
    {
        const FVector2d E = P[I + 1] - P[I];
        const double L2 = E.SquaredLength(), L = FMath::Sqrt(L2);
        const double T = L2 > 0.0 ? FMath::Clamp(((X - P[I].X) * E.X + (Y - P[I].Y) * E.Y) / L2, 0.0, 1.0) : 0.0;
        const double D2 = FMath::Square(X - (P[I].X + T * E.X)) + FMath::Square(Y - (P[I].Y + T * E.Y));
        if (D2 < Best)
        {
            Best = D2;
            At = Arc + T * L;
        }
        Arc += L;
    }
    return At;
}

double ConeOver(const FNode& M, double X, double Y, double Bf, double ZRef, double F, FUnion Union = MaxUnion)
{
    const FVector3d& Apex = M.ConeApex;
    if (!(Apex.Z > Bf))
    {
        return F;
    }
    const double Th = FMath::DegreesToRadians(M.ConeAngle);
    const double U = (X - Apex.X) * FMath::Cos(Th) + (Y - Apex.Y) * FMath::Sin(Th);
    const double V = -(X - Apex.X) * FMath::Sin(Th) + (Y - Apex.Y) * FMath::Cos(Th);
    const double Bb = M.ConeAxes.Y;
    const double D = FMath::Sqrt(FMath::Square(U * Bb / (U >= 0.0 ? M.ConeAxes.X : M.ConeBack)) + V * V);   // short-axis metric
    if (M.bConeSProfile)
    {
        const double H = FMath::Max(Apex.Z - Bf, 0.0);
        double RS = FMath::Max(M.StepRadius + M.RadiusTop, 1.0e-9);
        double Rf = M.StepRadius;
        if (M.ConeFootD >= 0.0 || M.ConeFootDByH.Num())
        {
            // foot_d: the foot lands on the drawn toe circle at d from the apex, whatever the floor's depth: the crest keeps
            // radius_top and the concave foot becomes (d^2 + H^2) / 2H - radius_top (at least a thousandth of the crest).
            const double Df = M.ConeFootDByH.Num() ? InterpRows(M.ConeFootDByH, H) : M.ConeFootD;
            const double Hs = FMath::Max(H, 1.0e-6);
            RS = FMath::Max((Df * Df + Hs * Hs) / (2.0 * Hs), M.RadiusTop + 1.0e-3 * FMath::Max(M.RadiusTop, 1.0));
            Rf = RS - M.RadiusTop;
        }
        const double W = RS * FMath::Sin(FMath::Acos(FMath::Clamp(1.0 - H / RS, 0.0, 1.0)));
        return Union(F, Bf + SRise(W - D, H, Rf, M.RadiusTop));
    }
    const double H0 = FMath::Max(Apex.Z - ZRef, 1.0e-4);
    const double Al = FMath::Atan2(H0, Bb);
    double Z = Apex.Z + BankDrop(D, FMath::Max(Apex.Z - Bf, 1.0e-4), FMath::RadiansToDegrees(Al), M.StepRadius);
    // The crest arc ends on the straight flank, before the toe fillet starts.
    const double Rt = FMath::Min(M.RadiusTop, FMath::Max(H0 / FMath::Tan(Al) - M.StepRadius * FMath::Tan(Al / 2.0) * FMath::Cos(Al), 0.0) / FMath::Sin(Al));
    if (Rt > 0.0 && D < Rt * FMath::Sin(Al))
    {
        Z = Apex.Z - Rt / FMath::Cos(Al) + FMath::Sqrt(FMath::Max(Rt * Rt - D * D, 0.0));
    }
    return Union(F, Z);
}

// A spherical cradle over the floor F (AfterFlats: the floor after the flats).
// Late: the late rollers, applied after the mound and before the bowl and mouth carves (the first cradle only).
double CradleOver(const FNode& M, double X, double Y, double AfterFlats, double F, FUnion Union = MaxUnion,
                  const TFunctionRef<double(double)>* Late = nullptr)
{
    const FVector2d Off(X - M.CradleAt.X, Y - M.CradleAt.Y);
    const FVector2d& N = M.CradleOpen;
    const double D = Off.Length();
    const double Cz = M.CradleAt.Z;
    const double R = M.CradleRadius;
    const double Bf = M.bCradleOnSurface ? F : AfterFlats;
    bool bBack = Off.Dot(N) <= -M.CradleLipOff;
    if (M.bCradlePhi)
    {
        bBack = FMath::Fmod(FMath::Fmod(FMath::RadiansToDegrees(FMath::Atan2(Off.Y, Off.X)) - M.CradlePhi.X, 360.0) + 360.0, 360.0)
            <= FMath::Fmod(FMath::Fmod(M.CradlePhi.Y - M.CradlePhi.X, 360.0) + 360.0, 360.0);
    }
    const bool bInside = D < R;
    // bowl_flat: the bowl section is a flat of that width plus side arcs ending vertical at R, half the flat below cz.
    const double Hw = 0.5 * M.CradleBowlFlat;
    const double Rsb = R - Hw;
    auto Bowl = [&](double Q)
    {
        return M.CradleBowlFlat >= 0.0
            ? Cz - R + Rsb - FMath::Sqrt(FMath::Max(Rsb * Rsb - FMath::Square(FMath::Max(Q - Hw, 0.0)), 0.0))
            : Cz - FMath::Sqrt(FMath::Max(R * R - Q * Q, 0.0));
    };
    const double Sphere = Bowl(D);
    // Behind the lip, outside the circle: a mound of revolution, concave radius_foot on the floor, the outer sphere
    // (radius + shell) as its crest; mound_cap stops it at the equator where it is the sphere.
    const double Ro = R + M.CradleShell;
    const double H = FMath::Max(Cz + Ro - Bf, 0.0);
    const double RS = FMath::Max(M.CradleFoot + Ro, 1.0e-9);
    const double Ac = FMath::Acos(FMath::Clamp(1.0 - H / RS, 0.0, 1.0));
    double Mound = SRise(RS * FMath::Sin(Ac) - D, H, M.CradleFoot, Ro);
    const double MoundShell = Mound;   // uncapped: the shell sphere a fillet sweeps into
    if (M.bCradleMoundCap && bBack && D < Ro * FMath::Sin(Ac))
    {
        Mound = FMath::Min(Mound, FMath::Max(Cz - Bf, 0.0));
    }
    if (M.bCradleMoundAll && !bBack)
    {
        Mound = FMath::Min(Mound, FMath::Max(Cz - Bf, 0.0));   // in front no shell: the flanks stop at the equator height
    }
    if ((bBack || M.bCradleMoundAll) && !bInside)
    {
        if (M.Fillet > 0.0)
        {
            // The fillet sweeps into the uncapped shell; where it stands less than r/100 outside the shell the mound
            // keeps its caps (the hood owns the shell above them), so the fillet stops just before it would meet the
            // hood's face: a fillet grazing the face would show through it in a lattice-sized sawtooth.
            const double Shell = FMath::Max(F, Bf + MoundShell);
            const double U = Union(F, Bf + MoundShell);
            F = U > Shell + 0.01 * M.Fillet ? U : FMath::Max(F, Bf + Mound);
        }
        else
        {
            F = Union(F, Bf + Mound);
        }
    }
    if (M.bCradleEnd && !M.bCradleMoundAll)
    {
        // The mound ends in straight banks falling away from the lip edges (crisp start lines) in front of the lip.
        double Edges[2];
        if (M.bCradlePhi)
        {
            Edges[0] = FMath::DegreesToRadians(M.CradlePhi.X);
            Edges[1] = FMath::DegreesToRadians(M.CradlePhi.Y);
        }
        else
        {
            const double A = FMath::Atan2(N.Y, N.X);
            Edges[0] = A + UE_DOUBLE_HALF_PI;
            Edges[1] = A - UE_DOUBLE_HALF_PI;
        }
        const double Lo = M.bCradlePhi ? 0.0 : M.CradleLipOff;
        const double Ex = Off.X + N.X * Lo;
        const double Ey = Off.Y + N.Y * Lo;
        double Se = TNumericLimits<double>::Max();
        for (const double A : Edges)
        {
            const double Pr = Ex * FMath::Cos(A) + Ey * FMath::Sin(A);
            Se = FMath::Min(Se, Pr > 0.0 ? FMath::Abs(Ex * FMath::Sin(A) - Ey * FMath::Cos(A)) : FMath::Sqrt(Ex * Ex + Ey * Ey));
        }
        const double Top = M.bCradleMoundCap ? Mound : FMath::Min(Mound, FMath::Max(Cz - Bf, 0.0));
        const double End = Bf + FMath::Max(Top - FMath::Tan(FMath::DegreesToRadians(M.CradleEndDeg)) * Se, 0.0);
        if (!bBack)
        {
            F = FMath::Max(F, End);
        }
    }
    if (Late)
    {
        F = (*Late)(F);
    }
    if (bInside && bBack)
    {
        // inner=shell: the floor lies on the mid-shell sphere, hidden inside a hood that owns the inner face.
        const double Rm = R + 0.5 * M.CradleShell;
        F = M.bCradleInnerShell ? Cz - FMath::Sqrt(FMath::Max(Rm * Rm - D * D, 0.0)) : Sphere;
    }
    if (M.bCradleMouth)
    {
        // In front of the lip a trough of radius R along open=: bottom flat for mouth_flat, then an S-step
        // (mouth_radius, mouth_radius_top) up to mouth_z_top; past the step a quarter sphere ends it. Only carves.
        const double Sx = Off.Dot(N);
        const double L = FMath::Abs(-Off.X * N.Y + Off.Y * N.X);
        const double H2 = M.MouthZTop - (Cz - R);
        const double Rs2 = FMath::Max(M.MouthR + M.MouthRTop, 1.0e-9);
        const double Ws = M.MouthFlat + Rs2 * FMath::Sin(FMath::Acos(FMath::Clamp(1.0 - H2 / Rs2, 0.0, 1.0)));
        const double Zax = Cz - R + SRise(FMath::Max(Sx - M.MouthFlat, 0.0), H2, M.MouthR, M.MouthRTop);
        // Past the step a quarter-sphere end cap of radius R; with bowl_flat the bowl's own section in the lip plane.
        const double Lb = M.CradleBowlFlat >= 0.0 ? FMath::Sqrt(L * L + M.CradleLipOff * M.CradleLipOff) : L;
        const double Dd = FMath::Sqrt(Lb * Lb + FMath::Square(FMath::Max(Sx - Ws, 0.0)));
        const double Zc = M.CradleBowlFlat >= 0.0 ? (Dd < R ? Bowl(Dd) : Cz) : Bowl(Dd);
        if (!bBack && Dd < R)
        {
            F = FMath::Min(F, FMath::Max(Zax, Zc));
        }
        return F;
    }
    if (bInside && !bBack)
    {
        F = FMath::Min(F, Sphere);
    }
    return F;
}

// A raise applied to F: the union of F and the raise's surface, by Union (the plain maximum, or a fillet).
double RaiseOver(const FNode& M, double X, double Y, double Base, double AfterFlats, double F, FUnion Union = MaxUnion)
{
    const double D = M.MoundDistance(X, Y);
    // z_along: the crest height of the path's nearest point, by its distance along the path.
    const double Z = M.ZAlong.Num() ? InterpRows(M.ZAlong, PathArcAt(M.Path, X, Y)) : M.Z.Eval(X, Y);
    // foot=floor: a filleted bank or roller stands on the floor after the flats, so a spine
    // between two floor levels gets its own foot on each side and fills no pit beyond it.
    const double Foot = M.bBelow ? F : (M.bOnFloor ? AfterFlats : Base);
    if (M.bBank && !M.bStepRadius)
    {
        return Union(F, Z - FMath::Tan(FMath::DegreesToRadians(M.Bank)) * D);
    }
    if (M.bBank)
    {
        return Union(F, Z + BankDrop(D, Z - Foot, M.Bank, M.StepRadius));
    }
    const double H = FMath::Max(Z - Foot, 0.0);
    const double RS = FMath::Max(M.StepRadius + M.RadiusTop, 1.0e-9);
    const double W = RS * FMath::Sin(FMath::Acos(FMath::Clamp(1.0 - H / RS, 0.0, 1.0)));
    return Union(F, Foot + SRise(W - D, H, M.StepRadius, M.RadiusTop));
}

bool AnyFilletDeep(const TArray<FNode>& Mods)
{
    return Mods.ContainsByPredicate([](const FNode& M) { return M.Fillet > 0.0 || (M.Kind == EKind::Level && AnyFilletDeep(M.Children)); });
}

// A height field shaped by the modifiers in a prism's or carve's block, measured from Base (the
// statement's own field; BaseAt evaluates it elsewhere): every flat lowers it, then every raise lifts
// it, then the cones and cradles, then the levels, then the highest mound adds to it.
//
// fillet=r on a raise, cone or cradle: the union of its surface G with the floor so far F gets the rolling-ball fill
// of radius r prepared for that pair (PrepareFillets): max(F, G) + fill where the fill is positive. StopAt: return F
// right before (bBefore) or right after that modifier; OutItem then receives the modifier's own surface G there, as if
// it stood on the floor after the flats (the uncapped shell for a filleted cradle). bFillets false: crisp unions throughout.
double ModifiedHeightImpl(const TArray<FNode>& Mods, double X, double Y, double Base, TFunctionRef<double(double, double)> BaseAt,
                          const FNode* StopAt, bool bBefore, bool bFillets, double* OutItem = nullptr)
{
    double F = Base;
    for (const FNode& M : Mods)
    {
        if (M.Kind != EKind::Flat)
        {
            continue;
        }
        const double D = FMath::Max(-M.Outline.Signed(X, Y), 0.0);
        const double Z = M.Z.Eval(X, Y);
        const double R = M.StepRadius;
        if (M.FlatRuns.Num() || M.bZTop)
        {
            F = FMath::Min(F, Z + PitRise(M, X, Y, D, Z, Base));
        }
        else if (M.bRadiusTop)
        {
            F = FMath::Min(F, Z + SRise(D, Base - Z, R, M.RadiusTop));
        }
        else if (D < R)
        {
            F = FMath::Min(F, Z + R - FMath::Sqrt(R * R - D * D));
        }
    }
    const double AfterFlats = F;

    bool bStopped = false;
    bool bCapturing = false;
    auto Visit = [&](const FNode& M, TFunctionRef<double(double, FUnion)> Over)
    {
        if (bStopped)
        {
            return;
        }
        if (&M == StopAt && OutItem)
        {
            // The modifier alone: standing on the floor after the flats, not on the earlier modifiers (a cradle with
            // foot=surface or a raise with foot=below would otherwise carry them, and the pair's corner with them).
            double G = -TNumericLimits<double>::Max();
            bCapturing = true;
            Over(AfterFlats, [&G](double A, double B) { G = B; return FMath::Max(A, B); });
            bCapturing = false;
            *OutItem = G;
        }
        if (&M == StopAt && bBefore)
        {
            bStopped = true;
            return;
        }
        if (M.RaiseMask.P.Num() && !(M.RaiseMask.Signed(X, Y) > 0.0))
        {
            bStopped = &M == StopAt;    // mask: no effect outside it (a crisp edge where the raise stands above its neighbour)
            return;
        }
        double Close = 0.0, Weight = 0.0;
        if (bFillets && M.Fillet > 0.0 && M.FilletGrid.IsValid() && M.FilletGrid->Eval(X, Y, Close, Weight))
        {
            F = Over(F, [Close, Weight](double A, double B)
            {
                const double U = FMath::Max(A, B);
                return U + Weight * FMath::Max(Close - U, 0.0);
            });
        }
        else
        {
            F = Over(F, MaxUnion);
        }
        bStopped = bStopped || &M == StopAt;   // a stop inside a cradle's late rollers holds
    };
    for (const FNode& M : Mods)
    {
        if (M.Kind == EKind::Raise && !M.bLate)
        {
            Visit(M, [&](double Fi, FUnion U) { return RaiseOver(M, X, Y, Base, AfterFlats, Fi, U); });
        }
    }
    for (const FNode& M : Mods)
    {
        if (M.Kind == EKind::Cone)
        {
            const double ZRef = M.bConeZRef ? M.ConeZRef : BaseAt(M.ConeApex.X, M.ConeApex.Y);
            Visit(M, [&](double Fi, FUnion U) { return ConeOver(M, X, Y, AfterFlats, ZRef, Fi, U); });
        }
    }
    // late rollers: after the first cradle's mound and before its bowl and mouth carves (no cradle: last), so the mound
    // does not stand on them and the cavity still cuts them.
    auto LateRaises = [&]()
    {
        for (const FNode& M : Mods)
        {
            if (M.Kind == EKind::Raise && M.bLate)
            {
                Visit(M, [&](double Fi, FUnion U) { return RaiseOver(M, X, Y, Base, AfterFlats, Fi, U); });
            }
        }
    };
    bool bLateDone = !Mods.ContainsByPredicate([](const FNode& M) { return M.Kind == EKind::Raise && M.bLate; });
    double LateStopF = 0.0;
    bool bLateStop = false;
    for (const FNode& M : Mods)
    {
        if (M.Kind != EKind::Cradle)
        {
            continue;
        }
        if (bLateDone)
        {
            Visit(M, [&](double Fi, FUnion U) { return CradleOver(M, X, Y, AfterFlats, Fi, U); });
            continue;
        }
        bLateDone = true;
        auto LateFn = [&](double Fc)
        {
            if (bCapturing)
            {
                return Fc;   // the cradle alone
            }
            F = Fc;
            LateRaises();
            if (bStopped)
            {
                bLateStop = true;
                LateStopF = F;
            }
            return F;
        };
        const TFunctionRef<double(double)> Late = LateFn;
        Visit(M, [&](double Fi, FUnion U) { return CradleOver(M, X, Y, AfterFlats, Fi, U, &Late); });
    }
    if (bLateStop)
    {
        return LateStopF;
    }
    if (!bLateDone)
    {
        LateRaises();
    }
    if (bStopped)
    {
        return F;
    }
    // levels: another surface (its own field and modifiers) combined with this one, highest or lowest.
    for (const FNode& M : Mods)
    {
        if (M.Kind == EKind::Level)
        {
            const double L = ModifiedHeightImpl(M.Children, X, Y, M.Z.Eval(X, Y), [&M](double BX, double BY) { return M.Z.Eval(BX, BY); }, nullptr, false, bFillets);
            F = M.bLevelMin ? FMath::Min(F, L) : FMath::Max(F, L);
        }
    }
    double Add = -TNumericLimits<double>::Max();
    for (const FNode& M : Mods)
    {
        if (M.Kind == EKind::Mound)
        {
            Add = FMath::Max(Add, M.MoundHeight(M.MoundDistance(X, Y)));
        }
    }
    return Add > -TNumericLimits<double>::Max() ? F + Add : F;
}

struct FLattice
{
    double X0 = 0.0;
    double Y0 = 0.0;
    double Voxel = 1.0;
    int32 NX = 0;
    int32 NY = 0;
};

// Grey-scale closing helpers on a row-major (I * NY + J) grid with a disk of radius K cells (radius R): dilation by
// a ball (the height of a ball's centre resting on the surface) and erosion by a ball (the lowest surface the balls
// leave), so erode(dilate(H)) is H with every concave corner narrower than the ball rounded to radius R.
void BallDilate(const TArray<double>& H, TArray<double>& Out, int32 NX, int32 NY, double Cell, double R)
{
    const int32 K = FMath::CeilToInt(R / Cell);
    Out.SetNumUninitialized(NX * NY);
    ParallelFor(NX, [&](int32 I)
    {
        for (int32 J = 0; J < NY; ++J)
        {
            double Best = -TNumericLimits<double>::Max();
            for (int32 A = FMath::Max(I - K, 0); A <= FMath::Min(I + K, NX - 1); ++A)
            {
                for (int32 B = FMath::Max(J - K, 0); B <= FMath::Min(J + K, NY - 1); ++B)
                {
                    const double D2 = (FMath::Square(double(A - I)) + FMath::Square(double(B - J))) * Cell * Cell;
                    if (D2 <= R * R)
                    {
                        Best = FMath::Max(Best, H[A * NY + B] + FMath::Sqrt(R * R - D2));
                    }
                }
            }
            Out[I * NY + J] = Best;
        }
    });
}

void BallErode(const TArray<double>& H, TArray<double>& Out, int32 NX, int32 NY, double Cell, double R)
{
    const int32 K = FMath::CeilToInt(R / Cell);
    Out.SetNumUninitialized(NX * NY);
    ParallelFor(NX, [&](int32 I)
    {
        for (int32 J = 0; J < NY; ++J)
        {
            double Best = TNumericLimits<double>::Max();
            for (int32 A = FMath::Max(I - K, 0); A <= FMath::Min(I + K, NX - 1); ++A)
            {
                for (int32 B = FMath::Max(J - K, 0); B <= FMath::Min(J + K, NY - 1); ++B)
                {
                    const double D2 = (FMath::Square(double(A - I)) + FMath::Square(double(B - J))) * Cell * Cell;
                    if (D2 <= R * R)
                    {
                        Best = FMath::Min(Best, H[A * NY + B] - FMath::Sqrt(R * R - D2));
                    }
                }
            }
            Out[I * NY + J] = Best;
        }
    });
}

// Rolling-ball fillets of one block, in the order the modifiers apply: for each filleted raise, cone and cradle, F
// (the floor so far, earlier fillets included) and G (its own surface; a cradle's uncapped shell) are sampled on a
// grid over the region padded by twice the radius, and where closing_r(max(F, G)) exceeds max(closing_r F, closing_r G)
// the fill is closing_r(max(F, G)) - max(F, G): a ball of radius r rolled over the pair rounds the corners where the
// two surfaces meet, while each surface's own concave corners (a drawn toe, a pit) stay as they are elsewhere, and the
// fill never rises above the crests that bound it (a closing stays under its surroundings). G is the item alone:
// absent where it does not rise above F. Levels prepare their own blocks.
void PrepareFillets(TArray<FNode>& Mods, TFunctionRef<double(double, double)> BaseAt, const FLattice& L)
{
    for (FNode& M : Mods)
    {
        M.FilletGrid.Reset();
        if (M.Kind == EKind::Level)
        {
            const FNode* Level = &M;
            PrepareFillets(M.Children, [Level](double X, double Y) { return Level->Z.Eval(X, Y); }, L);
        }
    }
    // In evaluation order (each grid reads the floor so far through the earlier items' grids): raises, cones, cradles, late raises.
    for (int32 Phase = 0; Phase < 4; ++Phase)
    {
        const EKind Kind = Phase == 1 ? EKind::Cone : Phase == 2 ? EKind::Cradle : EKind::Raise;
        for (FNode& M : Mods)
        {
            if (M.Kind != Kind || (Kind == EKind::Raise && M.bLate != (Phase == 3)) || !(M.Fillet > 0.0))
            {
                continue;
            }
            const double R = M.Fillet;
            const double Cell = FMath::Max(R / 20.0, 0.25 * L.Voxel);   // the closing's accuracy follows the radius
            const double Pad = 2.0 * R + 16.0 * L.Voxel + 2.0 * Cell;
            TSharedPtr<FFilletGrid> Grid = MakeShared<FFilletGrid>();
            Grid->Cell = Cell;
            // Nodes on a global lattice of the cell, so neighbouring regions sample the same points and get the same
            // closing where they overlap (no step at a tile seam).
            Grid->X0 = FMath::FloorToDouble((L.X0 - Pad) / Cell) * Cell;
            Grid->Y0 = FMath::FloorToDouble((L.Y0 - Pad) / Cell) * Cell;
            Grid->NX = FMath::CeilToInt((L.X0 + (L.NX - 1) * L.Voxel + Pad - Grid->X0) / Cell) + 1;
            Grid->NY = FMath::CeilToInt((L.Y0 + (L.NY - 1) * L.Voxel + Pad - Grid->Y0) / Cell) + 1;
            const int32 NX = Grid->NX, NY = Grid->NY;
            TArray<double> Fh, Gh, Uh;
            Fh.SetNumUninitialized(NX * NY);
            Gh.SetNumUninitialized(NX * NY);
            Uh.SetNumUninitialized(NX * NY);
            const double Low = -1.0e7;
            bool bAny = false;
            ParallelFor(NX, [&](int32 I)
            {
                for (int32 J = 0; J < NY; ++J)
                {
                    const double X = Grid->X0 + I * Cell, Y = Grid->Y0 + J * Cell;
                    double G = -TNumericLimits<double>::Max();
                    const double Fv = ModifiedHeightImpl(Mods, X, Y, BaseAt(X, Y), BaseAt, &M, true, true, &G);
                    const int32 K = I * NY + J;
                    Fh[K] = Fv;
                    // The item alone: where it does not rise above the floor so far it is absent (a cradle standing on
                    // the surface is that surface there), so the pair's corners are the only ones its closing adds.
                    Gh[K] = (G > -0.5 * TNumericLimits<double>::Max() && G > Fv + 1.0e-6) ? G : Low;
                    Uh[K] = FMath::Max(Fh[K], Gh[K]);
                }
            });
            for (int32 K = 0; K < NX * NY && !bAny; ++K)
            {
                bAny = Gh[K] > Low;
            }
            if (!bAny)
            {
                continue;
            }
            TArray<double> Tmp, CF, CG, CU;
            BallDilate(Fh, Tmp, NX, NY, Cell, R);
            BallErode(Tmp, CF, NX, NY, Cell, R);
            BallDilate(Gh, Tmp, NX, NY, Cell, R);
            BallErode(Tmp, CG, NX, NY, Cell, R);
            BallDilate(Uh, Tmp, NX, NY, Cell, R);
            BallErode(Tmp, CU, NX, NY, Cell, R);
            // Where the pair's closing adds something neither surface's own closing has, the whole closing applies (the
            // pair's corner and the own corners it merges with); it fades out over r/200 of that extra so the edge of
            // the fillet is continuous. The closing itself is stored (continuous where it bridges a wall), not the
            // fill, so a fillet running into a vertical face is not smeared across it.
            const double Tau = 0.005 * R;
            Grid->Close.SetNumUninitialized(NX * NY);
            Grid->Weight.SetNumUninitialized(NX * NY);
            // In the fillet the closing is the lowest point of the balls resting on the pair; the grid erosion only
            // tries ball centres on grid nodes, and the best centre lies on the line where the ball touches both
            // surfaces (a kink of the dilation), so it is refined off the grid by a pattern search (the dilation at a
            // free centre is exact up to the surface samples, second order in the cell).
            const int32 KR = FMath::CeilToInt(R / Cell);
            auto DilateAt = [&](double CX, double CY)
            {
                const double FI = (CX - Grid->X0) / Cell, FJ = (CY - Grid->Y0) / Cell;
                double Best = -TNumericLimits<double>::Max();
                for (int32 A = FMath::Max(FMath::FloorToInt(FI) - KR, 0); A <= FMath::Min(FMath::CeilToInt(FI) + KR, NX - 1); ++A)
                {
                    for (int32 B = FMath::Max(FMath::FloorToInt(FJ) - KR, 0); B <= FMath::Min(FMath::CeilToInt(FJ) + KR, NY - 1); ++B)
                    {
                        const double D2 = (FMath::Square(A - FI) + FMath::Square(B - FJ)) * Cell * Cell;
                        if (D2 <= R * R)
                        {
                            Best = FMath::Max(Best, Uh[A * NY + B] + FMath::Sqrt(R * R - D2));
                        }
                    }
                }
                return Best;
            };
            ParallelFor(NX, [&](int32 I)
            {
                for (int32 J = 0; J < NY; ++J)
                {
                    const int32 K = I * NY + J;
                    double Close = CU[K];
                    const double Extra0 = Close - FMath::Max(FMath::Max(CF[K], CG[K]), Uh[K]);
                    if (Extra0 > 0.0)
                    {
                        const double PX = Grid->X0 + I * Cell, PY = Grid->Y0 + J * Cell;
                        auto Objective = [&](double CX, double CY)
                        {
                            const double D2 = FMath::Square(CX - PX) + FMath::Square(CY - PY);
                            return D2 <= R * R ? DilateAt(CX, CY) - FMath::Sqrt(R * R - D2) : TNumericLimits<double>::Max();
                        };
                        // Start from the best grid centre.
                        double BX = PX, BY = PY, BV = TNumericLimits<double>::Max();
                        for (int32 A = FMath::Max(I - KR, 0); A <= FMath::Min(I + KR, NX - 1); ++A)
                        {
                            for (int32 B = FMath::Max(J - KR, 0); B <= FMath::Min(J + KR, NY - 1); ++B)
                            {
                                const double D2 = (FMath::Square(double(A - I)) + FMath::Square(double(B - J))) * Cell * Cell;
                                if (D2 <= R * R)
                                {
                                    const double V = Tmp[A * NY + B] - FMath::Sqrt(R * R - D2);
                                    if (V < BV)
                                    {
                                        BV = V;
                                        BX = Grid->X0 + A * Cell;
                                        BY = Grid->Y0 + B * Cell;
                                    }
                                }
                            }
                        }
                        for (double Step = 0.5 * Cell; Step > Cell / 32.0; Step *= 0.5)
                        {
                            for (int32 Iter = 0; Iter < 4; ++Iter)
                            {
                                bool bMoved = false;
                                const double DX[8] = { Step, -Step, 0, 0, Step, Step, -Step, -Step };
                                const double DY[8] = { 0, 0, Step, -Step, Step, -Step, Step, -Step };
                                for (int32 Dir = 0; Dir < 8; ++Dir)
                                {
                                    const double V = Objective(BX + DX[Dir], BY + DY[Dir]);
                                    if (V < BV)
                                    {
                                        BV = V;
                                        BX += DX[Dir];
                                        BY += DY[Dir];
                                        bMoved = true;
                                    }
                                }
                                if (!bMoved)
                                {
                                    break;
                                }
                            }
                        }
                        Close = FMath::Min(Close, BV);
                    }
                    const double Extra = Close - FMath::Max(FMath::Max(CF[K], CG[K]), Uh[K]);
                    const double T = FMath::Clamp(Extra / Tau, 0.0, 1.0);
                    Grid->Close[K] = float(Close);
                    Grid->Weight[K] = float(T * T * (3.0 - 2.0 * T));
                }
            });
            M.FilletGrid = Grid;
        }
    }
}

double ModifiedHeight(const TArray<FNode>& Mods, double X, double Y, double Base, TFunctionRef<double(double, double)> BaseAt)
{
    return ModifiedHeightImpl(Mods, X, Y, Base, BaseAt, nullptr, false, true);
}

// A prism's top: its field shaped by its block.
double TopAt(const FNode& Node, double X, double Y)
{
    const double Top = Node.Top.Eval(X, Y);
    return Node.Children.Num() ? ModifiedHeight(Node.Children, X, Y, Top, [&Node](double BX, double BY) { return Node.Top.Eval(BX, BY); }) : Top;
}

// A carve's floor: floor (or rim - depth) shaped by its block.
double FloorAt(const FNode& Node, double X, double Y, double Rim)
{
    const double Base = Node.Floor.IsSet() ? Node.Floor.Eval(X, Y) : Rim - Node.Depth.Eval(X, Y);
    return Node.Children.Num() ? ModifiedHeight(Node.Children, X, Y, Base, [&Node, Rim](double BX, double BY)
        { return Node.Floor.IsSet() ? Node.Floor.Eval(BX, BY) : Rim - Node.Depth.Eval(BX, BY); }) : Base;
}

// Nearest point of a carve outline (every segment, or only Segments) to (X, Y): its arc length
// along the outline and its distance.
void NearestOnOutline(const FNode& Node, const TArray<int32>* Segments, double X, double Y, double& OutS, double& OutDist)
{
    const TArray<FVector2d>& P = Node.Outline.P;
    const FCarveCache& C = *Node.Cache;
    const int32 N = P.Num();
    double Best = TNumericLimits<double>::Max();
    auto Try = [&](int32 I)
    {
        const FVector2d& A = P[I];
        const FVector2d E = P[(I + 1) % N] - A;
        const double L2 = E.SquaredLength();
        const double T = L2 > 0.0 ? FMath::Clamp(((X - A.X) * E.X + (Y - A.Y) * E.Y) / L2, 0.0, 1.0) : 0.0;
        const double D2 = FMath::Square(X - (A.X + T * E.X)) + FMath::Square(Y - (A.Y + T * E.Y));
        if (D2 < Best)
        {
            Best = D2;
            OutS = C.SegStart[I] + T * FMath::Sqrt(L2);
        }
    };
    if (Segments)
    {
        for (const int32 I : *Segments)
        {
            Try(I);
        }
    }
    else
    {
        for (int32 I = 0; I < N; ++I)
        {
            Try(I);
        }
    }
    OutDist = FMath::Sqrt(Best);
}

// The smoothed rim profile at arc length S, linear between samples and periodic.
double ProfileAt(const FCarveCache& C, double S)
{
    const int32 N = C.Profile.Num();
    const int32 I = FMath::Clamp(FMath::FloorToInt32(S / C.ProfileStep), 0, N - 1);
    const double S0 = I * C.ProfileStep;
    const double S1 = I + 1 < N ? (I + 1) * C.ProfileStep : C.Length;
    const double T = S1 > S0 ? FMath::Clamp((S - S0) / (S1 - S0), 0.0, 1.0) : 0.0;
    return FMath::Lerp(C.Profile[I], C.Profile[(I + 1) % N], T);
}

// A carve's rim height: its rim field, the smoothed profile at the nearest outline point, or Deck.
double RimAt(const FNode& Node, double X, double Y, double Deck)
{
    if (Node.Rim.IsSet())
    {
        return Node.Rim.Eval(X, Y);
    }
    if (Node.RimSmooth > 0.0)
    {
        double S, Dist;
        NearestOnOutline(Node, nullptr, X, Y, S, Dist);
        return ProfileAt(*Node.Cache, S);
    }
    return Deck;
}

// A carve's transition radius at a point with floor depth D; PerPoint is the radius_outline value.
double RadiusAt(const FNode& Node, double X, double Y, double D, double PerPoint)
{
    if (Node.RadiusByDepth.Num())
    {
        return Node.RadiusAtDepth(D);
    }
    if (Node.RadiusPerPoint.Num())
    {
        return PerPoint;
    }
    return Node.Radius.IsSet() ? Node.Radius.Eval(X, Y) : 0.0;
}

// Plan width of a transition of radius R into a floor D down: R, or the arc's chord when D < R.
double PlanWidth(double D, double R)
{
    return D >= R ? R : FMath::Sqrt(FMath::Max(R * R - FMath::Square(R - D), 0.0));
}

// Plan width of a template wall whose transition covers at most H (trans_h; 0 = no cap).
double ArcWidth(double D, double R, double H)
{
    return PlanWidth(H > 0.0 ? FMath::Min(D, H) : D, R);
}

// 0 below 0, 1 above Width, linear between; a step when Width is 0.
double Ramp(double X, double Width)
{
    return Width > 0.0 ? FMath::Clamp(X / Width, 0.0, 1.0) : (X > 0.0 ? 1.0 : 0.0);
}

// Air distance of a carve's wall profile, positive in air. u: distance inside the outline,
// v: height above the rim, D: depth (>= 0), R: transition radius; or a straight bank, with an
// optional toe fillet of radius Fillet.
// Vertical extension from the rim down to the top of the transition, an arc of radius R tangent
// to the floor, the floor at v = -D; when D < R the arc is cut at the rim.
double ProfileAir(double U, double V, double D, double R, bool bBank, double BankDeg, double Fillet, double Eps, double ExtH = 0.0)
{
    D = FMath::Max(D, Eps);
    if (!bBank && ExtH > 0.0)
    {
        // trans_h: a vertical extension of ExtH at the rim, then the transition anchored ExtH below the rim.
        const double F2 = ProfileAir(U, V + ExtH, FMath::Max(D - ExtH, Eps), R, false, 0.0, 0.0, Eps);
        const double Band = U > 0.0 ? FMath::Min(U, F2) : (V > 0.0 ? V : -FMath::Min(-U, -V));
        return V > -ExtH ? Band : F2;
    }
    if (bBank)
    {
        const double Rad = FMath::DegreesToRadians(BankDeg);
        const double T = FMath::Tan(Rad);
        const double XC = D / T;
        const double H = U <= 0.0 ? 0.0 : Fillet > 0.0 ? BankDrop(U, D, BankDeg, Fillet) : (U >= XC ? -D : -U * T);
        const double DV = V - H;
        return (U > 0.0 && U < XC) ? DV * FMath::Cos(Rad) : DV;
    }
    R = FMath::Max(R, Eps);
    const double ZC = R - D;
    const double XC = FMath::Sqrt(FMath::Max(R * R - FMath::Square(FMath::Max(R - D, 0.0)), 0.0));
    const double VTop = FMath::Min(ZC, 0.0);
    const double DU = FMath::Max(XC - U, 0.0);
    const double HArc = ZC - FMath::Sqrt(FMath::Max(R * R - FMath::Square(FMath::Min(DU, R)), 0.0));
    const double H = U <= 0.0 ? 0.0 : (U >= XC ? -D : HArc);
    const bool bSolid = V < H;
    const double DDeck = U <= 0.0 ? FMath::Abs(V) : FMath::Sqrt(U * U + V * V);
    const double VC = FMath::Clamp(V, VTop, 0.0);
    const double DVert = FMath::Sqrt(U * U + FMath::Square(V - VC));
    const double WU = U - XC;
    const double WV = V - ZC;
    double Ang = FMath::Atan2(WV, WU);
    const double Th0 = D >= R ? -UE_DOUBLE_PI : -UE_DOUBLE_PI + FMath::Acos(FMath::Clamp(XC / R, -1.0, 1.0));
    if (Ang > UE_DOUBLE_HALF_PI)
    {
        Ang -= 2.0 * UE_DOUBLE_PI;
    }
    const bool bOnArc = Ang >= Th0 && Ang <= -UE_DOUBLE_HALF_PI;
    const double DArcIn = FMath::Abs(FMath::Sqrt(WU * WU + WV * WV) - R);
    const double E0U = XC + R * FMath::Cos(Th0);
    const double E0V = ZC + R * FMath::Sin(Th0);
    const double DArcEnd = FMath::Min(FMath::Sqrt(FMath::Square(U - E0U) + FMath::Square(V - E0V)),
                                      FMath::Sqrt(FMath::Square(U - XC) + FMath::Square(V + D)));
    const double DArc = bOnArc ? DArcIn : DArcEnd;
    const double DFloor = U >= XC ? FMath::Abs(V + D) : FMath::Sqrt(FMath::Square(U - XC) + FMath::Square(V + D));
    const double Dist = FMath::Min(FMath::Min(DDeck, DVert), FMath::Min(DArc, DFloor));
    return bSolid ? -Dist : Dist;
}

// Polynomial smooth minimum; K <= 0 is the plain minimum.
double SMin(double A, double B, double K)
{
    if (K <= 0.0)
    {
        return FMath::Min(A, B);
    }
    const double H = FMath::Clamp(0.5 + 0.5 * (B - A) / K, 0.0, 1.0);
    return FMath::Lerp(B, A, H) - K * H * (1.0 - H);
}
double SMax(double A, double B, double K) { return -SMin(-A, -B, K); }

// Intersection of two solids with their convex meeting edge rounded to a circular arc of radius R
// (exact for perpendicular faces); R <= 0 is the plain maximum.
double RoundMax(double A, double B, double R)
{
    if (R <= 0.0)
    {
        return FMath::Max(A, B);
    }
    return FMath::Min(-R, FMath::Max(A, B))
        + FMath::Sqrt(FMath::Square(FMath::Max(R + A, 0.0)) + FMath::Square(FMath::Max(R + B, 0.0)));
}

// Deck height where no heightfield or prism covers the column.
const double NoDeck = std::numeric_limits<double>::quiet_NaN();

// "Empty" accumulator: air everywhere.
constexpr double Air = 1.0e9;

struct FEvalContext
{
    double Seam = 0.0;   // half-width of the strip that joins a replace prism to earlier solid
    double Eps = 0.0;    // profile guard
    double ZLo = 0.0;
    double Voxel = 1.0;
    int32 Nz = 0;
};

// The deck height at (X, Y) after the first Count statements of a block that started at Deck.
double DeckAt(const TArray<FNode>& Nodes, int32 Count, double X, double Y, double Deck)
{
    for (int32 I = 0; I < Count; ++I)
    {
        const FNode& Node = Nodes[I];
        if (Node.Kind == EKind::Heightfield)
        {
            Deck = Node.Z.Eval(X, Y);
        }
        else if (Node.Kind == EKind::Prism && Node.Outline.Signed(X, Y) > 0.0)
        {
            Deck = TopAt(Node, X, Y);
        }
    }
    return Deck;
}

// One wall profile of a carve column; the carve removes the air of every one of them.
struct FWallProfile
{
    double U, Rim, Depth, Radius;
    bool bBank;
    double Bank, Fillet;
    double ExtH = 0.0;   // trans_h: vertical extension at the rim above the transition
};

struct FCarveColumn
{
    double U = 0.0;
    double Rim = 0.0;
    double Floor = 0.0;
    TArray<FWallProfile, TInlineAllocator<8>> Walls;
};

// rim_depth: the wall depth at arc length S, linear between the control points and periodic.
double RimDepthAt(const FCarveCache& C, double S)
{
    const TArray<double>& Ss = C.RimDepthS;
    const TArray<double>& Ds = C.RimDepthD;
    const int32 N = Ss.Num();
    if (N == 1)
    {
        return Ds[0];
    }
    int32 K = 0;
    while (K < N && Ss[K] <= S)
    {
        ++K;
    }
    const int32 I0 = (K + N - 1) % N;
    const int32 I1 = K % N;
    double S0 = Ss[I0];
    double S1 = Ss[I1];
    double Sq = S;
    if (K == 0 || K == N)                 // between the last control point and the first, across the outline's start
    {
        if (S1 <= S0) S1 += C.Length;
        if (Sq < S0) Sq += C.Length;
    }
    // Smoothstep between control points (C1 along the rim): no slope kink in the wall at a control point.
    const double T = S1 > S0 ? FMath::Clamp((Sq - S0) / (S1 - S0), 0.0, 1.0) : 0.0;
    return FMath::Lerp(Ds[I0], Ds[I1], T * T * (3.0 - 2.0 * T));
}

// True where the run's nearest point to (X, Y) is one of its free ends and the point lies past that end: a
// constant-depth run has no solid there (its neighbour run owns it).
bool RunBeyond(const FNode& Node, const FRun& Run, double X, double Y)
{
    const TArray<FVector2d>& P = Node.Outline.P;
    const int32 N = P.Num();
    double Best = TNumericLimits<double>::Max();
    FVector2d Q(X, Y);
    for (const int32 I : Run.Segments)
    {
        const FVector2d& A = P[I];
        const FVector2d E = P[(I + 1) % N] - A;
        const double L2 = E.SquaredLength();
        const double T = L2 > 0.0 ? FMath::Clamp(((X - A.X) * E.X + (Y - A.Y) * E.Y) / L2, 0.0, 1.0) : 0.0;
        const FVector2d C = A + T * E;
        const double D2 = FMath::Square(X - C.X) + FMath::Square(Y - C.Y);
        if (D2 < Best)
        {
            Best = D2;
            Q = C;
        }
    }
    const double Tol = 1.0e-3;
    auto Past = [&](const FVector2d& End, const FVector2d& From)
    {
        const FVector2d T = (End - From).GetSafeNormal();
        return FVector2d::Distance(Q, End) < Tol && (FVector2d(X, Y) - End).Dot(T) > Tol;
    };
    for (const int32 I : Run.FreeStarts)
    {
        if (Past(P[I], P[(I + 1) % N]))
        {
            return true;
        }
    }
    for (const int32 I : Run.FreeEnds)
    {
        if (Past(P[(I + 1) % N], P[I]))
        {
            return true;
        }
    }
    return false;
}

// Everything a carve needs in lattice column (I, J): false where it has no rim.
bool CarveColumn(const FNode& Node, double X, double Y, int32 I, int32 J, double Deck, FCarveColumn& C)
{
    C.Walls.Reset();
    C.Rim = RimAt(Node, X, Y, Deck);
    if (FMath::IsNaN(C.Rim))
    {
        return false;
    }
    double PerPoint = 0.0;
    C.U = Node.RadiusPerPoint.Num() ? Node.Outline.Signed(X, Y, &Node.RadiusPerPoint, &PerPoint) : Node.Outline.Signed(X, Y);
    C.Floor = FloorAt(Node, X, Y, C.Rim);
    const double Local = FMath::Max(C.Rim - C.Floor, 0.0);
    const FCarveCache* Cache = Node.Cache.Get();
    const double Handover = 1.5 * Node.FootBlur;
    auto ExtOf = [&Node](double Dw) { return Node.TransH > 0.0 ? FMath::Max(Dw - FMath::Min(Dw, Node.TransH), 0.0) : 0.0; };
    double D = Local;
    double R;
    double A = 1.0;
    if (Node.RimDepth.Num())
    {
        // rim_depth: the depth is set by rim position; the radius follows it; past the toe the local floor.
        double S, Dist;
        NearestOnOutline(Node, nullptr, X, Y, S, Dist);
        D = RimDepthAt(*Cache, S);
        R = Node.RadiusByDepth.Num() ? Node.RadiusAtDepth(D) : RadiusAt(Node, X, Y, D, PerPoint);
        if (Node.RimDepthRef.IsSet())
        {
            D += C.Rim - Node.RimDepthRef.Eval(X, Y);   // the toe at ref - depth whatever the deck does; radius of the nominal depth
        }
        A = Ramp(C.U - ArcWidth(D, R, Node.TransH), Handover);
    }
    else if (Node.Foot > 0.0)
    {
        // The wall's depth was read at its foot; past the foot it hands over to the local floor.
        const int32 Index = I * Cache->NY + J;
        D = Cache->FootDepth[Index];
        R = Cache->FootRadius[Index];
        A = Ramp(C.U - ArcWidth(D, R, Node.TransH), Handover);
    }
    else
    {
        R = RadiusAt(Node, X, Y, D, PerPoint);
    }
    if (!Cache || Cache->Runs.IsEmpty())
    {
        const double Dw = D + A * (Local - D);
        C.Walls.Add({ C.U, C.Rim, Dw, R, Node.bBank, Node.Bank, 0.0, Node.bBank ? 0.0 : ExtOf(Dw) });
        return true;
    }
    // Walls: each run carves from its own rim segments and its own rim height.
    for (int32 RunIndex = 0; RunIndex < Cache->Runs.Num(); ++RunIndex)
    {
        const FRun& Run = Cache->Runs[RunIndex];
        const FNode* Wall = Run.Wall;
        double S, Dist;
        if (Wall && !Wall->bWallCarve)
        {
            continue;   // carve=false: a jog joining two lips; the other runs' walls carry on across it
        }
        NearestOnOutline(Node, &Run.Segments, X, Y, S, Dist);
        const double Uw = C.U > 0.0 ? Dist : C.U;
        const double Rw = (Wall && Wall->WallRim.IsSet()) ? Wall->WallRim.Eval(X, Y)
            : ((!Node.Rim.IsSet() && Node.RimSmooth > 0.0) ? ProfileAt(*Cache, S) : C.Rim);
        if (Wall && Wall->bBank)
        {
            if (Wall->bWallEndCut && RunBeyond(Node, Run, X, Y))
            {
                continue;   // end_cut: the bank ends on the perpendicular through each free end
            }
            // ext: the bank starts ext below the rim, so above that the run is air right from the rim (vertical face).
            // knee: the bank face starts at that level, so the vertical face is whatever the rim stands above it.
            const double Rb = Wall->WallKnee.IsSet() ? FMath::Min(Rw, Wall->WallKnee.Eval(X, Y)) : Rw - Wall->WallExt;
            C.Walls.Add({ Uw, Rb, FMath::Max(Rb - C.Floor, 0.0), 0.0, true, Wall->Bank,
                          Wall->bStepRadius ? Wall->StepRadius : 0.0, 0.0 });
            continue;
        }
        const double Toe = Wall ? Wall->WallToe : 0.0;
        if (Wall && Wall->WallDepth > 0.0)
        {
            // Constant-depth run: lip at the rim, arc to the toe at rim - depth, no solid of its own past its toe
            // or past its free ends.
            const double Dw = Wall->WallDepth;
            const double Rr = Wall->StepRadius;
            if (Uw > PlanWidth(Dw, Rr) + 0.5 * Cache->Voxel || RunBeyond(Node, Run, X, Y))
            {
                continue;
            }
            C.Walls.Add({ Uw, Rw, Dw, Rr, false, 0.0, 0.0, 0.0 });
            continue;
        }
        double Dw;
        double Rr;
        if (Node.bRunFeet && Cache->RunFootDepth.IsValidIndex(RunIndex) && Cache->RunFootDepth[RunIndex].Num())
        {
            // run_feet: this run's own foot field (its own normals, rim and radius).
            const int32 Index = I * Cache->NY + J;
            const double Dr = Cache->RunFootDepth[RunIndex][Index];
            Rr = Cache->RunFootRadius[RunIndex][Index];
            const double Wr = Toe > 0.0 ? Toe : ArcWidth(Dr, Rr, Node.TransH);
            const double Ar = Ramp(Uw - Wr, Handover);
            Dw = FMath::Max(Dr + Ar * (FMath::Max(Rw - C.Floor, 0.0) - Dr), 0.0);
        }
        else
        {
            const double Shifted = D + (Rw - C.Rim);
            Dw = FMath::Max(Shifted + A * (FMath::Max(Rw - C.Floor, 0.0) - Shifted), 0.0);
            Rr = Wall ? Wall->StepRadius : R;
        }
        // toe: the run is anchored at its toe line; a shallower part (D < radius) has its lip inside the rim.
        const double U2 = Toe > 0.0 ? Uw - FMath::Max(Toe - PlanWidth(Dw, Rr), 0.0) : Uw;
        const bool bTemplateBank = !Wall && Node.bBank;
        C.Walls.Add({ U2, Rw, Dw, Rr, bTemplateBank, Node.Bank, 0.0, (Toe > 0.0 || bTemplateBank) ? 0.0 : ExtOf(Dw) });
    }
    return true;
}

// Z extent of everything that can put a surface in the column. Deck tracks the top of the last
// heightfield / prism containing the column (NaN when none).
void RangeList(const TArray<FNode>& Nodes, double X, double Y, int32 I, int32 J, double& Deck, double Seam,
               double& Lo, double& Hi)
{
    auto Include = [&Lo, &Hi](double Z)
    {
        Lo = FMath::Min(Lo, Z);
        Hi = FMath::Max(Hi, Z);
    };
    FCarveColumn Column;
    for (const FNode& Node : Nodes)
    {
        switch (Node.Kind)
        {
        case EKind::Heightfield:
            Deck = Node.Z.Eval(X, Y);
            Include(Deck);
            break;
        case EKind::Prism:
        {
            const double S = Node.Outline.Signed(X, Y);
            if (S > -Seam - Node.Grow - UE_DOUBLE_KINDA_SMALL_NUMBER)
            {
                const double Top = TopAt(Node, X, Y);
                Include(Top);
                if (Node.Bottom.IsSet())
                {
                    Include(Node.Bottom.Eval(X, Y));
                }
                if (S > 0.0)
                {
                    Deck = Top;
                }
            }
            break;
        }
        case EKind::Carve:
            if (Node.Outline.Signed(X, Y) > -Seam - FMath::Max(Node.Cap, Node.RimBlend) && CarveColumn(Node, X, Y, I, J, Deck, Column))
            {
                Include(Column.Rim);
                Include(FMath::Min(Column.Floor, Column.Rim));
                if (Node.bFloorAboveRim)
                {
                    Include(Column.Floor);
                }
                for (const FWallProfile& Wall : Column.Walls)
                {
                    Include(Wall.Rim);
                    Include(Wall.Rim - Wall.Depth);
                }
            }
            break;
        case EKind::Mound:
        {
            const double Base = Node.Base.IsSet() ? Node.Base.Eval(X, Y) : Deck;
            const double D = Node.MoundDistance(X, Y);
            if (!FMath::IsNaN(Base) && D < Node.Shoulder)
            {
                Include(Base);
                Include(Base + Node.MoundHeight(D));
            }
            break;
        }
        case EKind::Box:
        case EKind::Sphere:
        case EKind::Capsule:
            if (X >= Node.Bounds.Min.X && X <= Node.Bounds.Max.X && Y >= Node.Bounds.Min.Y && Y <= Node.Bounds.Max.Y)
            {
                Include(Node.Bounds.Min.Z);
                Include(Node.Bounds.Max.Z);
            }
            break;
        default:
        {
            double InnerDeck = Deck;
            RangeList(Node.Children, X, Y, I, J, InnerDeck, Seam, Lo, Hi);
            break;
        }
        }
    }
}

double ShapeDistance(const FNode& Node, const FVector3d& P)
{
    switch (Node.Kind)
    {
    case EKind::Sphere:
        return FVector3d::Distance(P, Node.A) - Node.ShapeRadius;
    case EKind::Capsule:
    {
        const FVector3d AB = Node.B - Node.A;
        const double L2 = AB.SquaredLength();
        const double T = L2 > 0.0 ? FMath::Clamp(FVector3d::DotProduct(P - Node.A, AB) / L2, 0.0, 1.0) : 0.0;
        return FVector3d::Distance(P, Node.A + T * AB) - Node.ShapeRadius;
    }
    default: // box
    {
        const FVector3d L = Node.BoxFrame.InverseTransformPosition(P);
        const FVector3d Q(FMath::Abs(L.X) - Node.HalfSize.X, FMath::Abs(L.Y) - Node.HalfSize.Y,
                          FMath::Abs(L.Z) - Node.HalfSize.Z);
        const FVector3d Outside(FMath::Max(Q.X, 0.0), FMath::Max(Q.Y, 0.0), FMath::Max(Q.Z, 0.0));
        return Outside.Length() + FMath::Min(FMath::Max(Q.X, FMath::Max(Q.Y, Q.Z)), 0.0);
    }
    }
}

// Applies one block's statements, in order, to the column accumulator Acc (air distance,
// positive in air). Scratch holds one column per nesting depth for combinator blocks.
void EvalList(const TArray<FNode>& Nodes, double X, double Y, int32 I, int32 J, double& Deck, double* Acc,
              const FEvalContext& Ctx, TArray<TArray<double>>& Scratch, int32 Depth)
{
    const int32 Nz = Ctx.Nz;
    auto ZAt = [&Ctx](int32 K) { return Ctx.ZLo + K * Ctx.Voxel; };
    FCarveColumn Column;

    for (const FNode& Node : Nodes)
    {
        switch (Node.Kind)
        {
        case EKind::Heightfield:
        {
            const double H = Node.Z.Eval(X, Y);
            for (int32 K = 0; K < Nz; ++K)
            {
                Acc[K] = FMath::Min(Acc[K], ZAt(K) - H);
            }
            Deck = H;
            break;
        }
        case EKind::Prism:
        {
            const double S = Node.Outline.Signed(X, Y);
            const double Top = TopAt(Node, X, Y);
            const bool bBottom = Node.Bottom.IsSet();
            const double Bottom = bBottom ? Node.Bottom.Eval(X, Y) : 0.0;
            // replace clears the column exactly at the outline (grow inside it), so its walls sit on
            // the outline (grow outside it). Alone that leaves a zero-thickness crack where it meets
            // earlier solid flush; a strip one voxel either side of the outline re-adds the earlier
            // solid below the lower of the two tops, which closes it without showing anywhere.
            const double Join = FMath::IsNaN(Deck) ? -Air : FMath::Min(Top, Deck);
            const double StripOut = FMath::Abs(S) - Ctx.Seam;
            for (int32 K = 0; K < Nz; ++K)
            {
                const double Z = ZAt(K);
                double Solid = FMath::Max(-S - Node.Grow, Z - Top);
                if (bBottom)
                {
                    Solid = FMath::Max(Solid, Bottom - Z);
                }
                if (Node.bReplace)
                {
                    const double Earlier = Acc[K];
                    const double Strip = FMath::Max(Earlier, FMath::Max(StripOut, Z - Join));
                    Acc[K] = FMath::Min(FMath::Min(FMath::Max(Earlier, S - Node.Grow), Solid), Strip);
                }
                else
                {
                    Acc[K] = FMath::Min(Acc[K], Solid);
                }
            }
            if (S > 0.0)
            {
                Deck = Top;
            }
            break;
        }
        case EKind::Carve:
        {
            if (!CarveColumn(Node, X, Y, I, J, Deck, Column))
            {
                break;
            }
            const double U = Column.U;
            // rim_blend: where the rim is above the deck, the deck outside slopes up from the deck at
            // the band's outer edge to the rim height at the outline, so the deck meets the wall top
            // (and a coping on it).
            const bool bBlend = Node.RimBlend > 0.0 && !FMath::IsNaN(Deck) && U <= 0.0 && U > -Node.RimBlend
                && Column.Rim > Deck;
            const double Blended = bBlend ? Column.Rim + (Deck - Column.Rim) * (-U / Node.RimBlend) : Deck;
            const bool bCap = Node.Cap > 0.0 && !FMath::IsNaN(Deck);
            const double CapBand = FMath::Min(U + Node.Cap, Node.Cap - U);
            // With rim_blend the cap clears above the blended deck outside and the rim inside.
            const double CapDeck = Node.RimBlend > 0.0 && U > 0.0 ? Column.Rim : Blended;
            for (int32 K = 0; K < Nz; ++K)
            {
                const double Z = ZAt(K);
                double C = Air;
                for (const FWallProfile& W : Column.Walls)
                {
                    C = FMath::Min(C, ProfileAir(W.U, Z - W.Rim, W.Depth, W.Radius, W.bBank, W.Bank, W.Fillet, Ctx.Eps, W.ExtH));
                }
                if (Node.bFloorAboveRim)
                {
                    C = FMath::Min(C, Z - Column.Floor); // walls never cut below the floor
                }
                // edge= rounds the corner between the wall and the rim level only. Rounding against
                // everything earlier would also round against a level's vertical side where it
                // runs close to the wall, and the varying gap between the two outlines then shows
                // as vertical flutes down the wall.
                const double Carved = FMath::Min(C, U);
                Acc[K] = FMath::Max(Acc[K], Carved);
                const double BelowRim = Z - Column.Rim;
                if (Node.Edge > 0.0 && Acc[K] <= 0.0 && BelowRim <= 0.0 && BelowRim > -Node.Edge
                    && Carved <= 0.0 && Carved > -Node.Edge)
                {
                    // Only in the corner square below the rim level and outside the wall, and only
                    // where the solid so far reaches it: RoundMax never falls below max(), so used
                    // anywhere else it would clear every solid standing above the rim level. The
                    // square's zero sides are included so samples on them leave the corner too.
                    Acc[K] = FMath::Max(Acc[K], RoundMax(BelowRim, Carved, Node.Edge));
                }
                if (bBlend)
                {
                    // Fill only: a deck above the rim is a real level (the rim runs over several), and
                    // cutting it down to a smoothed rim would carve a ramp into it.
                    Acc[K] = FMath::Min(Acc[K], Z - Blended);
                }
                if (bCap)
                {
                    Acc[K] = FMath::Max(Acc[K], FMath::Min(Z - CapDeck, CapBand));
                }
                if (Node.bFloorAboveRim)
                {
                    // The floor inside the rim is solid, so where it rises above the rim it is added.
                    // Continuous across the outline (a floor-above-rim mask would crack where the
                    // rim height jumps along the medial axis).
                    Acc[K] = FMath::Min(Acc[K], FMath::Max(Z - Column.Floor, -U));
                }
            }
            break;
        }
        case EKind::Mound:
        {
            const double Base = Node.Base.IsSet() ? Node.Base.Eval(X, Y) : Deck;
            if (FMath::IsNaN(Base))
            {
                break;
            }
            const double D = Node.MoundDistance(X, Y);
            const double Top = Base + Node.MoundHeight(D);
            const double Side = D - Node.Shoulder;
            for (int32 K = 0; K < Nz; ++K)
            {
                Acc[K] = FMath::Min(Acc[K], FMath::Max(Side, ZAt(K) - Top));
            }
            break;
        }
        case EKind::Box:
        case EKind::Sphere:
        case EKind::Capsule:
            for (int32 K = 0; K < Nz; ++K)
            {
                Acc[K] = FMath::Min(Acc[K], ShapeDistance(Node, FVector3d(X, Y, ZAt(K))));
            }
            break;
        default:
        {
            if (Scratch.Num() <= Depth)
            {
                Scratch.SetNum(Depth + 1);
            }
            TArray<double>& Inner = Scratch[Depth];
            Inner.Init(Air, Nz);
            double InnerDeck = Deck;
            EvalList(Node.Children, X, Y, I, J, InnerDeck, Inner.GetData(), Ctx, Scratch, Depth + 1);
            for (int32 K = 0; K < Nz; ++K)
            {
                switch (Node.Kind)
                {
                case EKind::Union:        Acc[K] = SMin(Acc[K], Inner[K], Node.Blend); break;
                case EKind::Subtract:     Acc[K] = SMax(Acc[K], -Inner[K], Node.Blend); break;
                default:                  Acc[K] = SMax(Acc[K], Inner[K], Node.Blend); break;
                }
            }
            break;
        }
        }
    }
}

// ---------------------------------------------------------------------------
// Per-generate preparation of carves: rim profile, wall runs, foot depth
// ---------------------------------------------------------------------------

// The sample lattice of one generate.

using FDeckFn = TFunctionRef<double(double, double)>;

// Periodic running median of window K (odd), then a periodic Gaussian of Sigma samples truncated
// at 4 sigma: the rim profile's filter.
void SmoothPeriodic(TArray<double>& H, int32 K, double Sigma)
{
    const int32 N = H.Num();
    TArray<double> Med;
    Med.SetNumUninitialized(N);
    TArray<double> Window;
    for (int32 I = 0; I < N; ++I)
    {
        Window.Reset();
        for (int32 O = -K / 2; O <= K / 2; ++O)
        {
            Window.Add(H[((I + O) % N + N) % N]);
        }
        Window.Sort();
        Med[I] = Window[Window.Num() / 2];
    }
    const int32 Radius = int32(4.0 * Sigma + 0.5);
    TArray<double> Weights;
    double Sum = 0.0;
    for (int32 O = -Radius; O <= Radius; ++O)
    {
        Weights.Add(FMath::Exp(-0.5 * O * O / (Sigma * Sigma)));
        Sum += Weights.Last();
    }
    for (int32 I = 0; I < N; ++I)
    {
        double V = 0.0;
        for (int32 O = -Radius; O <= Radius; ++O)
        {
            V += Weights[O + Radius] * Med[((I + O) % N + N) % N];
        }
        H[I] = V / Sum;
    }
}

// Separable Gaussian of Sigma cells over an MX x MY grid (index I * MY + J), edges held: the foot
// depth's blur.
void GaussianBlur2D(TArray<double>& Grid, int32 MX, int32 MY, double Sigma)
{
    const int32 Radius = int32(4.0 * Sigma + 0.5);
    TArray<double> Weights;
    double Sum = 0.0;
    for (int32 O = -Radius; O <= Radius; ++O)
    {
        Weights.Add(FMath::Exp(-0.5 * O * O / (Sigma * Sigma)));
        Sum += Weights.Last();
    }
    for (double& W : Weights)
    {
        W /= Sum;
    }
    TArray<double> Tmp;
    Tmp.SetNumUninitialized(Grid.Num());
    ParallelFor(MX, [&](int32 I)
    {
        for (int32 J = 0; J < MY; ++J)
        {
            double V = 0.0;
            for (int32 O = -Radius; O <= Radius; ++O)
            {
                V += Weights[O + Radius] * Grid[I * MY + FMath::Clamp(J + O, 0, MY - 1)];
            }
            Tmp[I * MY + J] = V;
        }
    });
    ParallelFor(MX, [&](int32 I)
    {
        for (int32 J = 0; J < MY; ++J)
        {
            double V = 0.0;
            for (int32 O = -Radius; O <= Radius; ++O)
            {
                V += Weights[O + Radius] * Tmp[FMath::Clamp(I + O, 0, MX - 1) * MY + J];
            }
            Grid[I * MY + J] = V;
        }
    });
}

bool PrepareCarve(FNode& Node, const FLattice& L, FDeckFn DeckHere, FString& Error)
{
    if (AnyFilletDeep(Node.Children))
    {
        if (!Node.Floor.IsSet())
        {
            Error = TEXT("fillet= inside a carve needs the carve's floor= (a depth= floor depends on the rim).");
            return false;
        }
        const FNode* Carve = &Node;
        PrepareFillets(Node.Children, [Carve](double X, double Y) { return Carve->Floor.Eval(X, Y); }, L);
    }
    Node.Cache = MakeShared<FCarveCache>();
    FCarveCache& C = *Node.Cache;
    const TArray<FVector2d>& P = Node.Outline.P;
    const int32 N = P.Num();
    for (int32 I = 0; I < N; ++I)
    {
        C.SegStart.Add(C.Length);
        C.Length += FVector2d::Distance(P[I], P[(I + 1) % N]);
    }

    // Walls: each outline segment belongs to the first wall whose select polygon holds its midpoint.
    TArray<int32> Owner;
    Owner.Init(INDEX_NONE, N);
    for (const FNode& Child : Node.Children)
    {
        if (Child.Kind != EKind::Wall)
        {
            continue;
        }
        const int32 WallIndex = C.Walls.Add(&Child);
        for (int32 I = 0; I < N; ++I)
        {
            const FVector2d Mid = 0.5 * (P[I] + P[(I + 1) % N]);
            if (Owner[I] == INDEX_NONE && Child.Outline.Signed(Mid.X, Mid.Y) > 0.0)
            {
                Owner[I] = WallIndex;
            }
        }
    }
    if (C.Walls.Num())
    {
        for (int32 W = INDEX_NONE; W < C.Walls.Num(); ++W)
        {
            FRun Run;
            Run.Wall = W == INDEX_NONE ? nullptr : C.Walls[W];
            for (int32 I = 0; I < N; ++I)
            {
                if (Owner[I] == W)
                {
                    Run.Segments.Add(I);
                }
            }
            if (Run.Segments.Num())
            {
                for (const int32 I : Run.Segments)
                {
                    if (!Run.Segments.Contains((I + N - 1) % N))
                    {
                        Run.FreeStarts.Add(I);
                    }
                    if (!Run.Segments.Contains((I + 1) % N))
                    {
                        Run.FreeEnds.Add(I);
                    }
                }
                C.Runs.Add(MoveTemp(Run));
            }
        }
    }

    // rim_smooth: the deck just outside the outline (median of three offsets), every tenth of the
    // window, then a running median over the window and a Gaussian of 0.15 window.
    if (Node.RimSmooth > 0.0)
    {
        const double Win = Node.RimSmooth;
        C.ProfileStep = Win / 10.0;
        const int32 Count = FMath::Max(3, FMath::CeilToInt32(C.Length / C.ProfileStep - 1.0e-9));
        double Area = 0.0;
        for (int32 I = 0; I < N; ++I)
        {
            Area += P[I].X * P[(I + 1) % N].Y - P[(I + 1) % N].X * P[I].Y;
        }
        TArray<FVector2d> Pts;
        Pts.SetNumUninitialized(Count);
        for (int32 K = 0, Seg = 0; K < Count; ++K)
        {
            const double S = K * C.ProfileStep;
            while (Seg + 1 < N && C.SegStart[Seg + 1] <= S)
            {
                ++Seg;
            }
            const double Len = (Seg + 1 < N ? C.SegStart[Seg + 1] : C.Length) - C.SegStart[Seg];
            Pts[K] = FMath::Lerp(P[Seg], P[(Seg + 1) % N], Len > 0.0 ? (S - C.SegStart[Seg]) / Len : 0.0);
        }
        C.Profile.SetNumUninitialized(Count);
        bool bMissing = false;
        for (int32 K = 0; K < Count; ++K)
        {
            FVector2d T = Pts[(K + 1) % Count] - Pts[(K + Count - 1) % Count];
            T /= FMath::Max(T.Length(), 1.0e-12);
            const FVector2d Out = Area > 0.0 ? FVector2d(T.Y, -T.X) : FVector2d(-T.Y, T.X);
            double H[3];
            int32 Idx = 0;
            for (const double O : { 0.15, 0.3, 0.5 })
            {
                const FVector2d Q = Pts[K] + Out * (O * Win);
                H[Idx++] = DeckHere(Q.X, Q.Y);
            }
            bMissing |= FMath::IsNaN(H[0]) || FMath::IsNaN(H[1]) || FMath::IsNaN(H[2]);
            C.Profile[K] = FMath::Max(FMath::Min(H[0], H[1]), FMath::Min(FMath::Max(H[0], H[1]), H[2]));
        }
        if (bMissing)
        {
            Error = TEXT("rim_smooth= reads the deck just outside the outline, and part of the outline has no heightfield or prism outside it.");
            return false;
        }
        if (Node.bRimAlong)
        {
            SmoothPeriodic(C.Profile, FMath::Max(1, FMath::RoundToInt32(Win / C.ProfileStep)) | 1, 1.5);
        }
        // lift: the walls' rim is the higher of the profile and the lift field at the rim point; the deck stays.
        for (const FNode& Lift : Node.Children)
        {
            if (Lift.Kind != EKind::Lift)
            {
                continue;
            }
            for (int32 K = 0; K < Count; ++K)
            {
                const double LX = Pts[K].X, LY = Pts[K].Y;
                const double Up = ModifiedHeight(Lift.Children, LX, LY, Lift.Z.Eval(LX, LY), [&Lift](double BX, double BY) { return Lift.Z.Eval(BX, BY); });
                C.Profile[K] = FMath::Max(C.Profile[K], Up);
            }
        }
    }

    C.Voxel = L.Voxel;
    if (Node.RimDepth.Num())
    {
        // rim_depth: each control point's projection on the outline, sorted along it.
        TArray<FVector2d> Cp;
        for (const FVector3d& Q : Node.RimDepth)
        {
            double S, Dist;
            NearestOnOutline(Node, nullptr, Q.X, Q.Y, S, Dist);
            Cp.Add(FVector2d(S, Q.Z));
        }
        Cp.Sort([](const FVector2d& A, const FVector2d& B) { return A.X < B.X; });
        for (const FVector2d& Q : Cp)
        {
            C.RimDepthS.Add(Q.X);
            C.RimDepthD.Add(Q.Y);
        }
    }

    if (Node.Foot <= 0.0)
    {
        return true;
    }

    // foot: the wall's depth is read at its foot, Foot inward along the outline's normal and then
    // at the transition's own plan width, twice; then blurred within 3 sigma inward of the foot.
    // Run (run_feet): one run only - its distance, normals and rim; radius RConst when > 0; the foot at
    // Toe when > 0; no bank weighting.
    const double V = L.Voxel;
    const double SigmaCells = Node.FootBlur / V;
    const int32 Pad = (SigmaCells > 0.0 ? int32(4.0 * SigmaCells + 0.5) : 0) + 1;
    const int32 MX = L.NX + 2 * Pad;
    const int32 MY = L.NY + 2 * Pad;
    const int64 Cells = int64(MX) * MY;
    auto XAt = [&](int32 I) { return L.X0 + (I - Pad) * V; };
    auto YAt = [&](int32 J) { return L.Y0 + (J - Pad) * V; };
    const bool bSmoothRim = !Node.Rim.IsSet() && Node.RimSmooth > 0.0;
    auto ComputeFoot = [&](const FRun* Run, double RConst, double Toe, TArray<double>& OutD, TArray<double>& OutR)
    {
        TArray<double> U, Rim, PerPoint, Gx, Gy, Wb, Tan, D, W;
        for (TArray<double>* A : { &U, &Rim, &PerPoint, &Gx, &Gy, &Wb, &Tan, &D, &W })
        {
            A->SetNumZeroed(int32(Cells));
        }
        auto RimHere = [&](double X, double Y)
        {
            if (Run && bSmoothRim)
            {
                double S, Dist;
                NearestOnOutline(Node, &Run->Segments, X, Y, S, Dist);
                return ProfileAt(C, S);
            }
            return RimAt(Node, X, Y, Node.Rim.IsSet() || Node.RimSmooth > 0.0 ? 0.0 : DeckHere(X, Y));
        };
        auto RadiusHere = [&](double X, double Y, double Depth, double Pp)
        {
            return RConst > 0.0 ? RConst : RadiusAt(Node, X, Y, Depth, Pp);
        };
        ParallelFor(MX, [&](int32 I)
        {
            for (int32 J = 0; J < MY; ++J)
            {
                const int64 K = int64(I) * MY + J;
                const double X = XAt(I);
                const double Y = YAt(J);
                U[K] = Node.RadiusPerPoint.Num() ? Node.Outline.Signed(X, Y, &Node.RadiusPerPoint, &PerPoint[K]) : Node.Outline.Signed(X, Y);
                if (Run && U[K] > 0.0)
                {
                    double S, Dist;
                    NearestOnOutline(Node, &Run->Segments, X, Y, S, Dist);
                    U[K] = Dist;
                }
                Rim[K] = RimHere(X, Y);
                if (!Run && C.Walls.Num())
                {
                    // Bank weight: 1 where the nearest rim point lies in a wall's select polygon, falling
                    // to 0 at 5 sigma from it; the slope is that of the nearest wall.
                    double S, Dist;
                    NearestOnOutline(Node, nullptr, X, Y, S, Dist);
                    int32 Seg = 0;
                    while (Seg + 1 < N && C.SegStart[Seg + 1] <= S)
                    {
                        ++Seg;
                    }
                    const double Len = FVector2d::Distance(P[Seg], P[(Seg + 1) % N]);
                    const FVector2d Q = FMath::Lerp(P[Seg], P[(Seg + 1) % N], Len > 0.0 ? (S - C.SegStart[Seg]) / Len : 0.0);
                    double Best = TNumericLimits<double>::Max();
                    double Deg = 45.0;
                    for (const FNode* Wall : C.Walls)
                    {
                        if (!Wall->bBank)
                        {
                            continue;   // a radius run keeps the template's plan width
                        }
                        const double Ds = FMath::Max(-Wall->Outline.Signed(Q.X, Q.Y), 0.0);
                        if (Ds < Best)
                        {
                            Best = Ds;
                            Deg = Wall->Bank;
                        }
                    }
                    Wb[K] = 1.0 - Ramp(Best, 5.0 * Node.FootBlur);
                    Tan[K] = FMath::Tan(FMath::DegreesToRadians(Deg));
                }
            }
        });
        // Central differences inside, one-sided at the edges.
        ParallelFor(MX, [&](int32 I)
        {
            for (int32 J = 0; J < MY; ++J)
            {
                const int64 K = int64(I) * MY + J;
                const int32 I0 = FMath::Max(I - 1, 0), I1 = FMath::Min(I + 1, MX - 1);
                const int32 J0 = FMath::Max(J - 1, 0), J1 = FMath::Min(J + 1, MY - 1);
                Gx[K] = (U[int64(I1) * MY + J] - U[int64(I0) * MY + J]) / ((I1 - I0) * V);
                Gy[K] = (U[int64(I) * MY + J1] - U[int64(I) * MY + J0]) / ((J1 - J0) * V);
                W[K] = Node.Foot;
            }
        });
        for (int32 Pass = 0; Pass < 2; ++Pass)
        {
            ParallelFor(MX, [&](int32 I)
            {
                for (int32 J = 0; J < MY; ++J)
                {
                    const int64 K = int64(I) * MY + J;
                    const double Step = FMath::Max(W[K] - U[K], 0.0);
                    const double GN = FMath::Max(FMath::Sqrt(Gx[K] * Gx[K] + Gy[K] * Gy[K]), 1.0e-12);
                    const double FX = XAt(I) + Gx[K] / GN * Step;
                    const double FY = YAt(J) + Gy[K] / GN * Step;
                    D[K] = FMath::Max(Rim[K] - FloorAt(Node, FX, FY, RimHere(FX, FY)), 0.0);
                    const double R = RadiusHere(XAt(I), YAt(J), D[K], PerPoint[K]);
                    W[K] = Toe > 0.0 ? Toe : ArcWidth(D[K], R, Node.TransH);
                    if (!Run && C.Walls.Num())
                    {
                        W[K] += Wb[K] * (D[K] / Tan[K] - W[K]);
                    }
                }
            });
        }
        if (SigmaCells > 0.0 && !Node.bFootNone)
        {
            TArray<double> Blurred;
            Blurred.SetNumUninitialized(int32(Cells));
            for (int64 K = 0; K < Cells; ++K)
            {
                Blurred[K] = Node.bFootFloor ? Rim[K] - D[K] : D[K];
            }
            GaussianBlur2D(Blurred, MX, MY, SigmaCells);
            for (int64 K = 0; K < Cells; ++K)
            {
                const double A = Ramp(W[K] + 3.0 * Node.FootBlur - U[K], 3.0 * Node.FootBlur);
                D[K] = Node.bFootFloor ? FMath::Max(Rim[K] - (A * Blurred[K] + (1.0 - A) * (Rim[K] - D[K])), 0.0)
                                       : A * Blurred[K] + (1.0 - A) * D[K];
            }
        }
        OutD.SetNumUninitialized(L.NX * L.NY);
        OutR.SetNumUninitialized(L.NX * L.NY);
        for (int32 I = 0; I < L.NX; ++I)
        {
            for (int32 J = 0; J < L.NY; ++J)
            {
                const int64 K = int64(I + Pad) * MY + (J + Pad);
                OutD[int64(I) * L.NY + J] = D[K];
                OutR[int64(I) * L.NY + J] = RadiusHere(XAt(I + Pad), YAt(J + Pad), D[K], PerPoint[K]);
            }
        }
    };
    C.NY = L.NY;
    ComputeFoot(nullptr, 0.0, 0.0, C.FootDepth, C.FootRadius);
    if (Node.bRunFeet)
    {
        // run_feet: the template run and every radius run sample their own foot.
        C.RunFootDepth.SetNum(C.Runs.Num());
        C.RunFootRadius.SetNum(C.Runs.Num());
        for (int32 R = 0; R < C.Runs.Num(); ++R)
        {
            const FNode* Wall = C.Runs[R].Wall;
            if (Wall && (Wall->bBank || !Wall->bWallCarve || Wall->WallDepth > 0.0))
            {
                continue;
            }
            ComputeFoot(&C.Runs[R], Wall ? Wall->StepRadius : 0.0, Wall ? Wall->WallToe : 0.0, C.RunFootDepth[R], C.RunFootRadius[R]);
        }
    }
    return true;
}

// Prepares every carve of a block; DeckBefore gives the deck where the block starts.
bool PrepareList(TArray<FNode>& Nodes, const FLattice& L, FDeckFn DeckBefore, FString& Error)
{
    for (int32 Index = 0; Index < Nodes.Num(); ++Index)
    {
        FNode& Node = Nodes[Index];
        auto DeckHere = [&Nodes, Index, &DeckBefore](double X, double Y)
        {
            return DeckAt(Nodes, Index, X, Y, DeckBefore(X, Y));
        };
        if (Node.Kind == EKind::Carve)
        {
            if (!PrepareCarve(Node, L, DeckHere, Error))
            {
                return false;
            }
        }
        else if (Node.Kind == EKind::Prism && AnyFilletDeep(Node.Children))
        {
            const FNode* Prism = &Node;
            PrepareFillets(Node.Children, [Prism](double X, double Y) { return Prism->Top.Eval(X, Y); }, L);
        }
        else if (Node.Kind == EKind::Union || Node.Kind == EKind::Subtract || Node.Kind == EKind::Intersection)
        {
            if (!PrepareList(Node.Children, L, DeckHere, Error))
            {
                return false;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Building the tree from the AST
// ---------------------------------------------------------------------------

// Reads `<Name>.npy` (2-D little-endian float32/float64, C order) and `<Name minus .npy>.json`
// ({x0, y0, cell}).
bool LoadGrid(const FString& Path, FGrid& Out, FString& OutError)
{
    TArray<uint8> Bytes;
    if (!FFileHelper::LoadFileToArray(Bytes, *Path, FILEREAD_Silent))
    {
        OutError = FString::Printf(TEXT("grid file '%s' cannot be read."), *Path);
        return false;
    }
    if (Bytes.Num() < 10 || FMemory::Memcmp(Bytes.GetData(), "\x93NUMPY", 6) != 0)
    {
        OutError = FString::Printf(TEXT("grid file '%s' is not a .npy array."), *Path);
        return false;
    }
    const uint8 Major = Bytes[6];
    int32 HeaderLen = 0;
    int32 HeaderStart = 0;
    if (Major == 1)
    {
        HeaderLen = Bytes[8] | (Bytes[9] << 8);
        HeaderStart = 10;
    }
    else if (Bytes.Num() >= 12)
    {
        HeaderLen = Bytes[8] | (Bytes[9] << 8) | (Bytes[10] << 16) | (Bytes[11] << 24);
        HeaderStart = 12;
    }
    if (HeaderLen <= 0 || HeaderStart + HeaderLen > Bytes.Num())
    {
        OutError = FString::Printf(TEXT("grid file '%s' has a truncated .npy header."), *Path);
        return false;
    }
    FString Header;
    Header.Reserve(HeaderLen);
    for (int32 I = 0; I < HeaderLen; ++I)
    {
        Header.AppendChar(TCHAR(Bytes[HeaderStart + I]));
    }

    int32 Width = 0;
    if (Header.Contains(TEXT("'<f4'")))
    {
        Width = 4;
    }
    else if (Header.Contains(TEXT("'<f8'")))
    {
        Width = 8;
    }
    if (Width == 0 || Header.Contains(TEXT("'fortran_order': True")))
    {
        OutError = FString::Printf(TEXT("grid file '%s' must be a C-order little-endian float32 or float64 array."), *Path);
        return false;
    }
    const int32 ShapeAt = Header.Find(TEXT("'shape':"));
    const int32 Open = ShapeAt == INDEX_NONE ? INDEX_NONE : Header.Find(TEXT("("), ESearchCase::CaseSensitive, ESearchDir::FromStart, ShapeAt);
    const int32 Close = Open == INDEX_NONE ? INDEX_NONE : Header.Find(TEXT(")"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Open);
    TArray<FString> Dims;
    if (Close != INDEX_NONE)
    {
        Header.Mid(Open + 1, Close - Open - 1).ParseIntoArray(Dims, TEXT(","), true);
    }
    Dims.RemoveAll([](const FString& S) { return S.TrimStartAndEnd().IsEmpty(); });
    if (Dims.Num() != 2)
    {
        OutError = FString::Printf(TEXT("grid file '%s' must hold a 2-D array (rows along +Y, columns along +X)."), *Path);
        return false;
    }
    Out.Rows = FCString::Atoi(*Dims[0].TrimStartAndEnd());
    Out.Cols = FCString::Atoi(*Dims[1].TrimStartAndEnd());
    const int64 Count = int64(Out.Rows) * Out.Cols;
    const int32 DataStart = HeaderStart + HeaderLen;
    if (Out.Rows < 1 || Out.Cols < 1 || DataStart + Count * Width > Bytes.Num())
    {
        OutError = FString::Printf(TEXT("grid file '%s' is shorter than its %d x %d shape."), *Path, Out.Rows, Out.Cols);
        return false;
    }
    Out.Values.SetNumUninitialized(Count);
    for (int64 I = 0; I < Count; ++I)
    {
        const uint8* Src = Bytes.GetData() + DataStart + I * Width;
        if (Width == 4)
        {
            float V;
            FMemory::Memcpy(&V, Src, 4);
            Out.Values[I] = V;
        }
        else
        {
            double V;
            FMemory::Memcpy(&V, Src, 8);
            Out.Values[I] = V;
        }
        if (!FMath::IsFinite(Out.Values[I]))
        {
            OutError = FString::Printf(TEXT("grid file '%s' holds a non-finite value at index %lld."), *Path, I);
            return false;
        }
    }

    const FString MetaPath = FPaths::ChangeExtension(Path, TEXT("json"));
    FString MetaText;
    TSharedPtr<FJsonObject> Meta;
    if (!FFileHelper::LoadFileToString(MetaText, *MetaPath)
        || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(MetaText), Meta) || !Meta.IsValid()
        || !Meta->HasTypedField<EJson::Number>(TEXT("x0")) || !Meta->HasTypedField<EJson::Number>(TEXT("y0"))
        || !Meta->HasTypedField<EJson::Number>(TEXT("cell")))
    {
        OutError = FString::Printf(TEXT("grid file '%s' needs a sidecar '%s' holding {\"x0\", \"y0\", \"cell\"}."),
            *Path, *MetaPath);
        return false;
    }
    Out.X0 = Meta->GetNumberField(TEXT("x0"));
    Out.Y0 = Meta->GetNumberField(TEXT("y0"));
    Out.Cell = Meta->GetNumberField(TEXT("cell"));
    if (!(Out.Cell > 0.0))
    {
        OutError = FString::Printf(TEXT("grid sidecar '%s' has a non-positive cell size."), *MetaPath);
        return false;
    }
    return true;
}

struct FBuilder
{
    FString SourceDir;
    TMap<FString, TSharedPtr<FGrid>> Grids;
    FString Error;

    bool Fail(const FPwOp& Op, FString Message)
    {
        if (Error.IsEmpty())
        {
            Error = FString::Printf(TEXT("line %d: '%s': %s"), Op.Line, *Op.OpName, *Message);
        }
        return false;
    }

    bool ReadField(const FPwOp& Op, const TCHAR* Slot, FField& Out)
    {
        using namespace PwValueRead;
        const FString S(Slot);
        if (const FPwValue* V = FindValue(Op.Params, *S))
        {
            Out.Type = FField::EType::Constant;
            Out.C = V->Number;
        }
        else if (const FPwValue* Pl = FindValue(Op.Params, *(S + TEXT("_plane"))))
        {
            Out.Type = FField::EType::Plane;
            Out.Plane = FVector3d(Pl->Tuple[0], Pl->Tuple[1], Pl->Tuple[2]);
        }
        else if (HasValue(Op.Params, *(S + TEXT("_points"))))
        {
            Out.Type = FField::EType::Points;
            for (const FVector& P : GetPointList3(Op.Params, *(S + TEXT("_points"))))
            {
                Out.Points.Add(FVector3d(P));
            }
            if (Out.Points.Num() == 0)
            {
                return Fail(Op, FString::Printf(TEXT("%s_points= holds no points."), Slot));
            }
        }
        else if (HasValue(Op.Params, *(S + TEXT("_grid"))))
        {
            FString File = GetString(Op.Params, *(S + TEXT("_grid")));
            if (FPaths::IsRelative(File))
            {
                if (SourceDir.IsEmpty())
                {
                    return Fail(Op, FString::Printf(TEXT("%s_grid=\"%s\" is relative, and inline source has no directory to resolve it against. Compile from a file, or give an absolute path."), Slot, *File));
                }
                File = FPaths::Combine(SourceDir, File);
            }
            FPaths::NormalizeFilename(File);
            FPaths::CollapseRelativeDirectories(File);
            TSharedPtr<FGrid>& Cached = Grids.FindOrAdd(File);
            if (!Cached.IsValid())
            {
                TSharedPtr<FGrid> Loaded = MakeShared<FGrid>();
                FString LoadError;
                if (!LoadGrid(File, *Loaded, LoadError))
                {
                    Grids.Remove(File);
                    return Fail(Op, LoadError);
                }
                Cached = Loaded;
            }
            Out.Type = FField::EType::Grid;
            Out.Grid = Cached;
        }
        return true;
    }

    bool ReadOutline(const FPwOp& Op, const TCHAR* Name, FOutline& Out)
    {
        for (const FVector2D& P : PwValueRead::GetPointList2(Op.Params, Name))
        {
            Out.P.Add(FVector2d(P));
        }
        if (Out.P.Num() >= 2 && Out.P[0].Equals(Out.P.Last()))
        {
            Out.P.Pop(); // an explicitly closed ring
        }
        return Out.P.Num() >= 3 ? true : Fail(Op, FString::Printf(TEXT("%s= needs at least 3 distinct points."), Name));
    }

    bool BuildList(const TArray<FPwOp>& Ops, TArray<FNode>& Out)
    {
        for (const FPwOp& Op : Ops)
        {
            FNode& Node = Out.AddDefaulted_GetRef();
            if (!Build(Op, Node))
            {
                return false;
            }
        }
        return true;
    }

    // A prism's or carve's block: flat, raise and mound shape its height field; wall (carve only)
    // gives a run of its rim its own bank.
    bool BuildModifiers(const FPwOp& Op, FNode& Node)
    {
        using namespace PwValueRead;
        for (const FPwOp& Child : Op.Children)
        {
            if (Child.OpName == TEXT("toe"))
            {
                // A toe run of the flat just before it.
                FNode* Flat = Node.Children.Num() && Node.Children.Last().Kind == EKind::Flat ? &Node.Children.Last() : nullptr;
                if (!Flat)
                {
                    return Fail(Child, TEXT("toe splits the toe of the flat it follows; put it right after a flat statement (or another toe)."));
                }
                FFlatRun& T = Flat->FlatRuns.AddDefaulted_GetRef();
                if (!ReadOutline(Child, TEXT("select"), T.Select))
                {
                    return false;
                }
                T.bR = HasValue(Child.Params, TEXT("radius"));
                T.R = FMath::Max(GetNumber(Child.Params, TEXT("radius"), 0.0), 0.0);
                T.bRTop = HasValue(Child.Params, TEXT("radius_top"));
                T.RTop = FMath::Max(GetNumber(Child.Params, TEXT("radius_top"), 0.0), 0.0);
                T.bFlat = GetBool(Child.Params, TEXT("flat"), false);
                T.WMax = HasValue(Child.Params, TEXT("w_max")) ? FMath::Max(GetNumber(Child.Params, TEXT("w_max"), 0.0), 0.0) : 1.0e12;
                T.End = FMath::Max(GetNumber(Child.Params, TEXT("end"), 0.0), 0.0);
                if (CountSlot(Child, TEXT("z_top")) > 0)
                {
                    if (!ReadField(Child, TEXT("z_top"), T.ZTop))
                    {
                        return false;
                    }
                    T.bZTop = true;
                }
                if (!T.bFlat && T.bR && !(T.R > 0.0))
                {
                    return Fail(Child, TEXT("radius= must be greater than 0."));
                }
                continue;
            }
            FNode& ChildNode = Node.Children.AddDefaulted_GetRef();
            const FString& ChildName = Child.OpName;
            if (ChildName == TEXT("lift"))
            {
                ChildNode.Kind = EKind::Lift;
                if (!ReadField(Child, TEXT("z"), ChildNode.Z) || !BuildModifiers(Child, ChildNode))
                {
                    return false;
                }
                if (ChildNode.Children.ContainsByPredicate([](const FNode& N) { return N.Kind == EKind::Wall || N.Kind == EKind::Mound || N.Kind == EKind::Lift; }))
                {
                    return Fail(Child, TEXT("a lift's block shapes its own surface with flat, toe, raise, cone, cradle and level statements."));
                }
            }
            else if (ChildName == TEXT("level"))
            {
                ChildNode.Kind = EKind::Level;
                ChildNode.bLevelMin = GetIdentifier(Child.Params, TEXT("with"), TEXT("max")) == TEXT("min");
                if (!ReadField(Child, TEXT("z"), ChildNode.Z) || !BuildModifiers(Child, ChildNode))
                {
                    return false;
                }
                if (ChildNode.Children.ContainsByPredicate([](const FNode& N) { return N.Kind == EKind::Wall || N.Kind == EKind::Mound; }))
                {
                    return Fail(Child, TEXT("a level's block shapes its own surface with flat, toe, raise, cone, cradle and level statements; walls and mounds belong to the carve or prism."));
                }
            }
            else if (ChildName == TEXT("flat"))
            {
                ChildNode.Kind = EKind::Flat;
                ChildNode.StepRadius = GetNumber(Child.Params, TEXT("radius"), 0.0);
                ChildNode.bRadiusTop = HasValue(Child.Params, TEXT("radius_top"));
                ChildNode.RadiusTop = FMath::Max(GetNumber(Child.Params, TEXT("radius_top"), 0.0), 0.0);
                if (!(ChildNode.StepRadius > 0.0))
                {
                    return Fail(Child, TEXT("radius= must be greater than 0."));
                }
                if (!ReadOutline(Child, TEXT("outline"), ChildNode.Outline) || !ReadField(Child, TEXT("z"), ChildNode.Z))
                {
                    return false;
                }
                if (CountSlot(Child, TEXT("z_top")) > 0)
                {
                    if (!ReadField(Child, TEXT("z_top"), ChildNode.ZTop))
                    {
                        return false;
                    }
                    ChildNode.bZTop = true;
                }
            }
            else if (ChildName == TEXT("cone"))
            {
                ChildNode.Kind = EKind::Cone;
                ChildNode.ConeApex = FVector3d(GetVector3(Child.Params, TEXT("at"), FVector::ZeroVector));
                ChildNode.ConeAxes = FVector2d(GetVector2(Child.Params, TEXT("axes"), FVector2D::ZeroVector));
                ChildNode.ConeBack = HasValue(Child.Params, TEXT("a_back")) ? GetNumber(Child.Params, TEXT("a_back"), 0.0) : ChildNode.ConeAxes.X;
                ChildNode.ConeAngle = GetNumber(Child.Params, TEXT("angle"), 0.0);
                ChildNode.StepRadius = FMath::Max(GetNumber(Child.Params, TEXT("radius"), 0.0), 0.0);
                ChildNode.RadiusTop = FMath::Max(GetNumber(Child.Params, TEXT("radius_top"), 0.0), 0.0);
                ChildNode.bConeZRef = HasValue(Child.Params, TEXT("zref"));
                ChildNode.ConeZRef = GetNumber(Child.Params, TEXT("zref"), 0.0);
                ChildNode.bConeSProfile = GetBool(Child.Params, TEXT("s_profile"), false);
                ChildNode.ConeFootD = HasValue(Child.Params, TEXT("foot_d")) ? FMath::Max(GetNumber(Child.Params, TEXT("foot_d"), 0.0), 0.0) : -1.0;
                for (const FVector2D& Row : GetPointList2(Child.Params, TEXT("foot_d_by_height")))
                {
                    ChildNode.ConeFootDByH.Add(FVector2d(Row));
                }
                ChildNode.ConeFootDByH.Sort([](const FVector2d& A, const FVector2d& B) { return A.X < B.X; });
                if ((ChildNode.ConeFootD >= 0.0 || ChildNode.ConeFootDByH.Num()) && !ChildNode.bConeSProfile)
                {
                    return Fail(Child, TEXT("foot_d= and foot_d_by_height= place an S-profile foot; they need s_profile=true."));
                }
                ChildNode.Fillet = FMath::Max(GetNumber(Child.Params, TEXT("fillet"), 0.0), 0.0);
                if (!(ChildNode.ConeAxes.X > 0.0 && ChildNode.ConeAxes.Y > 0.0 && ChildNode.ConeBack > 0.0))
                {
                    return Fail(Child, TEXT("cone needs axes=(a, b) > 0 (and a_back > 0 when written)."));
                }
                if (ChildNode.bConeSProfile && !(ChildNode.StepRadius + ChildNode.RadiusTop > 0.0))
                {
                    return Fail(Child, TEXT("s_profile=true needs radius= (the foot) or radius_top= (the crest) greater than 0."));
                }
            }
            else if (ChildName == TEXT("raise"))
            {
                ChildNode.Kind = EKind::Raise;
                ChildNode.bBank = HasValue(Child.Params, TEXT("bank"));
                ChildNode.Bank = GetNumber(Child.Params, TEXT("bank"), 45.0);
                ChildNode.bStepRadius = HasValue(Child.Params, TEXT("radius"));
                ChildNode.StepRadius = FMath::Max(GetNumber(Child.Params, TEXT("radius"), 0.0), 0.0);
                ChildNode.RadiusTop = FMath::Max(GetNumber(Child.Params, TEXT("radius_top"), 0.0), 0.0);
                const FString RaiseFoot = GetIdentifier(Child.Params, TEXT("foot"), TEXT("base"));
                ChildNode.bOnFloor = RaiseFoot == TEXT("floor") || RaiseFoot == TEXT("below");
                ChildNode.bBelow = RaiseFoot == TEXT("below");
                ChildNode.Fillet = FMath::Max(GetNumber(Child.Params, TEXT("fillet"), 0.0), 0.0);
                if (ChildNode.bBank && !(ChildNode.Bank > 0.0 && ChildNode.Bank < 90.0))
                {
                    return Fail(Child, TEXT("bank= is a slope in degrees and must lie strictly between 0 and 90."));
                }
                if (!ChildNode.bBank && !(ChildNode.StepRadius + ChildNode.RadiusTop > 0.0))
                {
                    return Fail(Child, TEXT("a raise without bank= is a roller and needs radius= (or radius_top=) greater than 0."));
                }
                if (HasValue(Child.Params, TEXT("path")))
                {
                    ChildNode.MoundShape = FNode::EMoundShape::Path;
                    for (const FVector2D& P : GetPointList2(Child.Params, TEXT("path")))
                    {
                        ChildNode.Path.Add(FVector2d(P));
                    }
                    if (ChildNode.Path.Num() < 2)
                    {
                        return Fail(Child, TEXT("path= needs at least 2 points."));
                    }
                }
                else
                {
                    ChildNode.MoundShape = FNode::EMoundShape::Outline;
                    if (!ReadOutline(Child, TEXT("outline"), ChildNode.Outline))
                    {
                        return false;
                    }
                }
                for (const FVector2D& Row : GetPointList2(Child.Params, TEXT("z_along")))
                {
                    ChildNode.ZAlong.Add(FVector2d(Row));
                }
                ChildNode.ZAlong.Sort([](const FVector2d& A, const FVector2d& B) { return A.X < B.X; });
                if (ChildNode.ZAlong.Num() && ChildNode.MoundShape != FNode::EMoundShape::Path)
                {
                    return Fail(Child, TEXT("z_along= gives the crest height along a path; it needs path=."));
                }
                if (ChildNode.ZAlong.IsEmpty() && !ReadField(Child, TEXT("z"), ChildNode.Z))
                {
                    return false;
                }
                ChildNode.bLate = GetBool(Child.Params, TEXT("late"), false);
                if (ChildNode.bLate)
                {
                    if (ChildNode.bBank)
                    {
                        return Fail(Child, TEXT("late=true is for rollers (radius= / radius_top=, no bank=)."));
                    }
                    ChildNode.bOnFloor = true;     // a late roller stands on the floor after the flats
                    ChildNode.bBelow = false;
                }
                if (HasValue(Child.Params, TEXT("mask")) && !ReadOutline(Child, TEXT("mask"), ChildNode.RaiseMask))
                {
                    return false;
                }
            }
            else if (ChildName == TEXT("cradle"))
            {
                ChildNode.Kind = EKind::Cradle;
                ChildNode.CradleAt = FVector3d(GetVector3(Child.Params, TEXT("at"), FVector::ZeroVector));
                ChildNode.CradleRadius = GetNumber(Child.Params, TEXT("radius"), 0.0);
                ChildNode.CradleShell = FMath::Max(GetNumber(Child.Params, TEXT("shell"), 0.0), 0.0);
                ChildNode.CradleFoot = FMath::Max(GetNumber(Child.Params, TEXT("radius_foot"), 0.0), 0.0);
                const FVector2D Open = GetVector2(Child.Params, TEXT("open"), FVector2D::ZeroVector);
                if (!(ChildNode.CradleRadius > 0.0) || Open.IsNearlyZero())
                {
                    return Fail(Child, TEXT("cradle needs radius= > 0 and a non-zero open= direction."));
                }
                ChildNode.CradleOpen = FVector2d(Open).GetSafeNormal();
                ChildNode.bCradlePhi = HasValue(Child.Params, TEXT("phi"));
                ChildNode.CradlePhi = FVector2d(GetVector2(Child.Params, TEXT("phi"), FVector2D::ZeroVector));
                ChildNode.CradleLipOff = GetNumber(Child.Params, TEXT("lip_off"), 0.0);
                ChildNode.bCradleOnSurface = GetIdentifier(Child.Params, TEXT("foot"), TEXT("floor")) == TEXT("surface");
                ChildNode.bCradleMoundCap = GetBool(Child.Params, TEXT("mound_cap"), false);
                ChildNode.bCradleEnd = HasValue(Child.Params, TEXT("end_deg"));
                ChildNode.CradleEndDeg = GetNumber(Child.Params, TEXT("end_deg"), 0.0);
                ChildNode.bCradleInnerShell = GetIdentifier(Child.Params, TEXT("inner"), TEXT("sphere")) == TEXT("shell");
                ChildNode.bCradleMouth = HasValue(Child.Params, TEXT("mouth_z_top"));
                ChildNode.bCradleMoundAll = GetBool(Child.Params, TEXT("mound_all"), false);
                ChildNode.Fillet = FMath::Max(GetNumber(Child.Params, TEXT("fillet"), 0.0), 0.0);
                ChildNode.CradleBowlFlat = HasValue(Child.Params, TEXT("bowl_flat")) ? FMath::Max(GetNumber(Child.Params, TEXT("bowl_flat"), 0.0), 0.0) : -1.0;
                if (ChildNode.CradleBowlFlat >= 2.0 * ChildNode.CradleRadius && ChildNode.CradleRadius > 0.0)
                {
                    return Fail(Child, TEXT("bowl_flat= must be narrower than the bowl (2 * radius)."));
                }
                ChildNode.MouthFlat = FMath::Max(GetNumber(Child.Params, TEXT("mouth_flat"), 0.0), 0.0);
                ChildNode.MouthR = FMath::Max(GetNumber(Child.Params, TEXT("mouth_radius"), 0.0), 0.0);
                ChildNode.MouthRTop = FMath::Max(GetNumber(Child.Params, TEXT("mouth_radius_top"), 0.0), 0.0);
                ChildNode.MouthZTop = GetNumber(Child.Params, TEXT("mouth_z_top"), 0.0);
                if (ChildNode.bCradleEnd && !(ChildNode.CradleEndDeg > 0.0 && ChildNode.CradleEndDeg < 90.0))
                {
                    return Fail(Child, TEXT("end_deg= is a slope in degrees and must lie strictly between 0 and 90."));
                }
            }
            else if (ChildName == TEXT("wall"))
            {
                ChildNode.Kind = EKind::Wall;
                ChildNode.bBank = HasValue(Child.Params, TEXT("bank"));
                ChildNode.Bank = GetNumber(Child.Params, TEXT("bank"), 45.0);
                ChildNode.bStepRadius = HasValue(Child.Params, TEXT("radius"));
                ChildNode.StepRadius = FMath::Max(GetNumber(Child.Params, TEXT("radius"), 0.0), 0.0);
                ChildNode.bWallCarve = GetBool(Child.Params, TEXT("carve"), true);
                ChildNode.WallExt = FMath::Max(GetNumber(Child.Params, TEXT("ext"), 0.0), 0.0);
                ChildNode.WallToe = FMath::Max(GetNumber(Child.Params, TEXT("toe"), 0.0), 0.0);
                ChildNode.bWallEndCut = GetBool(Child.Params, TEXT("end_cut"), false);
                ChildNode.WallDepth = FMath::Max(GetNumber(Child.Params, TEXT("depth"), 0.0), 0.0);
                if ((CountSlot(Child, TEXT("rim")) > 0 && !ReadField(Child, TEXT("rim"), ChildNode.WallRim))
                    || (CountSlot(Child, TEXT("knee")) > 0 && !ReadField(Child, TEXT("knee"), ChildNode.WallKnee)))
                {
                    return false;
                }
                if (ChildNode.WallKnee.IsSet() && !ChildNode.bBank)
                {
                    return Fail(Child, TEXT("knee… is where a straight bank's face starts; it needs bank=."));
                }
                if ((ChildNode.WallToe > 0.0 || ChildNode.WallDepth > 0.0) && (ChildNode.bBank || !(ChildNode.StepRadius > 0.0)))
                {
                    return Fail(Child, TEXT("toe= and depth= shape a radius run: they need radius= > 0 and no bank=."));
                }
                if (ChildNode.bBank && !(ChildNode.Bank > 0.0 && ChildNode.Bank < 90.0))
                {
                    return Fail(Child, TEXT("bank= is a slope in degrees and must lie strictly between 0 and 90."));
                }
                if (ChildNode.bWallCarve && !ChildNode.bBank && !(ChildNode.StepRadius > 0.0))
                {
                    return Fail(Child, TEXT("wall needs bank= (a straight bank), radius= > 0 (a transition of its own radius) or carve=false."));
                }
                if (ChildNode.WallExt > 0.0 && !ChildNode.bBank)
                {
                    return Fail(Child, TEXT("ext= is the vertical face above a straight bank; it needs bank=."));
                }
                if (!ReadOutline(Child, TEXT("select"), ChildNode.Outline))
                {
                    return false;
                }
            }
            else if (!BuildMound(Child, ChildNode))
            {
                return false;
            }
        }
        for (FNode& Child : Node.Children)
        {
            if (Child.Kind == EKind::Flat)
            {
                BuildNonFlatToe(Child);
            }
        }
        return true;
    }

    // The flat's outline minus every flat=true run's select polygon, as segments (the toe a flat run hands over to).
    static void BuildNonFlatToe(FNode& M)
    {
        M.NonFlatToe.Reset();
        TArray<const FOutline*> Flats;
        for (const FFlatRun& T : M.FlatRuns)
        {
            if (T.bFlat && T.End > 0.0)
            {
                Flats.Add(&T.Select);
            }
        }
        if (Flats.IsEmpty())
        {
            return;
        }
        TArray<const FOutline*> AllFlat;
        for (const FFlatRun& T : M.FlatRuns)
        {
            if (T.bFlat)
            {
                AllFlat.Add(&T.Select);
            }
        }
        const TArray<FVector2d>& P = M.Outline.P;
        const int32 N = P.Num();
        for (int32 I = 0; I < N; ++I)
        {
            const FVector2d A = P[I];
            const FVector2d B = P[(I + 1) % N];
            const FVector2d E = B - A;
            TArray<double> Ts = { 0.0, 1.0 };
            for (const FOutline* F : AllFlat)
            {
                const int32 M2 = F->P.Num();
                for (int32 J = 0; J < M2; ++J)
                {
                    const FVector2d C = F->P[J];
                    const FVector2d G = F->P[(J + 1) % M2] - C;
                    const double Den = E.X * G.Y - E.Y * G.X;
                    if (FMath::Abs(Den) < 1.0e-12)
                    {
                        continue;
                    }
                    const FVector2d AC = C - A;
                    const double Ta = (AC.X * G.Y - AC.Y * G.X) / Den;
                    const double Tb = (AC.X * E.Y - AC.Y * E.X) / Den;
                    if (Ta > 0.0 && Ta < 1.0 && Tb >= 0.0 && Tb <= 1.0)
                    {
                        Ts.Add(Ta);
                    }
                }
            }
            Ts.Sort();
            for (int32 K = 0; K + 1 < Ts.Num(); ++K)
            {
                if (Ts[K + 1] - Ts[K] < 1.0e-9)
                {
                    continue;
                }
                const FVector2d Mid = A + 0.5 * (Ts[K] + Ts[K + 1]) * E;
                bool bInFlat = false;
                for (const FOutline* F : AllFlat)
                {
                    bInFlat = bInFlat || F->Signed(Mid.X, Mid.Y) > 0.0;
                }
                if (!bInFlat)
                {
                    M.NonFlatToe.Emplace(A + Ts[K] * E, A + Ts[K + 1] * E);
                }
            }
        }
    }

    bool BuildMound(const FPwOp& Op, FNode& Node)
    {
        using namespace PwValueRead;
        Node.Kind = EKind::Mound;
        Node.Height = GetNumber(Op.Params, TEXT("height"), 0.0);
        Node.Shoulder = GetNumber(Op.Params, TEXT("radius"), 0.0);
        if (!(Node.Shoulder > 0.0))
        {
            return Fail(Op, TEXT("radius= must be greater than 0."));
        }
        if (HasValue(Op.Params, TEXT("at")))
        {
            Node.MoundShape = FNode::EMoundShape::Point;
            Node.Point = FVector2d(GetVector2(Op.Params, TEXT("at"), FVector2D::ZeroVector));
        }
        else if (HasValue(Op.Params, TEXT("path")))
        {
            Node.MoundShape = FNode::EMoundShape::Path;
            for (const FVector2D& P : GetPointList2(Op.Params, TEXT("path")))
            {
                Node.Path.Add(FVector2d(P));
            }
            if (Node.Path.Num() < 2)
            {
                return Fail(Op, TEXT("path= needs at least 2 points."));
            }
        }
        else
        {
            Node.MoundShape = FNode::EMoundShape::Outline;
            if (!ReadOutline(Op, TEXT("outline"), Node.Outline))
            {
                return false;
            }
        }
        return ReadField(Op, TEXT("base"), Node.Base);
    }

    bool Build(const FPwOp& Op, FNode& Node)
    {
        using namespace PwValueRead;
        const FString& Name = Op.OpName;
        if (Name == TEXT("heightfield"))
        {
            Node.Kind = EKind::Heightfield;
            return ReadField(Op, TEXT("z"), Node.Z);
        }
        if (Name == TEXT("prism"))
        {
            Node.Kind = EKind::Prism;
            Node.bReplace = GetBool(Op.Params, TEXT("replace"), false);
            Node.Grow = FMath::Max(GetNumber(Op.Params, TEXT("grow"), 0.0), 0.0);
            return ReadOutline(Op, TEXT("outline"), Node.Outline) && ReadField(Op, TEXT("top"), Node.Top)
                && ReadField(Op, TEXT("bottom"), Node.Bottom) && BuildModifiers(Op, Node);
        }
        if (Name == TEXT("carve"))
        {
            Node.Kind = EKind::Carve;
            Node.bBank = HasValue(Op.Params, TEXT("bank"));
            Node.Bank = GetNumber(Op.Params, TEXT("bank"), 45.0);
            Node.Edge = FMath::Max(GetNumber(Op.Params, TEXT("edge"), 0.0), 0.0);
            Node.Foot = FMath::Max(GetNumber(Op.Params, TEXT("foot"), 0.0), 0.0);
            Node.FootBlur = FMath::Max(GetNumber(Op.Params, TEXT("foot_blur"), 0.0), 0.0);
            Node.bFootFloor = GetIdentifier(Op.Params, TEXT("foot_smooth"), TEXT("depth")) == TEXT("floor");
            Node.bFootNone = GetIdentifier(Op.Params, TEXT("foot_smooth"), TEXT("depth")) == TEXT("none");
            Node.RimSmooth = FMath::Max(GetNumber(Op.Params, TEXT("rim_smooth"), 0.0), 0.0);
            Node.bRimAlong = GetBool(Op.Params, TEXT("rim_smooth_along"), true);
            Node.bFloorAboveRim = GetBool(Op.Params, TEXT("floor_above_rim"), false);
            Node.Cap = FMath::Max(GetNumber(Op.Params, TEXT("cap"), 0.0), 0.0);
            Node.RimBlend = FMath::Max(GetNumber(Op.Params, TEXT("rim_blend"), 0.0), 0.0);
            Node.TransH = FMath::Max(GetNumber(Op.Params, TEXT("trans_h"), 0.0), 0.0);
            Node.bRunFeet = GetBool(Op.Params, TEXT("run_feet"), false);
            for (const FVector& Q : GetPointList3(Op.Params, TEXT("rim_depth")))
            {
                Node.RimDepth.Add(FVector3d(Q));
            }
            if (CountSlot(Op, TEXT("rim_depth_ref")) > 0 && !ReadField(Op, TEXT("rim_depth_ref"), Node.RimDepthRef))
            {
                return false;
            }
            if (Node.bBank && !(Node.Bank > 0.0 && Node.Bank < 90.0))
            {
                return Fail(Op, TEXT("bank= is a slope in degrees and must lie strictly between 0 and 90."));
            }
            if (!ReadOutline(Op, TEXT("outline"), Node.Outline) || !ReadField(Op, TEXT("rim"), Node.Rim)
                || !ReadField(Op, TEXT("floor"), Node.Floor) || !ReadField(Op, TEXT("depth"), Node.Depth)
                || !ReadField(Op, TEXT("radius"), Node.Radius))
            {
                return false;
            }
            if (const FPwValue* PerPoint = Op.Params.Find(TEXT("radius_outline")))
            {
                Node.RadiusPerPoint = PerPoint->Tuple;
                if (Node.RadiusPerPoint.Num() == Node.Outline.P.Num() + 1)
                {
                    Node.RadiusPerPoint.Pop(); // the closing point of an explicitly closed ring
                }
                if (Node.RadiusPerPoint.Num() != Node.Outline.P.Num())
                {
                    return Fail(Op, FString::Printf(TEXT("radius_outline= has %d values for %d outline points; give one per point."),
                        PerPoint->Tuple.Num(), Node.Outline.P.Num()));
                }
            }
            if (const FPwValue* Table = Op.Params.Find(TEXT("radius_by_depth")))
            {
                for (const TArray<double>& Row : Table->TupleList)
                {
                    if (Row.Num() != 2)
                    {
                        return Fail(Op, TEXT("radius_by_depth= rows are (depth, radius)."));
                    }
                    Node.RadiusByDepth.Add(FVector2d(Row[0], Row[1]));
                }
                Node.RadiusByDepth.Sort([](const FVector2d& A, const FVector2d& B) { return A.X < B.X; });
                if (Node.RadiusByDepth.IsEmpty())
                {
                    return Fail(Op, TEXT("radius_by_depth= needs at least one (depth, radius) row."));
                }
            }
            return BuildModifiers(Op, Node);
        }
        if (Name == TEXT("mound"))
        {
            return BuildMound(Op, Node);
        }
        if (Name == TEXT("flat") || Name == TEXT("level") || Name == TEXT("lift") || Name == TEXT("raise") || Name == TEXT("cradle") || Name == TEXT("cone") || Name == TEXT("toe") || Name == TEXT("wall"))
        {
            return Fail(Op, TEXT("flat, toe, level, raise, cone and cradle shape a prism top or a carve floor, and wall splits a carve rim; they belong inside a prism or carve block."));
        }
        if (Name == TEXT("box"))
        {
            Node.Kind = EKind::Box;
            const FVector Size = GetVector3(Op.Params, TEXT("size"), FVector::ZeroVector);
            Node.HalfSize = FVector3d(Size) * 0.5;
            Node.BoxFrame = FTransform(GetRotator(Op.Params, TEXT("rotate")), GetVector3(Op.Params, TEXT("at"), FVector::ZeroVector));
            if (Node.HalfSize.GetMin() <= 0.0)
            {
                return Fail(Op, TEXT("size= must be positive on every axis."));
            }
            const FVector3d E = Node.HalfSize;
            Node.Bounds = FBox(ForceInit);
            for (int32 C = 0; C < 8; ++C)
            {
                Node.Bounds += Node.BoxFrame.TransformPosition(FVector((C & 1) ? E.X : -E.X, (C & 2) ? E.Y : -E.Y, (C & 4) ? E.Z : -E.Z));
            }
            return true;
        }
        if (Name == TEXT("sphere") || Name == TEXT("capsule"))
        {
            const bool bSphere = Name == TEXT("sphere");
            Node.Kind = bSphere ? EKind::Sphere : EKind::Capsule;
            Node.ShapeRadius = GetNumber(Op.Params, TEXT("radius"), 0.0);
            Node.A = FVector3d(GetVector3(Op.Params, bSphere ? TEXT("at") : TEXT("from"), FVector::ZeroVector));
            Node.B = bSphere ? Node.A : FVector3d(GetVector3(Op.Params, TEXT("to"), FVector::ZeroVector));
            if (!(Node.ShapeRadius > 0.0))
            {
                return Fail(Op, TEXT("radius= must be greater than 0."));
            }
            const FVector3d R(Node.ShapeRadius);
            Node.Bounds = FBox(FVector(Node.A.ComponentMin(Node.B) - R), FVector(Node.A.ComponentMax(Node.B) + R));
            return true;
        }
        Node.Kind = Name == TEXT("union") ? EKind::Union
            : Name == TEXT("subtract") ? EKind::Subtract : EKind::Intersection;
        Node.Blend = FMath::Max(GetNumber(Op.Params, TEXT("blend"), 0.0), 0.0);
        return BuildList(Op.Children, Node.Children);
    }
};

// Marching tetrahedra over the Kuhn (6-tetrahedron) split of every cube, every cube split along
// its (0,0,0)-(1,1,1) diagonal so neighbouring cubes agree on every shared face. Unlike the
// 256-case marching-cubes table it has no ambiguous face, so the surface of the piecewise-linear
// field is watertight and manifold by construction. Single-threaded on purpose: vertices and
// triangles come out in lattice order, so identical input gives an identical mesh.
// The triangles one lattice cube emitted: contiguous, in emission (lattice) order, so the list is
// sorted by Key = (I * NY + J) * NZ + K of the cube's low corner.
struct FCellTris
{
    int64 Key = 0;
    int32 First = 0;
    int32 Count = 0;
};

void MarchTetrahedra(const TArray<float>& Field, int32 NX, int32 NY, int32 NZ, const FVector3d& Origin,
                     double Voxel, FDynamicMesh3& Mesh, TArray<FCellTris>& Cells)
{
    // Corner offsets, bit 0 = +X, bit 1 = +Y, bit 2 = +Z.
    static const int32 Tets[6][4] = {
        { 0, 1, 3, 7 }, { 0, 1, 5, 7 }, { 0, 2, 3, 7 }, { 0, 2, 6, 7 }, { 0, 4, 5, 7 }, { 0, 4, 6, 7 } };

    auto Index = [NY, NZ](int32 I, int32 J, int32 K) -> int64 { return (int64(I) * NY + J) * NZ + K; };
    TMap<uint64, int32> EdgeVertex;

    auto Corner = [&](int64 Id) -> FVector3d
    {
        const int64 K = Id % NZ;
        const int64 J = (Id / NZ) % NY;
        const int64 I = Id / (int64(NZ) * NY);
        return Origin + FVector3d(double(I), double(J), double(K)) * Voxel;
    };
    auto VertexOn = [&](int64 A, int64 B) -> int32
    {
        if (A > B)
        {
            Swap(A, B);
        }
        const uint64 Key = (uint64(A) << 32) | uint64(B);
        if (const int32* Found = EdgeVertex.Find(Key))
        {
            return *Found;
        }
        const double FA = Field[int32(A)];
        const double FB = Field[int32(B)];
        // A sample exactly on the surface (zero, counted as outside) is the crossing of every
        // edge that ends there: one vertex keyed by the sample, not a cluster of coincident
        // ones joined by zero-area triangles.
        if (FA == 0.0 || FB == 0.0)
        {
            const int64 OnSurface = FA == 0.0 ? A : B;
            const uint64 PointKey = (uint64(OnSurface) << 32) | uint64(OnSurface);
            if (const int32* Found = EdgeVertex.Find(PointKey))
            {
                return *Found;
            }
            const int32 Id = Mesh.AppendVertex(Corner(OnSurface));
            EdgeVertex.Add(PointKey, Id);
            return Id;
        }
        const double T = FA / (FA - FB);
        const int32 Id = Mesh.AppendVertex(FMath::Lerp(Corner(A), Corner(B), T));
        EdgeVertex.Add(Key, Id);
        return Id;
    };

    int64 Ids[8];
    float Values[8];
    for (int32 I = 0; I + 1 < NX; ++I)
    {
        for (int32 J = 0; J + 1 < NY; ++J)
        {
            for (int32 K = 0; K + 1 < NZ; ++K)
            {
                int32 Inside = 0;
                for (int32 C = 0; C < 8; ++C)
                {
                    Ids[C] = Index(I + (C & 1), J + ((C >> 1) & 1), K + ((C >> 2) & 1));
                    Values[C] = Field[int32(Ids[C])];
                    Inside += Values[C] > 0.f ? 1 : 0;
                }
                if (Inside == 0 || Inside == 8)
                {
                    continue;
                }
                const int32 Before = Mesh.MaxTriangleID();
                ON_SCOPE_EXIT
                {
                    if (Mesh.MaxTriangleID() > Before)
                    {
                        Cells.Add({ Ids[0], Before, Mesh.MaxTriangleID() - Before });
                    }
                };
                for (const int32* Tet : Tets)
                {
                    int32 In[4], Out[4];
                    int32 NIn = 0, NOut = 0;
                    for (int32 V = 0; V < 4; ++V)
                    {
                        (Values[Tet[V]] > 0.f ? In[NIn++] : Out[NOut++]) = Tet[V];
                    }
                    if (NIn == 0 || NOut == 0)
                    {
                        continue;
                    }
                    FVector3d InC = FVector3d::ZeroVector, OutC = FVector3d::ZeroVector;
                    for (int32 V = 0; V < NIn; ++V) { InC += Corner(Ids[In[V]]) / NIn; }
                    for (int32 V = 0; V < NOut; ++V) { OutC += Corner(Ids[Out[V]]) / NOut; }
                    const FVector3d Outward = OutC - InC;

                    auto Emit = [&](int32 A, int32 B, int32 C)
                    {
                        if (A == B || B == C || C == A)
                        {
                            return; // collapsed onto on-surface samples; neighbours carry the surface
                        }
                        // UE's triangle normal is (C - A) x (B - A) (left-handed); make it point
                        // from the solid into the air.
                        const FVector3d N = (Mesh.GetVertex(C) - Mesh.GetVertex(A)).Cross(Mesh.GetVertex(B) - Mesh.GetVertex(A));
                        if (N.Dot(Outward) < 0.0)
                        {
                            Swap(B, C);
                        }
                        Mesh.AppendTriangle(A, B, C);
                    };

                    if (NIn == 1 || NOut == 1)
                    {
                        const bool bOneIn = NIn == 1;
                        const int32 Apex = bOneIn ? In[0] : Out[0];
                        const int32* Rest = bOneIn ? Out : In;
                        Emit(VertexOn(Ids[Apex], Ids[Rest[0]]), VertexOn(Ids[Apex], Ids[Rest[1]]),
                             VertexOn(Ids[Apex], Ids[Rest[2]]));
                    }
                    else
                    {
                        // Two in, two out: a quad on the four crossing edges, in cyclic order.
                        const int32 Q0 = VertexOn(Ids[In[0]], Ids[Out[0]]);
                        const int32 Q1 = VertexOn(Ids[In[0]], Ids[Out[1]]);
                        const int32 Q2 = VertexOn(Ids[In[1]], Ids[Out[1]]);
                        const int32 Q3 = VertexOn(Ids[In[1]], Ids[Out[0]]);
                        Emit(Q0, Q1, Q2);
                        Emit(Q0, Q2, Q3);
                    }
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Bounded simplification
// ---------------------------------------------------------------------------

TAutoConsoleVariable<int32> CVarSdfSimplifyBlock(
    TEXT("pinwright.SdfSimplifyBlock"), 40,
    TEXT("sdf reduce=: lattice cubes per side of the blocks simplified in parallel before the whole-mesh pass. 0 simplifies the whole mesh in one pass. The result is deterministic for any value."));

// Projection onto the sampled surface, answered from the lattice. Every sampled triangle lies in
// the cube that emitted it, so a surface point within Tol of P lies in one of the (at most eight)
// cubes the Tol-ball around P touches: for the simplifier's only question, whether the surface is
// within Tol, this is exact, at a few triangle distances instead of a tree query. A point with no
// surface in those cubes comes back as a point beyond Tol.
class FLatticeProjection final : public IProjectionTarget
{
public:
    const FDynamicMesh3* Mesh = nullptr;
    const TArray<FCellTris>* Cells = nullptr;
    FVector3d Origin = FVector3d::ZeroVector;
    double Voxel = 1.0;
    double Tol = 0.0;
    int32 N[3] = { 0, 0, 0 }; // lattice samples per axis

    virtual FVector3d Project(const FVector3d& P, int Identifier = -1) override
    {
        const FVector3d L = (P - Origin) / Voxel;
        const double T = Tol / Voxel;
        int32 Lo[3], Hi[3];
        for (int32 A = 0; A < 3; ++A)
        {
            Lo[A] = FMath::Clamp(FMath::FloorToInt32(L[A] - T), 0, N[A] - 2);
            Hi[A] = FMath::Clamp(FMath::FloorToInt32(L[A] + T), 0, N[A] - 2);
        }
        double Best = TNumericLimits<double>::Max();
        FVector3d BestPoint = P + FVector3d(2.0 * Tol + Voxel, 0.0, 0.0);
        for (int32 I = Lo[0]; I <= Hi[0]; ++I)
        {
            for (int32 J = Lo[1]; J <= Hi[1]; ++J)
            {
                for (int32 K = Lo[2]; K <= Hi[2]; ++K)
                {
                    const int64 Key = (int64(I) * N[1] + J) * N[2] + K;
                    const int32 At = Algo::LowerBoundBy(*Cells, Key, [](const FCellTris& C) { return C.Key; });
                    if (At >= Cells->Num() || (*Cells)[At].Key != Key)
                    {
                        continue;
                    }
                    const FCellTris& Cell = (*Cells)[At];
                    for (int32 Tid = Cell.First; Tid < Cell.First + Cell.Count; ++Tid)
                    {
                        if (!Mesh->IsTriangle(Tid))
                        {
                            continue;
                        }
                        FTriangle3d Tri;
                        Mesh->GetTriVertices(Tid, Tri.V[0], Tri.V[1], Tri.V[2]);
                        FDistPoint3Triangle3d Dist(P, Tri);
                        const double D2 = Dist.GetSquared();
                        if (D2 < Best)
                        {
                            Best = D2;
                            BestPoint = Dist.ClosestTrianglePoint;
                        }
                    }
                }
            }
        }
        return BestPoint;
    }
};

#if UE_VERSION_OLDER_THAN(5, 8, 0)
// UE 5.8 added TMeshSimplification::RegularizeWeight. This is its Position method for older engines:
// every vertex quadric also penalizes distance from the vertex, by RegularizeWeight times the area
// of its triangles. The engine keeps the added term while neighbouring triangles change, and
// rebuilds the kept vertex's quadric without it after each collapse, so it is added back there.
class FPositionRegularizedSimplification final : public FQEMSimplification
{
public:
    double RegularizeWeight = 0.0;

    explicit FPositionRegularizedSimplification(FDynamicMesh3* InMesh) : FQEMSimplification(InMesh) {}

protected:
    virtual void InitializeVertexQuadrics() override
    {
        FQEMSimplification::InitializeVertexQuadrics();
        for (const int32 Vid : Mesh->VertexIndicesItr())
        {
            vertQuadrics[Vid].Add(PositionQuadric(Vid));
        }
    }

    virtual void UpdateNeighborhood(const FDynamicMesh3::FEdgeCollapseInfo& CollapseInfo) override
    {
        FQEMSimplification::UpdateNeighborhood(CollapseInfo);
        const int32 Kept = CollapseInfo.KeptVertex;
        const FQuadricErrord Regularizer = PositionQuadric(Kept);
        vertQuadrics[Kept].Add(Regularizer);
        // An edge quadric is the sum of its vertex quadrics, so only the kept vertex's edges change.
        for (const int32 E : Mesh->VtxEdgesItr(Kept))
        {
            QEdge& Edge = EdgeQuadrics[E];
            Edge.q.Add(Regularizer);
            const FIndex2i EdgeV = Mesh->GetEdgeV(E);
            // An edge at the boundary collapses to a point that does not depend on the quadric.
            if (!IsBoundaryVertex(EdgeV.A) && !IsBoundaryVertex(EdgeV.B))
            {
                Edge.collapse_pt = MinimalPoint(Edge.q, Mesh->GetVertex(EdgeV.A), Mesh->GetVertex(EdgeV.B));
            }
            EdgeQueue.Update(E, float(Edge.q.Evaluate(Edge.collapse_pt)));
        }
    }

private:
    FQuadricErrord PositionQuadric(int32 Vid) const
    {
        double Weight = 0.0;
        for (const int32 Tid : Mesh->VtxTrianglesItr(Vid))
        {
            Weight += triAreas[Tid];
        }
        Weight *= RegularizeWeight;
        const FVector3d P = Mesh->GetVertex(Vid);
        FQuadricErrord Q;
        Q.Axx = Q.Ayy = Q.Azz = Weight;
        Q.bx = -P.X * Weight;
        Q.by = -P.Y * Weight;
        Q.bz = -P.Z * Weight;
        Q.c = P.Dot(P) * Weight;
        return Q;
    }

    // TMeshSimplification::OptimalPoint for an interior edge; the engine does not export it.
    static FVector3d MinimalPoint(const FQuadricErrord& Q, const FVector3d& A, const FVector3d& B)
    {
        FVector3d Best = FVector3d::ZeroVector;
        if (Q.OptimalPoint(Best))
        {
            return Best;
        }
        Best = A;
        for (const FVector3d& P : { B, 0.5 * (A + B) })
        {
            if (Q.Evaluate(P) < Q.Evaluate(Best))
            {
                Best = P;
            }
        }
        return Best;
    }
};
#endif

// One QEM pass: boundary edges and Pinned vertices fixed, no collapse moving the surface more than
// the target's tolerance from the sampled surface.
void SimplifyPass(FDynamicMesh3& Mesh, FLatticeProjection& Target, int32 TargetCount, const TFunctionRef<bool(int32)> IsPinned)
{
    FMeshConstraints Constraints;
    for (const int32 EdgeID : Mesh.BoundaryEdgeIndicesItr())
    {
        Constraints.SetOrUpdateEdgeConstraint(EdgeID, FEdgeConstraint::FullyConstrained());
        const FIndex2i EdgeV = Mesh.GetEdgeV(EdgeID);
        Constraints.SetOrUpdateVertexConstraint(EdgeV.A, FVertexConstraint::FullyConstrained());
        Constraints.SetOrUpdateVertexConstraint(EdgeV.B, FVertexConstraint::FullyConstrained());
    }
    for (const int32 Vid : Mesh.VertexIndicesItr())
    {
        if (IsPinned(Vid))
        {
            Constraints.SetOrUpdateVertexConstraint(Vid, FVertexConstraint::FullyConstrained());
        }
    }
#if UE_VERSION_OLDER_THAN(5, 8, 0)
    FPositionRegularizedSimplification Simplifier(&Mesh);
#else
    FQEMSimplification Simplifier(&Mesh);
#endif
    Simplifier.SetExternalConstraints(MoveTemp(Constraints));
    Simplifier.SetProjectionTarget(&Target);
    Simplifier.GeometricErrorConstraint = FQEMSimplification::EGeometricErrorCriteria::PredictedPointToProjectionTarget;
    Simplifier.GeometricErrorTolerance = Target.Tol;
    Simplifier.bPreventTinyTriangles = true;
    // No collapse may turn a neighbouring triangle by more than ~78 degrees. With the default (0, only
    // a full reversal is refused) a vertex next to a fixed side (a block side, the region boundary)
    // could collapse onto it and leave an ear of three side vertices standing on edge: a fin, a
    // bowtie where two fins meet, or a near-zero-area triangle.
    Simplifier.SetEdgeFlipTolerance(0.2);
    // On a plane every collapse costs zero, so QEM would collapse in arbitrary order into fans of
    // slivers around a few vertices of huge valence (and every tolerance check walks those rings:
    // a tilted plane took minutes). A small pull towards the edge midpoint makes short edges go
    // first, which keeps flat ground even and the pass near-linear.
    Simplifier.RegularizeWeight = 0.01;
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
    Simplifier.RegularizeMethod = ERegularizeSimplificationMethod::Position;
#endif
    Simplifier.SimplifyToTriangleCount(FMath::Max(1, TargetCount));
}

// Smallest angle of a triangle, in radians.
double MinAngle(const FVector3d& A, const FVector3d& B, const FVector3d& C)
{
#if UE_VERSION_OLDER_THAN(5, 8, 0)
    const FVector3d AB = Normalized(B - A), BC = Normalized(C - B), AC = Normalized(C - A);
    return FMath::Min3(AngleR(AB, AC), AngleR(-AB, BC), AngleR(AC, BC));
#else
    return VectorUtil::TriangleInternalAngles(A, B, C).GetMin();
#endif
}

// Edge flips on the simplified mesh. Every collapse on a plane is free to QEM, so flat ground ends
// up as fans of slivers around a few vertices. An interior edge is flipped when that raises the
// smaller of its two triangles' smallest angles, neither new triangle turns over, and the new
// edge's midpoint and the new centroids stay within Tol of the sampled surface. Edges go in ID
// order, pass after pass until none flips, so the result is deterministic.
void FlipSlivers(FDynamicMesh3& Mesh, FLatticeProjection& Target, int32 MaxPasses)
{
    const double TolSq = Target.Tol * Target.Tol;
    const double Margin = FMath::DegreesToRadians(1.0);
    auto Within = [&Target, TolSq](const FVector3d& P) { return DistanceSquared(Target.Project(P), P) <= TolSq; };
    for (int32 Pass = 0; Pass < MaxPasses; ++Pass)
    {
        int32 Flips = 0;
        for (const int32 E : Mesh.EdgeIndicesItr())
        {
            if (Mesh.IsBoundaryEdge(E))
            {
                continue;
            }
            const FDynamicMesh3::FEdge Edge = Mesh.GetEdge(E);
            int32 A = Edge.Vert[0];
            int32 B = Edge.Vert[1];
            const int32 C = IndexUtil::OrientTriEdgeAndFindOtherVtx(A, B, Mesh.GetTriangle(Edge.Tri[0]));
            const int32 D = IndexUtil::FindTriOtherVtx(A, B, Mesh.GetTriangle(Edge.Tri[1]));
            if (C == IndexConstants::InvalidID || D == IndexConstants::InvalidID || Mesh.FindEdge(C, D) != IndexConstants::InvalidID)
            {
                continue;
            }
            const FVector3d PA = Mesh.GetVertex(A), PB = Mesh.GetVertex(B), PC = Mesh.GetVertex(C), PD = Mesh.GetVertex(D);
            const double Before = FMath::Min(MinAngle(PA, PB, PC), MinAngle(PB, PA, PD));
            const double After = FMath::Min(MinAngle(PC, PD, PB), MinAngle(PD, PC, PA));
            if (After <= Before + Margin)
            {
                continue;
            }
            const FVector3d N0 = VectorUtil::Normal(PA, PB, PC), N1 = VectorUtil::Normal(PB, PA, PD);
            const FVector3d M0 = VectorUtil::Normal(PC, PD, PB), M1 = VectorUtil::Normal(PD, PC, PA);
            if (M0.Dot(N0) <= 0.5 || M0.Dot(N1) <= 0.5 || M1.Dot(N0) <= 0.5 || M1.Dot(N1) <= 0.5)
            {
                continue;
            }
            if (!Within(0.5 * (PC + PD)) || !Within((PC + PD + PB) / 3.0) || !Within((PD + PC + PA) / 3.0))
            {
                continue;
            }
            FDynamicMesh3::FEdgeFlipInfo Info;
            if (Mesh.FlipEdge(E, Info) == EMeshResult::Ok)
            {
                ++Flips;
            }
        }
        if (Flips == 0)
        {
            break;
        }
    }
}

// Simplifies Sampled (the marching output, triangle IDs as emitted) to at most (1 - Reduce) of its
// triangles. Blocks of BlockCubes x BlockCubes lattice columns are simplified in parallel with
// their sides fixed, then the merged mesh is simplified as a whole, which also thins the block
// seams. Pinned holds sampled vertex IDs that must not move.
FDynamicMesh3 SimplifyBounded(const FDynamicMesh3& Sampled, const TArray<FCellTris>& Cells, FLatticeProjection& Target,
                              double Reduce, int32 BlockCubes, const TSet<int32>& Pinned)
{
    const int32 FinalCount = FMath::RoundToInt32(Sampled.TriangleCount() * (1.0 - Reduce));
    const int32 NY = Target.N[1];
    const int32 NZ = Target.N[2];
    const int32 BX = BlockCubes > 0 ? FMath::DivideAndRoundUp(Target.N[0] - 1, BlockCubes) : 1;
    const int32 BY = BlockCubes > 0 ? FMath::DivideAndRoundUp(NY - 1, BlockCubes) : 1;
    if (BX * BY <= 1)
    {
        FDynamicMesh3 Whole(Sampled);
        SimplifyPass(Whole, Target, FinalCount, [&Pinned](int32 Vid) { return Pinned.Contains(Vid); });
        FlipSlivers(Whole, Target, 8);
        return Whole;
    }

    TArray<TArray<int32>> BlockTris;
    BlockTris.SetNum(BX * BY);
    for (const FCellTris& Cell : Cells)
    {
        const int32 I = int32(Cell.Key / (int64(NY) * NZ));
        const int32 J = int32((Cell.Key / NZ) % NY);
        TArray<int32>& Tris = BlockTris[(I / BlockCubes) * BY + J / BlockCubes];
        for (int32 Tid = Cell.First; Tid < Cell.First + Cell.Count; ++Tid)
        {
            if (Sampled.IsTriangle(Tid))
            {
                Tris.Add(Tid);
            }
        }
    }

    struct FBlock
    {
        FDynamicMesh3 Mesh;
        TArray<int32> ToSampled; // block vertex ID -> sampled vertex ID
    };
    TArray<FBlock> Blocks;
    Blocks.SetNum(BX * BY);
    ParallelFor(Blocks.Num(), [&](int32 B)
    {
        FBlock& Block = Blocks[B];
        TMap<int32, int32> FromSampled;
        for (const int32 Tid : BlockTris[B])
        {
            const FIndex3i Tri = Sampled.GetTriangle(Tid);
            FIndex3i Local;
            for (int32 C = 0; C < 3; ++C)
            {
                if (const int32* Found = FromSampled.Find(Tri[C]))
                {
                    Local[C] = *Found;
                }
                else
                {
                    Local[C] = Block.Mesh.AppendVertex(Sampled.GetVertex(Tri[C]));
                    Block.ToSampled.Add(Tri[C]);
                    FromSampled.Add(Tri[C], Local[C]);
                }
            }
            Block.Mesh.AppendTriangle(Local);
        }
        if (Block.Mesh.TriangleCount() > 0)
        {
            SimplifyPass(Block.Mesh, Target, FMath::RoundToInt32(Block.Mesh.TriangleCount() * (1.0 - Reduce)),
                [&Block, &Pinned](int32 Vid) { return Pinned.Contains(Block.ToSampled[Vid]); });
        }
    });

    // Merge in block order. A vertex on a block side never moved and is shared by sampled ID; an
    // inner vertex belongs to one block, so keying by sampled ID is exact for both.
    FDynamicMesh3 Merged;
    TArray<int32> ToMerged;
    ToMerged.Init(INDEX_NONE, Sampled.MaxVertexID());
    TArray<int32> MergedToSampled;
    for (FBlock& Block : Blocks)
    {
        for (const int32 Tid : Block.Mesh.TriangleIndicesItr())
        {
            const FIndex3i Tri = Block.Mesh.GetTriangle(Tid);
            FIndex3i Out;
            for (int32 C = 0; C < 3; ++C)
            {
                int32& Id = ToMerged[Block.ToSampled[Tri[C]]];
                if (Id == INDEX_NONE)
                {
                    Id = Merged.AppendVertex(Block.Mesh.GetVertex(Tri[C]));
                    MergedToSampled.Add(Block.ToSampled[Tri[C]]);
                }
                Out[C] = Id;
            }
            Merged.AppendTriangle(Out);
        }
        Block.Mesh.Clear();
    }
    SimplifyPass(Merged, Target, FinalCount, [&MergedToSampled, &Pinned](int32 Vid) { return Pinned.Contains(MergedToSampled[Vid]); });
    FlipSlivers(Merged, Target, 8);
    return Merged;
}

// Triangle pairs of Mesh that cross or coincide (the health report's definition), as boxes, and
// folds: two triangles across one edge turned back onto each other (normals within 1 degree of
// opposite), which overlap in their plane. The tree query skips such a pair because it shares the
// edge, but any later cut through it (set_material filter_outline) separates the two, and the
// health report then sees the overlap (b18 tile x01_y02).
// ponytail: a sampled wedge thinner than 1 degree would count as a fold and leave the region
// unsimplified; none seen at 5 cm voxels (the thinnest sampled wedges are ~6 degrees).
TArray<FAxisAlignedBox3d> SelfIntersectionBoxes(const FDynamicMesh3& Mesh)
{
    FDynamicMeshAABBTree3 Tree(&Mesh, true);
    const TFunction<bool(FIntrTriangle3Triangle3d&)> IntersectFn = [](FIntrTriangle3Triangle3d& Intr)
    {
        Intr.SetReportCoplanarIntersection(true);
        return FDynamicMeshAABBTree3::TriangleIntersection(Intr);
    };
    const MeshIntersection::FIntersectionsQueryResult Hits =
        Tree.FindAllSelfIntersections(/*bIgnoreTopoConnected=*/true, IMeshSpatial::FQueryOptions(), IntersectFn);
    TArray<FAxisAlignedBox3d> Boxes;
    auto Add = [&Mesh, &Boxes](int32 A, int32 B)
    {
        FAxisAlignedBox3d Box = Mesh.GetTriBounds(A);
        Box.Contain(Mesh.GetTriBounds(B));
        Boxes.Add(Box);
    };
    for (const MeshIntersection::FPointIntersection& Hit : Hits.Points)
    {
        Add(Hit.TriangleID[0], Hit.TriangleID[1]);
    }
    for (const MeshIntersection::FSegmentIntersection& Hit : Hits.Segments)
    {
        Add(Hit.TriangleID[0], Hit.TriangleID[1]);
    }
    for (const MeshIntersection::FPolygonIntersection& Hit : Hits.Polygons)
    {
        Add(Hit.TriangleID[0], Hit.TriangleID[1]);
    }
    const double FoldDot = -FMath::Cos(FMath::DegreesToRadians(1.0));
    for (const int32 E : Mesh.EdgeIndicesItr())
    {
        const FIndex2i T = Mesh.GetEdgeT(E);
        if (T.B != IndexConstants::InvalidID && Mesh.GetTriNormal(T.A).Dot(Mesh.GetTriNormal(T.B)) < FoldDot)
        {
            Add(T.A, T.B);
        }
    }
    return Boxes;
}

// Lattice budget: the field is one float per sample, so this is a 256 MB ceiling.
constexpr int64 MaxSamples = 64ll * 1024 * 1024;
} // namespace PwModelSdfPrivate

// ===========================================================================
// Public surface
// ===========================================================================

void PwModelSdf::AppendFieldParams(TArray<FPwModelParamSpec>& Params, const TCHAR* Slot, const TCHAR* Meaning)
{
    using namespace PwModelSdfPrivate;
    const FString S(Slot);
    auto Add = [&Params](const FString& Name, EPwModelParamType Type, const FString& Description)
    {
        FPwModelParamSpec Spec = Param(TEXT(""), Type, TEXT(""), TEXT(""));
        Spec.Name = Name;
        Spec.Description = Description;
        Params.Add(MoveTemp(Spec));
    };
    Add(S, EPwModelParamType::Number,
        FString::Printf(TEXT("%s, as one constant. One of four spellings of this field: %s, %s_plane, %s_points, %s_grid."), Meaning, Slot, Slot, Slot, Slot));
    Add(S + TEXT("_plane"), EPwModelParamType::Vector3,
        FString::Printf(TEXT("%s, as a plane (z0, gx, gy): value = z0 + gx*x + gy*y."), Meaning));
    Add(S + TEXT("_points"), EPwModelParamType::PointList3,
        FString::Printf(TEXT("%s, interpolated from samples [(x, y, value), ...] by inverse squared distance (distance floored at 0.1 units). One point is a constant."), Meaning));
    Add(S + TEXT("_grid"), EPwModelParamType::String,
        FString::Printf(TEXT("%s, sampled bilinearly from a .npy grid file (2-D float32/float64, row index along +Y, column along +X, values in document units) with a sidecar of the same name and .json extension holding {\"x0\", \"y0\", \"cell\"}; outside the grid the edge value holds. Relative paths resolve against the source file's directory."), Meaning));
}

void PwModelSdf::AppendOpSpecs(TArray<FPwModelOpSpec>& Ops)
{
    using namespace PwModelSdfPrivate;
    using T = EPwModelParamType;

    {
        TArray<FPwModelParamSpec> P;
        AppendFieldParams(P, TEXT("z"), TEXT("Surface height of the solid"));
        Ops.Add(SdfOp(TEXT("heightfield"),
            TEXT("Solid everywhere below a height field: ground. Sets the deck height (see carve rim=) to z everywhere."), MoveTemp(P)));
    }
    {
        TArray<FPwModelParamSpec> P = {
            Param(TEXT("outline"), T::PointList2, TEXT(""), OutlineText, true),
            Param(TEXT("replace"), T::Bool, TEXT("false"),
                TEXT("Clear everything already inside the outline's column before adding the prism, so a lower level can sit inside a higher one. Statement order is priority: a later replace prism wins where outlines overlap. Its walls sit exactly on its outline, and it joins flush neighbours without a seam.")),
            Param(TEXT("grow"), T::Number, TEXT("0"),
                TEXT("The solid stands this far outside the outline, while replace= still clears only inside it less grow: walls stand proud of the plan, and where two prisms meet the taller wall wins over the band, as in a union of dilated levels.")),
        };
        AppendFieldParams(P, TEXT("top"), TEXT("Top surface height"));
        AppendFieldParams(P, TEXT("bottom"), TEXT("Bottom surface height; omitted, the prism reaches down through the sampled region"));
        FPwModelOpSpec Prism = SdfOp(TEXT("prism"),
            TEXT("A polygon outline extruded vertically between two height fields: a deck, a level, a ramp or bank (a tilted top), a wall. Its optional block holds flat, raise and mound statements that shape its top (terraces, banks, rollers). Sets the deck height to its top inside the outline."), MoveTemp(P));
        Prism.bAcceptsBlock = true;
        Prism.bBlockOptional = true;
        Ops.Add(MoveTemp(Prism));
    }
    {
        TArray<FPwModelParamSpec> P = {
            Param(TEXT("outline"), T::PointList2, TEXT(""), TEXT("Rim polygon [(x, y), ...]: where the wall meets the deck. At least 3 points, either winding."), true),
            Param(TEXT("bank"), T::Number, TEXT(""),
                TEXT("Straight wall at this slope in degrees (0-90 exclusive) from the rim down to the floor, instead of the radius profile. Exclusive with radius.")),
            Param(TEXT("edge"), T::Number, TEXT("0"),
                TEXT("Rounds the rim, where the wall meets the deck, to an arc of this radius (bullnose or pool coping). 0 keeps a sharp rim; a sharp edge that does not follow the voxel grid meshes as a saw-tooth up to half a voxel deep, so give a visible rim at least 1.5 voxel.")),
            Param(TEXT("foot"), T::Number, TEXT("0"),
                TEXT("Reads each wall's depth at its foot instead of under the point: the floor this far inward along the rim normal, then at the transition's own plan width, twice. A wall then follows its local floor (sloped floors, spines, mesas) and keeps one profile down to it; past the foot the floor is the local one. 0 is off.")),
            Param(TEXT("foot_blur"), T::Number, TEXT("0"),
                TEXT("Gaussian sigma (units) applied to the foot depth within 3 sigma inward of the wall foot, so walls meeting at a corner (where the foot direction flips) leave no cliff. Also sets the hand-over from the foot depth to the local floor (1.5 sigma past the foot) and the blend of a wall's bank into the foot width (5 sigma from its select polygon).")),
            Param(TEXT("rim_smooth"), T::Number, TEXT(""),
                TEXT("Rim height from the deck just outside the outline, smoothed along it: the deck at 0.15, 0.3 and 0.5 of this window outside each point every tenth of it (median of the three), a running median over the window and a Gaussian of 0.15 window. For a rim over several deck levels: a level change along the rim becomes a ramp about one window long, and zone edges near the rim do not cut the wall. Exclusive with every rim spelling.")),
            Param(TEXT("rim_smooth_along"), T::Bool, TEXT("true"),
                TEXT("With rim_smooth: false keeps each point's median of the three deck samples and skips the running median and Gaussian along the outline, so a deck ledge meeting the rim stays a step (one profile step, a tenth of the window, long).")),
            Param(TEXT("floor_above_rim"), T::Bool, TEXT("false"),
                TEXT("Where the floor rises above the rim inside the outline, the floor is added as solid instead of being capped at the rim, and no wall cuts below the floor: rollers or crests higher than the deck, raised floors beside a wall.")),
            Param(TEXT("rim_blend"), T::Number, TEXT("0"),
                TEXT("Where the rim (rim= or rim_smooth=) is above the deck, fills a band this wide outside the outline so the deck slopes linearly up from its own height at the band's edge to the rim height at the outline: the deck meets the wall top, and a coping placed on the rim sits on concrete. A deck above the rim is left as it is.")),
            Param(TEXT("cap"), T::Number, TEXT("0"),
                TEXT("Also clears everything above the deck in a band this wide on both sides of the rim, so a neighbouring level that overlaps the rim (grow=) leaves no blade standing where the deck outside is lower.")),
        };
        {
            FPwModelParamSpec Smooth = Param(TEXT("foot_smooth"), T::Enum, TEXT("depth"),
                TEXT("What foot_blur smooths: depth (the wall depth), floor (the floor height at the foot, so the depth follows a rim that changes quickly along it) or none (no blur: each wall keeps its own constant-radius profile; foot_blur still sets the hand-over widths)."));
            Smooth.AllowedValues = { TEXT("depth"), TEXT("floor"), TEXT("none") };
            P.Add(MoveTemp(Smooth));
        }
        AppendFieldParams(P, TEXT("rim"), TEXT("Rim height; omitted, the deck height under each point (the top of the last heightfield or prism in this block containing it), and nothing is carved where there is none"));
        AppendFieldParams(P, TEXT("floor"), TEXT("Floor height. Exclusive with depth"));
        AppendFieldParams(P, TEXT("depth"), TEXT("Floor depth below the rim. Exclusive with floor"));
        AppendFieldParams(P, TEXT("rim_depth_ref"), TEXT("With rim_depth: the level its depths count from (the drawn rim), so the toe sits at this level minus the depth whatever the deck does; the radius stays that of the nominal depth. Omitted, the rim"));
        AppendFieldParams(P, TEXT("radius"), TEXT("Transition radius where the wall turns into the floor; the wall above it is vertical. Where the depth is less than the radius the arc meets the rim directly. Exclusive with radius_outline and bank"));
        P.Add(Param(TEXT("radius_by_depth"), T::PointList2, TEXT(""),
            TEXT("Transition radius from the floor depth under each point: [(depth, radius), ...], linear between rows and held beyond the first and last. Exclusive with radius, radius_outline and bank.")));
        P.Add(Param(TEXT("radius_outline"), T::NumberList, TEXT(""),
            TEXT("Transition radius per wall: one value per outline point, linear along each outline segment, taken from the segment nearest the point. Equal values along the points of a wall give it a constant radius. Exclusive with radius and bank.")));
        P.Add(Param(TEXT("trans_h"), T::Number, TEXT("0"),
            TEXT("Height of the transition: where the depth exceeds it, the radius profile stops trans_h below the rim and a vertical face of the rest rises to the rim (an extension). The foot's plan width follows. 0: the transition reaches the rim.")));
        P.Add(Param(TEXT("run_feet"), T::Bool, TEXT("false"),
            TEXT("With foot: each radius wall run reads its own foot depth along its own normal (its own radius or toe) instead of sharing the carve's, so runs of unlike radius keep their own profile down to their own floor.")));
        P.Add(Param(TEXT("rim_depth"), T::PointList3, TEXT(""),
            TEXT("Depth by rim position [(x, y, depth), ...]: each point is projected on the outline and the depth eases between them along the outline (smoothstep, periodic). Replaces floor/depth for the wall depth; the floor inside is rim minus this depth.")));
        FPwModelOpSpec Carve = SdfOp(TEXT("carve"),
            TEXT("Removes a pocket below a rim outline: a pool, bowl, quarter pipe, ditch or channel. The wall profile is a function of the distance inside the outline: vertical extension, then a transition of `radius` into the floor, or a straight `bank`. Its optional block holds `flat` statements that lower the floor to terraces, `raise` statements that lift it (banked mesas, spines, rollers), `mound` statements that add humps (the highest mound wins), and `wall` statements that give runs of the rim their own straight bank."),
            MoveTemp(P));
        Carve.bAcceptsBlock = true;
        Carve.bBlockOptional = true;
        Ops.Add(MoveTemp(Carve));
    }
    {
        TArray<FPwModelParamSpec> P = {
            Param(TEXT("at"), T::Vector2, TEXT(""), TEXT("A bump around one point (x, y). One of at, path, outline.")),
            Param(TEXT("path"), T::PointList2, TEXT(""), TEXT("A ridge along a polyline [(x, y), ...]. One of at, path, outline.")),
            Param(TEXT("outline"), T::PointList2, TEXT(""), TEXT("A mesa: full height inside the polygon. One of at, path, outline.")),
            Param(TEXT("height"), T::Number, TEXT(""), TEXT("Height of the core above the base."), true),
            Param(TEXT("radius"), T::Number, TEXT(""), TEXT("Shoulder width: the height falls off as a half cosine from the core to zero at this distance."), true),
        };
        AppendFieldParams(P, TEXT("base"), TEXT("Base height; omitted, the deck height. Not allowed inside carve or prism, where the floor or top is the base"));
        {
            TArray<FPwModelParamSpec> F = {
                Param(TEXT("outline"), T::PointList2, TEXT(""), TEXT("The flat area [(x, y), ...]: at least 3 points, either winding."), true),
                Param(TEXT("radius"), T::Number, TEXT(""), TEXT("Transition radius: outside the outline the floor rises from the flat on a circular arc of this radius until it meets the carve floor."), true),
            };
            F.Add(Param(TEXT("radius_top"), T::Number, TEXT(""),
                TEXT("Makes the rise an S-curve up to the base level: concave `radius` at the flat, convex `radius_top` into the base, tangent, with a vertical between them when the step is taller than the two radii. Omitted, the concave arc meets the base at a crease.")));
            AppendFieldParams(F, TEXT("z"), TEXT("Height of the flat"));
            AppendFieldParams(F, TEXT("z_top"), TEXT("Top of the step out of the flat: with it the rise is an S-step from z to z_top (radius, radius_top) that stops at its plan width, and the floor beyond is not lifted. Omitted, the step rises to the base"));
            Ops.Add(SdfOp(TEXT("flat"),
                TEXT("Inside a carve or prism block: lowers the floor (or top) to a flat terrace at z inside its outline, rising out of it with a circular transition of `radius` (an S-curve with `radius_top`); the result is the lowest of the base and every flat. Raises and mounds then lift it."), MoveTemp(F)));
        }
        {
            TArray<FPwModelParamSpec> R = {
                Param(TEXT("outline"), T::PointList2, TEXT(""), TEXT("A raised area [(x, y), ...]: full height inside. One of outline, path.")),
                Param(TEXT("path"), T::PointList2, TEXT(""), TEXT("A raised line [(x, y), ...] (a crest, a spine, the top line of a bank): full height on it. One of outline, path.")),
                Param(TEXT("bank"), T::Number, TEXT(""),
                    TEXT("Falls away at this slope in degrees (0-90 exclusive): a banked mesa or spine. Without radius it falls until it meets the surface; with radius it stops at the base with a toe fillet of that radius.")),
                Param(TEXT("radius"), T::Number, TEXT(""),
                    TEXT("With bank: the toe fillet into the base. Without bank: a roller, the concave radius at its foot on the base.")),
                Param(TEXT("radius_top"), T::Number, TEXT("0"),
                    TEXT("Roller only: the convex radius at its crest, tangent to the concave foot (a vertical between them when the height exceeds both radii).")),
                Param(TEXT("z_along"), T::PointList2, TEXT(""), TEXT("With path: the crest height by distance along the path from its first point, [(u, z), ...], linear between rows and held past the ends, taken at the path point nearest the evaluated point; replaces z. Every cross-section keeps its profile, and a crest that falls to its foot ends the raise with no end cap.")),
                Param(TEXT("late"), T::Bool, TEXT("false"), TEXT("Roller only: stands on the floor after the flats and is applied after the cones and the first cradle's mound, before that cradle's bowl and mouth carves (no cradle: last), so the mound does not stand on it (they meet in a crisp crease, or its own fillet) and the cavity still cuts it.")),
                Param(TEXT("mask"), T::PointList2, TEXT(""), TEXT("An outline [(x, y), ...]: the raise has no effect outside it (a crisp edge where it stands above its neighbour). A fillet is shaped on the whole raise and then masked too.")),
                Param(TEXT("fillet"), T::Number, TEXT("0"), TEXT("Rounds the corners where this surface meets the floor so far with a rolling ball of this radius (a closing restricted to the pair, so the floor's and the item's own corners stay and crests get no spike); a cradle sweeps into its uncapped shell. 0 keeps the crisp intersection.")),
            };
            {
                FPwModelParamSpec Foot = Param(TEXT("foot"), T::Enum, TEXT("base"),
                    TEXT("What a filleted bank or roller stands on: base (the block's own field), floor (the surface after the flat statements, so a spine between two floor levels has its own foot on each side and fills no pit beyond its width) or below (the surface after the flats and the earlier raises, so a spine stands on another raise)."));
                Foot.AllowedValues = { TEXT("base"), TEXT("floor"), TEXT("below") };
                R.Add(MoveTemp(Foot));
            }
            AppendFieldParams(R, TEXT("z"), TEXT("Height of the raised area or line"));
            Ops.Add(SdfOp(TEXT("raise"),
                TEXT("Inside a carve or prism block: lifts the floor (or top) to z on an outline or along a path, falling to the base (the statement's own field) as a straight bank (`bank`, optionally filleted) or a roller (`radius`, `radius_top`). The result is the highest of the flats' result and every raise. Needs bank or radius."), MoveTemp(R)));
        }
        {
            TArray<FPwModelParamSpec> T2 = {
                Param(TEXT("select"), T::PointList2, TEXT(""), TEXT("Polygon [(x, y), ...]: points whose nearest flat-outline point lies inside take this run. The first toe that selects it wins; a point in a sliver between two runs (within 2 units of both) takes the nearer one."), true),
                Param(TEXT("radius"), T::Number, TEXT(""), TEXT("The run's concave radius; omitted, the flat's.")),
                Param(TEXT("radius_top"), T::Number, TEXT(""), TEXT("The run's convex radius; omitted, the flat's.")),
                Param(TEXT("flat"), T::Bool, TEXT("false"), TEXT("true: no step on this run; the flat continues up to w_max out from its outline and the floor beyond is not lowered.")),
                Param(TEXT("w_max"), T::Number, TEXT(""), TEXT("With flat=true: how far the flat continues past the outline. Omitted, without limit.")),
                Param(TEXT("end"), T::Number, TEXT("0"), TEXT("With flat=true: within this distance of the run's free end (along the toe from the nearest toe point outside every flat run) the flat hands over to that neighbouring toe's rise, scaled by 1 - smoothstep(u / end), so the floor stays C1 across the run's end instead of stepping. 0: a crisp end.")),
            };
            AppendFieldParams(T2, TEXT("z_top"), TEXT("The run's step top; omitted, the flat's z_top"));
            Ops.Add(SdfOp(TEXT("toe"),
                TEXT("Inside a carve or prism block, right after a flat (or another toe): a run of that flat's toe with its own step. A point takes the run of the nearest point of the flat's outline, so runs meet crisply where their nearest-point regions meet."), MoveTemp(T2)));
        }
        {
            TArray<FPwModelParamSpec> L = {
                Param(TEXT("with"), T::Enum, TEXT("max"), TEXT("How the level joins the surface it sits in: max (the higher of the two, a union of solids) or min (the lower, an intersection)."), false, { TEXT("max"), TEXT("min") }),
            };
            AppendFieldParams(L, TEXT("z"), TEXT("The level's own base surface, before its block's modifiers"));
            FPwModelOpSpec Level = SdfOp(TEXT("level"),
                TEXT("Inside a carve or prism block, or another level: a second surface, its base field z shaped by its own block (flat, toe, raise, cone, cradle, level), combined with the surface it sits in after that surface's own flats, raises, cones and cradles and before the mounds: the higher of the two (with=max) or the lower (with=min). Nested levels build max/min trees of shaped surfaces."), MoveTemp(L));
            Level.bAcceptsBlock = true;
            Level.bBlockOptional = true;
            Ops.Add(MoveTemp(Level));
        }
        {
            TArray<FPwModelParamSpec> Lf;
            AppendFieldParams(Lf, TEXT("z"), TEXT("The lift surface's base field, before its block's modifiers"));
            FPwModelOpSpec Lift = SdfOp(TEXT("lift"),
                TEXT("Inside a carve block with rim_smooth: raises the walls' rim, not the deck. At every rim point the walls take the higher of the smoothed rim and this surface (its base z shaped by its own block of flat, toe, raise, cone, cradle and level statements), so next to a raised stretch of rim (a wall top) the lower neighbour's wall is cut from the raised wall's template and the neighbour's deck runs out to where that surface reaches it. Only the raised part ends, in a vertical end face."), MoveTemp(Lf));
            Lift.bAcceptsBlock = true;
            Lift.bBlockOptional = true;
            Ops.Add(MoveTemp(Lift));
        }
        Ops.Add(SdfOp(TEXT("cone"),
            TEXT("Inside a carve or prism block, after flat and raise: an elliptic cone standing on the floor (the apex up, straight flanks down with a toe fillet), or with s_profile an S-profile hump: concave `radius` at the floor, convex `radius_top` at the crest. The surface is the higher of the floor and the cone."), {
            Param(TEXT("at"), T::Vector3, TEXT(""), TEXT("Apex (x, y, z)."), true),
            Param(TEXT("axes"), T::Vector2, TEXT(""), TEXT("Plan semi-axes (a, b) at the reference height: a along `angle`, b across."), true),
            Param(TEXT("a_back"), T::Number, TEXT(""), TEXT("Semi-axis a behind the apex (against `angle`); omitted, a.")),
            Param(TEXT("angle"), T::Number, TEXT("0"), TEXT("Direction of axis a in degrees, counter-clockwise from +X.")),
            Param(TEXT("radius"), T::Number, TEXT("0"), TEXT("Toe fillet into the floor (s_profile: the concave foot).")),
            Param(TEXT("radius_top"), T::Number, TEXT("0"), TEXT("Crest arc, ending on the straight flank (s_profile: the convex crest).")),
            Param(TEXT("zref"), T::Number, TEXT(""), TEXT("Height where the plan section is the (a, b) ellipse, setting the flank slope; omitted, the block's base under the apex.")),
            Param(TEXT("s_profile"), T::Bool, TEXT("false"), TEXT("An S-profile hump of radius and radius_top from the floor up to the apex height, its crest clamped flat at the apex.")),
            Param(TEXT("foot_d"), T::Number, TEXT(""), TEXT("With s_profile: the foot lands at this plan distance from the apex over any floor depth H: the crest keeps radius_top and the concave foot becomes (d^2 + H^2) / 2H - radius_top (radius is then unused).")),
            Param(TEXT("foot_d_by_height"), T::PointList2, TEXT(""), TEXT("With s_profile: foot_d by the apex's height above the local floor, [(H, d), ...], linear between rows and held past the ends.")),
            Param(TEXT("fillet"), T::Number, TEXT("0"), TEXT("Rounds the corners where this surface meets the floor so far with a rolling ball of this radius (a closing restricted to the pair, so the floor's and the item's own corners stay and crests get no spike); a cradle sweeps into its uncapped shell. 0 keeps the crisp intersection.")),
        }));
        Ops.Add(SdfOp(TEXT("cradle"),
            TEXT("Inside a carve or prism block, after flat and raise: a spherical cradle. Behind the lip plane through `at` (facing `open`) the floor inside the plan circle of `radius` is the lower inner hemisphere, and outside it a mound of revolution rises from the floor (concave `radius_foot`) to the outer sphere (`radius` + `shell`) as its crest; in front of the plane the inner sphere is carved below the floor, opening the pit to it. An overhanging shell (hood) is a separate solid."), {
            Param(TEXT("at"), T::Vector3, TEXT(""), TEXT("Sphere centre (x, y, z); the lip plane passes through it."), true),
            Param(TEXT("radius"), T::Number, TEXT(""), TEXT("Inner sphere radius."), true),
            Param(TEXT("open"), T::Vector2, TEXT(""), TEXT("Plan direction (x, y) the cradle opens towards: the lip plane's normal."), true),
            Param(TEXT("shell"), T::Number, TEXT("0"), TEXT("Shell thickness: the mound behind crests on the sphere of radius + shell.")),
            Param(TEXT("radius_foot"), T::Number, TEXT("0"), TEXT("Concave radius where the mound behind meets the floor.")),
            Param(TEXT("phi"), T::Vector2, TEXT(""), TEXT("(from, to) azimuths in degrees, counter-clockwise from +X: the back is this wedge instead of the half-plane behind the lip (a lip that flares past the great circle at its foot).")),
            Param(TEXT("lip_off"), T::Number, TEXT("0"), TEXT("The lip plane lies this far behind the centre (against open).")),
            Param(TEXT("foot"), T::Enum, TEXT("floor"), TEXT("What the mound stands on: floor (the floor after flats) or surface (the floor so far, cones included)."), false, { TEXT("floor"), TEXT("surface") }),
            Param(TEXT("mound_cap"), T::Bool, TEXT("false"), TEXT("Behind the lip the mound stops at the sphere's equator height: no outer-sphere face above it (a hood owns it).")),
            Param(TEXT("fillet"), T::Number, TEXT("0"), TEXT("Rounds the corners where this surface meets the floor so far with a rolling ball of this radius (a closing restricted to the pair, so the floor's and the item's own corners stay and crests get no spike); a cradle sweeps into its uncapped shell. 0 keeps the crisp intersection.")),
            Param(TEXT("mound_all"), T::Bool, TEXT("false"), TEXT("The mound goes all round (no back wedge, no end_deg banks); in front of the lip it stops at the equator height, so its flanks sweep down into the floor.")),
            Param(TEXT("end_deg"), T::Number, TEXT(""), TEXT("In front of the lip the mound ends in straight banks of this slope (degrees) falling away from the lip edges.")),
            Param(TEXT("inner"), T::Enum, TEXT("sphere"), TEXT("Behind the lip inside the radius: sphere (the inner sphere is the floor) or shell (the floor lies on the mid-shell sphere, hidden inside a hood that owns the inner face)."), false, { TEXT("sphere"), TEXT("shell") }),
            Param(TEXT("bowl_flat"), T::Number, TEXT(""), TEXT("The bowl section is a flat this wide plus side arcs that end vertical at radius, instead of the sphere; the mouth's end cap follows it.")),
            Param(TEXT("mouth_z_top"), T::Number, TEXT(""), TEXT("Adds a mouth: in front of the lip a trough of the radius along open, its bottom an S-step up to this height; past the step a quarter sphere ends it. Only carves.")),
            Param(TEXT("mouth_flat"), T::Number, TEXT("0"), TEXT("Mouth: length of the flat bottom from the centre along open before the step.")),
            Param(TEXT("mouth_radius"), T::Number, TEXT("0"), TEXT("Mouth: concave radius of the step.")),
            Param(TEXT("mouth_radius_top"), T::Number, TEXT("0"), TEXT("Mouth: convex radius of the step.")),
        }));
        TArray<FPwModelParamSpec> WallParams = {
            Param(TEXT("select"), T::PointList2, TEXT(""), TEXT("Polygon [(x, y), ...] choosing rim segments by their midpoint. A segment belongs to the first wall that selects it."), true),
            Param(TEXT("bank"), T::Number, TEXT(""), TEXT("Slope in degrees, 0-90 exclusive. Omitted, the wall is a transition of `radius`.")),
            Param(TEXT("radius"), T::Number, TEXT(""), TEXT("With bank: toe fillet into the floor, tangent to the slope and the floor (omitted, a crease). Without bank: the wall's own transition radius (needed).")),
            Param(TEXT("ext"), T::Number, TEXT("0"), TEXT("With bank: the bank starts this far below the rim, behind a vertical face of that height at the rim.")),
            Param(TEXT("carve"), T::Bool, TEXT("true"), TEXT("false: the selected run carves no wall of its own (a short jog joining two lips); the other runs' walls carry on across it. Needs neither bank nor radius.")),
            Param(TEXT("end_cut"), T::Bool, TEXT("false"), TEXT("Bank wall: no solid past the free ends of its run, so it ends on the perpendicular through each end (flush with a square neighbour) instead of a cone around the end point.")),
            Param(TEXT("toe"), T::Number, TEXT("0"), TEXT("Radius wall: the transition's foot lies this far inside the rim (a flat-bottomed approach in front of the arc), instead of at the arc's plan width.")),
            Param(TEXT("depth"), T::Number, TEXT("0"), TEXT("Radius wall: a constant depth below the rim for this run instead of the floor under each point; past the toe the floor is the carve's own, and the run adds nothing past its free ends.")),
        };
        AppendFieldParams(WallParams, TEXT("rim"), TEXT("This run's rim height instead of the carve's (a bank whose drawn top is one level while the deck at its ends belongs to a higher neighbour)"));
        AppendFieldParams(WallParams, TEXT("knee"), TEXT("Bank wall: the bank face starts at this level and a vertical face covers whatever the rim stands above it, so a rim that steps along the bank changes only the vertical part. Replaces ext"));
        Ops.Add(SdfOp(TEXT("wall"),
            TEXT("Inside a carve block only: the rim segments whose midpoint lies inside `select` carve their own wall from their own run of the rim: a straight bank of `bank` degrees down to the floor under each point, or (radius without bank) the carve's transition profile with this constant radius. The rest keep the carve's profile. Where unlike walls meet, the edge is crisp."), MoveTemp(WallParams)));
        Ops.Add(SdfOp(TEXT("mound"),
            TEXT("A cosine-shouldered raise: bump, ridge or mesa. On its own it adds a solid mound on its base (a jump, a hump); inside a carve or prism block it adds to that floor or top."), MoveTemp(P)));
    }
    Ops.Add(SdfOp(TEXT("box"), TEXT("An exact box solid, centred at `at`."), {
        Param(TEXT("at"), T::Vector3, TEXT(""), TEXT("Centre."), true),
        Param(TEXT("size"), T::Vector3, TEXT(""), TEXT("Full extents along the box's own X, Y and Z."), true),
        Param(TEXT("rotate"), T::Vector3, TEXT("(0, 0, 0)"), TEXT("Rotation (roll, pitch, yaw) in degrees about the centre.")),
    }));
    Ops.Add(SdfOp(TEXT("sphere"), TEXT("An exact sphere solid."), {
        Param(TEXT("at"), T::Vector3, TEXT(""), TEXT("Centre."), true),
        Param(TEXT("radius"), T::Number, TEXT(""), TEXT("Radius."), true),
    }));
    Ops.Add(SdfOp(TEXT("capsule"), TEXT("An exact capsule solid: every point within radius of the segment from-to."), {
        Param(TEXT("from"), T::Vector3, TEXT(""), TEXT("One end of the axis segment."), true),
        Param(TEXT("to"), T::Vector3, TEXT(""), TEXT("The other end."), true),
        Param(TEXT("radius"), T::Number, TEXT(""), TEXT("Radius."), true),
    }));
    const TCHAR* const Combinators[][2] = {
        { TEXT("union"), TEXT("Builds the block's solid from empty, then adds it to the solid so far.") },
        { TEXT("subtract"), TEXT("Builds the block's solid from empty, then removes it from the solid so far.") },
        { TEXT("intersection"), TEXT("Builds the block's solid from empty, then keeps only what is inside both.") },
    };
    for (const auto& Combinator : Combinators)
    {
        FPwModelOpSpec Spec = SdfOp(Combinator[0], Combinator[1], {
            Param(TEXT("blend"), T::Number, TEXT("0"),
                TEXT("Smooth radius of the combination (polynomial smooth min/max); 0 is a sharp edge.")),
        });
        Spec.bAcceptsBlock = true;
        Ops.Add(MoveTemp(Spec));
    }
}

void PwModelSdf::Validate(const FPwOp& Op, EPwModelOpContext Context, FErrorFn Error)
{
    using namespace PwModelSdfPrivate;
    const FString& Name = Op.OpName;
    auto ErrorAt = [&Error, &Op](const TCHAR* Code, const FPwValue* At, FString Message)
    {
        Error(Code, At ? At->Line : Op.Line, At ? At->Column : Op.Column, MoveTemp(Message));
    };

    if (Context == EPwModelOpContext::Part)
    {
        if (Name != TEXT("sdf"))
        {
            return;
        }
        const FPwValue* Region = Op.Params.Find(TEXT("region"));
        if (Region && Region->Type == EPwValueType::Tuple && Region->Tuple.Num() == 4
            && !(Region->Tuple[2] > Region->Tuple[0] && Region->Tuple[3] > Region->Tuple[1]))
        {
            ErrorAt(PwSourceDiagnosticCodes::PWSRC_BAD_VALUE, Region,
                TEXT("region=(x0, y0, x1, y1) needs x1 > x0 and y1 > y0."));
        }
        // flat, raise and wall only mean something inside a carve or prism block (their own
        // Validate checks those children); anywhere else in the sdf they are refused.
        TFunction<void(const TArray<FPwOp>&)> FindStrayFlats = [&](const TArray<FPwOp>& Statements)
        {
            for (const FPwOp& Statement : Statements)
            {
                if (Statement.OpName == TEXT("flat") || Statement.OpName == TEXT("level") || Statement.OpName == TEXT("lift") || Statement.OpName == TEXT("raise") || Statement.OpName == TEXT("cradle") || Statement.OpName == TEXT("cone") || Statement.OpName == TEXT("toe") || Statement.OpName == TEXT("wall"))
                {
                    Error(PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP, Statement.Line, Statement.Column,
                        FString::Printf(TEXT("'%s' shapes a prism top or a carve floor and belongs inside a prism or carve block."), *Statement.OpName));
                }
                else if (Statement.OpName != TEXT("carve") && Statement.OpName != TEXT("prism"))
                {
                    FindStrayFlats(Statement.Children);
                }
            }
        };
        FindStrayFlats(Op.Children);
        return;
    }
    if (Context != EPwModelOpContext::Sdf)
    {
        return;
    }

    // Each entry: the members of one either/or group; bRequired = exactly one, else at most one.
    struct FGroup
    {
        const TCHAR* Op;
        TArray<const TCHAR*> Members;
        TArray<bool> bIsSlot;
        bool bRequired;
    };
    static const TArray<FGroup> Groups = {
        { TEXT("heightfield"), { TEXT("z") }, { true }, true },
        { TEXT("prism"), { TEXT("top") }, { true }, true },
        { TEXT("prism"), { TEXT("bottom") }, { true }, false },
        { TEXT("carve"), { TEXT("rim"), TEXT("rim_smooth") }, { true, false }, false },
        { TEXT("carve"), { TEXT("floor"), TEXT("depth") }, { true, true }, true },
        { TEXT("carve"), { TEXT("radius"), TEXT("radius_outline"), TEXT("radius_by_depth"), TEXT("bank") }, { true, false, false, false }, true },
        { TEXT("flat"), { TEXT("z") }, { true }, true },
        { TEXT("flat"), { TEXT("z_top") }, { true }, false },
        { TEXT("wall"), { TEXT("rim") }, { true }, false },
        { TEXT("wall"), { TEXT("knee") }, { true }, false },
        { TEXT("carve"), { TEXT("rim_depth_ref") }, { true }, false },
        { TEXT("level"), { TEXT("z") }, { true }, true },
        { TEXT("lift"), { TEXT("z") }, { true }, true },
        { TEXT("toe"), { TEXT("z_top") }, { true }, false },
        { TEXT("raise"), { TEXT("z") }, { true }, true },
        { TEXT("raise"), { TEXT("outline"), TEXT("path") }, { false, false }, true },
        { TEXT("mound"), { TEXT("at"), TEXT("path"), TEXT("outline") }, { false, false, false }, true },
        { TEXT("mound"), { TEXT("base") }, { true }, false },
    };
    for (const FGroup& Group : Groups)
    {
        if (Name != Group.Op)
        {
            continue;
        }
        int32 Written = 0;
        TArray<FString> Spellings;
        const FPwValue* Second = nullptr;
        for (int32 M = 0; M < Group.Members.Num(); ++M)
        {
            const int32 N = Group.bIsSlot[M] ? CountSlot(Op, Group.Members[M]) : (Op.Params.Contains(Group.Members[M]) ? 1 : 0);
            if (N > 0 && Written > 0 && !Second)
            {
                Second = Group.bIsSlot[M] ? FirstSpelling(Op, Group.Members[M]) : Op.Params.Find(Group.Members[M]);
            }
            Written += N;
            if (Group.bIsSlot[M])
            {
                for (const TCHAR* Suffix : FieldSuffixes)
                {
                    Spellings.Add(FString(Group.Members[M]) + Suffix);
                }
            }
            else
            {
                Spellings.Add(Group.Members[M]);
            }
        }
        const FString List = FString::Join(Spellings, TEXT(", "));
        if (Written > 1)
        {
            ErrorAt(PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT, Second ? Second : FirstSpelling(Op, Group.Members[0]),
                FString::Printf(TEXT("'%s' gives more than one of %s. They spell one value; keep exactly one."), *Name, *List));
        }
        else if (Written == 0 && Group.bRequired
                 && !(Name == TEXT("raise") && Op.Params.Contains(TEXT("z_along")) && FCString::Strcmp(Group.Members[0], TEXT("z")) == 0))
        {
            ErrorAt(PwSourceDiagnosticCodes::PWSRC_MISSING_PARAM, nullptr,
                FString::Printf(TEXT("'%s' needs one of %s."), *Name, *List));
        }
    }

    for (const TCHAR* ListName : { TEXT("outline"), TEXT("path"), TEXT("select") })
    {
        const FPwValue* List = Op.Params.Find(ListName);
        const int32 Min = FCString::Strcmp(ListName, TEXT("path")) == 0 ? 2 : 3;
        if (List && List->Type == EPwValueType::TupleList && List->TupleList.Num() < Min)
        {
            ErrorAt(PwSourceDiagnosticCodes::PWSRC_BAD_VALUE, List,
                FString::Printf(TEXT("'%s' %s= needs at least %d points, got %d."), *Name, ListName, Min, List->TupleList.Num()));
        }
    }

    if (Name == TEXT("raise") && !Op.Params.Contains(TEXT("bank")) && !Op.Params.Contains(TEXT("radius")) && !Op.Params.Contains(TEXT("radius_top")))
    {
        ErrorAt(PwSourceDiagnosticCodes::PWSRC_MISSING_PARAM, nullptr,
            TEXT("'raise' needs bank= (a straight fall) or radius= (a roller)."));
    }

    if (Name == TEXT("level") || Name == TEXT("lift"))
    {
        for (const FPwOp& Child : Op.Children)
        {
            const FString& ChildName = Child.OpName;
            if (ChildName != TEXT("flat") && ChildName != TEXT("toe") && ChildName != TEXT("raise") && ChildName != TEXT("cone")
                && ChildName != TEXT("cradle") && ChildName != TEXT("level"))
            {
                Error(PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP, Child.Line, Child.Column, FString::Printf(
                    TEXT("'%s' cannot appear inside %s; its block holds flat, toe, raise, cone, cradle and level statements, which shape its surface."), *ChildName, *Name));
            }
        }
    }
    if (Name == TEXT("carve") || Name == TEXT("prism"))
    {
        const bool bCarve = Name == TEXT("carve");
        for (const FPwOp& Child : Op.Children)
        {
            const FString& ChildName = Child.OpName;
            if (ChildName == TEXT("flat") || ChildName == TEXT("level") || ChildName == TEXT("raise") || ChildName == TEXT("cradle") || ChildName == TEXT("cone") || ChildName == TEXT("toe") || (bCarve && (ChildName == TEXT("wall") || ChildName == TEXT("lift"))))
            {
                continue;
            }
            if (ChildName != TEXT("mound"))
            {
                Error(PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP, Child.Line, Child.Column, bCarve
                    ? FString::Printf(TEXT("'%s' cannot appear inside carve; its block holds flat, raise and mound statements, which shape the floor, and wall statements, which bank runs of the rim."), *ChildName)
                    : FString::Printf(TEXT("'%s' cannot appear inside prism; its block holds flat, raise and mound statements, which shape the top."), *ChildName));
            }
            else if (CountSlot(Child, TEXT("base")) > 0)
            {
                ErrorAt(PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT, FirstSpelling(Child, TEXT("base")),
                    FString::Printf(TEXT("A mound inside %s stands on its %s; base= would give it a second base. Drop base=, or move the mound out of the block."),
                        *Name, bCarve ? TEXT("floor") : TEXT("top")));
            }
        }
    }
}

GeometryOps::FOpResult PwModelSdf::Generate(const FPwOp& Op, UDynamicMesh* Out, const FTransform& Local,
                                            const FString& SourcePath)
{
    using namespace PwModelSdfPrivate;
    using namespace PwValueRead;

    const double Voxel = GetNumber(Op.Params, TEXT("voxel"), 0.0);
    const FPwValue* RegionValue = FindValue(Op.Params, TEXT("region"));
    if (!(Voxel > 0.0) || !RegionValue || RegionValue->Tuple.Num() != 4)
    {
        return FOpResult::Fail(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("sdf needs voxel= > 0 and region=(x0, y0, x1, y1)."));
    }
    const double X0 = RegionValue->Tuple[0];
    const double Y0 = RegionValue->Tuple[1];
    const int32 NX = FMath::RoundToInt((RegionValue->Tuple[2] - X0) / Voxel) + 1;
    const int32 NY = FMath::RoundToInt((RegionValue->Tuple[3] - Y0) / Voxel) + 1;
    const double Reduce = GetNumber(Op.Params, TEXT("reduce"), 0.0);
    if (NX < 2 || NY < 2)
    {
        return FOpResult::Fail(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("sdf region spans less than one voxel (%g) on an axis."), Voxel));
    }

    const double TStart = FPlatformTime::Seconds();
    FBuilder Builder;
    if (!SourcePath.IsEmpty())
    {
        const FString Absolute = FPaths::IsRelative(SourcePath)
            ? FPaths::ConvertRelativePathToFull(FPaths::ProjectDir(), SourcePath) : SourcePath;
        Builder.SourceDir = FPaths::GetPath(Absolute);
    }
    TArray<FNode> Nodes;
    if (!Builder.BuildList(Op.Children, Nodes))
    {
        return FOpResult::Fail(ErrorCodes::ERR_INVALID_ARGUMENT, Builder.Error);
    }

    {
        FLattice Lattice;
        Lattice.X0 = X0;
        Lattice.Y0 = Y0;
        Lattice.Voxel = Voxel;
        Lattice.NX = NX;
        Lattice.NY = NY;
        FString PrepareError;
        if (!PrepareList(Nodes, Lattice, [](double, double) { return NoDeck; }, PrepareError))
        {
            return FOpResult::Fail(ErrorCodes::ERR_INVALID_ARGUMENT, PrepareError);
        }
    }

    FEvalContext Ctx;
    Ctx.Voxel = Voxel;
    Ctx.Seam = Voxel;
    Ctx.Eps = 1.0e-3 * Voxel;

    // Pass 1: the z extent, per row then reduced in row order.
    TArray<double> RowLo, RowHi;
    RowLo.Init(TNumericLimits<double>::Max(), NX);
    RowHi.Init(-TNumericLimits<double>::Max(), NX);
    ParallelFor(NX, [&](int32 I)
    {
        for (int32 J = 0; J < NY; ++J)
        {
            double Deck = NoDeck;
            RangeList(Nodes, X0 + I * Voxel, Y0 + J * Voxel, I, J, Deck, Ctx.Seam, RowLo[I], RowHi[I]);
        }
    });
    double Lo = TNumericLimits<double>::Max();
    double Hi = -TNumericLimits<double>::Max();
    for (int32 I = 0; I < NX; ++I)
    {
        Lo = FMath::Min(Lo, RowLo[I]);
        Hi = FMath::Max(Hi, RowHi[I]);
    }
    if (!(Lo <= Hi) || !FMath::IsFinite(Lo) || !FMath::IsFinite(Hi))
    {
        return FOpResult::Fail(ErrorCodes::ERR_INVALID_ARGUMENT,
            TEXT("sdf has nothing inside its region: no statement reaches a sample column."));
    }
    // Snapped to the global lattice, so neighbouring regions sample the same heights and their
    // shared boundary vertices coincide.
    Ctx.ZLo = FMath::FloorToDouble(Lo / Voxel - 6.0) * Voxel;
    Ctx.Nz = FMath::CeilToInt((Hi + 6.0 * Voxel - Ctx.ZLo) / Voxel) + 1;
    const int64 Samples = int64(NX) * NY * Ctx.Nz;
    if (Samples > MaxSamples)
    {
        return FOpResult::Fail(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("sdf lattice is %d x %d x %d = %lld samples, over the %lld budget. Use a smaller region or a larger voxel."),
            NX, NY, Ctx.Nz, Samples, MaxSamples));
    }

    // Pass 2: the field, solid-positive, one column per (I, J). Each column is written by one
    // task only, so the array is the same whatever the scheduling.
    TArray<float> Field;
    Field.SetNumUninitialized(int32(Samples));
    const double Snap = 1.0e-2 * Voxel;
    ParallelFor(NX, [&](int32 I)
    {
        TArray<double> Acc;
        TArray<TArray<double>> Scratch;
        for (int32 J = 0; J < NY; ++J)
        {
            Acc.Init(Air, Ctx.Nz);
            double Deck = NoDeck;
            EvalList(Nodes, X0 + I * Voxel, Y0 + J * Voxel, I, J, Deck, Acc.GetData(), Ctx, Scratch, 0);
            float* Column = Field.GetData() + (int64(I) * NY + J) * Ctx.Nz;
            for (int32 K = 0; K < Ctx.Nz; ++K)
            {
                // Solid-positive. A sample within a hundredth of a voxel of the surface is put
                // on it (zero, see MarchTetrahedra): the crossings next to it would otherwise be
                // that close together and leave near-zero-area triangles that no collapse can remove.
                const double V = -Acc[K];
                Column[K] = FMath::Abs(V) < Snap ? 0.f : float(V);
            }
        }
    });

    const double TField = FPlatformTime::Seconds();
    FDynamicMesh3 Mesh;
    TArray<FCellTris> Cells;
    MarchTetrahedra(Field, NX, NY, Ctx.Nz, FVector3d(X0, Y0, Ctx.ZLo), Voxel, Mesh, Cells);
    Field.Empty();
    if (Mesh.TriangleCount() == 0)
    {
        return FOpResult::Fail(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("sdf produced no surface in region (%g, %g)-(%g, %g): the solid is empty or fills it."),
            X0, Y0, RegionValue->Tuple[2], RegionValue->Tuple[3]));
    }

    const double TMarch = FPlatformTime::Seconds();
    const int32 SampledTris = Mesh.TriangleCount();
    int32 Rounds = 0;
    double TCheck = 0.0;
    TArray<FString> Warnings;
    if (Reduce > 0.0)
    {
        // No collapse may move the surface more than a tenth of a voxel from the sampled mesh, so
        // reduce is an upper bound: flat ground thins out, curves and edges keep their density.
        // The region boundary is fixed, so a neighbouring region's mesh meets this one exactly.
        FLatticeProjection Target;
        Target.Mesh = &Mesh;
        Target.Cells = &Cells;
        Target.Origin = FVector3d(X0, Y0, Ctx.ZLo);
        Target.Voxel = Voxel;
        Target.Tol = 0.1 * Voxel;
        Target.N[0] = NX;
        Target.N[1] = NY;
        Target.N[2] = Ctx.Nz;
        const int32 BlockCubes = FMath::Max(CVarSdfSimplifyBlock.GetValueOnAnyThread(), 0);

        // A collapse can fold a sliver through a neighbouring sheet, which the bound does not see.
        // Each crossing pins the sampled vertices around it and the simplification is redone, so
        // those places keep their sampled triangles; a few rounds, then the sampled mesh itself.
        TSet<int32> Pinned;
        bool bClean = false;
        for (int32 Round = 0; Round < 4 && !bClean; ++Round)
        {
            ++Rounds;
            FDynamicMesh3 Reduced = SimplifyBounded(Mesh, Cells, Target, Reduce, BlockCubes, Pinned);
            const double TCheck0 = FPlatformTime::Seconds();
            const TArray<FAxisAlignedBox3d> Crossings = SelfIntersectionBoxes(Reduced);
            TCheck += FPlatformTime::Seconds() - TCheck0;
            bClean = Crossings.IsEmpty();
            if (bClean)
            {
                Mesh = MoveTemp(Reduced);
                break;
            }
            for (FAxisAlignedBox3d Box : Crossings)
            {
                Box.Expand(Voxel * (1 << Round));
                for (const int32 Vid : Mesh.VertexIndicesItr())
                {
                    if (Box.Contains(Mesh.GetVertex(Vid)))
                    {
                        Pinned.Add(Vid);
                    }
                }
            }
        }
        if (!bClean)
        {
            Warnings.Add(TEXT("sdf: simplification kept crossing itself after 4 rounds, so this region is left unsimplified (reduce= ignored)."));
        }
        Mesh.CompactInPlace();
    }

    UE_LOG(LogPwModelSdf, Log, TEXT("sdf %dx%dx%d: field %.2f s, march %.2f s (%d tris), reduce %.2f s (%d rounds, crossing checks %.2f s, %d tris)"),
        NX, NY, Ctx.Nz, TField - TStart, TMarch - TField, SampledTris, FPlatformTime::Seconds() - TMarch, Rounds, TCheck, Mesh.TriangleCount());

    Mesh.EnableAttributes();
    FMeshNormals::InitializeOverlayToPerVertexNormals(Mesh.Attributes()->PrimaryNormals(), false);
    if (!Local.Equals(FTransform::Identity))
    {
        MeshTransforms::ApplyTransform(Mesh, FTransformSRT3d(Local), true);
    }

    FOpResult Result = FOpResult::Ok();
    Result.Warnings = MoveTemp(Warnings);
    Result.TrianglesAfter = Mesh.TriangleCount();
    Result.VerticesAfter = Mesh.VertexCount();
    Result.bChanged = true;
    Out->EditMesh([&Mesh](FDynamicMesh3& Target) { Target = MoveTemp(Mesh); });
    return Result;
}
