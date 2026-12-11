// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "Handlers/HandlerRegistration.h"
#include "Dispatch/SafePoint.h"
#include "Dispatch/WorldPrecondition.h"

namespace
{
    bool IsReadOnlySafePointProbe(const FString& Method)
    {
        // These entries are deliberately tick-gated because their analysis
        // stack is unsafe, but they do not mutate a world or project asset.
        static const TSet<FString> ReadOnlyMethods =
        {
            TEXT("audio.analysis.analyze"),
            TEXT("audio.analysis.audit_folder"),
            TEXT("audio.analysis.compare"),
            TEXT("audio.analysis.decompose"),
            TEXT("audio.analysis.to_recipe")
        };
        return ReadOnlyMethods.Contains(Method);
    }

    // pinwright.PinWright.query (Epic's ToolsetRegistry, read access) runs only the methods
    // named here; every other method, each new one included, is refused with NOT_READ_ONLY.
    // An entry is a REGISTERED method whose handler body and helpers were read and found to
    // change no asset, package, actor, component, setting or config. Also listed, by decision:
    // screenshots and captures (a private preview world or render target, gone before the call
    // returns), selection changes, viewport camera and view-mode changes, file exports confined
    // to Saved/, jobs that only read, and diagnostics (profiling, traces, stat overlays). Never
    // listed: a method that runs caller code or console text, starts PIE, injects input, runs
    // tests, drives editor UI or Sequencer playback, plays sound or draws debug shapes, keeps
    // plugin session state, builds a transient preview that is not a capture, or writes a file
    // the caller can place outside Saved/. When in doubt, leave a method out.
    //
    // This is not the inverse of bMutating, which is the expectWorld guard's flag: a capture
    // that is tick-unsafe is both. A misspelt entry marks nothing, which
    // PinWright.infra.auto_registration.ReadOnlyTableNamesRegisteredMethods guards.
    const TCHAR* const GReadOnlyMethodNames[] =
    {
        TEXT("actor.describe"),
        TEXT("actor.export"),
        TEXT("actor.find_by_class"),
        TEXT("actor.find_by_name"),
        TEXT("actor.find_by_tag"),
        TEXT("actor.get"),
        TEXT("actor.get_bounding_box"),
        TEXT("actor.get_component_property"),
        TEXT("actor.get_components"),
        TEXT("actor.get_instances"),
        TEXT("actor.get_transform"),
        TEXT("actor.list"),
        TEXT("actor.select"),
        TEXT("ai.get_ai_info"),
        TEXT("ai.get_runtime_state"),
        TEXT("anim.decompile_agir"),
        TEXT("anim.describe_ops"),
        TEXT("anim.validate"),
        TEXT("animation.authoring.get_animation_info"),
        TEXT("animation.authoring.get_curve_keys"),
        TEXT("animation.authoring.list_curves"),
        TEXT("animation.authoring.list_notifies"),
        TEXT("animation.authoring.list_sync_markers"),
        TEXT("animation.check_morph_curves"),
        TEXT("animation.describe_sequence"),
        TEXT("animation.get_live_pose"),
        TEXT("animation.list_graph_nodes"),
        TEXT("animation.measure_motion"),
        TEXT("animation.search_graph_nodes"),
        TEXT("asset.check_closure"),
        TEXT("asset.dependencies"),
        TEXT("asset.exists"),
        TEXT("asset.find_by_tag"),
        TEXT("asset.find_objects_by_tag"),
        TEXT("asset.get"),
        TEXT("asset.get_asset_graph"),
        TEXT("asset.get_dependencies"),
        TEXT("asset.get_dependencies_classified"),
        TEXT("asset.get_material_stats"),
        TEXT("asset.get_metadata"),
        TEXT("asset.is_dirty"),
        TEXT("asset.list"),
        TEXT("asset.list_material_instances"),
        TEXT("asset.map_references"),
        TEXT("asset.references"),
        TEXT("asset.search"),
        TEXT("asset.search_assets"),
        TEXT("asset.validate"),
        TEXT("audio.analysis.audit_folder"),
        TEXT("audio.analysis.compare"),
        TEXT("audio.analysis.decompose"),
        TEXT("audio.analysis.to_recipe"),
        TEXT("audio.authoring.decompile_metasound"),
        TEXT("audio.authoring.decompile_sound_cue"),
        TEXT("audio.authoring.describe_attenuation"),
        TEXT("audio.authoring.describe_dialogue_voice"),
        TEXT("audio.authoring.describe_dialogue_wave"),
        TEXT("audio.authoring.describe_metasound"),
        TEXT("audio.authoring.describe_sound_class"),
        TEXT("audio.authoring.describe_sound_cue"),
        TEXT("audio.authoring.describe_sound_mix"),
        TEXT("audio.authoring.describe_sound_wave"),
        TEXT("audio.authoring.get_audio_info"),
        TEXT("audio.authoring.list_metasound_interfaces"),
        TEXT("audio.authoring.search_metasound_nodes"),
        TEXT("audio.authoring.validate_metasound"),
        TEXT("audio.list_active_sounds"),
        TEXT("audio.music.describe_schema"),
        TEXT("audio.synth.describe_schema"),
        TEXT("audio.synth.get_recipe"),
        TEXT("audio.synth.list_candidates"),
        TEXT("behavior_tree.decompile"),
        TEXT("blueprint.build_api_index"),
        TEXT("blueprint.exists"),
        TEXT("blueprint.get"),
        TEXT("blueprint.get_node_connections"),
        TEXT("blueprint.graph.find_node_types"),
        TEXT("blueprint.graph.find_nodes"),
        TEXT("blueprint.graph.find_orphaned_nodes"),
        TEXT("blueprint.graph.get_execution_flow"),
        TEXT("blueprint.graph.get_graph_connections"),
        TEXT("blueprint.graph.get_graph_details"),
        TEXT("blueprint.graph.get_node_details"),
        TEXT("blueprint.graph.get_node_details_batch"),
        TEXT("blueprint.graph.get_node_type_pins"),
        TEXT("blueprint.graph.get_nodes"),
        TEXT("blueprint.graph.get_pin_details"),
        TEXT("blueprint.graph.get_pin_details_batch"),
        TEXT("blueprint.graph.list_graphs"),
        TEXT("blueprint.graph.list_node_types"),
        TEXT("blueprint.inspect"),
        TEXT("blueprint.list"),
        TEXT("blueprint.list_struct_fields"),
        TEXT("blueprint.probe_handle"),
        TEXT("blueprint.references"),
        TEXT("blueprint.scs.get"),
        TEXT("blueprint.search"),
        TEXT("blueprint.search_api"),
        TEXT("camera.frame_actor"),
        TEXT("camera.orbit_shots"),
        TEXT("character.get_character_info"),
        TEXT("container.array.get"),
        TEXT("container.map.get"),
        TEXT("container.map.get_keys"),
        TEXT("container.map.has_key"),
        TEXT("container.set.contains"),
        TEXT("controlrig.decompile_crir"),
        TEXT("data_table.list_rows"),
        TEXT("drive.events_since"),
        TEXT("drive.list_windows"),
        TEXT("editor.focus_actor"),
        TEXT("editor.get_content_browser_path"),
        TEXT("editor.get_content_browser_selection"),
        TEXT("editor.get_selected_graph_nodes"),
        TEXT("editor.jump_to_bookmark"),
        TEXT("editor.list_dirty_packages"),
        TEXT("editor.pie_status"),
        TEXT("editor.screenshot"),
        TEXT("editor.screenshot_window"),
        TEXT("editor.set_camera"),
        TEXT("editor.set_game_view"),
        TEXT("editor.set_view_mode"),
        TEXT("editor.set_viewport_realtime"),
        TEXT("editor.standalone_status"),
        TEXT("editor.status"),
        TEXT("editor.undo_history"),
        TEXT("effect.list_debug_shapes"),
        TEXT("foliage.get_instances"),
        TEXT("game_features.list"),
        TEXT("game_framework.get_game_framework_info"),
        TEXT("gameplay_tags.find_referencers"),
        TEXT("gameplay_tags.list"),
        TEXT("gas.get_gas_info"),
        TEXT("geometry.audit_skeletal_animation_floating"),
        TEXT("geometry.audit_static_meshes"),
        TEXT("geometry.check_health"),
        TEXT("geometry.get_mesh_info"),
        TEXT("geometry.get_vertex_position"),
        TEXT("geometry.measure"),
        TEXT("input.get_input_info"),
        TEXT("insights.get_trace_path"),
        TEXT("insights.start_session"),
        TEXT("insights.stop_session"),
        TEXT("interaction.get_interaction_info"),
        TEXT("landscape.audit_shape"),
        TEXT("landscape.get_heights"),
        TEXT("level.audit"),
        TEXT("level.describe_offline"),
        TEXT("level.get_actors"),
        TEXT("level.get_bounds"),
        TEXT("level.get_info"),
        TEXT("level.get_lighting_scenarios"),
        TEXT("level.list"),
        TEXT("level.structure.get_level_structure_info"),
        TEXT("lighting.list_light_types"),
        TEXT("material.audit"),
        TEXT("material.authoring.get_material_info"),
        TEXT("material.authoring.get_material_instance_info"),
        TEXT("material.authoring.get_material_node_details"),
        TEXT("material.authoring.get_parameter_collection_info"),
        TEXT("material.decompile_mgir"),
        TEXT("material.graph.get_node_details"),
        TEXT("material.graph.list_expression_types"),
        TEXT("material.graph.search_expression_types"),
        TEXT("model.clearance"),
        TEXT("model.describe_ops"),
        TEXT("model.intersect"),
        TEXT("model.validate"),
        TEXT("mrq.list_jobs"),
        TEXT("mrq.list_presets"),
        TEXT("navigation.get_navigation_info"),
        TEXT("networking.check_has_authority"),
        TEXT("networking.check_is_locally_controlled"),
        TEXT("networking.get_networking_info"),
        TEXT("niagara.audit_level"),
        TEXT("niagara.compile_status"),
        TEXT("niagara.decompile_model"),
        TEXT("niagara.decompile_nir"),
        TEXT("niagara.get_curve_keys"),
        TEXT("niagara.graph.get"),
        TEXT("niagara.graph.list_node_types"),
        TEXT("niagara.graph.search_ops"),
        TEXT("niagara.inspect"),
        TEXT("niagara.list_orphan_data_interfaces"),
        TEXT("niagara.search_modules"),
        TEXT("niagara.validate"),
        TEXT("pcg.decompile"),
        TEXT("pcg.inspect"),
        TEXT("pcg.list_graph_parameters"),
        TEXT("performance.generate_memory_report"),
        TEXT("performance.show_fps"),
        TEXT("performance.show_stats"),
        TEXT("performance.start_profiling"),
        TEXT("performance.stop_profiling"),
        TEXT("physics.get_project_settings"),
        TEXT("pipeline.get_status"),
        TEXT("property.get"),
        TEXT("property.list"),
        TEXT("recorder.describe_session"),
        TEXT("recorder.find_events"),
        TEXT("recorder.get_series"),
        TEXT("recorder.get_state"),
        TEXT("recorder.list_segments"),
        TEXT("recorder.list_sessions"),
        TEXT("recorder.summarize_change"),
        TEXT("render.capture_actor_preview"),
        TEXT("render.capture_animation_preview"),
        TEXT("render.capture_annotated"),
        TEXT("render.capture_asset_preview"),
        TEXT("render.capture_mesh"),
        TEXT("render.capture_open_level"),
        TEXT("render.detect_z_fighting"),
        TEXT("rendering.get_project_settings"),
        TEXT("sequencer.get_binding_transform"),
        TEXT("sequencer.get_bindings"),
        TEXT("sequencer.get_camera_cut_track"),
        TEXT("sequencer.get_control_value"),
        TEXT("sequencer.get_properties"),
        TEXT("sequencer.list_controls"),
        TEXT("sequencer.list_sections"),
        TEXT("sequencer.list_track_types"),
        TEXT("sequencer.list_tracks"),
        TEXT("sequencer.measure_motion"),
        TEXT("session.get_sessions_info"),
        TEXT("skeleton.audit_skin_weights"),
        TEXT("skeleton.describe_mesh"),
        TEXT("skeleton.describe_ops"),
        TEXT("skeleton.describe_skin_weights"),
        TEXT("skeleton.get_bone_transform"),
        TEXT("skeleton.get_info"),
        TEXT("skeleton.get_physics_asset_info"),
        TEXT("skeleton.list_bones"),
        TEXT("skeleton.list_morph_targets"),
        TEXT("skeleton.list_physics_bodies"),
        TEXT("skeleton.list_sockets"),
        TEXT("skeleton.list_virtual_bones"),
        TEXT("skeleton.validate"),
        TEXT("source_control.get_provider"),
        TEXT("source_control.log"),
        TEXT("source_control.status"),
        TEXT("spatial.find_clear_placement"),
        TEXT("spatial.measure_distance"),
        TEXT("spatial.measure_overlap"),
        TEXT("spatial.raycast"),
        TEXT("spatial.raycast_screen"),
        TEXT("spatial.scatter_layout"),
        TEXT("spatial.verify_grounding"),
        TEXT("spatial.verify_placement"),
        TEXT("spline.get_splines_info"),
        TEXT("static_mesh.describe"),
        TEXT("system.console.search"),
        TEXT("system.identity"),
        TEXT("system.inspect.find_by_class"),
        TEXT("system.inspect.find_by_tag"),
        TEXT("system.inspect.find_objects_by_class"),
        TEXT("system.inspect.get_game_instance"),
        TEXT("system.inspect.get_game_mode"),
        TEXT("system.inspect.get_game_state"),
        TEXT("system.inspect.get_local_players"),
        TEXT("system.inspect.get_player_controllers"),
        TEXT("system.inspect.get_player_states"),
        TEXT("system.inspect.get_selected_actors"),
        TEXT("system.inspect.get_viewport_info"),
        TEXT("system.inspect.inspect_class"),
        TEXT("system.inspect.inspect_object"),
        TEXT("system.inspect.list_actor_classes"),
        TEXT("system.inspect.list_actor_tags"),
        TEXT("system.inspect.list_objects"),
        TEXT("system.inspect.list_subsystems"),
        TEXT("system.inspect.search_classes"),
        TEXT("system.job_list"),
        TEXT("system.job_status"),
        TEXT("system.live_coding_status"),
        TEXT("texture.describe"),
        TEXT("texture.get_pixel_stats"),
        TEXT("texture.get_texture_info"),
        TEXT("toolset.describe"),
        TEXT("toolset.list"),
        TEXT("ui.get_active_widget"),
        TEXT("ui.list_stack_widgets"),
        TEXT("volume.get_volumes_info"),
        TEXT("widget.export_animations_json"),
        TEXT("widget.get_animation_info"),
        TEXT("widget.get_animation_section_ranges"),
        TEXT("widget.get_class_properties"),
        TEXT("widget.get_designer_visibility"),
        TEXT("widget.screenshot_designer")
    };

    const TSet<FString>& ReadOnlyMethodSet()
    {
        static const TSet<FString> Methods(FAutoRegisterHandler::GetReadOnlyMethods());
        return Methods;
    }
}

TArray<FHandlerRegistration>& FAutoRegisterHandler::GetPendingRegistrations()
{
    // Function-local static -- thread-safe initialization (C++11 guarantee)
    static TArray<FHandlerRegistration> Registrations;
    return Registrations;
}

TArray<FString> FAutoRegisterHandler::GetReadOnlyMethods()
{
    TArray<FString> Methods;
    Methods.Reserve(static_cast<int32>(UE_ARRAY_COUNT(GReadOnlyMethodNames)));
    for (const TCHAR* Name : GReadOnlyMethodNames)
    {
        Methods.Add(FString(Name));
    }
    Methods.Sort();
    return Methods;
}

FAutoRegisterHandler::FAutoRegisterHandler(
    const TCHAR* Method, const TCHAR* Category,
    const TCHAR* Summary, TArray<FParamSpec> Params,
    FRpcHandlerFunc Func, const bool bExplicitMutating, const bool bTickUnsafe, const bool bRuntime)
{
    FHandlerRegistration Reg;
    Reg.MethodName = Method;
    Reg.Category = Category;
    Reg.Summary = Summary;
    Reg.Params = MoveTemp(Params);
    Reg.bTickUnsafe = bTickUnsafe;
    Reg.bRuntime = bRuntime;
    Reg.bReadOnly = ReadOnlyMethodSet().Contains(Reg.MethodName);
    Reg.bMutating = bExplicitMutating ||
        ((bTickUnsafe || PinWrightSafePoint::IsTickUnsafeMethod(Reg.MethodName)) &&
            !IsReadOnlySafePointProbe(Reg.MethodName));
    Reg.Func = Func;
    GetPendingRegistrations().Add(MoveTemp(Reg));
}
