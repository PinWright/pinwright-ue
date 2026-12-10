// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Model/PwModelShapeOps.h"

#include "Handlers/ErrorCodes.h"
#include "Handlers/Geometry/GeometryOps_Primitives.h"

#include "UDynamicMesh.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAABBTree3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "DynamicMesh/DynamicMeshOverlay.h"
#include "DynamicMesh/MeshNormals.h"
#include "CompGeom/PolygonTriangulation.h"

namespace PwModelShapeOps
{
using GeometryOps::FOpResult;
using UE::Geometry::FDynamicMesh3;
using UE::Geometry::FIndex3i;

FOpResult GenerateLoft(UDynamicMesh* Mesh, const TArray<TArray<FVector2D>>& Sections,
    const TArray<FTransform>& Frames, bool bClosedPath, bool bCap, const FTransform& Local)
{
    FOpResult Result;
    if (!GeometryOps::BeginOp(Mesh, Result)) return Result;

    const int32 N = Frames.Num();
    if (N < (bClosedPath ? 3 : 2))
    {
        return FOpResult::FailIn(Result, ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("loft path carries %d frame(s); it needs at least %d%s"), N, bClosedPath ? 3 : 2,
            bClosedPath ? TEXT(" to close a ring") : TEXT("")));
    }
    if (Sections.Num() != N)
    {
        return FOpResult::FailIn(Result, ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("loft sections carries %d section(s) but path carries %d frame(s); the loft takes exactly one section per frame"),
            Sections.Num(), N));
    }
    const int32 M = Sections[0].Num();
    for (int32 I = 0; I < N; ++I)
    {
        if (Sections[I].Num() < 3)
        {
            return FOpResult::FailIn(Result, ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
                TEXT("loft section %d has %d point(s); a cross-section needs at least 3"), I, Sections[I].Num()));
        }
        if (Sections[I].Num() != M)
        {
            return FOpResult::FailIn(Result, ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
                TEXT("loft section %d has %d points but section 0 has %d. Every section must carry the same number of points: the loft stitches them point for point and does not resample"),
                I, Sections[I].Num(), M));
        }
        FString Reason;
        if (!GeometryOps::PolygonIsSimple(Sections[I], Reason))
        {
            return FOpResult::FailIn(Result, ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
                TEXT("loft section %d is not a simple cross-section: %s"), I, *Reason));
        }
    }

    // Positions, and each station's ring centre (the reference "inside" for orientation).
    TArray<FVector> P;
    P.SetNumUninitialized(N * M);
    TArray<FVector> Centre;
    Centre.Init(FVector::ZeroVector, N);
    for (int32 I = 0; I < N; ++I)
    {
        for (int32 J = 0; J < M; ++J)
        {
            const FVector2D& S = Sections[I][J];
            P[I * M + J] = Local.TransformPosition(Frames[I].TransformPosition(FVector(0.0, S.X, S.Y)));
            Centre[I] += P[I * M + J] / M;
        }
    }

    // Outward means away from the ring centre. Summed over the whole side so a single odd quad
    // cannot decide it; a frame turned the other way or a clockwise section both just flip it.
    // UE's facing normal for (A, B, C) is (C - A) x (B - A), the negation of the right-hand rule
    // (FDynamicMesh3::GetTriNormal), so that is the cross product measured here.
    const int32 Rings = bClosedPath ? N : N - 1;
    double Facing = 0.0;
    for (int32 I = 0; I < Rings; ++I)
    {
        const int32 I1 = (I + 1) % N;
        for (int32 J = 0; J < M; ++J)
        {
            const FVector& A = P[I * M + J];
            const FVector& B = P[I * M + (J + 1) % M];
            const FVector& C = P[I1 * M + (J + 1) % M];
            Facing += FVector::DotProduct(FVector::CrossProduct(C - A, B - A), (A + B + C) / 3.0 - Centre[I]);
        }
    }
    const bool bFlip = Facing < 0.0;

    int32 Rejected = 0;
    Mesh->EditMesh([&](FDynamicMesh3& Edit)
    {
        if (!Edit.HasTriangleGroups())
        {
            Edit.EnableTriangleGroups();
        }
        if (!Edit.HasAttributes())
        {
            Edit.EnableAttributes();
        }
        UE::Geometry::FDynamicMeshUVOverlay* UVs = Edit.Attributes()->PrimaryUV();
        UE::Geometry::FDynamicMeshNormalOverlay* Normals = Edit.Attributes()->PrimaryNormals();

        TArray<int32> V;
        TArray<int32> SideNormal;
        V.SetNumUninitialized(N * M);
        SideNormal.SetNumUninitialized(N * M);
        for (int32 K = 0; K < N * M; ++K)
        {
            V[K] = Edit.AppendVertex(P[K]);
            // One normal element per vertex on the side: smooth across it, hard at the caps.
            SideNormal[K] = Normals->AppendElement(FVector3f::UnitZ());
        }

        // UVs in metres: u runs along the section, v along the ring centres. The lattice carries
        // one extra column (u seam) and, on a ring, one extra row (v seam), so neither wraps.
        const int32 Rows = bClosedPath ? N + 1 : N;
        TArray<int32> E;
        E.SetNumUninitialized(Rows * (M + 1));
        double VCoord = 0.0;
        for (int32 R = 0; R < Rows; ++R)
        {
            const int32 I = R % N;
            if (R > 0)
            {
                VCoord += FVector::Distance(Centre[I], Centre[(R - 1) % N]);
            }
            double U = 0.0;
            for (int32 J = 0; J <= M; ++J)
            {
                if (J > 0)
                {
                    U += FVector2D::Distance(Sections[I][J - 1], Sections[I][J % M]);
                }
                E[R * (M + 1) + J] = UVs->AppendElement(FVector2f(static_cast<float>(U / 100.0), static_cast<float>(VCoord / 100.0)));
            }
        }

        const auto AddTriangle = [&](FIndex3i Tri, FIndex3i Uv, FIndex3i Nrm, int32 Group)
        {
            if (bFlip)
            {
                Swap(Tri.B, Tri.C);
                Swap(Uv.B, Uv.C);
                Swap(Nrm.B, Nrm.C);
            }
            const int32 TriangleID = Edit.AppendTriangle(Tri, Group);
            if (TriangleID < 0)
            {
                ++Rejected;
                return;
            }
            UVs->SetTriangle(TriangleID, Uv);
            Normals->SetTriangle(TriangleID, Nrm);
        };

        const int32 SideGroup = Edit.AllocateTriangleGroup();
        for (int32 I = 0; I < Rings; ++I)
        {
            const int32 I1 = (I + 1) % N;
            for (int32 J = 0; J < M; ++J)
            {
                const int32 J1 = (J + 1) % M;
                const int32 A = I * M + J, B = I * M + J1, C = I1 * M + J1, D = I1 * M + J;
                const int32 EA = E[I * (M + 1) + J], EB = E[I * (M + 1) + J + 1];
                const int32 EC = E[(I + 1) * (M + 1) + J + 1], ED = E[(I + 1) * (M + 1) + J];
                AddTriangle(FIndex3i(V[A], V[B], V[C]), FIndex3i(EA, EB, EC),
                    FIndex3i(SideNormal[A], SideNormal[B], SideNormal[C]), SideGroup);
                AddTriangle(FIndex3i(V[A], V[C], V[D]), FIndex3i(EA, EC, ED),
                    FIndex3i(SideNormal[A], SideNormal[C], SideNormal[D]), SideGroup);
            }
        }

        if (!bClosedPath && bCap)
        {
            for (const int32 End : { 0, N - 1 })
            {
                const TArray<FVector2D>& Section = Sections[End];
                TArray<FVector2d> Points(Section);
                TArray<FIndex3i> Triangles;
                PolygonTriangulation::TriangulateSimplePolygon<double>(Points, Triangles);
                const bool bSectionCCW = GeometryOps::PolygonSignedArea(Section) > 0.0;

                TArray<int32> CapUV, CapNormal;
                for (const FVector2D& S : Section)
                {
                    CapUV.Add(UVs->AppendElement(FVector2f(static_cast<float>(S.X / 100.0), static_cast<float>(S.Y / 100.0))));
                    CapNormal.Add(Normals->AppendElement(FVector3f::UnitZ()));
                }

                // The side walks ring 0 in section order and the last ring against it, so the
                // start cap must run against section order and the end cap with it.
                const bool bWantSectionOrder = End != 0;
                const int32 Group = Edit.AllocateTriangleGroup();
                for (FIndex3i T : Triangles)
                {
                    const FVector2D& A = Section[T.A];
                    const FVector2D& B = Section[T.B];
                    const FVector2D& C = Section[T.C];
                    const bool bTriCCW = ((B.X - A.X) * (C.Y - A.Y) - (B.Y - A.Y) * (C.X - A.X)) > 0.0;
                    if ((bTriCCW == bSectionCCW) != bWantSectionOrder)
                    {
                        Swap(T.B, T.C);
                    }
                    const int32 Base = End * M;
                    AddTriangle(FIndex3i(V[Base + T.A], V[Base + T.B], V[Base + T.C]),
                        FIndex3i(CapUV[T.A], CapUV[T.B], CapUV[T.C]),
                        FIndex3i(CapNormal[T.A], CapNormal[T.B], CapNormal[T.C]), Group);
                }
            }
        }

        UE::Geometry::FMeshNormals::QuickRecomputeOverlayNormals(Edit);
    });

    if (Rejected > 0)
    {
        Result.Warnings.Add(FString::Printf(
            TEXT("loft: %d triangle(s) could not be added (non-manifold edge); the surface has holes there"), Rejected));
    }
    GeometryOps::FinishOp(Mesh, Result);
    return Result;
}

FOpResult GenerateHexahedron(UDynamicMesh* Mesh, TArray<FVector> Corners, const FTransform& Local)
{
    FOpResult Result;
    if (!GeometryOps::BeginOp(Mesh, Result)) return Result;

    if (Corners.Num() != 8)
    {
        return FOpResult::FailIn(Result, ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("hexahedron corners carries %d point(s); it takes exactly 8, the bottom ring then the top ring"),
            Corners.Num()));
    }

    // Signed corner volume (the trilinear map's Jacobian at the corner): positive at every corner
    // for a solid whose bottom ring runs counter-clockwise seen from the top ring.
    const auto CornerVolume = [&Corners](int32 Index)
    {
        const int32 Level = Index / 4;
        const int32 Ring = Index % 4;
        const FVector& Here = Corners[Index];
        const FVector Next = Corners[Level * 4 + (Ring + 1) % 4] - Here;
        const FVector Prev = Corners[Level * 4 + (Ring + 3) % 4] - Here;
        const FVector Other = Corners[(1 - Level) * 4 + Ring] - Here;
        const double Volume = FVector::DotProduct(FVector::CrossProduct(Next, Prev), Other);
        return Level == 0 ? Volume : -Volume;
    };

    const double Size = FBox(Corners).GetSize().Size();
    const double Tolerance = 1e-9 * Size * Size * Size;

    bool bAllNegative = true;
    for (int32 Index = 0; Index < 8; ++Index)
    {
        bAllNegative &= CornerVolume(Index) < -Tolerance;
    }
    if (bAllNegative)
    {
        // Clockwise rings: the same solid, walked the other way.
        Swap(Corners[1], Corners[3]);
        Swap(Corners[5], Corners[7]);
    }

    TArray<FString> Bad;
    for (int32 Index = 0; Index < 8; ++Index)
    {
        if (CornerVolume(Index) <= Tolerance)
        {
            Bad.Add(FString::FromInt(Index));
        }
    }
    if (Bad.Num() > 0)
    {
        return FOpResult::FailIn(Result, ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("hexahedron folds over or is flat at corner(s) %s: write the bottom ring (0-3) then the top ring (4-7) in the same order, each corner of the top ring over the matching bottom corner"),
            *FString::Join(Bad, TEXT(", "))));
    }

    const int32 FirstVertex = Mesh->GetMeshRef().MaxVertexID();
    GeometryOps::FBoxParams Box;
    Box.Size = FVector(1.0, 1.0, 1.0);
    const FOpResult BoxResult = GeometryOps::GenerateBox(Mesh, Box, FTransform::Identity);
    if (!BoxResult.bSuccess)
    {
        return FOpResult::FailIn(Result, *BoxResult.ErrorCode, BoxResult.ErrorMessage);
    }

    Mesh->EditMesh([&](FDynamicMesh3& Edit)
    {
        const auto Bilinear = [&Corners](int32 Base, double S, double T)
        {
            return Corners[Base] * ((1 - S) * (1 - T)) + Corners[Base + 1] * (S * (1 - T))
                + Corners[Base + 2] * (S * T) + Corners[Base + 3] * ((1 - S) * T);
        };
        for (const int32 VertexID : Edit.VertexIndicesItr())
        {
            if (VertexID < FirstVertex)
            {
                continue;
            }
            const FVector Unit = FVector(Edit.GetVertex(VertexID)) + FVector(0.5);
            const double S = FMath::Clamp(Unit.X, 0.0, 1.0);
            const double T = FMath::Clamp(Unit.Y, 0.0, 1.0);
            const double W = FMath::Clamp(Unit.Z, 0.0, 1.0);
            const FVector Moved = Bilinear(0, S, T) * (1 - W) + Bilinear(4, S, T) * W;
            Edit.SetVertex(VertexID, Local.TransformPosition(Moved));
        }
        if (Edit.HasAttributes() && Edit.Attributes()->PrimaryNormals())
        {
            UE::Geometry::FMeshNormals::QuickRecomputeOverlayNormals(Edit);
        }
    });

    GeometryOps::FinishOp(Mesh, Result, true);
    return Result;
}

namespace
{
bool PwShapeOps_InsideOutline(const TArray<FVector2d>& P, double X, double Y)
{
    bool bInside = false;
    for (int32 I = 0, J = P.Num() - 1; I < P.Num(); J = I++)
    {
        if ((P[J].Y > Y) != (P[I].Y > Y) && X < P[J].X + (Y - P[J].Y) * (P[I].X - P[J].X) / (P[I].Y - P[J].Y))
        {
            bInside = !bInside;
        }
    }
    return bInside;
}

// Splits every mesh edge that crosses an edge of the X-Y polygon (within that edge's span) at the
// crossing. Splitting an edge splits both its triangles, so the cut stays watertight, and the two
// cut edges of one triangle meet in a mesh edge along the outline. A crossing within a millionth
// of the mesh's size of a vertex is that vertex and splits nothing.
void PwShapeOps_CutAlongOutline(FDynamicMesh3& Mesh, const TArray<FVector2d>& Outline)
{
    const double Eps = 1.0e-6 * FMath::Max(Mesh.GetBounds().MaxDim(), 1.0);
    const int32 N = Outline.Num();

    // Every outline corner becomes a vertex of each triangle under it in plan (a split of the edge
    // it lies on, or a poke), so the cut turns its corners on mesh vertices.
    for (const FVector2d& Corner : Outline)
    {
        TArray<int32> Under;
        for (const int32 Tid : Mesh.TriangleIndicesItr())
        {
            FVector3d A, B, C;
            Mesh.GetTriVertices(Tid, A, B, C);
            if (Corner.X < FMath::Min3(A.X, B.X, C.X) - Eps || Corner.X > FMath::Max3(A.X, B.X, C.X) + Eps
                || Corner.Y < FMath::Min3(A.Y, B.Y, C.Y) - Eps || Corner.Y > FMath::Max3(A.Y, B.Y, C.Y) + Eps)
            {
                continue;
            }
            Under.Add(Tid);
        }
        for (const int32 Tid : Under)
        {
            if (!Mesh.IsTriangle(Tid))
            {
                continue;
            }
            FVector3d A, B, C;
            Mesh.GetTriVertices(Tid, A, B, C);
            const double Den = (B.Y - C.Y) * (A.X - C.X) + (C.X - B.X) * (A.Y - C.Y);
            const double Scale = FMath::Max(FMath::Max3(FVector3d::Dist(A, B), FVector3d::Dist(B, C), FVector3d::Dist(C, A)), Eps);
            if (FMath::Abs(Den) < Eps * Scale)
            {
                continue; // vertical in plan
            }
            const double L0 = ((B.Y - C.Y) * (Corner.X - C.X) + (C.X - B.X) * (Corner.Y - C.Y)) / Den;
            const double L1 = ((C.Y - A.Y) * (Corner.X - C.X) + (A.X - C.X) * (Corner.Y - C.Y)) / Den;
            const FVector3d Bary(L0, L1, 1.0 - L0 - L1);
            const double Tol = Eps / Scale;
            if (Bary.GetMin() < -Tol || Bary.GetMax() > 1.0 - Tol)
            {
                continue; // outside, or already a vertex
            }
            const UE::Geometry::FIndex3i Tri = Mesh.GetTriangle(Tid);
            int32 OnEdge = INDEX_NONE;
            for (int32 K = 0; K < 3; ++K)
            {
                OnEdge = Bary[K] <= Tol ? K : OnEdge;
            }
            if (OnEdge == INDEX_NONE)
            {
                UE::Geometry::FDynamicMesh3::FPokeTriangleInfo Info;
                Mesh.PokeTriangle(Tid, Bary, Info);
                continue;
            }
            // On the edge opposite vertex OnEdge: split it there.
            const int32 VA = Tri[(OnEdge + 1) % 3];
            const int32 VB = Tri[(OnEdge + 2) % 3];
            const int32 EdgeID = Mesh.FindEdge(VA, VB);
            const UE::Geometry::FIndex2i EV = Mesh.GetEdgeV(EdgeID);
            const double WA = Bary[(OnEdge + 1) % 3];
            const double WB = Bary[(OnEdge + 2) % 3];
            UE::Geometry::FDynamicMesh3::FEdgeSplitInfo Info;
            Mesh.SplitEdge(EdgeID, Info, EV.A == VA ? WB / (WA + WB) : WA / (WA + WB));
        }
    }

    for (int32 I = 0; I < N; ++I)
    {
        const FVector2d P0 = Outline[I];
        const FVector2d D = Outline[(I + 1) % N] - P0;
        const double Length = D.Length();
        if (Length <= Eps)
        {
            continue;
        }
        const FVector2d Normal(-D.Y / Length, D.X / Length);
        const FVector2d Lo(FMath::Min(P0.X, P0.X + D.X) - Eps, FMath::Min(P0.Y, P0.Y + D.Y) - Eps);
        const FVector2d Hi(FMath::Max(P0.X, P0.X + D.X) + Eps, FMath::Max(P0.Y, P0.Y + D.Y) + Eps);
        TArray<TPair<int32, double>> Splits;
        for (const int32 EdgeID : Mesh.EdgeIndicesItr())
        {
            const UE::Geometry::FIndex2i V = Mesh.GetEdgeV(EdgeID);
            const FVector3d A = Mesh.GetVertex(V.A);
            const FVector3d B = Mesh.GetVertex(V.B);
            if (FMath::Max(A.X, B.X) < Lo.X || FMath::Min(A.X, B.X) > Hi.X || FMath::Max(A.Y, B.Y) < Lo.Y || FMath::Min(A.Y, B.Y) > Hi.Y)
            {
                continue;
            }
            const double SA = (FVector2d(A.X, A.Y) - P0).Dot(Normal);
            const double SB = (FVector2d(B.X, B.Y) - P0).Dot(Normal);
            if (!((SA > Eps && SB < -Eps) || (SA < -Eps && SB > Eps)))
            {
                continue;
            }
            const double T = SA / (SA - SB);
            const FVector3d Q = A + T * (B - A);
            const double Along = (FVector2d(Q.X, Q.Y) - P0).Dot(D) / (Length * Length);
            if (Along >= -Eps / Length && Along <= 1.0 + Eps / Length)
            {
                Splits.Emplace(EdgeID, T);
            }
        }
        for (const TPair<int32, double>& Split : Splits)
        {
            UE::Geometry::FDynamicMesh3::FEdgeSplitInfo Info;
            Mesh.SplitEdge(Split.Key, Info, Split.Value);
        }
    }
}
}

TArray<int32> SelectRegion(const FDynamicMesh3& Mesh, const FRegion& Region)
{
    const FVector Direction = Region.Direction.GetSafeNormal();
    const double MinDot = FMath::Cos(FMath::DegreesToRadians(Region.AngleTolerance));
    TArray<int32> Selected;
    for (const int32 TriangleID : Mesh.TriangleIndicesItr())
    {
        if (Region.bHasDirection
            && FVector::DotProduct(FVector(Mesh.GetTriNormal(TriangleID)), Direction) < MinDot)
        {
            continue;
        }
        if (Region.bHasBox && !Region.Box.IsInsideOrOn(FVector(Mesh.GetTriCentroid(TriangleID))))
        {
            continue;
        }
        if (Region.Outline.Num() >= 3)
        {
            const FVector3d Centroid = Mesh.GetTriCentroid(TriangleID);
            if (!PwShapeOps_InsideOutline(Region.Outline, Centroid.X, Centroid.Y))
            {
                continue;
            }
        }
        Selected.Add(TriangleID);
    }
    return Selected;
}

namespace
{
FOpResult PwShapeOps_RefuseUnsetRegion(FOpResult& Result, const TCHAR* Op)
{
    return FOpResult::FailIn(Result, ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
        TEXT("%s needs a region: face_direction, filter_outline, or both filter_box_min and filter_box_max"), Op));
}

void PwShapeOps_WarnEmpty(FOpResult& Result, const TCHAR* Op)
{
    Result.Warnings.Add(FString::Printf(
        TEXT("%s: the region (face_direction / filter_outline / filter_box_min..filter_box_max) matched no triangle, so nothing changed"), Op));
}
}

FOpResult SetMaterialInRegion(UDynamicMesh* Mesh, const FRegion& Region, int32 MaterialID)
{
    FOpResult Result;
    if (!GeometryOps::BeginOp(Mesh, Result)) return Result;
    if (!Region.IsSet())
    {
        return PwShapeOps_RefuseUnsetRegion(Result, TEXT("set_material"));
    }

    int32 Moved = 0;
    Mesh->EditMesh([&](FDynamicMesh3& Edit)
    {
        if (Region.Outline.Num() >= 3)
        {
            PwShapeOps_CutAlongOutline(Edit, Region.Outline);
        }
        const TArray<int32> Selected = SelectRegion(Edit, Region);
        if (Selected.Num() == 0)
        {
            return;
        }
        if (!Edit.HasAttributes())
        {
            Edit.EnableAttributes();
        }
        if (!Edit.Attributes()->HasMaterialID())
        {
            Edit.Attributes()->EnableMaterialID();
        }
        UE::Geometry::FDynamicMeshMaterialAttribute* Materials = Edit.Attributes()->GetMaterialID();
        for (const int32 TriangleID : Selected)
        {
            Materials->SetValue(TriangleID, MaterialID);
        }
        Moved = Selected.Num();
    });

    if (Moved == 0)
    {
        PwShapeOps_WarnEmpty(Result, TEXT("set_material"));
    }
    GeometryOps::FinishOp(Mesh, Result, Moved > 0);
    return Result;
}

FOpResult DeleteFacesInRegion(UDynamicMesh* Mesh, const FRegion& Region)
{
    FOpResult Result;
    if (!GeometryOps::BeginOp(Mesh, Result)) return Result;
    if (!Region.IsSet())
    {
        return PwShapeOps_RefuseUnsetRegion(Result, TEXT("delete_faces"));
    }

    int32 Removed = 0;
    Mesh->EditMesh([&](FDynamicMesh3& Edit)
    {
        if (Region.Outline.Num() >= 3)
        {
            PwShapeOps_CutAlongOutline(Edit, Region.Outline);
        }
        for (const int32 TriangleID : SelectRegion(Edit, Region))
        {
            if (Edit.RemoveTriangle(TriangleID, /*bRemoveIsolatedVertices=*/true, /*bPreserveManifold=*/false)
                == UE::Geometry::EMeshResult::Ok)
            {
                ++Removed;
            }
        }
    });

    if (Removed == 0)
    {
        PwShapeOps_WarnEmpty(Result, TEXT("delete_faces"));
    }
    GeometryOps::FinishOp(Mesh, Result);
    return Result;
}

FOpResult VertexColorRamp(UDynamicMesh* Mesh, int32 Axis, double Start, double End,
    const FLinearColor& StartColor, const FLinearColor& EndColor, GeometryOps::EColorChannels Channels)
{
    FOpResult Result;
    if (!GeometryOps::BeginOp(Mesh, Result)) return Result;
    if (FMath::IsNearlyEqual(Start, End))
    {
        return FOpResult::FailIn(Result, ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("vertex_color_ramp start and end are both %g; a ramp needs a span"), Start));
    }
    if (Channels == GeometryOps::EColorChannels::None)
    {
        return FOpResult::FailIn(Result, ErrorCodes::ERR_INVALID_ARGUMENT,
            TEXT("vertex_color_ramp channels names no colour channel; pass any combination of r, g, b and a"));
    }

    const FVector4f From(StartColor.R, StartColor.G, StartColor.B, StartColor.A);
    const FVector4f To(EndColor.R, EndColor.G, EndColor.B, EndColor.A);
    Mesh->EditMesh([&](FDynamicMesh3& Edit)
    {
        if (!Edit.HasAttributes())
        {
            Edit.EnableAttributes();
        }
        if (!Edit.Attributes()->HasPrimaryColors())
        {
            Edit.Attributes()->EnablePrimaryColors();
        }
        UE::Geometry::FDynamicMeshColorOverlay* Colors = Edit.Attributes()->PrimaryColors();

        // Triangles with no colour yet get one white element per vertex, so the ramp reaches the
        // whole part; triangles already coloured keep their seams.
        TMap<int32, int32> Fresh;
        for (const int32 TriangleID : Edit.TriangleIndicesItr())
        {
            if (Colors->IsSetTriangle(TriangleID))
            {
                continue;
            }
            const FIndex3i Tri = Edit.GetTriangle(TriangleID);
            FIndex3i Elements;
            for (int32 K = 0; K < 3; ++K)
            {
                const int32* Found = Fresh.Find(Tri[K]);
                Elements[K] = Found ? *Found : Fresh.Add(Tri[K], Colors->AppendElement(FVector4f(1, 1, 1, 1)));
            }
            Colors->SetTriangle(TriangleID, Elements);
        }

        for (const int32 ElementID : Colors->ElementIndicesItr())
        {
            const double Coordinate = Edit.GetVertex(Colors->GetParentVertex(ElementID))[Axis];
            const float Alpha = static_cast<float>(FMath::Clamp((Coordinate - Start) / (End - Start), 0.0, 1.0));
            const FVector4f Ramp = From + (To - From) * Alpha;
            Colors->SetElement(ElementID, GeometryOps::ApplyColorChannels(Colors->GetElement(ElementID), Ramp, Channels));
        }
    });

    GeometryOps::FinishOp(Mesh, Result, true);
    return Result;
}

TArray<FVector> SampleSurface(const FDynamicMesh3& Mesh, int32 MaxSamples, TFunctionRef<bool(int32)> Include)
{
    TArray<int32> Triangles;
    double TotalArea = 0.0;
    for (const int32 TriangleID : Mesh.TriangleIndicesItr())
    {
        if (Include(TriangleID))
        {
            Triangles.Add(TriangleID);
            TotalArea += Mesh.GetTriArea(TriangleID);
        }
    }

    TArray<FVector> Points;
    if (Triangles.Num() == 0)
    {
        return Points;
    }
    for (const int32 TriangleID : Triangles)
    {
        FVector3d A, B, C;
        Mesh.GetTriVertices(TriangleID, A, B, C);
        // L x L sub-triangle centroids, L from the triangle's share of the budget; every
        // triangle gets at least its centroid so a small one is never skipped.
        const double Share = TotalArea > 0.0 ? MaxSamples * Mesh.GetTriArea(TriangleID) / TotalArea : 1.0;
        const int32 L = FMath::Clamp(FMath::CeilToInt(FMath::Sqrt(Share)), 1, 64);
        for (int32 I = 0; I < L; ++I)
        {
            for (int32 J = 0; I + J < L; ++J)
            {
                const double U = (I + 1.0 / 3.0) / L, W = (J + 1.0 / 3.0) / L;
                Points.Add(FVector(A + (B - A) * U + (C - A) * W));
                if (I + J < L - 1)
                {
                    const double U2 = (I + 2.0 / 3.0) / L, W2 = (J + 2.0 / 3.0) / L;
                    Points.Add(FVector(A + (B - A) * U2 + (C - A) * W2));
                }
            }
        }
    }
    return Points;
}

FDistanceStats MeasurePointsToMesh(const FDynamicMesh3& Mesh, TFunctionRef<bool(int32)> Include,
    const TArray<FVector>& Points, double Tolerance)
{
    FDistanceStats Stats;
    TArray<int32> Triangles;
    for (const int32 TriangleID : Mesh.TriangleIndicesItr())
    {
        if (Include(TriangleID))
        {
            Triangles.Add(TriangleID);
        }
    }
    if (Triangles.Num() == 0 || Points.Num() == 0)
    {
        return Stats;
    }

    UE::Geometry::FDynamicMeshAABBTree3 Tree(&Mesh, false);
    Tree.Build(Triangles);
    double Sum = 0.0;
    for (const FVector& Point : Points)
    {
        double DistanceSquared = 0.0;
        if (Tree.FindNearestTriangle(Point, DistanceSquared) < 0)
        {
            continue;
        }
        const double Distance = FMath::Sqrt(DistanceSquared);
        ++Stats.Samples;
        Sum += Distance;
        if (Distance > Tolerance)
        {
            ++Stats.Outside;
        }
        if (Distance > Stats.Max || Stats.Samples == 1)
        {
            Stats.Max = Distance;
            Stats.Worst = Point;
        }
    }
    Stats.Mean = Stats.Samples > 0 ? Sum / Stats.Samples : 0.0;
    return Stats;
}
}
