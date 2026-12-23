// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

#include "CoreMinimal.h"
#include "ShaderCompiler.h"

namespace PinWrightMaterialTests
{
    // Restores the engine's shader-compilation switch on every exit path, including an early
    // return from a failed assertion. Leaving it set would silently disable shader compilation
    // for every test that runs after this one in the same editor.
    struct FScopedSkipShaderCompilation
    {
        bool bPreviouslySkipped = false;

        FScopedSkipShaderCompilation()
        {
            if (GShaderCompilingManager)
            {
                bPreviouslySkipped = GShaderCompilingManager->IsShaderCompilationSkipped();
                GShaderCompilingManager->SkipShaderCompilation(true);
            }
        }

        ~FScopedSkipShaderCompilation()
        {
            if (GShaderCompilingManager)
            {
                GShaderCompilingManager->SkipShaderCompilation(bPreviouslySkipped);
            }
        }

        bool IsActive() const
        {
            return GShaderCompilingManager && GShaderCompilingManager->IsShaderCompilationSkipped();
        }
    };
}
