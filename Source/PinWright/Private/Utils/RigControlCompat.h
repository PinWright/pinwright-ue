// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

#include "Compat/EngineVersionCompat.h"
#include "Rigs/RigHierarchy.h"
#include "Rigs/RigHierarchyElements.h"

// UE 5.9 deprecated FRigControlElement::Settings and stopped keeping it live: a control's settings
// now sit in the hierarchy (topology + per-storage data), and URigHierarchy::GetControls(bTraverse)
// was split into GetControlElements / GetControlsDepthFirst. These read the same values on every engine.

inline ERigControlType PwGetControlType(const FRigControlElement* Element)
{
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 9, 0)
    return Element->GetControlType();
#else
    return Element->Settings.ControlType;
#endif
}

// A combined copy of the control's settings (type, axis, limits, shape, display fields).
inline FRigControlSettings PwMakeControlSettings(const URigHierarchy* Hierarchy, const FRigControlElement* Element)
{
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 9, 0)
    return Hierarchy->MakeControlSettings(Element);
#else
    return Element->Settings;
#endif
}

inline TArray<FRigControlElement*> PwGetControls(const URigHierarchy* Hierarchy, bool bTraverse = false)
{
#if UE_VERSION_NEWER_THAN_OR_EQUAL(5, 9, 0)
    return bTraverse ? Hierarchy->GetControlsDepthFirst() : Hierarchy->GetControlElements();
#else
    return Hierarchy->GetControls(bTraverse);
#endif
}
