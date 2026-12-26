// LazyGI for Capsaicin. Released under the same MIT terms as Capsaicin.
#pragma once

#include "render_technique.h"
#include "utilities/gpu_sort.h"

#include <array>
#include <vector>

struct LazyGIConstants;

namespace Capsaicin
{
/**
 * LazyGI: camera centred cascades of world space irradiance probes, traced in software (a GPU built BVH)
 * under a fixed number of rays a frame: probes that come into view get all their rays first, the rest of the
 * budget is spread over every probe in turn, a slice of its rays each. The screen gathers the probes per pixel.
 */
class LazyGI final : public RenderTechnique
{
public:
    LazyGI();
    ~LazyGI() override;

    LazyGI(LazyGI const &other)                = delete;
    LazyGI(LazyGI &&other) noexcept            = delete;
    LazyGI &operator=(LazyGI const &other)     = delete;
    LazyGI &operator=(LazyGI &&other) noexcept = delete;

    RenderOptionList getRenderOptions() noexcept override;

    struct RenderOptions
    {
        bool     lazy_gi_optimised      = false;  /**< Cascades around the camera on a ray budget, with reflections and
                                                       ambient occlusion, instead of the classic rules */
        uint32_t lazy_gi_ray_budget     = 100000; /**< Probe rays a frame (optimised) */
        uint32_t lazy_gi_cascade_count  = 6;
        uint32_t lazy_gi_probe_count_xz = 16;     /**< Probes a cascade, along x and z */
        uint32_t lazy_gi_probe_count_y  = 8;      /**< Probes a cascade, along y */
        float    lazy_gi_base_spacing   = 1.0F;   /**< The finest cascade's spacing (each next one doubles) */
        float    lazy_gi_hysteresis     = 0.97F;  /**< A probe update's share of the old irradiance */
        bool     lazy_gi_multibounce    = true;
        bool     lazy_gi_upscale        = false;  /**< Gather at 2 pixels per 8x8 block, then upscale */
        bool     lazy_gi_disable_specular_materials = true; /**< Diffuse only materials */
        bool     lazy_gi_reflections = true; /**< Reflections from the probes */
        uint32_t lazy_gi_reflection_rays  = 0; /**< Rays a pixel of a smooth surface traces, blended with the probes */
        bool     lazy_gi_sky_in_probes = false; /**< The probes hold the sky's light instead of how much of the sky is in sight */
        bool     lazy_gi_ambient_occlusion = true; /**< Contact shadows finer than the probes */
        bool     lazy_gi_shadow_map = true; /**< The sun's shadows on screen come from a shadow map, not from rays */
        uint32_t lazy_gi_one_probe = 2; /**< Ask one probe drawn at random instead of all around: 0 never, 1 at reflection ray hits, 2 for reflections too, 3 for diffuse too */
        uint32_t lazy_gi_reflection_bounces = 1; /**< What a surface seen in a reflection reflects: 0 nothing (metal looks rough), 1 the probes, 2 a ray of its own */
        float    lazy_gi_reflection_random_roughness = 0.2F; /**< The rays spread at random as if up to this rough (0: mirror) */
        float    lazy_gi_reflection_max_roughness = 0.32F; /**< From here on the probes give all of a reflection */
        bool     lazy_gi_relocation     = true;   /**< Probes move out of geometry */
        float    lazy_gi_normal_bias    = 0.1F;   /**< Gather point offset along the normal (world units) */
        float    lazy_gi_view_bias      = 0.3F;   /**< Gather point offset towards the camera (world units) */
        float    lazy_gi_min_frontface_distance = 0.3F; /**< Relocation keeps probes this far from surfaces */
        float    lazy_gi_irradiance_threshold   = 0.2F; /**< Texel change cutting its hysteresis */
        float    lazy_gi_brightness_threshold   = 1.0F; /**< Texel change damped per update */
        bool     lazy_gi_classification = true;   /**< Probes in geometry or far from surfaces rest */
        float    lazy_gi_variability_threshold = 0.4F; /**< Relative lighting change asking for a retrace */
        float    lazy_gi_variability_scale     = 0.5F; /**< Relative lighting change zeroing hysteresis */
        float    lazy_gi_variability_rate      = 0.1F; /**< The change's running average: a frame's share */
        bool     lazy_gi_volume       = false; /**< One fixed volume of probes instead of the cascades */
        bool     lazy_gi_random_rays  = true; /**< Seven rays in eight turn once they have all been traced */
        bool     lazy_gi_rotate_rays  = false; /**< A probe's rays look in new directions every cycle */
        bool     lazy_gi_volume_settle = false; /**< With the classic rules, stop once the light has settled */
        bool     lazy_gi_volume_fallback = false; /**< Coarse probes around the camera light what is outside the volume */
        uint32_t lazy_gi_volume_count = 22;    /**< The volume's probes along each side */
        float    lazy_gi_volume_origin_x  = -0.4F; /**< The volume's centre (the defaults suit Sponza) */
        float    lazy_gi_volume_origin_y  = 5.4F;
        float    lazy_gi_volume_origin_z  = -0.25F;
        float    lazy_gi_volume_spacing_x = 1.02F;
        float    lazy_gi_volume_spacing_y = 0.5F;
        float    lazy_gi_volume_spacing_z = 0.45F;
        uint32_t lazy_gi_show_probes  = 0; /**< Draw the probes: 0 off, 1 their lighting, 2 their state */
        uint32_t lazy_gi_show_cascade = 0; /**< The cascade whose probes are drawn (past the last: all) */
    };

    static RenderOptions convertOptions(RenderOptionList const &options) noexcept;

    [[nodiscard]] ComponentList     getComponents() const noexcept override;
    [[nodiscard]] SharedTextureList getSharedTextures() const noexcept override;
    [[nodiscard]] DebugViewList     getDebugViews() const noexcept override;

    bool init(CapsaicinInternal const &capsaicin) noexcept override;
    void render(CapsaicinInternal &capsaicin) noexcept override;
    void terminate() noexcept override;
    void renderGUI(CapsaicinInternal &capsaicin) const noexcept override;

private:
    void createKernels(CapsaicinInternal const &capsaicin);
    void destroyKernels();
    void createProbes();
    void destroyProbes();
    void drawOcclusion(CapsaicinInternal &capsaicin);
    void placeSun(CapsaicinInternal const &capsaicin, LazyGIConstants &data) const;
    void drawSunShadows(CapsaicinInternal const &capsaicin, GfxBuffer const &constants);
    void buildBvh(CapsaicinInternal &capsaicin);
    [[nodiscard]] float cascadeSpacing(uint32_t cascade) const noexcept;

    void schedule(CapsaicinInternal const &capsaicin, std::vector<glm::uvec2> &traceList,
        std::vector<uint32_t> &resetList);

    RenderOptions options_;
    bool          debug_irradiance_ = false;
    bool          debug_occlusion_  = false;
    bool          disable_specular_ = false;

    // BVH
    GPUSort   sort_;
    uint32_t  triangle_count_ = 0;
    GfxBuffer instance_offsets_;
    GfxBuffer triangles_;
    GfxBuffer scene_bounds_;
    GfxBuffer morton_codes_;
    GfxBuffer sorted_triangles_;
    GfxBuffer nodes_;
    GfxBuffer parents_;
    GfxBuffer refit_counters_;

    // Probes
    uint32_t   probe_total_ = 0;
    GfxBuffer  ray_radiance_;
    GfxBuffer  ray_direction_;
    GfxBuffer  ray_prev_radiance_;
    GfxBuffer  ray_prev_direction_;
    GfxBuffer  probe_info_;
    GfxBuffer  probe_data_;
    GfxBuffer  probe_variability_;
    GfxBuffer  probe_events_;
    GfxBuffer  event_readback_[kGfxConstant_BackBufferCount];
    uint32_t   event_readback_index_ = 0;
    GfxTexture irradiance_atlas_;
    GfxTexture visibility_atlas_;
    GfxTexture irradiance_sum_;
    GfxTexture visibility_sum_;
    GfxTexture radiance_atlas_;
    GfxTexture radiance_sum_;
    GfxTexture radiance_weights_;
    GfxSamplerState clamp_sampler_;

    // Scheduler (CPU)
    std::vector<glm::ivec3> cascade_base_;
    std::vector<uint64_t>   cascade_scrolled_; /**< Per cascade: the schedule frame it last moved */
    uint64_t                schedule_frame_ = 0;
    std::vector<uint32_t>   probe_traces_;  /**< Per probe: its slices traced so far */
    std::vector<uint8_t>    probe_pending_; /**< Per probe: waiting for its full trace */
    std::vector<uint8_t>    probe_inactive_;
    std::vector<uint64_t>   probe_reset_;   /**< Per probe: the schedule frame its place last changed */
    glm::vec3               grid_scale_  = glm::vec3(1.0F);
    glm::vec3               grid_offset_ = glm::vec3(0.0F);
    glm::vec3               cascade_eye_ = glm::vec3(0.0F); /**< The point the cascades follow */
    uint32_t                event_count_  = 0; /**< Events read back last frame (for the GUI) */
    uint32_t                inactive_count_ = 0;
    uint32_t                volume_updates_   = 0;    /**< Updates of the fixed volume since something changed */
    float                   volume_unsettled_ = 1.0F; /**< Its mean variability, as last read back */
    std::array<uint32_t, 32> probe_stats_   = {}; /**< LAZYGI_STATS counts per cascade, while probes are shown */
    std::vector<uint32_t>   pending_queue_;
    uint64_t                cursor_       = 0;
    uint32_t                slice_rays_   = 0;
    uint32_t                full_count_   = 0;
    uint32_t                slice_count_  = 0;

    // Kernels
    GfxProgram bvh_program_;
    GfxKernel  clear_bounds_kernel_;
    GfxKernel  extract_kernel_;
    GfxKernel  morton_kernel_;
    GfxKernel  hierarchy_kernel_;
    GfxKernel  refit_kernel_;
    GfxProgram program_;
    GfxKernel  reset_kernel_;
    GfxKernel  trace_kernel_;
    GfxKernel  blend_irradiance_kernel_;
    GfxKernel  blend_visibility_kernel_;
    GfxKernel  blend_radiance_kernel_;
    GfxKernel  resolve_kernel_;
    GfxKernel  update_kernel_;
    GfxKernel  count_probes_kernel_;
    GfxKernel  draw_probes_kernel_;
    GfxKernel  select_blocks_kernel_;
    GfxKernel  gather_blocks_kernel_;
    GfxKernel  filter_sky_kernel_;
    GfxProgram shadow_program_;
    GfxKernel  shadow_kernel_;
    GfxTexture sun_shadows_; /**< The sun's shadow cascades, side by side */
    GfxSamplerState shadow_sampler_;
    GfxTexture filtered_sky_;
    bool       sky_filtered_ = false;
    GfxBuffer  block_samples_;

    // Ambient occlusion
    GfxProgram      occlusion_prepass_program_;
    GfxKernel       occlusion_prepass_kernel_;
    GfxProgram      occlusion_program_;
    GfxKernel       occlusion_kernel_;
    GfxProgram      occlusion_filter_program_;
    GfxKernel       occlusion_filter_kernel_;
    GfxBuffer       occluder_table_;
    GfxTexture      packed_depth_; /**< Linear depth and normal, with mips */
    GfxTexture      raw_occlusion_;
    GfxTexture      occlusion_;
    GfxSamplerState border_sampler_;
    uint32_t   block_count_ = 0;
};
} // namespace Capsaicin
