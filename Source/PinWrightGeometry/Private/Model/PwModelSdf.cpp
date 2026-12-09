// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Model/PwModelSdf.h"

#include <limits>

#include "Async/ParallelFor.h"
#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "DynamicMesh/MeshNormals.h"
#include "DynamicMesh/MeshTransforms.h"
#include "MeshConstraints.h"
#include "MeshSimplification.h"
#include "DynamicMesh/DynamicMeshAABBTree3.h"
#include "ProjectionTargets.h"
#include "UDynamicMesh.h"

#include "Handlers/ErrorCodes.h"
#include "Model/PwModelDiagnostic.h"
#include "PwSource/PwDiagnostic.h"
#include "PwSource/PwValueRead.h"

// Named namespace rather than anonymous: this module builds with bUseUnity = true.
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

enum class EKind : uint8 { Heightfield, Prism, Carve, Mound, Flat, Box, Sphere, Capsule, Union, Subtract, Intersection };

struct FNode
{
    EKind Kind = EKind::Union;
    FField Z, Top, Bottom, Rim, Floor, Depth, Radius, Base;
    bool bReplace = false;
    double Bank = 0.0;
    bool bBank = false;
    double Edge = 0.0;
    TArray<double> RadiusPerPoint; // carve radius_outline, one per outline point
    TArray<FVector2d> RadiusByDepth; // carve radius_by_depth (depth, radius), ascending depth
    double FlatRadius = 0.0;       // flat: rise radius out of its outline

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

    // mound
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

    // Cosine-shouldered height: Height at the core, 0 at Shoulder beyond it.
    double MoundDistance(double X, double Y) const
    {
        switch (MoundShape)
        {
        case EMoundShape::Point:   return FMath::Sqrt(FMath::Square(X - Point.X) + FMath::Square(Y - Point.Y));
        case EMoundShape::Path:    return PolylineDistance(Path, X, Y);
        default:                   return FMath::Max(-Outline.Signed(X, Y), 0.0);
        }
    }
    double MoundHeight(double D) const
    {
        const double S = FMath::Clamp(D / FMath::Max(Shoulder, UE_DOUBLE_SMALL_NUMBER), 0.0, 1.0);
        return Height * 0.5 * (1.0 + FMath::Cos(UE_DOUBLE_PI * S));
    }
};

// Air distance of a carve's wall profile, positive in air. u: distance inside the outline,
// v: height above the rim, D: depth (>= 0), R: transition radius; or a straight bank.
// Vertical extension from the rim down to the top of the transition, an arc of radius R tangent
// to the floor, the floor at v = -D; when D < R the arc is cut at the rim.
double ProfileAir(double U, double V, double D, double R, bool bBank, double BankDeg, double Eps)
{
    D = FMath::Max(D, Eps);
    if (bBank)
    {
        const double Rad = FMath::DegreesToRadians(BankDeg);
        const double T = FMath::Tan(Rad);
        const double XC = D / T;
        const double H = U <= 0.0 ? 0.0 : (U >= XC ? -D : -U * T);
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

// The carve floor at (X, Y): floor field, or rim minus depth, raised by the highest mound.
// The carve floor: floor (or rim - depth), lowered by each flat to its height plus a circular rise
// of its radius out of its outline, then raised by the highest mound.
double CarveFloor(const FNode& Node, double X, double Y, double Rim)
{
    double F = Node.Floor.IsSet() ? Node.Floor.Eval(X, Y) : Rim - Node.Depth.Eval(X, Y);
    double Add = -TNumericLimits<double>::Max();
    for (const FNode& Child : Node.Children)
    {
        if (Child.Kind == EKind::Flat)
        {
            const double D = FMath::Max(-Child.Outline.Signed(X, Y), 0.0);
            const double R = Child.FlatRadius;
            if (D < R)
            {
                F = FMath::Min(F, Child.Z.Eval(X, Y) + R - FMath::Sqrt(R * R - D * D));
            }
        }
        else
        {
            Add = FMath::Max(Add, Child.MoundHeight(Child.MoundDistance(X, Y)));
        }
    }
    return Add > -TNumericLimits<double>::Max() ? F + Add : F;
}

// Z extent of everything that can put a surface in the column. Deck tracks the top of the last
// heightfield / prism containing the column (NaN when none).
void RangeList(const TArray<FNode>& Nodes, double X, double Y, double& Deck, double Seam,
               double& Lo, double& Hi)
{
    auto Include = [&Lo, &Hi](double Z)
    {
        Lo = FMath::Min(Lo, Z);
        Hi = FMath::Max(Hi, Z);
    };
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
            if (S > -Seam - UE_DOUBLE_KINDA_SMALL_NUMBER)
            {
                const double Top = Node.Top.Eval(X, Y);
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
        {
            const double Rim = Node.Rim.IsSet() ? Node.Rim.Eval(X, Y) : Deck;
            if (!FMath::IsNaN(Rim) && Node.Outline.Signed(X, Y) > -Seam)
            {
                Include(Rim);
                Include(FMath::Min(CarveFloor(Node, X, Y, Rim), Rim));
            }
            break;
        }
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
            RangeList(Node.Children, X, Y, InnerDeck, Seam, Lo, Hi);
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
void EvalList(const TArray<FNode>& Nodes, double X, double Y, double& Deck, double* Acc,
              const FEvalContext& Ctx, TArray<TArray<double>>& Scratch, int32 Depth)
{
    const int32 Nz = Ctx.Nz;
    auto ZAt = [&Ctx](int32 K) { return Ctx.ZLo + K * Ctx.Voxel; };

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
            const double Top = Node.Top.Eval(X, Y);
            const bool bBottom = Node.Bottom.IsSet();
            const double Bottom = bBottom ? Node.Bottom.Eval(X, Y) : 0.0;
            // replace clears the column exactly at the outline, so its walls sit on the outline.
            // Alone that leaves a zero-thickness crack where it meets earlier solid flush; a strip
            // one voxel either side of the outline re-adds the earlier solid below the lower of
            // the two tops, which closes it without showing anywhere.
            const double Join = FMath::IsNaN(Deck) ? -Air : FMath::Min(Top, Deck);
            const double StripOut = FMath::Abs(S) - Ctx.Seam;
            for (int32 K = 0; K < Nz; ++K)
            {
                const double Z = ZAt(K);
                double Solid = FMath::Max(-S, Z - Top);
                if (bBottom)
                {
                    Solid = FMath::Max(Solid, Bottom - Z);
                }
                if (Node.bReplace)
                {
                    const double Earlier = Acc[K];
                    const double Strip = FMath::Max(Earlier, FMath::Max(StripOut, Z - Join));
                    Acc[K] = FMath::Min(FMath::Min(FMath::Max(Earlier, S), Solid), Strip);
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
            const double Rim = Node.Rim.IsSet() ? Node.Rim.Eval(X, Y) : Deck;
            if (FMath::IsNaN(Rim))
            {
                break;
            }
            double R = 0.0;
            const double U = Node.RadiusPerPoint.Num()
                ? Node.Outline.Signed(X, Y, &Node.RadiusPerPoint, &R) : Node.Outline.Signed(X, Y);
            const double D = FMath::Max(Rim - CarveFloor(Node, X, Y, Rim), 0.0);
            if (Node.RadiusByDepth.Num())
            {
                R = Node.RadiusAtDepth(D);
            }
            else if (!Node.bBank && !Node.RadiusPerPoint.Num())
            {
                R = Node.Radius.Eval(X, Y);
            }
            for (int32 K = 0; K < Nz; ++K)
            {
                const double C = ProfileAir(U, ZAt(K) - Rim, D, R, Node.bBank, Node.Bank, Ctx.Eps);
                Acc[K] = RoundMax(Acc[K], FMath::Min(C, U), Node.Edge);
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
            EvalList(Node.Children, X, Y, InnerDeck, Inner.GetData(), Ctx, Scratch, Depth + 1);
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
            return ReadOutline(Op, TEXT("outline"), Node.Outline) && ReadField(Op, TEXT("top"), Node.Top)
                && ReadField(Op, TEXT("bottom"), Node.Bottom);
        }
        if (Name == TEXT("carve"))
        {
            Node.Kind = EKind::Carve;
            Node.bBank = HasValue(Op.Params, TEXT("bank"));
            Node.Bank = GetNumber(Op.Params, TEXT("bank"), 45.0);
            Node.Edge = FMath::Max(GetNumber(Op.Params, TEXT("edge"), 0.0), 0.0);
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
            for (const FPwOp& Child : Op.Children)
            {
                FNode& ChildNode = Node.Children.AddDefaulted_GetRef();
                if (Child.OpName == TEXT("flat"))
                {
                    ChildNode.Kind = EKind::Flat;
                    ChildNode.FlatRadius = GetNumber(Child.Params, TEXT("radius"), 0.0);
                    if (!(ChildNode.FlatRadius > 0.0))
                    {
                        return Fail(Child, TEXT("radius= must be greater than 0."));
                    }
                    if (!ReadOutline(Child, TEXT("outline"), ChildNode.Outline) || !ReadField(Child, TEXT("z"), ChildNode.Z))
                    {
                        return false;
                    }
                }
                else if (!BuildMound(Child, ChildNode))
                {
                    return false;
                }
            }
            return true;
        }
        if (Name == TEXT("mound"))
        {
            return BuildMound(Op, Node);
        }
        if (Name == TEXT("flat"))
        {
            return Fail(Op, TEXT("flat lowers a carve floor and belongs inside a carve block."));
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
void MarchTetrahedra(const TArray<float>& Field, int32 NX, int32 NY, int32 NZ, const FVector3d& Origin,
                     double Voxel, FDynamicMesh3& Mesh)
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
        };
        AppendFieldParams(P, TEXT("top"), TEXT("Top surface height"));
        AppendFieldParams(P, TEXT("bottom"), TEXT("Bottom surface height; omitted, the prism reaches down through the sampled region"));
        Ops.Add(SdfOp(TEXT("prism"),
            TEXT("A polygon outline extruded vertically between two height fields: a deck, a level, a ramp or bank (a tilted top), a wall. Sets the deck height to its top inside the outline."), MoveTemp(P)));
    }
    {
        TArray<FPwModelParamSpec> P = {
            Param(TEXT("outline"), T::PointList2, TEXT(""), TEXT("Rim polygon [(x, y), ...]: where the wall meets the deck. At least 3 points, either winding."), true),
            Param(TEXT("bank"), T::Number, TEXT(""),
                TEXT("Straight wall at this slope in degrees (0-90 exclusive) from the rim down to the floor, instead of the radius profile. Exclusive with radius.")),
            Param(TEXT("edge"), T::Number, TEXT("0"),
                TEXT("Rounds the rim, where the wall meets the deck, to an arc of this radius (bullnose or pool coping). 0 keeps a sharp rim; a sharp edge that does not follow the voxel grid meshes as a saw-tooth up to half a voxel deep, so give a visible rim at least 1.5 voxel.")),
        };
        AppendFieldParams(P, TEXT("rim"), TEXT("Rim height; omitted, the deck height under each point (the top of the last heightfield or prism in this block containing it), and nothing is carved where there is none"));
        AppendFieldParams(P, TEXT("floor"), TEXT("Floor height. Exclusive with depth"));
        AppendFieldParams(P, TEXT("depth"), TEXT("Floor depth below the rim. Exclusive with floor"));
        AppendFieldParams(P, TEXT("radius"), TEXT("Transition radius where the wall turns into the floor; the wall above it is vertical. Where the depth is less than the radius the arc meets the rim directly. Exclusive with radius_outline and bank"));
        P.Add(Param(TEXT("radius_by_depth"), T::PointList2, TEXT(""),
            TEXT("Transition radius from the floor depth under each point: [(depth, radius), ...], linear between rows and held beyond the first and last. Exclusive with radius, radius_outline and bank.")));
        P.Add(Param(TEXT("radius_outline"), T::NumberList, TEXT(""),
            TEXT("Transition radius per wall: one value per outline point, linear along each outline segment, taken from the segment nearest the point. Equal values along the points of a wall give it a constant radius. Exclusive with radius and bank.")));
        FPwModelOpSpec Carve = SdfOp(TEXT("carve"),
            TEXT("Removes a pocket below a rim outline: a pool, bowl, quarter pipe, ditch or channel. The wall profile is a function of the distance inside the outline: vertical extension, then a transition of `radius` into the floor, or a straight `bank`. Its optional block holds `flat` statements that lower the floor to flat terraces and `mound` statements that raise it (humps, hips, spines; the highest mound wins)."),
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
        AppendFieldParams(P, TEXT("base"), TEXT("Base height; omitted, the deck height. Not allowed inside carve, where the carve floor is the base"));
        {
            TArray<FPwModelParamSpec> F = {
                Param(TEXT("outline"), T::PointList2, TEXT(""), TEXT("The flat area [(x, y), ...]: at least 3 points, either winding."), true),
                Param(TEXT("radius"), T::Number, TEXT(""), TEXT("Transition radius: outside the outline the floor rises from the flat on a circular arc of this radius until it meets the carve floor."), true),
            };
            AppendFieldParams(F, TEXT("z"), TEXT("Height of the flat"));
            Ops.Add(SdfOp(TEXT("flat"),
                TEXT("Inside a carve block only: lowers the carve floor to a flat terrace at z inside its outline, rising out of it with a circular transition of `radius`; the carve floor is the lowest of its own floor and every flat. Mounds then raise the result."), MoveTemp(F)));
        }
        Ops.Add(SdfOp(TEXT("mound"),
            TEXT("A cosine-shouldered raise: bump, ridge or mesa. On its own it adds a solid mound on its base (a jump, a hump); inside a carve block it raises that carve's floor."), MoveTemp(P)));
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
        // flat only means something inside a carve block; anywhere else in the sdf it is refused.
        TFunction<void(const TArray<FPwOp>&)> FindStrayFlats = [&](const TArray<FPwOp>& Statements)
        {
            for (const FPwOp& Statement : Statements)
            {
                if (Statement.OpName == TEXT("flat"))
                {
                    Error(PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP, Statement.Line, Statement.Column,
                        TEXT("'flat' lowers a carve floor and belongs inside a carve block."));
                }
                else if (Statement.OpName != TEXT("carve"))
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
        { TEXT("carve"), { TEXT("rim") }, { true }, false },
        { TEXT("carve"), { TEXT("floor"), TEXT("depth") }, { true, true }, true },
        { TEXT("carve"), { TEXT("radius"), TEXT("radius_outline"), TEXT("radius_by_depth"), TEXT("bank") }, { true, false, false, false }, true },
        { TEXT("flat"), { TEXT("z") }, { true }, true },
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
        else if (Written == 0 && Group.bRequired)
        {
            ErrorAt(PwSourceDiagnosticCodes::PWSRC_MISSING_PARAM, nullptr,
                FString::Printf(TEXT("'%s' needs one of %s."), *Name, *List));
        }
    }

    for (const TCHAR* ListName : { TEXT("outline"), TEXT("path") })
    {
        const FPwValue* List = Op.Params.Find(ListName);
        const int32 Min = FCString::Strcmp(ListName, TEXT("path")) == 0 ? 2 : 3;
        if (List && List->Type == EPwValueType::TupleList && List->TupleList.Num() < Min)
        {
            ErrorAt(PwSourceDiagnosticCodes::PWSRC_BAD_VALUE, List,
                FString::Printf(TEXT("'%s' %s= needs at least %d points, got %d."), *Name, ListName, Min, List->TupleList.Num()));
        }
    }

    if (Name == TEXT("carve"))
    {
        for (const FPwOp& Child : Op.Children)
        {
            if (Child.OpName == TEXT("flat"))
            {
                continue;
            }
            if (Child.OpName != TEXT("mound"))
            {
                Error(PwSourceDiagnosticCodes::PWSRC_UNKNOWN_OP, Child.Line, Child.Column,
                    FString::Printf(TEXT("'%s' cannot appear inside carve; its block holds only flat statements, which lower the carve floor, and mound statements, which raise it."), *Child.OpName));
            }
            else if (CountSlot(Child, TEXT("base")) > 0)
            {
                ErrorAt(PwModelDiagnosticCodes::PWMODEL_FIELD_CONFLICT, FirstSpelling(Child, TEXT("base")),
                    TEXT("A mound inside carve stands on the carve floor; base= would give it a second base. Drop base=, or move the mound out of the carve block."));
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
            RangeList(Nodes, X0 + I * Voxel, Y0 + J * Voxel, Deck, Ctx.Seam, RowLo[I], RowHi[I]);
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
    const double Snap = 1.0e-3 * Voxel;
    ParallelFor(NX, [&](int32 I)
    {
        TArray<double> Acc;
        TArray<TArray<double>> Scratch;
        for (int32 J = 0; J < NY; ++J)
        {
            Acc.Init(Air, Ctx.Nz);
            double Deck = NoDeck;
            EvalList(Nodes, X0 + I * Voxel, Y0 + J * Voxel, Deck, Acc.GetData(), Ctx, Scratch, 0);
            float* Column = Field.GetData() + (int64(I) * NY + J) * Ctx.Nz;
            for (int32 K = 0; K < Ctx.Nz; ++K)
            {
                // Solid-positive. A sample within a thousandth of a voxel of the surface is put
                // on it (zero, see MarchTetrahedra): the crossings next to it would otherwise be
                // that close together and leave sliver triangles.
                const double V = -Acc[K];
                Column[K] = FMath::Abs(V) < Snap ? 0.f : float(V);
            }
        }
    });

    FDynamicMesh3 Mesh;
    MarchTetrahedra(Field, NX, NY, Ctx.Nz, FVector3d(X0, Y0, Ctx.ZLo), Voxel, Mesh);
    Field.Empty();
    if (Mesh.TriangleCount() == 0)
    {
        return FOpResult::Fail(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("sdf produced no surface in region (%g, %g)-(%g, %g): the solid is empty or fills it."),
            X0, Y0, RegionValue->Tuple[2], RegionValue->Tuple[3]));
    }
    const int32 Sampled = Mesh.TriangleCount();

    if (Reduce > 0.0)
    {
        // The region boundary is fixed so a neighbouring region's mesh meets this one exactly.
        FMeshConstraints Constraints;
        for (const int32 EdgeID : Mesh.BoundaryEdgeIndicesItr())
        {
            Constraints.SetOrUpdateEdgeConstraint(EdgeID, FEdgeConstraint::FullyConstrained());
            const FIndex2i EdgeV = Mesh.GetEdgeV(EdgeID);
            Constraints.SetOrUpdateVertexConstraint(EdgeV.A, FVertexConstraint::FullyConstrained());
            Constraints.SetOrUpdateVertexConstraint(EdgeV.B, FVertexConstraint::FullyConstrained());
        }
        // No collapse may move the surface more than a tenth of a voxel from the sampled mesh, so
        // reduce is an upper bound: flat ground thins out, curves and edges keep their density.
        const FDynamicMesh3 Sampled3(Mesh);
        FDynamicMeshAABBTree3 Spatial(&Sampled3, true);
        FMeshProjectionTarget Target(&Sampled3, &Spatial);
        FQEMSimplification Simplifier(&Mesh);
        Simplifier.SetExternalConstraints(MoveTemp(Constraints));
        Simplifier.SetProjectionTarget(&Target);
        Simplifier.GeometricErrorConstraint = FQEMSimplification::EGeometricErrorCriteria::PredictedPointToProjectionTarget;
        Simplifier.GeometricErrorTolerance = 0.1 * Voxel;
        Simplifier.bPreventTinyTriangles = true;
        Simplifier.SimplifyToTriangleCount(FMath::Max(1, FMath::RoundToInt(Sampled * (1.0 - Reduce))));
        Mesh.CompactInPlace();
    }

    Mesh.EnableAttributes();
    FMeshNormals::InitializeOverlayToPerVertexNormals(Mesh.Attributes()->PrimaryNormals(), false);
    if (!Local.Equals(FTransform::Identity))
    {
        MeshTransforms::ApplyTransform(Mesh, FTransformSRT3d(Local), true);
    }

    FOpResult Result = FOpResult::Ok();
    Result.TrianglesAfter = Mesh.TriangleCount();
    Result.VerticesAfter = Mesh.VertexCount();
    Result.bChanged = true;
    Out->EditMesh([&Mesh](FDynamicMesh3& Target) { Target = MoveTemp(Mesh); });
    return Result;
}
