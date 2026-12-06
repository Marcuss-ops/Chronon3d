#include <chronon3d/scene/model/shape/path_operator.hpp>
#include <chronon3d/core/types/frame_context.hpp>
#include <chronon3d/animation/core/animated_value.hpp>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <string>
#include <chronon3d/compiler/scene_materializer.hpp>
#include <chronon3d/scene/builders/scene_builder.hpp>
#include <chronon3d/geometry/mesh.hpp>
#include <chronon3d/graphics/shape_style/fill_style.hpp>
#include <chronon3d/graphics/shape_style/stroke_style.hpp>
#include <chronon3d/text/prepared_text.hpp>
#include <chronon3d/text/resolve_text_placement.hpp>
#include <chronon3d/text/text_run_builder.hpp>
#include <chronon3d/scene/builders/text_run_materialization.hpp>
#include <chronon3d/render_plan/color_utils.hpp>
#include <chronon3d/render_plan/shape_path_generator.hpp>
#include "extruded_text_mesh.hpp"
#include <limits>
#include <chronon3d/effects/effect_param_animation.hpp>
// The compiled route reuses the RenderPlan text lowering verbatim instead of
// keeping a second copy of the typography mapping.
#include "../render_plan/render_plan_compiler_detail.hpp"

#include <optional>
#include <stdexcept>

namespace chronon3d::compiler {

namespace {

// Narrow view of a compiled text layer in the RenderPlan vocabulary. Only the
// fields the shared text lowering reads are populated, so the compiled route
// and the RenderPlan route cannot drift apart on typography, paint or animator
// semantics.
[[nodiscard]] render_plan::LayerPlan compiled_text_plan_view(
    const StaticLayerProgram& layer) {
    render_plan::LayerPlan view;
    view.id = layer.name.empty()
        ? ("layer_" + std::to_string(layer.id)) : layer.name;
    view.type = render_plan::LayerType::Text;
    view.text = layer.text;
    view.font = layer.font;
    view.style = layer.text_style;
    view.text_spans = layer.text_spans;
    view.svg_glyph_paint_ranges = layer.svg_glyph_paint_ranges;
    view.text_transitions = layer.text_transitions;
    view.text_animators = layer.text_animators;
    view.size = layer.size;
    view.size_dimensions = layer.size_dimensions;
    view.color = layer.color;
    return view;
}

bool imported_subpath_is_time_varying(
    const render_plan::ImportedSubpathPlan& source) {
    if (source.fill_color_animation || source.fill_opacity_animation ||
        source.fill_gradient_animation || source.stroke_color_animation ||
        source.stroke_opacity_animation || source.stroke_width_animation ||
        source.svg_opacity_animation || source.svg_translation_animation ||
        source.svg_scale_animation || source.svg_rotation_animation ||
        source.morph_animation || !source.svg_transform_animations.empty())
        return true;
    if (source.svg_group && source.svg_group->opacity_animation) return true;
    for (const auto& group : source.svg_groups)
        if (group.opacity_animation) return true;
    if (source.lottie_group_transform) {
        const auto& group = *source.lottie_group_transform;
        if (group.position_animation || group.scale_animation ||
            group.rotation_animation || group.opacity_animation)
            return true;
    }
    return false;
}

bool imported_subpath_has_element_transform(
    const render_plan::ImportedSubpathPlan& source) {
    return source.svg_translation_animation || source.svg_scale_animation ||
        source.svg_rotation_animation || !source.svg_transform_animations.empty();
}

bool shape_has_element_transform_animation(
    const render_plan::ShapeContentPlan& shape) {
    return std::any_of(shape.imported_subpaths.begin(),
        shape.imported_subpaths.end(), imported_subpath_has_element_transform);
}

bool shape_has_time_varying_path(const render_plan::ShapeContentPlan& shape) {
    for (const auto& source : shape.imported_subpaths)
        if (imported_subpath_is_time_varying(source)) return true;
    for (const auto& op : shape.operators)
        if (op.trim_animation || op.morph_animation || op.repeater_animation)
            return true;
    return false;
}

// LayerFitMode is the compiled-IR spelling of the fit policy; chronon3d::FitMode
// is the media vocabulary consumed by compute_media_placement(). The two enums
// declare their enumerators in different orders (Cover/Contain/Stretch/None vs
// Stretch/Contain/Cover/None), so a static_cast would silently swap cover with
// stretch and distort every image that asks to be cropped.
[[nodiscard]] chronon3d::FitMode media_fit_mode(LayerFitMode fit) {
    switch (fit) {
        case LayerFitMode::Cover: return chronon3d::FitMode::Cover;
        case LayerFitMode::Contain: return chronon3d::FitMode::Contain;
        case LayerFitMode::Stretch: return chronon3d::FitMode::Stretch;
        case LayerFitMode::None: return chronon3d::FitMode::None;
    }
    return chronon3d::FitMode::Cover;
}

}  // namespace

bool layer_has_time_varying_path(const StaticLayerProgram& layer) {
    if (layer.kind != NodeKind::Shape || !layer.shape) return false;
    const auto type = layer.shape->type;
    if (type != render_plan::ShapeContentTypePlan::Path &&
        type != render_plan::ShapeContentTypePlan::Line &&
        type != render_plan::ShapeContentTypePlan::MonotoneLine &&
        type != render_plan::ShapeContentTypePlan::RingSegment)
        return false;
    return shape_has_time_varying_path(*layer.shape);
}

bool program_has_time_varying_paths(const CompiledProgram& program) {
    return std::any_of(program.layers().begin(), program.layers().end(),
        [](const StaticLayerProgram& layer) {
            return layer_has_time_varying_path(layer);
        });
}

chronon3d::Scene SceneMaterializer::materialize_scene(
    const CompiledProgram& program, std::pmr::memory_resource* resource,
    FontEngine* font_engine, double frame_number) const {
    return materialize_impl(program, resource, font_engine, frame_number, false);
}

chronon3d::Scene SceneMaterializer::materialize_path_overlay(
    const CompiledProgram& program, std::pmr::memory_resource* resource,
    FontEngine* font_engine, double frame_number) const {
    return materialize_impl(program, resource, font_engine, frame_number, true);
}

chronon3d::Scene SceneMaterializer::materialize_impl(
    const CompiledProgram& program, std::pmr::memory_resource* resource,
    FontEngine* font_engine, double frame_number, bool paths_only) const {
    const auto& meta = program.metadata();
    const FrameRate canvas_fps{meta.fps_numerator, meta.fps_denominator};
    const FrameContext frame_ctx = make_frame_context(FrameContextParams{
        .global_time = SampleTime::from_frame(frame_number, canvas_fps),
        .duration = Frame{meta.duration_frames},
        .width = static_cast<i32>(meta.width),
        .height = static_cast<i32>(meta.height),
        .resource = resource,
        .font_engine = font_engine});
    SceneBuilder scene(resource);
    if (meta.camera_2_5d) scene.set_evaluated_camera(*meta.camera_2_5d);
    if (meta.lighting_rig) {
        const auto& source = *meta.lighting_rig;
        rendering::LightingRig rig;
        rig.key_direction = rendering::safe_normalize(Vec3{source.key_direction[0], source.key_direction[1], source.key_direction[2]});
        rig.key_color = Color{source.key_color[0], source.key_color[1], source.key_color[2], source.key_color[3]};
        rig.key_intensity = source.key_intensity;
        rig.ambient_color = Color{source.ambient_color[0], source.ambient_color[1], source.ambient_color[2], source.ambient_color[3]};
        rig.ambient_intensity = source.ambient_intensity;
        rig.rim.enabled = source.rim_enabled;
        rig.rim.color = Color{source.rim_color[0], source.rim_color[1], source.rim_color[2], source.rim_color[3]};
        rig.rim.intensity = source.rim_intensity;
        rig.rim.power = source.rim_power;
        scene.apply_lighting_rig(rig);
    }
    // The RenderPlan environment light must reach the scene on this route too:
    // without it the CLI rendered an HDRI plan byte-identically to the same
    // plan with the probe removed, which is what the HDRI ticket measured.
    if (meta.environment_light) {
        scene.environment_irradiance(meta.environment_light->irradiance_sh,
                                     meta.environment_light->intensity,
                                     meta.environment_light->rotation_y,
                                     meta.environment_probe);
    }
    std::vector<rendering::PointLightSource> point_sources;
    for (const auto& layer : program.layers()) {
        // A path overlay only carries the layers whose SVG path content is
        // sampled at materialization time. Everything else stays in the
        // cached static base.
        if (paths_only && !layer_has_time_varying_path(layer)) continue;
        if (layer.kind == NodeKind::Light && layer.light &&
            layer.light->kind != render_plan::LightKindPlan::Radial) {
            render_plan::LayerPlan light_view;
            light_view.id = layer.name;
            light_view.type = render_plan::LayerType::Light;
            light_view.position = layer.position;
            light_view.position_dimensions = layer.position_dimensions;
            light_view.light = layer.light;
            light_view.animation = layer.light_animation;
            point_sources.push_back(render_plan::detail::build_point_light_source(
                light_view, meta.width, meta.height, 0.0, canvas_fps));
            continue;
        }
        const std::string name = layer.name.empty()
            ? ("layer_" + std::to_string(layer.id)) : layer.name;
        Transform transform;
        transform.position = {layer.position[0], layer.position[1], layer.position[2]};
        transform.scale = {layer.scale[0], layer.scale[1], layer.scale[2]};
        transform.rotation = glm::quat(glm::radians(Vec3{
            layer.rotation[0], layer.rotation[1], layer.rotation[2]}));
        transform.opacity = layer.opacity;

        scene.layer(name, [&](LayerBuilder& builder) {
            builder.from(Frame{layer.start_frame})
                .duration(Frame{layer.duration_frames})
                .transform(transform)
                .opacity(layer.opacity)
                .enable_3d(layer.enable_3d);
            if (!layer.transform_samples.empty()) {
                const bool opacity_varies = std::any_of(
                    layer.transform_samples.begin(), layer.transform_samples.end(),
                    [&](const auto& s) { return std::abs(s.opacity - layer.opacity) > 1e-6f; });
                if (opacity_varies) {
                    auto& animated = builder.opacity_anim();
                    animated.set(layer.opacity);
                    for (const auto& s : layer.transform_samples) {
                        animated.add_keyframe(Frame{static_cast<std::int64_t>(std::llround(s.frame))}, s.opacity);
                    }
                }
            }
            if (layer.screen_space) builder.screen_space(true);
            if (layer.blend_mode) builder.blend(*layer.blend_mode);
            switch (layer.kind) {
                case NodeKind::Color: {
                    const Vec2 solid_size = layer.size_dimensions == 2
                        ? Vec2{layer.size[0], layer.size[1]}
                        : Vec2{static_cast<float>(meta.width), static_cast<float>(meta.height)};
                    const Color solid_color{layer.color[0], layer.color[1],
                                            layer.color[2], layer.color[3]};
                    if (layer.radius > 0.0f) {
                        // A flat colour plate may be rounded: `radius` is the
                        // top-level layer corner contract, so media frame
                        // plates must not be forced to square corners.
                        RoundedRectParams params;
                        params.size = solid_size;
                        params.radius = std::min(
                            layer.radius,
                            std::min(solid_size.x, solid_size.y) * 0.5f);
                        params.color = solid_color;
                        params.fill = graphics::FillStyle::solid(solid_color);
                        if (layer.position_dimensions < 2) {
                            builder.pin_to(Anchor::Center);
                            params.pos = {0.0f, 0.0f, 0.0f};
                        }
                        builder.rounded_rect("color", std::move(params));
                        break;
                    }
                    RectParams params;
                    params.size = solid_size;
                    params.color = solid_color;
                    if (layer.position_dimensions < 2) {
                        builder.pin_to(Anchor::Center);
                        // The typed source route adds the canvas-centre matrix
                        // itself. Keep the full-canvas rect at local origin;
                        // the legacy RenderPlan materializer bakes the
                        // opposite half-canvas offset into its node instead.
                        params.pos = {0.0f, 0.0f, 0.0f};
                    }
                    builder.rect("color", std::move(params));
                    break;
                }
                case NodeKind::Image: {
                    ImageParams params;
                    params.asset_path = layer.asset;
                    params.size = layer.size_dimensions == 2
                        ? Vec2{layer.size[0], layer.size[1]}
                        : Vec2{static_cast<float>(meta.width), static_cast<float>(meta.height)};
                    params.fit = media_fit_mode(layer.fit);
                    params.radius = layer.radius;
                    builder.image("image", std::move(params));
                    if (layer.image_lighting) {
                        const std::string owner = name.empty() ? "image_lighting" : name;
                        if (!layer.image_lighting->gobo_asset.empty())
                            builder.asset_image(layer.image_lighting->gobo_asset,
                                                owner + "/image_lighting.gobo");
                        if (!layer.image_lighting->light_wrap_asset.empty())
                            builder.asset_image(layer.image_lighting->light_wrap_asset,
                                                owner + "/image_lighting.light_wrap");
                        Material2_5D material;
                        material.accepts_lights = true;
                        material.image_bump_strength = layer.image_lighting->bump_strength;
                        material.image_rim_strength = layer.image_lighting->rim_strength;
                        material.image_rim_width_px = layer.image_lighting->rim_width_px;
                        if (layer.image_lighting->roughness)
                            material.roughness = *layer.image_lighting->roughness;
                        if (layer.image_lighting->specular)
                            material.specular = *layer.image_lighting->specular;
                        material.image_gobo_asset = layer.image_lighting->gobo_asset;
                        material.image_gobo_scale = layer.image_lighting->gobo_scale;
                        material.image_gobo_offset = {
                            layer.image_lighting->gobo_offset[0],
                            layer.image_lighting->gobo_offset[1]};
                        material.image_light_wrap_asset = layer.image_lighting->light_wrap_asset;
                        material.image_light_wrap_strength =
                            layer.image_lighting->light_wrap_strength;
                        builder.material(std::move(material))
                            .enable_3d(true)
                            .accepts_lights(true);
                    }
                    if (layer.casts_shadows) builder.casts_shadows(*layer.casts_shadows);
                    if (layer.accepts_shadows) builder.accepts_shadows(*layer.accepts_shadows);
                    break;
                }
                case NodeKind::Video: {
                    // The canvas frame rate is the source sampling rate: a
                    // VideoSource left at its 30 fps default plays 24 fps
                    // content at 0.8x while the audio runs at 100%.
                    const float source_fps = static_cast<float>(canvas_fps.numerator) /
                        (canvas_fps.denominator > 0
                            ? static_cast<float>(canvas_fps.denominator) : 1.0f);
                    video::VideoSource source{
                        .path = layer.source.empty() ? layer.asset : layer.source,
                        .source_fps = source_fps};
                    if (layer.size_dimensions == 2) source.size = {layer.size[0], layer.size[1]};
                    if (layer.loop) source.loop_mode = video::VideoLoopMode::Loop;
                    builder.video(std::move(source));
                    if (layer.radius > 0.0f) {
                        const float sx = std::abs(layer.scale[0]) > 1e-6f
                            ? std::abs(layer.scale[0]) : 1.0f;
                        const float sy = std::abs(layer.scale[1]) > 1e-6f
                            ? std::abs(layer.scale[1]) : 1.0f;
                        const float width = layer.size_dimensions == 2
                            ? layer.size[0] : static_cast<float>(meta.width);
                        const float height = layer.size_dimensions == 2
                            ? layer.size[1] : static_cast<float>(meta.height);
                        const float scale = std::min(sx, sy);
                        Mask rounded;
                        rounded.type = MaskType::RoundedRect;
                        // The decoded surface is the authored box (source.size
                        // == layer.size); the TransformNode applies the scale
                        // afterwards. Masking the pre-scale box left the
                        // rounded-rect corners outside the surface, so the
                        // clip rendered with square corners.
                        rounded.size = {width, height};
                        rounded.radius = std::min(
                            layer.radius / scale,
                            std::min(rounded.size.x, rounded.size.y) * 0.5f);
                        rounded.feather = 1.0f / scale;
                        builder.mask_composite(std::move(rounded));
                    }
                    break;
                }
                case NodeKind::Text: {
                    // A text layer only becomes drawable through a prepared
                    // text run.  Add nothing and the source pass silently turns
                    // the layer into a ClearNode: the job stays green while
                    // every frame is the background alone.
                    if (!layer.text_style) {
                        // A green job that renders an empty layer is worse than
                        // a failed materialization: refuse the scene instead of
                        // letting the source pass turn the layer into a ClearNode.
                        throw std::runtime_error(
                            "materialize_scene: compiled text layer '" + name +
                            "' carries no text style; it cannot produce glyphs");
                    }
                    const auto canvas = CanvasInfo::from_dimensions(
                        static_cast<float>(meta.width),
                        static_cast<float>(meta.height));
                    const auto text_plan = compiled_text_plan_view(layer);
                    auto definition =
                        render_plan::detail::materialize_text(text_plan, canvas);
                    // The compiled route keeps the typed V3 transition block
                    // on StaticLayerProgram. Lower it here, at the same
                    // topology boundary the RenderPlan route uses, so the
                    // typed program does not fall back to the last static
                    // keyframe or require the legacy CompiledComposition lane.
                    std::shared_ptr<const AnimatedTextDocument> animated_document;
                    if (text_plan.text_transitions) {
                        auto transitioned = render_plan::detail::build_text_transitions(
                            layer.name.empty() ? name : layer.name, definition,
                            *text_plan.text_transitions, canvas_fps);
                        definition = std::move(transitioned.final_definition);
                        animated_document = std::move(transitioned.document);
                    }
                    // The compiled-program route used to force every text
                    // layer through the MTSDF branch, so an authored
                    // extruded_text material rendered black. Promote a static
                    // extruded run to the same inline mesh the render-graph
                    // source pass builds, and let the native camera/lighting
                    // rig light the real front/back caps and side walls.
                    if (definition.style.material.extruded_text &&
                        !animated_document) {
                        const auto prepared_run = chronon3d::prepare_text(definition);
                        const auto sample_time = chronon3d::SampleTime::from_frame(
                            0.0, canvas_fps);
                        auto text_run = chronon3d::materialize_prepared_text(
                            prepared_run, font_engine, sample_time, nullptr);
                        if (text_run && text_run->animators.empty() &&
                            !text_run->animated_doc) {
                            auto mesh = chronon3d::graph::detail::build_extruded_text_mesh(
                                *text_run,
                                definition.style.material.extrusion_depth,
                                definition.style.material.extrusion_bevel);
                            // Glyph outlines are baseline-local. Center the
                            // mesh on the layer origin so the authored text
                            // position is its visual center, matching the 2D
                            // text anchor instead of putting the left edge on
                            // the camera axis.
                            float min_x = std::numeric_limits<float>::infinity();
                            float max_x = -std::numeric_limits<float>::infinity();
                            float min_y = std::numeric_limits<float>::infinity();
                            float max_y = -std::numeric_limits<float>::infinity();
                            for (const auto& vertex : mesh->vertices()) {
                                min_x = std::min(min_x, vertex.position.x);
                                max_x = std::max(max_x, vertex.position.x);
                                min_y = std::min(min_y, vertex.position.y);
                                max_y = std::max(max_y, vertex.position.y);
                            }
                            const float center_x = (min_x + max_x) * 0.5f;
                            const float center_y = (min_y + max_y) * 0.5f;
                            InlineMeshParams params;
                            params.name = name;
                            params.vertices.reserve(mesh->vertices().size());
                            for (const auto& vertex : mesh->vertices()) {
                                params.vertices.push_back(Vertex{
                                    Vec3{vertex.position.x - center_x,
                                         vertex.position.y - center_y,
                                         vertex.position.z},
                                    vertex.normal, vertex.uv});
                            }
                            params.indices = mesh->indices();
                            builder.kind(LayerKind::Normal)
                                .accepts_lights(true)
                                .accepts_shadows(true);
                            builder.inline_mesh(std::move(params));
                            auto& mesh_node = builder.last_node_handle().node();
                            // The native mesh renderer multiplies the node tint by
                            // the material base color. Carrying the text fill in
                            // both squares it (gold becomes saturated orange),
                            // so keep the tint white and author the fill once.
                            mesh_node.color = Color{1.0f, 1.0f, 1.0f,
                                definition.style.color.a};
                            // The native mesh lane converts this value to linear
                            // light but stores the result display-referred, with no
                            // final sRGB encode. Pre-encode the authored fill so
                            // the title keeps the same color as 2D text.
                            RenderNode::InlineMeshMaterial material;
                            material.base_color = definition.style.color.to_srgb();
                            material.diffuse = 1.0f;
                            material.specular = 0.92f;
                            material.shininess = 112.0f;
                            material.metallic = 0.42f;
                            material.roughness = 0.30f;
                            material.double_sided = true;
                            mesh_node.inline_mesh_material = material;
                            break;
                        }
                    }
                    // Text paint is authored in screen space, not a lit 3D
                    // material; keep the same boundary contract the RenderPlan
                    // route enforces.
                    builder.kind(LayerKind::Text)
                        .accepts_lights(false)
                        .accepts_shadows(false);
                    auto& text_builder = builder.text_run(
                        "text", chronon3d::prepare_text(definition))
                        .font_engine(font_engine);
                    if (animated_document) {
                        text_builder.from_animated_document(
                            std::move(animated_document));
                    }
                    // P1-10: the compiled scene materializer is the path the
                    // V3 plan render uses, so it must lower the caret just
                    // like append_text_layer_for_scene does.
                    if (text_plan.style && text_plan.style->text_caret) {
                        const auto& source = *text_plan.style->text_caret;
                        const auto caret_color =
                            render_plan::parse_hex_color(source.color);
                        if (!caret_color)
                            throw std::runtime_error(
                                "text caret on layer '" + layer.name +
                                "' has an invalid color");
                        TextCaretSpec caret;
                        caret.enabled = true;
                        caret.byte_index = source.byte_index;
                        caret.width = source.width;
                        caret.height = source.height;
                        caret.color = *caret_color;
                        caret.opacity = source.opacity;
                        caret.blink_period_frames = source.blink_period_frames;
                        caret.blink_duty = source.blink_duty;
                        text_builder.caret(std::move(caret));
                    }
                    render_plan::detail::apply_text_animators(
                        text_builder, text_plan, canvas_fps);
                    render_plan::detail::apply_text_glow(builder, text_plan);
                    break;
                }
                case NodeKind::Mesh: {
                    if (!layer.inline_mesh)
                        throw std::runtime_error("mesh layer '" + layer.name + "' has no inline geometry");
                    InlineMeshParams params;
                    params.name = layer.name;
                    params.texture_asset = layer.asset;
                    params.metallic_roughness_texture_asset = layer.inline_mesh->metallic_roughness_texture_asset;
                    params.vertices.reserve(layer.inline_mesh->vertices.size());
                    for (const auto& vertex : layer.inline_mesh->vertices)
                        params.vertices.push_back(Vertex{
                            Vec3{vertex.position[0], vertex.position[1], vertex.position[2]},
                            Vec3{vertex.normal[0], vertex.normal[1], vertex.normal[2]},
                            Vec2{vertex.uv[0], vertex.uv[1]}});
                    params.indices = layer.inline_mesh->indices;
                    builder.accepts_lights(false).accepts_shadows(false);
                    builder.inline_mesh(std::move(params));
                    auto& node = builder.last_node_handle().node();
                    node.color = Color{layer.color[0], layer.color[1], layer.color[2], layer.color[3]};
                    node.inline_mesh_animated = !layer.inline_mesh->animation.empty();
                    if (layer.inline_mesh->material) {
                        const auto& source = *layer.inline_mesh->material;
                        RenderNode::InlineMeshMaterial material;
                        material.diffuse = source.diffuse;
                        material.specular = source.specular;
                        material.shininess = source.shininess;
                        material.rim_intensity = source.rim_intensity;
                        material.metallic = source.metallic;
                        material.roughness = source.roughness;
                        material.double_sided = source.double_sided.value_or(false);
                        material.alpha_cutoff = source.alpha_cutoff;
                        if (source.emissive)
                            material.emissive = Color{(*source.emissive)[0], (*source.emissive)[1], (*source.emissive)[2], 1.0f};
                        if (source.base_color)
                            material.base_color = Color{(*source.base_color)[0], (*source.base_color)[1],
                                                        (*source.base_color)[2], (*source.base_color)[3]};
                        node.inline_mesh_material = material;
                        builder.accepts_lights(true);
                    }
                    break;
                }
                case NodeKind::Particles: {
                    if (!layer.particle_emitter)
                        throw std::runtime_error(
                            "particle layer '" + layer.name +
                            "' has no compiled emitter payload");
                    const auto& emitter = *layer.particle_emitter;
                    const auto initial = sample_particles(emitter, 0.0);
                    // `sample_particles` is emitter-local and centred on
                    // (0,0). A screen-space particle layer is authored with
                    // top-left position/size, so its CPU children must be
                    // shifted by half the layer box. The GPU instance marker
                    // below stays local: SourceNode applies the resolved
                    // placement exactly once.
                    const Vec2 emitter_center = layer.screen_space
                        ? Vec2{layer.size[0] * 0.5f, layer.size[1] * 0.5f}
                        : Vec2{0.0f, 0.0f};
                    static const bool particle_debug_typed = std::getenv("CHRONON3D_PARTICLE_DEBUG") != nullptr;
                    if (particle_debug_typed) {
                        spdlog::info("[particle-mat] route=typed id={} screen={} size=({},{}) center=({},{}) count={}",
                            layer.name, layer.screen_space ? 1 : 0, layer.size[0], layer.size[1],
                            emitter_center.x, emitter_center.y, initial.particles.size());
                    }
                    if (!initial.ok())
                        throw std::runtime_error(
                            "compiled particle initialization failed: " + initial.error);
                    builder.kind(LayerKind::Normal)
                        .blend(emitter.blend_mode)
                        .cache_static(false);
                    for (const auto& particle : initial.particles) {
                        const float z = emitter.environment
                            ? (1.0f - particle.depth) * 100.0f : 0.0f;
                        const Vec2 particle_center = particle.position + emitter_center;
                        if (!emitter.sprite_asset.empty()) {
                            ImageParams sprite;
                            sprite.asset_path = emitter.sprite_asset;
                            sprite.size = Vec2{
                                particle.size * particle.sprite_scale,
                                particle.size * particle.sprite_scale};
                            sprite.pos = Vec3{particle_center.x, particle_center.y, z};
                            sprite.opacity = particle.color.a;
                            sprite.tint = Color{
                                particle.color.r, particle.color.g,
                                particle.color.b, 1.0f};
                            sprite.rotation_radians = particle.rotation;
                            builder.image(
                                "particle_" + std::to_string(particle.index),
                                std::move(sprite));
                        } else {
                            const bool opaque_cpu_batch =
                                !emitter.environment &&
                                emitter.blend_mode == BlendMode::Normal &&
                                particle.color.a >= 1.0f && !emitter.bokeh;
                            if (opaque_cpu_batch) {
                                PathParams path;
                                path.fill = Fill::solid_color(particle.color);
                                path.fill_rule = PathFillRule::NonZero;
                                path.stroke.enabled = false;
                                const float radius = particle.size * 0.5f;
                                const std::size_t segments = radius <= 4.0f ? 16U :
                                    (radius <= 20.0f ? 32U : 64U);
                                for (std::size_t segment = 0; segment < segments; ++segment) {
                                    const float angle = 6.2831853071795864769f *
                                        static_cast<float>(segment) /
                                        static_cast<float>(segments);
                                    const Vec2 point = particle_center + Vec2{
                                        std::cos(angle) * radius,
                                        std::sin(angle) * radius};
                                    if (segment == 0)
                                        path.commands.push_back(PathCommand::move_to(point));
                                    else
                                        path.commands.push_back(PathCommand::line_to(point));
                                }
                                path.commands.push_back(PathCommand::close());
                                builder.path(
                                    "particle_" + std::to_string(particle.index),
                                    std::move(path));
                            } else {
                                CircleParams circle;
                                circle.radius = particle.size * 0.5f;
                                circle.color = particle.color;
                                circle.fill = graphics::FillStyle::solid(particle.color);
                                if (emitter.bokeh) {
                                circle.color.a = 1.0f;
                                const Color transparent{
                                    particle.color.r, particle.color.g,
                                    particle.color.b, 0.0f};
                                    circle.fill = graphics::FillStyle::radial(
                                        {0.5f, 0.5f}, 0.5f,
                                        {{0.0f, particle.color}, {1.0f, transparent}});
                                }
                                circle.pos = Vec3{
                                    particle_center.x, particle_center.y, z};
                                builder.circle(
                                    "particle_" + std::to_string(particle.index),
                                    std::move(circle));
                            }
                            if (emitter.environment) {
                                builder.last_node_handle().node().software_environment_particle =
                                    RenderNode::GpuParticleInstance{
                                        particle_center, particle.color, particle.size,
                                        particle.rotation, particle.sprite_scale, z,
                                        particle.velocity};
                            }
                        }
                    }
                    if (!initial.particles.empty()) {
                        auto& marker = builder.last_node_handle().node();
                        marker.gpu_particle_instances.reserve(initial.particles.size());
                        for (const auto& particle : initial.particles) {
                            marker.gpu_particle_instances.push_back({
                                particle.position, particle.color, particle.size,
                                particle.rotation, particle.sprite_scale,
                                emitter.environment
                                    ? (1.0f - particle.depth) * 100.0f : 0.0f,
                                particle.velocity});
                        }
                        marker.gpu_particle_bokeh = emitter.bokeh;
                        marker.gpu_particle_sprite_path = emitter.sprite_asset;
                    }
                    break;
                }
                case NodeKind::Shape: {
                    const auto shape = layer.shape.value_or(render_plan::ShapeContentPlan{});
                    const bool time_varying_path =
                        layer_has_time_varying_path(layer);
                    // Time-varying imported paths keep the layer transform, so
                    // bake half a canvas to keep document-space geometry in
                    // document coordinates. Subpaths carrying their own SVG
                    // element transform opt out inside
                    // append_imported_svg_paths, because that transform already
                    // replaces the layer transform.
                    const Vec2 path_placement = time_varying_path
                        ? Vec2{static_cast<float>(meta.width) * 0.5f,
                               static_cast<float>(meta.height) * 0.5f}
                        : Vec2{0.0f, 0.0f};
                    if (time_varying_path)
                        builder.animated_path_operators().cache_static(false);
                    const Vec2 size = layer.size_dimensions == 2
                        ? Vec2{layer.size[0], layer.size[1]}
                        : Vec2{static_cast<float>(meta.width), static_cast<float>(meta.height)};
                    const auto layer_color = Color{
                        layer.color[0], layer.color[1], layer.color[2], layer.color[3]};
                    auto fill_style = [&]() -> std::optional<graphics::FillStyle> {
                        std::optional<graphics::FillStyle> fill;
                        if (shape.gradient) {
                            fill = graphics::FillStyle::solid(layer_color);
                            fill->gradient = *shape.gradient;
                        } else if (shape.gradient_mesh) {
                            fill = graphics::FillStyle::solid(layer_color);
                            fill->gradient_mesh = *shape.gradient_mesh;
                        } else if (shape.fill_color) {
                            fill = graphics::FillStyle::solid(Color{
                                (*shape.fill_color)[0], (*shape.fill_color)[1],
                                (*shape.fill_color)[2], (*shape.fill_color)[3]});
                        } else if (!shape.field) {
                            // No fill authored: a stroke-only shape must not
                            // inherit the legacy solid layer color.
                            fill = graphics::FillStyle{};
                            fill->enabled = false;
                        }
                        if (shape.field) {
                            if (!fill || !fill->enabled)
                                fill = graphics::FillStyle::solid(layer_color);
                            fill->field = *shape.field;
                            fill->field_ramp = shape.field_ramp;
                            fill->field_render_scale = shape.field_render_scale;
                            fill->field_render_size = size;
                        }
                        return fill;
                    }();
                    graphics::StrokeStyle stroke;
                    if (shape.stroke) {
                        stroke.enabled = true;
                        stroke.width = shape.stroke->width.value_or(1.0f);
                        if (shape.stroke->solid_color) {
                            const auto& rgba = *shape.stroke->solid_color;
                            stroke.color = Color{rgba[0], rgba[1], rgba[2], rgba[3]};
                        } else if (!shape.stroke->color.empty() && !shape.stroke->gradient) {
                            const auto parsed = render_plan::parse_hex_color(shape.stroke->color);
                            if (!parsed)
                                throw std::runtime_error(
                                    "shape layer has invalid stroke color");
                            stroke.color = *parsed;
                        }
                        stroke.gradient = shape.stroke->gradient;
                        stroke.brush = shape.stroke->brush;
                        stroke.cap = shape.stroke->cap == "round" ? LineCap::Round
                            : shape.stroke->cap == "square" ? LineCap::Square : LineCap::Butt;
                        stroke.join = shape.stroke->join == "round" ? LineJoin::Round
                            : shape.stroke->join == "bevel" ? LineJoin::Bevel : LineJoin::Miter;
                        stroke.miter_limit = shape.stroke->miter_limit;
                        stroke.taper_start = shape.stroke->taper_start;
                        stroke.taper_end = shape.stroke->taper_end;
                        stroke.trim_start = shape.stroke->trim_start.value_or(0.0f);
                        stroke.trim_end = shape.stroke->trim_end.value_or(1.0f);
                        stroke.dash_array = shape.stroke->dash_array;
                        stroke.dash_offset = shape.stroke->dash_offset;
                    }
                    auto build_path_from_shape_plan = [&](const std::vector<render_plan::ShapePathCommandPlan>& cmds, graphics::FillStyle fill_for_path) -> PathParams {
                        PathParams pp;
                        for (const auto& command : cmds) {
                            const Vec2 point{command.point[0], command.point[1]};
                            const Vec2 control1{command.control1[0], command.control1[1]};
                            const Vec2 control2{command.control2[0], command.control2[1]};
                            switch (command.type) {
                                case render_plan::ShapePathCommandTypePlan::MoveTo: pp.commands.push_back(PathCommand::move_to(point)); break;
                                case render_plan::ShapePathCommandTypePlan::LineTo: pp.commands.push_back(PathCommand::line_to(point)); break;
                                case render_plan::ShapePathCommandTypePlan::QuadraticTo: pp.commands.push_back(PathCommand::quadratic_to(control1, point)); break;
                                case render_plan::ShapePathCommandTypePlan::CubicTo: pp.commands.push_back(PathCommand::cubic_to(control1, control2, point)); break;
                                case render_plan::ShapePathCommandTypePlan::Close: pp.commands.push_back(PathCommand::close()); pp.closed = true; break;
                            }
                        }
                        pp.color = layer_color;
                        pp.fill = fill_for_path.to_fill();
                        pp.stroke = stroke.to_path_stroke();
                        pp.pos = {0.0f, 0.0f, 0.0f};
                        return pp;
                    };
                    auto fill_for_procedural = [&]() -> graphics::FillStyle {
                        if (fill_style) return *fill_style;
                        if (shape.fill_color) return graphics::FillStyle::solid(layer_color);
                        graphics::FillStyle disabled;
                        disabled.enabled = false;
                        return disabled;
                    };
                    auto emit_procedural = [&](PathParams pp) {
                        if (shape.operators.empty()) { builder.path("shape", std::move(pp)); return; }
                        PathShape source_path; source_path.commands = pp.commands; source_path.stroke = pp.stroke; source_path.fill = pp.fill; source_path.closed = pp.closed;
                        std::vector<PathOperatorSpec> specs;
                        for (const auto& op : shape.operators) {
                            if (op.kind == render_plan::PathOperatorKindPlan::RoundCorners) specs.push_back({PathOperatorKind::RoundCorners, RoundCornersParams{op.radius}, 0});
                            else if (op.kind == render_plan::PathOperatorKindPlan::ZigZag) specs.push_back({PathOperatorKind::ZigZag, ZigZagParams{op.size, op.points_per_unit, op.smooth}, 0});
                            else if (op.kind == render_plan::PathOperatorKindPlan::OffsetPath) specs.push_back({PathOperatorKind::OffsetPath, OffsetPathParams{op.amount, op.miter_limit}, 0});
                            else if (op.kind == render_plan::PathOperatorKindPlan::Trim) specs.push_back({PathOperatorKind::Trim, TrimPathParams{op.trim_start, op.trim_end, op.trim_offset}, 0});
                            else specs.push_back({PathOperatorKind::Repeater, RepeaterParams{op.repeater.copies, {op.repeater.position[0],op.repeater.position[1]}, {op.repeater.scale[0],op.repeater.scale[1]}, op.repeater.rotation_degrees, {op.repeater.anchor[0],op.repeater.anchor[1]}, op.repeater.opacity_decay}, 0});
                        }
                        auto expanded = apply_path_operators(source_path, specs);
                        for (size_t i=0;i<expanded.size();++i) { PathParams copy=pp; copy.commands=std::move(expanded[i].commands); copy.stroke=std::move(expanded[i].stroke); copy.fill=std::move(expanded[i].fill); copy.color.a*=expanded[i].opacity; builder.path("shape_repeater_"+std::to_string(i), std::move(copy)); }
                    };
                    // ── Procedural web primitives: Star / Polygon / Arrow / Grid / DotGrid / Arc / WorldMap / Chart ──
                    auto make_star_polygon = [&](bool is_star) {
                        const int n = shape.points.value_or(is_star ? 5 : 6);
                        const float outer = std::min(size.x, size.y) * 0.5f;
                        const float inner = is_star ? outer * std::clamp(shape.inner_radius_ratio, 0.05f, 0.95f) : outer;
                        const float rot = shape.shape_rotation_deg * 3.14159265358979f / 180.0f;
                        const Vec2 center{size.x * 0.5f, size.y * 0.5f};
                        std::vector<render_plan::ShapePathCommandPlan> cmds;
                        const int verts = is_star ? n * 2 : n;
                        for (int i=0;i<verts;++i) {
                            float angle = rot + (2.0f * 3.14159265358979f * static_cast<float>(i) / static_cast<float>(verts)) - 3.14159265358979f * 0.5f;
                            float r = (is_star && (i % 2 == 1)) ? inner : outer;
                            Vec2 pt{center.x + std::cos(angle)*r, center.y + std::sin(angle)*r};
                            render_plan::ShapePathCommandPlan cmd;
                            cmd.point = {pt.x, pt.y};
                            cmd.type = (i==0) ? render_plan::ShapePathCommandTypePlan::MoveTo : render_plan::ShapePathCommandTypePlan::LineTo;
                            cmds.push_back(cmd);
                        }
                        cmds.push_back({render_plan::ShapePathCommandTypePlan::Close});
                        graphics::FillStyle fs = fill_for_procedural();
                        auto pp = build_path_from_shape_plan(cmds, fs);
                        emit_procedural(std::move(pp));
                    };
                    auto make_arrow = [&]() {
                        const float w = size.x, h = size.y;
                        const float shaft = std::clamp(shape.arrow_shaft_width, 1.0f, std::min(w,h));
                        const float head_len = shape.arrow_head_length.value_or(w * 0.3f);
                        const float head_w = shape.arrow_head_width.value_or(w * 0.5f);
                        const std::string& dir = shape.arrow_direction;
                        // Build horizontal right-arrow in local [0,w]x[0,h], then rotate per direction
                        auto rotate_pt = [&](Vec2 p) -> Vec2 {
                            if (dir=="up") return {h - p.y, p.x};
                            if (dir=="down") return {p.y, w - p.x};
                            if (dir=="left") return {w - p.x, h - p.y};
                            if (dir=="both") return p; // both handled below
                            return p; // right
                        };
                        std::vector<Vec2> pts;
                        if (dir=="both") {
                            float hl = std::clamp(head_len, 0.0f, w*0.5f);
                            float hw = std::clamp(head_w, 0.0f, h);
                            float shaft_y0 = (h - shaft)*0.5f, shaft_y1 = (h + shaft)*0.5f;
                            float mid_y = h*0.5f;
                            pts = {{hl, mid_y - hw*0.5f},{0, mid_y},{hl, mid_y+hw*0.5f},{hl, shaft_y1},{w-hl, shaft_y1},{w-hl, mid_y+hw*0.5f},{w, mid_y},{w-hl, mid_y-hw*0.5f},{w-hl, shaft_y0},{hl, shaft_y0}};
                        } else {
                            float hl = std::clamp(head_len, 0.0f, w);
                            float hw = std::clamp(head_w, 0.0f, h);
                            float shaft_y0 = (h - shaft)*0.5f, shaft_y1 = (h + shaft)*0.5f;
                            float mid_y = h*0.5f;
                            pts = {{0, shaft_y0},{w-hl, shaft_y0},{w-hl, mid_y - hw*0.5f},{w, mid_y},{w-hl, mid_y+hw*0.5f},{w-hl, shaft_y1},{0, shaft_y1}};
                            for (auto& p: pts) p = rotate_pt(p);
                            // Fix size swap for vertical arrows: keep in [0,w]x[0,h] by remapping via w/h already used
                        }
                        std::vector<render_plan::ShapePathCommandPlan> cmds;
                        for (size_t i=0;i<pts.size();++i) { render_plan::ShapePathCommandPlan c; c.point={pts[i].x, pts[i].y}; c.type=(i==0)?render_plan::ShapePathCommandTypePlan::MoveTo:render_plan::ShapePathCommandTypePlan::LineTo; cmds.push_back(c); }
                        cmds.push_back({render_plan::ShapePathCommandTypePlan::Close});
                        graphics::FillStyle fs = fill_for_procedural();
                        auto pp = build_path_from_shape_plan(cmds, fs);
                        emit_procedural(std::move(pp));
                    };
                    // The procedural grid lays its lines and dots on a whole number
                    // of cells in [0,size]. Stepping by the raw spacing from 0 and
                    // emitting one extra row/column left the remainder as a gap on one
                    // axis and cut the border primitive in half on the other; rounding
                    // the requested spacing to the nearest cell count closes the frame
                    // on all four edges, at the cost of at most half a cell of drift in
                    // the realised spacing.
                    auto grid_cells = [&](float extent, float step) {
                        return std::max(1, static_cast<int>(std::lround(extent / step)));
                    };
                    auto make_grid = [&](bool dots) {
                        const float spacing = std::clamp(shape.grid_spacing, 4.0f, 512.0f);
                        graphics::FillStyle fs = fill_for_procedural();
                        const int columns = grid_cells(size.x, spacing);
                        const int rows = grid_cells(size.y, spacing);
                        const float step_x = size.x / static_cast<float>(columns);
                        const float step_y = size.y / static_cast<float>(rows);
                        if (dots) {
                            // One circle per cell: the radius may never exceed half a
                            // cell, or neighbouring dots merge into a smudge. The cell
                            // count is bounded so a tiny spacing fails closed instead
                            // of asking the rasteriser for six figures of circles.
                            if (static_cast<std::int64_t>(columns) * rows >
                                static_cast<std::int64_t>(render_plan::kMaxGeneratedGridElements))
                                throw std::length_error("generated dot count exceeds " +
                                                        std::to_string(render_plan::kMaxGeneratedGridElements));
                            const float max_radius = std::max(0.5f, std::min({64.0f, step_x * 0.5f, step_y * 0.5f}));
                            const float r = std::clamp(shape.dot_radius, 0.5f, max_radius);
                            for (int row = 0; row < rows; ++row) {
                                const float cy = (static_cast<float>(row) + 0.5f) * step_y;
                                for (int column = 0; column < columns; ++column) {
                                    const float cx = (static_cast<float>(column) + 0.5f) * step_x;
                                    CircleParams cp; cp.radius = r; cp.color = layer_color; cp.fill = fs; cp.pos = {cx, cy, 0.0f};
                                    builder.circle("dot_"+std::to_string(row)+"_"+std::to_string(column), std::move(cp));
                                }
                            }
                        } else {
                            const float lw = std::clamp(shape.grid_line_width, 0.25f, 32.0f);
                            if (static_cast<std::int64_t>(columns) + rows + 2 >
                                static_cast<std::int64_t>(render_plan::kMaxGeneratedGridElements))
                                throw std::length_error("generated grid line count exceeds " +
                                                        std::to_string(render_plan::kMaxGeneratedGridElements));
                            // Inset by half the stroke so every border line keeps its
                            // full width inside the box, and round the stroke origin to
                            // a whole pixel: a 1 px line on a fractional coordinate is
                            // rasterised as two half-opacity pixels.
                            const float inset = lw * 0.5f;
                            const float usable_x = std::max(0.0f, size.x - lw);
                            const float usable_y = std::max(0.0f, size.y - lw);
                            // RectParams pos is the CENTRE of the rectangle (the
                            // factory anchors at size/2), so a full-height vertical
                            // line sits at (x, height/2) with its length reduced by
                            // the inset; the previous ({x,0}) centred half of every
                            // line outside the box.
                            for (int column = 0; column <= columns; ++column) {
                                const float raw = inset + usable_x * static_cast<float>(column) / static_cast<float>(columns);
                                const float x = std::round(raw - inset) + inset;
                                RectParams rp; rp.size={lw, usable_y}; rp.color=layer_color; rp.fill=fs; rp.pos={x, size.y*0.5f, 0.0f};
                                builder.rect("grid_v_"+std::to_string(column), std::move(rp));
                            }
                            for (int row = 0; row <= rows; ++row) {
                                const float raw = inset + usable_y * static_cast<float>(row) / static_cast<float>(rows);
                                const float y = std::round(raw - inset) + inset;
                                RectParams rp; rp.size={usable_x, lw}; rp.color=layer_color; rp.fill=fs; rp.pos={size.x*0.5f, y, 0.0f};
                                builder.rect("grid_h_"+std::to_string(row), std::move(rp));
                            }
                        }
                    };
                    auto make_arc = [&]() {
                        const float cx = size.x*0.5f, cy = size.y*0.5f;
                        const float radius = std::min(size.x, size.y)*0.5f;
                        const float start = shape.arc_start_deg * 3.14159265358979f / 180.0f;
                        const float sweep = shape.arc_sweep_deg * 3.14159265358979f / 180.0f;
                        const int segments = std::clamp(int(std::abs(sweep) / (3.14159f/12.0f)), 8, 96);
                        std::vector<render_plan::ShapePathCommandPlan> cmds;
                        for (int i=0;i<=segments;++i) { float t = static_cast<float>(i)/segments; float ang = start + sweep*t; Vec2 pt{cx + std::cos(ang)*radius, cy + std::sin(ang)*radius}; render_plan::ShapePathCommandPlan c; c.point={pt.x, pt.y}; c.type=(i==0)?render_plan::ShapePathCommandTypePlan::MoveTo:render_plan::ShapePathCommandTypePlan::LineTo; cmds.push_back(c); }
                        graphics::FillStyle fs; // arc is stroked
                        auto pp = build_path_from_shape_plan(cmds, fs);
                        pp.stroke.enabled = true;
                        pp.stroke.width = shape.arc_thickness > 0.0f ? shape.arc_thickness : (stroke.enabled ? stroke.width : 8.0f);
                        pp.stroke.color = layer_color;
                        if (shape.stroke && shape.stroke->solid_color) pp.stroke.color = Color{(*shape.stroke->solid_color)[0],(*shape.stroke->solid_color)[1],(*shape.stroke->solid_color)[2],(*shape.stroke->solid_color)[3]};
                        emit_procedural(std::move(pp));
                    };
                    // Dispatch new shape types before falling through to legacy rect handling
                    if (shape.type == render_plan::ShapeContentTypePlan::Star) { make_star_polygon(true); break; }
                    if (shape.type == render_plan::ShapeContentTypePlan::Polygon) { make_star_polygon(false); break; }
                    if (shape.type == render_plan::ShapeContentTypePlan::Arrow) { make_arrow(); break; }
                    if (shape.type == render_plan::ShapeContentTypePlan::Grid) { make_grid(false); break; }
                    if (shape.type == render_plan::ShapeContentTypePlan::DotGrid) { make_grid(true); break; }
                    if (shape.type == render_plan::ShapeContentTypePlan::Arc) { make_arc(); break; }
                    // additive device_frame/counter: emit chrome rect + keep primary shape
                    if (shape.device_frame) {
                        RoundedRectParams chrome_rr; chrome_rr.size=size; chrome_rr.radius=shape.device_frame->radius; chrome_rr.color=layer_color; chrome_rr.fill=fill_style; chrome_rr.stroke=stroke;
                        builder.rounded_rect("device_frame", std::move(chrome_rr));
                        // don't break — still emit primary shape payload below if it was also Star etc (already returned). For plain rect + device_frame, fall through to rect.
                    }
                    switch (shape.type) {
                        case render_plan::ShapeContentTypePlan::Rect: {
                            RectParams params;
                            params.size = size;
                            params.color = layer_color;
                            params.fill = fill_style;
                            params.stroke = stroke;
                            builder.rect("shape", std::move(params));
                            break;
                        }
                        case render_plan::ShapeContentTypePlan::RoundedRect: {
                            RoundedRectParams params;
                            params.size = size;
                            params.radius = shape.radius;
                            params.color = layer_color;
                            params.fill = fill_style;
                            params.stroke = stroke;
                            builder.rounded_rect("shape", std::move(params));
                            break;
                        }
                        case render_plan::ShapeContentTypePlan::Ellipse: {
                            CircleParams params;
                            params.radius = std::min(size.x, size.y) * 0.5f;
                            params.color = layer_color;
                            params.fill = fill_style;
                            params.stroke = stroke;
                            builder.circle("shape", std::move(params));
                            break;
                        }
                        case render_plan::ShapeContentTypePlan::Line:
                        case render_plan::ShapeContentTypePlan::Path:
                        case render_plan::ShapeContentTypePlan::RingSegment:
                        case render_plan::ShapeContentTypePlan::MonotoneLine: {
                            if (!shape.imported_subpaths.empty()) {
                                // Reuse the RenderPlan SVG lowering verbatim:
                                // per-element paint, masks, isolated groups and
                                // path operators are sampled at `frame_number`.
                                // Keeping one lowering is what prevents the CLI
                                // lane from drifting from the plan lane.
                                // A time-varying imported path is materialized
                                // outside the cached topology, where the graph
                                // consumes its commands in authored canvas
                                // space. Bake the layer's authored placement
                                // (canvas centre + centre-relative position)
                                // into the geometry so the same plan position
                                // reaches the raster on this lane too.
                                // The lowered layer keeps the scene transform
                                // (authored position minus half canvas). A
                                // time-varying imported path is materialized
                                // outside the cached topology, so bake the
                                // half-canvas term that cancels that transform
                                // and leaves the geometry in document space.
                                const Vec2 svg_placement = path_placement;
                                render_plan::detail::append_imported_svg_paths(
                                    builder, canvas_fps, frame_ctx, shape,
                                    layer_color, svg_placement);
                                break;
                            }
                            PathParams params;
                            params.fill.enabled = false;
                            for (const auto& command : shape.path) {
                                const Vec2 point{command.point[0], command.point[1]};
                                const Vec2 control1{command.control1[0], command.control1[1]};
                                const Vec2 control2{command.control2[0], command.control2[1]};
                                switch (command.type) {
                                    case render_plan::ShapePathCommandTypePlan::MoveTo:
                                        params.commands.push_back(PathCommand::move_to(point)); break;
                                    case render_plan::ShapePathCommandTypePlan::LineTo:
                                        params.commands.push_back(PathCommand::line_to(point)); break;
                                    case render_plan::ShapePathCommandTypePlan::QuadraticTo:
                                        params.commands.push_back(PathCommand::quadratic_to(control1, point)); break;
                                    case render_plan::ShapePathCommandTypePlan::CubicTo:
                                        params.commands.push_back(PathCommand::cubic_to(control1, control2, point)); break;
                                    case render_plan::ShapePathCommandTypePlan::Close:
                                        params.commands.push_back(PathCommand::close());
                                        params.closed = true;
                                        break;
                                }
                            }
                            if (shape.gradient) {
                                params.fill.enabled = true;
                                params.fill.type = fill_type_for_gradient(shape.gradient->type);
                                params.fill.gradient = *shape.gradient;
                            } else if (shape.fill_color) {
                                params.fill = Fill::solid_color(Color{
                                    (*shape.fill_color)[0], (*shape.fill_color)[1],
                                    (*shape.fill_color)[2], (*shape.fill_color)[3]});
                            }
                            params.color = layer_color;
                            params.stroke = stroke.to_path_stroke();
                            if (shape.type == render_plan::ShapeContentTypePlan::Line &&
                                params.stroke.width <= 1.0f) params.stroke.width = 1.0f;
                            params.pos = {0.0f, 0.0f, 0.0f};
                            if (shape.operators.empty()) {
                                builder.path("shape", std::move(params));
                            } else {
                                PathShape source_path;
                                source_path.commands = params.commands;
                                source_path.stroke = params.stroke;
                                source_path.fill = params.fill;
                                source_path.closed = params.closed;
                                std::vector<PathOperatorSpec> specs;
                                for (const auto& op : shape.operators) {
                                    if (op.kind == render_plan::PathOperatorKindPlan::RoundCorners) {
                                        specs.push_back({PathOperatorKind::RoundCorners,
                                            RoundCornersParams{op.radius}, 0});
                                    } else if (op.kind == render_plan::PathOperatorKindPlan::ZigZag) {
                                        specs.push_back({PathOperatorKind::ZigZag,
                                            ZigZagParams{op.size, op.points_per_unit, op.smooth}, 0});
                                    } else if (op.kind == render_plan::PathOperatorKindPlan::OffsetPath) {
                                        specs.push_back({PathOperatorKind::OffsetPath,
                                            OffsetPathParams{op.amount, op.miter_limit}, 0});
                                    } else if (op.kind == render_plan::PathOperatorKindPlan::PuckerBloat) {
                                        specs.push_back({PathOperatorKind::PuckerBloat,
                                            PuckerBloatParams{op.amount, {op.anchor[0], op.anchor[1]}}, 0});
                                    } else if (op.kind == render_plan::PathOperatorKindPlan::Twist) {
                                        specs.push_back({PathOperatorKind::Twist,
                                            TwistParams{op.degrees, {op.center[0], op.center[1]}}, 0});
                                    } else if (op.kind == render_plan::PathOperatorKindPlan::WigglePath) {
                                        specs.push_back({PathOperatorKind::WigglePath,
                                            WigglePathParams{op.amount, op.frequency}, op.seed});
                                    } else if (op.kind == render_plan::PathOperatorKindPlan::Morph) {
                                        MorphPathParams morph;
                                        morph.progress = op.morph_progress;
                                        morph.target.reserve(op.morph_target.size());
                                        for (const auto& command : op.morph_target) {
                                            const Vec2 point{command.point[0], command.point[1]};
                                            const Vec2 c1{command.control1[0], command.control1[1]};
                                            const Vec2 c2{command.control2[0], command.control2[1]};
                                            switch (command.type) {
                                                case render_plan::ShapePathCommandTypePlan::MoveTo: morph.target.push_back(PathCommand::move_to(point)); break;
                                                case render_plan::ShapePathCommandTypePlan::LineTo: morph.target.push_back(PathCommand::line_to(point)); break;
                                                case render_plan::ShapePathCommandTypePlan::QuadraticTo: morph.target.push_back(PathCommand::quadratic_to(c1, point)); break;
                                                case render_plan::ShapePathCommandTypePlan::CubicTo: morph.target.push_back(PathCommand::cubic_to(c1, c2, point)); break;
                                                case render_plan::ShapePathCommandTypePlan::Close: morph.target.push_back(PathCommand::close()); break;
                                            }
                                        }
                                        if (op.morph_animation) {
                                            chronon3d::AnimatedValue<float> progress{op.morph_progress};
                                            for (const auto& key : op.morph_animation->keyframes) {
                                                if (key.value.size() != 1)
                                                    throw std::runtime_error("morph animation keyframes require scalar progress");
                                                progress.add_keyframe(
                                                    key.frame, key.value.front(),
                                                    render_plan::detail::animation_keyframe_easing(
                                                        *op.morph_animation, key));
                                            }
                                            morph.progress = std::clamp(
                                                progress.evaluate(frame_ctx.effective_frame()),
                                                0.0f, 1.0f);
                                        }
                                        specs.push_back({PathOperatorKind::Morph,
                                            std::move(morph), 0});
                                    } else if (op.kind == render_plan::PathOperatorKindPlan::Merge ||
                                               op.kind == render_plan::PathOperatorKindPlan::BooleanUnion ||
                                               op.kind == render_plan::PathOperatorKindPlan::BooleanDifference ||
                                               op.kind == render_plan::PathOperatorKindPlan::BooleanIntersection ||
                                               op.kind == render_plan::PathOperatorKindPlan::BooleanXor) {
                                        std::vector<std::vector<PathCommand>> planned_paths;
                                        for (const auto& planned_path : op.paths) {
                                            std::vector<PathCommand> subpath;
                                            for (const auto& command : planned_path) {
                                                const Vec2 point{command.point[0], command.point[1]};
                                                const Vec2 c1{command.control1[0], command.control1[1]};
                                                const Vec2 c2{command.control2[0], command.control2[1]};
                                                switch (command.type) {
                                                    case render_plan::ShapePathCommandTypePlan::MoveTo: subpath.push_back(PathCommand::move_to(point)); break;
                                                    case render_plan::ShapePathCommandTypePlan::LineTo: subpath.push_back(PathCommand::line_to(point)); break;
                                                    case render_plan::ShapePathCommandTypePlan::QuadraticTo: subpath.push_back(PathCommand::quadratic_to(c1, point)); break;
                                                    case render_plan::ShapePathCommandTypePlan::CubicTo: subpath.push_back(PathCommand::cubic_to(c1, c2, point)); break;
                                                    case render_plan::ShapePathCommandTypePlan::Close: subpath.push_back(PathCommand::close()); break;
                                                }
                                            }
                                            planned_paths.push_back(std::move(subpath));
                                        }
                                        if (op.kind != render_plan::PathOperatorKindPlan::Merge) {
                                            auto params = BooleanUnionParams{std::move(planned_paths)};
                                            PathOperatorKind path_kind = PathOperatorKind::BooleanUnion;
                                            if (op.kind == render_plan::PathOperatorKindPlan::BooleanDifference) {
                                                params.operation = PathBooleanOperation::Difference;
                                                path_kind = PathOperatorKind::BooleanDifference;
                                            } else if (op.kind == render_plan::PathOperatorKindPlan::BooleanIntersection) {
                                                params.operation = PathBooleanOperation::Intersection;
                                                path_kind = PathOperatorKind::BooleanIntersection;
                                            } else if (op.kind == render_plan::PathOperatorKindPlan::BooleanXor) {
                                                params.operation = PathBooleanOperation::Xor;
                                                path_kind = PathOperatorKind::BooleanXor;
                                            }
                                            specs.push_back({path_kind, std::move(params), 0});
                                        } else
                                            specs.push_back({PathOperatorKind::Merge,
                                                MergeParams{std::move(planned_paths)}, 0});
                                    } else if (op.kind == render_plan::PathOperatorKindPlan::Trim) {
                                        TrimPathParams trim{op.trim_start, op.trim_end, op.trim_offset};
                                        if (op.trim_animation) {
                                            chronon3d::AnimatedValue<float> start{op.trim_start};
                                            chronon3d::AnimatedValue<float> end{op.trim_end};
                                            chronon3d::AnimatedValue<float> offset{op.trim_offset};
                                            for (const auto& key : op.trim_animation->keyframes) {
                                                const auto easing =
                                                    render_plan::detail::animation_keyframe_easing(
                                                        *op.trim_animation, key);
                                                if (!key.value.empty()) start.add_keyframe(key.frame, key.value[0], easing);
                                                if (key.value.size() > 1) end.add_keyframe(key.frame, key.value[1], easing);
                                                if (key.value.size() > 2) offset.add_keyframe(key.frame, key.value[2], easing);
                                            }
                                            const double sample_frame = frame_ctx.effective_frame();
                                            trim.start = std::clamp(start.evaluate(sample_frame), 0.0f, 1.0f);
                                            trim.end = std::clamp(end.evaluate(sample_frame), trim.start, 1.0f);
                                            trim.offset = offset.evaluate(sample_frame);
                                        }
                                        specs.push_back({PathOperatorKind::Trim, trim, 0});
                                    } else {
                                        const auto& repeater = op.repeater;
                                        RepeaterParams rp;
                                        rp.copies = repeater.copies;
                                        rp.position = {repeater.position[0], repeater.position[1]};
                                        rp.scale = {repeater.scale[0], repeater.scale[1]};
                                        rp.rotation_degrees = repeater.rotation_degrees;
                                        rp.anchor = {repeater.anchor[0], repeater.anchor[1]};
                                        rp.opacity_decay = repeater.opacity_decay;
                                        if (op.repeater_animation) {
                                            chronon3d::AnimatedValue<float> px{repeater.position[0]}, py{repeater.position[1]};
                                            chronon3d::AnimatedValue<float> sx{repeater.scale[0]}, sy{repeater.scale[1]};
                                            chronon3d::AnimatedValue<float> rotation{repeater.rotation_degrees};
                                            for (const auto& key : op.repeater_animation->keyframes) {
                                                const auto easing =
                                                    render_plan::detail::animation_keyframe_easing(
                                                        *op.repeater_animation, key);
                                                if (!key.value.empty()) px.add_keyframe(key.frame, key.value[0], easing);
                                                if (key.value.size() > 1) py.add_keyframe(key.frame, key.value[1], easing);
                                                if (key.value.size() > 2) sx.add_keyframe(key.frame, key.value[2], easing);
                                                if (key.value.size() > 3) sy.add_keyframe(key.frame, key.value[3], easing);
                                                if (key.value.size() > 4) rotation.add_keyframe(key.frame, key.value[4], easing);
                                            }
                                            const double sample_frame = frame_ctx.effective_frame();
                                            rp.position = {px.evaluate(sample_frame), py.evaluate(sample_frame)};
                                            rp.scale = {sx.evaluate(sample_frame), sy.evaluate(sample_frame)};
                                            rp.rotation_degrees = rotation.evaluate(sample_frame);
                                        }
                                        specs.push_back({PathOperatorKind::Repeater, rp, 0});
                                    }
                                }
                                auto expanded = apply_path_operators(source_path, specs);
                                for (std::size_t i = 0; i < expanded.size(); ++i) {
                                    PathParams copy = params;
                                    copy.commands = std::move(expanded[i].commands);
                                    copy.stroke = std::move(expanded[i].stroke);
                                    copy.fill = std::move(expanded[i].fill);
                                    copy.color.a *= expanded[i].opacity;
                                    builder.path("shape_repeater_" + std::to_string(i), std::move(copy));
                                }
                            }
                            break;
                        }
                        case render_plan::ShapeContentTypePlan::MonotoneChart: {
                            for (std::size_t index = 0; index < shape.imported_subpaths.size(); ++index) {
                                const auto& imported = shape.imported_subpaths[index];
                                PathParams params;
                                params.fill.enabled = false;
                                for (const auto& command : imported.path) {
                                    const Vec2 point{command.point[0], command.point[1]};
                                    const Vec2 c1{command.control1[0], command.control1[1]};
                                    const Vec2 c2{command.control2[0], command.control2[1]};
                                    switch (command.type) {
                                        case render_plan::ShapePathCommandTypePlan::MoveTo: params.commands.push_back(PathCommand::move_to(point)); break;
                                        case render_plan::ShapePathCommandTypePlan::LineTo: params.commands.push_back(PathCommand::line_to(point)); break;
                                        case render_plan::ShapePathCommandTypePlan::QuadraticTo: params.commands.push_back(PathCommand::quadratic_to(c1, point)); break;
                                        case render_plan::ShapePathCommandTypePlan::CubicTo: params.commands.push_back(PathCommand::cubic_to(c1, c2, point)); break;
                                        case render_plan::ShapePathCommandTypePlan::Close: params.commands.push_back(PathCommand::close()); params.closed = true; break;
                                    }
                                }
                                if (imported.fill_color) {
                                    const auto& c = *imported.fill_color;
                                    params.fill = Fill::solid_color(Color{c[0], c[1], c[2], c[3]});
                                }
                                if (imported.stroke && imported.stroke->solid_color) {
                                    const auto& c = *imported.stroke->solid_color;
                                    params.stroke.enabled = true;
                                    params.stroke.color = Color{c[0], c[1], c[2], c[3]};
                                    params.stroke.width = imported.stroke->width.value_or(1.0f);
                                }
                                params.color = layer_color;
                                params.pos = {0.0f, 0.0f, 0.0f};
                                builder.path("chart_" + std::to_string(index), std::move(params));
                            }
                            break;
                        }
                    }
                    // SVG root clip-path/mask: the RenderPlan lane lowers it
                    // to a path mask and applies it per layer. The typed lane
                    // must do the same or a document-wide clip silently
                    // disappears while the SVG geometry renders unclipped.
                    if (layer.path_mask && !layer.path_mask->path.empty()) {
                        const auto& source = *layer.path_mask;
                        const Vec2 mask_placement =
                            shape_has_element_transform_animation(shape)
                            ? Vec2{0.0f, 0.0f} : path_placement;
                        std::vector<PathCommand> mask_commands;
                        mask_commands.reserve(source.path.size());
                        for (const auto& command : source.path) {
                            const Vec2 point{command.point[0] + mask_placement.x,
                                             command.point[1] + mask_placement.y};
                            const Vec2 c1{command.control1[0] + mask_placement.x,
                                          command.control1[1] + mask_placement.y};
                            const Vec2 c2{command.control2[0] + mask_placement.x,
                                          command.control2[1] + mask_placement.y};
                            switch (command.type) {
                                case render_plan::ShapePathCommandTypePlan::MoveTo: mask_commands.push_back(PathCommand::move_to(point)); break;
                                case render_plan::ShapePathCommandTypePlan::LineTo: mask_commands.push_back(PathCommand::line_to(point)); break;
                                case render_plan::ShapePathCommandTypePlan::QuadraticTo: mask_commands.push_back(PathCommand::quadratic_to(c1, point)); break;
                                case render_plan::ShapePathCommandTypePlan::CubicTo: mask_commands.push_back(PathCommand::cubic_to(c1, c2, point)); break;
                                case render_plan::ShapePathCommandTypePlan::Close: mask_commands.push_back(PathCommand::close()); break;
                            }
                        }
                        Vec2 mask_center{0.0f, 0.0f};
                        Vec2 mask_size{source.size[0], source.size[1]};
                        if (source.type == "path" && mask_size.x == 0.0f &&
                            mask_size.y == 0.0f) {
                            float min_x = std::numeric_limits<float>::max();
                            float min_y = std::numeric_limits<float>::max();
                            float max_x = std::numeric_limits<float>::lowest();
                            float max_y = std::numeric_limits<float>::lowest();
                            for (const auto& command : mask_commands) {
                                if (command.type == PathCommandType::Close) continue;
                                const auto include = [&](Vec2 point) {
                                    min_x = std::min(min_x, point.x);
                                    min_y = std::min(min_y, point.y);
                                    max_x = std::max(max_x, point.x);
                                    max_y = std::max(max_y, point.y);
                                };
                                include(command.p0);
                                if (command.type == PathCommandType::QuadraticTo ||
                                    command.type == PathCommandType::CubicTo)
                                    include(command.p1);
                                if (command.type == PathCommandType::CubicTo)
                                    include(command.p2);
                            }
                            mask_center = {(min_x + max_x) * 0.5f, (min_y + max_y) * 0.5f};
                            mask_size = {max_x - min_x, max_y - min_y};
                            for (auto& command : mask_commands) {
                                if (command.type == PathCommandType::Close) continue;
                                command.p0 -= mask_center;
                                if (command.type == PathCommandType::QuadraticTo ||
                                    command.type == PathCommandType::CubicTo)
                                    command.p1 -= mask_center;
                                if (command.type == PathCommandType::CubicTo)
                                    command.p2 -= mask_center;
                            }
                        }
                        Mask composite;
                        composite.initial_mode = source.mode == "subtract"
                            ? MaskCombineMode::Subtract
                            : source.mode == "intersect" ? MaskCombineMode::Intersect
                            : source.mode == "difference" ? MaskCombineMode::Difference
                            : MaskCombineMode::Add;
                        composite.type = MaskType::Path;
                        composite.pos = Vec3{
                            source.position[0] + mask_center.x + mask_placement.x,
                            source.position[1] + mask_center.y + mask_placement.y,
                            0.0f};
                        composite.size = mask_size;
                        composite.path = std::move(mask_commands);
                        composite.canvas_space = true;
                        composite.feather = source.feather;
                        composite.expansion = source.expansion;
                        composite.opacity = source.opacity;
                        composite.inverted = source.inverted;
                        builder.mask_composite(std::move(composite));
                    }
                    break;
                }
                case NodeKind::Light: {
                    if (layer.light && layer.light->kind == render_plan::LightKindPlan::Radial) {
                        const auto& light = *layer.light;
                        const Color color{
                            light.color[0] * light.intensity,
                            light.color[1] * light.intensity,
                            light.color[2] * light.intensity,
                            light.color[3]};
                        CircleParams params;
                        params.radius = light.radius;
                        params.color = color;
                        params.fill = graphics::FillStyle::radial(
                            {0.5f, 0.5f}, 0.5f,
                            {{0.0f, color}, {1.0f, Color{color.r, color.g, color.b, 0.0f}}});
                        builder.accepts_lights(false).accepts_shadows(false);
                        builder.circle("radial_light", std::move(params));
                    }
                    break;
                }
                case NodeKind::Unknown:
                    break;
            }
            for (const auto& effect : layer.effects) {
                using EffectKind = render_plan::LayerPlan::EffectKindPlan;
                switch (effect.kind) {
                    case EffectKind::GaussianBlur:
                        builder.effect(BlurParams{.radius = effect.radius});
                        break;
                    case EffectKind::DropShadow:
                        builder.effect(DropShadowParams{
                            .offset = Vec2{effect.offset[0], effect.offset[1]},
                            .color = Color{effect.effect_color[0], effect.effect_color[1],
                                           effect.effect_color[2], effect.effect_color[3]},
                            .radius = effect.radius});
                        break;
                    case EffectKind::Bloom:
                        builder.effect(BloomParams{
                            .threshold = effect.bloom_threshold,
                            .radius = effect.radius,
                            .intensity = effect.bloom_intensity});
                        break;
                    case EffectKind::Glow:
                        builder.effect(GlowParams{
                            .radius = effect.radius,
                            .intensity = effect.glow_intensity,
                            .color = Color{effect.effect_color[0], effect.effect_color[1],
                                           effect.effect_color[2], effect.effect_color[3]}});
                        break;
                    case EffectKind::ChromaticAberration:
                        builder.effect(ChromaticAberrationParams{
                            .red_offset = effect.chromatic_red_offset,
                            .blue_offset = effect.chromatic_blue_offset,
                            .offset_mode = static_cast<ChromaticOffsetMode>(effect.chromatic_offset_mode),
                            .velocity = Vec2{effect.chromatic_velocity[0], effect.chromatic_velocity[1]},
                            .center = Vec2{effect.radial_center[0], effect.radial_center[1]},
                            .red = RgbChannelTransform{
                                Vec2{effect.chromatic_red_transform[0], effect.chromatic_red_transform[1]},
                                Vec2{effect.chromatic_red_transform[2], effect.chromatic_red_transform[3]},
                                effect.chromatic_red_transform[4], effect.chromatic_red_transform[5]},
                            .green = RgbChannelTransform{
                                Vec2{effect.chromatic_green_transform[0], effect.chromatic_green_transform[1]},
                                Vec2{effect.chromatic_green_transform[2], effect.chromatic_green_transform[3]},
                                effect.chromatic_green_transform[4], effect.chromatic_green_transform[5]},
                            .blue = RgbChannelTransform{
                                Vec2{effect.chromatic_blue_transform[0], effect.chromatic_blue_transform[1]},
                                Vec2{effect.chromatic_blue_transform[2], effect.chromatic_blue_transform[3]},
                                effect.chromatic_blue_transform[4], effect.chromatic_blue_transform[5]}});
                        break;
                    case EffectKind::RoughenEdges:
                        builder.effect(RoughenEdgesParams{
                            .amount = effect.amount,
                            .scale = effect.roughen_scale,
                            .complexity = effect.roughen_complexity,
                            .evolution = effect.warp_evolution,
                            .evolution_speed = effect.warp_speed,
                            .seed = effect.roughen_seed});
                        break;
                    case EffectKind::Mosaic:
                        builder.effect(MosaicParams{.block_size = effect.block_size});
                        break;
                    case EffectKind::Halftone:
                        builder.effect(HalftoneParams{
                            .size = effect.halftone_size,
                            .angle_degrees = effect.halftone_angle,
                            .amount = effect.halftone_amount});
                        break;
                    case EffectKind::Vignette:
                        builder.effect(VignetteParams{
                            .radius = effect.radius,
                            .softness = effect.softness,
                            .amount = effect.amount,
                            .color = Color{effect.effect_color[0], effect.effect_color[1],
                                           effect.effect_color[2], effect.effect_color[3]}});
                        break;
                    case EffectKind::Noise:
                        builder.effect(NoiseParams{
                            .amount = effect.amount,
                            .seed = effect.seed,
                            .animated = effect.animated,
                            .color_mode = effect.rgb_noise ? NoiseColorMode::RGB
                                                           : NoiseColorMode::Monochrome,
                            .size = effect.noise_size,
                            .shadow_response = effect.grain_shadow_response,
                            .midtone_response = effect.grain_midtone_response,
                            .highlight_response = effect.grain_highlight_response});
                        break;
                    case EffectKind::Sharpen:
                        builder.effect(SharpenParams{
                            .amount = effect.amount,
                            .radius = effect.radius,
                            .threshold = effect.threshold});
                        break;
                    case EffectKind::Scanlines:
                        builder.effect(ScanlinesParams{
                            .axis = effect.scanlines_axis,
                            .spacing_px = effect.scanlines_spacing,
                            .amount = effect.scanlines_amount,
                            .phase = effect.scanlines_phase});
                        break;
                    case EffectKind::Catalog: {
                        if (auto params = effects::make_default_animatable_effect_params(
                                effect.canonical_effect_id)) {
                            for (const auto& value : effect.canonical_params) {
                                (void)effects::set_animatable_effect_param(
                                    *params, effect.canonical_effect_id, value.param, value.value);
                            }
                            std::visit([&](const auto& concrete) {
                                using T = std::decay_t<decltype(concrete)>;
                                if constexpr (!std::is_same_v<T, std::monostate>)
                                    builder.effect(concrete);
                            }, *params);
                        }
                        break;
                    }
                    case EffectKind::LightRays:
                        builder.effect(LightRaysParams{
                            .origin = Vec2{effect.light_rays_origin[0],
                                           effect.light_rays_origin[1]},
                            .length = effect.light_rays_length,
                            .density = effect.light_rays_density,
                            .color = Color{effect.light_rays_color[0],
                                           effect.light_rays_color[1],
                                           effect.light_rays_color[2],
                                           effect.light_rays_color[3]},
                            .decay = effect.light_rays_decay});
                        break;
                    case EffectKind::AnamorphicStreak:
                        builder.effect(AnamorphicStreakParams{
                            .threshold = effect.streak_threshold,
                            .softness = effect.streak_softness,
                            .streak_length_px = effect.streak_length,
                            .intensity = effect.streak_intensity,
                            .tint = Color{effect.streak_tint[0], effect.streak_tint[1],
                                          effect.streak_tint[2], effect.streak_tint[3]}});
                        break;
                    case EffectKind::DirectionalBlur:
                        builder.effect(DirectionalBlurParams{
                            .angle = effect.directional_angle,
                            .length = effect.directional_length,
                            .samples = effect.directional_samples});
                        break;
                    case EffectKind::CameraRing:
                        builder.effect(CameraRingParams{
                            .center = Vec2{effect.camera_ring_center[0],
                                           effect.camera_ring_center[1]},
                            .axis_scale = Vec2{effect.camera_ring_axis_scale[0],
                                               effect.camera_ring_axis_scale[1]},
                            .inner_radius = effect.camera_ring_inner_radius,
                            .outer_radius = effect.camera_ring_outer_radius,
                            .max_blur_radius = effect.camera_ring_max_blur_radius,
                            .chroma_dispersion = effect.camera_ring_chroma_dispersion,
                            .anamorphic_stretch = effect.camera_ring_anamorphic_stretch,
                            .samples = effect.camera_ring_samples});
                        break;
                    case EffectKind::Fill:
                        builder.effect(FillParams{
                            .color = Color{effect.effect_color[0], effect.effect_color[1],
                                           effect.effect_color[2], effect.effect_color[3]},
                            .amount = effect.amount,
                            .mode = effect.fill_opacity_replaces_alpha
                                ? FillMode::ReplaceAlpha : FillMode::Mix});
                        break;
                    case EffectKind::LensDistortion:
                        builder.effect(LensDistortionParams{
                            .curvature = effect.lens_curvature,
                            .center = Vec2{effect.lens_center[0], effect.lens_center[1]},
                            .scale = effect.lens_scale});
                        break;
                    case EffectKind::Bulge:
                        builder.effect(BulgeParams{
                            .center = Vec2{effect.warp_center[0], effect.warp_center[1]},
                            .amount = effect.warp_amount,
                            .radius = effect.warp_radius});
                        break;
                    case EffectKind::Twirl:
                        builder.effect(TwirlParams{
                            .center = Vec2{effect.warp_center[0], effect.warp_center[1]},
                            .angle_degrees = effect.warp_angle,
                            .radius = effect.warp_radius,
                            .falloff = effect.warp_falloff});
                        break;
                    case EffectKind::Ripple:
                        builder.effect(RippleParams{
                            .center = Vec2{effect.warp_center[0], effect.warp_center[1]},
                            .radius = effect.warp_radius,
                            .wave_speed = effect.warp_speed,
                            .width = effect.warp_width,
                            .wave_height = effect.warp_height,
                            .damping = effect.warp_damping});
                        break;
                    case EffectKind::WaveWarp:
                        builder.effect(WaveWarpParams{
                            .type = static_cast<WaveWarpParams::WaveType>(effect.wave_type),
                            .direction = Vec2{effect.warp_direction[0], effect.warp_direction[1]},
                            .amplitude = effect.amount,
                            .wavelength = effect.warp_wavelength,
                            .speed = effect.warp_speed,
                            .phase = effect.warp_phase});
                        break;
                    case EffectKind::TurbulentDisplace:
                        builder.effect(TurbulentDisplaceParams{
                            .amount = effect.amount,
                            .size = effect.warp_size,
                            .evolution = effect.warp_evolution,
                            .evolution_speed = effect.warp_speed,
                            .complexity = effect.warp_complexity});
                        break;
                    case EffectKind::RadialBlur:
                        builder.effect(RadialBlurParams{
                            .center = Vec2{effect.radial_center[0], effect.radial_center[1]},
                            .amount = effect.radial_amount,
                            .render_samples = effect.radial_render_samples,
                            .preview_samples = effect.radial_preview_samples});
                        break;
                    case EffectKind::Echo:
                        builder.effect(EchoParams{
                            .echoes = effect.echoes,
                            .decay = effect.decay,
                            .time_offset_frames = effect.time_offset_frames});
                        break;
                    case EffectKind::Halation:
                        builder.effect(HalationParams{
                            .threshold = effect.halation_threshold,
                            .softness = effect.halation_softness,
                            .radius_px = effect.halation_radius,
                            .intensity = effect.halation_intensity,
                            .tint = Color{effect.halation_tint[0], effect.halation_tint[1],
                                          effect.halation_tint[2], effect.halation_tint[3]}});
                        break;
                    default:
                        // An effect this lane cannot materialize used to vanish
                        // without a trace: the layer rendered as if the effect
                        // had never been authored. Report the drop instead of
                        // hiding it.
                        spdlog::warn(
                            "[scene-materializer] layer '{}' drops unmaterialized effect kind {}",
                            layer.name, static_cast<int>(effect.kind));
                        break;
                }
            }
        });
    }
    for (const auto& source : point_sources) {
        scene.point_light_source(source);
    }
    return scene.build();
}

}  // namespace chronon3d::compiler
