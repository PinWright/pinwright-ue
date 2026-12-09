// Copyright (c) 2026 Alexander Penkin. MIT License.

// ModelSceneHandler.cpp - model.intersect and model.clearance: questions across several .pwmodel
// files that one document's own checks cannot answer ("does the downpipe pass through the fence").
//
// Every file is compiled validate-only and its merged mesh kept; the meshes share one space
// because the files share one origin (no placement is applied - a scene that places props
// differently compares them at the origin). The distance code is PwModelAnalysis's, run over
// one scene mesh whose parts are every file's parts.
#include "Handlers/HandlerRegistration.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ErrorCodes.h"
#include "Utils/PathUtils.h"

#include "Model/PwModelAnalysis.h"
#include "Model/PwModelCompiler.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAABBTree3.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"

namespace
{

struct FModelScene_Part
{
    FString File;  // base name, no extension
    FString Name;  // part name inside the file
    FBox Bounds;
    FString Label() const { return File + TEXT(":") + Name; }
};

struct FModelScene
{
    UE::Geometry::FDynamicMesh3 Mesh;
    TMap<int32, int32> TriangleToPart;
    TArray<FModelScene_Part> Parts;
    TArray<TSharedPtr<FJsonValue>> FileRows;
};

// Compile every `files` entry validate-only and append its merged mesh to one scene. Sends the
// error and returns false on the first file that is missing or does not compile.
bool ModelScene_Load(FHandlerContext& Ctx, FModelScene& Scene)
{
    const TArray<TSharedPtr<FJsonValue>>* Files = Ctx.GetArray(TEXT("files"));
    if (!Files || Files->Num() == 0)
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, TEXT("'files' is a non-empty list of .pwmodel paths."));
        return false;
    }
    for (const TSharedPtr<FJsonValue>& Value : *Files)
    {
        FString RawPath;
        if (!Value.IsValid() || !Value->TryGetString(RawPath))
        {
            Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, TEXT("'files' entries are .pwmodel path strings."));
            return false;
        }
        const FString Path = ResolveProjectFilePath(RawPath);
        FString Source;
        if (Path.IsEmpty() || !FPaths::FileExists(Path) || !FFileHelper::LoadFileToString(Source, *Path))
        {
            Ctx.SendError(ErrorCodes::ERR_MODEL_FILE_NOT_FOUND,
                FString::Printf(TEXT("No readable .pwmodel source at '%s'."), *RawPath));
            return false;
        }

        FPwModelCompileOptions Options;
        Options.bValidateOnly = true;
        Options.bSave = false;
        Options.bKeepMesh = true;
        const FPwModelCompileResult Result = FPwModelCompiler::Compile(FStringView(Source), Options);
        if (!Result.bSuccess || !Result.Mesh.IsValid())
        {
            const FPwDiagnostic* First = Result.Diagnostics.FindByPredicate(
                [](const FPwDiagnostic& D) { return D.Severity == EPwSeverity::Error; });
            Ctx.SendError(ErrorCodes::ERR_MODEL_COMPILE_FAILED, FString::Printf(
                TEXT("'%s' does not compile%s%s. Run model.validate on it first."), *RawPath,
                First ? TEXT(": ") : TEXT(""), First ? *First->ToString() : TEXT("")));
            return false;
        }

        const FString FileName = FPaths::GetBaseFilename(Path);
        const int32 PartBase = Scene.Parts.Num();
        for (const FPwModelPartInfo& Part : Result.Parts)
        {
            Scene.Parts.Add({FileName, Part.PartName, Part.MeshBounds});
        }

        const UE::Geometry::FDynamicMesh3& Mesh = *Result.Mesh;
        TMap<int32, int32> VertexMap;
        for (const int32 VertexID : Mesh.VertexIndicesItr())
        {
            VertexMap.Add(VertexID, Scene.Mesh.AppendVertex(Mesh.GetVertex(VertexID)));
        }
        for (const int32 TriangleID : Mesh.TriangleIndicesItr())
        {
            const UE::Geometry::FIndex3i T = Mesh.GetTriangle(TriangleID);
            const int32 NewID = Scene.Mesh.AppendTriangle(VertexMap[T.A], VertexMap[T.B], VertexMap[T.C]);
            const int32* Owner = Result.TriangleToPart.Find(TriangleID);
            if (NewID >= 0 && Owner)
            {
                Scene.TriangleToPart.Add(NewID, PartBase + *Owner);
            }
        }

        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        Row->SetStringField(TEXT("file"), FileName);
        Row->SetNumberField(TEXT("parts"), Result.Parts.Num());
        Row->SetNumberField(TEXT("triangles"), Mesh.TriangleCount());
        Scene.FileRows.Add(MakeShared<FJsonValueObject>(Row));
    }
    return true;
}

// A name selects a part when it is the file name, the part name, or "file:part".
bool ModelScene_Matches(const FModelScene_Part& Part, const FString& Name)
{
    return Name == Part.File || Name == Part.Name || Name == Part.Label();
}

// `ride` entries are prefixes, as the hub's LANE_RIDE is.
bool ModelScene_IsRide(const FModelScene_Part& Part, const TArray<FString>& Ride)
{
    for (const FString& Prefix : Ride)
    {
        if (Part.Name.StartsWith(Prefix) || Part.File.StartsWith(Prefix))
        {
            return true;
        }
    }
    return false;
}

TSharedPtr<FJsonObject> ModelScene_Vector(const FVector& V)
{
    TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
    Out->SetNumberField(TEXT("x"), V.X);
    Out->SetNumberField(TEXT("y"), V.Y);
    Out->SetNumberField(TEXT("z"), V.Z);
    return Out;
}

TSharedPtr<FJsonObject> ModelScene_Distance(const FModelScene& Scene, const FPwModelPartDistance& D)
{
    TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
    Out->SetStringField(TEXT("a"), Scene.Parts[D.PartA].Label());
    Out->SetStringField(TEXT("b"), Scene.Parts[D.PartB].Label());
    Out->SetNumberField(TEXT("distance"), D.Distance);
    Out->SetBoolField(TEXT("intersects"), D.bIntersects);
    Out->SetObjectField(TEXT("pointA"), ModelScene_Vector(D.PointA));
    Out->SetObjectField(TEXT("pointB"), ModelScene_Vector(D.PointB));
    return Out;
}

bool ModelScene_ReadNamePairs(FHandlerContext& Ctx, const TCHAR* Key, TArray<TPair<FString, FString>>& Out)
{
    if (const TArray<TSharedPtr<FJsonValue>>* Pairs = Ctx.GetArray(Key))
    {
        for (const TSharedPtr<FJsonValue>& Value : *Pairs)
        {
            const TArray<TSharedPtr<FJsonValue>>* Names = nullptr;
            FString A, B;
            if (!Value.IsValid() || !Value->TryGetArray(Names) || Names->Num() != 2
                || !(*Names)[0]->TryGetString(A) || !(*Names)[1]->TryGetString(B))
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, FString::Printf(
                    TEXT("'%s' is a list of name pairs, e.g. [[\"House_Roof\", \"House_Walls\"]]."), Key));
                return false;
            }
            Out.Emplace(A, B);
        }
    }
    return true;
}

} // namespace

// ============================================================================
// model.intersect
// ============================================================================
REGISTER_RPC_HANDLER("model.intersect", "model",
    "Compile several .pwmodel files validate-only in their shared origin and list every pair of parts from "
    "DIFFERENT files that intersect or touch. Parts are named 'file:part' (file = base name).",
    RPC_PARAMS(
        RPC_PARAM_REQ("files", "array", "The .pwmodel paths; relative paths resolve against the project directory."),
        RPC_PARAM_DEF("tolerance", "number",
            "Also report pairs closer than this many mesh units as touching. 0 reports intersections and flush "
            "contact only.", "0"),
        RPC_PARAM_OPT("exempt", "array",
            "Name pairs to skip, e.g. [[\"House_Roof\", \"House_Walls\"]]. A name is a file name, a part name, or "
            "'file:part'.")
    ))
{
    TArray<TPair<FString, FString>> Exempt;
    if (!ModelScene_ReadNamePairs(Ctx, TEXT("exempt"), Exempt))
    {
        return true;
    }
    const double Tolerance = FMath::Max(Ctx.GetNumber(TEXT("tolerance"), 0.0), 0.0);
    FModelScene Scene;
    if (!ModelScene_Load(Ctx, Scene))
    {
        return true;
    }

    PwModelAnalysis::FPartTrees Trees(Scene.Mesh, Scene.TriangleToPart, Scene.Parts.Num());
    TArray<TSharedPtr<FJsonValue>> Intersections, Touching;
    int32 Exempted = 0;
    for (int32 A = 0; A < Scene.Parts.Num(); ++A)
    {
        for (int32 B = A + 1; B < Scene.Parts.Num(); ++B)
        {
            const FModelScene_Part& PA = Scene.Parts[A];
            const FModelScene_Part& PB = Scene.Parts[B];
            if (PA.File == PB.File || !PA.Bounds.IsValid || !PB.Bounds.IsValid
                || !PA.Bounds.ExpandBy(Tolerance + 1e-3).Intersect(PB.Bounds))
            {
                continue;
            }
            FPwModelPartDistance Distance;
            if (!Trees.Measure(A, B, Tolerance + 1e-3, Distance))
            {
                continue;
            }
            const bool bExempt = Exempt.ContainsByPredicate([&](const TPair<FString, FString>& Pair)
            {
                return (ModelScene_Matches(PA, Pair.Key) && ModelScene_Matches(PB, Pair.Value))
                    || (ModelScene_Matches(PB, Pair.Key) && ModelScene_Matches(PA, Pair.Value));
            });
            if (bExempt)
            {
                ++Exempted;
                continue;
            }
            (Distance.bIntersects ? Intersections : Touching)
                .Add(MakeShared<FJsonValueObject>(ModelScene_Distance(Scene, Distance)));
        }
    }

    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
    Result->SetArrayField(TEXT("files"), Scene.FileRows);
    Result->SetNumberField(TEXT("tolerance"), Tolerance);
    Result->SetArrayField(TEXT("intersections"), Intersections);
    Result->SetArrayField(TEXT("touching"), Touching);
    Result->SetNumberField(TEXT("exempted"), Exempted);
    Result->SetBoolField(TEXT("clean"), Intersections.Num() == 0);
    Ctx.SendSuccess(Result);
    return true;
}

// ============================================================================
// model.clearance
// ============================================================================
REGISTER_RPC_HANDLER("model.clearance", "model",
    "Compile several .pwmodel files validate-only in their shared origin and measure clearance: the minimum "
    "distance between named parts or files ('pairs'), and drive lanes that must ride on a drive surface with "
    "nothing hanging low above them ('lanes').",
    RPC_PARAMS(
        RPC_PARAM_REQ("files", "array", "The .pwmodel paths; relative paths resolve against the project directory."),
        RPC_PARAM_OPT("pairs", "array",
            "Name pairs to measure, e.g. [[\"Hub_Slide\", \"Hub_Fence_3:rail\"]]. A name is a file name (all its "
            "parts), a part name, or 'file:part'. Each answers with the nearest pair of parts, distance, "
            "intersects and the nearest points."),
        RPC_PARAM_OPT("lanes", "array",
            "Drive lanes: [{points: [[x, y, z], ...], halfWidth, free, ride?: [prefix, ...], top?=45}]. At every "
            "point, and halfWidth to each side across the lane, a ray drops from z + top; the first surface hit "
            "must belong to a part or file whose name starts with a ride prefix, and nothing may lie within "
            "'free' above it. A miss is ground and passes. Points are taken as given: sample the lane as densely "
            "as the check needs.")
    ))
{
    TArray<TPair<FString, FString>> Pairs;
    if (!ModelScene_ReadNamePairs(Ctx, TEXT("pairs"), Pairs))
    {
        return true;
    }
    const TArray<TSharedPtr<FJsonValue>>* Lanes = Ctx.GetArray(TEXT("lanes"));
    if (Pairs.Num() == 0 && (!Lanes || Lanes->Num() == 0))
    {
        Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, TEXT("model.clearance needs 'pairs', 'lanes' or both."));
        return true;
    }
    FModelScene Scene;
    if (!ModelScene_Load(Ctx, Scene))
    {
        return true;
    }

    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
    Result->SetArrayField(TEXT("files"), Scene.FileRows);

    PwModelAnalysis::FPartTrees Trees(Scene.Mesh, Scene.TriangleToPart, Scene.Parts.Num());
    TArray<TSharedPtr<FJsonValue>> PairRows;
    for (const TPair<FString, FString>& Pair : Pairs)
    {
        TOptional<FPwModelPartDistance> Best;
        bool bAnyA = false, bAnyB = false;
        for (int32 A = 0; A < Scene.Parts.Num(); ++A)
        {
            if (!ModelScene_Matches(Scene.Parts[A], Pair.Key))
            {
                continue;
            }
            bAnyA = true;
            for (int32 B = 0; B < Scene.Parts.Num(); ++B)
            {
                if (A == B || !ModelScene_Matches(Scene.Parts[B], Pair.Value))
                {
                    continue;
                }
                bAnyB = true;
                FPwModelPartDistance Distance;
                if (Trees.Measure(A, B, TNumericLimits<double>::Max(), Distance)
                    && (!Best.IsSet() || Distance.Distance < Best->Distance))
                {
                    Best = Distance;
                }
            }
        }
        TSharedPtr<FJsonObject> Row;
        if (Best.IsSet())
        {
            Row = ModelScene_Distance(Scene, *Best);
        }
        else
        {
            Row = MakeShared<FJsonObject>();
            Row->SetStringField(TEXT("a"), Pair.Key);
            Row->SetStringField(TEXT("b"), Pair.Value);
            Row->SetStringField(TEXT("error"), !bAnyA ? FString::Printf(TEXT("no part matches '%s'"), *Pair.Key)
                : !bAnyB ? FString::Printf(TEXT("no part matches '%s'"), *Pair.Value)
                : FString(TEXT("no triangles to measure")));
        }
        PairRows.Add(MakeShared<FJsonValueObject>(Row));
    }
    if (Pairs.Num() > 0)
    {
        Result->SetArrayField(TEXT("pairs"), PairRows);
    }

    if (Lanes && Lanes->Num() > 0)
    {
        UE::Geometry::FDynamicMeshAABBTree3 Tree(&Scene.Mesh, true);
        constexpr int32 MaxRows = 50;
        TArray<TSharedPtr<FJsonValue>> LaneRows;
        bool bAllClear = true;
        for (int32 LaneIndex = 0; LaneIndex < Lanes->Num(); ++LaneIndex)
        {
            const TSharedPtr<FJsonObject>* Lane = nullptr;
            const TArray<TSharedPtr<FJsonValue>>* Points = nullptr;
            double HalfWidth = 0.0, Free = 0.0, Top = 45.0;
            if (!(*Lanes)[LaneIndex].IsValid() || !(*Lanes)[LaneIndex]->TryGetObject(Lane)
                || !(*Lane)->TryGetArrayField(TEXT("points"), Points)
                || !(*Lane)->TryGetNumberField(TEXT("halfWidth"), HalfWidth)
                || !(*Lane)->TryGetNumberField(TEXT("free"), Free))
            {
                Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, FString::Printf(
                    TEXT("lanes[%d] needs points, halfWidth and free."), LaneIndex));
                return true;
            }
            (*Lane)->TryGetNumberField(TEXT("top"), Top);
            TArray<FString> Ride;
            (*Lane)->TryGetStringArrayField(TEXT("ride"), Ride);

            TArray<FVector> Line;
            for (const TSharedPtr<FJsonValue>& Point : *Points)
            {
                const TArray<TSharedPtr<FJsonValue>>* XYZ = nullptr;
                FVector P;
                if (!Point.IsValid() || !Point->TryGetArray(XYZ) || XYZ->Num() != 3
                    || !(*XYZ)[0]->TryGetNumber(P.X) || !(*XYZ)[1]->TryGetNumber(P.Y) || !(*XYZ)[2]->TryGetNumber(P.Z))
                {
                    Ctx.SendError(ErrorCodes::ERR_INVALID_PARAMS, FString::Printf(
                        TEXT("lanes[%d].points is a list of [x, y, z] triples."), LaneIndex));
                    return true;
                }
                Line.Add(P);
            }

            TArray<TSharedPtr<FJsonValue>> Blocked;
            int32 BlockedCount = 0, Samples = 0;
            const auto Block = [&](const FVector& At, const FString& Reason)
            {
                ++BlockedCount;
                if (Blocked.Num() < MaxRows)
                {
                    TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
                    Row->SetObjectField(TEXT("at"), ModelScene_Vector(At));
                    Row->SetStringField(TEXT("reason"), Reason);
                    Blocked.Add(MakeShared<FJsonValueObject>(Row));
                }
            };
            for (int32 Index = 0; Index < Line.Num(); ++Index)
            {
                const FVector Along = Line[FMath::Min(Index + 1, Line.Num() - 1)] - Line[FMath::Max(Index - 1, 0)];
                const FVector Across = FVector(-Along.Y, Along.X, 0.0).GetSafeNormal();
                for (const double Offset : {0.0, -HalfWidth, HalfWidth})
                {
                    const FVector At = Line[Index] + Across * Offset;
                    ++Samples;
                    double T = 0.0;
                    int32 TriangleID = INDEX_NONE;
                    if (!Tree.FindNearestHitTriangle(
                            FRay3d(At + FVector(0, 0, Top), FVector(0, 0, -1)), T, TriangleID))
                    {
                        continue; // ground
                    }
                    const int32* Owner = Scene.TriangleToPart.Find(TriangleID);
                    const FVector Hit = At + FVector(0, 0, Top - T);
                    if (Owner && !ModelScene_IsRide(Scene.Parts[*Owner], Ride))
                    {
                        Block(Hit, TEXT("on ") + Scene.Parts[*Owner].Label());
                        continue;
                    }
                    UE::Geometry::FDynamicMeshAABBTree3::FQueryOptions Up;
                    Up.MaxDistance = FMath::Max(Free - 2.0, 0.0);
                    if (Tree.FindNearestHitTriangle(
                            FRay3d(Hit + FVector(0, 0, 2.0), FVector(0, 0, 1)), T, TriangleID, Up))
                    {
                        const int32* Above = Scene.TriangleToPart.Find(TriangleID);
                        Block(Hit, TEXT("under ") + (Above ? Scene.Parts[*Above].Label() : FString(TEXT("?"))));
                    }
                }
            }
            bAllClear &= BlockedCount == 0;

            TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
            Row->SetNumberField(TEXT("lane"), LaneIndex);
            Row->SetNumberField(TEXT("samples"), Samples);
            Row->SetNumberField(TEXT("blockedCount"), BlockedCount);
            Row->SetArrayField(TEXT("blocked"), Blocked);
            LaneRows.Add(MakeShared<FJsonValueObject>(Row));
        }
        Result->SetArrayField(TEXT("lanes"), LaneRows);
        Result->SetBoolField(TEXT("lanesClear"), bAllClear);
    }

    Ctx.SendSuccess(Result);
    return true;
}
