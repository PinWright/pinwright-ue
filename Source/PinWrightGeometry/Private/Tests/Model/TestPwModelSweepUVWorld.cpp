// Copyright (c) 2026 Alexander Penkin. MIT License.

// `uv_world=true` on sweep: V is metres of arc length from the first path frame.
//
// The engine's AppendSweepPolygon never sets bUVScaleRelativeWorld, so a sweep's V is the
// normalised path parameter whatever the path's length - a material cannot repeat anything every
// N metres along it (coping block seams on a 50 m bowl rim). The opt-in builds the generator with
// world-scaled UVs. The path here BENDS, so arc length (3 m + 4 m = 7 m) differs from the
// end-to-end distance (5 m) and a chord-based V would fail; the default must stay normalised.
#include "Misc/AutomationTest.h"

#include "Handlers/Geometry/GeometryOps_Advanced.h"

#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "UDynamicMesh.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
// Uniquely prefixed: the module builds with bUseUnity = true.

// The largest V on the mesh and the position of a vertex carrying it.
void SweepUVWorldTest_MaxV(UDynamicMesh* Mesh, double& OutMaxV, FVector& OutAt)
{
    OutMaxV = -1e30;
    Mesh->ProcessMesh([&](const UE::Geometry::FDynamicMesh3& ReadMesh)
    {
        const UE::Geometry::FDynamicMeshUVOverlay* UVs = ReadMesh.Attributes()->GetUVLayer(0);
        for (const int32 Tid : ReadMesh.TriangleIndicesItr())
        {
            const UE::Geometry::FIndex3i Elems = UVs->GetTriangle(Tid);
            const UE::Geometry::FIndex3i Verts = ReadMesh.GetTriangle(Tid);
            for (int32 k = 0; k < 3; ++k)
            {
                const double V = UVs->GetElement(Elems[k]).Y;
                if (V > OutMaxV)
                {
                    OutMaxV = V;
                    OutAt = (FVector)ReadMesh.GetVertex(Verts[k]);
                }
            }
        }
    });
}

double SweepUVWorldTest_Run(bool bUVWorld, FVector& OutAt)
{
    TStrongObjectPtr<UDynamicMesh> Mesh(NewObject<UDynamicMesh>(GetTransientPackage()));
    GeometryOps::FSweepParams Params;
    Params.Profile.Vertices = { FVector2D(10.0, -10.0), FVector2D(10.0, 10.0),
                                FVector2D(-10.0, 10.0), FVector2D(-10.0, -10.0) };
    Params.bUVWorld = bUVWorld;
    // 300 cm along +X, then 400 cm along +Y; each frame's +X along its outgoing segment.
    const TArray<FTransform> Path = {
        FTransform(FRotator(0, 0, 0), FVector(0, 0, 0)),
        FTransform(FRotator(0, 45, 0), FVector(300, 0, 0)),
        FTransform(FRotator(0, 90, 0), FVector(300, 400, 0)) };
    GeometryOps::FSweepOutputs Out;
    GeometryOps::Sweep(Mesh.Get(), Params, GeometryOps::FSweepPath{ Path, 0.0f, false }, Out);
    double MaxV = 0.0;
    SweepUVWorldTest_MaxV(Mesh.Get(), MaxV, OutAt);
    return MaxV;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwSweepUVWorldArcLengthTest,
    "PinWright.Model.SweepUVWorld.VAtPathEndIsArcLengthInMetres",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwSweepUVWorldArcLengthTest::RunTest(const FString& Parameters)
{
    FVector At;
    const double WorldV = SweepUVWorldTest_Run(true, At);
    TestEqual(TEXT("uv_world: V at the path end is the arc length in metres (3 + 4)"), WorldV, 7.0, 1e-3);
    TestTrue(TEXT("uv_world: the largest V sits at the last frame"),
        FVector::Dist(At, FVector(300, 400, 0)) <= 15.0);

    const double DefaultV = SweepUVWorldTest_Run(false, At);
    TestTrue(TEXT("default: V stays the engine's normalised path parameter (<= 1)"), DefaultV <= 1.0 + 1e-4);
    return true;
}
