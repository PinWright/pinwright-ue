// Copyright (c) 2026 Alexander Penkin. MIT License.

#pragma once

#include "CoreMinimal.h"

class UWidgetAnimation;

// Shared by widget.remove_animation_binding and widget.remove_widget (WidgetAnimationHandler.cpp).
namespace WidgetAnimationBindingRemoval
{
    // Every binding GUID in Animation that targets one of WidgetNames: UWidgetAnimation::AnimationBindings
    // entries (slot bindings are keyed by their content widget) plus MovieScene possessables named after
    // the widget. A duplicated or hand-edited animation can carry either half without the other, so
    // matching only one side leaves stale bindings behind.
    TArray<FGuid> CollectWidgetBindingGuids(UWidgetAnimation* Animation, const TSet<FName>& WidgetNames);

    // Removes each GUID's possessable (with its tracks), its AnimationBindings entries, and its references
    // in every MovieScene folder (UMovieScene::RemovePossessable leaves folders alone, and the engine then
    // warns on every load until a re-save). Modify()s the animation and MovieScene first so an enclosing
    // FScopedTransaction can undo it. Returns the number of folder references dropped.
    int32 RemoveAnimationBindings(UWidgetAnimation* Animation, const TArray<FGuid>& Guids);
}
