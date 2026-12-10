// Copyright (c) 2026 Alexander Penkin. MIT License.

// `closed=true` on sweep: the path is swept as a loop whose seam shares its vertices, so a ring
// (a coping loop round a bowl rim) is ONE watertight component instead of an open tube with two
// capped ends meeting face to face. With uv_world, V runs on to the full circumference in metres.
#include "Misc/AutomationTest.h"

#include "Handlers/Geometry/GeometryOps_Advanced.h"

#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "Selections/MeshConnectedComponents.h"
#include "UDynamicMesh.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
// Uniquely prefixed: the module builds with bUseUnity = true.
constexpr int32 SweepClosedTest_Frames = 24;
constexpr double SweepClosedTest_Radius = 500.0;

struct FSweepClosedTestResult
{
    bool bClosed = false;
    int32 BoundaryEdges = 0;
    int32 NonManifoldEdges = 0;
    int32 Components = 0;
    int32 Triangles = 0;
    double MaxV = 0.0;
};

FSweepClosedTestResult SweepClosedTest_Run(bool bRepeatFirstFrame)
{
    TStrongObjectPtr<UDynamicMesh> Mesh(NewObject<UDynamicMesh>(GetTransientPackage()));
    GeometryOps::FSweepParams Params;
    Params.Profile.Vertices = { FVector2D(10.0, -10.0), FVector2D(10.0, 10.0),
                                FVector2D(-10.0, 10.0), FVector2D(-10.0, -10.0) };
    Params.bUVWorld = true;
    Params.bClosed = true;
    // A 24-gon of radius 5 m in the XY plane; each frame's +X along the tangent (CCW).
    TArray<FTransform> Path;
    const int32 Count = SweepClosedTest_Frames + (bRepeatFirstFrame ? 1 : 0);
    for (int32 i = 0; i < Count; ++i)
    {
        const double Deg = 360.0 * (i % SweepClosedTest_Frames) / SweepClosedTest_Frames;
        const double Rad = FMath::DegreesToRadians(Deg);
        Path.Add(FTransform(FRotator(0, Deg + 90.0, 0),
            FVector(SweepClosedTest_Radius * FMath::Cos(Rad), SweepClosedTest_Radius * FMath::Sin(Rad), 0)));
    }
    GeometryOps::FSweepOutputs Out;
    GeometryOps::Sweep(Mesh.Get(), Params, GeometryOps::FSweepPath{ Path, 0.0f, false }, Out);

    FSweepClosedTestResult R;
    Mesh->ProcessMesh([&R](const UE::Geometry::FDynamicMesh3& ReadMesh)
    {
        R.bClosed = ReadMesh.IsClosed();
        R.Triangles = ReadMesh.TriangleCount();
        for (const int32 Eid : ReadMesh.EdgeIndicesItr())
        {
            if (ReadMesh.IsBoundaryEdge(Eid))
            {
                ++R.BoundaryEdges;
            }
        }
        for (const int32 Vid : ReadMesh.VertexIndicesItr())
        {
            // A vertex shared by two separate rings at the seam would be a bowtie.
            if (ReadMesh.IsBowtieVertex(Vid))
            {
                ++R.NonManifoldEdges;
            }
        }
        UE::Geometry::FMeshConnectedComponents Components(&ReadMesh);
        Components.FindConnectedTriangles();
        R.Components = Components.Num();
        const UE::Geometry::FDynamicMeshUVOverlay* UVs = ReadMesh.Attributes()->GetUVLayer(0);
        R.MaxV = -1e30;
        for (const int32 Tid : ReadMesh.TriangleIndicesItr())
        {
            const UE::Geometry::FIndex3i Elems = UVs->GetTriangle(Tid);
            for (int32 k = 0; k < 3; ++k)
            {
                R.MaxV = FMath::Max(R.MaxV, double(UVs->GetElement(Elems[k]).Y));
            }
        }
    });
    return R;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPwSweepClosedLoopTest,
    "PinWright.Model.SweepClosed.LoopIsOneWatertightComponent",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FPwSweepClosedLoopTest::RunTest(const FString& Parameters)
{
    // The swept 24-gon's perimeter, in metres: V at the seam ring.
    const double Perimeter = SweepClosedTest_Frames * 2.0 * SweepClosedTest_Radius
        * FMath::Sin(PI / SweepClosedTest_Frames) / 100.0;

    const FSweepClosedTestResult R = SweepClosedTest_Run(false);
    TestTrue(TEXT("closed: the ring is closed"), R.bClosed);
    TestEqual(TEXT("closed: no boundary edges at the seam"), R.BoundaryEdges, 0);
    TestEqual(TEXT("closed: no bowtie vertices"), R.NonManifoldEdges, 0);
    TestEqual(TEXT("closed: one connected component"), R.Components, 1);
    TestEqual(TEXT("closed: 4 sides x 24 spans x 2 triangles, no caps"), R.Triangles, 4 * SweepClosedTest_Frames * 2);
    TestEqual(TEXT("closed + uv_world: V at the seam is the circumference in metres"), R.MaxV, Perimeter, 1e-3);

    // A path that repeats its first frame at the end (the hand-closed spelling) gives the same ring.
    const FSweepClosedTestResult Repeated = SweepClosedTest_Run(true);
    TestTrue(TEXT("repeated first frame: still closed"), Repeated.bClosed);
    TestEqual(TEXT("repeated first frame: no zero-length seam span"), Repeated.Triangles, R.Triangles);
    TestEqual(TEXT("repeated first frame: one component"), Repeated.Components, 1);
    return true;
}
