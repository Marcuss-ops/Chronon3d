#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// text_range_geometry.hpp — semantic text-range geometry
//
// The renderer shapes text once; editors and template packs need to turn a
// *byte range* of that same source into geometry that follows the real layout:
// one rectangle per physical line plus the glypht cluster spans that produce
// those rectangles.
//
// This is the primitive every documentary evidence treatment builds on:
//   * a multi-line highlighter that hugs each wrapped line,
//   * selective focus that keeps a phrase sharp and blurs the rest,
//   * quote extraction that outlines the source range,
//   * a camera that follows a sentence.
//
// Geometry is read from Chronon3D's shaped GlyphRun (x / advance_x / cluster),
// never from a character-width estimate.  The contract is header-only so the
// render graph, the software backend and the ABI can consume it without
// linking another translation unit.
// ─────────────────────────────────────────────────────────────────────────────

#include <chronon3d/text/font_engine.hpp>

#include <algorithm>
#include <cstddef>
#include <string_view>
#include <vector>

namespace chronon3d {

/// One physical line intersected by the requested byte range.
struct TextRangeLineRect {
    std::size_t line{0};
    float left{0.f};
    float top{0.f};
    float right{0.f};
    float bottom{0.f};
    /// Source bytes on this line that belong to the range.
    std::size_t source_begin{0};
    std::size_t source_end{0};
};

/// One shaped cluster intersected by the requested byte range.
struct TextRangeClusterRect {
    /// Index into the shaped glyph vector of the first glyph of the cluster.
    std::size_t cluster{0};
    std::size_t source_begin{0};
    std::size_t source_end{0};
    float left{0.f};
    float top{0.f};
    float right{0.f};
    float bottom{0.f};
};

/// Resolved geometry of a source byte range.
struct TextRangeGeometry {
    bool valid{false};
    std::size_t byte_begin{0};
    std::size_t byte_end{0};
    /// Shaped glyph span that covers the range: [first_glyph, first_glyph+glyph_count).
    std::size_t first_glyph{0};
    std::size_t glyph_count{0};
    /// Union of every line rect.
    float left{0.f};
    float top{0.f};
    float right{0.f};
    float bottom{0.f};
    std::vector<TextRangeLineRect> line_rects;
    std::vector<TextRangeClusterRect> clusters;
};

namespace text_range_detail {

inline bool is_utf8_continuation(char value) {
    return (static_cast<unsigned char>(value) & 0xC0U) == 0x80U;
}

inline bool is_utf8_boundary(std::string_view text, std::size_t offset) {
    return offset == text.size() || !is_utf8_continuation(text[offset]);
}

inline std::size_t physical_line(std::string_view text, std::size_t offset) {
    const auto end = text.begin() + static_cast<std::ptrdiff_t>(std::min(offset, text.size()));
    return static_cast<std::size_t>(std::count(text.begin(), end, '\n'));
}

} // namespace text_range_detail

/// Resolve `[byte_begin, byte_end)` against a shaped run and its source text.
///
/// Requirements:
///   * `byte_begin < byte_end <= source_text.size()`;
///   * both offsets are UTF-8 boundaries;
///   * `run.glyphs[i].cluster` is the byte offset of that glyph's cluster in
///     `source_text` (the value Chronon3D shaping already writes).
///
/// A range that does not intersect any glyph returns `valid == false` with
/// empty vectors rather than a made-up box.  Newlines in `source_text` split
/// the range into one line rect per physical line, using the glyph baseline
/// plus the run's ascent/descent for the vertical extent.
[[nodiscard]] inline TextRangeGeometry resolve_text_range_geometry(
    const GlyphRun& run,
    std::string_view source_text,
    std::size_t byte_begin,
    std::size_t byte_end) {

    TextRangeGeometry result;
    result.byte_begin = byte_begin;
    result.byte_end = byte_end;

    if (byte_begin >= byte_end || byte_end > source_text.size() ||
        !text_range_detail::is_utf8_boundary(source_text, byte_begin) ||
        !text_range_detail::is_utf8_boundary(source_text, byte_end) ||
        run.glyphs.empty()) {
        return result;
    }

    // HarfBuzz may place several glyphs (a ligature) on one cluster.  The
    // cluster's source extent runs to the next distinct cluster offset.
    std::vector<std::size_t> cluster_offsets;
    cluster_offsets.reserve(run.glyphs.size());
    for (const GlyphPosition& glyph : run.glyphs) {
        cluster_offsets.push_back(std::min<std::size_t>(glyph.cluster, source_text.size()));
    }
    std::sort(cluster_offsets.begin(), cluster_offsets.end());
    cluster_offsets.erase(std::unique(cluster_offsets.begin(), cluster_offsets.end()),
                          cluster_offsets.end());

    struct GlyphSpan {
        std::size_t begin{0};
        std::size_t end{0};
        float left{0.f};
        float right{0.f};
        float baseline{0.f};
        std::size_t glyph_index{0};
    };

    std::vector<GlyphSpan> spans;
    spans.reserve(run.glyphs.size());
    std::size_t first_glyph = run.glyphs.size();
    std::size_t last_glyph = 0;

    for (std::size_t i = 0; i < run.glyphs.size(); ++i) {
        const GlyphPosition& glyph = run.glyphs[i];
        const std::size_t begin = std::min<std::size_t>(glyph.cluster, source_text.size());
        const auto next = std::upper_bound(cluster_offsets.begin(), cluster_offsets.end(), begin);
        std::size_t end = next == cluster_offsets.end() ? source_text.size() : *next;
        if (end <= begin) end = std::min(begin + 1, source_text.size());

        if (begin >= byte_end || end <= byte_begin) continue;

        const float left = std::min(glyph.x, glyph.x + glyph.advance_x);
        const float right = std::max(glyph.x, glyph.x + glyph.advance_x);
        spans.push_back({begin, end, left, right, glyph.y, i});
        first_glyph = std::min(first_glyph, i);
        last_glyph = std::max(last_glyph, i + 1);
    }

    if (spans.empty()) return result;

    result.valid = true;
    result.first_glyph = first_glyph;
    result.glyph_count = last_glyph - first_glyph;

    struct LineAccumulator {
        std::size_t line{0};
        std::size_t source_begin{static_cast<std::size_t>(-1)};
        std::size_t source_end{0};
        float left{0.f};
        float top{0.f};
        float right{0.f};
        float bottom{0.f};
        bool seen{false};
    };

    std::vector<LineAccumulator> lines;
    for (const GlyphSpan& span : spans) {
        const std::size_t line = text_range_detail::physical_line(source_text, span.begin);
        auto found = std::find_if(lines.begin(), lines.end(),
                                  [line](const LineAccumulator& value) { return value.line == line; });
        if (found == lines.end()) {
            lines.push_back(LineAccumulator{line, span.begin, span.end, span.left,
                                            span.baseline - run.ascent, span.right,
                                            span.baseline + run.descent, true});
            continue;
        }
        found->source_begin = std::min(found->source_begin, span.begin);
        found->source_end = std::max(found->source_end, span.end);
        found->left = std::min(found->left, span.left);
        found->right = std::max(found->right, span.right);
        found->top = std::min(found->top, span.baseline - run.ascent);
        found->bottom = std::max(found->bottom, span.baseline + run.descent);
    }

    std::sort(lines.begin(), lines.end(),
              [](const LineAccumulator& lhs, const LineAccumulator& rhs) {
                  return lhs.line < rhs.line;
              });

    bool first = true;
    for (const LineAccumulator& line : lines) {
        result.line_rects.push_back({line.line, line.left, line.top, line.right,
                                     line.bottom, line.source_begin, line.source_end});
        if (first) {
            result.left = line.left;
            result.top = line.top;
            result.right = line.right;
            result.bottom = line.bottom;
            first = false;
        } else {
            result.left = std::min(result.left, line.left);
            result.top = std::min(result.top, line.top);
            result.right = std::max(result.right, line.right);
            result.bottom = std::max(result.bottom, line.bottom);
        }
    }

    for (const GlyphSpan& span : spans) {
        const bool duplicate = std::any_of(
            result.clusters.begin(), result.clusters.end(),
            [&span](const TextRangeClusterRect& cluster) {
                return cluster.source_begin == span.begin && cluster.source_end == span.end;
            });
        if (duplicate) continue;
        const float top = span.baseline - run.ascent;
        const float bottom = span.baseline + run.descent;
        result.clusters.push_back({span.glyph_index, span.begin, span.end, span.left,
                                   top, span.right, bottom});
    }

    return result;
}

} // namespace chronon3d
