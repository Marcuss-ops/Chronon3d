#pragma once

#include <chronon3d/render_graph/nodes/basic_nodes_common.hpp>
#include <chronon3d/core/hash/hash_primitives.hpp>
#include <chronon3d/cache/framebuffer_copy.hpp>
#include <span>
#include <algorithm>
#include <string>
#include <vector>

namespace chronon3d::graph {

class MaskNode final : public RenderGraphNode {
public:
    MaskNode(Mask mask,
              Frame cache_frame = Frame{-1},
              std::vector<std::string> text_sources = {},
              Mat4 canvas_from_local = Mat4{1.0f},
              RenderNodeCachePolicy policy = static_memory_cache("mask"),
              bool source_surface_coordinates = false)
        : RenderGraphNode(policy), m_mask(std::move(mask)),
          m_source_surface_coordinates(source_surface_coordinates),
          m_cache_frame(cache_frame), m_text_sources(std::move(text_sources)),
          m_canvas_from_local(std::move(canvas_from_local)) {}

    RenderGraphNodeKind kind() const noexcept override { return RenderGraphNodeKind::Mask; }
    std::string_view name() const noexcept override { return "Mask"; }
    bool has_compiled_recorder() const noexcept override { return true; }

    std::optional<raster::BBox> predicted_bbox(
        const RenderGraphContext&,
        std::span<const std::optional<raster::BBox>> input_bboxes = {}
    ) const override {
        if (input_bboxes.empty()) return std::nullopt;
        return input_bboxes[0];
    }

    cache::NodeCacheKey cache_key(const RenderGraphContext& ctx) const override {
        return cache::NodeCacheKey{
            .scope = "mask",
            .frame = cache_frame_for_policy(
                cache_policy(), ctx.frame_input.frame, m_cache_frame),
            .width = ctx.frame_input.width,
            .height = ctx.frame_input.height,
            .params_hash = hash_combine(
                hash_combine(
                    hash_combine(hash_string("chronon.mask-node.v4"),
                                 hash_mask_v2(m_mask)),
                    static_cast<u64>(ctx.policy.modular_coordinates)),
                hash_combine(
                    hash_combine(static_cast<u64>(m_source_surface_coordinates),
                                 hash_mat4_v2(m_canvas_from_local)),
                    hash_text_sources())),
            .params_version = 4
        };
    }

    /// Defined in `src/render_graph/nodes/mask_node.cpp`: the implementation
    /// needs the src-local native-surface helpers, which public headers must
    /// not include.
    NodeExecResult execute(RenderGraphContext& ctx, std::span<const FramebufferRef> inputs, std::span<const std::optional<raster::BBox>> input_bboxes) override;

private:
    [[nodiscard]] std::uint64_t hash_text_sources() const {
        std::uint64_t seed = hash_combine(
            hash_string("chronon.mask-text-sources.v1"),
            static_cast<u64>(m_text_sources.size()));
        for (const auto& source : m_text_sources)
            seed = hash_combine(seed, hash_string(source));
        return seed;
    }

    [[nodiscard]] std::shared_ptr<Framebuffer> build_alpha_cache(
        i32 width,
        i32 height,
        i32 origin_x,
        i32 origin_y,
        i32 canvas_width,
        i32 canvas_height,
        bool modular_coordinates,
        const TextMaskSampler* text_sampler
    ) const {
        if (!modular_coordinates) {
            return text_sampler
                ? rasterize_mask_alpha(m_mask, Mat4{1.0f}, width, height,
                    origin_x, origin_y, *text_sampler)
                : rasterize_mask_alpha(m_mask, Mat4{1.0f}, width, height);
        }
        Mat4 layer_inverse{1.0f};
        if (m_source_surface_coordinates) {
            layer_inverse[3].x = static_cast<f32>(origin_x) -
                static_cast<f32>(width) * 0.5f;
            layer_inverse[3].y = static_cast<f32>(origin_y) -
                static_cast<f32>(height) * 0.5f;
        } else {
            layer_inverse[3].x = static_cast<f32>(origin_x) - static_cast<f32>(canvas_width) * 0.5f;
            layer_inverse[3].y = static_cast<f32>(origin_y) - static_cast<f32>(canvas_height) * 0.5f;
        }
        return text_sampler
            ? rasterize_mask_alpha(m_mask, layer_inverse, width, height,
                origin_x, origin_y, *text_sampler)
            : rasterize_mask_alpha(m_mask, layer_inverse, width, height);
    }

    [[nodiscard]] std::uint64_t mask_alpha_cache_key(
        i32 width,
        i32 height,
        i32 origin_x,
        i32 origin_y,
        i32 canvas_width,
        i32 canvas_height,
        bool modular_coordinates
    ) const {
        std::uint64_t seed = core::hash::hash_combine(
            hash_string("chronon.mask-alpha-cache.v2"), hash_mask_v2(m_mask));
        seed = core::hash::hash_combine(seed, static_cast<std::uint64_t>(width));
        seed = core::hash::hash_combine(seed, static_cast<std::uint64_t>(height));
        seed = core::hash::hash_combine(seed, static_cast<std::uint64_t>(origin_x));
        seed = core::hash::hash_combine(seed, static_cast<std::uint64_t>(origin_y));
        seed = core::hash::hash_combine(seed, static_cast<std::uint64_t>(canvas_width));
        seed = core::hash::hash_combine(seed, static_cast<std::uint64_t>(canvas_height));
        seed = core::hash::hash_combine(seed, static_cast<std::uint64_t>(modular_coordinates));
        seed = core::hash::hash_combine(
            seed, static_cast<std::uint64_t>(m_source_surface_coordinates));
        seed = core::hash::hash_combine(seed, hash_mat4_v2(m_canvas_from_local));
        seed = core::hash::hash_combine(
            seed, static_cast<std::uint64_t>(m_cache_frame >= 0 ? m_cache_frame : -1));
        return seed;
    }

    Mask m_mask;
    // Video sources are masked in their decoded, zero-origin surface before
    // the layer transform. Other layer masks are interpreted in canvas space.
    bool m_source_surface_coordinates{false};
    Frame m_cache_frame{-1};
    std::vector<std::string> m_text_sources;
    Mat4 m_canvas_from_local{1.0f};
    mutable std::shared_ptr<Framebuffer> m_alpha_cache;
    mutable std::uint64_t m_alpha_cache_key{0};
};

} // namespace chronon3d::graph
