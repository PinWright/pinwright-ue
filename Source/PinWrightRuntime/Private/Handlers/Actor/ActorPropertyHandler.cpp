// Copyright (c) 2026 Alexander Penkin. MIT License.

// ActorPropertyHandler.cpp - Migrated from PinWright_ControlHandlers.cpp
// Handles actor.set_visibility, actor.apply_force, actor.set_collision,
// actor.add_tag, actor.remove_tag, actor.set_blueprint_variables,
// actor.attach, actor.detach,
// actor.create_snapshot, actor.restore_snapshot

#include "Handlers/HandlerRegistration.h"
#include "Handlers/HandlerContext.h"
#include "Handlers/ParamSpec.h"
#include "Handlers/ParamAliasUtils.h"
#include "PinWrightGlobals.h"
#include "PinWrightHelpers.h"
#include "PinWrightRuntimeSubsystem.h"
#include "Utils/ActorUtils.h"
#include "Handlers/Actor/ActorNameParamUtils.h"
#include "Dom/JsonObject.h"
#include "Compat/JsonKeyCompat.h"

#if WITH_EDITOR
#include "Editor.h"
#endif
#if WITH_EDITOR
#if __has_include("Subsystems/EditorActorSubsystem.h")
#include "Subsystems/EditorActorSubsystem.h"
#elif __has_include("EditorActorSubsystem.h")
#include "EditorActorSubsystem.h"
#endif
#endif
#include "Components/PrimitiveComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"

// ---- actor.set_visibility ----
REGISTER_RPC_HANDLER("actor.set_visibility", "actor", "Toggle whether an actor is hidden in the level. Also flips collision (visible=true enables collision, visible=false disables) and propagates the visibility flag to all primitive components, then marks the package dirty.",
    RPC_PARAMS(
        RPC_PARAM_REQ("actorName", "string", "Display label or name of the actor in the current level."),
        RPC_PARAM_OPT("visible", "boolean", "true (default) makes the actor visible and re-enables collision; false hides it and disables collision.")
    ))
{
  FString TargetName = Ctx.GetString(TEXT("actorName"));
  if (TargetName.IsEmpty()) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("actorName required"));
    return true;
  }

  bool bVisible = Ctx.GetBool(TEXT("visible"), true);

  // Resolve with an explicit ambiguity verdict: a label matching several actors must not
  // be reported as "not found", and must never silently pick one.
  AActor *Found = nullptr;
  if (!ActorNameParamUtils::ResolveActorOrSendError(Ctx, nullptr, TargetName, Found)) {
    return true;
  }

  Found->Modify();
  Found->SetActorHiddenInGame(!bVisible);
  Found->SetActorEnableCollision(bVisible);

  for (UActorComponent *Comp : Found->GetComponents()) {
    if (!Comp)
      continue;
    if (UPrimitiveComponent *Prim = Cast<UPrimitiveComponent>(Comp)) {
      Prim->SetVisibility(bVisible, true);
      Prim->SetHiddenInGame(!bVisible);
    }
  }

  Found->MarkComponentsRenderStateDirty();
  Found->MarkPackageDirty();

  const bool bIsHidden = Found->IsHidden();
  const bool bStateMatches = (bIsHidden == !bVisible);

  TSharedPtr<FJsonObject> Data = MakeShared<FJsonObject>();
  Data->SetBoolField(TEXT("visible"), !bIsHidden);
  Data->SetStringField(TEXT("actorName"), ActorNameParamUtils::ActorLabelOrName(Found));

  if (!bStateMatches) {
    Ctx.SendError(TEXT("VISIBILITY_MISMATCH"), TEXT("Failed to set actor visibility"));
    return true;
  }

  AddActorVerification(Data, Found);

  UE_LOG(LogPinWrightSubsystem, Display,
         TEXT("actor.set_visibility: Set visibility to %s for '%s'"),
         bVisible ? TEXT("True") : TEXT("False"), *ActorNameParamUtils::ActorLabelOrName(Found));
  Ctx.SendSuccess(Data);
  return true;
}

// ---- actor.apply_force ----
REGISTER_RPC_HANDLER("actor.apply_force", "actor", "Apply an instantaneous physics force (in unreal units, world space) to the actor's first primitive component. Auto-promotes mobility to Movable, enables collision, and turns on physics simulation if needed; fails if the static mesh has no collision body.",
    RPC_PARAMS(
        RPC_PARAM_REQ("actorName", "string", "Display label or name of the actor." ACTORNAME_COLLISION_STEER),
        RPC_PARAM_REQ("force", "object", "Force vector in world space as {x,y,z}; magnitude is in cm/s^2 * mass per UE physics convention.")
    ))
{
  FString TargetName = Ctx.GetString(TEXT("actorName"));
  FVector ForceVector = Ctx.GetVector(TEXT("force"), FVector::ZeroVector);

  // Resolve with an explicit ambiguity verdict: a label matching several actors must not
  // be reported as "not found", and must never silently pick one.
  AActor *Found = nullptr;
  if (!ActorNameParamUtils::ResolveActorOrSendError(Ctx, nullptr, TargetName, Found)) {
    return true;
  }

  UPrimitiveComponent *Prim =
      Found->FindComponentByClass<UPrimitiveComponent>();
  if (!Prim) {
    if (UStaticMeshComponent *SMC =
            Found->FindComponentByClass<UStaticMeshComponent>())
      Prim = SMC;
  }

  if (!Prim) {
    Ctx.SendError(TEXT("NO_COMPONENT"), TEXT("No component to apply force"));
    return true;
  }

  if (Prim->Mobility == EComponentMobility::Static)
    Prim->SetMobility(EComponentMobility::Movable);

  if (Prim->GetCollisionEnabled() == ECollisionEnabled::NoCollision) {
    Prim->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
  }

  if (UStaticMeshComponent *SMC = Cast<UStaticMeshComponent>(Prim)) {
    if (!SMC->GetStaticMesh()) {
      Ctx.SendError(TEXT("PHYSICS_FAILED"),
          TEXT("StaticMeshComponent has no StaticMesh assigned."));
      return true;
    }
    if (!SMC->GetStaticMesh()->GetBodySetup()) {
      Ctx.SendError(TEXT("PHYSICS_FAILED"),
          TEXT("StaticMesh has no collision geometry (BodySetup is null)."));
      return true;
    }
  }

  if (!Prim->IsSimulatingPhysics()) {
    Prim->SetSimulatePhysics(true);
    Prim->RecreatePhysicsState();
  }

  Prim->AddForce(ForceVector);
  Prim->WakeAllRigidBodies();
  Prim->MarkRenderStateDirty();

  const bool bIsSimulating = Prim->IsSimulatingPhysics();

  TSharedPtr<FJsonObject> Data = MakeShared<FJsonObject>();
  Data->SetBoolField(TEXT("simulating"), bIsSimulating);
  TArray<TSharedPtr<FJsonValue>> Applied;
  Applied.Add(MakeShared<FJsonValueNumber>(ForceVector.X));
  Applied.Add(MakeShared<FJsonValueNumber>(ForceVector.Y));
  Applied.Add(MakeShared<FJsonValueNumber>(ForceVector.Z));
  Data->SetArrayField(TEXT("applied"), Applied);
  Data->SetStringField(TEXT("actorName"), ActorNameParamUtils::ActorLabelOrName(Found));

  if (!bIsSimulating) {
    FString FailureReason = TEXT("Failed to enable physics simulation.");
    if (Prim->GetCollisionEnabled() == ECollisionEnabled::NoCollision) {
      FailureReason += TEXT(" Collision is disabled.");
    } else if (Prim->Mobility != EComponentMobility::Movable) {
      FailureReason += TEXT(" Component is not Movable.");
    }
    Ctx.SendError(TEXT("PHYSICS_FAILED"), FailureReason);
    return true;
  }

  AddActorVerification(Data, Found);

  UE_LOG(LogPinWrightSubsystem, Display,
         TEXT("actor.apply_force: Applied force to '%s'"), *ActorNameParamUtils::ActorLabelOrName(Found));
  Ctx.SendSuccess(Data);
  return true;
}

// ---- actor.set_collision ----
REGISTER_RPC_HANDLER("actor.set_collision", "actor", "Toggle collision on the actor's root primitive component between QueryAndPhysics (enabled) and NoCollision (disabled). Affects only the root; component-level collision channels are not touched. Refuses NO_COMPONENT, naming rootComponentClass and listing primitiveComponents, when the actor has no root or its root is not a primitive (e.g. a DefaultSceneRoot holding instanced mesh components). The response's collisionEnabled is read back off the written componentName, so it is false when actor-level collision is off (reported as actorEnableCollision; an enable that reads back false carries a warning).",
    RPC_PARAMS(
        ParamAliasUtils::MakeAliasParamSpec(TEXT("actorName"), TEXT("string"),
            TEXT("Display label or name of the actor (also accepts snake_case actor_name)."),
            /*bRequired=*/true, TArray<FString>({TEXT("actorName"), TEXT("actor_name")})),
        RPC_PARAM_OPT_ALIAS("collisionEnabled", "boolean", "true (default) sets QueryAndPhysics; false sets NoCollision. Snake_case alias collision_enabled also accepted.", "collision_enabled")
    ))
{
  FString ActorName = Ctx.GetStringFirstOf({TEXT("actorName"), TEXT("actor_name")});

  const bool bCollisionEnabled =
      Ctx.GetBoolFirstOf({TEXT("collisionEnabled"), TEXT("collision_enabled")}, true);

  if (ActorName.IsEmpty()) {
    Ctx.SendError(TEXT("MISSING_PARAM"), TEXT("actorName is required"));
    return true;
  }

  AActor* Actor = McpActorUtils::FindActorByName(nullptr, ActorName);
  if (!Actor) {
    Ctx.SendError(TEXT("ACTOR_NOT_FOUND"),
        FString::Printf(TEXT("Actor not found: %s"), *ActorName));
    return true;
  }

  // Only a primitive root has a collision setting to write. A missing or plain scene root
  // (DefaultSceneRoot, the wiki's HISM holder actors) used to fall through to a success that
  // echoed the request; refuse instead and name what the root is.
  // Raw "NO_COMPONENT" literal matches actor.apply_force: this file has not adopted the
  // ErrorCodes registry (B-set-collision-nonprimitive-root-silent-success).
  USceneComponent* RootComp = Actor->GetRootComponent();
  UPrimitiveComponent* PrimComp = Cast<UPrimitiveComponent>(RootComp);
  if (!PrimComp) {
    const FString RootClass = RootComp ? RootComp->GetClass()->GetName() : FString();
    // The primitives the caller can address instead, so the next call needs no
    // actor.get_components round-trip.
    TArray<UPrimitiveComponent*> Prims;
    Actor->GetComponents<UPrimitiveComponent>(Prims);
    TArray<TSharedPtr<FJsonValue>> PrimNames;
    for (const UPrimitiveComponent* Prim : Prims) {
      PrimNames.Add(MakeShared<FJsonValueString>(Prim->GetName()));
    }
    TSharedPtr<FJsonObject> ErrData = MakeShared<FJsonObject>();
    ErrData->SetStringField(TEXT("actorName"), ActorName);
    ErrData->SetStringField(TEXT("rootComponentClass"), RootClass);
    ErrData->SetArrayField(TEXT("primitiveComponents"), PrimNames);
    const TCHAR* Remedy = TEXT("Set it per component with actor.set_component_properties {actorName, componentName, properties:{BodyInstance:{CollisionEnabled:\"NoCollision\"}}} (or \"QueryAndPhysics\"); primitiveComponents lists the candidates. If it is empty, add one with actor.add_component first.");
    Ctx.SendError(TEXT("NO_COMPONENT"),
        RootComp
            ? FString::Printf(TEXT("Actor '%s' root component '%s' is a %s, not a primitive component, so it has no collision to set. Nothing was written. %s"),
                  *ActorName, *RootComp->GetName(), *RootClass, Remedy)
            : FString::Printf(TEXT("Actor '%s' has no root component, so there is no collision to set. Nothing was written. %s"),
                  *ActorName, Remedy),
        ErrData);
    return true;
  }

  PrimComp->SetCollisionEnabled(bCollisionEnabled ? ECollisionEnabled::QueryAndPhysics
                                                  : ECollisionEnabled::NoCollision);

  // Read back the effective state the engine uses (owner-checked), and say why when it
  // differs from the request: actor-level collision off reads NoCollision on every component.
  const bool bReadBack = PrimComp->GetCollisionEnabled() != ECollisionEnabled::NoCollision;
  const bool bActorEnableCollision = Actor->GetActorEnableCollision();
  TSharedPtr<FJsonObject> Data = MakeShared<FJsonObject>();
  Data->SetStringField(TEXT("actorName"), ActorName);
  Data->SetStringField(TEXT("componentName"), PrimComp->GetName());
  Data->SetBoolField(TEXT("collisionEnabled"), bReadBack);
  Data->SetBoolField(TEXT("actorEnableCollision"), bActorEnableCollision);
  TArray<TSharedPtr<FJsonValue>> Warnings;
  if (bReadBack != bCollisionEnabled) {
    Warnings.Add(MakeShared<FJsonValueString>(bActorEnableCollision
        ? FString::Printf(TEXT("Requested collisionEnabled=%s but '%s' reads back %s."),
              bCollisionEnabled ? TEXT("true") : TEXT("false"), *PrimComp->GetName(),
              bReadBack ? TEXT("true") : TEXT("false"))
        : FString::Printf(TEXT("Requested collisionEnabled=true but actor-level collision is off (bActorEnableCollision=false), so '%s' has no effective collision. Its own setting reads %s and takes effect once actor collision is re-enabled."),
              *PrimComp->GetName(),
              PrimComp->BodyInstance.GetCollisionEnabled(/*bCheckOwner=*/false) != ECollisionEnabled::NoCollision
                  ? TEXT("enabled") : TEXT("disabled"))));
  }
  if (Warnings.Num() > 0) {
    Data->SetArrayField(TEXT("warnings"), Warnings);
  }
  Ctx.SendSuccess(Data);
  return true;
}

// ---- actor.add_tag ----
REGISTER_RPC_HANDLER("actor.add_tag", "actor", "Add an FName tag to the actor's Tags array (idempotent — adding an existing tag is a no-op and reports wasPresent=true).",
    RPC_PARAMS(
        RPC_PARAM_REQ("actorName", "string", "Display label or name of the actor." ACTORNAME_COLLISION_STEER),
        RPC_PARAM_REQ("tag", "string", "Tag string converted to FName; case-sensitive on lookup.")
    ))
{
  FString TargetName = Ctx.GetString(TEXT("actorName"));
  FString TagValue = Ctx.GetString(TEXT("tag"));
  if (TargetName.IsEmpty() || TagValue.IsEmpty()) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("actorName and tag required"));
    return true;
  }

  // Resolve with an explicit ambiguity verdict: a label matching several actors must not
  // be reported as "not found", and must never silently pick one.
  AActor *Found = nullptr;
  if (!ActorNameParamUtils::ResolveActorOrSendError(Ctx, nullptr, TargetName, Found)) {
    return true;
  }

  const FName TagName(*TagValue);
  const bool bAlreadyHad = Found->Tags.Contains(TagName);

  Found->Modify();
  Found->Tags.AddUnique(TagName);
  Found->MarkPackageDirty();

  TSharedPtr<FJsonObject> Data = MakeShared<FJsonObject>();
  Data->SetBoolField(TEXT("wasPresent"), bAlreadyHad);
  Data->SetStringField(TEXT("actorName"), ActorNameParamUtils::ActorLabelOrName(Found));
  Data->SetStringField(TEXT("tag"), TagName.ToString());

  AddActorVerification(Data, Found);

  UE_LOG(LogPinWrightSubsystem, Display,
         TEXT("actor.add_tag: Added tag '%s' to '%s'"), *TagName.ToString(),
         *ActorNameParamUtils::ActorLabelOrName(Found));
  Ctx.SendSuccess(Data);
  return true;
}

// ---- actor.remove_tag ----
REGISTER_RPC_HANDLER("actor.remove_tag", "actor", "Remove an FName tag from the actor's Tags array. Idempotent — removing an absent tag returns success with wasPresent=false.",
    RPC_PARAMS(
        RPC_PARAM_REQ("actorName", "string", "Display label or name of the actor." ACTORNAME_COLLISION_STEER),
        RPC_PARAM_REQ("tag", "string", "Tag string to remove; case-sensitive match against existing FName tags.")
    ))
{
  FString TargetName = Ctx.GetString(TEXT("actorName"));
  FString TagValue = Ctx.GetString(TEXT("tag"));
  if (TargetName.IsEmpty() || TagValue.IsEmpty()) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("actorName and tag required"));
    return true;
  }

  // Resolve with an explicit ambiguity verdict: a label matching several actors must not
  // be reported as "not found", and must never silently pick one.
  AActor *Found = nullptr;
  if (!ActorNameParamUtils::ResolveActorOrSendError(Ctx, nullptr, TargetName, Found)) {
    return true;
  }

  const FName TagName(*TagValue);
  if (!Found->Tags.Contains(TagName)) {
    // Idempotent success
    TSharedPtr<FJsonObject> Resp = MakeShared<FJsonObject>();
    Resp->SetBoolField(TEXT("success"), true);
    Resp->SetBoolField(TEXT("wasPresent"), false);
    Resp->SetStringField(TEXT("actorName"), ActorNameParamUtils::ActorLabelOrName(Found));
    Resp->SetStringField(TEXT("tag"), TagValue);
    Ctx.SendSuccess(Resp);
    return true;
  }

  Found->Modify();
  Found->Tags.Remove(TagName);
  Found->MarkPackageDirty();

  TSharedPtr<FJsonObject> Data = MakeShared<FJsonObject>();
  Data->SetBoolField(TEXT("wasPresent"), true);
  Data->SetStringField(TEXT("actorName"), ActorNameParamUtils::ActorLabelOrName(Found));
  Data->SetStringField(TEXT("tag"), TagValue);

  AddActorVerification(Data, Found);

  UE_LOG(LogPinWrightSubsystem, Display,
         TEXT("actor.remove_tag: Removed tag '%s' from '%s'"), *TagValue,
         *ActorNameParamUtils::ActorLabelOrName(Found));
  Ctx.SendSuccess(Data);
  return true;
}

// ---- actor.set_blueprint_variables ----
REGISTER_RPC_HANDLER("actor.set_blueprint_variables", "actor", "Set one or more Blueprint UPROPERTY values on a placed actor instance (level instance, not the BP class default). Reports per-variable Applied / Warnings; use blueprint.set_default to mutate the class default instead. On an editor-world actor the construction script reruns once after the writes (rerunConstruction, default true there), so a Blueprint whose look is built in its construction script (a sky, a procedural prop) refreshes; constructionRerun reports whether it ran. Construction-built components are destroyed and rebuilt by that rerun.",
    RPC_PARAMS(
        RPC_PARAM_REQ("actorName", "string", "Display label or name of the actor instance in the level."),
        RPC_PARAM_REQ("variables", "object", "Object whose keys are property names (FName-matched on the actor's class) and values are JSON-encoded property values."),
        RPC_PARAM_OPT("rerunConstruction", "boolean", "Rerun the actor's construction script once after the writes. Default true for an editor-world actor, false in PIE and game worlds, where true is refused (a running game's actor is not reconstructed).")
    ))
{
  auto* Subsystem = Ctx.GetSubsystem();
  const auto& Payload = Ctx.GetRawPayload();

  FString TargetName = Ctx.GetString(TEXT("actorName"));
  if (TargetName.IsEmpty()) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("actorName required"));
    return true;
  }

  const TSharedPtr<FJsonObject> *VariablesPtr = nullptr;
  if (!(Payload->TryGetObjectField(TEXT("variables"), VariablesPtr) &&
        VariablesPtr && VariablesPtr->IsValid())) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("variables object required"));
    return true;
  }

  // Resolve with an explicit ambiguity verdict: a label matching several actors must not
  // be reported as "not found", and must never silently pick one.
  AActor *Found = nullptr;
  if (!ActorNameParamUtils::ResolveActorOrSendError(Ctx, nullptr, TargetName, Found)) {
    return true;
  }

  // Construction reruns are an editor-world operation: in PIE or a game process the engine never
  // reconstructs a live actor, and doing it would rebuild components under running gameplay.
  const UWorld *ActorWorld = Found->GetWorld();
  const bool bEditorWorld = ActorWorld && ActorWorld->WorldType == EWorldType::Editor;
  const bool bRerunConstruction = Ctx.GetBool(TEXT("rerunConstruction"), bEditorWorld);
  if (bRerunConstruction && !bEditorWorld) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"),
                  FString::Printf(TEXT("rerunConstruction applies to editor-world actors only; '%s' is in a PIE or game world. Omit it or pass false."),
                                  *TargetName));
    return true;
  }

  UClass *ActorClass = Found->GetClass();
  Found->Modify();
  TArray<FString> Applied;
  TArray<FString> Warnings;

  for (const auto &Pair : (*VariablesPtr)->Values) {
    FProperty *Property = ActorClass->FindPropertyByName(*Pair.Key);
    if (!Property) {
      Warnings.Add(FString::Printf(TEXT("Property not found: %s"), *Pair.Key));
      continue;
    }

    FString ApplyError;
    if (ApplyJsonValueToProperty(Found, Property, Pair.Value, ApplyError))
      Applied.Add(EARGCompat::JsonKeyToString(Pair.Key));
    else
      Warnings.Add(FString::Printf(TEXT("Failed to set %s: %s"), *Pair.Key,
                                   *ApplyError));
  }

  // One rerun after every write, not one per property. AActor::RerunConstructionScripts is a
  // no-op for a class with no Blueprint in its hierarchy, so constructionRerun is true only for a
  // Blueprint-generated class.
  bool bConstructionRerun = false;
#if WITH_EDITOR
  if (bRerunConstruction && Applied.Num() > 0 &&
      Cast<UBlueprintGeneratedClass>(ActorClass) != nullptr) {
    Found->RerunConstructionScripts();
    bConstructionRerun = true;
  }
#endif

  Found->MarkComponentsRenderStateDirty();
  Found->MarkPackageDirty();

  TSharedPtr<FJsonObject> Data = MakeShared<FJsonObject>();
  Data->SetBoolField(TEXT("constructionRerun"), bConstructionRerun);
  if (Applied.Num() > 0) {
    TArray<TSharedPtr<FJsonValue>> AppliedArray;
    for (const FString &Name : Applied)
      AppliedArray.Add(MakeShared<FJsonValueString>(Name));
    Data->SetArrayField(TEXT("updated"), AppliedArray);
  }

  if (Warnings.Num() > 0) {
    TArray<TSharedPtr<FJsonValue>> WarnArray;
    for (const FString &Warning : Warnings)
      WarnArray.Add(MakeShared<FJsonValueString>(Warning));
    Data->SetArrayField(TEXT("warnings"), WarnArray);
  }

  Ctx.SendSuccess(Data);
  return true;
}

// ---- actor.attach ----
REGISTER_RPC_HANDLER("actor.attach", "actor", "Attach one actor to another using KeepWorldTransform (child stays at its current world location after attachment) and set the parent as the child's owner. Rejects self-attach; both actors must have a root component.",
    RPC_PARAMS(
        RPC_PARAM_REQ("childActor", "string", "Display label or name of the actor that becomes the attached child."),
        RPC_PARAM_REQ("parentActor", "string", "Display label or name of the actor that becomes the attachment parent.")
    ))
{
  FString ChildName = Ctx.GetString(TEXT("childActor"));
  FString ParentName = Ctx.GetString(TEXT("parentActor"));
  if (ChildName.IsEmpty() || ParentName.IsEmpty()) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("childActor and parentActor required"));
    return true;
  }

  AActor *Child = McpActorUtils::FindActorByName(nullptr, ChildName);
  AActor *Parent = McpActorUtils::FindActorByName(nullptr, ParentName);
  if (!Child || !Parent) {
    Ctx.SendError(TEXT("ACTOR_NOT_FOUND"), TEXT("Child or parent actor not found"));
    return true;
  }

  if (Child == Parent) {
    Ctx.SendError(TEXT("CYCLE_DETECTED"), TEXT("Cannot attach actor to itself"));
    return true;
  }

  USceneComponent *ChildRoot = Child->GetRootComponent();
  USceneComponent *ParentRoot = Parent->GetRootComponent();
  if (!ChildRoot || !ParentRoot) {
    Ctx.SendError(TEXT("ROOT_MISSING"), TEXT("Actor missing root component"));
    return true;
  }

  Child->Modify();
  ChildRoot->Modify();
  ChildRoot->AttachToComponent(ParentRoot,
                               FAttachmentTransformRules::KeepWorldTransform);
  Child->SetOwner(Parent);
  Child->MarkPackageDirty();
  Parent->MarkPackageDirty();

  bool bAttached = false;
  if (Child->GetRootComponent() &&
      Child->GetRootComponent()->GetAttachParent() == ParentRoot) {
    bAttached = true;
  }

  TSharedPtr<FJsonObject> Data = MakeShared<FJsonObject>();
  Data->SetStringField(TEXT("child"), ActorNameParamUtils::ActorLabelOrName(Child));
  Data->SetStringField(TEXT("parent"), ActorNameParamUtils::ActorLabelOrName(Parent));
  Data->SetBoolField(TEXT("attached"), bAttached);

  if (!bAttached) {
    Ctx.SendError(TEXT("ATTACH_FAILED"), TEXT("Failed to attach actor"));
    return true;
  }

  AddActorVerification(Data, Child);

  UE_LOG(LogPinWrightSubsystem, Display,
         TEXT("actor.attach: Attached '%s' to '%s'"), *ActorNameParamUtils::ActorLabelOrName(Child),
         *ActorNameParamUtils::ActorLabelOrName(Parent));
  Ctx.SendSuccess(Data);
  return true;
}

// ---- actor.detach ----
REGISTER_RPC_HANDLER("actor.detach", "actor", "Detach an actor from its current parent using KeepWorldTransform (the actor stays at its current world location) and clears its owner. No-op success if already unattached.",
    RPC_PARAMS(
        RPC_PARAM_REQ("actorName", "string", "Display label or name of the actor to detach.")
    ))
{
  FString TargetName = Ctx.GetString(TEXT("actorName"));
  if (TargetName.IsEmpty()) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("actorName required"));
    return true;
  }

  // Resolve with an explicit ambiguity verdict: a label matching several actors must not
  // be reported as "not found", and must never silently pick one.
  AActor *Found = nullptr;
  if (!ActorNameParamUtils::ResolveActorOrSendError(Ctx, nullptr, TargetName, Found)) {
    return true;
  }

  USceneComponent *RootComp = Found->GetRootComponent();
  if (!RootComp || !RootComp->GetAttachParent()) {
    TSharedPtr<FJsonObject> Resp = MakeShared<FJsonObject>();
    Resp->SetBoolField(TEXT("success"), true);
    Resp->SetStringField(TEXT("actorName"), ActorNameParamUtils::ActorLabelOrName(Found));
    Resp->SetStringField(TEXT("note"), TEXT("Actor was not attached"));
    Ctx.SendSuccess(Resp);
    return true;
  }

  Found->Modify();
  RootComp->Modify();
  RootComp->DetachFromComponent(FDetachmentTransformRules::KeepWorldTransform);
  Found->SetOwner(nullptr);
  Found->MarkPackageDirty();

  const bool bDetached = (RootComp->GetAttachParent() == nullptr);

  TSharedPtr<FJsonObject> Data = MakeShared<FJsonObject>();
  Data->SetStringField(TEXT("actorName"), ActorNameParamUtils::ActorLabelOrName(Found));
  Data->SetBoolField(TEXT("detached"), bDetached);

  if (!bDetached) {
    Ctx.SendError(TEXT("DETACH_FAILED"), TEXT("Failed to detach actor"));
    return true;
  }

  AddActorVerification(Data, Found);

  UE_LOG(LogPinWrightSubsystem, Display,
         TEXT("actor.detach: Detached '%s'"), *ActorNameParamUtils::ActorLabelOrName(Found));
  Ctx.SendSuccess(Data);
  return true;
}

// ---- actor.create_snapshot ----
REGISTER_RPC_HANDLER("actor.create_snapshot", "actor", "Save the actor's current FTransform (location, rotation, scale) to a named in-memory snapshot keyed by ActorPath::SnapshotName. Snapshots persist for the editor session only and are lost on shutdown.",
    RPC_PARAMS(
        RPC_PARAM_REQ("actorName", "string", "Display label or name of the actor whose transform is being captured."),
        RPC_PARAM_REQ("snapshotName", "string", "Identifier for this snapshot; later passed to actor.restore_snapshot. Reusing the name overwrites the prior capture.")
    ))
{
  FString TargetName = Ctx.GetString(TEXT("actorName"));
  if (TargetName.IsEmpty()) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("actorName required"));
    return true;
  }

  FString SnapshotName = Ctx.GetString(TEXT("snapshotName"));
  if (SnapshotName.IsEmpty()) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("snapshotName required"));
    return true;
  }

  // Resolve with an explicit ambiguity verdict: a label matching several actors must not
  // be reported as "not found", and must never silently pick one.
  AActor *Found = nullptr;
  if (!ActorNameParamUtils::ResolveActorOrSendError(Ctx, nullptr, TargetName, Found)) {
    return true;
  }

  const FString SnapshotKey =
      FString::Printf(TEXT("%s::%s"), *Found->GetPathName(), *SnapshotName);
  FPluginState::Get().CachedActorSnapshots().Add(SnapshotKey, Found->GetActorTransform());

  TSharedPtr<FJsonObject> Data = MakeShared<FJsonObject>();
  Data->SetStringField(TEXT("snapshotName"), SnapshotName);
  Data->SetStringField(TEXT("actorName"), ActorNameParamUtils::ActorLabelOrName(Found));
  Ctx.SendSuccess(Data);
  return true;
}

// ---- actor.restore_snapshot ----
REGISTER_RPC_HANDLER("actor.restore_snapshot", "actor", "Restore an actor to the FTransform previously captured by actor.create_snapshot for that actor + snapshot name. Errors with SNAPSHOT_NOT_FOUND if the named snapshot does not exist for this actor.",
    RPC_PARAMS(
        RPC_PARAM_REQ("actorName", "string", "Display label or name of the actor to restore."),
        RPC_PARAM_REQ("snapshotName", "string", "Snapshot identifier previously passed to actor.create_snapshot for this same actor.")
    ))
{
  FString TargetName = Ctx.GetString(TEXT("actorName"));
  if (TargetName.IsEmpty()) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("actorName required"));
    return true;
  }

  FString SnapshotName = Ctx.GetString(TEXT("snapshotName"));
  if (SnapshotName.IsEmpty()) {
    Ctx.SendError(TEXT("INVALID_ARGUMENT"), TEXT("snapshotName required"));
    return true;
  }

  // Resolve with an explicit ambiguity verdict: a label matching several actors must not
  // be reported as "not found", and must never silently pick one.
  AActor *Found = nullptr;
  if (!ActorNameParamUtils::ResolveActorOrSendError(Ctx, nullptr, TargetName, Found)) {
    return true;
  }

  const FString SnapshotKey =
      FString::Printf(TEXT("%s::%s"), *Found->GetPathName(), *SnapshotName);
  if (!FPluginState::Get().CachedActorSnapshots().Contains(SnapshotKey)) {
    Ctx.SendError(TEXT("SNAPSHOT_NOT_FOUND"), TEXT("Snapshot not found"));
    return true;
  }

  const FTransform &SavedTransform = FPluginState::Get().CachedActorSnapshots()[SnapshotKey];
  Found->Modify();
  Found->SetActorTransform(SavedTransform);
  Found->MarkComponentsRenderStateDirty();
  Found->MarkPackageDirty();

  TSharedPtr<FJsonObject> Data = MakeShared<FJsonObject>();
  Data->SetStringField(TEXT("snapshotName"), SnapshotName);
  Data->SetStringField(TEXT("actorName"), ActorNameParamUtils::ActorLabelOrName(Found));
  Ctx.SendSuccess(Data);
  return true;
}
