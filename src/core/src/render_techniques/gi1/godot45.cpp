// Godot Engine 4.5's SDFGI as GI-1's standalone reference (godot45.hlsl): the passes Godot's
// renderer runs each frame, in its order (servers/rendering/renderer_rd/environment/gi.cpp,
// GI::SDFGI::update, render_region, update_light, update_probes, store_probes, and the GI pass).
// Godot Engine is MIT licensed: Copyright (c) 2014-present Godot Engine contributors,
// Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.
#include "gi1.h"
#include "capsaicin_internal.h"
#include <algorithm>
#include <cmath>

namespace Capsaicin
{
namespace
{
constexpr uint32_t kG45Size = 128;         // SDFGI::CASCADE_SIZE
constexpr uint32_t kG45Axis = 17;          // PROBE_DIVISOR + 1
constexpr uint32_t kG45ProbeCells = 8;     // CASCADE_SIZE / PROBE_DIVISOR
constexpr uint32_t kG45Oct = 6;            // LIGHTPROBE_OCT_SIZE
constexpr uint32_t kG45SH = 16;            // SH_SIZE
constexpr float kG45YMult = 1.5F;          // y scale 75%, Godot's default
constexpr uint32_t kG45MaxCascades = 4;

enum G45Pass : uint32_t
{
    kClearRender,
    kVoxelize,
    kScroll,
    kScrollOcclusion,
    kJFAInitHalf,
    kJFA,
    kJFAOptimized,
    kJFAUpscale,
    kOcclusion,
    kStore,
    kClearLight,
    kDirectLight,
    kSunExtract,
    kIntegrate,
    kIntegrateStore,
    kIntegrateScroll,
    kIntegrateScrollStore,
    kResolve,
    kClearProbes,
    kG45PassCount
};
char const *const kG45Entries[kG45PassCount] = {"G45ClearRender", "G45Voxelize", "G45Scroll", "G45ScrollOcclusion",
    "G45JFAInitHalf", "G45JFA", "G45JFAOptimized", "G45JFAUpscale", "G45Occlusion", "G45Store", "G45ClearLight",
    "G45DirectLight", "G45SunExtract", "G45Integrate", "G45IntegrateStore", "G45IntegrateScroll",
    "G45IntegrateScrollStore", "G45Resolve", "G45ClearProbes"};

struct G45Data
{
    int32_t  position[4][4];
    float    offset[4][4];
    float    camOffset[4][4];
    float    scrollOffset[4][4];
    uint32_t cascades, historyIndex, historySize, rayCount;
    float    rayBias, yMult, normalBias, bounceFeedback;
    float    energy, skyEnergy, skyLod, useOcclusion;
    uint32_t triangleCount, debugView, sun, pad0;
    float    eye[4];
};

int32_t floorDiv(int32_t a, int32_t b) { return a / b; } // C++ and GLSL both truncate toward zero
} // namespace

struct GI1::G45State
{
    uint32_t cascades = 0, history = 0;
    float cell = 0.0F;
    GfxTexture albedo, emission, emissionAniso, facing, renderOcclusion, jfa[2], jfaHalf[2], occlusion;
    GfxTexture sdf[kG45MaxCascades], light[kG45MaxCascades], aniso0[kG45MaxCascades], aniso1[kG45MaxCascades];
    GfxTexture probes, historyTex, average, historyScroll, averageScroll;
    GfxBuffer cells[kG45MaxCascades], dispatchStore[kG45MaxCascades], dispatchCall[kG45MaxCascades], sun;
    GfxSamplerState sampler;
    int32_t position[kG45MaxCascades][3] {};
    float lastOffset[kG45MaxCascades][4] {};
    bool created = false, allLightsDirty[kG45MaxCascades] {};
    uint32_t renderPass = 0, frame = 0;
};

void GI1::createGodot45Kernels(char const **defines, uint32_t count) noexcept
{
    std::vector<char const *> g45(defines, defines + count);
    g45.push_back("GODOT45");
    for (uint32_t i = 0; i < kG45PassCount; ++i)
        g45Kernels_[i] = gfxCreateComputeKernel(gfx_, gi1_program_, kG45Entries[i], g45.data(), uint32_t(g45.size()));
    // _render_sdfgi's draws: double sided, no depth, an empty framebuffer (a colour target nothing writes).
    g45.push_back("GODOT45_RASTER");
    GfxDrawState const raster;
    gfxDrawStateSetCullMode(raster, D3D12_CULL_MODE_NONE);
    gfxDrawStateSetColorTarget(raster, 0, DXGI_FORMAT_R8_UNORM);
    g45RasterKernel_ = gfxCreateGraphicsKernel(gfx_, gi1_program_, raster, "G45Raster", g45.data(), uint32_t(g45.size()));
    if (!g45RasterTarget_)
        g45RasterTarget_ = gfxCreateTexture2D(gfx_, kG45Size, kG45Size, DXGI_FORMAT_R8_UNORM, 1, nullptr,
            D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
}

void GI1::releaseGodot45() noexcept
{
    for (auto &kernel : g45Kernels_)
    {
        gfxDestroyKernel(gfx_, kernel);
        kernel = {};
    }
    gfxDestroyKernel(gfx_, g45RasterKernel_);
    g45RasterKernel_ = {};
    gfxDestroyTexture(gfx_, g45RasterTarget_);
    g45RasterTarget_ = {};
    if (!g45_) return;
    G45State &s = *g45_;
    for (GfxTexture *t : {&s.albedo, &s.emission, &s.emissionAniso, &s.facing, &s.renderOcclusion, &s.jfa[0], &s.jfa[1],
             &s.jfaHalf[0], &s.jfaHalf[1], &s.occlusion, &s.probes, &s.historyTex, &s.average, &s.historyScroll,
             &s.averageScroll})
        gfxDestroyTexture(gfx_, *t);
    for (uint32_t c = 0; c < kG45MaxCascades; ++c)
    {
        for (GfxTexture *t : {&s.sdf[c], &s.light[c], &s.aniso0[c], &s.aniso1[c]}) gfxDestroyTexture(gfx_, *t);
        for (GfxBuffer *b : {&s.cells[c], &s.dispatchStore[c], &s.dispatchCall[c]}) gfxDestroyBuffer(gfx_, *b);
    }
    gfxDestroyBuffer(gfx_, s.sun);
    gfxDestroySamplerState(gfx_, s.sampler);
    delete g45_;
    g45_ = nullptr;
}

void GI1::renderGodot45(CapsaicinInternal &cap, uint2 size) noexcept
{
    uint32_t const cascades = std::clamp(options_.gi1_g45_cascades, 1u, kG45MaxCascades);
    static uint32_t const kConverge[6] = {5, 10, 15, 20, 25, 30};
    uint32_t const history = kConverge[std::min(options_.gi1_g45_converge, 5u)];
    float const cell = std::clamp(options_.gi1_g45_cell, 0.01F, 8.0F);
    if (g45_ && (g45_->cascades != cascades || g45_->history != history || g45_->cell != cell))
    {
        // Godot erases SDFGI and makes it anew when these change.
        GfxKernel kernels[kG45PassCount];
        std::copy(std::begin(g45Kernels_), std::end(g45Kernels_), kernels);
        std::fill(std::begin(g45Kernels_), std::end(g45Kernels_), GfxKernel {});
        GfxKernel const rasterKernel = g45RasterKernel_;
        GfxTexture const rasterTarget = g45RasterTarget_;
        g45RasterKernel_ = {};
        g45RasterTarget_ = {};
        releaseGodot45();
        std::copy(std::begin(kernels), std::end(kernels), g45Kernels_);
        g45RasterKernel_ = rasterKernel;
        g45RasterTarget_ = rasterTarget;
    }
    bool const fresh = !g45_;
    if (!g45_)
    {
        g45_ = new G45State();
        G45State &s = *g45_;
        s.cascades = cascades;
        s.history = history;
        s.cell = cell;
        auto const uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        auto tex3 = [&](uint32_t w, uint32_t h, uint32_t d, DXGI_FORMAT f, char const *name) {
            GfxTexture t = gfxCreateTexture3D(gfx_, w, h, d, f, 1, nullptr, uav);
            t.setName(name);
            return t;
        };
        s.albedo = tex3(kG45Size, kG45Size, kG45Size, DXGI_FORMAT_R16_UINT, "G45_RenderAlbedo");
        s.emission = tex3(kG45Size, kG45Size, kG45Size, DXGI_FORMAT_R32_UINT, "G45_RenderEmission");
        s.emissionAniso = tex3(kG45Size, kG45Size, kG45Size, DXGI_FORMAT_R32_UINT, "G45_RenderEmissionAniso");
        s.facing = tex3(kG45Size, kG45Size, kG45Size, DXGI_FORMAT_R32_UINT, "G45_RenderFacing");
        s.renderOcclusion = tex3(kG45Size, kG45Size, kG45Size * 8, DXGI_FORMAT_R8_UNORM, "G45_RenderOcclusion");
        for (uint32_t i = 0; i < 2; ++i)
        {
            s.jfa[i] = tex3(kG45Size, kG45Size, kG45Size, DXGI_FORMAT_R8G8B8A8_UINT, "G45_RenderSDF");
            s.jfaHalf[i] = tex3(kG45Size / 2, kG45Size / 2, kG45Size / 2, DXGI_FORMAT_R8G8B8A8_UINT, "G45_RenderSDFHalf");
        }
        s.occlusion = tex3(kG45Size * 2, kG45Size, kG45Size * cascades, DXGI_FORMAT_R8G8B8A8_UNORM, "G45_Occlusion");
        uint32_t const solidCells = kG45Size * kG45Size * kG45Size / 4; // sdfgi_solid_cell_ratio 0.25
        for (uint32_t c = 0; c < cascades; ++c)
        {
            s.sdf[c] = tex3(kG45Size, kG45Size, kG45Size, DXGI_FORMAT_R8_UNORM, "G45_SDF");
            s.light[c] = tex3(kG45Size, kG45Size, kG45Size, DXGI_FORMAT_R16G16B16A16_FLOAT, "G45_Light");
            s.aniso0[c] = tex3(kG45Size, kG45Size, kG45Size, DXGI_FORMAT_R8G8B8A8_UNORM, "G45_Aniso0");
            s.aniso1[c] = tex3(kG45Size, kG45Size, kG45Size, DXGI_FORMAT_R8G8_UNORM, "G45_Aniso1");
            s.cells[c] = gfxCreateBuffer<uint4>(gfx_, solidCells);
            s.dispatchStore[c] = gfxCreateBuffer<uint4>(gfx_, 1);
            s.dispatchCall[c] = gfxCreateBuffer<uint4>(gfx_, 1);
            gfxCommandClearBuffer(gfx_, s.dispatchStore[c]);
            gfxCommandClearBuffer(gfx_, s.dispatchCall[c]);
        }
        s.probes = gfxCreateTexture2DArray(gfx_, kG45Axis * kG45Axis * (kG45Oct + 2), kG45Axis * (kG45Oct + 2),
            cascades * 2, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr, uav);
        s.probes.setName("G45_Probes");
        s.historyTex = gfxCreateTexture2DArray(gfx_, kG45Axis * kG45Axis, kG45Axis * kG45SH, cascades * history,
            DXGI_FORMAT_R16G16B16A16_SINT, 1, nullptr, uav);
        s.historyTex.setName("G45_History");
        s.average = gfxCreateTexture2DArray(gfx_, kG45Axis * kG45Axis, kG45Axis * kG45SH, cascades,
            DXGI_FORMAT_R32G32B32A32_SINT, 1, nullptr, uav);
        s.average.setName("G45_Average");
        s.historyScroll = gfxCreateTexture2DArray(gfx_, kG45Axis * kG45Axis, kG45Axis * kG45SH, history,
            DXGI_FORMAT_R16G16B16A16_SINT, 1, nullptr, uav);
        s.averageScroll = gfxCreateTexture2DArray(gfx_, kG45Axis * kG45Axis, kG45Axis * kG45SH, 1,
            DXGI_FORMAT_R32G32B32A32_SINT, 1, nullptr, uav);
        s.sun = gfxCreateBuffer<float4>(gfx_, 3);
        gfxCommandClearBuffer(gfx_, s.sun);
        s.sampler = gfxCreateSamplerState(gfx_, D3D12_FILTER_MIN_MAG_MIP_LINEAR);
    }
    G45State &s = *g45_;

    // The triangle list the voxelisation walks (shared with the old port's).
    bool const geometry = !hddaTriangles_ || cap.getSceneUpdated() || cap.getInstancesUpdated() ||
        cap.getMeshesUpdated() || cap.getTransformsUpdated();
    if (!hddaTriangles_ || cap.getSceneUpdated() || cap.getInstancesUpdated() || cap.getMeshesUpdated())
    {
        std::vector<uint2> triangles;
        for (auto id : cap.getInstanceIdData())
        {
            auto const &inst = cap.getInstanceData()[id];
            for (uint32_t t = 0; t < inst.index_count / 3; ++t) triangles.emplace_back(id, t);
        }
        gfxDestroyBuffer(gfx_, hddaTriangles_);
        hddaTriangles_ = gfxCreateBuffer<uint2>(gfx_, uint32_t(std::max<size_t>(triangles.size(), 1)), triangles.data());
    }

    // GI::SDFGI::create and GI::SDFGI::update: each cascade follows the camera in steps of a probe
    // (8 cells) once the camera is 4 cells past its centre; the slabs it uncovers are dirty.
    float3 world = cap.getCamera().eye;
    world.x += options_.gi1_g45_drift * float(s.frame);
    world.y *= kG45YMult;
    bool dirtyAll[kG45MaxCascades] {};
    int32_t dirty[kG45MaxCascades][3] {};
    int32_t const dragMargin = int32_t(kG45ProbeCells) / 2;
    for (uint32_t c = 0; c < cascades; ++c)
    {
        float const cellSize = cell * float(1u << c);
        if (!s.created || geometry)
        {
            float const probeSize = cellSize * float(kG45ProbeCells);
            for (int a = 0; a < 3; ++a)
                s.position[c][a] = int32_t(std::floor(world[a] / probeSize + 0.5F)) * int32_t(kG45ProbeCells);
            dirtyAll[c] = true;
            continue;
        }
        for (int a = 0; a < 3; ++a)
        {
            int32_t const pos = int32_t(world[a] / cellSize); // Vector3i(): truncation
            int32_t &p = s.position[c][a];
            if (pos < p)
                while (pos < p - dragMargin)
                {
                    p -= dragMargin * 2;
                    dirty[c][a] += dragMargin * 2;
                }
            else if (pos > p)
                while (pos > p + dragMargin)
                {
                    p += dragMargin * 2;
                    dirty[c][a] -= dragMargin * 2;
                }
            if (uint32_t(std::abs(dirty[c][a])) >= kG45Size)
            {
                dirtyAll[c] = true;
                break;
            }
        }
        if (!dirtyAll[c] && (dirty[c][0] || dirty[c][1] || dirty[c][2]))
        {
            uint32_t safe = 1;
            for (int a = 0; a < 3; ++a) safe *= kG45Size - uint32_t(std::abs(dirty[c][a]));
            if (kG45Size * kG45Size * kG45Size - safe > safe / 2) dirtyAll[c] = true;
        }
    }
    s.created = true;

    // The cascades UBO (update_cascades) and the SDFGI UBO of the GI pass (pre_process_gi).
    G45Data data {};
    float3 const eye = cap.getCamera().eye;
    for (uint32_t c = 0; c < cascades; ++c)
    {
        float const cellSize = cell * float(1u << c);
        for (int a = 0; a < 3; ++a)
        {
            data.position[c][a] = s.position[c][a];
            data.offset[c][a] = float(s.position[c][a] - int32_t(kG45Size / 2)) * cellSize;
            data.camOffset[c][a] = data.offset[c][a] - (a == 1 ? eye.y * kG45YMult : eye[a]);
        }
        data.offset[c][3] = 1.0F / cellSize;
        data.camOffset[c][3] = 1.0F / (float(kG45Size) * cellSize / float(kG45Axis - 1));
        // Godot's probe scroll runs before update_cascades: it reads the last frame's offsets.
        for (int a = 0; a < 4; ++a) data.scrollOffset[c][a] = fresh ? data.offset[c][a] : s.lastOffset[c][a];
    }
    static uint32_t const kRays[7] = {4, 8, 16, 32, 64, 96, 128};
    uint32_t rays = 16;
    for (uint32_t r : kRays)
        if (r <= options_.gi1_g45_rays) rays = r;
    data.cascades = cascades;
    data.historyIndex = s.renderPass % history;
    data.historySize = history;
    data.rayCount = rays;
    data.rayBias = 1.1F;                                              // probe_bias
    data.yMult = kG45YMult;
    data.normalBias = (1.1F / float(kG45Size)) * float(kG45Axis - 1); // normal_bias
    data.bounceFeedback = options_.gi1_g45_bounce;
    data.energy = 1.0F;
    data.skyEnergy = options_.gi1_g45_debug / 100 == 7 ? 64.0F : 1.0F; // TEMP
    {
        // Godot's sky radiance map is 256 a side, its integrate pass reads mip 2: 64 a side.
        uint32_t const envSize = cap.getEnvironmentBuffer().getWidth();
        data.skyLod = envSize > 64 ? std::log2(float(envSize) / 64.0F) : 0.0F;
    }
    data.useOcclusion = options_.gi1_g45_occlusion ? 1.0F : 0.0F;
    data.triangleCount = hddaTriangles_.getCount();
    data.debugView = options_.gi1_g45_debug % 100;
    data.pad0      = options_.gi1_g45_debug / 100; // TEMP hash variant
    data.sun = options_.gi1_g45_sun ? 1 : 0;
    data.eye[0] = eye.x;
    data.eye[1] = eye.y;
    data.eye[2] = eye.z;
    GfxBuffer const ubo = cap.allocateConstantBuffer<G45Data>(1);
    *gfxBufferGetData<G45Data>(gfx_, ubo) = data;

    auto bind = [this](char const *name, auto const &v) { gfxProgramSetParameter(gfx_, gi1_program_, name, v); };
    auto run = [this](uint32_t pass, uint32_t x, uint32_t y, uint32_t z) {
        gfxCommandBindKernel(gfx_, g45Kernels_[pass]);
        gfxCommandDispatch(gfx_, x, y, z);
    };
    auto runIndirect = [this](uint32_t pass, GfxBuffer args) {
        gfxCommandBindKernel(gfx_, g45Kernels_[pass]);
        gfxCommandDispatchIndirect(gfx_, args);
    };
    auto int4v = [](int32_t x, int32_t y, int32_t z) { return glm::ivec4(x, y, z, 0); };
    GfxTexture sdfs[kG45MaxCascades], lights[kG45MaxCascades], an0[kG45MaxCascades], an1[kG45MaxCascades];
    for (uint32_t c = 0; c < kG45MaxCascades; ++c)
    {
        uint32_t const k = std::min(c, cascades - 1);
        sdfs[c] = s.sdf[k];
        lights[c] = s.light[k];
        an0[c] = s.aniso0[k];
        an1[c] = s.aniso1[k];
    }
    bind("g_G45", ubo);
    bind("g_G45Triangles", hddaTriangles_);
    bind("g_G45Albedo", s.albedo);
    bind("g_G45Emission", s.emission);
    bind("g_G45EmissionAniso", s.emissionAniso);
    bind("g_G45Facing", s.facing);
    bind("g_G45RenderOcclusion", s.renderOcclusion);
    bind("g_G45OcclusionOut", s.occlusion);
    bind("g_G45Occlusion", s.occlusion);
    gfxProgramSetTextures(gfx_, gi1_program_, "g_G45SDF", sdfs, kG45MaxCascades);
    gfxProgramSetTextures(gfx_, gi1_program_, "g_G45Light", lights, kG45MaxCascades);
    gfxProgramSetTextures(gfx_, gi1_program_, "g_G45Aniso0", an0, kG45MaxCascades);
    gfxProgramSetTextures(gfx_, gi1_program_, "g_G45Aniso1", an1, kG45MaxCascades);
    bind("g_G45Probes", s.probes);
    bind("g_G45ProbesOut", s.probes);
    bind("g_G45History", s.historyTex);
    bind("g_G45Average", s.average);
    bind("g_G45HistoryScroll", s.historyScroll);
    bind("g_G45AverageScroll", s.averageScroll);
    bind("g_G45Sampler", s.sampler);
    bind("g_G45Sun", s.sun);
    bind("g_G45VertexNormal", cap.getSharedTexture("VertexNormal"));
    bind("g_G45MaterialSampler", cap.getLinearWrapSampler());
    bind("g_G45GridSize", kG45Size);
    bind("g_G45Scroll", int4v(0, 0, 0));
    bind("g_G45HalfSize", 0u);
    bind("g_G45StepSize", 1);
    bind("g_G45LightOffset", 0u);
    bind("g_G45LightIncrement", 1u);
    auto bindCascade = [&](uint32_t c) {
        bind("g_G45Cascade", c);
        bind("g_G45SDFOut", s.sdf[c]);
        bind("g_G45LightOut", s.light[c]);
        bind("g_G45Aniso0Out", s.aniso0[c]);
        bind("g_G45Aniso1Out", s.aniso1[c]);
        bind("g_G45Cells", s.cells[c]);
        bind("g_G45DispatchData", s.dispatchStore[c]);
    };
    uint32_t const g3 = kG45Size / 4; // 4x4x4 groups
    if (fresh)
    {
        run(kClearProbes, (kG45Axis * kG45Axis * (kG45Oct + 2) + 7) / 8, (kG45Axis * kG45SH + 7) / 8,
            std::max(cascades * history, cascades * 2));
        for (uint32_t c = 0; c < cascades; ++c)
        {
            bindCascade(c);
            run(kClearLight, g3, g3, g3);
        }
    }
    if (options_.gi1_g45_sun)
    {
        TimedSection const timer(*this, "G45 Sun");
        run(kSunExtract, 1, 1, 1);
    }

    // _render_sdfgi for each pending region, then on a cascade's last region the preprocess of
    // GI::SDFGI::render_region.
    for (uint32_t c = 0; c < cascades; ++c)
    {
        bool const anyDirty = dirtyAll[c] || dirty[c][0] || dirty[c][1] || dirty[c][2];
        if (!anyDirty) continue;
        TimedSection const timer(*this, "G45 Update SDF");
        bindCascade(c);
        run(kClearRender, g3, g3, g3);
        // The regions (get_pending_region_data): the whole cascade, or a slab an axis, each with
        // the earlier axes' slabs chipped off.
        struct Region
        {
            int32_t from[3], to[3];
        };
        std::vector<Region> regions;
        if (dirtyAll[c])
            regions.push_back({{0, 0, 0}, {int32_t(kG45Size), int32_t(kG45Size), int32_t(kG45Size)}});
        else
            for (int j = 0; j < 3; ++j)
            {
                if (!dirty[c][j]) continue;
                Region r {{0, 0, 0}, {int32_t(kG45Size), int32_t(kG45Size), int32_t(kG45Size)}};
                if (dirty[c][j] > 0)
                    r.to[j] = dirty[c][j];
                else
                    r.from[j] = r.to[j] + dirty[c][j];
                for (int k = 0; k < j; ++k)
                {
                    if (dirty[c][k] > 0)
                        r.from[k] += dirty[c][k];
                    else if (dirty[c][k] < 0)
                        r.to[k] += dirty[c][k];
                }
                regions.push_back(r);
            }
        uint32_t const triangles = hddaTriangles_.getCount();
        for (Region const &r : regions)
        {
            bind("g_G45From", int4v(r.from[0], r.from[1], r.from[2]));
            bind("g_G45To", int4v(r.to[0], r.to[1], r.to[2]));
            // Godot draws the region along x, then y, then z: where two draws reach a cell, the later
            // one's albedo stays.
            // Godot's draw transforms (get_pending_region_data, RenderForwardClustered::_render_sdfgi),
            // in its float order, so a fragment's depth lands in the cell Godot's does: the bounds, the
            // camera on the bounds' far face, and sdf_to_bounds' scale and offset along the axis.
            float const cellSize = cell * float(1u << c);
            float const k[3] = {1.0F, float(1.0 / double(kG45YMult)), 1.0F};
            float bp[3], bs[3], half[3], centre[3];
            for (int a = 0; a < 3; ++a)
            {
                bp[a] = float(r.from[a] - int32_t(kG45Size / 2) + s.position[c][a]) * cellSize * k[a];
                bs[a] = float(r.to[a] - r.from[a]) * cellSize * k[a];
                half[a] = bs[a] * 0.5F;
                centre[a] = bp[a] + half[a];
            }
            float const det = bs[0] * (bs[1] * bs[2]); // Basis::invert of the bounds' scale
            float const invDet = 1.0F / det;
            float const inv[3] = {(bs[1] * bs[2]) * invDet, (bs[0] * bs[2]) * invDet, (bs[0] * bs[1]) * invDet};
            for (uint32_t axis = 0; axis < 3; ++axis)
            {
                uint32_t const right = (axis + 1) % 3, up = (axis + 2) % 3;
                // The camera: on the bounds' centre, moved to the far face along the axis.
                float cam[3] = {centre[0], centre[1], centre[2]};
                cam[axis] = centre[axis] + half[axis];
                // sdf_to_bounds = to_bounds.affine_inverse() * cam_transform: a scale and an offset an axis.
                float offset[3];
                for (int a = 0; a < 3; ++a) offset[a] = inv[a] * cam[a] + inv[a] * -bp[a];
                bind("g_G45RastEye", glm::vec4(cam[0], cam[1], cam[2], 0.0F));
                bind("g_G45RastScale", glm::vec4(inv[0], inv[1], inv[2], 0.0F));
                bind("g_G45RastOffset", glm::vec4(offset[0], offset[1], offset[2], 0.0F));
                // set_orthogonal(-h, h, -v, v, 0, d): 2 / (r - l) and so on, in float.
                float const h = half[right], v = half[up], d = half[axis] * 2.0F;
                bind("g_G45RastHalf", glm::vec4(2.0F / (h - -h), 2.0F / (v - -v), 1.0F / d, 0.0F));
                bind("g_G45Axis", axis);
                gfxCommandBindColorTarget(gfx_, 0, g45RasterTarget_);
                gfxCommandSetViewport(gfx_, 0.0F, 0.0F, float(r.to[right] - r.from[right]), float(r.to[up] - r.from[up]));
                gfxCommandSetScissorRect(gfx_, 0, 0, r.to[right] - r.from[right], r.to[up] - r.from[up]);
                gfxCommandBindKernel(gfx_, g45RasterKernel_);
                gfxCommandDraw(gfx_, triangles * 3);
            }
        }
        gfxCommandSetViewport(gfx_);
        gfxCommandSetScissorRect(gfx_);
        glm::ivec4 const scroll = dirtyAll[c] ? int4v(0, 0, 0) : int4v(dirty[c][0], dirty[c][1], dirty[c][2]);
        bind("g_G45Scroll", scroll);
        if (!dirtyAll[c])
        {
            gfxCommandCopyBuffer(gfx_, s.dispatchCall[c], s.dispatchStore[c]);
            runIndirect(kScroll, s.dispatchCall[c]);
            run(kScrollOcclusion, (kG45Size - std::abs(scroll.x) + 3) / 4, (kG45Size - std::abs(scroll.y) + 3) / 4,
                (kG45Size - std::abs(scroll.z) + 3) / 4);
            bind("g_G45Scroll", int4v(floorDiv(scroll.x, kG45ProbeCells), floorDiv(scroll.y, kG45ProbeCells),
                                    floorDiv(scroll.z, kG45ProbeCells)));
            run(kIntegrateScroll, (kG45Axis * kG45Axis + 7) / 8, (kG45Axis + 7) / 8, 1);
            run(kIntegrateScrollStore, (kG45Axis * kG45Axis + 7) / 8, (kG45Axis + 7) / 8, 1);
            if (options_.gi1_g45_bounce > 0.0F)
                run(kIntegrateStore, (kG45Axis * kG45Axis * kG45Oct + 7) / 8, (kG45Axis * kG45Oct + 7) / 8, 1);
            bind("g_G45Scroll", scroll);
        }
        gfxCommandClearBuffer(gfx_, s.dispatchStore[c]);

        // Half size jump flood: regular steps while they are coarse, the optimised ones after,
        // then the upscale and one full size step.
        uint32_t const half = kG45Size / 2;
        bind("g_G45GridSize", half);
        bind("g_G45JFADst", s.jfaHalf[0]);
        run(kJFAInitHalf, half / 4, half / 4, half / 4);
        bind("g_G45HalfSize", 1u);
        uint32_t current = 0;
        uint32_t step = half;
        auto flood = [&](uint32_t pass, uint32_t dispatchSize, GfxTexture const *pair) {
            bind("g_G45StepSize", int32_t(step));
            bind("g_G45JFASrc", pair[current]);
            bind("g_G45JFADst", pair[1 - current]);
            uint32_t const group = pass == kJFAOptimized ? 8 : 4;
            run(pass, dispatchSize / group, dispatchSize / group, dispatchSize / group);
            current = 1 - current;
        };
        while (step > 1)
        {
            step /= 2;
            flood(kJFA, half, s.jfaHalf);
            if (half / (step / 2) >= 8) break;
        }
        while (step > 1)
        {
            step /= 2;
            flood(kJFAOptimized, half, s.jfaHalf);
        }
        bind("g_G45GridSize", kG45Size);
        bind("g_G45JFAHalf", s.jfaHalf[current]);
        bind("g_G45JFADst", s.jfa[0]);
        run(kJFAUpscale, g3, g3, g3);
        bind("g_G45HalfSize", 0u);
        current = 0;
        step = 1;
        bind("g_G45StepSize", 1);
        bind("g_G45JFASrc", s.jfa[0]);
        bind("g_G45JFADst", s.jfa[1]);
        run(kJFAOptimized, kG45Size / 8, kG45Size / 8, kG45Size / 8);

        // Occlusion around each probe, eight dispatches by the probes' parity.
        int32_t const probeGlobal[3] = {floorDiv(s.position[c][0], kG45ProbeCells),
            floorDiv(s.position[c][1], kG45ProbeCells), floorDiv(s.position[c][2], kG45ProbeCells)};
        for (uint32_t i = 0; i < 8; ++i)
        {
            int32_t offset[3] = {int32_t(i & 1), int32_t((i >> 1) & 1), int32_t((i >> 2) & 1)};
            for (int a = 0; a < 3; ++a)
                if (probeGlobal[a] & 1) offset[a] = (offset[a] + 1) & 1;
            bind("g_G45ProbeOffset", int4v(offset[0], offset[1], offset[2]));
            bind("g_G45OccIndex", i);
            run(kOcclusion, kG45ProbeCells + 1 - offset[0], kG45ProbeCells + 1 - offset[1], kG45ProbeCells + 1 - offset[2]);
        }

        bind("g_G45JFASrc", s.jfa[1]);
        run(kStore, g3, g3, g3);
        run(kClearLight, g3, g3, g3);
        bind("g_G45Scroll", int4v(0, 0, 0));
        s.allLightsDirty[c] = true;
    }

    // update_light: every cascade's solid cells lit, a quarter of them a frame once settled.
    {
        TimedSection const timer(*this, "G45 Direct Light");
        static uint32_t const kFrames[5] = {1, 2, 4, 8, 16};
        uint32_t const frames = kFrames[std::min(options_.gi1_g45_light_frames, 4u)];
        for (uint32_t c = 0; c < cascades; ++c)
        {
            bindCascade(c);
            bool const all = s.allLightsDirty[c] || frames == 1;
            bind("g_G45LightOffset", all ? 0u : s.frame % frames);
            bind("g_G45LightIncrement", all ? 1u : frames);
            s.allLightsDirty[c] = false;
            gfxCommandCopyBuffer(gfx_, s.dispatchCall[c], s.dispatchStore[c]);
            runIndirect(kDirectLight, s.dispatchCall[c]);
        }
    }
    // update_probes and store_probes.
    {
        TimedSection const timer(*this, "G45 Probes");
        for (uint32_t c = 0; c < cascades; ++c)
        {
            bind("g_G45Cascade", c);
            run(kIntegrate, (kG45Axis * kG45Axis + 7) / 8, (kG45Axis + 7) / 8, 1);
        }
        for (uint32_t c = 0; c < cascades; ++c)
        {
            bind("g_G45Cascade", c);
            run(kIntegrateStore, (kG45Axis * kG45Axis * kG45Oct + 7) / 8, (kG45Axis * kG45Oct + 7) / 8, 1);
        }
    }
    s.renderPass++;
    {
        TimedSection const timer(*this, "G45 Resolve");
        run(kResolve, (size.x + 7) / 8, (size.y + 7) / 8, 1);
    }
    for (uint32_t c = 0; c < cascades; ++c)
        for (int a = 0; a < 4; ++a) s.lastOffset[c][a] = data.offset[c][a];
    s.frame++;
}
} // namespace Capsaicin
