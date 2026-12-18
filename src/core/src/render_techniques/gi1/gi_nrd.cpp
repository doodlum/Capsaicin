#ifdef GI1_NRD_SDK
#include "gi1.h"
#include "capsaicin_internal.h"
#include <NRD.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace Capsaicin
{
using Microsoft::WRL::ComPtr;

// NRD's entry points, from the static library or from a DLL built with REBLUR_PERFORMANCE_MODE.
// Performance mode is a compile-time switch in NRD, so the second build is loaded on demand.
struct NrdApi
{
    decltype(&nrd::CreateInstance) createInstance = nullptr;
    decltype(&nrd::DestroyInstance) destroyInstance = nullptr;
    decltype(&nrd::GetInstanceDesc) getInstanceDesc = nullptr;
    decltype(&nrd::SetCommonSettings) setCommonSettings = nullptr;
    decltype(&nrd::SetDenoiserSettings) setDenoiserSettings = nullptr;
    decltype(&nrd::GetComputeDispatches) getComputeDispatches = nullptr;
};

static NrdApi const *GetNrdApi(bool performance)
{
    static NrdApi const linked {&nrd::CreateInstance, &nrd::DestroyInstance, &nrd::GetInstanceDesc,
        &nrd::SetCommonSettings, &nrd::SetDenoiserSettings, &nrd::GetComputeDispatches};
    if (!performance) return &linked;
    static NrdApi loaded {};
    static bool tried = false;
    if (!tried)
    {
        tried = true;
        // NRD_perf.dll sits next to this library.
        HMODULE self = nullptr;
        char path[MAX_PATH] = {};
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(&GetNrdApi), &self);
        GetModuleFileNameA(self, path, MAX_PATH);
        if (char *slash = std::strrchr(path, '\\')) slash[1] = 0;
        strcat_s(path, "NRD_perf.dll");
        if (HMODULE dll = LoadLibraryA(path))
        {
            auto get = [dll](auto &fn, char const *name) { fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(dll, name)); };
            get(loaded.createInstance, "CreateInstance");
            get(loaded.destroyInstance, "DestroyInstance");
            get(loaded.getInstanceDesc, "GetInstanceDesc");
            get(loaded.setCommonSettings, "SetCommonSettings");
            get(loaded.setDenoiserSettings, "SetDenoiserSettings");
            get(loaded.getComputeDispatches, "GetComputeDispatches");
        }
        if (!loaded.getComputeDispatches) GFX_PRINTLN("NRD performance mode needs %s", path);
    }
    return loaded.createInstance && loaded.destroyInstance && loaded.getInstanceDesc && loaded.setCommonSettings &&
        loaded.setDenoiserSettings && loaded.getComputeDispatches ? &loaded : nullptr;
}

struct GI1::NrdState
{
    using R = nrd::ResourceType;
    static constexpr nrd::Identifier id = 1;
    struct Pipeline
    {
        ComPtr<ID3D12RootSignature> root;
        ComPtr<ID3D12PipelineState> state;
    };
    struct Frame
    {
        ComPtr<ID3D12DescriptorHeap> heap;
        GfxBuffer constants;
    };
    NrdApi const *api = nullptr;
    nrd::Instance *instance = nullptr;
    nrd::InstanceDesc const *desc = nullptr;
    nrd::ReblurSettings settings {};
    std::vector<Pipeline> pipelines;
    std::vector<Frame> frames;
    std::vector<GfxTexture> permanent, transient;
    GfxTexture viewZ, normals, diffuse, specular, filteredDiff, filteredSpec, lobe;
    // Half resolution: the second SH textures of each lobe, and motion vectors on ReBLUR's grid.
    GfxTexture diffuseSh1, specularSh1, filteredDiffSh1, filteredSpecSh1, motion, pick;
    uint32_t descriptorSize = 0, maxDescriptors = 0, constantStride = 0, maxSets = 0;
    float2 lastJitter = {};
    uint2 size = {};
    uint32_t mode = 0; // 1 checkerboard, 2 full rate, 3 probabilistic.
    bool performance = false;
    bool adaptive = false;
    bool half = false;
    float frameTime = 0.0F;      // Smoothed, seconds.
    uint32_t sinceReset = 0;

    static DXGI_FORMAT format(nrd::Format f)
    {
        using F = nrd::Format;
        switch (f)
        {
        case F::R8_UNORM: return DXGI_FORMAT_R8_UNORM;
        case F::R8_UINT: return DXGI_FORMAT_R8_UINT;
        case F::RG8_UNORM: return DXGI_FORMAT_R8G8_UNORM;
        case F::RG8_UINT: return DXGI_FORMAT_R8G8_UINT;
        case F::RGBA8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case F::RGBA8_SNORM: return DXGI_FORMAT_R8G8B8A8_SNORM;
        case F::R16_SFLOAT: return DXGI_FORMAT_R16_FLOAT;
        case F::R16_UINT: return DXGI_FORMAT_R16_UINT;
        case F::R16_UNORM: return DXGI_FORMAT_R16_UNORM;
        case F::RG16_SFLOAT: return DXGI_FORMAT_R16G16_FLOAT;
        case F::RG16_UNORM: return DXGI_FORMAT_R16G16_UNORM;
        case F::RGBA16_SFLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case F::RGBA16_UNORM: return DXGI_FORMAT_R16G16B16A16_UNORM;
        case F::R32_UINT: return DXGI_FORMAT_R32_UINT;
        case F::R32_SFLOAT: return DXGI_FORMAT_R32_FLOAT;
        case F::RG32_UINT: return DXGI_FORMAT_R32G32_UINT;
        case F::RG32_SFLOAT: return DXGI_FORMAT_R32G32_FLOAT;
        case F::RGBA32_SFLOAT: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case F::R10_G10_B10_A2_UNORM: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case F::R11_G11_B10_UFLOAT: return DXGI_FORMAT_R11G11B10_FLOAT;
        default: return DXGI_FORMAT_UNKNOWN;
        }
    }

    bool diffuseOnly = false; // REBLUR_DIFFUSE_SH: AC Shadows' quarter resolution diffuse

    // reduced: a grid smaller than the screen, with motion vectors of its own (sh implies it).
    bool init(GfxContext gfx, uint2 dimensions, uint32_t lobes, bool specularOnly, bool perf, bool adapt,
        bool sh = false, bool diffuseSh = false, bool reduced = false)
    {
        size = dimensions;
        half = sh || reduced;
        diffuseOnly = diffuseSh;
        mode = lobes;
        performance = perf;
        adaptive = adapt;
        api = GetNrdApi(perf);
        if (!api) return false;
        nrd::DenoiserDesc denoiser {id, diffuseSh ? nrd::Denoiser::REBLUR_DIFFUSE_SH :
            specularOnly ? nrd::Denoiser::REBLUR_SPECULAR :
            sh ? nrd::Denoiser::REBLUR_DIFFUSE_SPECULAR_SH : nrd::Denoiser::REBLUR_DIFFUSE_SPECULAR};
        nrd::InstanceCreationDesc creation {};
        creation.denoisers = &denoiser;
        creation.denoisersNum = 1;
        if (auto const result = api->createInstance(creation, instance); result != nrd::Result::SUCCESS)
        {
            GFX_PRINTLN("NRD CreateInstance failed with result %u", static_cast<uint32_t>(result));
            instance = nullptr;
            return false;
        }
        desc = api->getInstanceDesc(*instance);
        // As NVIDIA's NRD sample sets them. The rest keep NRD's defaults, including the 30 and
        // 50 pixel prepass, which also fills in hit distances for skipped lobes.
        settings.checkerboardMode = mode == 1 ? nrd::CheckerboardMode::BLACK : nrd::CheckerboardMode::OFF;
        settings.hitDistanceReconstructionMode =
            mode == 3 ? nrd::HitDistanceReconstructionMode::AREA_3X3 : nrd::HitDistanceReconstructionMode::OFF;
        settings.fastHistoryClampingSigmaScale = 1.5F;
        settings.minMaterialForDiffuse = 0.0F;  // Material IDs: 0 dielectric, 1 metal.
        // The combined instance keeps metals apart; a specular-only one filters every material.
        settings.minMaterialForSpecular = specularOnly ? 0.0F : 1.0F;
        settings.enableAntiFirefly = true;
        settings.maxAccumulatedFrameNum = 31;
        settings.maxFastAccumulatedFrameNum = 7;
        settings.maxStabilizedFrameNum = 31;
        if (api->setDenoiserSettings(*instance, id, &settings) != nrd::Result::SUCCESS)
        {
            GFX_PRINTLN("NRD rejected the ReBLUR settings");
            return false;
        }
        pipelines.resize(desc->pipelinesNum);
        auto texture = [&](DXGI_FORMAT fmt, uint32_t factor = 1) {
            return gfxCreateTexture2D(gfx, (size.x + factor - 1) / factor, (size.y + factor - 1) / factor,
                fmt, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        };
        auto pool = [&](std::vector<GfxTexture> &out, nrd::TextureDesc const *list, uint32_t count) {
            for (uint32_t i = 0; i < count; ++i)
            {
                auto fmt = format(list[i].format);
                if (fmt == DXGI_FORMAT_UNKNOWN)
                {
                    GFX_PRINTLN("Unhandled NRD format %u", static_cast<uint32_t>(list[i].format));
                    return false;
                }
                out.push_back(texture(fmt, list[i].downsampleFactor));
                if (!out.back()) return false;
            }
            return true;
        };
        if (!pool(permanent, desc->permanentPool, desc->permanentPoolSize)
            || !pool(transient, desc->transientPool, desc->transientPoolSize)) return false;
        viewZ = texture(DXGI_FORMAT_R32_FLOAT);
        normals = texture(DXGI_FORMAT_R10G10B10A2_UNORM);
        diffuse = texture(DXGI_FORMAT_R16G16B16A16_FLOAT);
        specular = texture(DXGI_FORMAT_R16G16B16A16_FLOAT);
        filteredDiff = texture(DXGI_FORMAT_R16G16B16A16_FLOAT);
        filteredSpec = texture(DXGI_FORMAT_R16G16B16A16_FLOAT);
        if (!viewZ || !normals || !diffuse || !specular || !filteredDiff || !filteredSpec) return false;
        if (reduced && !sh)
        {
            motion = texture(DXGI_FORMAT_R16G16_FLOAT);
            if (!motion) return false;
        }
        if (sh)
        {
            diffuseSh1 = texture(DXGI_FORMAT_R16G16B16A16_FLOAT);
            specularSh1 = texture(DXGI_FORMAT_R16G16B16A16_FLOAT);
            filteredDiffSh1 = texture(DXGI_FORMAT_R16G16B16A16_FLOAT);
            filteredSpecSh1 = texture(DXGI_FORMAT_R16G16B16A16_FLOAT);
            motion = texture(DXGI_FORMAT_R16G16_FLOAT);
            pick = texture(DXGI_FORMAT_R32_UINT);
            if (!diffuseSh1 || !specularSh1 || !filteredDiffSh1 || !filteredSpecSh1 || !motion || !pick) return false;
        }

        auto *device = gfxGetDevice(gfx);
        descriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        constantStride = (desc->constantBufferMaxDataSize + 255u) & ~255u;
        auto const &limits = desc->descriptorPoolDesc;
        maxSets = limits.setsMaxNum;
        maxDescriptors = limits.totalTexturesNum + limits.totalStorageTexturesNum;
        frames.resize(gfxGetBackBufferCount(gfx));
        for (auto &frame : frames)
        {
            D3D12_DESCRIPTOR_HEAP_DESC heapDesc {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, maxDescriptors,
                D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
            if (FAILED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&frame.heap)))) return false;
            frame.constants = gfxCreateBuffer<uint8_t>(gfx, constantStride * maxSets, nullptr, kGfxCpuAccess_Write);
            if (!frame.constants) return false;
        }
        return true;
    }

    bool createPipeline(ID3D12Device *device, uint32_t index)
    {
        auto &p = pipelines[index];
        auto const &shader = desc->pipelines[index];
        if (!shader.computeShaderDXIL.size) return false;
        std::vector<D3D12_STATIC_SAMPLER_DESC> samplers(desc->samplersNum);
        for (uint32_t i = 0; i < desc->samplersNum; ++i)
        {
            auto &s = samplers[i];
            s.Filter = desc->samplers[i] == nrd::Sampler::NEAREST_CLAMP ?
                D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            s.MaxAnisotropy = 1;
            s.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            s.MaxLOD = D3D12_FLOAT32_MAX;
            s.ShaderRegister = desc->samplersBaseRegisterIndex + i;
            s.RegisterSpace = desc->constantBufferAndSamplersSpaceIndex;
        }
        std::vector<D3D12_DESCRIPTOR_RANGE> ranges;
        for (uint32_t i = 0; i < shader.resourceRangesNum; ++i)
        {
            auto const &r = shader.resourceRanges[i];
            ranges.push_back({r.descriptorType == nrd::DescriptorType::TEXTURE ?
                D3D12_DESCRIPTOR_RANGE_TYPE_SRV : D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
                r.descriptorsNum, desc->resourcesBaseRegisterIndex, desc->resourcesSpaceIndex,
                D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND});
        }
        D3D12_ROOT_PARAMETER params[2] {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[0].DescriptorTable = {shader.resourceRangesNum, ranges.data()};
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1].Descriptor = {desc->constantBufferRegisterIndex, desc->constantBufferAndSamplersSpaceIndex};
        D3D12_ROOT_SIGNATURE_DESC rootDesc {shader.hasConstantData ? 2u : 1u, params, desc->samplersNum,
            samplers.data(), D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob> blob, errors;
        if (FAILED(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors))) return false;
        if (FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
            IID_PPV_ARGS(&p.root)))) return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC state {};
        state.pRootSignature = p.root.Get();
        state.CS = {shader.computeShaderDXIL.bytecode, static_cast<SIZE_T>(shader.computeShaderDXIL.size)};
        return SUCCEEDED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&p.state)));
    }

    GfxTexture resource(nrd::ResourceDesc const &r, GfxTexture velocity) const
    {
        switch (r.type)
        {
        case R::IN_MV: return half ? motion : velocity;
        case R::IN_DIFF_SH0: return diffuse;
        case R::IN_DIFF_SH1: return diffuseSh1;
        case R::IN_SPEC_SH0: return specular;
        case R::IN_SPEC_SH1: return specularSh1;
        case R::OUT_DIFF_SH0: return filteredDiff;
        case R::OUT_DIFF_SH1: return filteredDiffSh1;
        case R::OUT_SPEC_SH0: return filteredSpec;
        case R::OUT_SPEC_SH1: return filteredSpecSh1;
        case R::IN_VIEWZ: return viewZ;
        case R::IN_NORMAL_ROUGHNESS: return normals;
        case R::IN_DIFF_RADIANCE_HITDIST: return diffuse;
        case R::IN_SPEC_RADIANCE_HITDIST: return specular;
        case R::OUT_DIFF_RADIANCE_HITDIST: return filteredDiff;
        case R::OUT_SPEC_RADIANCE_HITDIST: return filteredSpec;
        case R::PERMANENT_POOL: return permanent[r.indexInPool];
        case R::TRANSIENT_POOL: return transient[r.indexInPool];
        default: return {};
        }
    }

    bool run(GfxContext gfx, CapsaicinInternal const &capsaicin, bool reset)
    {
        auto const &camera = capsaicin.getCameraMatrices(false);
        nrd::CommonSettings common {};
        std::memcpy(common.viewToClipMatrix, &camera.projection, 64);
        std::memcpy(common.viewToClipMatrixPrev, &camera.projection_prev, 64);
        std::memcpy(common.worldToViewMatrix, &camera.view, 64);
        std::memcpy(common.worldToViewMatrixPrev, &camera.view_prev, 64);
        float2 jitter = capsaicin.getOption<bool>("taa_enable") ?
            capsaicin.getCameraJitter() * float2(size) * float2(0.5F, -0.5F) : float2(0.0F);
        for (int i = 0; i < 2; ++i)
        {
            common.resourceSize[i] = common.resourceSizePrev[i] = common.rectSize[i] =
                common.rectSizePrev[i] = static_cast<uint16_t>(size[i]);
            common.motionVectorScale[i] = -1.0F;
            common.cameraJitter[i] = jitter[i];
            common.cameraJitterPrev[i] = reset ? jitter[i] : lastJitter[i];
        }
        lastJitter = jitter;
        common.frameIndex = capsaicin.getFrameIndex();
        common.denoisingRange = 10000.0F;
        if (reset) common.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;
        if (api->setCommonSettings(*instance, common) != nrd::Result::SUCCESS) return false;
        sinceReset = reset ? 0 : sinceReset + 1;
        if (adaptive)
        {
            // NVIDIA's sample accumulates 0.33 s of frames, at most 60, a fifth of that in the fast
            // history, and no more than the frames since the last reset.
            float const dt = static_cast<float>(capsaicin.getFrameTime());
            if (dt > 0.0F) frameTime = frameTime > 0.0F ? 0.95F * frameTime + 0.05F * dt : dt;
            float const fps = std::min(frameTime > 0.0F ? 1.0F / frameTime : 60.0F, 121.0F);
            uint32_t const history = std::min({std::max(static_cast<uint32_t>(0.33F * fps + 0.5F), 1u),
                sinceReset + 1, 60u});
            settings.maxAccumulatedFrameNum = settings.maxStabilizedFrameNum = history;
            settings.maxFastAccumulatedFrameNum = history / 5;
            if (api->setDenoiserSettings(*instance, id, &settings) != nrd::Result::SUCCESS) return false;
        }
        uint32_t count = 0;
        nrd::DispatchDesc const *passes = nullptr;
        if (api->getComputeDispatches(*instance, &id, 1, passes, count) != nrd::Result::SUCCESS ||
            !count || count > maxSets)
        {
            GFX_PRINTLN("NRD returned %u dispatches, limit %u", count, maxSets);
            return false;
        }
        auto *device = gfxGetDevice(gfx);
        auto *cmd = gfxGetCommandList(gfx);
        auto &frame = frames[gfxGetBackBufferIndex(gfx)];
        auto velocity = capsaicin.getSharedTexture("Velocity");
        uint32_t needed = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            auto const &pass = passes[i];
            needed += pass.resourcesNum;
            if (needed > maxDescriptors || pass.constantBufferDataSize > constantStride) return false;
            if (!pipelines[pass.pipelineIndex].state && !createPipeline(device, pass.pipelineIndex))
            {
                GFX_PRINTLN("NRD pipeline failed: %s", pass.name);
                return false;
            }
            for (uint32_t j = 0; j < pass.resourcesNum; ++j)
                if (!resource(pass.resources[j], velocity))
                {
                    GFX_PRINTLN("NRD pass %s needs unsupported resource type %u", pass.name,
                        static_cast<uint32_t>(pass.resources[j].type));
                    return false;
                }
        }

        // Keep descriptors and constant data alive until this back buffer is available again.
        ID3D12DescriptorHeap *heap = frame.heap.Get();
        cmd->SetDescriptorHeaps(1, &heap);
        auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
        auto gpu = heap->GetGPUDescriptorHandleForHeapStart();
        auto *constants = gfxBufferGetData<uint8_t>(gfx, frame.constants);
        auto base = gfxBufferGetResource(gfx, frame.constants)->GetGPUVirtualAddress();
        for (uint32_t i = 0; i < count; ++i)
        {
            auto const &pass = passes[i];
            auto const &pipeline = pipelines[pass.pipelineIndex];
            cmd->SetComputeRootSignature(pipeline.root.Get());
            cmd->SetPipelineState(pipeline.state.Get());
            cmd->SetComputeRootDescriptorTable(0, gpu);
            if (pass.constantBufferDataSize)
            {
                uint32_t const offset = i * constantStride;
                std::memcpy(constants + offset, pass.constantBufferData, pass.constantBufferDataSize);
                cmd->SetComputeRootConstantBufferView(1, base + offset);
            }
            for (uint32_t j = 0; j < pass.resourcesNum; ++j)
            {
                auto const &r = pass.resources[j];
                GfxTexture tex = resource(r, velocity);
                bool const read = r.descriptorType == nrd::DescriptorType::TEXTURE;
                gfxTextureSetResourceState(gfx, tex, read ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE :
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                auto *native = gfxTextureGetResource(gfx, tex);
                if (read) device->CreateShaderResourceView(native, nullptr, cpu);
                else device->CreateUnorderedAccessView(native, nullptr, nullptr, cpu);
                cpu.ptr += descriptorSize;
                gpu.ptr += descriptorSize;
            }
            cmd->Dispatch(pass.gridWidth, pass.gridHeight, 1);
        }
        gfxResetCommandListState(gfx);
        return true;
    }
};

void GI1::releaseNrd() noexcept
{
    for (NrdState **slot : {&nrd_, &nrd_reflections_})
    {
        NrdState *state = *slot;
        if (!state) continue;
        // Native PSOs and descriptor heaps are outside gfx's deferred release queue.
        gfxFinish(gfx_);
        for (auto &frame : state->frames) gfxDestroyBuffer(gfx_, frame.constants);
        for (auto tex : state->permanent) gfxDestroyTexture(gfx_, tex);
        for (auto tex : state->transient) gfxDestroyTexture(gfx_, tex);
        for (auto tex : {state->viewZ, state->normals, state->diffuse, state->specular, state->filteredDiff,
                 state->filteredSpec, state->lobe, state->diffuseSh1, state->specularSh1, state->filteredDiffSh1,
                 state->filteredSpecSh1, state->motion, state->pick})
            gfxDestroyTexture(gfx_, tex);
        if (state->instance) state->api->destroyInstance(*state->instance);
        delete state;
        *slot = nullptr;
    }
}

// Denoise the traced glossy samples with a specular-only ReBLUR instance.
bool GI1::renderReblurReflections(CapsaicinInternal &capsaicin, bool reset) noexcept
{
    uint2 const size = capsaicin.getRenderDimensions();
    uint32_t const mode = options_.gi1_reflection_reblur;
    if (nrd_reflections_ && (nrd_reflections_->size != size || nrd_reflections_->mode != mode ||
        nrd_reflections_->performance != options_.gi1_nrd_performance))
        releaseNrd();
    if (!nrd_reflections_)
    {
        nrd_reflections_ = new NrdState;
        if (!nrd_reflections_->init(gfx_, size, mode, true, options_.gi1_nrd_performance, options_.gi1_nrd_adaptive))
        {
            GFX_PRINTLN("NRD ReBLUR specular instance could not be created");
            return false;
        }
        reset = true;
    }
    auto bind = [this](char const *name, GfxTexture tex) { gfxProgramSetParameter(gfx_, gi1_program_, name, tex); };
    auto dispatch = [&](GfxKernel kernel) {
        gfxCommandBindKernel(gfx_, kernel);
        gfxCommandDispatch(gfx_, (size.x + 7) / 8, (size.y + 7) / 8, 1);
    };
    {
        TimedSection const timer(*this, "ReBLUR Pack");
        bind("g_NrdViewZ", nrd_reflections_->viewZ);
        bind("g_NrdNormals", nrd_reflections_->normals);
        bind("g_NrdSpecular", nrd_reflections_->specular);
        dispatch(reblur_kernels_[0]);
    }
    {
        TimedSection const timer(*this, "ReBLUR Reflections");
        if (!nrd_reflections_->run(gfx_, capsaicin, reset)) return false;
    }
    TimedSection const timer(*this, "ReBLUR Unpack");
    bind("g_NrdFilteredSpec", nrd_reflections_->filteredSpec);
    dispatch(reblur_kernels_[1]);
    return true;
}

bool GI1::renderNrd(CapsaicinInternal &capsaicin, bool reset) noexcept
{
    uint2 const full = capsaicin.getRenderDimensions();
    uint2 const specSize((full.x + 1) / 2, full.y); // reflections: one sample per pair of pixels
    auto bind = [this](char const *name, GfxTexture tex) { gfxProgramSetParameter(gfx_, gi1_program_, name, tex); };
    // Quarter resolution keeps one sample per 2x2 block of pixels; the unpack resolves every pixel.
    bool const half = options_.gi1_nrd_half;
    bool const split = nrdSplit();
    uint2 const size = half ? (full + 1u) / 2u : full;
    // Split: the diffuse instance has no checkerboard; reflections have their own instance.
    uint32_t const mode = split ? 0u : options_.gi1_nrd;
    bool const stale = !nrd_ || nrd_->size != size || nrd_->mode != mode || nrd_->half != half ||
        nrd_->diffuseOnly != split || nrd_->performance != options_.gi1_nrd_performance ||
        nrd_->adaptive != options_.gi1_nrd_adaptive || (split != (nrd_reflections_ != nullptr)) ||
        (nrd_reflections_ && nrd_reflections_->size != specSize);
    if (stale)
    {
        releaseNrd();
        nrd_ = new NrdState;
        if (!nrd_->init(gfx_, size, mode, false, options_.gi1_nrd_performance, options_.gi1_nrd_adaptive, half, split))
            return false;
        if (split)
        {
            nrd_reflections_ = new NrdState;
            if (!nrd_reflections_->init(gfx_, specSize, 0, true, options_.gi1_nrd_performance, options_.gi1_nrd_adaptive,
                    false, false, true))
                return false;
        }
        reset = true;
    }
    bind("g_NrdViewZ", nrd_->viewZ);
    bind("g_NrdNormals", nrd_->normals);
    bind("g_NrdDiffuse", nrd_->diffuse);
    bind("g_NrdSpecular", split ? nrd_reflections_->specular : nrd_->specular);
    if (split)
    {
        bind("g_NrdSpecViewZ", nrd_reflections_->viewZ);
        bind("g_NrdSpecNormals", nrd_reflections_->normals);
        bind("g_NrdSpecMotion", nrd_reflections_->motion);
    }
    if (nrd_->half)
    {
        bind("g_NrdDiffuseSh1", nrd_->diffuseSh1);
        bind("g_NrdSpecularSh1", nrd_->specularSh1);
        bind("g_NrdMotion", nrd_->motion);
        bind("g_NrdPick", nrd_->pick);
    }
    // Probabilistic sampling keeps each pixel's lobe and its probability, signed: negative for specular.
    if (options_.gi1_nrd == 3)
    {
        if (!nrd_->lobe)
            nrd_->lobe = gfxCreateTexture2D(gfx_, size.x, size.y, DXGI_FORMAT_R16_FLOAT, 1, nullptr,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        gfxProgramSetParameter(gfx_, gi1_program_, "g_NrdLobe", nrd_->lobe);
    }
    // The screen march reads the depth buffer itself; the skipped specular rays read last frame's
    // denoised diffuse.
    bind("g_NrdFilteredDiff", nrd_->filteredDiff);
    if (nrd_->half) bind("g_NrdFilteredDiffSh1", nrd_->filteredDiffSh1);
    if (options_.gi1_hybrid_reflections)
        gfxProgramSetParameter(gfx_, gi1_program_, "g_SsrThickness", options_.gi1_hybrid_thickness);
    uint32_t rays = size.x * size.y * (options_.gi1_nrd == 2 && !split ? 2 : 1);
    if (split) rays += specSize.x * specSize.y;
    traceSharc(reset, capsaicin.getFrameIndex(), rays);
    {
        TimedSection const timer(*this, "NRD REBLUR");
        if (!nrd_->run(gfx_, capsaicin, reset || capsaicin.getCameraChanged())) return false;
    }
    if (split)
    {
        TimedSection const timer(*this, "NRD REBLUR Reflections");
        if (!nrd_reflections_->run(gfx_, capsaicin, reset || capsaicin.getCameraChanged())) return false;
    }
    TimedSection const timer(*this, "NRD Unpack");
    bind("g_NrdFilteredDiff", nrd_->filteredDiff);
    bind("g_NrdFilteredSpec", split ? nrd_reflections_->filteredSpec : nrd_->filteredSpec);
    if (nrd_->half)
    {
        bind("g_NrdFilteredDiffSh1", nrd_->filteredDiffSh1);
        bind("g_NrdFilteredSpecSh1", nrd_->filteredSpecSh1);
    }
    bind("g_AmbientOcclusion", capsaicin.getSharedTexture("AmbientOcclusion"));
    gfxCommandBindKernel(gfx_, nrd_unpack_);
    gfxCommandDispatch(gfx_, (full.x + 7) / 8, (full.y + 7) / 8, 1);
    return true;
}
} // namespace Capsaicin
#endif
