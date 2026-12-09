// Copyright (c) 2026 Alexander Penkin. MIT License.

// PwModelSdf.h - the `sdf` generator: an implicit solid built from signed-distance statements,
// sampled on a voxel lattice, meshed by marching cubes and optionally quadric-simplified.
//
// Grammar, semantics and diagnostics: docs/pwmodel-format.md "Implicit solids (`sdf`)".
// Decision record: docs/adr/0002-sdf-implicit-solid.md.
//
// The op table rows for the `sdf` context live here (AppendOpSpecs) so the statement vocabulary,
// the field-slot spellings the parser validates and the evaluator that reads them are one file.
#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"

#include "Handlers/Geometry/GeometryOps.h"
#include "Model/PwModelParser.h"

class UDynamicMesh;

namespace PwModelSdf
{
    // Rows for EPwModelOpContext::Sdf. The `sdf` generator row itself is a part op and is built
    // beside the other generators in PwModelParser.cpp.
    void AppendOpSpecs(TArray<FPwModelOpSpec>& Ops);

    // Appends the four spellings of one field slot (`<slot>`, `<slot>_plane`, `<slot>_points`,
    // `<slot>_grid`) to a parameter list.
    void AppendFieldParams(TArray<FPwModelParamSpec>& Params, const TCHAR* Slot, const TCHAR* Meaning);

    // Cross-parameter checks the per-parameter validator cannot make: one spelling per field
    // slot, the either/or groups, carve children, region and outline shape. Called by the parser
    // for the `sdf` part op and for every statement in the sdf context.
    using FErrorFn = TFunctionRef<void(const TCHAR* Code, int32 Line, int32 Column, FString Message)>;
    void Validate(const FPwOp& Op, EPwModelOpContext Context, FErrorFn Error);

    // Builds the mesh of one `sdf` op into Out (which is expected empty). SourcePath is the
    // document's path (project-relative or absolute, may be empty); relative `*_grid=` files
    // resolve against its directory.
    GeometryOps::FOpResult Generate(const FPwOp& Op, UDynamicMesh* Out, const FTransform& Local,
                                    const FString& SourcePath);
}
