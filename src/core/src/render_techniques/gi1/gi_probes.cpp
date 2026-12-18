// GI-1's world probes (gi_probes.hlsl): Godot SDFGI's probes as stock Godot lays them out, every
// probe traced with the same rays each frame, with hardware rays.
#include "gi1.h"
#include "capsaicin_internal.h"
#include <algorithm>
#include <cmath>

namespace Capsaicin
{
namespace
{
constexpr uint32_t kProbeCascades = 4; // gi_probes.hlsl's origin[4]

struct ProbeParams
{
    uint32_t dims[4];
    uint32_t misc[4];
    float    tune[4];
    float    rotation[3][4];
    int32_t  origin[4][4];
    float    spacing[4];
    float    axis[4];
};
} // namespace

struct GI1::ProbeState
{
    uint32_t   rays = 0, cascades = 0;
    float      cell = 0.0F;
    GfxBuffer  rays_buffer, state;
    GfxTexture irradiance, depth;
    int32_t    origin[kProbeCascades][3] {};
};

void GI1::renderProbes(CapsaicinInternal &capsaicin) noexcept
{
    // Godot's: 128 cells a cascade, a probe every 8 (PROBE_DIVISOR 16, so 17 a side), heights
    // scaled by its y scale (75%: 1.5).
    constexpr uint32_t across = 17;
    constexpr float yMult = 1.5F;
    uint32_t const rays = std::clamp(options_.gi1_probe_rays, 8u, 64u);
    uint32_t const cascades = std::clamp(options_.gi1_probe_cascades, 1u, kProbeCascades);
    float const cell = std::max(options_.gi1_probe_cell, 0.01F);
    float const spacing = 8.0F * cell;
    if (probes_ && (capsaicin.getSceneUpdated() || probes_->rays != rays || probes_->cascades != cascades ||
                       probes_->cell != cell))
        releaseProbes();
    uint32_t const dims[3] = {across, across, across};
    uint32_t const perCascade = dims[0] * dims[1] * dims[2];
    if (!probes_)
    {
        probes_ = new ProbeState();
        probes_->rays = rays;
        probes_->cascades = cascades;
        probes_->cell = cell;
        uint32_t const total = perCascade * cascades;
        probes_->rays_buffer = gfxCreateBuffer<float4>(gfx_, total * rays);
        probes_->state = gfxCreateBuffer<uint4>(gfx_, total);
        probes_->irradiance = gfxCreateTexture2D(gfx_, 8 * dims[0] * dims[1], 8 * dims[2] * cascades,
            DXGI_FORMAT_R32G32B32A32_FLOAT, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        probes_->depth = gfxCreateTexture2D(gfx_, 16 * dims[0] * dims[1], 16 * dims[2] * cascades,
            DXGI_FORMAT_R32G32B32A32_FLOAT, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        // Every slot's key is unset, so the first scroll seeds them all.
        gfxCommandClearBuffer(gfx_, probes_->state);
        gfxCommandClearTexture(gfx_, probes_->irradiance);
        gfxCommandClearTexture(gfx_, probes_->depth);
    }
    ProbeState &state = *probes_;

    // Each cascade is centred on the camera, as Godot's, and scrolls by whole probes.
    float3 const eye = capsaicin.getCamera().eye;
    float3 const axis(1.0F, 1.0F / yMult, 1.0F);
    ProbeParams params {};
    params.dims[0] = dims[0];
    params.dims[1] = dims[1];
    params.dims[2] = dims[2];
    params.dims[3] = cascades;
    params.misc[0] = rays;
    params.misc[1] = capsaicin.getFrameIndex();
    params.tune[0] = std::clamp(options_.gi1_probe_history, 0.0F, 0.99F);
    params.tune[1] = 0.1F * options_.gi1_probe_bias;
    params.tune[2] = 0.3F * options_.gi1_probe_bias;
    params.tune[3] = 50.0F;
    for (uint32_t c = 0; c < cascades; ++c)
    {
        float const step = spacing * static_cast<float>(1u << c);
        float3 const anchor = eye / (step * axis);
        for (int a = 0; a < 3; ++a)
            params.origin[c][a] = static_cast<int32_t>(std::round(anchor[a])) - static_cast<int32_t>(dims[a] / 2);
        params.spacing[c] = step;
    }
    params.axis[0] = axis.x;
    params.axis[1] = axis.y;
    params.axis[2] = axis.z;
    // The ray pattern turns each frame, a random rotation from the frame's hash.
    {
        uint32_t h = capsaicin.getFrameIndex() * 747796405u + 2891336453u;
        auto next = [&h]() {
            h = h * 747796405u + 2891336453u;
            uint32_t w = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
            return static_cast<float>((w >> 22u) ^ w) / 4294967296.0F;
        };
        float const u1 = next(), u2 = next() * 6.2831853F, u3 = next() * 6.2831853F;
        float const a = std::sqrt(1.0F - u1), b = std::sqrt(u1);
        // A uniform random unit quaternion (Shoemake), as a matrix.
        float const w = a * std::cos(u2), x = a * std::sin(u2), y = b * std::sin(u3), z = b * std::cos(u3);
        float const m[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
            {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
            {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}};
        for (int r = 0; r < 3; ++r)
            for (int k = 0; k < 3; ++k) params.rotation[r][k] = m[r][k];
    }

    auto bind = [this](char const *name, auto const &v) { gfxProgramSetParameter(gfx_, gi1_program_, name, v); };
    bind("g_GIProbeRays", state.rays_buffer);
    bind("g_GIProbeState", state.state);
    bind("g_GIProbeIrradianceRW", state.irradiance);
    bind("g_GIProbeDepthRW", state.depth);
    bind("g_GIProbeIrradiance", state.irradiance);
    bind("g_GIProbeDepth", state.depth);
    {
        TimedSection const timer(*this, "Probe Scroll");
        for (uint32_t c = cascades; c-- > 0;)
        {
            params.misc[2] = c;
            GfxBuffer const buffer = capsaicin.allocateConstantBuffer<ProbeParams>(1);
            *gfxBufferGetData<ProbeParams>(gfx_, buffer) = params;
            bind("g_GIProbes", buffer);
            gfxCommandBindKernel(gfx_, probe_scroll_);
            gfxCommandDispatch(gfx_, perCascade, 1, 1);
        }
    }
    {
        TimedSection const timer(*this, "Probe Trace");
        gfxCommandBindKernel(gfx_, probe_trace_);
        gfxCommandDispatch(gfx_, (rays + 31) / 32, perCascade, cascades);
    }
    {
        TimedSection const timer(*this, "Probe Blend");
        gfxCommandBindKernel(gfx_, probe_blend_);
        gfxCommandDispatch(gfx_, perCascade, cascades, 1);
    }
}

void GI1::releaseProbes() noexcept
{
    if (!probes_) return;
    gfxDestroyBuffer(gfx_, probes_->rays_buffer);
    gfxDestroyBuffer(gfx_, probes_->state);
    gfxDestroyTexture(gfx_, probes_->irradiance);
    gfxDestroyTexture(gfx_, probes_->depth);
    delete probes_;
    probes_ = nullptr;
}
} // namespace Capsaicin
