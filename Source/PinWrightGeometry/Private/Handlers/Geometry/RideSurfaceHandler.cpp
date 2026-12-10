// Copyright (c) 2026 Alexander Penkin. MIT License.

// RideSurfaceHandler.cpp - geometry.audit_ride_surface and geometry.compare_section: the RPC face
// of RideSurface.h, over a set of PLACED static-mesh actors read as one surface.
//
// Why a new verb rather than more checks on geometry.audit_static_meshes: that verb's subject is a
// saved asset in its own space, one row per asset. A seam is between two PLACED meshes, and a step
// exists only once both are transformed into the level, so the subject here is the placed set.
// Both verbs share the actor selection and the mesh read below.
#include "Handlers/HandlerRegistration.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ParamSpec.h"
#include "Handlers/ErrorCodes.h"
#include "Handlers/Geometry/GeometryUtils.h"
#include "Handlers/Geometry/RideSurface.h"
#include "Handlers/Image/ImageOps.h"
#include "Audit/AuditFramework.h"
#include "Utils/ActorUtils.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "UDynamicMesh.h"
#include "UObject/Package.h"
#if __has_include("DynamicMesh/Operations/MergeCoincidentMeshEdges.h")
#include "DynamicMesh/Operations/MergeCoincidentMeshEdges.h"
#else
#include "Operations/MergeCoincidentMeshEdges.h"
#endif
#if __has_include("GeometryScript/GeometryScriptTypes.h")
#include "GeometryScript/GeometryScriptTypes.h"
#else
#include "GeometryScriptTypes.h"
#endif
#include "GeometryScript/MeshAssetFunctions.h"

// Every helper is prefixed RideRpc_: this module builds with bUseUnity = true.
namespace
{
constexpr double RideRpc_DefaultMaxSlopeDeg = 89.5;
constexpr int32 RideRpc_MaxLines = 1000;
constexpr int32 RideRpc_MaxFindings = 2000;

struct FRideRpc_CheckInfo
{
    RideSurface::ECheck Check;
    const TCHAR* Id;
    const TCHAR* Code;
    PinWrightAudit::ESeverity Severity;
    bool bDefaultOn;
    const TCHAR* Summary;
};

const TArray<FRideRpc_CheckInfo>& RideRpc_Checks()
{
    static const TArray<FRideRpc_CheckInfo> Table = {
        {RideSurface::ECheck::Seam, TEXT("seam"), ErrorCodes::ERR_RIDE_SURFACE_SEAM, PinWrightAudit::ESeverity::Error, true,
            TEXT("Where one mesh's surface boundary meets another mesh: step along the normal, gap, normal kink.")},
        {RideSurface::ECheck::Crease, TEXT("crease"), ErrorCodes::ERR_RIDE_SURFACE_CREASE, PinWrightAudit::ESeverity::Error, true,
            TEXT("Isolated kinks inside one mesh: the bend across an edge leaves the range of the bends beside it by more than creaseDeg, away from rims, designed features and crease lines.")},
        {RideSurface::ECheck::CurvatureJump, TEXT("curvature_jump"), ErrorCodes::ERR_RIDE_SURFACE_CURVATURE_JUMP,
            PinWrightAudit::ESeverity::Warning, true,
            TEXT("Bumps, dips and kinks along vertical sections: the bend over a window leaves the range of the windows beside it by more than curvatureExcessDeg. A tangent change of radius never fires.")},
    };
    return Table;
}

const FRideRpc_CheckInfo& RideRpc_Info(RideSurface::ECheck Check)
{
    return PinWrightAudit::CheckInfo(RideRpc_Checks(), Check);
}

TSharedPtr<FJsonObject> RideRpc_Vector(const FVector& V)
{
    return PinWrightImage::MakeVectorObject(V);
}

double RideRpc_Round(double Value, double Unit = 0.001)
{
    return FMath::RoundToDouble(Value / Unit) * Unit;
}

// ---- actor selection ----

struct FRideRpc_Selection
{
    UWorld* World = nullptr;
    FString WorldMode;
    TArray<AActor*> Actors;
    TArray<FString> Unresolved;
    FString Description;
};

bool RideRpc_ParseBoundsPoint(FHandlerContext& Ctx, const TCHAR* Key, FVector& Out, bool& bPresent)
{
    const TArray<TSharedPtr<FJsonValue>>* Array = Ctx.GetArray(Key);
    bPresent = Array != nullptr;
    if (!Array)
    {
        return true;
    }
    FString Error;
    if (Array->Num() < 3 || !PinWrightImage::ParseWorldPoint(MakeShared<FJsonValueArray>(*Array), Out, Error))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
            FString::Printf(TEXT("'%s' is a world point [x, y, z] in cm."), Key));
        return false;
    }
    return true;
}

// Which wire keys a selection reads: the surface's, or the blockers'. No bounds for blockers.
struct FRideRpc_Keys
{
    const TCHAR* Actors;
    const TCHAR* Folder;
    const TCHAR* Tag;
    const TCHAR* BoundsMin;
    const TCHAR* BoundsMax;
};
const FRideRpc_Keys RideRpc_SurfaceKeys = {TEXT("actors"), TEXT("folder"), TEXT("tag"), TEXT("boundsMin"), TEXT("boundsMax")};
const FRideRpc_Keys RideRpc_BlockerKeys = {TEXT("blockerActors"), TEXT("blockerFolder"), TEXT("blockerTag"), nullptr, nullptr};

bool RideRpc_HasSelection(FHandlerContext& Ctx, const FRideRpc_Keys& Keys)
{
    return Ctx.GetArray(Keys.Actors) || !Ctx.GetString(Keys.Folder).TrimStartAndEnd().IsEmpty()
        || !Ctx.GetString(Keys.Tag).TrimStartAndEnd().IsEmpty();
}

// Resolves the selectors (AND of every one given). Sends the error and returns false on a
// malformed selection or none at all.
bool RideRpc_Select(FHandlerContext& Ctx, const FRideRpc_Keys& Keys, FRideRpc_Selection& Out)
{
    Out.World = McpActorUtils::ResolveQueryWorld(Ctx.GetString(TEXT("world"), TEXT("editor")), Out.WorldMode);
    if (!Out.World)
    {
        Ctx.SendError(ErrorCodes::ERR_WORLD_NOT_AVAILABLE,
            FString::Printf(TEXT("No '%s' world is available to measure."), *Out.WorldMode));
        return false;
    }

    TArray<FString> Names;
    if (const TArray<TSharedPtr<FJsonValue>>* Array = Ctx.GetArray(Keys.Actors))
    {
        for (const TSharedPtr<FJsonValue>& Value : *Array)
        {
            FString Name;
            if (!Value.IsValid() || !Value->TryGetString(Name) || Name.TrimStartAndEnd().IsEmpty())
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
                    FString::Printf(TEXT("'%s' entries are actor labels, names or paths."), Keys.Actors));
                return false;
            }
            Names.AddUnique(Name.TrimStartAndEnd());
        }
    }
    FString Folder = Ctx.GetString(Keys.Folder).TrimStartAndEnd();
    while (Folder.EndsWith(TEXT("/"))) { Folder.LeftChopInline(1); }
    const FString Tag = Ctx.GetString(Keys.Tag).TrimStartAndEnd();
    FVector Min, Max;
    bool bMin = false, bMax = false;
    if (Keys.BoundsMin && (!RideRpc_ParseBoundsPoint(Ctx, Keys.BoundsMin, Min, bMin)
        || !RideRpc_ParseBoundsPoint(Ctx, Keys.BoundsMax, Max, bMax)))
    {
        return false;
    }
    if (bMin != bMax)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("Give both boundsMin and boundsMax, or neither."));
        return false;
    }
    const FBox Bounds(Min.ComponentMin(Max), Min.ComponentMax(Max));
    if (Names.Num() == 0 && Folder.IsEmpty() && Tag.IsEmpty() && !bMin)
    {
        // No implicit whole level: a landscape, a sky sphere or a stray prop read as part of the
        // surface would fill the report with seams nobody built.
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
            FString::Printf(TEXT("Select the surface: give at least one of %s, %s, %s%s."), Keys.Actors, Keys.Folder,
                Keys.Tag, Keys.BoundsMin ? TEXT(" or boundsMin/boundsMax") : TEXT("")));
        return false;
    }

    auto Keep = [&](AActor* Actor)
    {
        if (!Folder.IsEmpty())
        {
            const FString ActorFolder = Actor->GetFolderPath().ToString();
            if (ActorFolder != Folder && !ActorFolder.StartsWith(Folder + TEXT("/")))
            {
                return false;
            }
        }
        if (!Tag.IsEmpty() && !Actor->Tags.Contains(FName(*Tag)))
        {
            return false;
        }
        return !bMin || Actor->GetComponentsBoundingBox(true).Intersect(Bounds);
    };

    if (Names.Num() > 0)
    {
        for (const FString& Name : Names)
        {
            if (Name.Contains(TEXT("*")) || Name.Contains(TEXT("?")))
            {
                // A wildcard over labels and internal names, e.g. MR_*; matching nothing is unresolved.
                bool bAny = false;
                McpActorUtils::ForEachActor(Out.World, [&](AActor* Actor)
                {
                    if (Actor->GetActorLabel().MatchesWildcard(Name, ESearchCase::IgnoreCase)
                        || Actor->GetName().MatchesWildcard(Name, ESearchCase::IgnoreCase))
                    {
                        bAny = true;
                        if (Keep(Actor)) { Out.Actors.AddUnique(Actor); }
                    }
                    return true;
                });
                if (!bAny) { Out.Unresolved.Add(Name); }
                continue;
            }
            AActor* Actor = McpActorUtils::FindActorByName(Out.World, Name);
            if (!Actor) { Out.Unresolved.Add(Name); }
            else if (Keep(Actor)) { Out.Actors.AddUnique(Actor); }
        }
    }
    else
    {
        McpActorUtils::ForEachActor(Out.World, [&](AActor* Actor)
        {
            if (Keep(Actor)) { Out.Actors.Add(Actor); }
            return true;
        });
    }
    Out.Actors.Sort([](const AActor& A, const AActor& B) { return A.GetActorLabel() < B.GetActorLabel(); });

    TArray<FString> Parts;
    if (Names.Num() > 0) { Parts.Add(FString::Printf(TEXT("%d named actor(s)"), Names.Num())); }
    if (!Folder.IsEmpty()) { Parts.Add(FString::Printf(TEXT("folder '%s'"), *Folder)); }
    if (!Tag.IsEmpty()) { Parts.Add(FString::Printf(TEXT("tag '%s'"), *Tag)); }
    if (bMin) { Parts.Add(FString::Printf(TEXT("bounds %s..%s"), *Bounds.Min.ToString(), *Bounds.Max.ToString())); }
    Out.Description = FString::Join(Parts, TEXT(" AND "));
    return true;
}

// ---- mesh read ----

struct FRideRpc_Unreadable
{
    FString Label;
    FString MeshPath;
    FString Code;
    FString Reason;
};

struct FRideRpc_Build
{
    int32 MeshComponents = 0;
    TArray<FString> ActorsWithoutMesh;
    TArray<FRideRpc_Unreadable> Unreadable;
};

// One piece per static mesh component (and per instance of an instanced one), in world space.
// Measures the mesh's LOD0 source triangles with build settings applied: what complex collision
// is cooked from. Simple collision primitives are not read.
void RideRpc_BuildSurface(const TArray<AActor*>& Actors, RideSurface::FSurface& Surface, FRideRpc_Build& Out)
{
    UDynamicMesh* Scratch = NewObject<UDynamicMesh>(GetTransientPackage());
    TMap<UStaticMesh*, TSharedPtr<UE::Geometry::FDynamicMesh3>> Cache;
    TMap<UStaticMesh*, FRideRpc_Unreadable> Failed;

    for (AActor* Actor : Actors)
    {
        TArray<UStaticMeshComponent*> Components;
        Actor->GetComponents<UStaticMeshComponent>(Components);
        Components.RemoveAll([](const UStaticMeshComponent* C) { return !C || !C->GetStaticMesh(); });
        if (Components.Num() == 0)
        {
            Out.ActorsWithoutMesh.Add(Actor->GetActorLabel());
            continue;
        }
        for (UStaticMeshComponent* Component : Components)
        {
            ++Out.MeshComponents;
            UStaticMesh* StaticMesh = Component->GetStaticMesh();
            const FString MeshPath = StaticMesh->GetPathName();
            const FString Label = Components.Num() > 1
                ? FString::Printf(TEXT("%s/%s"), *Actor->GetActorLabel(), *Component->GetName())
                : Actor->GetActorLabel();

            TSharedPtr<UE::Geometry::FDynamicMesh3>* Cached = Cache.Find(StaticMesh);
            if (!Cached && !Failed.Contains(StaticMesh))
            {
                FRideRpc_Unreadable Failure{Label, MeshPath, FString(), FString()};
                if (!GeometryUtils::IsMemoryPressureSafe())
                {
                    Failure.Code = ErrorCodes::ERR_MEMORY_PRESSURE;
                    Failure.Reason = FString::Printf(TEXT("Insufficient memory headroom (%.0f%% used) to read this mesh."),
                        GeometryUtils::GetMemoryUsagePercent());
                }
                else
                {
                    FGeometryScriptCopyMeshFromAssetOptions CopyOptions;
                    CopyOptions.bApplyBuildSettings = true;
                    CopyOptions.bUseBuildScale = true;
                    CopyOptions.bRequestTangents = false;
                    FGeometryScriptMeshReadLOD ReadLOD;
                    ReadLOD.LODType = EGeometryScriptLODType::MaxAvailable;
                    EGeometryScriptOutcomePins Outcome = EGeometryScriptOutcomePins::Failure;
                    UGeometryScriptLibrary_StaticMeshFunctions::CopyMeshFromStaticMesh(
                        StaticMesh, Scratch, CopyOptions, ReadLOD, Outcome, nullptr);
                    if (Outcome == EGeometryScriptOutcomePins::Success)
                    {
                        TSharedPtr<UE::Geometry::FDynamicMesh3> Local = MakeShared<UE::Geometry::FDynamicMesh3>();
                        Local->Copy(Scratch->GetMeshRef(), false, false, false, false);
                        // Weld vertices split at UV / normal seams so a crease across them is
                        // still an interior edge.
                        UE::Geometry::FMergeCoincidentMeshEdges Merge(Local.Get());
                        Merge.MergeVertexTolerance = 1e-3;
                        Merge.Apply();
                        Cached = &Cache.Add(StaticMesh, Local);
                    }
                    else
                    {
                        Failure.Code = ErrorCodes::ERR_RIDE_SURFACE_MESH_UNREADABLE;
                        Failure.Reason = TEXT("The static mesh's LOD0 would not copy into a measurable mesh.");
                    }
                }
                if (!Cached)
                {
                    Failed.Add(StaticMesh, Failure);
                }
            }
            if (!Cached)
            {
                FRideRpc_Unreadable Failure = Failed.FindChecked(StaticMesh);
                Failure.Label = Label;
                Out.Unreadable.Add(Failure);
                continue;
            }

            TArray<FTransform> Transforms;
            if (const UInstancedStaticMeshComponent* Instanced = Cast<UInstancedStaticMeshComponent>(Component))
            {
                for (int32 Index = 0; Index < Instanced->GetInstanceCount(); ++Index)
                {
                    FTransform Instance;
                    if (Instanced->GetInstanceTransform(Index, Instance, true)) { Transforms.Add(Instance); }
                }
            }
            else
            {
                Transforms.Add(Component->GetComponentTransform());
            }
            for (int32 Index = 0; Index < Transforms.Num(); ++Index)
            {
                UE::Geometry::FDynamicMesh3 World(**Cached);
                for (const int32 VertexID : World.VertexIndicesItr())
                {
                    World.SetVertex(VertexID, Transforms[Index].TransformPosition(World.GetVertex(VertexID)));
                }
                if (Transforms[Index].GetDeterminant() < 0.0)
                {
                    World.ReverseOrientation(false); // a mirroring transform flips facing
                }
                Surface.AddPiece(World, Transforms.Num() > 1 ? FString::Printf(TEXT("%s#%d"), *Label, Index) : Label,
                    MeshPath);
            }
        }
    }
}

TSharedPtr<FJsonObject> RideRpc_SelectionJson(const FRideRpc_Selection& Selection, const FRideRpc_Build& Build,
    const RideSurface::FSurface& Surface)
{
    TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
    Obj->SetStringField(TEXT("scope"), Selection.Description);
    Obj->SetStringField(TEXT("world"), Selection.World->GetPathName());
    Obj->SetStringField(TEXT("worldMode"), Selection.WorldMode);
    Obj->SetNumberField(TEXT("actorsMatched"), Selection.Actors.Num());
    Obj->SetNumberField(TEXT("meshComponents"), Build.MeshComponents);
    Obj->SetNumberField(TEXT("pieces"), Surface.Pieces.Num());
    Obj->SetNumberField(TEXT("triangles"), Surface.Mesh.TriangleCount());
    Obj->SetNumberField(TEXT("drivableTriangles"), Surface.DrivableTriangles);
    int32 Duplicated = 0;
    for (const RideSurface::FPiece& Piece : Surface.Pieces) { Duplicated += Piece.DuplicatedTriangles; }
    Obj->SetNumberField(TEXT("nonManifoldTriangles"), Duplicated);
    TArray<TSharedPtr<FJsonValue>> Rows;
    for (const FString& Label : Build.ActorsWithoutMesh) { Rows.Add(MakeShared<FJsonValueString>(Label)); }
    Obj->SetArrayField(TEXT("actorsWithoutMesh"), Rows);
    Rows.Reset();
    for (const FString& Name : Selection.Unresolved) { Rows.Add(MakeShared<FJsonValueString>(Name)); }
    Obj->SetArrayField(TEXT("unresolvedActors"), Rows);
    if (Surface.DrivableBounds.IsValid)
    {
        Obj->SetObjectField(TEXT("drivableBoundsMin"), RideRpc_Vector(Surface.DrivableBounds.Min));
        Obj->SetObjectField(TEXT("drivableBoundsMax"), RideRpc_Vector(Surface.DrivableBounds.Max));
    }
    return Obj;
}

// Reads the selection, builds the surface, and refuses one with nothing to measure. Sends the
// error and returns false.
bool RideRpc_Prepare(FHandlerContext& Ctx, FRideRpc_Selection& Selection, RideSurface::FSurface& Surface,
    FRideRpc_Build& Build, double& OutMaxSlopeDeg)
{
    OutMaxSlopeDeg = Ctx.GetNumber(TEXT("maxSlopeDeg"), RideRpc_DefaultMaxSlopeDeg);
    if (!FMath::IsFinite(OutMaxSlopeDeg) || OutMaxSlopeDeg <= 0.0 || OutMaxSlopeDeg > 180.0)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("maxSlopeDeg is an angle in (0, 180]."));
        return false;
    }
    if (!RideRpc_Select(Ctx, RideRpc_SurfaceKeys, Selection))
    {
        return false;
    }
    if (Selection.Actors.Num() == 0 && Selection.Unresolved.Num() == 0)
    {
        Ctx.SendError(ErrorCodes::ERR_NO_ACTORS_MATCHED,
            FString::Printf(TEXT("No actor in %s matched %s. Nothing was measured."),
                *Selection.World->GetName(), *Selection.Description));
        return false;
    }
    RideRpc_BuildSurface(Selection.Actors, Surface, Build);
    Surface.Finalize(OutMaxSlopeDeg);
    if (Surface.DrivableTriangles == 0 && Build.Unreadable.Num() == 0 && Selection.Unresolved.Num() == 0)
    {
        Ctx.SendError(ErrorCodes::ERR_RIDE_SURFACE_EMPTY,
            FString::Printf(TEXT("The %d matched actor(s) carry %d static mesh triangle(s), none facing within ")
                TEXT("maxSlopeDeg=%.1f of +Z, so there is no surface to measure (actors without a static mesh: %d)."),
                Selection.Actors.Num(), Surface.Mesh.TriangleCount(), OutMaxSlopeDeg, Build.ActorsWithoutMesh.Num()));
        return false;
    }
    return true;
}

// Plan polylines: an array of polylines, each an array of points [x, y] or [x, y, z].
bool RideRpc_ParsePolylines(FHandlerContext& Ctx, const TCHAR* Key, TArray<RideSurface::FPolyline>& Out)
{
    const TArray<TSharedPtr<FJsonValue>>* Lines = Ctx.GetArray(Key);
    if (!Lines)
    {
        return true;
    }
    for (int32 LineIndex = 0; LineIndex < Lines->Num(); ++LineIndex)
    {
        const TArray<TSharedPtr<FJsonValue>>* Points = nullptr;
        double RadiusCm = -1.0;
        const TSharedPtr<FJsonObject>* Entry = nullptr;
        if ((*Lines)[LineIndex].IsValid() && (*Lines)[LineIndex]->TryGetObject(Entry) && Entry && Entry->IsValid())
        {
            // {points: [...], radiusCm?}: a polyline with its own radius.
            FString Error;
            if (!PinWrightImage::RejectUnknownKeys(*Entry, {TEXT("points"), TEXT("radiusCm")},
                    FString::Printf(TEXT("%s[%d]"), Key, LineIndex), Error)
                || !(*Entry)->TryGetArrayField(TEXT("points"), Points)
                || ((*Entry)->HasField(TEXT("radiusCm"))
                    && (!(*Entry)->TryGetNumberField(TEXT("radiusCm"), RadiusCm) || RadiusCm < 0.0)))
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
                    TEXT("%s[%d] is {points: [[x, y], ...], radiusCm?: >= 0}. %s"), Key, LineIndex, *Error));
                return false;
            }
        }
        else if (!(*Lines)[LineIndex].IsValid() || !(*Lines)[LineIndex]->TryGetArray(Points))
        {
            Points = nullptr;
        }
        if (!Points || Points->Num() == 0)
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
                FString::Printf(TEXT("%s[%d] is a polyline: an array of points [x, y] or [x, y, z]."), Key, LineIndex));
            return false;
        }
        RideSurface::FPolyline& Line = Out.AddDefaulted_GetRef();
        Line.bHasZ = true;
        Line.RadiusCm = RadiusCm;
        for (int32 PointIndex = 0; PointIndex < Points->Num(); ++PointIndex)
        {
            const TSharedPtr<FJsonValue>& Value = (*Points)[PointIndex];
            FVector Point;
            FString Error;
            const TArray<TSharedPtr<FJsonValue>>* Coordinates = nullptr;
            if (!PinWrightImage::ParseWorldPoint(Value, Point, Error))
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
                    FString::Printf(TEXT("%s[%d][%d]: %s."), Key, LineIndex, PointIndex, *Error));
                return false;
            }
            const TSharedPtr<FJsonObject>* Object = nullptr;
            const bool bHasZ = (Value->TryGetArray(Coordinates) && Coordinates && Coordinates->Num() >= 3)
                || (Value->TryGetObject(Object) && Object && (*Object)->HasField(TEXT("z")));
            Line.bHasZ &= bHasZ;
            Line.Points.Add(Point);
        }
    }
    return true;
}

TArray<FVector2d> RideRpc_Plan(const RideSurface::FPolyline& Line)
{
    TArray<FVector2d> Plan;
    for (const FVector3d& P : Line.Points) { Plan.Add(FVector2d(P.X, P.Y)); }
    return Plan;
}

bool RideRpc_ReadPositive(FHandlerContext& Ctx, const TCHAR* Key, double Default, double& Out)
{
    Out = Ctx.GetNumber(Key, Default);
    if (!FMath::IsFinite(Out) || Out <= 0.0)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(TEXT("'%s' must be a positive number."), Key));
        return false;
    }
    return true;
}

// Resolves an output .png path (absolute, or relative to the project). Empty when not asked for.
FString RideRpc_OutputPath(FHandlerContext& Ctx, const TCHAR* Key)
{
    const FString Requested = Ctx.GetString(Key).TrimStartAndEnd();
    if (Requested.IsEmpty())
    {
        return FString();
    }
    FString Path = PinWrightImage::ResolveInputPath(Requested);
    if (!Path.EndsWith(TEXT(".png"), ESearchCase::IgnoreCase))
    {
        Path += TEXT(".png");
    }
    return Path;
}

FString RideRpc_PieceLabel(const RideSurface::FSurface& Surface, int32 Piece)
{
    return Surface.Pieces.IsValidIndex(Piece) ? Surface.Pieces[Piece].Label : FString();
}

TSharedPtr<FJsonObject> RideRpc_PieceJson(const RideSurface::FSurface& Surface, int32 Piece)
{
    TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
    if (Surface.Pieces.IsValidIndex(Piece))
    {
        Obj->SetStringField(TEXT("label"), Surface.Pieces[Piece].Label);
        Obj->SetStringField(TEXT("mesh"), Surface.Pieces[Piece].MeshPath);
    }
    return Obj;
}
}

// ================= geometry.audit_ride_surface =================

REGISTER_RPC_HANDLER("geometry.audit_ride_surface", "geometry",
    "Audit a set of PLACED static-mesh actors as ONE drivable surface (a track, a ramp, a tiled "
    "park) for what a vehicle feels: seams between meshes (height step, gap and normal kink where "
    "one mesh's surface boundary meets another, in cm with witness points on both meshes), creases "
    "inside a mesh (isolated kinks; rolled edges, fillets, bank toes and other designed features and "
    "crease lines are counted, not reported), and curvature anomalies along vertical sections "
    "(change of mean curvature across a point, in 1/m, with the radii either side). Drivable means "
    "the triangle faces within maxSlopeDeg of +Z. Findings are ranked by measured value over "
    "threshold, capped, and optionally drawn on a top-down heat map PNG. Read-only; synchronous. "
    "The measured triangles are each mesh's LOD0 source with build settings applied (what complex "
    "collision is cooked from), transformed by the placed component; simple collision primitives "
    "are not read. A mesh that would not read is an unrunnable row and fails pass.",
    RPC_PARAMS(
        RPC_PARAM_OPT("actors", "array", "Actor labels, internal names or paths; * and ? wildcards match labels and names. A name that resolves to nothing is an unrunnable row (ACTOR_NOT_FOUND)."),
        RPC_PARAM_OPT("folder", "string", "World Outliner folder; actors in it and its sub-folders match, e.g. Track/Tiles."),
        RPC_PARAM_OPT("tag", "string", "Actor tag (exact) the actors must carry."),
        RPC_PARAM_OPT("boundsMin", "array", "World box [x, y, z] cm, with boundsMax: actors whose bounds touch it match."),
        RPC_PARAM_OPT("boundsMax", "array", "World box [x, y, z] cm, with boundsMin."),
        RPC_PARAM_DEF("world", "string", "'editor', 'pie' or 'auto'.", "editor"),
        RPC_PARAM_OPT("checks", "array", "Check ids: seam, crease, curvature_jump. Omit for all three. An unknown id is an error."),
        RPC_PARAM_OPT("excludeChecks", "array", "Check ids to subtract from the resolved set."),
        RPC_PARAM_DEF("maxSlopeDeg", "number", "A triangle is drivable when its facing normal is within this angle of +Z. 89.5 keeps vertical side walls out; raise to 90+ to include a vertical extension.", "89.5"),
        RPC_PARAM_DEF("featureTurnDeg", "number", "A net turn of the surface of at least this across a kink stencil (or one stencil span turning twice this) is a designed feature - a rolled edge, fillet, bank toe or coping - and never a crease or curvature finding. Also the dihedral above which a drivable triangle meeting a non-drivable one is a rim where another mesh can join.", "20"),
        RPC_PARAM_DEF("creaseDeg", "number", "An isolated kink is flagged when the bend across an edge (normals kinkSpanCm either side) lies outside the range of the bends over the spans beside it by more than this many degrees. Also the seam normal-kink threshold. A facet of a tessellated curve bends like its neighbours and stays clean.", "12"),
        RPC_PARAM_DEF("crispEdges", "string", "'designed' treats every crisp edge (a turn of featureTurnDeg or more at one edge, on a seam or inside a mesh) as designed. 'report' makes each one a finding unless an excludePolylines line covers it: pass every designed crisp line from your layout (outlines, rims, bank toes and tops, hips, lips) and the crisp edges nobody designed remain. Rolled edges, whose turn is spread over several facets, stay designed in both modes.", "designed"),
        RPC_PARAM_DEF("kinkSpanCm", "number", "Stencil step h of the crease check (normals at +-h and +-3h). Kinks within 2h of a rim, or with crease edges of total length 2.5h between 2h and 4.5h away (a crease line), are counted, not reported.", "8"),
        RPC_PARAM_DEF("maxStepCm", "number", "Seam step along the surface normal above this is flagged. Pick it from your wheel size; the default suits small-scale vehicles.", "0.5"),
        RPC_PARAM_DEF("maxGapCm", "number", "Seam gap (in the surface plane, across the seam) above this is flagged.", "1"),
        RPC_PARAM_DEF("seamSearchRadiusCm", "number", "How far from a mesh boundary another mesh is looked for. Boundaries with nothing within it are free edges, not seams.", "10"),
        RPC_PARAM_DEF("seamSampleSpacingCm", "number", "Spacing of the samples taken along every mesh boundary.", "5"),
        RPC_PARAM_DEF("curvatureExcessDeg", "number", "A section point is flagged when the bend over the window centred on it lies outside the range of the bends over the windows either side by more than this many degrees (a bump, dip or kink). A tangent join of a flat into an arc stays clean.", "12"),
        RPC_PARAM_DEF("curvatureStepCm", "number", "Arc-length resampling step of the sections.", "2"),
        RPC_PARAM_DEF("curvatureWindowCm", "number", "Arc length of each of the three section windows.", "20"),
        RPC_PARAM_DEF("clusterRadiusCm", "number", "Flagged crease or curvature points within this distance of a finding join it (the finding reports how many).", "100"),
        RPC_PARAM_OPT("curvatureLines", "array", "Plan polylines to section, each [[x, y], ...] in world cm. Omit for a grid along X and Y over the surface's bounds."),
        RPC_PARAM_DEF("curvatureGridSpacingCm", "number", "Spacing of the default section grid.", "100"),
        RPC_PARAM_OPT("excludePolylines", "array", "Intended edges to leave out (copings, rims, ridges, bank toes): each a polyline of [x, y] (plan distance) or [x, y, z] (3D distance) points, or {points, radiusCm} with its own radius. A measurement within the radius of one is counted as excluded, not flagged."),
        RPC_PARAM_OPT("rideArea", "array", "Plan polygons of the RIDE zones only, each [[x, y], ...] (>= 3 points, world cm). Measurements outside every polygon are counted (outsideRideArea), not reported. Leave out terrain, berms, trails and site areas, or their features come back as findings."),
        RPC_PARAM_OPT("blockerActors", "array", "Solid features that cover or shut off concrete (walls, coping, boxes, rails), by label, name or path; * and ? wildcards match labels and names (e.g. MR_*). Their meshes are traced: a measurement under one, or within blockerClearanceCm of one, is counted (blocked), not reported."),
        RPC_PARAM_OPT("blockerFolder", "string", "Blockers by World Outliner folder (sub-folders included); combines with blockerActors / blockerTag like the surface selection."),
        RPC_PARAM_OPT("blockerTag", "string", "Blockers by actor tag (exact)."),
        RPC_PARAM_DEF("blockerClearanceCm", "number", "Distance from a blocker's triangles inside which a measurement is blocked.", "5"),
        RPC_PARAM_DEF("excludeRadiusCm", "number", "Distance from an exclude polyline inside which measurements are excluded.", "5"),
        RPC_PARAM_DEF("maxFindings", "integer", "Cap on finding rows (1-2000), highest score first. Tallies stay exact; a clipped list reports findingsTruncated and cannot pass.", "200"),
        RPC_PARAM_DEF("failOn", "string", "Severity that makes pass false: error | any | none. Seams and creases are errors, curvature jumps warnings.", "error"),
        RPC_PARAM_OPT("heatmapPath", "filepath", "Write a top-down PNG (hillshade of the drivable surface, findings as markers numbered by rank; right = +X, down = +Y). Absolute or project-relative."),
        RPC_PARAM_DEF("heatmapWidth", "integer", "Heat map width in pixels (64-4096).", "800")
    ))
{
    const TArray<FRideRpc_CheckInfo>& Table = RideRpc_Checks();
    uint32 Selected = PinWrightAudit::DefaultCheckMask(Table);
    const TArray<TSharedPtr<FJsonValue>>* Requested = Ctx.GetArray(TEXT("checks"));
    if (Requested && Requested->Num() > 0)
    {
        Selected = 0;
        for (const TSharedPtr<FJsonValue>& Value : *Requested)
        {
            FString Id;
            RideSurface::ECheck Check;
            if (!Value.IsValid() || !Value->TryGetString(Id) || !PinWrightAudit::ParseCheckId(Table, Id, Check))
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(TEXT("Unknown check id '%s'. Valid ids: %s."),
                    *Id.Left(100), *PinWrightAudit::ValidCheckIdList(Table)));
                return true;
            }
            Selected |= PinWrightAudit::CheckBit(Check);
        }
    }
    if (const TArray<TSharedPtr<FJsonValue>>* Excluded = Ctx.GetArray(TEXT("excludeChecks")))
    {
        for (const TSharedPtr<FJsonValue>& Value : *Excluded)
        {
            FString Id;
            RideSurface::ECheck Check;
            if (!Value.IsValid() || !Value->TryGetString(Id) || !PinWrightAudit::ParseCheckId(Table, Id, Check))
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(TEXT("Unknown check id '%s' in excludeChecks. Valid ids: %s."),
                    *Id.Left(100), *PinWrightAudit::ValidCheckIdList(Table)));
                return true;
            }
            Selected &= ~PinWrightAudit::CheckBit(Check);
        }
    }
    if (Selected == 0)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
            TEXT("Every check was excluded; a run that measures nothing must not be able to report pass."));
        return true;
    }

    const FString FailOnToken = Ctx.GetString(TEXT("failOn"), TEXT("error"));
    PinWrightAudit::EFailOn FailOn;
    if (!PinWrightAudit::ParseFailOn(FailOnToken, FailOn))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
            FString::Printf(TEXT("Unknown failOn '%s'. Valid: error, any, none."), *FailOnToken.Left(100)));
        return true;
    }

    RideSurface::FAuditOptions Options;
    Options.Checks = Selected;
    const FString CrispEdges = Ctx.GetString(TEXT("crispEdges"), TEXT("designed")).ToLower();
    if (CrispEdges != TEXT("designed") && CrispEdges != TEXT("report"))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
            FString::Printf(TEXT("Unknown crispEdges '%s'. Valid: designed, report."), *CrispEdges.Left(40)));
        return true;
    }
    Options.bReportCrispEdges = CrispEdges == TEXT("report");
    double GridSpacing = 100.0;
    if (!RideRpc_ReadPositive(Ctx, TEXT("featureTurnDeg"), 20.0, Options.FeatureTurnDeg)
        || !RideRpc_ReadPositive(Ctx, TEXT("creaseDeg"), 12.0, Options.CreaseDeg)
        || !RideRpc_ReadPositive(Ctx, TEXT("kinkSpanCm"), 8.0, Options.KinkSpanCm)
        || !RideRpc_ReadPositive(Ctx, TEXT("maxStepCm"), 0.5, Options.MaxStepCm)
        || !RideRpc_ReadPositive(Ctx, TEXT("maxGapCm"), 1.0, Options.MaxGapCm)
        || !RideRpc_ReadPositive(Ctx, TEXT("seamSearchRadiusCm"), 10.0, Options.SeamSearchRadiusCm)
        || !RideRpc_ReadPositive(Ctx, TEXT("seamSampleSpacingCm"), 5.0, Options.SeamSampleSpacingCm)
        || !RideRpc_ReadPositive(Ctx, TEXT("curvatureExcessDeg"), 12.0, Options.CurvatureExcessDeg)
        || !RideRpc_ReadPositive(Ctx, TEXT("curvatureStepCm"), 2.0, Options.CurvatureStepCm)
        || !RideRpc_ReadPositive(Ctx, TEXT("curvatureWindowCm"), 20.0, Options.CurvatureWindowCm)
        || !RideRpc_ReadPositive(Ctx, TEXT("clusterRadiusCm"), 100.0, Options.ClusterRadiusCm)
        || !RideRpc_ReadPositive(Ctx, TEXT("curvatureGridSpacingCm"), 100.0, GridSpacing)
        || !RideRpc_ReadPositive(Ctx, TEXT("excludeRadiusCm"), 5.0, Options.ExcludeRadiusCm))
    {
        return true;
    }
    if (!RideRpc_ParsePolylines(Ctx, TEXT("excludePolylines"), Options.Exclude))
    {
        return true;
    }
    TArray<RideSurface::FPolyline> Area;
    if (!RideRpc_ParsePolylines(Ctx, TEXT("rideArea"), Area))
    {
        return true;
    }
    for (const RideSurface::FPolyline& Polygon : Area)
    {
        if (Polygon.Points.Num() < 3)
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("Each rideArea polygon needs at least three points."));
            return true;
        }
        Options.RideArea.Add(RideRpc_Plan(Polygon));
    }
    if (!RideRpc_ReadPositive(Ctx, TEXT("blockerClearanceCm"), 5.0, Options.BlockerClearanceCm))
    {
        return true;
    }
    TArray<RideSurface::FPolyline> Lines;
    if (!RideRpc_ParsePolylines(Ctx, TEXT("curvatureLines"), Lines))
    {
        return true;
    }
    for (const RideSurface::FPolyline& Line : Lines)
    {
        if (Line.Points.Num() < 2)
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("Each curvatureLines entry needs at least two points."));
            return true;
        }
        Options.CurvatureLines.Add(RideRpc_Plan(Line));
    }
    const int32 MaxFindings = FMath::Clamp(Ctx.GetInt(TEXT("maxFindings"), 200), 1, RideRpc_MaxFindings);
    const FString HeatmapPath = RideRpc_OutputPath(Ctx, TEXT("heatmapPath"));
    const int32 HeatmapWidth = FMath::Clamp(Ctx.GetInt(TEXT("heatmapWidth"), 800), 64, 4096);

    FRideRpc_Selection Selection;
    RideSurface::FSurface Surface;
    FRideRpc_Build Build;
    double MaxSlopeDeg = RideRpc_DefaultMaxSlopeDeg;
    if (!RideRpc_Prepare(Ctx, Selection, Surface, Build, MaxSlopeDeg))
    {
        return true;
    }
    // Blockers: traced, never audited. An actor in both selections stays surface.
    RideSurface::FSurface Blockers;
    FRideRpc_Selection BlockerSelection;
    FRideRpc_Build BlockerBuild;
    if (RideRpc_HasSelection(Ctx, RideRpc_BlockerKeys))
    {
        if (!RideRpc_Select(Ctx, RideRpc_BlockerKeys, BlockerSelection))
        {
            return true;
        }
        BlockerSelection.Actors.RemoveAll([&Selection](AActor* Actor) { return Selection.Actors.Contains(Actor); });
        RideRpc_BuildSurface(BlockerSelection.Actors, Blockers, BlockerBuild);
        Blockers.Finalize(180.0);
        Options.Blockers = &Blockers;
        // A blocker that was not read is a part of the audit that did not happen.
        Build.Unreadable.Append(BlockerBuild.Unreadable);
        Selection.Unresolved.Append(BlockerSelection.Unresolved);
    }
    const bool bGrid = Options.CurvatureLines.Num() == 0;
    if (bGrid && PinWrightAudit::HasCheck(Selected, RideSurface::ECheck::CurvatureJump))
    {
        Options.CurvatureLines = RideSurface::GridLines(Surface.DrivableBounds, GridSpacing);
    }
    if (Options.CurvatureLines.Num() > RideRpc_MaxLines)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(
            TEXT("%d section lines exceed the %d a call measures; raise curvatureGridSpacingCm or pass fewer curvatureLines."),
            Options.CurvatureLines.Num(), RideRpc_MaxLines));
        return true;
    }

    RideSurface::FAuditResult Audit;
    RideSurface::RunAudit(Surface, Options, Audit);

    TArray<RideSurface::FFinding> Ranked = Audit.Findings;
    Ranked.StableSort([](const RideSurface::FFinding& A, const RideSurface::FFinding& B) { return A.Score > B.Score; });
    const int32 Dropped = FMath::Max(0, Ranked.Num() - MaxFindings);
    Ranked.SetNum(FMath::Min(Ranked.Num(), MaxFindings));

    PinWrightAudit::FVerdict Verdict;
    for (const RideSurface::FFinding& Finding : Audit.Findings)
    {
        ++(RideRpc_Info(Finding.Check).Severity == PinWrightAudit::ESeverity::Error ? Verdict.ErrorCount : Verdict.WarningCount);
    }
    Verdict.UnrunnableCount = Build.Unreadable.Num() + Selection.Unresolved.Num();
    Verdict.bTruncated = Dropped > 0;

    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
    Result->SetBoolField(TEXT("pass"), Verdict.DerivePass(FailOn));
    Result->SetStringField(TEXT("failOn"), PinWrightAudit::FailOnToWire(FailOn));
    Result->SetStringField(TEXT("passRule"), PinWrightAudit::PassRuleText(/*bIncludeTruncation=*/true,
        TEXT("A mesh that would not read, or a named actor that resolved to nothing, is unrunnable; a clipped finding list is truncated.")));
    Result->SetStringField(TEXT("units"), TEXT("cm"));
    Result->SetObjectField(TEXT("selection"), RideRpc_SelectionJson(Selection, Build, Surface));

    TSharedPtr<FJsonObject> Settings = MakeShared<FJsonObject>();
    Settings->SetNumberField(TEXT("maxSlopeDeg"), MaxSlopeDeg);
    Settings->SetNumberField(TEXT("featureTurnDeg"), Options.FeatureTurnDeg);
    Settings->SetStringField(TEXT("crispEdges"), Options.bReportCrispEdges ? TEXT("report") : TEXT("designed"));
    Settings->SetNumberField(TEXT("creaseDeg"), Options.CreaseDeg);
    Settings->SetNumberField(TEXT("kinkSpanCm"), Options.KinkSpanCm);
    Settings->SetNumberField(TEXT("maxStepCm"), Options.MaxStepCm);
    Settings->SetNumberField(TEXT("maxGapCm"), Options.MaxGapCm);
    Settings->SetNumberField(TEXT("seamSearchRadiusCm"), Options.SeamSearchRadiusCm);
    Settings->SetNumberField(TEXT("seamSampleSpacingCm"), Options.SeamSampleSpacingCm);
    Settings->SetNumberField(TEXT("curvatureExcessDeg"), Options.CurvatureExcessDeg);
    Settings->SetNumberField(TEXT("curvatureStepCm"), Options.CurvatureStepCm);
    Settings->SetNumberField(TEXT("curvatureWindowCm"), Options.CurvatureWindowCm);
    Settings->SetNumberField(TEXT("clusterRadiusCm"), Options.ClusterRadiusCm);
    Settings->SetStringField(TEXT("curvatureLines"), bGrid
        ? FString::Printf(TEXT("grid every %.1f cm along X and Y"), GridSpacing) : TEXT("caller polylines"));
    Settings->SetNumberField(TEXT("excludePolylines"), Options.Exclude.Num());
    Settings->SetNumberField(TEXT("excludeRadiusCm"), Options.ExcludeRadiusCm);
    Settings->SetNumberField(TEXT("rideAreaPolygons"), Options.RideArea.Num());
    Settings->SetNumberField(TEXT("blockerActors"), BlockerSelection.Actors.Num());
    Settings->SetNumberField(TEXT("blockerPieces"), Blockers.Pieces.Num());
    Settings->SetNumberField(TEXT("blockerClearanceCm"), Options.BlockerClearanceCm);
    Result->SetObjectField(TEXT("settings"), Settings);

    TArray<TSharedPtr<FJsonValue>> CheckRows;
    for (const FRideRpc_CheckInfo& Info : Table)
    {
        const RideSurface::FCheckTally& Tally = Audit.Tallies[static_cast<int32>(Info.Check)];
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        Row->SetStringField(TEXT("id"), Info.Id);
        Row->SetStringField(TEXT("code"), Info.Code);
        Row->SetStringField(TEXT("severity"), PinWrightAudit::SeverityToWire(Info.Severity));
        Row->SetBoolField(TEXT("selected"), PinWrightAudit::HasCheck(Selected, Info.Check));
        Row->SetNumberField(TEXT("measured"), Tally.Measured);
        Row->SetNumberField(TEXT("flagged"), Tally.Flagged);
        Row->SetNumberField(TEXT("excluded"), Tally.Excluded);
        Row->SetNumberField(TEXT("outsideRideArea"), Tally.OutsideRideArea);
        Row->SetNumberField(TEXT("blocked"), Tally.Blocked);
        // Where the measured candidates went, so a quiet check shows why it was quiet. For seams,
        // designedFeature / unmeasured count kink-only samples the three-bend rule cleared or
        // could not read.
        Row->SetNumberField(TEXT("designedFeature"), Tally.Feature);
        Row->SetNumberField(TEXT("unmeasured"), Tally.Unmeasured);
        if (Info.Check == RideSurface::ECheck::Seam)
        {
            Row->SetNumberField(TEXT("singleSampleKinks"), Tally.Line);
        }
        else
        {
            Row->SetNumberField(TEXT("flaggedPoints"), Tally.Points);
            Row->SetNumberField(TEXT("onCreaseLine"), Tally.Line);
            Row->SetNumberField(TEXT("nearRim"), Tally.NearRim);
        }
        Row->SetStringField(TEXT("summary"), Info.Summary);
        CheckRows.Add(MakeShared<FJsonValueObject>(Row));
    }
    Result->SetArrayField(TEXT("checks"), CheckRows);

    TSharedPtr<FJsonObject> Summary = MakeShared<FJsonObject>();
    Summary->SetNumberField(TEXT("findings"), Audit.Findings.Num());
    Summary->SetNumberField(TEXT("errors"), Verdict.ErrorCount);
    Summary->SetNumberField(TEXT("warnings"), Verdict.WarningCount);
    Summary->SetNumberField(TEXT("unrunnable"), Verdict.UnrunnableCount);
    Summary->SetBoolField(TEXT("findingsTruncated"), Dropped > 0);
    Summary->SetNumberField(TEXT("findingsDropped"), Dropped);
    Summary->SetNumberField(TEXT("rimSamples"), Audit.RimSamples);
    Summary->SetNumberField(TEXT("freeRimSamples"), Audit.FreeRimSamples);
    Summary->SetNumberField(TEXT("seamPairs"), Audit.SeamPairs);
    Summary->SetNumberField(TEXT("sectionLines"), Audit.SectionLines);
    Summary->SetNumberField(TEXT("sectionChains"), Audit.SectionChains);
    Summary->SetNumberField(TEXT("chainsTooShort"), Audit.ChainsTooShort);
    Result->SetObjectField(TEXT("summary"), Summary);

    TArray<TSharedPtr<FJsonValue>> Rows;
    for (int32 Rank = 0; Rank < Ranked.Num(); ++Rank)
    {
        const RideSurface::FFinding& Finding = Ranked[Rank];
        const FRideRpc_CheckInfo& Info = RideRpc_Info(Finding.Check);
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        TSharedPtr<FJsonObject> M = MakeShared<FJsonObject>();
        Row->SetNumberField(TEXT("rank"), Rank + 1);
        Row->SetStringField(TEXT("check"), Info.Id);
        Row->SetStringField(TEXT("code"), Info.Code);
        Row->SetStringField(TEXT("status"), PinWrightAudit::StatusToWire(PinWrightAudit::EFindingStatus::Flagged));
        Row->SetStringField(TEXT("severity"), PinWrightAudit::SeverityToWire(Info.Severity));
        Row->SetNumberField(TEXT("score"), RideRpc_Round(Finding.Score));
        Row->SetObjectField(TEXT("piece"), RideRpc_PieceJson(Surface, Finding.PieceA));
        Row->SetObjectField(TEXT("witness"), RideRpc_Vector(Finding.Witness));
        FString Message;
        switch (Finding.Check)
        {
        case RideSurface::ECheck::Seam:
            Row->SetObjectField(TEXT("otherPiece"), RideRpc_PieceJson(Surface, Finding.PieceB));
            Row->SetObjectField(TEXT("witnessOther"), RideRpc_Vector(Finding.WitnessOther));
            M->SetNumberField(TEXT("stepCm"), RideRpc_Round(Finding.StepCm));
            M->SetNumberField(TEXT("gapCm"), RideRpc_Round(Finding.GapCm));
            M->SetNumberField(TEXT("kinkDeg"), RideRpc_Round(Finding.KinkDeg));
            M->SetNumberField(TEXT("kinkExcessDeg"), RideRpc_Round(Finding.ExcessDeg));
            M->SetNumberField(TEXT("samples"), Finding.Samples);
            M->SetNumberField(TEXT("flaggedSamples"), Finding.FlaggedSamples);
            Message = FString::Printf(TEXT("Seam %s | %s: step %.2f cm, gap %.2f cm, kink %.1f deg (isolated-kink excess %.1f) (%d of %d samples over threshold)."),
                *RideRpc_PieceLabel(Surface, Finding.PieceA), *RideRpc_PieceLabel(Surface, Finding.PieceB),
                Finding.StepCm, Finding.GapCm, Finding.KinkDeg, Finding.ExcessDeg, Finding.FlaggedSamples, Finding.Samples);
            break;
        default:
            M->SetNumberField(TEXT("excessDeg"), RideRpc_Round(Finding.ExcessDeg));
            M->SetNumberField(TEXT("bendDeg"), RideRpc_Round(Finding.BendDeg));
            M->SetNumberField(TEXT("bendBeforeDeg"), RideRpc_Round(Finding.BendBeforeDeg));
            M->SetNumberField(TEXT("bendAfterDeg"), RideRpc_Round(Finding.BendAfterDeg));
            M->SetNumberField(TEXT("points"), Finding.Points);
            if (Finding.Check == RideSurface::ECheck::Crease && Options.bReportCrispEdges
                && FMath::Abs(Finding.BendBeforeDeg + Finding.BendDeg + Finding.BendAfterDeg) >= Options.FeatureTurnDeg)
            {
                Message = FString::Printf(TEXT("Crisp edge in %s turning %.1f deg, on no excludePolylines line (crispEdges=report; %d flagged point(s))."),
                    *RideRpc_PieceLabel(Surface, Finding.PieceA), Finding.ExcessDeg, Finding.Points);
            }
            else if (Finding.Check == RideSurface::ECheck::Crease)
            {
                Message = FString::Printf(TEXT("Isolated kink in %s: bends %.1f deg where its neighbours bend %.1f and %.1f (%.1f deg outside their range; %d flagged point(s) within clusterRadiusCm)."),
                    *RideRpc_PieceLabel(Surface, Finding.PieceA), Finding.BendDeg, Finding.BendBeforeDeg,
                    Finding.BendAfterDeg, Finding.ExcessDeg, Finding.Points);
            }
            else
            {
                M->SetNumberField(TEXT("line"), Finding.Line);
                M->SetNumberField(TEXT("s"), RideRpc_Round(Finding.S));
                Message = FString::Printf(TEXT("Section %d at s=%.1f cm bends %.1f deg over curvatureWindowCm where the windows beside it bend %.1f and %.1f (%.1f deg outside their range; %d flagged point(s))."),
                    Finding.Line, Finding.S, Finding.BendDeg, Finding.BendBeforeDeg, Finding.BendAfterDeg,
                    Finding.ExcessDeg, Finding.Points);
            }
            break;
        }
        Row->SetObjectField(TEXT("measurements"), M);
        Row->SetStringField(TEXT("message"), Message);
        Rows.Add(MakeShared<FJsonValueObject>(Row));
    }
    // Unrunnable rows are never clipped: they are what makes pass false for an unmeasured part.
    for (const FRideRpc_Unreadable& Failure : Build.Unreadable)
    {
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        Row->SetStringField(TEXT("check"), TEXT("*"));
        Row->SetStringField(TEXT("code"), Failure.Code);
        Row->SetStringField(TEXT("status"), PinWrightAudit::StatusToWire(PinWrightAudit::EFindingStatus::Unrunnable));
        TSharedPtr<FJsonObject> Piece = MakeShared<FJsonObject>();
        Piece->SetStringField(TEXT("label"), Failure.Label);
        Piece->SetStringField(TEXT("mesh"), Failure.MeshPath);
        Row->SetObjectField(TEXT("piece"), Piece);
        Row->SetStringField(TEXT("message"), Failure.Reason);
        Rows.Add(MakeShared<FJsonValueObject>(Row));
    }
    for (const FString& Name : Selection.Unresolved)
    {
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        Row->SetStringField(TEXT("check"), TEXT("*"));
        Row->SetStringField(TEXT("code"), ErrorCodes::ERR_ACTOR_NOT_FOUND);
        Row->SetStringField(TEXT("status"), PinWrightAudit::StatusToWire(PinWrightAudit::EFindingStatus::Unrunnable));
        Row->SetStringField(TEXT("message"), FString::Printf(
            TEXT("'%s' resolved to no single actor (none, or several by label); its surface was not measured."), *Name));
        Rows.Add(MakeShared<FJsonValueObject>(Row));
    }
    Result->SetArrayField(TEXT("findings"), Rows);

    if (!HeatmapPath.IsEmpty())
    {
        PinWrightImage::FBitmap Bitmap;
        double CmPerPixel = 0.0;
        FString Code, Error;
        TSharedPtr<FJsonObject> Heatmap = MakeShared<FJsonObject>();
        if (!RideSurface::RenderHeatmap(Surface, Ranked, HeatmapWidth, 30, Bitmap, CmPerPixel))
        {
            Heatmap->SetStringField(TEXT("error"), TEXT("Nothing to draw: the surface has no drivable triangles."));
        }
        else if (!PinWrightImage::SaveBitmapPng(HeatmapPath, Bitmap, Code, Error))
        {
            Heatmap->SetStringField(TEXT("error"), FString::Printf(TEXT("%s: %s"), *Code, *Error));
        }
        else
        {
            Heatmap->SetStringField(TEXT("path"), HeatmapPath);
            Heatmap->SetNumberField(TEXT("width"), Bitmap.Width);
            Heatmap->SetNumberField(TEXT("height"), Bitmap.Height);
            Heatmap->SetNumberField(TEXT("cmPerPixel"), RideRpc_Round(CmPerPixel));
            Heatmap->SetObjectField(TEXT("worldMin"), RideRpc_Vector(Surface.DrivableBounds.Min));
            Heatmap->SetStringField(TEXT("axes"), TEXT("pixel (0,0) is worldMin; right = +X, down = +Y"));
        }
        Result->SetObjectField(TEXT("heatmap"), Heatmap);
    }

    // Always a success: a defect travels as pass:false plus findings (rpc-design.md 18).
    Ctx.SendSuccess(Result);
    return true;
}

// ================= geometry.compare_section =================

REGISTER_RPC_HANDLER("geometry.compare_section", "geometry",
    "Cut a set of PLACED static-mesh actors with the vertical plane(s) through a plan line and compare "
    "the cut against a reference profile (s, z) - for example a drawn cross-section of a ramp. "
    "Returns the cut polylines in (s, z) cm (s from the line's first point, z world), deviation "
    "stats over the covered reference samples (vertical: cut z minus reference z at the same s; "
    "normal: distance to the cut, signed + where the cut lies on the reference's upper side), "
    "coverage, the reference runs with no cut within holeDistanceCm, and optionally a plot PNG. "
    "Same actor selection and drivable-triangle rule as geometry.audit_ride_surface. Read-only; "
    "synchronous.",
    RPC_PARAMS(
        RPC_PARAM_REQ("line", "array", "Plan polyline in world cm, >= 2 points [x, y] (z ignored). Each leg is a vertical cut plane; s continues across legs."),
        RPC_PARAM_REQ("profile", "array", "Reference profile: [[s, z], ...] along the line, in profileUnit. z is height above zDatum."),
        RPC_PARAM_DEF("profileUnit", "string", "Unit of profile values: cm, mm or m.", "cm"),
        RPC_PARAM_DEF("zDatum", "number", "World Z (cm) of the profile's z = 0.", "0"),
        RPC_PARAM_OPT("actors", "array", "Actor labels, internal names or paths; * and ? wildcards match labels and names. One that resolves to nothing is an error here."),
        RPC_PARAM_OPT("folder", "string", "World Outliner folder; actors in it and its sub-folders match."),
        RPC_PARAM_OPT("tag", "string", "Actor tag (exact) the actors must carry."),
        RPC_PARAM_OPT("boundsMin", "array", "World box [x, y, z] cm, with boundsMax."),
        RPC_PARAM_OPT("boundsMax", "array", "World box [x, y, z] cm, with boundsMin."),
        RPC_PARAM_DEF("world", "string", "'editor', 'pie' or 'auto'.", "editor"),
        RPC_PARAM_DEF("maxSlopeDeg", "number", "Only triangles facing within this angle of +Z are cut, so slab sides and undersides stay out of the profile.", "89.5"),
        RPC_PARAM_DEF("sampleStepCm", "number", "Reference resampling step along its length.", "1"),
        RPC_PARAM_DEF("holeDistanceCm", "number", "A reference sample with no cut within this distance is uncovered (a hole) and stays out of the deviation stats.", "5"),
        RPC_PARAM_DEF("joinToleranceCm", "number", "Cut runs from different meshes whose ends are this close are joined into one polyline.", "1"),
        RPC_PARAM_OPT("plotPath", "filepath", "Write an (s, z) plot PNG at equal scale: cut white, reference green, holes red. Absolute or project-relative."),
        RPC_PARAM_DEF("plotWidth", "integer", "Plot width in pixels (200-4096).", "1200")
    ))
{
    TArray<FVector2d> Plan;
    if (const TArray<TSharedPtr<FJsonValue>>* Line = Ctx.GetArray(TEXT("line")))
    {
        for (const TSharedPtr<FJsonValue>& Value : *Line)
        {
            FVector Point;
            FString Error;
            if (!PinWrightImage::ParseWorldPoint(Value, Point, Error))
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, FString::Printf(TEXT("line: %s."), *Error));
                return true;
            }
            Plan.Add(FVector2d(Point.X, Point.Y));
        }
    }
    double LineLength = 0.0;
    for (int32 Index = 0; Index + 1 < Plan.Num(); ++Index) { LineLength += FVector2d::Distance(Plan[Index], Plan[Index + 1]); }
    if (Plan.Num() < 2 || LineLength <= 0.0)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("'line' needs at least two distinct plan points [x, y]."));
        return true;
    }

    const FString Unit = Ctx.GetString(TEXT("profileUnit"), TEXT("cm")).ToLower();
    const double UnitScale = Unit == TEXT("cm") ? 1.0 : Unit == TEXT("mm") ? 0.1 : Unit == TEXT("m") ? 100.0 : 0.0;
    if (UnitScale == 0.0)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
            FString::Printf(TEXT("Unknown profileUnit '%s'. Valid: cm, mm, m."), *Unit.Left(20)));
        return true;
    }
    const double ZDatum = Ctx.GetNumber(TEXT("zDatum"), 0.0);
    TArray<FVector2d> Reference;
    if (const TArray<TSharedPtr<FJsonValue>>* Profile = Ctx.GetArray(TEXT("profile")))
    {
        for (int32 Index = 0; Index < Profile->Num(); ++Index)
        {
            const TArray<TSharedPtr<FJsonValue>>* Pair = nullptr;
            double S = 0.0, Z = 0.0;
            if (!(*Profile)[Index].IsValid() || !(*Profile)[Index]->TryGetArray(Pair) || !Pair || Pair->Num() != 2
                || !(*Pair)[0]->TryGetNumber(S) || !(*Pair)[1]->TryGetNumber(Z))
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT,
                    FString::Printf(TEXT("profile[%d] is a pair [s, z] of numbers."), Index));
                return true;
            }
            Reference.Add(FVector2d(S * UnitScale, Z * UnitScale + ZDatum));
        }
    }
    if (Reference.Num() < 2)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_ARGUMENT, TEXT("'profile' needs at least two [s, z] points."));
        return true;
    }

    double SampleStep = 1.0, HoleDistance = 5.0, JoinTolerance = 1.0;
    if (!RideRpc_ReadPositive(Ctx, TEXT("sampleStepCm"), 1.0, SampleStep)
        || !RideRpc_ReadPositive(Ctx, TEXT("holeDistanceCm"), 5.0, HoleDistance)
        || !RideRpc_ReadPositive(Ctx, TEXT("joinToleranceCm"), 1.0, JoinTolerance))
    {
        return true;
    }
    const FString PlotPath = RideRpc_OutputPath(Ctx, TEXT("plotPath"));
    const int32 PlotWidth = FMath::Clamp(Ctx.GetInt(TEXT("plotWidth"), 1200), 200, 4096);

    FRideRpc_Selection Selection;
    RideSurface::FSurface Surface;
    FRideRpc_Build Build;
    double MaxSlopeDeg = RideRpc_DefaultMaxSlopeDeg;
    if (!RideRpc_Prepare(Ctx, Selection, Surface, Build, MaxSlopeDeg))
    {
        return true;
    }
    // Not an audit: a part of the selection that was not measured cannot be folded into stats
    // that look complete, so it is an error.
    if (Selection.Unresolved.Num() > 0 || Build.Unreadable.Num() > 0)
    {
        const FString First = Selection.Unresolved.Num() > 0
            ? FString::Printf(TEXT("actor '%s' resolved to no single actor"), *Selection.Unresolved[0])
            : FString::Printf(TEXT("%s (%s): %s"), *Build.Unreadable[0].Label, *Build.Unreadable[0].MeshPath, *Build.Unreadable[0].Reason);
        const FString Code = Selection.Unresolved.Num() > 0 ? FString(ErrorCodes::ERR_ACTOR_NOT_FOUND) : Build.Unreadable[0].Code;
        Ctx.SendError(Code,
            FString::Printf(TEXT("Part of the selection could not be measured (%d unresolved, %d unreadable); first: %s."),
                Selection.Unresolved.Num(), Build.Unreadable.Num(), *First));
        return true;
    }

    const TArray<RideSurface::FSectionChain> Chains = RideSurface::CutSection(Surface, Plan, JoinTolerance);
    const RideSurface::FProfileComparison Comparison =
        RideSurface::CompareProfile(Chains, Reference, SampleStep, HoleDistance);

    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
    Result->SetStringField(TEXT("units"), TEXT("cm"));
    Result->SetObjectField(TEXT("selection"), RideRpc_SelectionJson(Selection, Build, Surface));
    Result->SetNumberField(TEXT("lineLength"), RideRpc_Round(LineLength));

    TArray<TSharedPtr<FJsonValue>> PolylineRows;
    int32 Points = 0;
    for (const RideSurface::FSectionChain& Chain : Chains)
    {
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        TArray<TSharedPtr<FJsonValue>> PointRows;
        for (const FVector2d& P : Chain.Points)
        {
            PointRows.Add(MakeShared<FJsonValueArray>(TArray<TSharedPtr<FJsonValue>>{
                MakeShared<FJsonValueNumber>(RideRpc_Round(P.X, 0.01)), MakeShared<FJsonValueNumber>(RideRpc_Round(P.Y, 0.01))}));
        }
        Points += Chain.Points.Num();
        TArray<TSharedPtr<FJsonValue>> PieceRows;
        for (const int32 Piece : Chain.Pieces) { PieceRows.Add(MakeShared<FJsonValueString>(RideRpc_PieceLabel(Surface, Piece))); }
        Row->SetArrayField(TEXT("pieces"), PieceRows);
        Row->SetNumberField(TEXT("sFrom"), RideRpc_Round(Chain.Points[0].X, 0.01));
        Row->SetNumberField(TEXT("sTo"), RideRpc_Round(Chain.Points.Last().X, 0.01));
        Row->SetArrayField(TEXT("points"), PointRows);
        PolylineRows.Add(MakeShared<FJsonValueObject>(Row));
    }
    Result->SetArrayField(TEXT("polylines"), PolylineRows);
    Result->SetNumberField(TEXT("polylinePoints"), Points);

    auto StatsJson = [](const RideSurface::FDeviationStats& Stats)
    {
        TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
        Obj->SetNumberField(TEXT("samples"), Stats.Samples);
        Obj->SetNumberField(TEXT("mean"), RideRpc_Round(Stats.Mean));
        Obj->SetNumberField(TEXT("meanAbs"), RideRpc_Round(Stats.MeanAbs));
        Obj->SetNumberField(TEXT("p95Abs"), RideRpc_Round(Stats.P95Abs));
        Obj->SetNumberField(TEXT("maxAbs"), RideRpc_Round(Stats.MaxAbs));
        Obj->SetNumberField(TEXT("min"), RideRpc_Round(Stats.Min));
        Obj->SetNumberField(TEXT("max"), RideRpc_Round(Stats.Max));
        return Obj;
    };
    TSharedPtr<FJsonObject> Deviation = MakeShared<FJsonObject>();
    Deviation->SetNumberField(TEXT("referenceSamples"), Comparison.Samples);
    Deviation->SetNumberField(TEXT("coveredSamples"), Comparison.Covered);
    Deviation->SetNumberField(TEXT("coverage"), RideRpc_Round(Comparison.Coverage, 0.0001));
    Deviation->SetObjectField(TEXT("vertical"), StatsJson(Comparison.Vertical));
    Deviation->SetObjectField(TEXT("normal"), StatsJson(Comparison.Normal));
    TSharedPtr<FJsonObject> Worst = MakeShared<FJsonObject>();
    Worst->SetNumberField(TEXT("s"), RideRpc_Round(Comparison.WorstAt.X, 0.01));
    Worst->SetNumberField(TEXT("z"), RideRpc_Round(Comparison.WorstAt.Y, 0.01));
    Worst->SetNumberField(TEXT("normal"), RideRpc_Round(Comparison.WorstNormal));
    Worst->SetObjectField(TEXT("world"), RideRpc_Vector(RideSurface::PlanToWorld(Plan, Comparison.WorstAt.X, Comparison.WorstAt.Y)));
    Deviation->SetObjectField(TEXT("worst"), Worst);
    Result->SetObjectField(TEXT("deviation"), Deviation);

    TArray<TSharedPtr<FJsonValue>> HoleRows;
    for (const FVector2d& Hole : Comparison.Holes)
    {
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        Row->SetNumberField(TEXT("sFrom"), RideRpc_Round(Hole.X, 0.01));
        Row->SetNumberField(TEXT("sTo"), RideRpc_Round(Hole.Y, 0.01));
        Row->SetObjectField(TEXT("worldFrom"), RideRpc_Vector(RideSurface::PlanToWorld(Plan, Hole.X, ZDatum)));
        HoleRows.Add(MakeShared<FJsonValueObject>(Row));
    }
    Result->SetArrayField(TEXT("holes"), HoleRows);

    if (!PlotPath.IsEmpty())
    {
        PinWrightImage::FBitmap Bitmap;
        RideSurface::RenderProfilePlot(Chains, Reference, Comparison, PlotWidth, Bitmap);
        FString Code, Error;
        TSharedPtr<FJsonObject> Plot = MakeShared<FJsonObject>();
        if (PinWrightImage::SaveBitmapPng(PlotPath, Bitmap, Code, Error))
        {
            Plot->SetStringField(TEXT("path"), PlotPath);
            Plot->SetNumberField(TEXT("width"), Bitmap.Width);
            Plot->SetNumberField(TEXT("height"), Bitmap.Height);
        }
        else
        {
            Plot->SetStringField(TEXT("error"), FString::Printf(TEXT("%s: %s"), *Code, *Error));
        }
        Result->SetObjectField(TEXT("plot"), Plot);
    }

    Ctx.SendSuccess(Result);
    return true;
}
