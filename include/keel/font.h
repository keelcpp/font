#pragma once

#include "keel/array.h"
#include "keel/core.h"
#include "keel/md_ref.h"
#include "keel/memory.h"
#include "keel/ref.h"
#include "keel/result.h"
#include "keel/small_array.h"
#include "keel/static_array.h"
#include "keel/string.h"

namespace keel::font {

/// Packs a 4-character OpenType table or variation axis tag (e.g. `make_tag('w','g','h','t')`).
[[nodiscard]] constexpr u32 make_tag(char a, char b, char c, char d) noexcept {
    return (as<u32>(as<u8>(a)) << 24u) | (as<u32>(as<u8>(b)) << 16u) |
           (as<u32>(as<u8>(c)) << 8u) | as<u32>(as<u8>(d));
}

/// Vertical autohinting & advance snapping policy.
enum class Hinting : u8 {
    None = 0,   ///< Unhinted outlines, linear subpixel advances
    Light = 1,  ///< Vertical blue-zone + horizontal stem snapping, subpixel horizontal advances & phases
    Normal = 2, ///< Vertical blue-zone + horizontal stem snapping + integer-snapped horizontal advances
};

/// Variable font axis descriptor parsed from OpenType `fvar`.
struct VariationAxis {
    u32 tag{0};              ///< OpenType 4-byte axis tag (`wght`, `wdth`, `slnt`, `ital`, `opsz`, ...)
    f32 min_value{0.0f};     ///< Minimum user-space coordinate
    f32 default_value{0.0f}; ///< Default user-space coordinate
    f32 max_value{0.0f};     ///< Maximum user-space coordinate
    u16 flags{0};            ///< OpenType axis flags (bit 0 = HIDDEN_AXIS)
    u16 name_id{0};          ///< `name` table ID for localized axis label
};

/// User-space variation axis assignment (e.g. `{make_tag('w','g','h','t'), 700.0f}`).
struct VariationCoord {
    u32 tag{0};
    f32 value{0.0f};
};

/// Named variable font instance descriptor parsed from OpenType `fvar`.
struct NamedInstance {
    u16 subfamily_name_id{0};
    SmallArray<f32, 8> coords; ///< User-space coordinates ordered by `FontFace::axes()`

    NamedInstance() noexcept = default;
    explicit NamedInstance(Allocator* alloc) noexcept : coords(alloc) {}
};

/// Scaled per-glyph geometric & advance metrics (computed without rasterizing a bitmap).
struct GlyphMetrics {
    f32 advance_px{0.0f};
    f32 lsb_px{0.0f};
    f32 min_x{0.0f};
    f32 min_y{0.0f};
    f32 max_x{0.0f};
    f32 max_y{0.0f};
    bool empty{true};
};

/// Callback sink for vector outline extraction (coordinates in pixels, Y-down relative to baseline).
struct OutlineSink {
    void* user{nullptr};
    void (*move_to)(void* user, f32 x, f32 y){nullptr};
    void (*line_to)(void* user, f32 x, f32 y){nullptr};
    void (*quad_to)(void* user, f32 cx, f32 cy, f32 x, f32 y){nullptr};
    void (*cubic_to)(void* user, f32 c1x, f32 c1y, f32 c2x, f32 c2y, f32 x, f32 y){nullptr};
    void (*close)(void* user){nullptr};
};

/// Concept for strongly-typed outline visitors usable directly with `FontFace::extract_outline`.
template <typename V>
concept OutlineVisitor = requires(V& v, f32 x, f32 y) {
    v.move_to(x, y);
    v.line_to(x, y);
    v.quad_to(x, y, x, y);
    v.cubic_to(x, y, x, y, x, y);
    v.close();
};

/// Parameters controlling single-glyph rasterization and outline extraction.
struct RasterOptions {
    Hinting hinting{Hinting::Light};
    bool subpixel{false};         ///< 3x horizontal LCD subpixel rasterization + 5-tap balanced FIR filter (RGB)
    u8 subpixel_phase{0};         ///< Horizontal quarter-pixel phase [0..3] (honored when hinting != Normal)
    bool synthetic_bold{false};   ///< Smooth morphological horizontal + subtle vertical embolden
    bool synthetic_italic{false}; ///< Horizontal slant shear (0.18)
};

/// Rasterized glyph bitmap and placement metrics.
struct GlyphBitmap {
    Array<u8> pixels;        ///< 1 byte/px (Grayscale) or 3 bytes/px RGB (LCD subpixel)
    u16 width{0};            ///< Width in logical pixels (LCD stores width * 3 bytes per row)
    u16 height{0};           ///< Height in pixels
    u16 stride_bytes{0};     ///< Row stride in bytes
    i16 bearing_x{0};        ///< Horizontal offset from pen origin to left bitmap edge (pixels)
    i16 bearing_y{0};        ///< Vertical offset from baseline up to top bitmap edge (pixels)
    f32 advance_px{0.0f};    ///< Horizontal pen advance in pixels
    bool is_subpixel{false}; ///< True if `pixels` contains 3-channel RGB LCD coverage
    bool empty{true};        ///< True for whitespace or empty glyphs (only `advance_px` applies)

    GlyphBitmap() noexcept = default;
    explicit GlyphBitmap(Allocator* alloc) noexcept : pixels(alloc) {}

    /// Row-major `height x stride_bytes` byte matrix view (empty when `empty == true`).
    [[nodiscard]] RowMatRef<u8> view() const noexcept KEEL_LIFETIMEBOUND {
        const usize n = as<usize>(height) * as<usize>(stride_bytes);
        if (empty || n == 0u || pixels.size() < n) {
            return {};
        }
        return RowMatRef<u8>(ArrayRef<u8>(pixels.data(), n), as<usize>(height),
                             as<usize>(stride_bytes));
    }

    /// Mutable row-major `height x stride_bytes` byte matrix view (empty when `empty == true`).
    [[nodiscard]] MutRowMatRef<u8> mut_view() noexcept KEEL_LIFETIMEBOUND {
        const usize n = as<usize>(height) * as<usize>(stride_bytes);
        if (empty || n == 0u || pixels.size() < n) {
            return {};
        }
        return MutRowMatRef<u8>(MutArrayRef<u8>(pixels.data(), n), as<usize>(height),
                                as<usize>(stride_bytes));
    }
};

/// Reusable scratch memory to avoid per-glyph heap allocations during rasterization.
struct RasterScratch {
    struct Segment {
        f32 x0{0.0f};
        f32 y0{0.0f};
        f32 x1{0.0f};
        f32 y1{0.0f};
    };

    Allocator* allocator{nullptr};
    Array<Segment> segments;
    Array<f32> delta_buf;
    Array<f32> coverage_buf;
    Array<f32> bold_row_scratch;
    Array<u16> end_pts;
    Array<u8> flags;
    Array<i32> raw_x;
    Array<i32> raw_y;
    Array<f32> pts_x;
    Array<f32> pts_y;
    Array<f32> var_delta_x;
    Array<f32> var_delta_y;
    Array<f32> tuple_delta_x;
    Array<f32> tuple_delta_y;
    Array<u8> var_touched;
    Array<u32> var_point_indices;
    Array<u32> shared_point_indices;

    RasterScratch() noexcept;
    explicit RasterScratch(Allocator* alloc) noexcept;

    /// Releases retained heap capacity across all scratch buffers while preserving `allocator`.
    void release() noexcept;
};

/// Decoded SFNT (`.ttf` / `.ttc` / `.otf`) font face with zero third-party dependencies.
///
/// Supports TrueType (`glyf`/`loca`, simple & composite), OpenType CFF v1 (`CFF `),
/// TrueType Variable Fonts (`fvar`/`avar`/`gvar` with IUP/`HVAR`), Unicode `cmap` (12/4/6/0)
/// with O(1) ASCII LUT, `kern` + `GPOS` PairPos kerning, blue-zone + horizontal stem hinting,
/// vector outline extraction, analytical scanline AA, synthetic bold/italic, and 5-tap LCD subpixel.
///
/// Supports both non-owning views (`from_bytes` / `load`, where the caller keeps the buffer alive)
/// and self-contained byte ownership (`from_owned` / `from_file` / `load_owned`).
class FontFace {
public:
    FontFace() noexcept;
    explicit FontFace(Allocator* alloc) noexcept;
    FontFace(const FontFace&) = delete;
    FontFace& operator=(const FontFace&) = delete;
    FontFace(FontFace&& other) noexcept;
    FontFace& operator=(FontFace&& other) noexcept;

    /// Returns the number of font faces stored in `data` (`1` for TTF/OTF, `N` for TTC, `0` if invalid).
    [[nodiscard]] static u32 face_count(ByteRef data) noexcept;

    /// Parses SFNT font tables from non-owning memory buffer (`face_index` selects a face inside `.ttc`).
    [[nodiscard]] static Result<FontFace> from_bytes(ByteRef data, u32 face_index = 0u,
                                                     Allocator* alloc = nullptr);

    /// Parses SFNT font tables taking ownership of `bytes` so the caller does not need a wrapper struct.
    [[nodiscard]] static Result<FontFace> from_owned(Array<u8> bytes, u32 face_index = 0u,
                                                     Allocator* alloc = nullptr);

    /// Reads a font file from `path` into owned memory and parses the requested `face_index`.
    [[nodiscard]] static Result<FontFace> from_file(StringRef path, u32 face_index = 0u,
                                                    Allocator* alloc = nullptr);

    /// Parses SFNT font tables from non-owning memory buffer (`face_index` selects a face inside `.ttc`).
    [[nodiscard]] Error load(ByteRef data, u32 face_index = 0u, Allocator* alloc = nullptr);

    /// Parses SFNT font tables taking ownership of `bytes`.
    [[nodiscard]] Error load_owned(Array<u8> bytes, u32 face_index = 0u, Allocator* alloc = nullptr);

    // --- Core Font Metadata & Vertical Metrics ---
    [[nodiscard]] bool is_valid() const noexcept { return m_valid; }
    [[nodiscard]] bool owns_data() const noexcept { return !m_owned_data.empty(); }
    [[nodiscard]] ByteRef bytes() const noexcept KEEL_LIFETIMEBOUND { return m_data; }
    [[nodiscard]] bool is_cff() const noexcept { return m_is_cff; }
    [[nodiscard]] u16 units_per_em() const noexcept { return m_units_per_em; }
    [[nodiscard]] u16 num_glyphs() const noexcept { return m_num_glyphs; }
    [[nodiscard]] i16 ascender() const noexcept { return m_ascender; }
    [[nodiscard]] i16 descender() const noexcept { return m_descender; }
    [[nodiscard]] i16 line_gap() const noexcept { return m_line_gap; }
    [[nodiscard]] i16 cap_height() const noexcept { return m_cap_height; }
    [[nodiscard]] i16 x_height() const noexcept { return m_x_height; }
    [[nodiscard]] i16 underline_position() const noexcept { return m_underline_pos; }
    [[nodiscard]] i16 underline_thickness() const noexcept { return m_underline_thickness; }
    [[nodiscard]] i16 strikeout_position() const noexcept { return m_strikeout_pos; }
    [[nodiscard]] i16 strikeout_size() const noexcept { return m_strikeout_size; }
    [[nodiscard]] u16 weight_class() const noexcept { return m_weight_class; }
    [[nodiscard]] bool is_italic() const noexcept { return m_is_italic; }
    [[nodiscard]] bool is_monospace() const noexcept { return m_is_monospace; }
    [[nodiscard]] bool has_kerning() const noexcept {
        return m_kern_offset != 0u || !m_gpos_kern_lookups.empty();
    }
    [[nodiscard]] StringRef family_name() const noexcept KEEL_LIFETIMEBOUND {
        return StringRef(m_family_name.data(), m_family_name.size());
    }
    [[nodiscard]] StringRef subfamily_name() const noexcept KEEL_LIFETIMEBOUND {
        return StringRef(m_subfamily_name.data(), m_subfamily_name.size());
    }

    // --- Variable Font API (`fvar` / `avar` / `gvar` / `HVAR`) ---
    [[nodiscard]] bool is_variable() const noexcept { return !m_axes.empty(); }
    [[nodiscard]] usize axis_count() const noexcept { return m_axes.size(); }
    [[nodiscard]] ArrayRef<VariationAxis> axes() const noexcept KEEL_LIFETIMEBOUND {
        return ArrayRef<VariationAxis>(m_axes.data(), m_axes.size());
    }
    [[nodiscard]] ArrayRef<NamedInstance> named_instances() const noexcept KEEL_LIFETIMEBOUND {
        return ArrayRef<NamedInstance>(m_named_instances.data(), m_named_instances.size());
    }
    [[nodiscard]] ArrayRef<f32> normalized_coords() const noexcept KEEL_LIFETIMEBOUND {
        return ArrayRef<f32>(m_norm_coords.data(), m_norm_coords.size());
    }
    [[nodiscard]] Error set_variation(u32 axis_tag, f32 user_value) noexcept;
    [[nodiscard]] Error set_variations(ArrayRef<VariationCoord> coords) noexcept;
    [[nodiscard]] Error set_named_instance(usize instance_index) noexcept;
    void reset_variations() noexcept;

    // --- Fast Glyph Lookup, Kerning & Unrasterized Metrics ---
    /// Maps a Unicode codepoint to a font glyph index (`0` = `.notdef`). O(1) for ASCII [0..127].
    [[nodiscard]] u32 glyph_index(u32 codepoint) const noexcept;

    /// Returns horizontal kerning adjustment in font units between two glyph indices.
    [[nodiscard]] i32 kerning_units(u32 left_glyph, u32 right_glyph) const noexcept;

    /// Returns scaled horizontal kerning adjustment in pixels between two glyph indices.
    [[nodiscard]] f32 kerning_px(u32 left_glyph, u32 right_glyph, f32 font_size_px,
                                 Hinting hinting = Hinting::Light) const noexcept;

    /// Returns unscaled horizontal advance width in font units (incorporating `HVAR`/`gvar` when variable).
    [[nodiscard]] u16 advance_width_units(u32 glyph_index) const noexcept;

    /// Returns unscaled left side bearing in font units.
    [[nodiscard]] i16 left_side_bearing_units(u32 glyph_index) const noexcept;

    /// Returns scaled horizontal advance width in pixels without rasterizing a bitmap.
    [[nodiscard]] f32 advance_width_px(u32 glyph_index, f32 font_size_px,
                                       Hinting hinting = Hinting::Light,
                                       bool synthetic_bold = false) const noexcept;

    /// Computes scaled advance and bounding box for `glyph_index` without rasterizing a bitmap.
    [[nodiscard]] Result<GlyphMetrics> glyph_metrics(u32 glyph_index, f32 font_size_px,
                                                     Hinting hinting = Hinting::Light,
                                                     RasterScratch* scratch = nullptr) const;

    // --- Vector Outline Extraction & Analytical Rasterization ---
    /// Emits vector glyph contours (MoveTo / LineTo / QuadTo / CubicTo / Close) in pixel space (Y-down).
    [[nodiscard]] Error extract_outline(u32 glyph_index, f32 font_size_px,
                                        const OutlineSink& sink,
                                        RasterScratch* scratch = nullptr) const {
        return extract_outline(glyph_index, font_size_px, RasterOptions{}, sink, scratch);
    }
    [[nodiscard]] Error extract_outline(u32 glyph_index, f32 font_size_px,
                                        const RasterOptions& opts, const OutlineSink& sink,
                                        RasterScratch* scratch = nullptr) const;

    /// Strongly-typed visitor overload for vector outline extraction (zero virtual / void* boilerplate).
    template <OutlineVisitor Visitor>
    [[nodiscard]] Error extract_outline(u32 glyph_index, f32 font_size_px, Visitor& visitor,
                                        RasterScratch* scratch = nullptr) const {
        return extract_outline(glyph_index, font_size_px, RasterOptions{}, visitor, scratch);
    }
    template <OutlineVisitor Visitor>
    [[nodiscard]] Error extract_outline(u32 glyph_index, f32 font_size_px,
                                        const RasterOptions& opts, Visitor& visitor,
                                        RasterScratch* scratch = nullptr) const {
        OutlineSink sink{};
        sink.user = &visitor;
        sink.move_to = [](void* u, f32 x, f32 y) { static_cast<Visitor*>(u)->move_to(x, y); };
        sink.line_to = [](void* u, f32 x, f32 y) { static_cast<Visitor*>(u)->line_to(x, y); };
        sink.quad_to = [](void* u, f32 cx, f32 cy, f32 x, f32 y) {
            static_cast<Visitor*>(u)->quad_to(cx, cy, x, y);
        };
        sink.cubic_to = [](void* u, f32 c1x, f32 c1y, f32 c2x, f32 c2y, f32 x, f32 y) {
            static_cast<Visitor*>(u)->cubic_to(c1x, c1y, c2x, c2y, x, y);
        };
        sink.close = [](void* u) { static_cast<Visitor*>(u)->close(); };
        return extract_outline(glyph_index, font_size_px, opts, sink, scratch);
    }

    /// Zero-alloc hot-path rasterization into reusable `out` (`out.pixels` capacity is preserved).
    [[nodiscard]] Error rasterize(u32 glyph_index, f32 font_size_px, GlyphBitmap& out,
                                  RasterScratch* scratch = nullptr) const {
        return rasterize(glyph_index, font_size_px, RasterOptions{}, out, scratch);
    }
    [[nodiscard]] Error rasterize(u32 glyph_index, f32 font_size_px, const RasterOptions& opts,
                                  GlyphBitmap& out, RasterScratch* scratch = nullptr) const;

    /// Value-returning single-glyph rasterization convenience overload.
    [[nodiscard]] Result<GlyphBitmap> rasterize(u32 glyph_index, f32 font_size_px,
                                                const RasterOptions& opts = {},
                                                RasterScratch* scratch = nullptr,
                                                Allocator* alloc = nullptr) const;

private:
    struct TableRecord {
        u32 offset{0};
        u32 length{0};
    };

    struct AvarSegment {
        f32 from_coord{0.0f};
        f32 to_coord{0.0f};
    };

    struct CffIndex {
        u32 count{0};
        u8 off_size{0};
        u32 offsets_start{0};
        u32 data_start{0};
        u32 end_offset{0};
    };

    struct CffFdInfo {
        u32 private_offset{0};
        u32 private_size{0};
        CffIndex local_subrs{};
    };

    struct OutlineBuilder {
        Array<RasterScratch::Segment>* segments{nullptr};
        const OutlineSink* sink{nullptr};
        f32 cur_x{0.0f};
        f32 cur_y{0.0f};
        f32 start_x{0.0f};
        f32 start_y{0.0f};
        bool has_contour{false};

        void move_to(f32 x, f32 y);
        void line_to(f32 x, f32 y);
        void quad_to(f32 cx, f32 cy, f32 x, f32 y, f32 flatness);
        void cubic_to(f32 c1x, f32 c1y, f32 c2x, f32 c2y, f32 x, f32 y, f32 flatness);
        void close_contour();
    };

    struct HintParams {
        bool enabled{false};
        bool use_x_height{true};
        bool snap_stems{false};
        bool snap_vertical_stems{false};
        f32 scale{1.0f};
        f32 x_mul{1.0f};
        f32 descender_units{0.0f};
        f32 x_height_units{0.0f};
        f32 cap_height_units{0.0f};
        f32 descender_px{0.0f};
        f32 x_height_px{0.0f};
        f32 cap_height_px{0.0f};
        f32 overshoot_clamp_units{0.0f};

        [[nodiscard]] f32 map_y(f32 fy) const noexcept;
    };

    struct Transform2D {
        f32 scale_x{1.0f};
        f32 italic_shear{0.0f};
        f32 shift_x{0.0f};
        f32 embolden_x{0.0f}; ///< Outline-space bold strength X (font units per side)
        f32 embolden_y{0.0f}; ///< Outline-space bold strength Y (font units per side)
        HintParams hint{};

        [[nodiscard]] f32 transform_y_up(f32 fy) const noexcept { return hint.map_y(fy); }
        [[nodiscard]] f32 transform_x(f32 fx, f32 py_up) const noexcept {
            return fx * scale_x + italic_shear * py_up + shift_x;
        }
    };

    [[nodiscard]] bool read_u8(usize off, u8& out) const noexcept;
    [[nodiscard]] bool read_u16(usize off, u16& out) const noexcept;
    [[nodiscard]] bool read_i16(usize off, i16& out) const noexcept;
    [[nodiscard]] bool read_u32(usize off, u32& out) const noexcept;
    [[nodiscard]] bool read_i32(usize off, i32& out) const noexcept;

    [[nodiscard]] u32 lookup_cmap_uncached(u32 codepoint) const noexcept;
    [[nodiscard]] bool parse_cmap(u32 offset, u32 length) noexcept;
    [[nodiscard]] bool parse_name(u32 offset, u32 length) noexcept;
    [[nodiscard]] bool parse_gpos(u32 offset, u32 length);
    [[nodiscard]] bool parse_fvar(u32 offset, u32 length);
    [[nodiscard]] bool parse_avar(u32 offset, u32 length);
    [[nodiscard]] bool parse_gvar(u32 offset, u32 length) noexcept;
    [[nodiscard]] bool parse_hvar(u32 offset, u32 length) noexcept;
    [[nodiscard]] bool parse_cff(u32 offset, u32 length);
    [[nodiscard]] bool parse_cff_index(usize off, CffIndex& out) const noexcept;
    [[nodiscard]] bool get_cff_index_item(const CffIndex& idx, u32 i, u32& out_off,
                                          u32& out_len) const noexcept;
    [[nodiscard]] bool parse_cff_private_dict(u32 priv_off, u32 priv_size,
                                              CffFdInfo& out_fd) const noexcept;

    [[nodiscard]] f32 normalize_axis_value(usize axis_idx, f32 user_value) const noexcept;
    void update_has_active_variation() noexcept;
    [[nodiscard]] f32 evaluate_hvar_advance_delta(u32 glyph_index) const noexcept;
    [[nodiscard]] f32 evaluate_item_variation_store(u32 ivs_off, u16 outer_idx,
                                                    u16 inner_idx) const noexcept;
    void apply_gvar_deltas(u32 glyph_index, const Array<i32>& orig_x, const Array<i32>& orig_y,
                           const Array<u16>& end_pts, u32 num_pts, RasterScratch& scratch) const;

    [[nodiscard]] bool get_glyph_byte_range(u32 glyph_index, u32& out_off,
                                            u32& out_len) const noexcept;
    [[nodiscard]] Transform2D make_transform(f32 font_size_px,
                                             const RasterOptions& opts) const noexcept;
    void apply_horizontal_stem_snapping(Array<f32>& pts_x, Array<f32>& pts_y,
                                        const Array<u8>& flags, const Array<u16>& end_pts,
                                        const HintParams& hint) const noexcept;
    void apply_vertical_stem_snapping(Array<f32>& pts_x, Array<f32>& pts_y, const Array<u8>& flags,
                                      const Array<u16>& end_pts,
                                      const HintParams& hint) const noexcept;

    [[nodiscard]] bool extract_ttf_glyph_outline(
        u32 glyph_index, f32 m00, f32 m01, f32 m10, f32 m11, f32 tx, f32 ty, const Transform2D& xf,
        f32 flatness, u32 depth, OutlineBuilder& out, RasterScratch& scratch,
        Array<f32>* out_points_x = nullptr, Array<f32>* out_points_y = nullptr) const;

    [[nodiscard]] bool extract_cff_glyph_outline(u32 glyph_index, const Transform2D& xf,
                                                 f32 flatness, OutlineBuilder& out) const;

    [[nodiscard]] i32 lookup_gpos_kern_subtable(u32 subtable_off, u32 left_glyph,
                                                u32 right_glyph) const noexcept;
    [[nodiscard]] i32 lookup_coverage_index(u32 cov_off, u32 glyph_id) const noexcept;
    [[nodiscard]] u16 lookup_class_def(u32 class_def_off, u32 glyph_id) const noexcept;

    void compute_glyph_units_bbox(u32 glyph_index, i16& out_y_min, i16& out_y_max) const;
    [[nodiscard]] Error parse_sfnt(ByteRef data, u32 face_index);
    void reset_moved_from() noexcept;

    Allocator* m_alloc{nullptr};
    Array<u8> m_owned_data;
    ByteRef m_data{};
    bool m_valid{false};
    bool m_is_cff{false};

    // Core SFNT metrics & metadata
    u16 m_units_per_em{1000u};
    u16 m_num_glyphs{0u};
    u16 m_num_h_metrics{0u};
    i16 m_index_to_loc_format{0};
    i16 m_ascender{800};
    i16 m_descender{-200};
    i16 m_line_gap{0};
    i16 m_cap_height{700};
    i16 m_x_height{500};
    i16 m_descender_blue{-200};
    i16 m_underline_pos{-100};
    i16 m_underline_thickness{50};
    i16 m_strikeout_pos{260};
    i16 m_strikeout_size{50};
    u16 m_weight_class{400u};
    bool m_is_italic{false};
    bool m_is_monospace{false};
    SmallString<64> m_family_name{};
    SmallString<64> m_subfamily_name{};

    // O(1) ASCII glyph lookup cache
    StaticArray<u32, 128> m_ascii_glyphs{};

    // Table offsets
    u32 m_hmtx_offset{0u};
    u32 m_loca_offset{0u};
    u32 m_loca_length{0u};
    u32 m_glyf_offset{0u};
    u32 m_glyf_length{0u};
    u32 m_kern_offset{0u};
    u32 m_kern_length{0u};

    // Selected Unicode cmap subtable
    u32 m_cmap_subtable_offset{0u};
    u16 m_cmap_format{0u};

    // OpenType GPOS PairPos subtables
    Array<u32> m_gpos_kern_lookups;

    // Variable Font state (`fvar` / `avar` / `gvar` / `HVAR`)
    SmallArray<VariationAxis, 8> m_axes;
    SmallArray<f32, 8> m_user_coords;
    SmallArray<f32, 8> m_norm_coords;
    Array<NamedInstance> m_named_instances;
    Array<Array<AvarSegment>> m_avar_maps;
    bool m_has_active_variation{false};

    u32 m_gvar_offset{0u};
    u32 m_gvar_length{0u};
    u16 m_gvar_axis_count{0u};
    u16 m_gvar_shared_tuple_count{0u};
    u32 m_gvar_shared_tuples_offset{0u};
    u16 m_gvar_glyph_count{0u};
    u16 m_gvar_flags{0u};
    u32 m_gvar_data_array_offset{0u};

    u32 m_hvar_offset{0u};
    u32 m_hvar_ivs_offset{0u};
    u32 m_hvar_adv_map_offset{0u};

    // OpenType CFF state
    u32 m_cff_offset{0u};
    u32 m_cff_length{0u};
    CffIndex m_cff_char_strings{};
    CffIndex m_cff_global_subrs{};
    CffFdInfo m_cff_default_fd{};
    Array<CffFdInfo> m_cff_fd_array;
    u32 m_cff_fd_select_offset{0u};
};

} // namespace keel::font
