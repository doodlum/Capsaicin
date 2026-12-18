// CORTAO, theagentd's circular occluder screen space AO (github.com/theagentd/CORTAO, v1.0.3, MIT,
// Copyright (c) 2026 Daniel Isheden), as GI-1's AO on top of its indirect diffuse. AC Shadows puts
// GTAO over its probe and ray-traced GI (SIGGRAPH 2025); CORTAO takes GTAO's place. With probes
// alone it is all the occlusion closer than the probe spacing; with ReBLUR's rays it adds only what
// their quarter resolution misses (min of the two), and its bent normal guides the SH resolve. The parameter
// structs and their setup are CORTAOParameters.h's, included unmodified.
#include "gi1.h"
#include "capsaicin_internal.h"
#include "../../../../../../third_party/CORTAO/src/CORTAOParameters.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <string>
#include <vector>

namespace Capsaicin
{
struct GI1::CortaoState
{
    GfxProgram      program;
    GfxKernel       prepass, main, filter, apply;
    GfxTexture      packed, raw, output, bent;
    GfxBuffer       table;
    GfxSamplerState border, clamp;
    uint2           size {};
    uint32_t        mips = 0, samples = 0;
};

// stage false: CORTAO's own passes, before GI-1's lighting reads the bent normal; true: the
// occlusion applied to that lighting.
void GI1::renderCortao(CapsaicinInternal &capsaicin, bool apply) noexcept
{
    if (apply)
    {
        if (!cortao_) return;
        uint2 const size = cortao_->size;
        TimedSection const timer(*this, "CORTAO Apply");
        gfxCommandBindKernel(gfx_, cortao_->apply);
        gfxCommandDispatch(gfx_, (size.x + 7) / 8, (size.y + 7) / 8, 1);
        return;
    }
    uint2 const size = capsaicin.getRenderDimensions();
    uint32_t const samples = std::clamp(options_.gi1_cortao_samples, 4u, 32u);
    if (cortao_ && (cortao_->size != size || cortao_->samples != samples)) releaseCortao();
    if (!cortao_)
    {
        cortao_ = new CortaoState();
        auto &state = *cortao_;
        state.size = size;
        state.samples = samples;
        // The packed depth and normal's mips go down to about 64 texels, as the README advises.
        state.mips = 1;
        while (state.mips < 8 && (std::min(size.x, size.y) >> state.mips) >= 64) ++state.mips;
        state.packed = gfxCreateTexture2D(gfx_, size.x, size.y, DXGI_FORMAT_R32_UINT, state.mips, nullptr,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        state.raw = gfxCreateTexture2D(gfx_, size.x, size.y, DXGI_FORMAT_R8_UNORM, 1, nullptr,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        state.output = gfxCreateTexture2D(gfx_, size.x, size.y, DXGI_FORMAT_R8_UNORM, 1, nullptr,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        state.bent = gfxCreateTexture2D(gfx_, size.x, size.y, DXGI_FORMAT_R8G8B8A8_UNORM, 1, nullptr,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        // The 16 ray occluder table the README recommends: 24x24x16 texels of 16 ray bits.
        std::string const path = capsaicin.getShaderPaths()[0] +
            "../../../../third_party/CORTAO/tables/occluder/24x24x16x16_R16_UINT.bin";
        std::ifstream file(path, std::ios::binary);
        std::vector<uint16_t> table(24 * 24 * 16);
        file.read(reinterpret_cast<char *>(table.data()), static_cast<std::streamsize>(table.size() * sizeof(uint16_t)));
        if (!file)
        {
            GFX_PRINTLN("CORTAO: cannot read %s, AO disabled", path.c_str());
            std::fill(table.begin(), table.end(), uint16_t(0));
        }
        std::vector<uint32_t> const widened(table.begin(), table.end());
        state.table = gfxCreateBuffer<uint32_t>(gfx_, static_cast<uint32_t>(widened.size()), widened.data());
        state.border = gfxCreateSamplerState(gfx_, D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
            D3D12_TEXTURE_ADDRESS_MODE_BORDER, D3D12_TEXTURE_ADDRESS_MODE_BORDER);
        state.clamp = gfxCreateSamplerState(gfx_, D3D12_FILTER_MIN_MAG_MIP_POINT);
        state.program = capsaicin.createProgram("render_techniques/gi1/cortao");
        std::string const sampleDefine = "CORTAO_SAMPLE_COUNT=" + std::to_string(samples);
        char const *prepass[] = {"CORTAO_PASS=0"};
        char const *main[] = {"CORTAO_PASS=1", sampleDefine.c_str()};
        char const *filter[] = {"CORTAO_PASS=2"};
        state.prepass = gfxCreateComputeKernel(gfx_, state.program, "CORTAOPrepass", prepass, 1);
        state.main = gfxCreateComputeKernel(gfx_, state.program, "CORTAOMain", main, 2);
        state.filter = gfxCreateComputeKernel(gfx_, state.program, "CORTAOFilter", filter, 1);
        state.apply = gfxCreateComputeKernel(gfx_, state.program, "CORTAOApply", filter, 1);
    }
    auto &state = *cortao_;
    auto const &camera = capsaicin.getCamera();
    auto const &matrices = capsaicin.getCameraMatrices(capsaicin.getOption<bool>("taa_enable"));
    CORTAO::CORTAOConfigurationParameters config {};
    config.width = size.x;
    config.height = size.y;
    config.mipCount = state.mips;
    config.randomSeed = capsaicin.getFrameIndex() * 0x9E3779B9u;
    config.flipY = true; // D3D's texture y runs down
    config.isPerspective = true;
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
        {
            config.projectionMatrix[c][r] = matrices.projection[c][r];
            config.inverseProjectionMatrix[c][r] = matrices.inv_projection[c][r];
        }
    // Capsaicin's depth is reversed (glm::perspective is given far, then near), which CORTAO takes
    // as a near plane beyond the far one.
    config.nearPlane = camera.farZ;
    config.farPlane = camera.nearZ;
    // Metres, the same in both tiers: about a probe spacing, the scale the probes miss. With rays,
    // the min with their occlusion (CORTAOApply) keeps it from darkening what they already found.
    float radius = options_.gi1_cortao_radius;
    if (radius <= 0.0F) radius = 1.0F;
    config.maxRadius = radius;
    CORTAO::CORTAOPrepassParameters prepassParameters {};
    CORTAO::CORTAOMainPassParameters mainParameters {};
    CORTAO::CORTAOFilterPassParameters filterParameters {};
    CORTAO::populatePrepassParameters(config, &prepassParameters);
    CORTAO::populateMainPassParameters(config, &mainParameters);
    CORTAO::populateFilterPassParameters(config, &filterParameters);
    auto constants = [&](char const *name, auto const &value) {
        using T = std::decay_t<decltype(value)>;
        GfxBuffer const buffer = capsaicin.allocateConstantBuffer<T>(1);
        *gfxBufferGetData<T>(gfx_, buffer) = value;
        gfxProgramSetParameter(gfx_, state.program, name, buffer);
    };
    constants("g_CortaoPrepass", prepassParameters);
    constants("g_CortaoMain", mainParameters);
    constants("g_CortaoFilter", filterParameters);
    gfxProgramSetParameter(gfx_, state.program, "g_View", matrices.view);
    gfxProgramSetParameter(gfx_, state.program, "g_DepthBuffer", capsaicin.getSharedTexture("VisibilityDepth"));
    gfxProgramSetParameter(gfx_, state.program, "g_ShadingNormalBuffer", capsaicin.getSharedTexture("ShadingNormal"));
    gfxProgramSetParameter(gfx_, state.program, "g_NearestBorderSampler", state.border);
    gfxProgramSetParameter(gfx_, state.program, "g_NearestClampSampler", state.clamp);
    GfxTexture packedMips[8];
    uint32_t mipLevels[8];
    for (uint32_t i = 0; i < 8; ++i)
    {
        packedMips[i] = state.packed;
        mipLevels[i] = std::min(i, state.mips - 1);
    }
    gfxProgramSetParameter(gfx_, state.program, "g_CortaoPacked", packedMips, mipLevels, 8);
    gfxProgramSetParameter(gfx_, state.program, "g_CortaoPackedRead", state.packed);
    gfxProgramSetParameter(gfx_, state.program, "g_CortaoOccluderTable", state.table);
    gfxProgramSetParameter(gfx_, state.program, "g_CortaoRaw", state.raw);
    gfxProgramSetParameter(gfx_, state.program, "g_CortaoRawRead", state.raw);
    gfxProgramSetParameter(gfx_, state.program, "g_CortaoOutput", state.output);
    gfxProgramSetParameter(gfx_, state.program, "g_IrradianceBuffer", irradiance_buffer_);
    gfxProgramSetParameter(gfx_, state.program, "g_AmbientOcclusion", capsaicin.getSharedTexture("AmbientOcclusion"));
    gfxProgramSetParameter(gfx_, state.program, "g_CortaoDimensions", size);
    // With ReBLUR's rays, the min with their own occlusion; GI-1's screen probes have none.
    gfxProgramSetParameter(gfx_, state.program, "g_CortaoCombine", options_.gi1_nrd ? 1u : 0u);
    gfxProgramSetParameter(gfx_, state.program, "g_CortaoBent", state.bent);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_CortaoBent", state.bent);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_UseCortaoBent", options_.gi1_cortao_bent ? 1u : 0u);
    TimedSection const timer(*this, "CORTAO");
    gfxCommandBindKernel(gfx_, state.prepass);
    gfxCommandDispatch(gfx_, (size.x + 7) / 8, (size.y + 7) / 8, 1);
    gfxCommandBindKernel(gfx_, state.main);
    gfxCommandDispatch(gfx_, (size.x + 15) / 16, (size.y + 15) / 16, 1);
    gfxCommandBindKernel(gfx_, state.filter);
    gfxCommandDispatch(gfx_, (size.x + 15) / 16, (size.y + 15) / 16, 1);
}

void GI1::releaseCortao() noexcept
{
    if (!cortao_) return;
    auto &state = *cortao_;
    for (auto *kernel : {&state.prepass, &state.main, &state.filter, &state.apply})
        gfxDestroyKernel(gfx_, *kernel);
    gfxDestroyProgram(gfx_, state.program);
    for (auto *texture : {&state.packed, &state.raw, &state.output, &state.bent}) gfxDestroyTexture(gfx_, *texture);
    gfxDestroyBuffer(gfx_, state.table);
    gfxDestroySamplerState(gfx_, state.border);
    gfxDestroySamplerState(gfx_, state.clamp);
    delete cortao_;
    cortao_ = nullptr;
}
} // namespace Capsaicin
