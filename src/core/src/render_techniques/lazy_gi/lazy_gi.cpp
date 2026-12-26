// LazyGI for Capsaicin. Released under the same MIT terms as Capsaicin.
#include "lazy_gi.h"

#include "capsaicin_internal.h"
#include "components/blue_noise_sampler/blue_noise_sampler.h"
#include "components/light_builder/light_builder.h"
#include "components/light_sampler_uniform/light_sampler_uniform.h"
#include "lazy_gi_shared.h"

#include <algorithm>
#include <fstream>

namespace Capsaicin
{
namespace
{
uint32_t DivideRoundUp(uint64_t a, uint32_t b)
{
    return static_cast<uint32_t>((a + b - 1) / b);
}

int FloorDivide(float value, float spacing)
{
    return static_cast<int>(std::floor(value / spacing));
}

int PositiveMod(int a, int n)
{
    return ((a % n) + n) % n;
}
} // namespace

LazyGI::LazyGI()
    : RenderTechnique("LazyGI")
{}

LazyGI::~LazyGI()
{
    terminate();
}

RenderOptionList LazyGI::getRenderOptions() noexcept
{
    RenderOptionList newOptions;
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_optimised, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_ray_budget, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_cascade_count, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_probe_count_xz, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_probe_count_y, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_base_spacing, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_hysteresis, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_multibounce, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_upscale, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_disable_specular_materials, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_reflections, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_reflection_rays, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_reflection_max_roughness, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_reflection_random_roughness, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_reflection_bounces, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_one_probe, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_sky_in_probes, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_ambient_occlusion, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_shadow_map, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_relocation, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_normal_bias, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_view_bias, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_min_frontface_distance, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_irradiance_threshold, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_brightness_threshold, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_classification, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_variability_threshold, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_variability_scale, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_variability_rate, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_volume, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_random_rays, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_rotate_rays, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_volume_settle, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_volume_fallback, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_volume_count, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_volume_origin_x, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_volume_origin_y, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_volume_origin_z, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_volume_spacing_x, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_volume_spacing_y, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_volume_spacing_z, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_show_probes, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(lazy_gi_show_cascade, options_));
    return newOptions;
}

LazyGI::RenderOptions LazyGI::convertOptions(RenderOptionList const &options) noexcept
{
    RenderOptions newOptions;
    RENDER_OPTION_GET(lazy_gi_optimised, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_ray_budget, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_cascade_count, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_probe_count_xz, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_probe_count_y, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_base_spacing, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_hysteresis, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_multibounce, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_upscale, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_disable_specular_materials, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_reflections, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_reflection_rays, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_reflection_max_roughness, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_reflection_random_roughness, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_reflection_bounces, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_one_probe, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_sky_in_probes, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_ambient_occlusion, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_relocation, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_normal_bias, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_view_bias, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_min_frontface_distance, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_irradiance_threshold, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_brightness_threshold, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_classification, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_variability_threshold, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_variability_scale, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_variability_rate, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_volume, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_random_rays, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_rotate_rays, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_volume_settle, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_volume_fallback, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_volume_count, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_volume_origin_x, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_volume_origin_y, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_volume_origin_z, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_volume_spacing_x, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_volume_spacing_y, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_volume_spacing_z, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_show_probes, newOptions, options)
    RENDER_OPTION_GET(lazy_gi_show_cascade, newOptions, options)
    newOptions.lazy_gi_variability_scale = std::max(newOptions.lazy_gi_variability_scale, 1e-3F);
    newOptions.lazy_gi_cascade_count  = std::clamp(newOptions.lazy_gi_cascade_count, 1U, static_cast<uint32_t>(LAZYGI_MAX_CASCADES));
    newOptions.lazy_gi_probe_count_xz = std::clamp(newOptions.lazy_gi_probe_count_xz, 2U, 64U);
    newOptions.lazy_gi_probe_count_y  = std::clamp(newOptions.lazy_gi_probe_count_y, 2U, 64U);
    newOptions.lazy_gi_base_spacing   = std::max(newOptions.lazy_gi_base_spacing, 0.01F);
    if (!newOptions.lazy_gi_optimised)
    {
        // The classic rules: one fixed volume whose probes trace all their rays every frame, for diffuse light alone
        uint32_t const count                          = std::clamp(newOptions.lazy_gi_volume_count, 2U, 64U);
        newOptions.lazy_gi_volume                     = true;
        newOptions.lazy_gi_rotate_rays                = true;
        newOptions.lazy_gi_ray_budget                 = count * count * count * LAZYGI_RAYS_PER_PROBE;
        newOptions.lazy_gi_disable_specular_materials = true;
        newOptions.lazy_gi_reflections                = false;
        newOptions.lazy_gi_one_probe                  = 0;
        newOptions.lazy_gi_ambient_occlusion          = false;
        newOptions.lazy_gi_upscale                    = false;
    }
    if (newOptions.lazy_gi_volume)
    {
        // A volume is a first cascade that stays where it is, its cells' sides given by the grid's scale. One
        // coarse cascade around the camera lights what lies outside it
        newOptions.lazy_gi_cascade_count  = newOptions.lazy_gi_volume_fallback ? 2 : 1;
        newOptions.lazy_gi_base_spacing   = 1.0F;
        newOptions.lazy_gi_probe_count_xz = std::clamp(newOptions.lazy_gi_volume_count, 2U, 64U);
        newOptions.lazy_gi_probe_count_y  = newOptions.lazy_gi_probe_count_xz;
        newOptions.lazy_gi_volume_spacing_x = std::max(newOptions.lazy_gi_volume_spacing_x, 0.01F);
        newOptions.lazy_gi_volume_spacing_y = std::max(newOptions.lazy_gi_volume_spacing_y, 0.01F);
        newOptions.lazy_gi_volume_spacing_z = std::max(newOptions.lazy_gi_volume_spacing_z, 0.01F);
    }
    return newOptions;
}

ComponentList LazyGI::getComponents() const noexcept
{
    ComponentList components;
    components.emplace_back(COMPONENT_MAKE(BlueNoiseSampler));
    components.emplace_back(COMPONENT_MAKE(LightSamplerUniform));
    return components;
}

SharedTextureList LazyGI::getSharedTextures() const noexcept
{
    SharedTextureList textures;
    textures.push_back({.name = "Debug", .access = SharedTexture::Access::Write});
    textures.push_back({.name = "GlobalIllumination",
        .access               = SharedTexture::Access::Write,
        .flags                = SharedTexture::Flags::Clear,
        .format               = DXGI_FORMAT_R16G16B16A16_FLOAT});
    textures.push_back({.name = "VisibilityDepth"});
    textures.push_back({.name = "GeometryNormal"});
    textures.push_back({.name = "ShadingNormal"});
    textures.push_back({.name = "Visibility"});
    textures.push_back({.name = "Gradients"});
    return textures;
}

DebugViewList LazyGI::getDebugViews() const noexcept
{
    DebugViewList views;
    views.emplace_back("LazyGIIrradiance");
    views.emplace_back("LazyGIOcclusion");
    return views;
}

bool LazyGI::init(CapsaicinInternal const &capsaicin) noexcept
{
    options_ = convertOptions(capsaicin.getOptions());
    clamp_sampler_ = gfxCreateSamplerState(gfx_, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    filtered_sky_ = gfxCreateTextureCube(gfx_, LAZYGI_SKY_SIZE, DXGI_FORMAT_R16G16B16A16_FLOAT, LAZYGI_SKY_MIPS);
    filtered_sky_.setName("LazyGI_FilteredSky");
    sky_filtered_   = false;
    border_sampler_ = gfxCreateSamplerState(gfx_, D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
        D3D12_TEXTURE_ADDRESS_MODE_BORDER, D3D12_TEXTURE_ADDRESS_MODE_BORDER);
    shadow_sampler_ = gfxCreateSamplerState(gfx_, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_COMPARISON_FUNC_GREATER_EQUAL,
        D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    constexpr float farthest = 0.0F;
    sun_shadows_ = gfxCreateTexture2D(gfx_, LAZYGI_SUN_SIDE * LAZYGI_SUN_CASCADES, LAZYGI_SUN_SIDE, DXGI_FORMAT_D32_FLOAT, 1, &farthest);
    sun_shadows_.setName("LazyGI_SunShadows");
    // Which of 16 rays an occluder of a direction and size blocks (24x24x16 texels of 16 bits after the file's header)
    std::vector<uint32_t> table(24 * 24 * 16 / 2, 0U);
    std::ifstream file(capsaicin.getShaderPaths()[0] + "render_techniques/lazy_gi/CORTAO/OccluderLookup.dds", std::ios::binary);
    file.seekg(148);
    if (!file.read(reinterpret_cast<char *>(table.data()), static_cast<std::streamsize>(table.size() * sizeof(uint32_t))))
    {
        return false;
    }
    occluder_table_ = gfxCreateBuffer<uint32_t>(gfx_, static_cast<uint32_t>(table.size()), table.data());
    sort_.initialise(capsaicin, GPUSort::Type::UInt, GPUSort::Operation::Ascending);
    createKernels(capsaicin);
    createProbes();
    return !!program_ && !!bvh_program_;
}

void LazyGI::createKernels(CapsaicinInternal const &capsaicin)
{
    auto const light_sampler = capsaicin.getComponent<LightSamplerUniform>();
    std::vector const defineStrings(light_sampler->getShaderDefines(capsaicin));
    std::vector<char const *> defines;
    for (auto const &define : defineStrings)
    {
        defines.push_back(define.c_str());
    }
    debug_irradiance_ = capsaicin.getCurrentDebugView() == "LazyGIIrradiance";
    if (debug_irradiance_)
    {
        defines.push_back("LAZYGI_DEBUG_IRRADIANCE");
    }
    debug_occlusion_ = capsaicin.getCurrentDebugView() == "LazyGIOcclusion";
    if (debug_occlusion_)
    {
        defines.push_back("LAZYGI_DEBUG_OCCLUSION");
    }
    disable_specular_ = options_.lazy_gi_disable_specular_materials;
    if (disable_specular_)
    {
        defines.push_back("DISABLE_SPECULAR_MATERIALS");
    }
    auto const count = static_cast<uint32_t>(defines.size());

    bvh_program_         = capsaicin.createProgram("render_techniques/lazy_gi/lazy_gi_bvh");
    clear_bounds_kernel_ = gfxCreateComputeKernel(gfx_, bvh_program_, "ClearBounds");
    extract_kernel_      = gfxCreateComputeKernel(gfx_, bvh_program_, "ExtractTriangles");
    morton_kernel_       = gfxCreateComputeKernel(gfx_, bvh_program_, "ComputeMorton");
    hierarchy_kernel_    = gfxCreateComputeKernel(gfx_, bvh_program_, "BuildHierarchy");
    refit_kernel_        = gfxCreateComputeKernel(gfx_, bvh_program_, "Refit");

    program_                 = capsaicin.createProgram("render_techniques/lazy_gi/lazy_gi");
    reset_kernel_            = gfxCreateComputeKernel(gfx_, program_, "ResetProbes", defines.data(), count);
    trace_kernel_            = gfxCreateComputeKernel(gfx_, program_, "TraceProbes", defines.data(), count);
    blend_irradiance_kernel_ = gfxCreateComputeKernel(gfx_, program_, "BlendIrradiance", defines.data(), count);
    blend_visibility_kernel_ = gfxCreateComputeKernel(gfx_, program_, "BlendVisibility", defines.data(), count);
    blend_radiance_kernel_   = gfxCreateComputeKernel(gfx_, program_, "BlendRadiance", defines.data(), count);
    resolve_kernel_          = gfxCreateComputeKernel(gfx_, program_, "Resolve", defines.data(), count);
    update_kernel_           = gfxCreateComputeKernel(gfx_, program_, "UpdateProbes", defines.data(), count);
    count_probes_kernel_     = gfxCreateComputeKernel(gfx_, program_, "CountProbes", defines.data(), count);
    draw_probes_kernel_      = gfxCreateComputeKernel(gfx_, program_, "DrawProbes", defines.data(), count);
    select_blocks_kernel_    = gfxCreateComputeKernel(gfx_, program_, "SelectBlocks", defines.data(), count);
    gather_blocks_kernel_    = gfxCreateComputeKernel(gfx_, program_, "GatherBlocks", defines.data(), count);
    filter_sky_kernel_       = gfxCreateComputeKernel(gfx_, program_, "FilterSky", defines.data(), count);

    GfxDrawState const shadow_state;
    gfxDrawStateSetCullMode(shadow_state, D3D12_CULL_MODE_NONE);
    gfxDrawStateSetDepthFunction(shadow_state, D3D12_COMPARISON_FUNC_GREATER);
    gfxDrawStateSetDepthStencilTarget(shadow_state, DXGI_FORMAT_D32_FLOAT);
    shadow_program_ = capsaicin.createProgram("render_techniques/lazy_gi/lazy_gi_shadow");
    shadow_kernel_  = gfxCreateGraphicsKernel(gfx_, shadow_program_, shadow_state);

    occlusion_prepass_program_ = capsaicin.createProgram("render_techniques/lazy_gi/lazy_gi_occlusion_prepass");
    occlusion_prepass_kernel_  = gfxCreateComputeKernel(gfx_, occlusion_prepass_program_, "OcclusionPrepass");
    occlusion_program_         = capsaicin.createProgram("render_techniques/lazy_gi/lazy_gi_occlusion");
    occlusion_kernel_          = gfxCreateComputeKernel(gfx_, occlusion_program_, "Occlusion");
    occlusion_filter_program_  = capsaicin.createProgram("render_techniques/lazy_gi/lazy_gi_occlusion_filter");
    occlusion_filter_kernel_   = gfxCreateComputeKernel(gfx_, occlusion_filter_program_, "OcclusionFilter");
}

void LazyGI::destroyKernels()
{
    gfxDestroyKernel(gfx_, clear_bounds_kernel_);
    gfxDestroyKernel(gfx_, extract_kernel_);
    gfxDestroyKernel(gfx_, morton_kernel_);
    gfxDestroyKernel(gfx_, hierarchy_kernel_);
    gfxDestroyKernel(gfx_, refit_kernel_);
    gfxDestroyProgram(gfx_, bvh_program_);
    gfxDestroyKernel(gfx_, reset_kernel_);
    gfxDestroyKernel(gfx_, trace_kernel_);
    gfxDestroyKernel(gfx_, blend_irradiance_kernel_);
    gfxDestroyKernel(gfx_, blend_visibility_kernel_);
    gfxDestroyKernel(gfx_, blend_radiance_kernel_);
    gfxDestroyKernel(gfx_, resolve_kernel_);
    gfxDestroyKernel(gfx_, update_kernel_);
    gfxDestroyKernel(gfx_, count_probes_kernel_);
    gfxDestroyKernel(gfx_, draw_probes_kernel_);
    gfxDestroyKernel(gfx_, select_blocks_kernel_);
    gfxDestroyKernel(gfx_, gather_blocks_kernel_);
    gfxDestroyKernel(gfx_, filter_sky_kernel_);
    gfxDestroyKernel(gfx_, shadow_kernel_);
    gfxDestroyProgram(gfx_, shadow_program_);
    gfxDestroyProgram(gfx_, program_);
    gfxDestroyKernel(gfx_, occlusion_prepass_kernel_);
    gfxDestroyProgram(gfx_, occlusion_prepass_program_);
    gfxDestroyKernel(gfx_, occlusion_kernel_);
    gfxDestroyProgram(gfx_, occlusion_program_);
    gfxDestroyKernel(gfx_, occlusion_filter_kernel_);
    gfxDestroyProgram(gfx_, occlusion_filter_program_);
    bvh_program_ = {};
    program_     = {};
}

void LazyGI::createProbes()
{
    uint32_t const nxz      = options_.lazy_gi_probe_count_xz;
    uint32_t const ny       = options_.lazy_gi_probe_count_y;
    uint32_t const cascades = options_.lazy_gi_cascade_count;
    probe_total_            = nxz * ny * nxz * cascades;
    uint32_t const rays     = probe_total_ * LAZYGI_RAYS_PER_PROBE;

    std::vector<uint32_t> const invalid(rays, LAZYGI_INVALID);
    ray_radiance_       = gfxCreateBuffer<glm::vec4>(gfx_, rays);
    ray_prev_radiance_  = gfxCreateBuffer<glm::vec4>(gfx_, rays);
    ray_direction_      = gfxCreateBuffer<uint32_t>(gfx_, rays, invalid.data());
    ray_prev_direction_ = gfxCreateBuffer<uint32_t>(gfx_, rays, invalid.data());
    probe_info_         = gfxCreateBuffer<uint32_t>(gfx_, probe_total_);
    probe_data_         = gfxCreateBuffer<glm::vec4>(gfx_, probe_total_);
    probe_variability_  = gfxCreateBuffer<float>(gfx_, probe_total_);
    probe_events_       = gfxCreateBuffer<uint32_t>(gfx_, LAZYGI_UNSETTLED + 2);
    for (auto &readback : event_readback_)
    {
        readback = gfxCreateBuffer<uint32_t>(gfx_, LAZYGI_UNSETTLED + 2, nullptr, kGfxCpuAccess_Read);
    }
    event_readback_index_ = 0;

    // Atlases: a probe's tile at (x + y * nx, z + cascade * nz)
    uint32_t const tilesX = nxz * ny;
    uint32_t const tilesY = nxz * cascades;
    // The classic rules store ten bits a channel, and how the GPU rounds to them shows in dark places
    irradiance_atlas_ = gfxCreateTexture2D(gfx_, tilesX * LAZYGI_IRR_TILE, tilesY * LAZYGI_IRR_TILE,
        options_.lazy_gi_rotate_rays ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT);
    irradiance_sum_   = gfxCreateTexture2D(gfx_, tilesX * LAZYGI_IRR_TILE, tilesY * LAZYGI_IRR_TILE, DXGI_FORMAT_R32G32B32A32_FLOAT);
    visibility_atlas_ = gfxCreateTexture2D(gfx_, tilesX * LAZYGI_VIS_TILE, tilesY * LAZYGI_VIS_TILE, DXGI_FORMAT_R16G16B16A16_FLOAT);
    visibility_sum_   = gfxCreateTexture2D(gfx_, tilesX * LAZYGI_VIS_TILE, tilesY * LAZYGI_VIS_TILE, DXGI_FORMAT_R32G32B32A32_FLOAT);
    radiance_atlas_   = gfxCreateTexture2D(gfx_, tilesX * LAZYGI_RAD_TILE, tilesY * LAZYGI_RAD_TILE, DXGI_FORMAT_R16G16B16A16_FLOAT);
    radiance_sum_     = gfxCreateTexture2D(gfx_, tilesX * LAZYGI_RAD_TILE, tilesY * LAZYGI_RAD_TILE, DXGI_FORMAT_R16G16B16A16_FLOAT);
    radiance_weights_ = gfxCreateTexture2D(gfx_, tilesX * LAZYGI_RAD_TILE, tilesY * LAZYGI_RAD_TILE, DXGI_FORMAT_R16_FLOAT);
    gfxCommandClearTexture(gfx_, radiance_atlas_);
    gfxCommandClearTexture(gfx_, radiance_sum_);
    gfxCommandClearTexture(gfx_, radiance_weights_);
    radiance_atlas_.setName("LazyGI_RadianceAtlas");
    // (what they hold is read before it is first written: the bounced light of the first trace)
    gfxCommandClearTexture(gfx_, irradiance_atlas_);
    gfxCommandClearTexture(gfx_, irradiance_sum_);
    gfxCommandClearTexture(gfx_, visibility_atlas_);
    gfxCommandClearTexture(gfx_, visibility_sum_);
    irradiance_atlas_.setName("LazyGI_IrradianceAtlas");
    visibility_atlas_.setName("LazyGI_VisibilityAtlas");

    cascade_base_.clear();
    probe_traces_.assign(probe_total_, 0);
    probe_pending_.assign(probe_total_, 0);
    probe_inactive_.assign(probe_total_, 0);
    probe_reset_.assign(probe_total_, 0);
    cascade_scrolled_.clear();
    pending_queue_.clear();
    cursor_     = 0;
    slice_rays_ = 0;
}

void LazyGI::destroyProbes()
{
    gfxDestroyBuffer(gfx_, ray_radiance_);
    gfxDestroyBuffer(gfx_, ray_prev_radiance_);
    gfxDestroyBuffer(gfx_, ray_direction_);
    gfxDestroyBuffer(gfx_, ray_prev_direction_);
    gfxDestroyBuffer(gfx_, probe_info_);
    gfxDestroyBuffer(gfx_, probe_data_);
    gfxDestroyBuffer(gfx_, probe_variability_);
    gfxDestroyBuffer(gfx_, probe_events_);
    for (auto &readback : event_readback_)
    {
        gfxDestroyBuffer(gfx_, readback);
    }
    gfxDestroyTexture(gfx_, irradiance_atlas_);
    gfxDestroyTexture(gfx_, irradiance_sum_);
    gfxDestroyTexture(gfx_, visibility_atlas_);
    gfxDestroyTexture(gfx_, visibility_sum_);
    gfxDestroyTexture(gfx_, radiance_atlas_);
    gfxDestroyTexture(gfx_, radiance_sum_);
    gfxDestroyTexture(gfx_, radiance_weights_);
}

void LazyGI::buildBvh(CapsaicinInternal &capsaicin)
{
    TimedSection const timed_section(*this, "BuildBVH");

    // Every instance's triangles, in instance order
    auto const &instances = capsaicin.getInstanceData();
    std::vector<uint32_t> offsets;
    offsets.reserve(instances.size() + 1);
    uint32_t total = 0;
    for (auto const &instance : instances)
    {
        offsets.push_back(total);
        total += instance.index_count / 3;
    }
    offsets.push_back(total);
    if (total == 0)
    {
        triangle_count_ = 0;
        return;
    }

    gfxDestroyBuffer(gfx_, instance_offsets_);
    instance_offsets_ = gfxCreateBuffer<uint32_t>(gfx_, static_cast<uint32_t>(offsets.size()), offsets.data());
    if (total != triangle_count_)
    {
        gfxDestroyBuffer(gfx_, triangles_);
        gfxDestroyBuffer(gfx_, scene_bounds_);
        gfxDestroyBuffer(gfx_, morton_codes_);
        gfxDestroyBuffer(gfx_, sorted_triangles_);
        gfxDestroyBuffer(gfx_, nodes_);
        gfxDestroyBuffer(gfx_, parents_);
        gfxDestroyBuffer(gfx_, refit_counters_);
        triangles_        = gfxCreateBuffer<glm::vec4>(gfx_, total * 3);
        scene_bounds_     = gfxCreateBuffer<uint32_t>(gfx_, 6);
        morton_codes_     = gfxCreateBuffer<uint32_t>(gfx_, total);
        sorted_triangles_ = gfxCreateBuffer<uint32_t>(gfx_, total);
        nodes_            = gfxCreateBuffer<glm::vec4>(gfx_, (2 * total - 1) * 2);
        parents_          = gfxCreateBuffer<uint32_t>(gfx_, 2 * total - 1);
        refit_counters_   = gfxCreateBuffer<uint32_t>(gfx_, std::max(total - 1, 1U));
        triangles_.setName("LazyGI_Triangles");
        nodes_.setName("LazyGI_BvhNodes");
        triangle_count_ = total;
    }

    gfxProgramSetParameter(gfx_, bvh_program_, "g_TriangleCount", total);
    gfxProgramSetParameter(gfx_, bvh_program_, "g_InstanceCount", static_cast<uint32_t>(instances.size()));
    gfxProgramSetParameter(gfx_, bvh_program_, "g_InstanceTriangleOffsets", instance_offsets_);
    gfxProgramSetParameter(gfx_, bvh_program_, "g_IndexBuffer", capsaicin.getIndexBuffer());
    gfxProgramSetParameter(gfx_, bvh_program_, "g_VertexBuffer", capsaicin.getVertexBuffer());
    gfxProgramSetParameter(gfx_, bvh_program_, "g_VertexDataIndex", capsaicin.getVertexDataIndex());
    gfxProgramSetParameter(gfx_, bvh_program_, "g_InstanceBuffer", capsaicin.getInstanceBuffer());
    gfxProgramSetParameter(gfx_, bvh_program_, "g_TransformBuffer", capsaicin.getTransformBuffer());
    gfxProgramSetParameter(gfx_, bvh_program_, "g_MaterialBuffer", capsaicin.getMaterialBuffer());
    gfxProgramSetParameter(gfx_, bvh_program_, "g_Triangles", triangles_);
    gfxProgramSetParameter(gfx_, bvh_program_, "g_SceneBounds", scene_bounds_);
    gfxProgramSetParameter(gfx_, bvh_program_, "g_MortonCodes", morton_codes_);
    gfxProgramSetParameter(gfx_, bvh_program_, "g_SortedTriangles", sorted_triangles_);
    gfxProgramSetParameter(gfx_, bvh_program_, "g_Nodes", nodes_);
    gfxProgramSetParameter(gfx_, bvh_program_, "g_Parents", parents_);
    gfxProgramSetParameter(gfx_, bvh_program_, "g_RefitCounters", refit_counters_);

    uint32_t const allGroups = DivideRoundUp(total, 128);
    uint32_t const groups    = std::min(allGroups, LAZYGI_BVH_ROW);
    uint32_t const rows      = DivideRoundUp(allGroups, LAZYGI_BVH_ROW);
    gfxCommandBindKernel(gfx_, clear_bounds_kernel_);
    gfxCommandDispatch(gfx_, 1, 1, 1);
    gfxCommandBindKernel(gfx_, extract_kernel_);
    gfxCommandDispatch(gfx_, groups, rows, 1);
    gfxCommandBindKernel(gfx_, morton_kernel_);
    gfxCommandDispatch(gfx_, groups, rows, 1);
    sort_.sortPayload(morton_codes_, total, sorted_triangles_);
    gfxCommandBindKernel(gfx_, hierarchy_kernel_);
    gfxCommandDispatch(gfx_, groups, rows, 1);
    gfxCommandBindKernel(gfx_, refit_kernel_);
    gfxCommandDispatch(gfx_, groups, rows, 1);
}

float LazyGI::cascadeSpacing(uint32_t cascade) const noexcept
{
    if (options_.lazy_gi_volume)
    {
        return cascade == 0 ? 1.0F : 3.0F; // the volume (scaled by its cells' sides), then what surrounds it
    }
    return options_.lazy_gi_base_spacing * static_cast<float>(1U << cascade);
}

void LazyGI::schedule(CapsaicinInternal const &capsaicin, std::vector<glm::uvec2> &traceList,
    std::vector<uint32_t> &resetList)
{
    int const  nxz      = static_cast<int>(options_.lazy_gi_probe_count_xz);
    int const  ny       = static_cast<int>(options_.lazy_gi_probe_count_y);
    glm::ivec3 counts   = {nxz, ny, nxz};
    uint32_t const perCascade = static_cast<uint32_t>(nxz * ny * nxz);
    glm::vec3 const eye = capsaicin.getCamera().eye;
    cascade_eye_ = eye;
    grid_scale_  = glm::vec3(1.0F);
    grid_offset_ = glm::vec3(0.0F);
    if (options_.lazy_gi_volume)
    {
        grid_scale_  = {options_.lazy_gi_volume_spacing_x, options_.lazy_gi_volume_spacing_y,
             options_.lazy_gi_volume_spacing_z};
        grid_offset_ = glm::vec3(options_.lazy_gi_volume_origin_x, options_.lazy_gi_volume_origin_y,
                           options_.lazy_gi_volume_origin_z)
                     - grid_scale_ * (0.5F * static_cast<float>(nxz - 1));
    }
    ++schedule_frame_;

    // What the GPU reported a few frames ago: probes that moved or whose lighting changed (trace all their
    // rays again), and probes that turned inactive or active
    {
        GfxBuffer const &readback = event_readback_[event_readback_index_ % kGfxConstant_BackBufferCount];
        event_count_              = 0;
        if (event_readback_index_ >= kGfxConstant_BackBufferCount)
        {
            uint32_t const *events = gfxBufferGetData<uint32_t>(gfx_, readback);
            event_count_           = std::min(events[0], static_cast<uint32_t>(LAZYGI_MAX_EVENTS));
            std::copy_n(events + LAZYGI_MAX_EVENTS + 1, probe_stats_.size(), probe_stats_.begin());
            if (events[LAZYGI_UNSETTLED + 1] != 0)
            {
                volume_unsettled_ = static_cast<float>(events[LAZYGI_UNSETTLED]) / 4096.0F
                                  / static_cast<float>(events[LAZYGI_UNSETTLED + 1]);
            }
            for (uint32_t i = 0; i < event_count_; ++i)
            {
                uint32_t const probe = events[i + 1] & 0xFFFFFFU;
                uint32_t const event = events[i + 1] >> 24;
                // (what it says of a probe whose place has since changed is about another place)
                if (probe >= probe_total_ || schedule_frame_ - kGfxConstant_BackBufferCount < probe_reset_[probe])
                {
                    continue;
                }
                if (event == LAZYGI_EVENT_INACTIVE || event == LAZYGI_EVENT_ACTIVE)
                {
                    probe_inactive_[probe] = event == LAZYGI_EVENT_INACTIVE ? 1 : 0;
                }
                if ((event == LAZYGI_EVENT_RETRACE || event == LAZYGI_EVENT_ACTIVE) && !probe_pending_[probe])
                {
                    probe_pending_[probe] = 1;
                    pending_queue_.push_back(probe);
                }
            }
        }
    }

    // The cascades follow the camera; probes whose place is new to a cascade start again
    bool const first = cascade_base_.empty();
    cascade_base_.resize(options_.lazy_gi_cascade_count);
    cascade_scrolled_.resize(options_.lazy_gi_cascade_count, 0);
    for (uint32_t c = 0; c < options_.lazy_gi_cascade_count; ++c)
    {
        float const spacing = cascadeSpacing(c);
        // Centred to within half a cell: the window always reaches (n / 2 - 1) cells either side of the eye
        float const      half = 0.5F * spacing;
        glm::ivec3 const base = options_.lazy_gi_volume && c == 0
                                  ? glm::ivec3(0)
                                  : glm::ivec3(FloorDivide(eye.x + half, spacing) - nxz / 2,
                                        FloorDivide(eye.y + half, spacing) - ny / 2,
                                        FloorDivide(eye.z + half, spacing) - nxz / 2);
        glm::ivec3 const old = cascade_base_[c];
        if (!first && base == old)
        {
            continue;
        }
        cascade_base_[c]     = base;
        cascade_scrolled_[c] = schedule_frame_;
        for (int z = 0; z < nxz; ++z)
        {
            for (int y = 0; y < ny; ++y)
            {
                for (int x = 0; x < nxz; ++x)
                {
                    glm::ivec3 const storage = {x, y, z};
                    glm::ivec3 world;
                    for (int a = 0; a < 3; ++a)
                    {
                        world[a] = base[a] + PositiveMod(storage[a] - base[a], counts[a]);
                    }
                    bool const kept = !first && world.x >= old.x && world.x < old.x + nxz && world.y >= old.y
                                   && world.y < old.y + ny && world.z >= old.z && world.z < old.z + nxz;
                    if (kept)
                    {
                        continue;
                    }
                    uint32_t const probe = c * perCascade + static_cast<uint32_t>(x + y * nxz + z * nxz * ny);
                    resetList.push_back(probe);
                    probe_inactive_[probe] = 0;
                    probe_reset_[probe]    = schedule_frame_;
                    if (!probe_pending_[probe])
                    {
                        probe_pending_[probe] = 1;
                        pending_queue_.push_back(probe);
                    }
                }
            }
        }
    }

    // A volume whose light has settled may be left alone until something changes
    if (options_.lazy_gi_rotate_rays && options_.lazy_gi_volume_settle)
    {
        constexpr uint32_t kMinimumUpdates = 17;
        if (volume_updates_ >= kMinimumUpdates && volume_unsettled_ < options_.lazy_gi_variability_threshold
            && pending_queue_.empty())
        {
            full_count_  = 0;
            slice_count_ = 0;
            return;
        }
        ++volume_updates_;
    }

    // A slice: the largest power of two of rays that lets every probe take one a frame
    uint32_t const budget = std::max(options_.lazy_gi_ray_budget, 1U);
    uint32_t       k      = 1;
    while (k < LAZYGI_RAYS_PER_PROBE && static_cast<uint64_t>(k) * 2 * probe_total_ <= budget)
    {
        k *= 2;
    }
    if (k != slice_rays_)
    {
        // Other slices: every probe's rays start again
        slice_rays_ = k;
        for (uint32_t p = 0; p < probe_total_; ++p)
        {
            if (!probe_pending_[p])
            {
                probe_pending_[p] = 1;
                pending_queue_.push_back(p);
            }
        }
    }
    uint32_t const stride = LAZYGI_RAYS_PER_PROBE / k;

    // New probes first, finest cascade first, as many as the budget takes (at least one)
    std::stable_sort(pending_queue_.begin(), pending_queue_.end(),
        [perCascade](uint32_t a, uint32_t b) { return a / perCascade < b / perCascade; });
    uint32_t const fullMax = std::max(budget / LAZYGI_RAYS_PER_PROBE, 1U);
    full_count_ = std::min(static_cast<uint32_t>(pending_queue_.size()), fullMax);
    for (uint32_t i = 0; i < full_count_; ++i)
    {
        uint32_t const probe  = pending_queue_[i];
        uint32_t const cycle  = probe_traces_[probe] / stride + 1;
        probe_traces_[probe]  = (cycle + 1) * stride;
        probe_pending_[probe] = 2; // (traced in full this frame: no slice too)
        traceList.emplace_back(probe, cycle);
    }
    pending_queue_.erase(pending_queue_.begin(), pending_queue_.begin() + full_count_);

    // The rest of the budget: every other probe in turn, a slice each
    uint64_t const left  = budget > full_count_ * LAZYGI_RAYS_PER_PROBE ? budget - full_count_ * LAZYGI_RAYS_PER_PROBE : 0;
    uint64_t const quota = left / k;
    slice_count_         = 0;
    for (uint32_t visited = 0; visited < probe_total_ && slice_count_ < quota; ++visited)
    {
        uint32_t const probe = static_cast<uint32_t>(cursor_++ % probe_total_);
        if (probe_pending_[probe])
        {
            continue;
        }
        if (probe_inactive_[probe] && options_.lazy_gi_classification && !options_.lazy_gi_rotate_rays)
        {
            // Resting probes are traced only while their cascade has lately moved (two cycles of slices):
            // what a moving window brings near them is then judged again
            if (schedule_frame_ - cascade_scrolled_[probe / perCascade] >= 2ULL * stride)
            {
                continue;
            }
        }
        uint32_t const slice = probe_traces_[probe] % stride;
        uint32_t const cycle = probe_traces_[probe] / stride;
        probe_traces_[probe]++;
        traceList.emplace_back(probe | (slice << 24), cycle);
        ++slice_count_;
    }
    for (uint32_t i = 0; i < full_count_; ++i)
    {
        probe_pending_[traceList[i].x] = 0;
    }
    inactive_count_ = static_cast<uint32_t>(std::count(probe_inactive_.begin(), probe_inactive_.end(), 1));
}

void LazyGI::render(CapsaicinInternal &capsaicin) noexcept
{
    RenderOptions const options = convertOptions(capsaicin.getOptions());
    auto const light_sampler    = capsaicin.getComponent<LightSamplerUniform>();
    auto const light_builder    = capsaicin.getComponent<LightBuilder>();

    bool const layoutChanged = options.lazy_gi_cascade_count != options_.lazy_gi_cascade_count
                            || options.lazy_gi_probe_count_xz != options_.lazy_gi_probe_count_xz
                            || options.lazy_gi_probe_count_y != options_.lazy_gi_probe_count_y
                            || options.lazy_gi_base_spacing != options_.lazy_gi_base_spacing
                            || options.lazy_gi_volume != options_.lazy_gi_volume
                            || options.lazy_gi_random_rays != options_.lazy_gi_random_rays
                            || options.lazy_gi_rotate_rays != options_.lazy_gi_rotate_rays
                            || options.lazy_gi_volume_origin_x != options_.lazy_gi_volume_origin_x
                            || options.lazy_gi_volume_origin_y != options_.lazy_gi_volume_origin_y
                            || options.lazy_gi_volume_origin_z != options_.lazy_gi_volume_origin_z
                            || options.lazy_gi_volume_spacing_x != options_.lazy_gi_volume_spacing_x
                            || options.lazy_gi_volume_spacing_y != options_.lazy_gi_volume_spacing_y
                            || options.lazy_gi_volume_spacing_z != options_.lazy_gi_volume_spacing_z;
    if (layoutChanged || options.lazy_gi_multibounce != options_.lazy_gi_multibounce
        || options.lazy_gi_relocation != options_.lazy_gi_relocation
        || options.lazy_gi_classification != options_.lazy_gi_classification
        || options.lazy_gi_hysteresis != options_.lazy_gi_hysteresis || capsaicin.getSceneUpdated()
        || capsaicin.getTransformsUpdated() || capsaicin.getEnvironmentMapUpdated()
        || light_builder->getLightsUpdated())
    {
        volume_updates_ = 0;
    }
    options_ = options;
    if (layoutChanged)
    {
        gfxFinish(gfx_);
        destroyProbes();
        createProbes();
    }
    bool const debugIrradiance = capsaicin.getCurrentDebugView() == "LazyGIIrradiance";
    if (light_sampler->needsRecompile(capsaicin) || debugIrradiance != debug_irradiance_
        || (capsaicin.getCurrentDebugView() == "LazyGIOcclusion") != debug_occlusion_
        || options_.lazy_gi_disable_specular_materials != disable_specular_)
    {
        destroyKernels();
        createKernels(capsaicin);
    }

    // The BVH: built again whenever the scene moves
    if (capsaicin.getFrameIndex() == 0 || triangle_count_ == 0 || capsaicin.getMeshesUpdated()
        || capsaicin.getTransformsUpdated() || capsaicin.getInstancesUpdated())
    {
        buildBvh(capsaicin);
    }
    if (triangle_count_ == 0)
    {
        return;
    }

    // This frame's probes
    std::vector<glm::uvec2> traceList;
    std::vector<uint32_t>   resetList;
    schedule(capsaicin, traceList, resetList);

    auto const    &camera     = capsaicin.getCameraMatrices(capsaicin.getOption<bool>("taa_enable"));
    uint2 const    dimensions = capsaicin.getRenderDimensions();
    GfxBuffer const constants = capsaicin.allocateConstantBuffer<LazyGIConstants>(1);
    {
        LazyGIConstants data = {};
        data.inv_view_proj   = camera.inv_view_projection;
        data.eye             = glm::vec4(capsaicin.getCamera().eye, 1.0F);
        data.dimensions      = dimensions;
        data.frame_index     = capsaicin.getFrameIndex();
        data.cascade_count   = options_.lazy_gi_cascade_count;
        int const nxz        = static_cast<int>(options_.lazy_gi_probe_count_xz);
        int const ny         = static_cast<int>(options_.lazy_gi_probe_count_y);
        data.probe_counts    = glm::ivec4(nxz, ny, nxz, nxz * ny * nxz);
        for (uint32_t c = 0; c < options_.lazy_gi_cascade_count; ++c)
        {
            float const spacing    = cascadeSpacing(c);
            data.cascade_origin[c] = glm::vec4(cascade_eye_, spacing);
            data.cascade_base[c]   = glm::ivec4(cascade_base_[c], 0);
        }
        data.grid_scale        = glm::vec4(grid_scale_, options_.lazy_gi_rotate_rays ? 1.0F : 0.0F);
        data.grid_offset       = glm::vec4(grid_offset_, options_.lazy_gi_volume ? 1.0F : 0.0F);
        data.full_count        = full_count_;
        data.slice_count       = slice_count_;
        data.slice_rays        = slice_rays_;
        data.slice_stride      = LAZYGI_RAYS_PER_PROBE / slice_rays_;
        data.hysteresis        = options_.lazy_gi_hysteresis;
        data.vis_sharpness     = LAZYGI_VIS_SHARPNESS;
        data.normal_bias       = options_.lazy_gi_normal_bias;
        data.view_bias         = options_.lazy_gi_view_bias;
        data.min_frontface_distance = options_.lazy_gi_min_frontface_distance;
        data.irradiance_threshold   = options_.lazy_gi_irradiance_threshold;
        data.upscale                = options_.lazy_gi_upscale ? 1U : 0U;
        data.blocks_x               = DivideRoundUp(dimensions.x, LAZYGI_BLOCK);
        data.brightness_threshold   = options_.lazy_gi_brightness_threshold;
        data.delta_light_start = light_builder->getEnvironmentLightCount();
        data.delta_light_count = light_builder->getDeltaLightCount();
        placeSun(capsaicin, data);
        data.triangle_count    = triangle_count_;
        data.multibounce       = options_.lazy_gi_multibounce ? 1U : 0U;
        data.relocation        = options_.lazy_gi_relocation ? 1U : 0U;
        data.classification    = options_.lazy_gi_classification ? 1U : 0U;
        data.variability_threshold = options_.lazy_gi_variability_threshold;
        data.variability_scale     = options_.lazy_gi_variability_scale;
        data.variability_rate      = options_.lazy_gi_variability_rate;
        data.show_probes           = options_.lazy_gi_show_probes;
        data.show_cascade          = options_.lazy_gi_show_cascade;
        data.reflections           = !disable_specular_ && options_.lazy_gi_reflections ? 1U : 0U;
        data.reflection_rays       = options_.lazy_gi_reflection_rays;
        data.reflection_max_roughness = options_.lazy_gi_reflection_max_roughness;
        data.reflection_random_roughness = options_.lazy_gi_reflection_random_roughness;
        data.reflection_bounces = options_.lazy_gi_reflection_bounces;
        data.one_probe = options_.lazy_gi_one_probe;
        data.random_rays = options_.lazy_gi_random_rays && !options_.lazy_gi_rotate_rays ? 1U : 0U;
        data.sky_in_probes = options_.lazy_gi_sky_in_probes ? 1U : 0U;
        data.occlusion = options_.lazy_gi_ambient_occlusion ? 1U : 0U;
        gfxBufferGetData<LazyGIConstants>(gfx_, constants)[0] = data;
    }

    GfxBuffer const traceBuffer = gfxCreateBuffer<glm::uvec2>(gfx_, std::max(static_cast<uint32_t>(traceList.size()), 1U),
        traceList.empty() ? nullptr : traceList.data());
    GfxBuffer const resetBuffer = gfxCreateBuffer<uint32_t>(gfx_, std::max(static_cast<uint32_t>(resetList.size()), 1U),
        resetList.empty() ? nullptr : resetList.data());

    // Parameters
    gfxProgramSetParameter(gfx_, program_, "g_LazyGIConstants", constants);
    gfxProgramSetParameter(gfx_, program_, "g_IndexBuffer", capsaicin.getIndexBuffer());
    gfxProgramSetParameter(gfx_, program_, "g_VertexBuffer", capsaicin.getVertexBuffer());
    gfxProgramSetParameter(gfx_, program_, "g_VertexDataIndex", capsaicin.getVertexDataIndex());
    gfxProgramSetParameter(gfx_, program_, "g_InstanceBuffer", capsaicin.getInstanceBuffer());
    gfxProgramSetParameter(gfx_, program_, "g_TransformBuffer", capsaicin.getTransformBuffer());
    gfxProgramSetParameter(gfx_, program_, "g_MaterialBuffer", capsaicin.getMaterialBuffer());
    gfxProgramSetParameter(gfx_, program_, "g_EnvironmentBuffer", capsaicin.getEnvironmentBuffer());
    auto const &textures = capsaicin.getTextures();
    gfxProgramSetParameter(gfx_, program_, "g_TextureMaps", textures.data(), static_cast<uint32_t>(textures.size()));
    gfxProgramSetParameter(gfx_, program_, "g_TextureSampler", capsaicin.getAnisotropicSampler());
    gfxProgramSetParameter(gfx_, program_, "g_LinearSampler", clamp_sampler_);
    gfxProgramSetParameter(gfx_, program_, "g_FrameIndex", capsaicin.getFrameIndex());
    light_sampler->addProgramParameters(capsaicin, program_);
    capsaicin.getComponent<BlueNoiseSampler>()->addProgramParameters(capsaicin, program_);

    gfxProgramSetParameter(gfx_, program_, "g_BvhNodes", nodes_);
    gfxProgramSetParameter(gfx_, program_, "g_BvhTriangles", triangles_);
    gfxProgramSetParameter(gfx_, program_, "g_TraceList", traceBuffer);
    gfxProgramSetParameter(gfx_, program_, "g_ResetList", resetBuffer);
    gfxProgramSetParameter(gfx_, program_, "g_ResetCount", static_cast<uint32_t>(resetList.size()));
    gfxProgramSetParameter(gfx_, program_, "g_RayRadiance", ray_radiance_);
    gfxProgramSetParameter(gfx_, program_, "g_RayDirection", ray_direction_);
    gfxProgramSetParameter(gfx_, program_, "g_RayPrevRadiance", ray_prev_radiance_);
    gfxProgramSetParameter(gfx_, program_, "g_RayPrevDirection", ray_prev_direction_);
    gfxProgramSetParameter(gfx_, program_, "g_ProbeInfo", probe_info_);
    gfxProgramSetParameter(gfx_, program_, "g_ProbeData", probe_data_);
    gfxProgramSetParameter(gfx_, program_, "g_ProbeVariability", probe_variability_);
    gfxProgramSetParameter(gfx_, program_, "g_ProbeEvents", probe_events_);
    gfxProgramSetParameter(gfx_, program_, "g_IrradianceAtlas", irradiance_atlas_);
    gfxProgramSetParameter(gfx_, program_, "g_VisibilityAtlas", visibility_atlas_);
    gfxProgramSetParameter(gfx_, program_, "g_IrradianceSum", irradiance_sum_);
    gfxProgramSetParameter(gfx_, program_, "g_VisibilitySum", visibility_sum_);
    gfxProgramSetParameter(gfx_, program_, "g_IrradianceRead", irradiance_atlas_);
    gfxProgramSetParameter(gfx_, program_, "g_VisibilityRead", visibility_atlas_);
    gfxProgramSetParameter(gfx_, program_, "g_RadianceAtlas", radiance_atlas_);
    gfxProgramSetParameter(gfx_, program_, "g_RadianceSum", radiance_sum_);
    gfxProgramSetParameter(gfx_, program_, "g_RadianceWeights", radiance_weights_);
    gfxProgramSetParameter(gfx_, program_, "g_RadianceRead", radiance_atlas_);

    gfxProgramSetParameter(gfx_, program_, "g_DepthBuffer", capsaicin.getSharedTexture("VisibilityDepth"));
    gfxProgramSetParameter(gfx_, program_, "g_GeometryNormalBuffer", capsaicin.getSharedTexture("GeometryNormal"));
    gfxProgramSetParameter(gfx_, program_, "g_ShadingNormalBuffer", capsaicin.getSharedTexture("ShadingNormal"));
    gfxProgramSetParameter(gfx_, program_, "g_VisibilityBuffer", capsaicin.getSharedTexture("Visibility"));
    gfxProgramSetParameter(gfx_, program_, "g_GradientsBuffer", capsaicin.getSharedTexture("Gradients"));
    gfxProgramSetParameter(gfx_, program_, "g_GlobalIlluminationBuffer", capsaicin.getSharedTexture("GlobalIllumination"));
    gfxProgramSetParameter(gfx_, program_, "g_DebugBuffer", capsaicin.getSharedTexture("Debug"));
    uint32_t const blocksY = DivideRoundUp(dimensions.y, LAZYGI_BLOCK);
    uint32_t const blocks  = DivideRoundUp(dimensions.x, LAZYGI_BLOCK) * blocksY;
    if (blocks != block_count_)
    {
        gfxDestroyBuffer(gfx_, block_samples_);
        block_samples_ = gfxCreateBuffer<glm::vec4>(gfx_, blocks * 4);
        block_count_   = blocks;
    }
    gfxProgramSetParameter(gfx_, program_, "g_BlockSamples", block_samples_);

    gfxProgramSetParameter(gfx_, program_, "g_FilteredSky", filtered_sky_);
    if (!sky_filtered_ || capsaicin.getEnvironmentMapUpdated())
    {
        TimedSection const timed_section(*this, "FilterSky");
        gfxCommandBindKernel(gfx_, filter_sky_kernel_);
        for (uint32_t mip = 0; mip < LAZYGI_SKY_MIPS; ++mip)
        {
            uint32_t const groups = DivideRoundUp(LAZYGI_SKY_SIZE >> mip, 8);
            gfxProgramSetParameter(gfx_, program_, "g_FilteredSkyMip", filtered_sky_, mip);
            gfxProgramSetParameter(gfx_, program_, "g_SkyMip", mip);
            gfxCommandDispatch(gfx_, groups, groups, 6);
        }
        sky_filtered_ = true;
    }
    gfxCommandClearBuffer(gfx_, probe_events_, 0);
    if (!resetList.empty())
    {
        TimedSection const timed_section(*this, "ResetProbes");
        gfxCommandBindKernel(gfx_, reset_kernel_);
        gfxCommandDispatch(gfx_, DivideRoundUp(static_cast<uint64_t>(resetList.size()) * LAZYGI_RAYS_PER_PROBE, 64), 1, 1);
    }
    uint32_t const entries = full_count_ + slice_count_;
    if (entries > 0)
    {
        {
            TimedSection const timed_section(*this, "TraceProbes");
            uint64_t const rays = static_cast<uint64_t>(full_count_) * LAZYGI_RAYS_PER_PROBE
                                + static_cast<uint64_t>(slice_count_) * slice_rays_;
            gfxCommandBindKernel(gfx_, trace_kernel_);
            gfxCommandDispatch(gfx_, DivideRoundUp(rays, 64), 1, 1);
        }
        {
            TimedSection const timed_section(*this, "BlendProbes");
            gfxCommandBindKernel(gfx_, blend_irradiance_kernel_);
            gfxCommandDispatch(gfx_, entries, 1, 1);
            gfxCommandBindKernel(gfx_, blend_visibility_kernel_);
            gfxCommandDispatch(gfx_, entries, 1, 1);
        }
        if (options_.lazy_gi_reflections)
        {
            TimedSection const timed_section(*this, "BlendRadiance");
            gfxCommandBindKernel(gfx_, blend_radiance_kernel_);
            gfxCommandDispatch(gfx_, entries, 1, 1);
        }
        {
            TimedSection const timed_section(*this, "UpdateProbes");
            gfxCommandBindKernel(gfx_, update_kernel_);
            gfxCommandDispatch(gfx_, entries, 1, 1);
        }
    }
    if (options_.lazy_gi_show_probes != 0)
    {
        TimedSection const timed_section(*this, "CountProbes");
        gfxCommandBindKernel(gfx_, count_probes_kernel_);
        gfxCommandDispatch(gfx_, DivideRoundUp(probe_total_, 64), 1, 1);
    }
    gfxCommandCopyBuffer(gfx_, event_readback_[event_readback_index_ % kGfxConstant_BackBufferCount], probe_events_);
    if (++event_readback_index_ >= 2 * kGfxConstant_BackBufferCount)
    {
        event_readback_index_ -= kGfxConstant_BackBufferCount;
    }
    if (options_.lazy_gi_ambient_occlusion)
    {
        drawOcclusion(capsaicin);
    }
    gfxProgramSetParameter(gfx_, program_, "g_OcclusionBuffer", occlusion_);
    drawSunShadows(capsaicin, constants);
    gfxProgramSetParameter(gfx_, program_, "g_SunShadows", sun_shadows_);
    gfxProgramSetParameter(gfx_, program_, "g_ShadowSampler", shadow_sampler_);
    {
        if (options_.lazy_gi_upscale)
        {
            TimedSection const timed_section(*this, "GatherBlocks");
            gfxCommandBindKernel(gfx_, select_blocks_kernel_);
            gfxCommandDispatch(gfx_, DivideRoundUp(dimensions.x, LAZYGI_BLOCK), blocksY, 1);
            gfxCommandBindKernel(gfx_, gather_blocks_kernel_);
            gfxCommandDispatch(gfx_, DivideRoundUp(static_cast<uint64_t>(blocks) * 2, 64), 1, 1);
        }
        TimedSection const timed_section(*this, "Resolve");
        gfxCommandBindKernel(gfx_, resolve_kernel_);
        gfxCommandDispatch(gfx_, DivideRoundUp(dimensions.x, 8), DivideRoundUp(dimensions.y, 8), 1);
    }

    if (options_.lazy_gi_show_probes != 0)
    {
        TimedSection const timed_section(*this, "DrawProbes");
        gfxCommandBindKernel(gfx_, draw_probes_kernel_);
        gfxCommandDispatch(gfx_, DivideRoundUp(dimensions.x, 8), DivideRoundUp(dimensions.y, 8), 1);
    }

    gfxDestroyBuffer(gfx_, traceBuffer);
    gfxDestroyBuffer(gfx_, resetBuffer);
    gfxDestroyBuffer(gfx_, constants);
}

void LazyGI::drawOcclusion(CapsaicinInternal &capsaicin)
{
    uint2 const dimensions = capsaicin.getRenderDimensions();
    if (!packed_depth_ || packed_depth_.getWidth() != dimensions.x || packed_depth_.getHeight() != dimensions.y)
    {
        gfxDestroyTexture(gfx_, packed_depth_);
        gfxDestroyTexture(gfx_, raw_occlusion_);
        gfxDestroyTexture(gfx_, occlusion_);
        // Down to about 64 pixels
        uint32_t mips = 1;
        while (mips < 8 && (dimensions.y >> mips) >= 64)
        {
            ++mips;
        }
        packed_depth_  = gfxCreateTexture2D(gfx_, dimensions.x, dimensions.y, DXGI_FORMAT_R32_UINT, mips);
        raw_occlusion_ = gfxCreateTexture2D(gfx_, dimensions.x, dimensions.y, DXGI_FORMAT_R8_UNORM);
        occlusion_     = gfxCreateTexture2D(gfx_, dimensions.x, dimensions.y, DXGI_FORMAT_R8_UNORM);
        packed_depth_.setName("LazyGI_PackedDepth");
        occlusion_.setName("LazyGI_Occlusion");
    }
    bool const      taa       = capsaicin.getOption<bool>("taa_enable");
    auto const     &camera    = capsaicin.getCameraMatrices(false);
    GfxBuffer const constants = capsaicin.allocateConstantBuffer<LazyGIOcclusionConstants>(1);
    {
        // Depth is (z * p22 + p32) / w, with w = z * p23 the linear depth
        auto const              &p    = camera.projection;
        LazyGIOcclusionConstants data = {};
        data.view              = camera.view;
        data.projection        = float2(p[0][0], p[1][1]);
        data.depth_scale       = 1.0F / p[3][2];
        data.depth_offset      = -p[2][2] * p[2][3] / p[3][2];
        data.packed_resolution = dimensions.x | (dimensions.y << 16);
        data.random_seed       = taa ? capsaicin.getFrameIndex() * 0x9E3779B9U : 0U;
        data.mip_count         = packed_depth_.getMipLevels();
        data.view_z            = p[2][3] < 0.0F ? 1.0F : -1.0F;
        gfxBufferGetData<LazyGIOcclusionConstants>(gfx_, constants)[0] = data;
    }
    for (auto const &program : {occlusion_prepass_program_, occlusion_program_, occlusion_filter_program_})
    {
        gfxProgramSetParameter(gfx_, program, "g_OcclusionConstants", constants);
        gfxProgramSetParameter(gfx_, program, "g_ShadingNormalBuffer", capsaicin.getSharedTexture("ShadingNormal"));
        gfxProgramSetParameter(gfx_, program, "g_PointBorderSampler", border_sampler_);
        gfxProgramSetParameter(gfx_, program, "g_PackedBuffer", packed_depth_);
    }
    std::array<GfxTexture, 8> mipTextures;
    std::array<uint32_t, 8>   mipLevels = {};
    for (uint32_t i = 0; i < 8; ++i)
    {
        mipTextures[i] = packed_depth_;
        mipLevels[i]   = std::min(i, packed_depth_.getMipLevels() - 1);
    }
    gfxProgramSetParameter(gfx_, occlusion_prepass_program_, "g_DepthBuffer", capsaicin.getSharedTexture("VisibilityDepth"));
    gfxProgramSetParameter(gfx_, occlusion_prepass_program_, "g_PackedMips", mipTextures.data(), mipLevels.data(), 8U);
    gfxProgramSetParameter(gfx_, occlusion_program_, "g_OccluderTable", occluder_table_);
    gfxProgramSetParameter(gfx_, occlusion_program_, "g_OcclusionOutput", raw_occlusion_);
    gfxProgramSetParameter(gfx_, occlusion_filter_program_, "g_OcclusionInput", raw_occlusion_);
    gfxProgramSetParameter(gfx_, occlusion_filter_program_, "g_OcclusionOutput", occlusion_);

    TimedSection const timed_section(*this, "Occlusion");
    gfxCommandBindKernel(gfx_, occlusion_prepass_kernel_);
    gfxCommandDispatch(gfx_, DivideRoundUp(dimensions.x, 8), DivideRoundUp(dimensions.y, 8), 1);
    gfxCommandBindKernel(gfx_, occlusion_kernel_);
    gfxCommandDispatch(gfx_, DivideRoundUp(dimensions.x, 16), DivideRoundUp(dimensions.y, 16), 1);
    gfxCommandBindKernel(gfx_, occlusion_filter_kernel_);
    gfxCommandDispatch(gfx_, DivideRoundUp(dimensions.x, 16), DivideRoundUp(dimensions.y, 16), 1);
    gfxDestroyBuffer(gfx_, constants);
}

void LazyGI::placeSun(CapsaicinInternal const &capsaicin, LazyGIConstants &data) const
{
    data.sun_direction = glm::vec4(0.0F, 1.0F, 0.0F, 0.0F);
    GfxScene const  scene  = capsaicin.getScene();
    GfxLight const *lights = gfxSceneGetObjects<GfxLight>(scene);
    auto const     *end    = lights + gfxSceneGetObjectCount<GfxLight>(scene);
    auto const     *sun    = std::find_if(lights, end, [](GfxLight const &light) { return light.type == kGfxLightType_Directional; });
    if (!options_.lazy_gi_shadow_map || data.delta_light_count == 0 || sun == end)
    {
        return;
    }
    glm::vec3 const towards = glm::normalize(sun->direction); // already points to the light
    glm::vec3 const right   = glm::normalize(glm::cross(std::abs(towards.y) < 0.9F ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0), towards));
    glm::vec3 const up      = glm::cross(towards, right);
    data.sun_direction      = glm::vec4(towards, 1.0F);
    data.sun_right          = glm::vec4(right, 0.0F);
    data.sun_up             = glm::vec4(up, 0.0F);
    glm::vec3 const eye     = capsaicin.getCamera().eye;
    float           reach   = 6.0F;
    for (auto &window : data.sun_window)
    {
        // Whole texels, so that edges stand still while the camera moves
        float const     texel  = 2.0F * reach / static_cast<float>(LAZYGI_SUN_SIDE);
        glm::vec2 const centre = glm::round(glm::vec2(glm::dot(eye, right), glm::dot(eye, up)) / texel) * texel;
        window                 = glm::vec4(centre, reach, 0.0F);
        reach *= 4.0F;
    }
}

void LazyGI::drawSunShadows(CapsaicinInternal const &capsaicin, GfxBuffer const &constants)
{
    if (!options_.lazy_gi_shadow_map || triangle_count_ == 0)
    {
        return;
    }
    auto const &textures = capsaicin.getTextures();
    gfxProgramSetParameter(gfx_, shadow_program_, "g_LazyGIConstants", constants);
    gfxProgramSetParameter(gfx_, shadow_program_, "g_BvhTriangles", triangles_);
    gfxProgramSetParameter(gfx_, shadow_program_, "g_IndexBuffer", capsaicin.getIndexBuffer());
    gfxProgramSetParameter(gfx_, shadow_program_, "g_VertexBuffer", capsaicin.getVertexBuffer());
    gfxProgramSetParameter(gfx_, shadow_program_, "g_VertexDataIndex", capsaicin.getVertexDataIndex());
    gfxProgramSetParameter(gfx_, shadow_program_, "g_InstanceBuffer", capsaicin.getInstanceBuffer());
    gfxProgramSetParameter(gfx_, shadow_program_, "g_TransformBuffer", capsaicin.getTransformBuffer());
    gfxProgramSetParameter(gfx_, shadow_program_, "g_MaterialBuffer", capsaicin.getMaterialBuffer());
    gfxProgramSetParameter(gfx_, shadow_program_, "g_TextureMaps", textures.data(), static_cast<uint32_t>(textures.size()));
    gfxProgramSetParameter(gfx_, shadow_program_, "g_TextureSampler", capsaicin.getAnisotropicSampler());

    TimedSection const timed_section(*this, "SunShadows");
    gfxCommandClearTexture(gfx_, sun_shadows_);
    gfxCommandBindDepthStencilTarget(gfx_, sun_shadows_);
    constexpr auto side = static_cast<float>(LAZYGI_SUN_SIDE);
    for (uint32_t cascade = 0; cascade < LAZYGI_SUN_CASCADES; ++cascade)
    {
        gfxProgramSetParameter(gfx_, shadow_program_, "g_ShadowCascade", cascade);
        gfxCommandBindKernel(gfx_, shadow_kernel_);
        gfxCommandSetViewport(gfx_, static_cast<float>(cascade) * side, 0.0F, side, side);
        gfxCommandSetScissorRect(gfx_, static_cast<int32_t>(cascade * LAZYGI_SUN_SIDE), 0, LAZYGI_SUN_SIDE, LAZYGI_SUN_SIDE);
        gfxCommandDraw(gfx_, triangle_count_ * 3);
    }
    gfxCommandSetViewport(gfx_);
    gfxCommandSetScissorRect(gfx_);
}

void LazyGI::terminate() noexcept
{
    destroyKernels();
    destroyProbes();
    gfxDestroyBuffer(gfx_, instance_offsets_);
    gfxDestroyBuffer(gfx_, triangles_);
    gfxDestroyBuffer(gfx_, scene_bounds_);
    gfxDestroyBuffer(gfx_, morton_codes_);
    gfxDestroyBuffer(gfx_, sorted_triangles_);
    gfxDestroyBuffer(gfx_, nodes_);
    gfxDestroyBuffer(gfx_, parents_);
    gfxDestroyBuffer(gfx_, refit_counters_);
    gfxDestroySamplerState(gfx_, clamp_sampler_);
    gfxDestroySamplerState(gfx_, border_sampler_);
    gfxDestroySamplerState(gfx_, shadow_sampler_);
    gfxDestroyTexture(gfx_, sun_shadows_);
    gfxDestroyBuffer(gfx_, occluder_table_);
    gfxDestroyTexture(gfx_, filtered_sky_);
    gfxDestroyTexture(gfx_, packed_depth_);
    gfxDestroyTexture(gfx_, raw_occlusion_);
    gfxDestroyTexture(gfx_, occlusion_);
    packed_depth_ = {};
    gfxDestroyBuffer(gfx_, block_samples_);
    block_count_ = 0;
    triangle_count_ = 0;
}

void LazyGI::renderGUI(CapsaicinInternal &capsaicin) const noexcept
{
    if (auto optimised = capsaicin.getOption<bool>("lazy_gi_optimised");
        ImGui::Checkbox("Optimised Software Ray Tracing", &optimised))
    {
        capsaicin.setOption<bool>("lazy_gi_optimised", optimised);
    }
    if (auto multibounce = capsaicin.getOption<bool>("lazy_gi_multibounce");
        ImGui::Checkbox("Multi Bounce", &multibounce))
    {
        capsaicin.setOption<bool>("lazy_gi_multibounce", multibounce);
    }
    if (auto hysteresis = capsaicin.getOption<float>("lazy_gi_hysteresis");
        ImGui::SliderFloat("Hysteresis", &hysteresis, 0.0F, 0.99F))
    {
        capsaicin.setOption<float>("lazy_gi_hysteresis", hysteresis);
    }
    if (auto relocation = capsaicin.getOption<bool>("lazy_gi_relocation");
        ImGui::Checkbox("Probe Relocation", &relocation))
    {
        capsaicin.setOption<bool>("lazy_gi_relocation", relocation);
    }
    if (auto classification = capsaicin.getOption<bool>("lazy_gi_classification");
        ImGui::Checkbox("Probe Classification", &classification))
    {
        capsaicin.setOption<bool>("lazy_gi_classification", classification);
    }
    if (options_.lazy_gi_optimised)
    {
        if (auto budget = static_cast<int>(capsaicin.getOption<uint32_t>("lazy_gi_ray_budget") / 1000);
            ImGui::SliderInt("Ray Budget (thousands)", &budget, 1, 6000))
        {
            capsaicin.setOption<uint32_t>("lazy_gi_ray_budget", static_cast<uint32_t>(budget) * 1000);
        }
        if (auto random = capsaicin.getOption<bool>("lazy_gi_random_rays"); ImGui::Checkbox("Random Rays", &random))
        {
            capsaicin.setOption<bool>("lazy_gi_random_rays", random);
        }
        if (auto disableSpecular = capsaicin.getOption<bool>("lazy_gi_disable_specular_materials");
            ImGui::Checkbox("Disable Specular Materials", &disableSpecular))
        {
            capsaicin.setOption<bool>("lazy_gi_disable_specular_materials", disableSpecular);
        }
        if (!options_.lazy_gi_disable_specular_materials)
        {
            if (auto reflections = capsaicin.getOption<bool>("lazy_gi_reflections"); ImGui::Checkbox("Reflections", &reflections))
            {
                capsaicin.setOption<bool>("lazy_gi_reflections", reflections);
            }
            if (auto rays = static_cast<int>(capsaicin.getOption<uint32_t>("lazy_gi_reflection_rays"));
                ImGui::SliderInt("Reflection Rays per Pixel", &rays, 0, 4))
            {
                capsaicin.setOption<uint32_t>("lazy_gi_reflection_rays", static_cast<uint32_t>(rays));
            }
            if (auto roughness = capsaicin.getOption<float>("lazy_gi_reflection_max_roughness");
                ImGui::SliderFloat("Reflection Rays Max Roughness", &roughness, 0.0F, 1.0F))
            {
                capsaicin.setOption<float>("lazy_gi_reflection_max_roughness", roughness);
            }
            if (auto roughness = capsaicin.getOption<float>("lazy_gi_reflection_random_roughness");
                ImGui::SliderFloat("Random Ray Spread up to Roughness", &roughness, 0.0F, 0.3F))
            {
                capsaicin.setOption<float>("lazy_gi_reflection_random_roughness", roughness);
            }
            if (auto bounces = static_cast<int>(capsaicin.getOption<uint32_t>("lazy_gi_reflection_bounces"));
                ImGui::Combo("Reflections in Reflections", &bounces, "Off\0Probes\0Second Ray\0"))
            {
                capsaicin.setOption<uint32_t>("lazy_gi_reflection_bounces", static_cast<uint32_t>(bounces));
            }
        }
        if (auto one = static_cast<int>(capsaicin.getOption<uint32_t>("lazy_gi_one_probe"));
            ImGui::Combo("One Random Probe", &one, "Off\0Reflection Ray Hits\0And Reflections\0And Diffuse\0"))
        {
            capsaicin.setOption<uint32_t>("lazy_gi_one_probe", static_cast<uint32_t>(one));
        }
        if (auto shadowMap = capsaicin.getOption<bool>("lazy_gi_shadow_map"); ImGui::Checkbox("Shadow Mapped Sun", &shadowMap))
        {
            capsaicin.setOption<bool>("lazy_gi_shadow_map", shadowMap);
        }
        if (auto sky = capsaicin.getOption<bool>("lazy_gi_sky_in_probes"); ImGui::Checkbox("Sky Stored in Probes", &sky))
        {
            capsaicin.setOption<bool>("lazy_gi_sky_in_probes", sky);
        }
        if (auto occlusion = capsaicin.getOption<bool>("lazy_gi_ambient_occlusion"); ImGui::Checkbox("Ambient Occlusion", &occlusion))
        {
            capsaicin.setOption<bool>("lazy_gi_ambient_occlusion", occlusion);
        }
        if (auto upscale = capsaicin.getOption<bool>("lazy_gi_upscale");
            ImGui::Checkbox("Min/Max Depth Upscale (8x8)", &upscale))
        {
            capsaicin.setOption<bool>("lazy_gi_upscale", upscale);
        }
        if (auto threshold = capsaicin.getOption<float>("lazy_gi_variability_threshold");
            ImGui::SliderFloat("Variability Threshold", &threshold, 0.05F, 1.0F))
        {
            capsaicin.setOption<float>("lazy_gi_variability_threshold", threshold);
        }
    }
    if (auto show = static_cast<int>(capsaicin.getOption<uint32_t>("lazy_gi_show_probes"));
        ImGui::Combo("Show Probes", &show, "Off\0Lighting\0State\0"))
    {
        capsaicin.setOption<uint32_t>("lazy_gi_show_probes", static_cast<uint32_t>(show));
    }
    if (options_.lazy_gi_show_probes != 0)
    {
        auto const cascades = static_cast<int>(options_.lazy_gi_cascade_count);
        auto       cascade  = std::min(static_cast<int>(options_.lazy_gi_show_cascade), cascades);
        if (ImGui::SliderInt("Cascade Shown", &cascade, 0, cascades, cascade == cascades ? "All" : "%d"))
        {
            capsaicin.setOption<uint32_t>("lazy_gi_show_cascade", static_cast<uint32_t>(cascade));
        }
        if (options_.lazy_gi_show_probes == LAZYGI_SHOW_STATE)
        {
            ImGui::TextUnformatted("Green: on its grid point. Blue: moved (line to its grid point).");
            ImGui::TextUnformatted("Red: resting, in geometry. Grey: resting, nothing near.");
            ImGui::TextUnformatted("Magenta: in geometry, not resting. Yellow: not traced yet.");
        }
        for (int c = 0; c < cascades; ++c)
        {
            uint32_t const *stats = &probe_stats_[static_cast<size_t>(c) * LAZYGI_STATS];
            ImGui::Text("Cascade %d: %u active, %u moved, %u in geometry, %u near a surface", c, stats[0], stats[1],
                stats[2], stats[3]);
        }
    }
    ImGui::Text("Inactive probes: %u, probe events last frame: %u", inactive_count_, event_count_);
    ImGui::Text("Probes: %u, rays a slice: %u, full traces: %u, slices: %u", probe_total_, slice_rays_, full_count_,
        slice_count_);
}
} // namespace Capsaicin
