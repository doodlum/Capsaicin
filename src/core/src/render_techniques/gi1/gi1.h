/**********************************************************************
Copyright (c) 2025 Advanced Micro Devices, Inc. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
********************************************************************/
#pragma once

#include "gi1_shared.h"
#include "render_technique.h"

#include <gfx_scene.h>

namespace Capsaicin
{
// The aligned float3 members may need padding as options are added. That padding is harmless.
#pragma warning(push)
#pragma warning(disable : 4324)
class GI1 final : public RenderTechnique
{
public:
    GI1();
    ~GI1() override;

    GI1(const GI1 &other)                = delete;
    GI1(GI1 &&other) noexcept            = delete;
    GI1 &operator=(const GI1 &other)     = delete;
    GI1 &operator=(GI1 &&other) noexcept = delete;

    /*
     * Gets configuration options for current technique.
     * @return A list of all valid configuration options.
     */
    [[nodiscard]] RenderOptionList getRenderOptions() noexcept override;

    struct RenderOptions
    {
        bool     gi1_software_trace = false;
        bool     gi1_brixelizer = false;
        uint32_t gi1_brix_mode = 0; // SDF, reflection refinement, triangle grid, TinyBVH reflections
        uint32_t gi1_brix_accel = 0; // skip cubes, 64-way tree, skip boxes, masks, refinement, octant masks
        float    gi1_brix_bias = 0.20F;
        bool     gi1_tinybvh = false;
        bool     gi1_sdf_trace = false; // GI-1 rays through the Godot SDFGI distance field
        bool     gi1_screen_cascades = false;
        // ReBLUR for all GI-1 lighting: 1 checkerboard, 2 one diffuse and one specular ray per pixel,
        // 3 one ray per pixel with the lobe picked by probability, as in NVIDIA's NRD sample.
        uint32_t gi1_nrd = 0;
        bool     gi1_sharc = false;
        bool     gi1_sdfgi_legacy = false;
        bool     gi1_nrd_performance = false; // NRD built with REBLUR_PERFORMANCE_MODE, from NRD_perf.dll.
        bool     gi1_nrd_adaptive = true;     // Accumulate 0.33 s of frames, as NVIDIA's sample does.
        bool     gi1_nrd_half = false;        // ReBLUR on a reduced grid, as SH, resolved per pixel.
        // With gi1_nrd_half, as AC Shadows: diffuse at quarter resolution (a ray per 2x2 pixels,
        // ReBLUR diffuse SH) and reflections at half resolution (a checkerboard, ReBLUR specular).
        bool     gi1_nrd_split = false;
        // With GI-1's probes: their rays write their lit hits into SHaRC's cache, and the screen's rays
        // read it at their hits, shading in full only where it holds nothing yet.
        bool     gi1_sharc_hits = true;
        bool     gi1_cortao_bent = true; // read the diffuse lighting along CORTAO's bent normal
        // CORTAO's occlusion over GI-1's screen probes and Split RC. Their rays already carry the
        // contact occlusion, so by default those modes take only the bent normal.
        bool     gi1_cortao_probe_ao = false;
        bool     gi1_sun = true;                // split the sun out of the sky for the rays' hits
        // GI-1's probes, stock Godot SDFGI's (gi_probes.hlsl): cascades of 17x17x17 probes, a probe
        // every 8 cells of the finest cascade's cell size, each cascade twice the last. Every probe
        // takes the same rays every frame, and an update keeps this share of its history once warm
        // (Godot's 30 frames to converge).
        uint32_t gi1_probe_cascades = 4;
        float    gi1_probe_cell = 0.2F;    // Godot's min cell size, in metres
        float    gi1_probe_bias = 1.0F;    // scales the surface's normal and view biases
        uint32_t gi1_probe_rays = 16;      // Godot's default
        float    gi1_probe_history = 0.967F;
        float    gi1_sharc_scale = 64.0F; // SHaRC's cells per unit near the camera: smaller is coarser
        // GI method preset, each lit beyond direct light by a world cache: 0 GI-1 (hash grid), 1 GI-1
        // (SHaRC), 2 our rays + ReBLUR at quarter res, 3 GI-1's screen probes over our rays, 4 Split
        // RC over our rays (2-4 on SHaRC, with CORTAO), 5 custom (the options as given).
        uint32_t gi1_quality = 2;
        bool     gi1_cortao = true;           // CORTAO screen space AO over the indirect diffuse.
        float    gi1_cortao_radius = 0.0F;    // Metres; 0 picks the tier's radius.
        uint32_t gi1_cortao_samples = 8;      // 4 to 32; CORTAO's Low quality is 8.
        // Diffuse from GI-1's own screen probes and gather, without ReBLUR, inside our pipeline:
        // their rays' hits lit as ours are (gi1_nrd_cache's bounce lighting), and the gather read
        // along CORTAO's bent normal with CORTAO over it.
        bool     gi1_screen_probes = false;
        // Diffuse from Split RC, the paper's ray splitting as the filter over per-pixel rays, inside
        // our pipeline: hits lit by our world probes (gi1_nrd_cache 2 or 3; otherwise Split RC's own
        // secondary cache), the gather read along CORTAO's bent normal with CORTAO over it.
        bool     gi1_split_ours = false;
        uint32_t gi1_nrd_cache = 0;           // Bounce lighting at ReBLUR's hits: 0 SHaRC, 1 Godot SDFGI probes, 2 GI-1's probes.
        bool     gi1_sdfgi_occlusion = false;
        uint32_t gi1_sharc_rate = 4;
        bool     gi1_sparse_rc = false;
        bool     gi1_sdfgi = false;
        bool     gi1_hddagi = false;
        // Godot 4.5's SDFGI, ported pass by pass (godot45.hlsl), as the standalone reference. The
        // rest at Godot's defaults: environment cascades 4, min cell 0.2 m, occlusion off, bounce
        // feedback 0.5; project settings 8 rays a probe, 30 frames to converge, lights over 4 frames.
        bool     gi1_godot45 = false;
        uint32_t gi1_g45_cascades = 4;
        float    gi1_g45_cell = 0.2F;
        uint32_t gi1_g45_rays = 8;
        uint32_t gi1_g45_converge = 5;     // frames_to_converge: 5, 10, ... 30
        bool     gi1_g45_occlusion = false;
        float    gi1_g45_bounce = 0.5F;
        uint32_t gi1_g45_light_frames = 2; // frames_to_update_lights: 1, 2, 4, 8, 16
        bool     gi1_g45_sun = true;       // the sky map's sun as a directional light
        uint32_t gi1_g45_debug = 0;        // 1 cascades, 2/3 the field's light/normals, 4/5 irradiance/reflection, 6 sun, 7 brute force
        float    gi1_g45_drift = 0.0F;     // test: the cascades follow a point moving this far (m) along x a frame
        float    gi1_hdda_cell = 0.1F;
        uint32_t gi1_hdda_debug = 0;
        bool     gi1_split_hh1 = false;
        bool     gi1_hh1_reflections = false;
        uint32_t gi1_hh1_stride = 6;
        uint32_t gi1_hh1_rays_per_8 = 2;
        uint32_t gi1_hh1_spacing_cm = 12;
        bool     gi1_split_rc = false;
        bool     gi1_split_gather = false;
        uint32_t gi1_split_stride = 2;
        float    gi1_split_spacing = 0.10F;
        bool     gi1_split_stabilize = true; // Display history. The reference has none.
        float    gi1_split_cm1 = 0.0F; // Cascade -1 length in probe widths. Zero disables.
        uint32_t gi1_split_cm1_mode = 2; // 1 ambient term, 2 directional gather.
        bool     gi1_split_specular = false; // Rough reflections as cascade cones.
        bool     gi1_split_adaptive = false; // Change detection and age-based ray rate.
        bool     gi1_hybrid_cones = false; // Rays the screen can't settle take cascade cones, not world rays.
        uint32_t gi1_mirror = 0; // Test view with every surface a perfect mirror: 1 cascade cones, 2 traced rays, 3 screen space then cones.
        uint32_t gi1_split_budget = 0; // Rays per base probe each frame. Zero is one per pixel.
        uint32_t gi1_reflection_reblur = 0; // NRD ReBLUR for traced reflections: 1 checkerboard, 2 full rate.
        bool     gi1_hybrid_reflections = false; // Screen-space glossy rays with world-ray fallback.
        float    gi1_hybrid_thickness = 0.1F; // Assumed surface thickness in metres.
        uint32_t gi1_hybrid_debug = 0; // 1 colours rays by outcome, 2 shows screen hits only.
        bool     gi1_rc_fast = false;
        bool     gi1_rc_share = false;
        uint32_t gi1_rc_stride = 0; // Zero preserves the legacy gi1_rc_fast option.
        uint32_t gi1_rc_fallback = 0;
        float    gi1_rc_threshold = 0.25F;
        float    gi1_rc_fraction = 1.0F;
        float    gi1_rc_thickness = 0.5F;
        bool     gi1_use_dxr10                                           = false;
        bool     gi1_use_resampling                                      = false;
        bool     gi1_disable_alpha_testing                               = false;
        bool     gi1_use_direct_lighting                                 = true;
        bool     gi1_use_temporal_feedback                               = false;
        bool     gi1_use_multibounce                                     = true;
        bool     gi1_disable_albedo_textures                             = false;
        bool     gi1_disable_specular_materials                          = false;
        float    gi1_hash_grid_cache_cell_size                           = 32.0F;
        float    gi1_hash_grid_cache_min_cell_size                       = 1e-1F;
        uint32_t gi1_hash_grid_cache_tile_cell_ratio                     = 8;     // 8x8
        uint32_t gi1_hash_grid_cache_num_buckets                         = 14;    // 1 << 14
        uint32_t gi1_hash_grid_cache_num_tiles_per_bucket                = 4;     // 1 <<  4
        float    gi1_hash_grid_cache_max_sample_count                    = 16.0F; //
        float    gi1_hash_grid_cache_discard_multibounce_ray_probability = 0.7F;
        float    gi1_hash_grid_cache_max_multibounce_sample_count        = 16.0F;
        uint32_t gi1_hash_grid_cache_debug_mip_level                     = 0;
        bool     gi1_hash_grid_cache_debug_propagate                     = false;
        uint32_t gi1_hash_grid_cache_debug_max_cell_decay      = 0; // Debug cells touched this frame
        bool     gi1_hash_grid_cache_debug_stats               = false;
        uint32_t gi1_hash_grid_cache_debug_max_bucket_overflow = 64;
        float    gi1_reservoir_cache_cell_size                 = 16.0F;

        bool     gi1_glossy_reflections_halfres                            = true;
        uint32_t gi1_glossy_reflections_denoiser_mode                      = 1; // Atrous Ratio Estimator
        bool     gi1_glossy_reflections_cleanup_fireflies                  = true;
        float    gi1_glossy_reflections_low_roughness_threshold            = 0.2F;
        float    gi1_glossy_reflections_high_roughness_threshold           = 0.6F;
        uint32_t gi1_glossy_reflections_atrous_pass_count                  = 4;
        uint32_t gi1_glossy_reflections_full_radius                        = 11;
        uint32_t gi1_glossy_reflections_half_radius                        = 11;
        uint32_t gi1_glossy_reflections_mark_fireflies_half_radius         = 3;
        uint32_t gi1_glossy_reflections_mark_fireflies_full_radius         = 2;
        float    gi1_glossy_reflections_mark_fireflies_half_low_threshold  = 0.0F;
        float    gi1_glossy_reflections_mark_fireflies_full_low_threshold  = 0.0F;
        float    gi1_glossy_reflections_mark_fireflies_half_high_threshold = 1.0F;
        float    gi1_glossy_reflections_mark_fireflies_full_high_threshold = 1.0F;
        uint32_t gi1_glossy_reflections_cleanup_fireflies_half_radius      = 2;
        uint32_t gi1_glossy_reflections_cleanup_fireflies_full_radius      = 1;
    };

    /**
     * Convert render options to internal options format.
     * @param options Current render options.
     * @return The options converted.
     */
    static RenderOptions convertOptions(RenderOptionList const &options) noexcept;

    /**
     * Gets a list of any shared components used by the current render technique.
     * @return A list of all supported components.
     */
    [[nodiscard]] ComponentList getComponents() const noexcept override;

    /**
     * Gets a list of any shared buffers used by the current render technique.
     * @return A list of all supported buffers.
     */
    [[nodiscard]] SharedBufferList getSharedBuffers() const noexcept override;

    /**
     * Gets the required list of shared textures needed for the current render technique.
     * @return A list of all required shared textures.
     */
    [[nodiscard]] SharedTextureList getSharedTextures() const noexcept override;

    /**
     * Gets a list of any debug views provided by the current render technique.
     * @return A list of all supported debug views.
     */
    [[nodiscard]] DebugViewList getDebugViews() const noexcept override;

    /**
     * Initialise any internal data or state.
     * @note This is automatically called by the framework after construction and should be used to create
     * any required CPU|GPU resources.
     * @param capsaicin Current framework context.
     * @return True if initialisation succeeded, False otherwise.
     */
    bool init(CapsaicinInternal const &capsaicin) noexcept override;

    /**
     * Perform render operations.
     * @param [in,out] capsaicin The current capsaicin context.
     */
    void render(CapsaicinInternal &capsaicin) noexcept override;

    /**
     * Render GUI options.
     * @param [in,out] capsaicin The current capsaicin context.
     */
    void renderGUI(CapsaicinInternal &capsaicin) const noexcept override;

    /**
     * Destroy any used internal resources and shutdown.
     */
    void terminate() noexcept override;

protected:
    void generateDispatch(GfxBuffer const &count_buffer, uint32_t group_size) const;
    void generateDispatchRays(GfxBuffer const &count_buffer) const;
    void clearHashGridCache() const;

    class Base
    {
    public:
        explicit Base(GI1 &gi1);
        ~Base() = default;

        Base(Base const &other)                = delete;
        Base(Base &&other) noexcept            = delete;
        Base &operator=(Base const &other)     = delete;
        Base &operator=(Base &&other) noexcept = delete;

        GfxContext const &gfx_; //
        GI1              &self; //
    };

    // Used for spawning rays from the GBuffers at 1/4 res. By default, and interpolating the indirect
    // lighting at primary path vertices.
    struct ScreenProbes : public Base
    {
        enum SamplingMode
        {
            kSamplingMode_OneSpp = 0,
            kSamplingMode_QuarterSpp,
            kSamplingMode_SixteenthSpp,

            kSamplingMode_Count
        };

        explicit ScreenProbes(GI1 &gi1);
        ~ScreenProbes();

        ScreenProbes(ScreenProbes const &other)                = delete;
        ScreenProbes(ScreenProbes &&other) noexcept            = delete;
        ScreenProbes &operator=(ScreenProbes const &other)     = delete;
        ScreenProbes &operator=(ScreenProbes &&other) noexcept = delete;

        void ensureMemoryIsAllocated(CapsaicinInternal const &capsaicin);

        static constexpr uint32_t     probe_size_    = 8;
        static constexpr SamplingMode sampling_mode_ = kSamplingMode_QuarterSpp;
        uint2                         probe_count_   = uint2(0, 0);

        static constexpr uint32_t probe_spawn_tile_size_ =
            (sampling_mode_ == kSamplingMode_QuarterSpp        ? (probe_size_ << 1)
                : sampling_mode_ == kSamplingMode_SixteenthSpp ? (probe_size_ << 2)
                                                               : probe_size_);
        uint32_t   probe_buffer_index_   = 0;
        uint32_t   max_probe_spawn_count = 0;
        uint32_t   max_ray_count         = 0;
        GfxTexture probe_buffers_[2];
        GfxTexture probe_mask_buffers_[2];
        GfxBuffer  probe_sh_buffers_[2];
        GfxBuffer  probe_spawn_buffers_[2];
        GfxBuffer  probe_spawn_scan_buffer_;
        GfxBuffer  probe_spawn_index_buffer_;
        GfxBuffer  probe_spawn_probe_buffer_;
        GfxBuffer  probe_spawn_sample_buffer_;
        GfxBuffer  probe_spawn_radiance_buffer_;
        GfxBuffer  probe_empty_tile_buffer_;
        GfxBuffer  probe_empty_tile_count_buffer_;
        GfxBuffer  probe_override_tile_buffer_;
        GfxBuffer  probe_override_tile_count_buffer_;
        GfxTexture probe_cached_tile_buffer_;
        GfxTexture probe_cached_tile_index_buffer_;
        GfxBuffer  probe_cached_tile_lru_buffers_[2];
        GfxBuffer  probe_cached_tile_lru_flag_buffer_;
        GfxBuffer  probe_cached_tile_lru_count_buffer_;
        GfxBuffer  probe_cached_tile_lru_index_buffer_;
        GfxBuffer  probe_cached_tile_mru_buffer_;
        GfxBuffer  probe_cached_tile_mru_count_buffer_;
        GfxBuffer  probe_cached_tile_list_buffer_;
        GfxBuffer  probe_cached_tile_list_count_buffer_;
        GfxBuffer  probe_cached_tile_list_index_buffer_;
        GfxBuffer  probe_cached_tile_list_element_buffer_;
        GfxBuffer  probe_cached_tile_list_element_count_buffer_;
    };

    // Used for caching in world space the lighting calculated at primary (same as screen probes) and
    // secondary path vertices.
    struct HashGridCache : public Base
    {
        explicit HashGridCache(GI1 &gi1);
        ~HashGridCache();

        HashGridCache(HashGridCache const &other)                = delete;
        HashGridCache(HashGridCache &&other) noexcept            = delete;
        HashGridCache &operator=(HashGridCache const &other)     = delete;
        HashGridCache &operator=(HashGridCache &&other) noexcept = delete;

        void ensureMemoryIsAllocated(RenderOptions const &options, std::string_view const &debug_view);

        uint32_t max_ray_count_                         = 0;
        uint32_t max_combined_ray_count_                = 0;
        uint32_t num_buckets_                           = 0;
        uint32_t num_tiles_                             = 0;
        uint32_t num_cells_                             = 0;
        uint32_t num_tiles_per_bucket_                  = 0;
        uint32_t size_tile_mip0_                        = 0;
        uint32_t size_tile_mip1_                        = 0;
        uint32_t size_tile_mip2_                        = 0;
        uint32_t size_tile_mip3_                        = 0;
        uint32_t num_cells_per_tile_mip0_               = 0;
        uint32_t num_cells_per_tile_mip1_               = 0;
        uint32_t num_cells_per_tile_mip2_               = 0;
        uint32_t num_cells_per_tile_mip3_               = 0;
        uint32_t num_cells_per_tile_                    = 0; // all mips
        uint32_t first_cell_offset_tile_mip0_           = 0;
        uint32_t first_cell_offset_tile_mip1_           = 0;
        uint32_t first_cell_offset_tile_mip2_           = 0;
        uint32_t first_cell_offset_tile_mip3_           = 0;
        uint32_t debug_bucket_occupancy_histogram_size_ = 0;
        uint32_t debug_bucket_overflow_histogram_size_  = 0;
        uint32_t debug_stats_size_                      = 0;
        uint64_t debug_total_memory_size_in_bytes_      = 0;

        GfxBuffer  radiance_cache_hash_buffer_float_[HASHGRID_FLOAT_BUFFER_COUNT];
        GfxBuffer  radiance_cache_hash_buffer_uint_[HASHGRID_UINT_BUFFER_COUNT];
        GfxBuffer  radiance_cache_hash_buffer_uint2_[HASHGRID_UINT2_BUFFER_COUNT];
        GfxBuffer  radiance_cache_hash_buffer_float4_[HASHGRID_FLOAT4_BUFFER_COUNT];
        uint32_t   radiance_cache_hash_buffer_ping_pong_ = 0;
        GfxBuffer &radiance_cache_hash_buffer_;
        GfxBuffer &radiance_cache_decay_tile_buffer_;
        GfxBuffer &radiance_cache_value_buffer_;
        GfxBuffer &radiance_cache_value_indirect_buffer_;
        GfxBuffer &radiance_cache_update_tile_buffer_;
        GfxBuffer &radiance_cache_update_tile_count_buffer_;
        GfxBuffer &radiance_cache_update_cell_value_buffer_;
        GfxBuffer &radiance_cache_update_cell_value_indirect_buffer_;
        GfxBuffer &radiance_cache_visibility_buffer_;
        GfxBuffer &radiance_cache_visibility_count_buffer0_;
        GfxBuffer &radiance_cache_visibility_count_buffer1_;
        GfxBuffer &radiance_cache_visibility_cell_buffer_;
        GfxBuffer &radiance_cache_visibility_query_buffer_;
        GfxBuffer &radiance_cache_visibility_ray_buffer_;
        GfxBuffer &radiance_cache_visibility_ray_count_buffer_;
        GfxBuffer &radiance_cache_multibounce_info_buffer_;
        GfxBuffer &radiance_cache_resolve_count_buffer_;
        GfxBuffer &radiance_cache_resolve_buffer_;
        GfxBuffer &radiance_cache_packed_tile_count_buffer0_;
        GfxBuffer &radiance_cache_packed_tile_count_buffer1_;
        GfxBuffer &radiance_cache_packed_tile_index_buffer0_;
        GfxBuffer &radiance_cache_packed_tile_index_buffer1_;
        GfxBuffer &radiance_cache_debug_cell_buffer_;
        GfxBuffer &radiance_cache_debug_decay_cell_buffer_;
        GfxBuffer &radiance_cache_debug_stats_bucket_occupancy_buffer_;
        GfxBuffer &radiance_cache_debug_stats_bucket_overflow_count_buffer_;
        GfxBuffer &radiance_cache_debug_stats_bucket_overflow_buffer_;
        GfxBuffer &radiance_cache_debug_stats_free_bucket_buffer_;
        GfxBuffer &radiance_cache_debug_stats_used_bucket_buffer_;
        GfxBuffer &radiance_cache_debug_stats_buffer_;
        GfxBuffer  radiance_cache_debug_stats_readback_buffers_[kGfxConstant_BackBufferCount];
        bool       radiance_cache_debug_stats_readback_is_pending_[kGfxConstant_BackBufferCount];

        std::vector<float> debug_bucket_occupancy_histogram_;
        std::vector<float> debug_bucket_overflow_histogram_;
        float              debug_free_bucket_count_ = 0.0F;
        float              debug_used_bucket_count_ = 0.0F;
    };

    // Used for sampling the direct lighting at primary (i.e., direct lighting; disabled by default) and
    // secondary path vertices.
    struct WorldSpaceReSTIR : public Base
    {
        enum Constants
        {
            kConstant_NumCells          = 0x40000U,
            kConstant_NumEntriesPerCell = 0x10U,
            kConstant_NumEntries        = kConstant_NumCells * kConstant_NumEntriesPerCell
        };

        explicit WorldSpaceReSTIR(GI1 &gi1);
        ~WorldSpaceReSTIR();

        WorldSpaceReSTIR(WorldSpaceReSTIR const &other)                = delete;
        WorldSpaceReSTIR(WorldSpaceReSTIR &&other) noexcept            = delete;
        WorldSpaceReSTIR &operator=(WorldSpaceReSTIR const &other)     = delete;
        WorldSpaceReSTIR &operator=(WorldSpaceReSTIR &&other) noexcept = delete;

        void ensureMemoryIsAllocated();

        GfxBuffer reservoir_hash_buffers_[2];
        GfxBuffer reservoir_hash_count_buffers_[2];
        GfxBuffer reservoir_hash_index_buffers_[2];
        GfxBuffer reservoir_hash_value_buffers_[2];
        GfxBuffer reservoir_hash_list_buffer_;
        GfxBuffer reservoir_hash_list_count_buffer_;
        GfxBuffer reservoir_indirect_sample_buffer_;
        GfxBuffer reservoir_indirect_sample_normal_buffers_[2];
        GfxBuffer reservoir_indirect_sample_material_buffer_;
        GfxBuffer reservoir_indirect_sample_reservoir_buffers_[2];
        uint32_t  reservoir_indirect_sample_buffer_index_ = 0;
    };

    // Used for tracing and denoising glossy reflections.
    struct GlossyReflections : public Base
    {
        explicit GlossyReflections(GI1 &gi1);
        ~GlossyReflections();

        GlossyReflections(GlossyReflections const &other)                = delete;
        GlossyReflections(GlossyReflections &&other) noexcept            = delete;
        GlossyReflections &operator=(GlossyReflections const &other)     = delete;
        GlossyReflections &operator=(GlossyReflections &&other) noexcept = delete;

        void ensureMemoryIsAllocated(CapsaicinInternal const &capsaicin);

        GfxTexture  texture_float_[GLOSSY_REFLECTION_TEXTURE_FLOAT_COUNT];
        GfxTexture  texture_float4_[GLOSSY_REFLECTION_TEXTURE_FLOAT4_COUNT];
        GfxTexture &fireflies_buffer_;
        GfxTexture &specular_buffer_;
        GfxTexture &direction_buffer_;
        GfxTexture &reflections_buffer_;
        GfxTexture &standard_dev_buffer_;
        GfxTexture &reflections_buffer0_;
        GfxTexture &average_squared_buffer0_;
        GfxTexture &reflections_buffer1_;
        GfxTexture &average_squared_buffer1_;

        GfxBuffer rt_sample_buffer_;
        GfxBuffer rt_sample_count_buffer_;
    };

    // Used for image-space spatio-temporal denoising of the probes' interpolation results.
    struct GIDenoiser : public Base
    {
        explicit GIDenoiser(GI1 &gi1);
        ~GIDenoiser();

        GIDenoiser(GIDenoiser const &other)                = delete;
        GIDenoiser(GIDenoiser &&other) noexcept            = delete;
        GIDenoiser &operator=(GIDenoiser const &other)     = delete;
        GIDenoiser &operator=(GIDenoiser &&other) noexcept = delete;

        void ensureMemoryIsAllocated(CapsaicinInternal const &capsaicin);

        GfxTexture blur_mask_;
        GfxTexture color_buffers_[2];
        GfxTexture color_delta_buffers_[2];
        uint32_t   color_buffer_index_ = 0;
    };

    RenderOptions    options_;
    std::string_view debug_view_;
    GfxTexture       depth_buffer_;
    GfxTexture       irradiance_buffer_;
    GfxBuffer        draw_command_buffer_;
    GfxBuffer        dispatch_command_buffer_;

    // GI-1 building blocks:
    ScreenProbes      screen_probes_;
    HashGridCache     hash_grid_cache_;
    WorldSpaceReSTIR  world_space_restir_;
    GlossyReflections glossy_reflections_;
    GIDenoiser        gi_denoiser_;

    // GI-1 kernels:
    GfxProgram gi1_program_;
    GfxKernel  resolve_gi1_kernel_;
    GfxKernel  clear_counters_kernel_;
    GfxKernel  generate_draw_kernel_;
    GfxKernel  generate_dispatch_kernel_;
    GfxKernel  generate_dispatch_rays_kernel_;
    GfxKernel  generate_update_tiles_dispatch_kernel_;
    GfxKernel  debug_screen_probes_kernel_;
    GfxKernel  debug_hash_grid_cells_kernel_;
    GfxKernel  debug_reflection_kernel_;

    // Screen probes kernels:
    GfxKernel clear_probe_mask_kernel_;
    GfxKernel filter_probe_mask_kernel_;
    GfxKernel init_cached_tile_lru_kernel_;
    GfxKernel reproject_screen_probes_kernel_;
    GfxKernel count_screen_probes_kernel_;
    GfxKernel scatter_screen_probes_kernel_;
    GfxKernel spawn_screen_probes_kernel_;
    GfxKernel compact_screen_probes_kernel_;
    GfxKernel patch_screen_probes_kernel_;
    struct BrixState;
    BrixState *brix_ = nullptr;
    bool updateBrixelizer(CapsaicinInternal const &capsaicin);
    void releaseBrixelizer();
    GfxBuffer sw_nodes_, sw_triangles_;
    void updateSoftwareTree(CapsaicinInternal const &capsaicin);
    static constexpr uint32_t rc_levels = 6;
    GfxTexture rc_light_, rc_depth_, rc_bounds_[rc_levels], rc_atlas_[rc_levels], rc_distance_[rc_levels];
    GfxKernel sharc_trace_, sharc_update_, sharc_resolve_, sharc_query_;
    // Screen space first in its own pass, then the world pass over the rays it left.
    uint32_t applied_quality_ = 5;
    void applyQuality(CapsaicinInternal &capsaicin, uint32_t quality) noexcept;
    struct CortaoState;
    CortaoState *cortao_ = nullptr;
    void renderCortao(CapsaicinInternal &capsaicin, bool apply) noexcept;
    bool sharcHits() const noexcept { return probesCache() && options_.gi1_sharc && options_.gi1_sharc_hits; }
    bool nrdSplit() const noexcept { return options_.gi1_nrd != 0 && options_.gi1_nrd_half && options_.gi1_nrd_split; }
    void releaseCortao() noexcept;
    // GI-1's own probes (gi_probes.cpp), bounce option 2.
    struct ProbeState;
    ProbeState *probes_ = nullptr;
    GfxKernel probe_scroll_, probe_trace_, probe_blend_;
    void renderProbes(CapsaicinInternal &capsaicin) noexcept;
    void releaseProbes() noexcept;
    // GI-1's world probes (option 2) light the rays' hits.
    bool probesCache() const noexcept { return oursHits() && options_.gi1_nrd_cache == 2; }
    // Our pipeline's rays, whatever filters them: ReBLUR's, or GI-1's screen probes'.
    bool oursHits() const noexcept
    {
        return options_.gi1_nrd != 0 || options_.gi1_screen_probes || options_.gi1_split_ours;
    }
    // Split RC in our pipeline lit from SHaRC (bounce option 0), with its own sparse update.
    bool splitSharc() const noexcept { return options_.gi1_split_ours && options_.gi1_nrd_cache == 0; }
    GfxKernel split_sharc_update_;
    // Shared by both: the world probes or cache their hits read, the sun, and CORTAO's own passes.
    void prepareBounce(CapsaicinInternal &capsaicin) noexcept;
    GfxBuffer gi_sun_;
    GfxKernel gi_sun_extract_;
    bool godotCache() const noexcept
    {
        return (options_.gi1_nrd != 0 || options_.gi1_screen_probes) && options_.gi1_nrd_cache == 1 &&
               !options_.gi1_hddagi;
    }
    GfxKernel sharc_screen_, sharc_args_, sharc_march_diffuse_, sharc_march_specular_, acs_depth_kernel_;
    GfxTexture acs_depth_half_, acs_depth_quarter_; // the depth the screen rays march (acs_march.hlsl)
    uint2      dims_ {}; // this frame's render size
    GfxBuffer sharc_list_, sharc_list_count_, sharc_resume_, sharc_dirs_;
    GfxBuffer sharc_keys_, sharc_accum_, sharc_data_, sharc_hits_, sharc_stats_;
    bool sharcCache() noexcept;
    void traceSharc(bool reset, uint32_t frame, uint32_t rays = 0) noexcept;
    void buildSsrPyramid(CapsaicinInternal const &capsaicin) noexcept;
#ifdef GI1_NRD_SDK
    struct NrdState;
    NrdState *nrd_ = nullptr;
    GfxKernel nrd_unpack_;
    NrdState *nrd_reflections_ = nullptr;

    GfxKernel reblur_kernels_[2];
    bool renderNrd(CapsaicinInternal &capsaicin, bool reset) noexcept;
    bool renderReblurReflections(CapsaicinInternal &capsaicin, bool reset) noexcept;
    void releaseNrd() noexcept;
#endif
    GfxBuffer sparse_positions_, sparse_fluence_;
    GfxBuffer split_counts_, split_table_[2], split_nodes_[2], split_history_[2], split_frame_, split_merged_;
    GfxTexture split_irr_;
    GfxBuffer split_hits_, split_age_[2];
    GfxBuffer split_hh_[2] {}, split_display_[2] {};
    GfxBuffer split_cm1_, split_pixels_, split_stats_, split_estimator_[2];
    GfxKernel split_kernels_[23] {};
    uint32_t split_index_ = 0;
    bool mirror_shown_ = false;
    uint64_t split_pad_[2] = {};
    void renderHDDA(CapsaicinInternal &cap, uint2 size) noexcept;
    // Godot 4.5 SDFGI (godot45.cpp).
    struct G45State;
    G45State *g45_ = nullptr;
    GfxKernel g45Kernels_[19] {};
    GfxKernel g45RasterKernel_ {};   // the voxelisation, drawn with the raster pipeline as Godot draws it
    GfxTexture g45RasterTarget_ {};  // its unwritten colour target: the viewport
    void createGodot45Kernels(char const **defines, uint32_t count) noexcept;
    void renderGodot45(CapsaicinInternal &cap, uint2 size) noexcept;
    void releaseGodot45() noexcept;
    void buildSDFTraceField(CapsaicinInternal &cap) noexcept;
    GfxKernel hddaPass_[10] {};
    GfxBuffer hddaTriangles_, hddaVoxels_, hddaRegions_, hddaBlocks_, hddaVisibility_;
    GfxBuffer hddaLighting_;
    GfxBuffer hddaCache_, hddaHistory_, hddaSum_, hddaKeys_;
    GfxTexture hddaDiffuse_, hddaSpecular_;
    float3 hddaOrigin_[4] {};
    uint32_t hddaFrame_ = 0;
    void traceSplit(uint2 size) noexcept;
    GfxBuffer rc_list_, rc_count_;
    GfxKernel rc_fallback_, rc_combine_;
    GfxKernel rc_prepare_, rc_reduce_, rc_trace_, rc_resolve_;
    void releaseCascades() noexcept;
    void traceCascades(uint2 size, bool reset) noexcept;

    GfxKernel sample_screen_probes_kernel_;
    GfxKernel populate_screen_probes_kernel_;
    GfxKernel blend_screen_probes_kernel_;
    GfxKernel reorder_screen_probes_kernel_;
    GfxKernel filter_screen_probes_kernel_;
    GfxKernel project_screen_probes_kernel_;
    GfxKernel interpolate_screen_probes_kernel_;
    GfxSbt    sbt_;

    // Hash grid cache kernels:
    GfxKernel purge_tiles_kernel_;
    GfxKernel populate_multibounce_cells_kernel_;
    GfxKernel populate_cells_kernel_;
    GfxKernel update_multibounce_cells_kernel_;
    GfxKernel update_tiles_kernel_;
    GfxKernel resolve_cells_kernel_;
    GfxKernel clear_bucket_overflow_count_kernel_;
    GfxKernel clear_bucket_occupancy_kernel_;
    GfxKernel clear_bucket_overflow_kernel_;
    GfxKernel build_bucket_stats_kernel_;
    GfxKernel format_bucket_occupancy_kernel_;
    GfxKernel format_bucket_overflow_kernel_;

    // World-space ReSTIR kernels:
    GfxKernel clear_reservoirs_kernel_;
    GfxKernel generate_reservoirs_kernel_;
    GfxKernel generate_multibounce_reservoirs_kernel_;
    GfxKernel compact_reservoirs_kernel_;
    GfxKernel resample_reservoirs_kernel_;

    // Reflection kernels:
    GfxKernel trace_reflections_kernel_;
    GfxKernel ssr_depth_kernel_;
    GfxTexture ssr_depth_; // Atlas of every pyramid level.

    GfxKernel resolve_reflections_kernels_[5];
    GfxKernel reproject_reflections_kernel_;
    GfxKernel mark_fireflies_kernel_;
    GfxKernel cleanup_fireflies_kernel_;
    GfxKernel no_denoiser_reflections_kernel_;

    // GI denoiser kernels:
    GfxKernel reproject_gi_kernel_;
    GfxKernel filter_gi_kernel_;
    GfxBuffer sdfSeeds_[2] {};
    GfxTexture sdfField_;
};
#pragma warning(pop)
} // namespace Capsaicin
