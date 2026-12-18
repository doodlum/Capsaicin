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

#include "gi1.h"

#include "capsaicin_internal.h"
#include "components/blue_noise_sampler/blue_noise_sampler.h"
#include "components/brdf_lut/brdf_lut.h"
#include "components/light_sampler_grid_stream/light_sampler_grid_stream.h"
#include "components/prefilter_ibl/prefilter_ibl.h"
#include "components/random_number_generator/random_number_generator.h"

#include "physx_tree.inl"

namespace Capsaicin
{
static auto *const kPopulateScreenProbesRaygenShaderName     = "PopulateScreenProbesRaygen";
static auto *const kPopulateScreenProbesMissShaderName       = "PopulateScreenProbesMiss";
static auto *const kPopulateScreenProbesAnyHitShaderName     = "PopulateScreenProbesAnyHit";
static auto *const kPopulateScreenProbesClosestHitShaderName = "PopulateScreenProbesClosestHit";
static auto *const kPopulateScreenProbesHitGroupName         = "PopulateScreenProbesHitGroup";

static auto *const kPopulateMultibounceCellsRaygenShaderName     = "PopulateMultibounceCellsRaygen";
static auto *const kPopulateMultibounceCellsMissShaderName       = "PopulateMultibounceCellsMiss";
static auto *const kPopulateMultibounceCellsAnyHitShaderName     = "PopulateMultibounceCellsAnyHit";
static auto *const kPopulateMultibounceCellsClosestHitShaderName = "PopulateMultibounceCellsClosestHit";
static auto *const kPopulateMultibounceCellsHitGroupName         = "PopulateMultibounceCellsHitGroup";

static auto *const kPopulateCellsRaygenShaderName     = "PopulateCellsRaygen";
static auto *const kPopulateCellsMissShaderName       = "PopulateCellsMiss";
static auto *const kPopulateCellsAnyHitShaderName     = "PopulateCellsAnyHit";
static auto *const kPopulateCellsClosestHitShaderName = "PopulateCellsClosestHit";
static auto *const kPopulateCellsHitGroupName         = "PopulateCellsHitGroup";

static auto *const kTraceReflectionsRaygenShaderName     = "TraceReflectionsRaygen";
static auto *const kTraceReflectionsMissShaderName       = "TraceReflectionsMiss";
static auto *const kTraceReflectionsAnyHitShaderName     = "TraceReflectionsAnyHit";
static auto *const kTraceReflectionsClosestHitShaderName = "TraceReflectionsClosestHit";
static auto *const kTraceReflectionsHitGroupName         = "TraceReflectionsHitGroup";

GI1::Base::Base(GI1 &gi1)
    : gfx_(gi1.gfx_)
    , self(gi1)
{}

GI1::ScreenProbes::ScreenProbes(GI1 &gi1)
    : Base(gi1)
{}

GI1::ScreenProbes::~ScreenProbes()
{
    for (GfxTexture const &probe_buffer : probe_buffers_)
    {
        gfxDestroyTexture(gfx_, probe_buffer);
    }
    for (GfxTexture const &probe_mask_buffer : probe_mask_buffers_)
    {
        gfxDestroyTexture(gfx_, probe_mask_buffer);
    }

    for (GfxBuffer const &probe_sh_buffer : probe_sh_buffers_)
    {
        gfxDestroyBuffer(gfx_, probe_sh_buffer);
    }
    for (GfxBuffer const &probe_spawn_buffer : probe_spawn_buffers_)
    {
        gfxDestroyBuffer(gfx_, probe_spawn_buffer);
    }
    gfxDestroyBuffer(gfx_, probe_spawn_scan_buffer_);
    gfxDestroyBuffer(gfx_, probe_spawn_index_buffer_);
    gfxDestroyBuffer(gfx_, probe_spawn_probe_buffer_);
    gfxDestroyBuffer(gfx_, probe_spawn_sample_buffer_);
    gfxDestroyBuffer(gfx_, probe_spawn_radiance_buffer_);
    gfxDestroyBuffer(gfx_, probe_empty_tile_buffer_);
    gfxDestroyBuffer(gfx_, probe_empty_tile_count_buffer_);
    gfxDestroyBuffer(gfx_, probe_override_tile_buffer_);
    gfxDestroyBuffer(gfx_, probe_override_tile_count_buffer_);
    gfxDestroyTexture(gfx_, probe_cached_tile_buffer_);
    gfxDestroyTexture(gfx_, probe_cached_tile_index_buffer_);
    for (GfxBuffer const &probe_cached_tile_lru_buffer : probe_cached_tile_lru_buffers_)
    {
        gfxDestroyBuffer(gfx_, probe_cached_tile_lru_buffer);
    }
    gfxDestroyBuffer(gfx_, probe_cached_tile_lru_flag_buffer_);
    gfxDestroyBuffer(gfx_, probe_cached_tile_lru_count_buffer_);
    gfxDestroyBuffer(gfx_, probe_cached_tile_lru_index_buffer_);
    gfxDestroyBuffer(gfx_, probe_cached_tile_mru_buffer_);
    gfxDestroyBuffer(gfx_, probe_cached_tile_mru_count_buffer_);
    gfxDestroyBuffer(gfx_, probe_cached_tile_list_buffer_);
    gfxDestroyBuffer(gfx_, probe_cached_tile_list_count_buffer_);
    gfxDestroyBuffer(gfx_, probe_cached_tile_list_index_buffer_);
    gfxDestroyBuffer(gfx_, probe_cached_tile_list_element_buffer_);
    gfxDestroyBuffer(gfx_, probe_cached_tile_list_element_count_buffer_);
}

void GI1::ScreenProbes::ensureMemoryIsAllocated(CapsaicinInternal const &capsaicin)
{
    auto const buffer_dimensions = capsaicin.getRenderDimensions();

    uint2 const probe_count {(buffer_dimensions.x + probe_size_ - 1) / probe_size_,
        (buffer_dimensions.y + probe_size_ - 1) / probe_size_};

    uint32_t const probe_buffer_width  = probe_count[0] * probe_size_;
    uint32_t const probe_buffer_height = probe_count[1] * probe_size_;

    uint32_t const probe_mask_mip_count = gfxCalculateMipCount(probe_count[0], probe_count[1]);

    uint32_t const max_probe_count = probe_count[0] * probe_count[1];
    max_probe_spawn_count = ((buffer_dimensions.x + probe_spawn_tile_size_ - 1) / probe_spawn_tile_size_)
                          * ((buffer_dimensions.y + probe_spawn_tile_size_ - 1) / probe_spawn_tile_size_);

    max_ray_count = max_probe_spawn_count * probe_size_ * probe_size_;

    if (probe_buffers_->getWidth() != probe_buffer_width
        || probe_buffers_->getHeight() != probe_buffer_height)
    {
        for (GfxTexture const &probe_buffer : probe_buffers_)
        {
            gfxDestroyTexture(gfx_, probe_buffer);
        }

        for (uint32_t i = 0; i < ARRAYSIZE(probe_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_ProbeBuffer%u", i);

            probe_buffers_[i] = gfxCreateTexture2D(gfx_, probe_buffer_width, probe_buffer_height,
                DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            probe_buffers_[i].setName(buffer);
        }
    }

    if (probe_mask_buffers_->getWidth() != probe_count[0]
        || probe_mask_buffers_->getHeight() != probe_count[1])
    {
        for (GfxTexture const &probe_mask_buffer : probe_mask_buffers_)
        {
            gfxDestroyTexture(gfx_, probe_mask_buffer);
        }

        gfxCommandBindKernel(gfx_, self.clear_probe_mask_kernel_);

        uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, self.clear_probe_mask_kernel_);

        for (uint32_t i = 0; i < ARRAYSIZE(probe_mask_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_ProbeMaskBuffer%u", i);

            probe_mask_buffers_[i] =
                gfxCreateTexture2D(gfx_, probe_count[0], probe_count[1], DXGI_FORMAT_R32_UINT,
                    probe_mask_mip_count, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            probe_mask_buffers_[i].setName(buffer);

            for (uint32_t j = 0; j < probe_mask_mip_count; ++j)
            {
                gfxProgramSetParameter(
                    gfx_, self.gi1_program_, "g_ScreenProbes_ProbeMaskBuffer", probe_mask_buffers_[i], j);

                uint32_t const num_groups_x =
                    (GFX_MAX(probe_count[0] >> j, 1U) + num_threads[0] - 1) / num_threads[0];
                uint32_t const num_groups_y =
                    (GFX_MAX(probe_count[1] >> j, 1U) + num_threads[1] - 1) / num_threads[1];

                gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
            }
        }
    }

    if (probe_sh_buffers_->getCount() != 9 * max_probe_count)
    {
        for (GfxBuffer const &probe_sh_buffer : probe_sh_buffers_)
        {
            gfxDestroyBuffer(gfx_, probe_sh_buffer);
        }

        for (uint32_t i = 0; i < ARRAYSIZE(probe_sh_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_ProbeSHBuffer%u", i);

            probe_sh_buffers_[i] = gfxCreateBuffer<uint2>(gfx_, 9 * max_probe_count);
            probe_sh_buffers_[i].setName(buffer);
        }
    }

    if (probe_spawn_buffers_->getCount() != max_probe_spawn_count)
    {
        for (GfxBuffer const &probe_spawn_buffer : probe_spawn_buffers_)
        {
            gfxDestroyBuffer(gfx_, probe_spawn_buffer);
        }
        gfxDestroyBuffer(gfx_, probe_spawn_scan_buffer_);
        gfxDestroyBuffer(gfx_, probe_spawn_index_buffer_);
        gfxDestroyBuffer(gfx_, probe_spawn_probe_buffer_);
        gfxDestroyBuffer(gfx_, probe_spawn_sample_buffer_);
        gfxDestroyBuffer(gfx_, probe_spawn_radiance_buffer_);
        gfxDestroyBuffer(gfx_, probe_override_tile_buffer_);

        for (uint32_t i = 0; i < ARRAYSIZE(probe_spawn_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_ProbeSpawnBuffer%u", i);

            probe_spawn_buffers_[i] = gfxCreateBuffer<uint32_t>(gfx_, max_probe_spawn_count);
            probe_spawn_buffers_[i].setName(buffer);
        }

        probe_spawn_scan_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_probe_spawn_count);
        probe_spawn_scan_buffer_.setName("GI1_ProbeSpawnScanBuffer");

        probe_spawn_index_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_probe_spawn_count);
        probe_spawn_index_buffer_.setName("GI1_ProbeSpawnIndexBuffer");

        probe_spawn_probe_buffer_ = gfxCreateBuffer<uint2>(gfx_, max_probe_spawn_count);
        probe_spawn_probe_buffer_.setName("GI1_ProbeSpawnProbeBuffer");

        probe_spawn_sample_buffer_ = gfxCreateBuffer<uint2>(gfx_, max_ray_count);
        probe_spawn_sample_buffer_.setName("GI1_ProbeSpawnSampleBuffer");

        probe_spawn_radiance_buffer_ = gfxCreateBuffer<uint2>(gfx_, max_ray_count);
        probe_spawn_radiance_buffer_.setName("GI1_ProbeSpawnRadianceBuffer");

        probe_override_tile_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_probe_spawn_count);
        probe_override_tile_buffer_.setName("GI1_ProbeOverrideTileBuffer");
    }

    if (probe_empty_tile_buffer_.getCount() != max_probe_count)
    {
        gfxDestroyBuffer(gfx_, probe_empty_tile_buffer_);

        probe_empty_tile_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_probe_count);
        probe_empty_tile_buffer_.setName("GI1_ProbeEmptyTileBuffer");
    }

    if (!probe_empty_tile_count_buffer_.getCount())
    {
        gfxDestroyBuffer(gfx_, probe_empty_tile_count_buffer_);

        probe_empty_tile_count_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        probe_empty_tile_count_buffer_.setName("GI1_ProbeEmptyTileCountBuffer");
    }

    if (!probe_override_tile_count_buffer_.getCount())
    {
        gfxDestroyBuffer(gfx_, probe_override_tile_count_buffer_);

        probe_override_tile_count_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        probe_override_tile_count_buffer_.setName("GI1_ProbeOverrideTileCountBuffer");
    }

    if (probe_cached_tile_buffer_.getWidth() != probe_buffer_width
        || probe_cached_tile_buffer_.getHeight() != probe_buffer_height)
    {
        gfxDestroyTexture(gfx_, probe_cached_tile_buffer_);
        gfxDestroyTexture(gfx_, probe_cached_tile_index_buffer_);
        for (GfxBuffer const &probe_cached_tile_lru_buffer : probe_cached_tile_lru_buffers_)
        {
            gfxDestroyBuffer(gfx_, probe_cached_tile_lru_buffer);
        }
        gfxDestroyBuffer(gfx_, probe_cached_tile_lru_flag_buffer_);
        gfxDestroyBuffer(gfx_, probe_cached_tile_lru_count_buffer_);
        gfxDestroyBuffer(gfx_, probe_cached_tile_lru_index_buffer_);
        gfxDestroyBuffer(gfx_, probe_cached_tile_mru_buffer_);
        gfxDestroyBuffer(gfx_, probe_cached_tile_mru_count_buffer_);
        gfxDestroyBuffer(gfx_, probe_cached_tile_list_buffer_);
        gfxDestroyBuffer(gfx_, probe_cached_tile_list_count_buffer_);
        gfxDestroyBuffer(gfx_, probe_cached_tile_list_index_buffer_);
        gfxDestroyBuffer(gfx_, probe_cached_tile_list_element_buffer_);
        gfxDestroyBuffer(gfx_, probe_cached_tile_list_element_count_buffer_);

        probe_cached_tile_buffer_ = gfxCreateTexture2D(gfx_, probe_buffer_width, probe_buffer_height,
            DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr,
            D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        probe_cached_tile_buffer_.setName("GI1_ProbeCachedTileBuffer");

        probe_cached_tile_index_buffer_ = gfxCreateTexture2D(gfx_, probe_count[0], probe_count[1],
            DXGI_FORMAT_R32G32B32A32_FLOAT, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        probe_cached_tile_index_buffer_.setName("GI1_ProbeCachedTileIndexBuffer");

        for (uint32_t i = 0; i < ARRAYSIZE(probe_cached_tile_lru_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_ProbeCachedTileLRUBuffer%u", i);

            probe_cached_tile_lru_buffers_[i] = gfxCreateBuffer<uint32_t>(gfx_, max_probe_count);
            probe_cached_tile_lru_buffers_[i].setName(buffer);
        }

        probe_cached_tile_lru_flag_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_probe_count + 1);
        probe_cached_tile_lru_flag_buffer_.setName("GI1_ProbeCachedTileLRUFlagBuffer");

        probe_cached_tile_lru_count_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        probe_cached_tile_lru_count_buffer_.setName("GI1_ProbeCachedTileLRUCountBuffer");

        probe_cached_tile_lru_index_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_probe_count + 1);
        probe_cached_tile_lru_index_buffer_.setName("GI1_ProbeCachedTileLRUIndexBuffer");

        probe_cached_tile_mru_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_probe_count);
        probe_cached_tile_mru_buffer_.setName("GI1_ProbeCachedTileMRUBuffer");

        probe_cached_tile_mru_count_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        probe_cached_tile_mru_count_buffer_.setName("GI1_ProbeCachedTileMRUCountBuffer");

        probe_cached_tile_list_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_probe_count);
        probe_cached_tile_list_buffer_.setName("GI1_ProbeCachedTileListBuffer");

        probe_cached_tile_list_count_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_probe_count);
        probe_cached_tile_list_count_buffer_.setName("GI1_ProbeCachedTileListCountBuffer");

        probe_cached_tile_list_index_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_probe_count);
        probe_cached_tile_list_index_buffer_.setName("GI1_ProbeCachedTileListIndexBuffer");

        probe_cached_tile_list_element_buffer_ = gfxCreateBuffer<uint4>(gfx_, max_probe_count);
        probe_cached_tile_list_element_buffer_.setName("GI1_ProbeCachedTileListElementBuffer");

        probe_cached_tile_list_element_count_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        probe_cached_tile_list_element_count_buffer_.setName("GI1_ProbeCachedTileListElementCountBuffer");

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, self.init_cached_tile_lru_kernel_);
        uint32_t const  num_groups_x = (max_probe_count + num_threads[0] - 1) / num_threads[0];

        gfxProgramSetParameter(gfx_, self.gi1_program_, "g_ScreenProbes_ProbeCachedTileLRUBuffer",
            probe_cached_tile_lru_buffers_[probe_buffer_index_]);

        gfxCommandBindKernel(gfx_, self.init_cached_tile_lru_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, 1, 1);

        // It isn't needed to clear this target technically,
        // but it ensures it has initialized content after
        // resizing, which makes the debug view cleaner :)
        gfxCommandClearTexture(gfx_, probe_cached_tile_buffer_);
    }

    probe_count_ = probe_count;
}

GI1::HashGridCache::HashGridCache(GI1 &gi1)
    : Base(gi1)
    , radiance_cache_hash_buffer_(radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_HASHBUFFER])
    , radiance_cache_decay_tile_buffer_(radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_DECAYTILEBUFFER])
    , radiance_cache_value_buffer_(radiance_cache_hash_buffer_uint2_[HASHGRIDCACHE_VALUEBUFFER])
    , radiance_cache_value_indirect_buffer_(
          radiance_cache_hash_buffer_uint2_[HASHGRIDCACHE_VALUEINDIRECTBUFFER])
    , radiance_cache_update_tile_buffer_(radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_UPDATETILEBUFFER])
    , radiance_cache_update_tile_count_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_UPDATETILECOUNTBUFFER])
    , radiance_cache_update_cell_value_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_UPDATECELLVALUEBUFFER])
    , radiance_cache_update_cell_value_indirect_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_UPDATECELLVALUEINDIRECTBUFFER])
    , radiance_cache_visibility_buffer_(radiance_cache_hash_buffer_float4_[HASHGRIDCACHE_VISIBILITYBUFFER])
    , radiance_cache_visibility_count_buffer0_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_VISIBILITYCOUNTBUFFER0])
    , radiance_cache_visibility_count_buffer1_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_VISIBILITYCOUNTBUFFER1])
    , radiance_cache_visibility_cell_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_VISIBILITYCELLBUFFER])
    , radiance_cache_visibility_query_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_VISIBILITYQUERYBUFFER])
    , radiance_cache_visibility_ray_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_VISIBILITYRAYBUFFER])
    , radiance_cache_visibility_ray_count_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_VISIBILITYRAYCOUNTBUFFER])
    , radiance_cache_multibounce_info_buffer_(
          radiance_cache_hash_buffer_uint2_[HASHGRIDCACHE_MULTIBOUNCEINFOBUFFER])
    , radiance_cache_resolve_count_buffer_(radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_RESOLVECOUNTBUFFER])
    , radiance_cache_resolve_buffer_(radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_RESOLVEBUFFER])
    , radiance_cache_packed_tile_count_buffer0_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_PACKEDTILECOUNTBUFFER0])
    , radiance_cache_packed_tile_count_buffer1_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_PACKEDTILECOUNTBUFFER1])
    , radiance_cache_packed_tile_index_buffer0_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_PACKEDTILEINDEXBUFFER0])
    , radiance_cache_packed_tile_index_buffer1_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_PACKEDTILEINDEXBUFFER1])
    , radiance_cache_debug_cell_buffer_(radiance_cache_hash_buffer_float4_[HASHGRIDCACHE_DEBUGCELLBUFFER])
    , radiance_cache_debug_decay_cell_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_DEBUGDECAYCELLBUFFER])
    , radiance_cache_debug_stats_bucket_occupancy_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_DEBUGSTATSBUCKETOCCUPANCYBUFFER])
    , radiance_cache_debug_stats_bucket_overflow_count_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_DEBUGSTATSBUCKETOVERFLOWCOUNTBUFFER])
    , radiance_cache_debug_stats_bucket_overflow_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_DEBUGSTATSBUCKETOVERFLOWBUFFER])
    , radiance_cache_debug_stats_free_bucket_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_DEBUGSTATSFREEBUCKETBUFFER])
    , radiance_cache_debug_stats_used_bucket_buffer_(
          radiance_cache_hash_buffer_uint_[HASHGRIDCACHE_DEBUGSTATSUSEDBUCKETBUFFER])
    , radiance_cache_debug_stats_buffer_(radiance_cache_hash_buffer_float_[HASHGRIDCACHE_DEBUGSTATSBUFFER])
{}

GI1::HashGridCache::~HashGridCache()
{
    for (GfxBuffer const &buffer : radiance_cache_hash_buffer_float_)
    {
        gfxDestroyBuffer(gfx_, buffer);
    }

    for (GfxBuffer const &buffer : radiance_cache_hash_buffer_uint_)
    {
        gfxDestroyBuffer(gfx_, buffer);
    }

    for (GfxBuffer const &buffer : radiance_cache_hash_buffer_uint2_)
    {
        gfxDestroyBuffer(gfx_, buffer);
    }

    for (GfxBuffer const &buffer : radiance_cache_hash_buffer_float4_)
    {
        gfxDestroyBuffer(gfx_, buffer);
    }

    for (GfxBuffer const &buffer : radiance_cache_debug_stats_readback_buffers_)
    {
        gfxDestroyBuffer(gfx_, buffer);
    }
}

void GI1::HashGridCache::ensureMemoryIsAllocated(
    RenderOptions const &options, std::string_view const &debug_view)
{
    // Keep valid descriptors for the shared counter reset without reserving
    // a second full-size radiance cache when SHaRC owns the probe results.
    uint32_t const max_ray_count        = options.gi1_sharc ? 1u : self.screen_probes_.max_ray_count;
    uint32_t const num_buckets          = options.gi1_sharc ? 1u : 1U << options.gi1_hash_grid_cache_num_buckets;
    uint32_t const num_tiles_per_bucket = options.gi1_sharc ? 1u : 1U << options.gi1_hash_grid_cache_num_tiles_per_bucket;
    uint32_t const size_tile_mip0       = options.gi1_hash_grid_cache_tile_cell_ratio;
    uint32_t const size_tile_mip1       = size_tile_mip0 >> 1;
    uint32_t const size_tile_mip2       = size_tile_mip1 >> 1;
    uint32_t const size_tile_mip3       = size_tile_mip2 >> 1;
    GFX_ASSERT((size_tile_mip3 >> 1) == 0);
    uint32_t const num_cells_per_tile_mip0 = size_tile_mip0 * size_tile_mip0;
    uint32_t const num_cells_per_tile_mip1 = size_tile_mip1 * size_tile_mip1;
    uint32_t const num_cells_per_tile_mip2 = size_tile_mip2 * size_tile_mip2;
    uint32_t const num_cells_per_tile_mip3 = size_tile_mip3 * size_tile_mip3;
    uint32_t const num_cells_per_tile =
        num_cells_per_tile_mip0 + num_cells_per_tile_mip1 + num_cells_per_tile_mip2 + num_cells_per_tile_mip3;
    constexpr uint32_t first_cell_offset_tile_mip0 = 0;
    uint32_t const     first_cell_offset_tile_mip1 = first_cell_offset_tile_mip0 + num_cells_per_tile_mip0;
    uint32_t const     first_cell_offset_tile_mip2 = first_cell_offset_tile_mip1 + num_cells_per_tile_mip1;
    uint32_t const     first_cell_offset_tile_mip3 = first_cell_offset_tile_mip2 + num_cells_per_tile_mip2;
    GFX_ASSERT(first_cell_offset_tile_mip3 + num_cells_per_tile_mip3 == num_cells_per_tile);
    uint32_t const num_tiles                             = num_tiles_per_bucket * num_buckets;
    uint32_t const num_cells                             = num_cells_per_tile * num_tiles;
    uint32_t const debug_bucket_occupancy_histogram_size = num_tiles_per_bucket + 1;
    uint32_t const debug_bucket_overflow_histogram_size =
        options.gi1_hash_grid_cache_debug_max_bucket_overflow + 1;
    uint32_t const debug_stats_size =
        2 + debug_bucket_occupancy_histogram_size + debug_bucket_overflow_histogram_size;

    uint64_t debug_total_memory_size_in_bytes = 0;

    if (!radiance_cache_hash_buffer_ || num_tiles != num_tiles_)
    {
        gfxDestroyBuffer(gfx_, radiance_cache_hash_buffer_);
        gfxDestroyBuffer(gfx_, radiance_cache_decay_tile_buffer_);

        radiance_cache_hash_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, num_tiles);
        radiance_cache_hash_buffer_.setName("GI1_RadianceCache_HashBuffer");

        radiance_cache_decay_tile_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, num_tiles);
        radiance_cache_decay_tile_buffer_.setName("GI1_RadianceCache_DecayTileBuffer");

        gfxCommandClearBuffer(gfx_, radiance_cache_hash_buffer_); // clear the radiance cache
    }

    debug_total_memory_size_in_bytes += radiance_cache_hash_buffer_.getSize();
    debug_total_memory_size_in_bytes += radiance_cache_decay_tile_buffer_.getSize();

    if (!radiance_cache_value_buffer_ || num_cells != num_cells_)
    {
        gfxDestroyBuffer(gfx_, radiance_cache_value_buffer_);

        radiance_cache_value_buffer_ = gfxCreateBuffer<uint2>(gfx_, num_cells);
        radiance_cache_value_buffer_.setName("GI1_RadianceCache_ValueBuffer");
    }

    debug_total_memory_size_in_bytes += radiance_cache_value_buffer_.getSize();

    if (options.gi1_use_multibounce)
    {
        if (!radiance_cache_value_indirect_buffer_ || num_cells != num_cells_)
        {
            gfxDestroyBuffer(gfx_, radiance_cache_value_indirect_buffer_);

            radiance_cache_value_indirect_buffer_ = gfxCreateBuffer<uint2>(gfx_, num_cells);
            radiance_cache_value_indirect_buffer_.setName("GI1_RadianceCache_ValueIndirectBuffer");
        }

        debug_total_memory_size_in_bytes += radiance_cache_value_indirect_buffer_.getSize();
    }
    else if (radiance_cache_value_indirect_buffer_)
    {
        gfxDestroyBuffer(gfx_, radiance_cache_value_indirect_buffer_);
        radiance_cache_value_indirect_buffer_ = {};
    }

    if (!radiance_cache_update_tile_count_buffer_)
    {
        radiance_cache_update_tile_count_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        radiance_cache_update_tile_count_buffer_.setName("GI1_RadianceCache_UpdateTileCountBuffer");
    }

    debug_total_memory_size_in_bytes += radiance_cache_update_tile_count_buffer_.getSize();

    if (!radiance_cache_update_cell_value_buffer_ || num_cells != num_cells_)
    {
        gfxDestroyBuffer(gfx_, radiance_cache_update_cell_value_buffer_);

        radiance_cache_update_cell_value_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, num_cells << 2);
        radiance_cache_update_cell_value_buffer_.setName("GI1_RadianceCache_UpdateCellValueBuffer");

        gfxCommandClearBuffer(gfx_, radiance_cache_update_cell_value_buffer_);
    }

    debug_total_memory_size_in_bytes += radiance_cache_update_cell_value_buffer_.getSize();

    if (options.gi1_use_multibounce)
    {
        if (!radiance_cache_update_cell_value_indirect_buffer_ || num_cells != num_cells_)
        {
            gfxDestroyBuffer(gfx_, radiance_cache_update_cell_value_indirect_buffer_);
            radiance_cache_update_cell_value_indirect_buffer_ =
                gfxCreateBuffer<uint32_t>(gfx_, num_cells << 2);
            radiance_cache_update_cell_value_indirect_buffer_.setName(
                "GI1_RadianceCache_UpdateCellValueIndirectBuffer");

            gfxCommandClearBuffer(gfx_, radiance_cache_update_cell_value_indirect_buffer_);
        }
        debug_total_memory_size_in_bytes += radiance_cache_update_cell_value_indirect_buffer_.getSize();
    }
    else if (radiance_cache_update_cell_value_indirect_buffer_)
    {
        gfxDestroyBuffer(gfx_, radiance_cache_update_cell_value_indirect_buffer_);
        radiance_cache_update_cell_value_indirect_buffer_ = {};
    }

    if (!radiance_cache_visibility_count_buffer0_)
    {
        radiance_cache_visibility_count_buffer0_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        radiance_cache_visibility_count_buffer0_.setName("GI1_RadianceCache_VisibilityCountBuffer0");

        radiance_cache_visibility_ray_count_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        radiance_cache_visibility_ray_count_buffer_.setName("GI1_RadianceCache_VisibilityRayCountBuffer");

        radiance_cache_packed_tile_count_buffer0_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        radiance_cache_packed_tile_count_buffer0_.setName("GI1_RadianceCache_PackedTileCountBuffer0");

        radiance_cache_packed_tile_count_buffer1_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        radiance_cache_packed_tile_count_buffer1_.setName("GI1_RadianceCache_PackedTileCountBuffer1");
    }

    if (options.gi1_use_multibounce)
    {
        if (!radiance_cache_visibility_count_buffer1_)
        {
            radiance_cache_visibility_count_buffer1_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
            radiance_cache_visibility_count_buffer1_.setName("GI1_RadianceCache_VisibilityCountBuffer1");
        }
        debug_total_memory_size_in_bytes += radiance_cache_visibility_count_buffer1_.getSize();
    }
    else if (radiance_cache_visibility_count_buffer1_)
    {
        gfxDestroyBuffer(gfx_, radiance_cache_visibility_count_buffer1_);
        radiance_cache_visibility_count_buffer1_ = {};
    }

    debug_total_memory_size_in_bytes += radiance_cache_visibility_count_buffer0_.getSize();
    debug_total_memory_size_in_bytes += radiance_cache_visibility_ray_count_buffer_.getSize();
    debug_total_memory_size_in_bytes += radiance_cache_packed_tile_count_buffer0_.getSize();
    debug_total_memory_size_in_bytes += radiance_cache_packed_tile_count_buffer1_.getSize();

    if (!radiance_cache_packed_tile_index_buffer0_ || num_tiles != num_tiles_)
    {
        gfxDestroyBuffer(gfx_, radiance_cache_packed_tile_index_buffer0_);
        gfxDestroyBuffer(gfx_, radiance_cache_packed_tile_index_buffer1_);

        radiance_cache_packed_tile_index_buffer0_ = gfxCreateBuffer<uint32_t>(gfx_, num_tiles);
        radiance_cache_packed_tile_index_buffer0_.setName("GI1_RadianceCache_PackedTileIndexBuffer0");

        radiance_cache_packed_tile_index_buffer1_ = gfxCreateBuffer<uint32_t>(gfx_, num_tiles);
        radiance_cache_packed_tile_index_buffer1_.setName("GI1_RadianceCache_PackedTileIndexBuffer1");

        gfxCommandClearBuffer(gfx_, radiance_cache_packed_tile_index_buffer0_);
        gfxCommandClearBuffer(gfx_, radiance_cache_packed_tile_index_buffer1_);
    }

    debug_total_memory_size_in_bytes += radiance_cache_packed_tile_index_buffer0_.getSize();
    debug_total_memory_size_in_bytes += radiance_cache_packed_tile_index_buffer1_.getSize();

    // The 'packedCell' buffer is not necessary for drawing, but rather used
    // when debugging our hash cells.
    // So, we only allocate the memory when debugging the hash grid radiance
    // cache, and release it when not.
    if (debug_view.starts_with("HashGridCache_"))
    {
        if (!radiance_cache_debug_cell_buffer_ || num_cells != num_cells_)
        {
            gfxDestroyBuffer(gfx_, radiance_cache_debug_cell_buffer_);
            gfxDestroyBuffer(gfx_, radiance_cache_debug_decay_cell_buffer_);

            radiance_cache_debug_cell_buffer_ = gfxCreateBuffer<float4>(gfx_, num_cells);
            radiance_cache_debug_cell_buffer_.setName("GI1_RadianceCache_DebugCellBuffer");

            radiance_cache_debug_decay_cell_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, num_cells);
            radiance_cache_debug_decay_cell_buffer_.setName("GI1_RadianceCache_DecayCellBuffer");

            gfxCommandClearBuffer(gfx_, radiance_cache_debug_decay_cell_buffer_, 0xFFFFFFFFU);
        }
    }
    else
    {
        gfxDestroyBuffer(gfx_, radiance_cache_debug_cell_buffer_);
        gfxDestroyBuffer(gfx_, radiance_cache_debug_decay_cell_buffer_);

        radiance_cache_debug_cell_buffer_       = {};
        radiance_cache_debug_decay_cell_buffer_ = {};
    }

    debug_total_memory_size_in_bytes += radiance_cache_debug_cell_buffer_.getSize();
    debug_total_memory_size_in_bytes += radiance_cache_debug_decay_cell_buffer_.getSize();

    uint32_t const max_combined_ray_count = options.gi1_use_multibounce ? 2 * max_ray_count : max_ray_count;
    if (!radiance_cache_update_tile_buffer_ || max_combined_ray_count != max_combined_ray_count_
        || num_cells != num_cells_)
    {
        gfxDestroyBuffer(gfx_, radiance_cache_update_tile_buffer_);
        gfxDestroyBuffer(gfx_, radiance_cache_visibility_buffer_);
        gfxDestroyBuffer(gfx_, radiance_cache_visibility_cell_buffer_);
        gfxDestroyBuffer(gfx_, radiance_cache_visibility_query_buffer_);
        gfxDestroyBuffer(gfx_, radiance_cache_visibility_ray_buffer_);

        radiance_cache_update_tile_buffer_ =
            gfxCreateBuffer<uint32_t>(gfx_, GFX_MIN(max_combined_ray_count, num_cells));
        radiance_cache_update_tile_buffer_.setName("GI1_RadianceCache_UpdateTileBuffer");

        radiance_cache_visibility_buffer_ =
            gfxCreateBuffer<float4>(gfx_, max_combined_ray_count); // BE CAREFUL: only bounce 0 and 1
        radiance_cache_visibility_buffer_.setName("GI1_RadianceCache_VisibilityBuffer");

        radiance_cache_visibility_cell_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_combined_ray_count);
        radiance_cache_visibility_cell_buffer_.setName("GI1_RadianceCache_VisibilityCellBuffer");

        radiance_cache_visibility_query_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_combined_ray_count);
        radiance_cache_visibility_query_buffer_.setName("GI1_RadianceCache_VisibilityQueryBuffer");

        radiance_cache_visibility_ray_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_combined_ray_count);
        radiance_cache_visibility_ray_buffer_.setName("GI1_RadianceCache_VisibilityRayBuffer");
    }

    debug_total_memory_size_in_bytes += radiance_cache_update_tile_buffer_.getSize();
    debug_total_memory_size_in_bytes += radiance_cache_visibility_buffer_.getSize();
    debug_total_memory_size_in_bytes += radiance_cache_visibility_cell_buffer_.getSize();
    debug_total_memory_size_in_bytes += radiance_cache_visibility_query_buffer_.getSize();
    debug_total_memory_size_in_bytes += radiance_cache_visibility_ray_buffer_.getSize();

    if (options.gi1_use_multibounce)
    {
        if (!radiance_cache_resolve_count_buffer_)
        {
            radiance_cache_resolve_count_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
            radiance_cache_resolve_count_buffer_.setName("GI1_RadianceCache_ResolveCountBuffer");
        }
        if (!radiance_cache_resolve_buffer_ || max_ray_count != max_ray_count_)
        {
            gfxDestroyBuffer(gfx_, radiance_cache_resolve_buffer_);
            radiance_cache_resolve_buffer_ = gfxCreateBuffer<uint32_t>(
                gfx_, max_ray_count); // BE CAREFUL: we only resolve first bounce cells
            radiance_cache_resolve_buffer_.setName("GI1_RadianceCache_ResolveBuffer");
            gfxDestroyBuffer(gfx_, radiance_cache_multibounce_info_buffer_);
            radiance_cache_multibounce_info_buffer_ = gfxCreateBuffer<uint2>(gfx_, max_ray_count);
            radiance_cache_multibounce_info_buffer_.setName("GI1_RadianceCache_MultibounceInfoBuffer");
            gfxCommandClearBuffer(gfx_, radiance_cache_multibounce_info_buffer_);
        }

        debug_total_memory_size_in_bytes += radiance_cache_resolve_count_buffer_.getSize();
        debug_total_memory_size_in_bytes += radiance_cache_resolve_buffer_.getSize();
        debug_total_memory_size_in_bytes += radiance_cache_multibounce_info_buffer_.getSize();
    }
    else if (radiance_cache_resolve_count_buffer_)
    {
        gfxDestroyBuffer(gfx_, radiance_cache_resolve_count_buffer_);
        gfxDestroyBuffer(gfx_, radiance_cache_resolve_buffer_);
        gfxDestroyBuffer(gfx_, radiance_cache_multibounce_info_buffer_);
        radiance_cache_resolve_count_buffer_    = {};
        radiance_cache_resolve_buffer_          = {};
        radiance_cache_multibounce_info_buffer_ = {};
    }

    if (options.gi1_hash_grid_cache_debug_stats)
    {
        if (!radiance_cache_debug_stats_free_bucket_buffer_)
        {
            radiance_cache_debug_stats_free_bucket_buffer_ = gfxCreateBuffer<uint>(gfx_, 1);
            radiance_cache_debug_stats_free_bucket_buffer_.setName("GI1_RadianceCache_FreeBucketBuffer");

            radiance_cache_debug_stats_used_bucket_buffer_ = gfxCreateBuffer<uint>(gfx_, 1);
            radiance_cache_debug_stats_used_bucket_buffer_.setName("GI1_RadianceCache_UsedBucketBuffer");
        }

        debug_total_memory_size_in_bytes += radiance_cache_debug_stats_free_bucket_buffer_.getSize();
        debug_total_memory_size_in_bytes += radiance_cache_debug_stats_used_bucket_buffer_.getSize();

        if (!radiance_cache_debug_stats_bucket_overflow_count_buffer_ || num_buckets != num_buckets_)
        {
            gfxDestroyBuffer(gfx_, radiance_cache_debug_stats_bucket_overflow_count_buffer_);

            radiance_cache_debug_stats_bucket_overflow_count_buffer_ =
                gfxCreateBuffer<uint>(gfx_, num_buckets);
            radiance_cache_debug_stats_bucket_overflow_count_buffer_.setName(
                "GI1_RadianceCache_BucketOverflowBuffer");
        }

        debug_total_memory_size_in_bytes +=
            radiance_cache_debug_stats_bucket_overflow_count_buffer_.getSize();

        if (!radiance_cache_debug_stats_bucket_occupancy_buffer_
            || debug_bucket_occupancy_histogram_size != debug_bucket_occupancy_histogram_size_)
        {
            static_assert(kGfxConstant_BackBufferCount == 3);
            gfxDestroyBuffer(gfx_, radiance_cache_debug_stats_bucket_occupancy_buffer_);

            radiance_cache_debug_stats_bucket_occupancy_buffer_ =
                gfxCreateBuffer<uint>(gfx_, debug_bucket_occupancy_histogram_size + 1);
            radiance_cache_debug_stats_bucket_occupancy_buffer_.setName(
                "GI1_RadianceCache_BucketOccupancyBuffer");
        }

        debug_total_memory_size_in_bytes += radiance_cache_debug_stats_bucket_occupancy_buffer_.getSize();

        if (!radiance_cache_debug_stats_bucket_overflow_buffer_
            || debug_bucket_overflow_histogram_size != debug_bucket_overflow_histogram_size_)
        {
            gfxDestroyBuffer(gfx_, radiance_cache_debug_stats_bucket_overflow_buffer_);

            radiance_cache_debug_stats_bucket_overflow_buffer_ =
                gfxCreateBuffer<uint>(gfx_, debug_bucket_overflow_histogram_size);
            radiance_cache_debug_stats_bucket_overflow_buffer_.setName(
                "GI1_RadianceCache_BucketOverflowBuffer");
        }

        debug_total_memory_size_in_bytes += radiance_cache_debug_stats_bucket_overflow_buffer_.getSize();

        if (!radiance_cache_debug_stats_buffer_ || debug_stats_size != debug_stats_size_)
        {
            gfxDestroyBuffer(gfx_, radiance_cache_debug_stats_buffer_);
            for (GfxBuffer const &buffer : radiance_cache_debug_stats_readback_buffers_)
            {
                gfxDestroyBuffer(gfx_, buffer);
            }

            radiance_cache_debug_stats_buffer_ = gfxCreateBuffer<float>(gfx_, debug_stats_size);
            radiance_cache_debug_stats_buffer_.setName("GI1_RadianceCache_StatsBuffer");

            for (uint32_t i = 0; i < ARRAYSIZE(radiance_cache_debug_stats_readback_buffers_); ++i)
            {
                char buffer[64];
                GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_RadianceCache_StatsReadbackBuffer%u", i);

                radiance_cache_debug_stats_readback_buffers_[i] =
                    gfxCreateBuffer<float>(gfx_, debug_stats_size, nullptr, kGfxCpuAccess_Read);
                radiance_cache_debug_stats_readback_buffers_[i].setName(buffer);

                radiance_cache_debug_stats_readback_is_pending_[i] =
                    false; // Don't read-back unfilled buffers
            }
        }

        debug_total_memory_size_in_bytes += radiance_cache_debug_stats_buffer_.getSize();
        for (GfxBuffer const &buffer : radiance_cache_debug_stats_readback_buffers_)
        {
            debug_total_memory_size_in_bytes += buffer.getSize();
        }
    }
    else if (radiance_cache_debug_stats_bucket_occupancy_buffer_)
    {
        gfxDestroyBuffer(gfx_, radiance_cache_debug_stats_bucket_occupancy_buffer_);
        radiance_cache_debug_stats_bucket_occupancy_buffer_ = {};
        gfxDestroyBuffer(gfx_, radiance_cache_debug_stats_bucket_overflow_buffer_);
        radiance_cache_debug_stats_bucket_overflow_buffer_ = {};
        gfxDestroyBuffer(gfx_, radiance_cache_debug_stats_bucket_overflow_count_buffer_);
        radiance_cache_debug_stats_bucket_overflow_count_buffer_ = {};
        gfxDestroyBuffer(gfx_, radiance_cache_debug_stats_bucket_overflow_buffer_);
        radiance_cache_debug_stats_bucket_overflow_buffer_ = {};
        gfxDestroyBuffer(gfx_, radiance_cache_debug_stats_free_bucket_buffer_);
        radiance_cache_debug_stats_free_bucket_buffer_ = {};
        gfxDestroyBuffer(gfx_, radiance_cache_debug_stats_used_bucket_buffer_);
        radiance_cache_debug_stats_used_bucket_buffer_ = {};
        gfxDestroyBuffer(gfx_, radiance_cache_debug_stats_buffer_);
        radiance_cache_debug_stats_buffer_ = {};
        for (GfxBuffer &buffer : radiance_cache_debug_stats_readback_buffers_)
        {
            gfxDestroyBuffer(gfx_, buffer);
            buffer = {};
        }
        debug_bucket_occupancy_histogram_.clear();
        debug_bucket_overflow_histogram_.clear();
    }

    max_ray_count_                         = max_ray_count;
    max_combined_ray_count_                = max_combined_ray_count;
    num_buckets_                           = num_buckets;
    num_tiles_                             = num_tiles;
    num_cells_                             = num_cells;
    num_tiles_per_bucket_                  = num_tiles_per_bucket;
    size_tile_mip0_                        = size_tile_mip0;
    size_tile_mip1_                        = size_tile_mip1;
    size_tile_mip2_                        = size_tile_mip2;
    size_tile_mip3_                        = size_tile_mip3;
    num_cells_per_tile_mip0_               = num_cells_per_tile_mip0;
    num_cells_per_tile_mip1_               = num_cells_per_tile_mip1;
    num_cells_per_tile_mip2_               = num_cells_per_tile_mip2;
    num_cells_per_tile_mip3_               = num_cells_per_tile_mip3;
    num_cells_per_tile_                    = num_cells_per_tile; // all mips
    first_cell_offset_tile_mip0_           = first_cell_offset_tile_mip0;
    first_cell_offset_tile_mip1_           = first_cell_offset_tile_mip1;
    first_cell_offset_tile_mip2_           = first_cell_offset_tile_mip2;
    first_cell_offset_tile_mip3_           = first_cell_offset_tile_mip3;
    debug_bucket_occupancy_histogram_size_ = debug_bucket_occupancy_histogram_size;
    debug_bucket_overflow_histogram_size_  = debug_bucket_overflow_histogram_size;
    debug_stats_size_                      = debug_stats_size;
    debug_total_memory_size_in_bytes_      = debug_total_memory_size_in_bytes;
}

GI1::WorldSpaceReSTIR::WorldSpaceReSTIR(GI1 &gi1)
    : Base(gi1)
{}

GI1::WorldSpaceReSTIR::~WorldSpaceReSTIR()
{
    for (GfxBuffer const &reservoir_hash_buffer : reservoir_hash_buffers_)
    {
        gfxDestroyBuffer(gfx_, reservoir_hash_buffer);
    }
    for (GfxBuffer const &reservoir_hash_count_buffer : reservoir_hash_count_buffers_)
    {
        gfxDestroyBuffer(gfx_, reservoir_hash_count_buffer);
    }
    for (GfxBuffer const &reservoir_hash_index_buffer : reservoir_hash_index_buffers_)
    {
        gfxDestroyBuffer(gfx_, reservoir_hash_index_buffer);
    }
    for (GfxBuffer const &reservoir_hash_value_buffer : reservoir_hash_value_buffers_)
    {
        gfxDestroyBuffer(gfx_, reservoir_hash_value_buffer);
    }
    gfxDestroyBuffer(gfx_, reservoir_hash_list_buffer_);
    gfxDestroyBuffer(gfx_, reservoir_hash_list_count_buffer_);

    gfxDestroyBuffer(gfx_, reservoir_indirect_sample_buffer_);
    for (GfxBuffer const &reservoir_indirect_sample_normal_buffer : reservoir_indirect_sample_normal_buffers_)
    {
        gfxDestroyBuffer(gfx_, reservoir_indirect_sample_normal_buffer);
    }
    gfxDestroyBuffer(gfx_, reservoir_indirect_sample_material_buffer_);
    for (GfxBuffer const &reservoir_indirect_sample_reservoir_buffer :
        reservoir_indirect_sample_reservoir_buffers_)
    {
        gfxDestroyBuffer(gfx_, reservoir_indirect_sample_reservoir_buffer);
    }
}

void GI1::WorldSpaceReSTIR::ensureMemoryIsAllocated()
{
    uint32_t const max_ray_count = self.screen_probes_.max_ray_count;

    if (reservoir_hash_buffers_->getCount() != kConstant_NumEntries)
    {
        for (GfxBuffer const &reservoir_hash_buffer : reservoir_hash_buffers_)
        {
            gfxDestroyBuffer(gfx_, reservoir_hash_buffer);
        }
        for (GfxBuffer const &reservoir_hash_count_buffer : reservoir_hash_count_buffers_)
        {
            gfxDestroyBuffer(gfx_, reservoir_hash_count_buffer);
        }
        for (GfxBuffer const &reservoir_hash_index_buffer : reservoir_hash_index_buffers_)
        {
            gfxDestroyBuffer(gfx_, reservoir_hash_index_buffer);
        }
        for (GfxBuffer const &reservoir_hash_value_buffer : reservoir_hash_value_buffers_)
        {
            gfxDestroyBuffer(gfx_, reservoir_hash_value_buffer);
        }

        for (uint32_t i = 0; i < ARRAYSIZE(reservoir_hash_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_Reservoir_HashBuffer%u", i);

            reservoir_hash_buffers_[i] = gfxCreateBuffer<uint32_t>(gfx_, kConstant_NumEntries);
            reservoir_hash_buffers_[i].setName(buffer);
        }

        for (uint32_t i = 0; i < ARRAYSIZE(reservoir_hash_count_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_Reservoir_HashCountBuffer%u", i);

            reservoir_hash_count_buffers_[i] = gfxCreateBuffer<uint32_t>(gfx_, kConstant_NumEntries);
            reservoir_hash_count_buffers_[i].setName(buffer);
        }

        for (uint32_t i = 0; i < ARRAYSIZE(reservoir_hash_index_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_Reservoir_HashIndexBuffer%u", i);

            reservoir_hash_index_buffers_[i] = gfxCreateBuffer<uint32_t>(gfx_, kConstant_NumEntries);
            reservoir_hash_index_buffers_[i].setName(buffer);
        }

        for (uint32_t i = 0; i < ARRAYSIZE(reservoir_hash_value_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_Reservoir_HashValueBuffer%u", i);

            reservoir_hash_value_buffers_[i] = gfxCreateBuffer<uint32_t>(gfx_, kConstant_NumEntries);
            reservoir_hash_value_buffers_[i].setName(buffer);
        }
    }

    if (reservoir_hash_list_buffer_.getCount() < max_ray_count)
    {
        gfxDestroyBuffer(gfx_, reservoir_hash_list_buffer_);
        gfxDestroyBuffer(gfx_, reservoir_hash_list_count_buffer_);

        reservoir_hash_list_buffer_ = gfxCreateBuffer<uint4>(gfx_, max_ray_count);
        reservoir_hash_list_buffer_.setName("GI1_Reservoir_HashListBuffer");

        reservoir_hash_list_count_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        reservoir_hash_list_count_buffer_.setName("GI1_Reservoir_HashListCountBuffer");
    }

    if (uint32_t const max_combined_ray_count = self.hash_grid_cache_.max_combined_ray_count_;
        reservoir_indirect_sample_buffer_.getCount() < max_combined_ray_count)
    {
        gfxDestroyBuffer(gfx_, reservoir_indirect_sample_buffer_);
        for (GfxBuffer const &reservoir_indirect_sample_normal_buffer :
            reservoir_indirect_sample_normal_buffers_)
        {
            gfxDestroyBuffer(gfx_, reservoir_indirect_sample_normal_buffer);
        }
        gfxDestroyBuffer(gfx_, reservoir_indirect_sample_material_buffer_);
        for (GfxBuffer const &reservoir_indirect_sample_reservoir_buffer :
            reservoir_indirect_sample_reservoir_buffers_)
        {
            gfxDestroyBuffer(gfx_, reservoir_indirect_sample_reservoir_buffer);
        }

        reservoir_indirect_sample_buffer_ = gfxCreateBuffer<float4>(gfx_, max_combined_ray_count);
        reservoir_indirect_sample_buffer_.setName("GI1_Reservoir_IndirectSampleBuffer");

        for (uint32_t i = 0; i < ARRAYSIZE(reservoir_indirect_sample_normal_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_Reservoir_IndirectSampleNormalBuffer%u", i);

            reservoir_indirect_sample_normal_buffers_[i] =
                gfxCreateBuffer<uint32_t>(gfx_, max_combined_ray_count);
            reservoir_indirect_sample_normal_buffers_[i].setName(buffer);
        }

        reservoir_indirect_sample_material_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, max_combined_ray_count);
        reservoir_indirect_sample_material_buffer_.setName("GI1_Reservoir_IndirectSamplerMaterialBuffer");

        for (uint32_t i = 0; i < ARRAYSIZE(reservoir_indirect_sample_reservoir_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_Reservoir_IndirectSampleReservoirBuffer%u", i);

            reservoir_indirect_sample_reservoir_buffers_[i] =
                gfxCreateBuffer<uint4>(gfx_, max_combined_ray_count);
            reservoir_indirect_sample_reservoir_buffers_[i].setName(buffer);
        }
    }
}

GI1::GlossyReflections::GlossyReflections(GI1 &gi1)
    : Base(gi1)
    , fireflies_buffer_(texture_float_[GLOSSY_REFLECTION_FIREFLIES_BUFFER])
    , specular_buffer_(texture_float4_[GLOSSY_REFLECTION_SPECULAR_BUFFER])
    , direction_buffer_(texture_float4_[GLOSSY_REFLECTION_DIRECTION_BUFFER])
    , reflections_buffer_(texture_float4_[GLOSSY_REFLECTION_REFLECTION_BUFFER])
    , standard_dev_buffer_(texture_float4_[GLOSSY_REFLECTION_STANDARD_DEV_BUFFER])
    , reflections_buffer0_(texture_float4_[GLOSSY_REFLECTION_REFLECTIONS_BUFFER_0])
    , average_squared_buffer0_(texture_float4_[GLOSSY_REFLECTION_AVERAGE_SQUARED_BUFFER_0])
    , reflections_buffer1_(texture_float4_[GLOSSY_REFLECTION_REFLECTIONS_BUFFER_1])
    , average_squared_buffer1_(texture_float4_[GLOSSY_REFLECTION_AVERAGE_SQUARED_BUFFER_1])
{}

GI1::GlossyReflections::~GlossyReflections()
{
    for (auto const &texture : texture_float_)
    {
        gfxDestroyTexture(gfx_, texture);
    }
    for (auto const &texture : texture_float4_)
    {
        gfxDestroyTexture(gfx_, texture);
    }
    gfxDestroyBuffer(gfx_, rt_sample_buffer_);
    gfxDestroyBuffer(gfx_, rt_sample_count_buffer_);
}

void GI1::GlossyReflections::ensureMemoryIsAllocated(CapsaicinInternal const &capsaicin)
{
    RenderOptions const options                = convertOptions(capsaicin.getOptions());
    auto const          full_buffer_dimensions = capsaicin.getRenderDimensions();

    uint32_t const half_buffer_width  = options.gi1_glossy_reflections_halfres
                                          ? (full_buffer_dimensions.x + 1) / 2
                                          : full_buffer_dimensions.x;
    uint32_t const half_buffer_height = options.gi1_glossy_reflections_halfres
                                          ? (full_buffer_dimensions.y + 1) / 2
                                          : full_buffer_dimensions.y;

    // Half or full resolution
    if (!specular_buffer_ || specular_buffer_.getWidth() != half_buffer_width
        || specular_buffer_.getHeight() != half_buffer_height)
    {
        gfxDestroyTexture(gfx_, specular_buffer_);

        specular_buffer_ = gfxCreateTexture2D(gfx_, half_buffer_width, half_buffer_height,
            DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr,
            D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        specular_buffer_.setName("SpecularBuffer");
        gfxCommandClearTexture(gfx_, specular_buffer_);
    }

    if (!direction_buffer_ || direction_buffer_.getWidth() != half_buffer_width
        || direction_buffer_.getHeight() != half_buffer_height)
    {
        gfxDestroyTexture(gfx_, direction_buffer_);

        direction_buffer_ = gfxCreateTexture2D(gfx_, half_buffer_width, half_buffer_height,
            DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        direction_buffer_.setName("DirectionBuffer");
    }

    if (!rt_sample_buffer_ || rt_sample_buffer_.getCount() != half_buffer_width * half_buffer_height)
    {
        gfxDestroyBuffer(gfx_, rt_sample_buffer_);

        rt_sample_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, half_buffer_width * half_buffer_height);
        rt_sample_buffer_.setName("RtSampleBuffer");
    }

    if (!rt_sample_count_buffer_)
    {
        rt_sample_count_buffer_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
        rt_sample_count_buffer_.setName("RtSampleCountBuffer");
    }

    if (!fireflies_buffer_ || fireflies_buffer_.getWidth() != half_buffer_width
        || fireflies_buffer_.getHeight() != half_buffer_height)
    {
        gfxDestroyTexture(gfx_, fireflies_buffer_);

        fireflies_buffer_ = gfxCreateTexture2D(gfx_, half_buffer_width, half_buffer_height,
            DXGI_FORMAT_R8_SNORM, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        fireflies_buffer_.setName("FirefliesBuffer");
    }

    // Full resolution
    if (!reflections_buffer_ || reflections_buffer_.getWidth() != full_buffer_dimensions.x
        || reflections_buffer_.getHeight() != full_buffer_dimensions.y)
    {
        gfxDestroyTexture(gfx_, reflections_buffer_);

        reflections_buffer_ = gfxCreateTexture2D(gfx_, full_buffer_dimensions.x, full_buffer_dimensions.y,
            DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        reflections_buffer_.setName("ReflectionsBuffer");
    }

    if (!standard_dev_buffer_ || standard_dev_buffer_.getWidth() != full_buffer_dimensions.x
        || standard_dev_buffer_.getHeight() != full_buffer_dimensions.y)
    {
        gfxDestroyTexture(gfx_, standard_dev_buffer_);

        standard_dev_buffer_ = gfxCreateTexture2D(gfx_, full_buffer_dimensions.x, full_buffer_dimensions.y,
            DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        standard_dev_buffer_.setName("StandardDevBuffer");
    }

    // Half or full resolution on width, half or full resolution on height
    uint32_t temp_buffer_width  = 0;
    uint32_t temp_buffer_height = 0;
    uint32_t temp_buffer_count  = 0;
    switch (options.gi1_glossy_reflections_denoiser_mode)
    {
    case 0: // Split Ratio Estimator
    {
        temp_buffer_width  = full_buffer_dimensions.x;
        temp_buffer_height = half_buffer_height;
        temp_buffer_count  = 1;
        break;
    }
    case 1: // Atrous Ratio Estimator
    {
        temp_buffer_width  = half_buffer_width;
        temp_buffer_height = half_buffer_height;
        temp_buffer_count  = 2;
        break;
    }
    case 2: // Pass-through
        break;
    default:
        GFX_ASSERTMSG(false, "Unexpected denoiser mode %d...", options.gi1_glossy_reflections_denoiser_mode);
    }

    // BE CAREFUL: we need to call gfxDestroyTexture if temp_buffer_count == 0
    GfxTexture *temp_reflections_buffers[] = {&reflections_buffer0_, &reflections_buffer1_};
    for (uint32_t buffer_index = 0; buffer_index < 2; ++buffer_index)
    {
        if (auto &temp_reflections_buffer = *temp_reflections_buffers[buffer_index];
            !temp_reflections_buffer || temp_reflections_buffer.getWidth() != temp_buffer_width
            || temp_reflections_buffer.getHeight() != temp_buffer_height)
        {
            gfxDestroyTexture(gfx_, temp_reflections_buffer);
            temp_reflections_buffer = {};

            if (temp_buffer_width > 0 && buffer_index < temp_buffer_count)
            {
                char buffer[64];
                GFX_SNPRINTF(buffer, sizeof(buffer), "ReflectionsBuffer%u", buffer_index);

                temp_reflections_buffer = gfxCreateTexture2D(gfx_, temp_buffer_width, temp_buffer_height,
                    DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                temp_reflections_buffer.setName(buffer);
            }
        }
    }

    GfxTexture *temp_average_squared_buffers[] = {&average_squared_buffer0_, &average_squared_buffer1_};
    for (uint32_t buffer_index = 0;
        buffer_index < static_cast<uint32_t>(std::size(temp_average_squared_buffers)); ++buffer_index)
    {
        if (auto &temp_average_squared_buffer = *temp_average_squared_buffers[buffer_index];
            !temp_average_squared_buffer || temp_average_squared_buffer.getWidth() != temp_buffer_width
            || temp_average_squared_buffer.getHeight() != temp_buffer_height)
        {
            gfxDestroyTexture(gfx_, temp_average_squared_buffer);
            temp_average_squared_buffer = {};

            if (temp_buffer_width > 0 && buffer_index < temp_buffer_count)
            {
                char buffer[64];
                GFX_SNPRINTF(buffer, sizeof(buffer), "AverageSquaredBuffer%u", buffer_index);

                temp_average_squared_buffer = gfxCreateTexture2D(gfx_, temp_buffer_width, temp_buffer_height,
                    DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                temp_average_squared_buffer.setName(buffer);
            }
        }
    }
}

GI1::GIDenoiser::GIDenoiser(GI1 &gi1)
    : Base(gi1)
{}

GI1::GIDenoiser::~GIDenoiser()
{
    gfxDestroyTexture(gfx_, blur_mask_);
    for (GfxTexture const &color_buffer : color_buffers_)
    {
        gfxDestroyTexture(gfx_, color_buffer);
    }
    for (GfxTexture const &color_delta_buffer : color_delta_buffers_)
    {
        gfxDestroyTexture(gfx_, color_delta_buffer);
    }
}

void GI1::GIDenoiser::ensureMemoryIsAllocated(CapsaicinInternal const &capsaicin)
{
    if (auto const buffer_dimensions = capsaicin.getRenderDimensions();
        !blur_mask_ || blur_mask_.getWidth() != buffer_dimensions.x
        || blur_mask_.getHeight() != buffer_dimensions.y)
    {
        gfxDestroyTexture(gfx_, blur_mask_);
        blur_mask_ = gfxCreateTexture2D(gfx_, buffer_dimensions.x, buffer_dimensions.y, DXGI_FORMAT_R8_SNORM,
            1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        blur_mask_.setName("GI1_GIDenoiser_BlurMask");

        for (uint32_t i = 0; i < ARRAYSIZE(color_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_GIDenoiser_ColorBuffer%u", i);

            gfxDestroyTexture(gfx_, color_buffers_[i]);

            color_buffers_[i] = gfxCreateTexture2D(gfx_, buffer_dimensions.x, buffer_dimensions.y,
                DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            color_buffers_[i].setName(buffer);
        }

        for (uint32_t i = 0; i < ARRAYSIZE(color_delta_buffers_); ++i)
        {
            char buffer[64];
            GFX_SNPRINTF(buffer, sizeof(buffer), "GI1_GIDenoiser_ColorDeltaBuffer%u", i);

            gfxDestroyTexture(gfx_, color_delta_buffers_[i]);

            color_delta_buffers_[i] = gfxCreateTexture2D(gfx_, buffer_dimensions.x, buffer_dimensions.y,
                DXGI_FORMAT_R16_FLOAT, 1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            color_delta_buffers_[i].setName(buffer);
        }
    }
}

GI1::GI1()
    : RenderTechnique("GI-1.2")
    , screen_probes_(*this)
    , hash_grid_cache_(*this)
    , world_space_restir_(*this)
    , glossy_reflections_(*this)
    , gi_denoiser_(*this)
{}

GI1::~GI1()
{
    terminate();
}

RenderOptionList GI1::getRenderOptions() noexcept
{
    RenderOptionList newOptions;
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_use_dxr10, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_screen_cascades, options_));
#ifdef GI1_BRIXELIZER_SDK
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_brixelizer, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_brix_mode, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_brix_accel, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_brix_bias, options_));
#endif
#ifdef GI1_SW
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_software_trace, options_));
#ifdef GI1_HAS_TINYBVH
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_tinybvh, options_));
#endif
#endif
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hh1_rays_per_8, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hh1_spacing_cm, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hh1_stride, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hh1_reflections, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_sdfgi_occlusion, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_godot45, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_g45_cascades, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_g45_cell, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_g45_rays, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_g45_converge, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_g45_occlusion, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_g45_bounce, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_g45_light_frames, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_g45_sun, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_g45_debug, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_g45_drift, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_sdfgi_legacy, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_sdfgi, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_sdf_trace, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hddagi, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hdda_cell, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hdda_debug, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_hh1, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_rc, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_sparse_rc, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_sharc, options_));
#ifdef GI1_NRD_SDK
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_nrd, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_nrd_performance, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_nrd_adaptive, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_nrd_half, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_nrd_split, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_sharc_hits, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_cortao_bent, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_cortao_probe_ao, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_sun, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_probe_rays, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_probe_cascades, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_probe_cell, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_probe_bias, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_probe_history, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_sharc_scale, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_nrd_cache, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_screen_probes, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_ours, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_quality, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_cortao, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_cortao_radius, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_cortao_samples, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_reflection_reblur, options_));
#endif
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_sharc_rate, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_gather, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_stride, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_spacing, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_stabilize, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_cm1, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_cm1_mode, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_specular, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_mirror, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_budget, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_split_adaptive, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hybrid_reflections, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hybrid_cones, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hybrid_thickness, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hybrid_debug, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_rc_fallback, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_rc_fast, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_rc_share, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_rc_stride, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_rc_threshold, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_rc_fraction, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_rc_thickness, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_use_resampling, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_use_direct_lighting, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_use_temporal_feedback, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_use_multibounce, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_disable_albedo_textures, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_disable_specular_materials, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_cell_size, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_min_cell_size, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_tile_cell_ratio, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_num_buckets, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_num_tiles_per_bucket, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_max_sample_count, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_discard_multibounce_ray_probability, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_max_multibounce_sample_count, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_debug_mip_level, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_debug_propagate, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_debug_max_cell_decay, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_debug_stats, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_hash_grid_cache_debug_max_bucket_overflow, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_reservoir_cache_cell_size, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_halfres, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_denoiser_mode, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_low_roughness_threshold, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_high_roughness_threshold, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_cleanup_fireflies, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_atrous_pass_count, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_full_radius, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_half_radius, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_mark_fireflies_half_radius, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_mark_fireflies_full_radius, options_));
    newOptions.emplace(
        RENDER_OPTION_MAKE(gi1_glossy_reflections_mark_fireflies_half_low_threshold, options_));
    newOptions.emplace(
        RENDER_OPTION_MAKE(gi1_glossy_reflections_mark_fireflies_full_low_threshold, options_));
    newOptions.emplace(
        RENDER_OPTION_MAKE(gi1_glossy_reflections_mark_fireflies_half_high_threshold, options_));
    newOptions.emplace(
        RENDER_OPTION_MAKE(gi1_glossy_reflections_mark_fireflies_full_high_threshold, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_cleanup_fireflies_half_radius, options_));
    newOptions.emplace(RENDER_OPTION_MAKE(gi1_glossy_reflections_cleanup_fireflies_full_radius, options_));
    return newOptions;
}

GI1::RenderOptions GI1::convertOptions(RenderOptionList const &options) noexcept
{
    RenderOptions newOptions;

    RENDER_OPTION_GET(gi1_use_dxr10, newOptions, options)
    RENDER_OPTION_GET(gi1_screen_cascades, newOptions, options)
#ifdef GI1_SW
    RENDER_OPTION_GET(gi1_software_trace, newOptions, options)
#ifdef GI1_HAS_TINYBVH
    RENDER_OPTION_GET(gi1_tinybvh, newOptions, options)
#ifndef GI1_PHYSX
    newOptions.gi1_tinybvh |= newOptions.gi1_software_trace;
#endif
    newOptions.gi1_software_trace |= newOptions.gi1_tinybvh;
#endif
    if (newOptions.gi1_software_trace)
    {
        newOptions.gi1_use_dxr10 = false;
        newOptions.gi1_screen_cascades = false;
    }
#endif
#ifdef GI1_BRIXELIZER_SDK
    RENDER_OPTION_GET(gi1_brixelizer, newOptions, options)
    RENDER_OPTION_GET(gi1_brix_mode, newOptions, options)
#ifdef GI1_HAS_TINYBVH
    constexpr uint32_t maxBrixMode = 3;
#else
    constexpr uint32_t maxBrixMode = 2;
#endif
    if (newOptions.gi1_brix_mode > maxBrixMode) newOptions.gi1_brix_mode = 0;
    RENDER_OPTION_GET(gi1_brix_accel, newOptions, options)
    if (!newOptions.gi1_brixelizer || newOptions.gi1_brix_mode != 0 || newOptions.gi1_brix_accel > 5)
        newOptions.gi1_brix_accel = 0;
    RENDER_OPTION_GET(gi1_brix_bias, newOptions, options)
    if (newOptions.gi1_brixelizer)
    {
        newOptions.gi1_software_trace = true;
        newOptions.gi1_tinybvh = newOptions.gi1_brix_mode == 3;
        newOptions.gi1_use_dxr10 = newOptions.gi1_screen_cascades = false;
    }
#endif
    RENDER_OPTION_GET(gi1_sdf_trace, newOptions, options)
    if (newOptions.gi1_sdf_trace)
    {
        // Software rays through the SDFGI distance field, which the GPU builds itself.
        newOptions.gi1_software_trace = true;
        newOptions.gi1_brixelizer = false;
        // The field alone: TinyBVH's exact finish at thin geometry and in corners cost too much.
        // Thin triangles then stay solid in the field, which blocks too much light but leaks none.
        newOptions.gi1_tinybvh = false;
        newOptions.gi1_use_dxr10 = newOptions.gi1_screen_cascades = false;
    }
    RENDER_OPTION_GET(gi1_split_rc, newOptions, options)
    RENDER_OPTION_GET(gi1_sparse_rc, newOptions, options)
    RENDER_OPTION_GET(gi1_split_gather, newOptions, options)
    RENDER_OPTION_GET(gi1_split_stride, newOptions, options)
    newOptions.gi1_split_stride = std::clamp(newOptions.gi1_split_stride, 1u, 4u);
    RENDER_OPTION_GET(gi1_split_spacing, newOptions, options)
    RENDER_OPTION_GET(gi1_split_hh1, newOptions, options)
    RENDER_OPTION_GET(gi1_hddagi, newOptions, options)
    RENDER_OPTION_GET(gi1_sdfgi, newOptions, options)
    RENDER_OPTION_GET(gi1_sdfgi_legacy, newOptions, options)
    RENDER_OPTION_GET(gi1_sdfgi_occlusion, newOptions, options)
    RENDER_OPTION_GET(gi1_godot45, newOptions, options)
    RENDER_OPTION_GET(gi1_g45_cascades, newOptions, options)
    RENDER_OPTION_GET(gi1_g45_cell, newOptions, options)
    RENDER_OPTION_GET(gi1_g45_rays, newOptions, options)
    RENDER_OPTION_GET(gi1_g45_converge, newOptions, options)
    RENDER_OPTION_GET(gi1_g45_occlusion, newOptions, options)
    RENDER_OPTION_GET(gi1_g45_bounce, newOptions, options)
    RENDER_OPTION_GET(gi1_g45_light_frames, newOptions, options)
    RENDER_OPTION_GET(gi1_g45_sun, newOptions, options)
    RENDER_OPTION_GET(gi1_g45_debug, newOptions, options)
    RENDER_OPTION_GET(gi1_g45_drift, newOptions, options)
    // The faithful port takes the standalone SDFGI mode's place.
    if (newOptions.gi1_godot45) newOptions.gi1_sdfgi = true;
    newOptions.gi1_sdfgi |= newOptions.gi1_sdfgi_legacy;
    if (newOptions.gi1_screen_cascades) newOptions.gi1_sdfgi = false;
    // SDFGI shares the voxel capture and material resolve infrastructure.
    newOptions.gi1_hddagi |= newOptions.gi1_sdfgi;
    RENDER_OPTION_GET(gi1_hdda_cell, newOptions, options)
    RENDER_OPTION_GET(gi1_hdda_debug, newOptions, options)
    newOptions.gi1_hdda_cell = std::clamp(newOptions.gi1_hdda_cell, 0.05F, 0.5F);
    if (newOptions.gi1_screen_cascades) newOptions.gi1_hddagi = false;
    if (newOptions.gi1_hddagi)
    {
        // Share the custom GI resolve path, bypass the Split RC passes.
        newOptions.gi1_split_rc = true;
        newOptions.gi1_split_hh1 = newOptions.gi1_sparse_rc = newOptions.gi1_split_gather = false;
        newOptions.gi1_brixelizer = newOptions.gi1_tinybvh = newOptions.gi1_software_trace = false;
        newOptions.gi1_sdf_trace = false;
    }
    if (newOptions.gi1_screen_cascades) newOptions.gi1_split_hh1 = false;
    RENDER_OPTION_GET(gi1_hh1_stride, newOptions, options)
    RENDER_OPTION_GET(gi1_hh1_rays_per_8, newOptions, options)
    RENDER_OPTION_GET(gi1_hh1_spacing_cm, newOptions, options)
    RENDER_OPTION_GET(gi1_hh1_reflections, newOptions, options)
    if (!newOptions.gi1_split_hh1) newOptions.gi1_hh1_reflections = false;
    if (newOptions.gi1_split_hh1)
    {
        newOptions.gi1_split_rc = true;
        newOptions.gi1_sparse_rc = newOptions.gi1_split_gather = false;
        newOptions.gi1_split_stride = std::clamp(newOptions.gi1_hh1_stride, 2u, 6u);
        newOptions.gi1_split_spacing = 0.06F * newOptions.gi1_split_stride;
        if (newOptions.gi1_split_stride == 2)
        {
            newOptions.gi1_split_spacing = 0.01F * std::clamp(newOptions.gi1_hh1_spacing_cm, 10u, 12u);
            newOptions.gi1_hh1_rays_per_8 = std::clamp(newOptions.gi1_hh1_rays_per_8, 2u, 8u);
        }
    }
    if (newOptions.gi1_screen_cascades) newOptions.gi1_split_rc = newOptions.gi1_sparse_rc = false;
    if (newOptions.gi1_sparse_rc)
    {
        // Share the world grid and native gather with Split RC.
        newOptions.gi1_split_rc = true;
        newOptions.gi1_split_gather = false;
        newOptions.gi1_split_spacing = 0.06F;
        newOptions.gi1_split_stride = 1;
    }
    RENDER_OPTION_GET(gi1_split_stabilize, newOptions, options)
    RENDER_OPTION_GET(gi1_split_cm1, newOptions, options)
    RENDER_OPTION_GET(gi1_split_cm1_mode, newOptions, options)
    RENDER_OPTION_GET(gi1_split_specular, newOptions, options)
    RENDER_OPTION_GET(gi1_split_budget, newOptions, options)
    RENDER_OPTION_GET(gi1_split_adaptive, newOptions, options)
    newOptions.gi1_split_cm1 = std::clamp(newOptions.gi1_split_cm1, 0.0F, 4.0F);
    newOptions.gi1_split_cm1_mode = std::clamp(newOptions.gi1_split_cm1_mode, 1u, 2u);
    newOptions.gi1_split_budget = std::min(newOptions.gi1_split_budget, 4096u);
    // The paper's extensions apply to the native Split RC path only.
    if (!newOptions.gi1_split_rc || newOptions.gi1_hddagi || newOptions.gi1_split_hh1 ||
        newOptions.gi1_sparse_rc || newOptions.gi1_split_gather)
    {
        newOptions.gi1_split_cm1 = 0.0F;
        newOptions.gi1_split_specular = newOptions.gi1_split_adaptive = false;
        newOptions.gi1_split_budget = 0;
    }
    if (newOptions.gi1_disable_specular_materials) newOptions.gi1_split_specular = false;
    RENDER_OPTION_GET(gi1_hybrid_reflections, newOptions, options)
    RENDER_OPTION_GET(gi1_hybrid_thickness, newOptions, options)
    RENDER_OPTION_GET(gi1_hybrid_debug, newOptions, options)
    newOptions.gi1_hybrid_thickness = std::clamp(newOptions.gi1_hybrid_thickness, 0.001F, 0.5F);
    if (newOptions.gi1_split_rc) newOptions.gi1_use_dxr10 = false;
    else newOptions.gi1_split_gather = false;
    newOptions.gi1_split_spacing = std::clamp(newOptions.gi1_split_spacing, 0.01F, 10.0F);
    RENDER_OPTION_GET(gi1_rc_fallback, newOptions, options)
    RENDER_OPTION_GET(gi1_rc_fast, newOptions, options)
    RENDER_OPTION_GET(gi1_rc_share, newOptions, options)
    if (!newOptions.gi1_screen_cascades) newOptions.gi1_rc_share = false;
    RENDER_OPTION_GET(gi1_rc_stride, newOptions, options)
    if (!newOptions.gi1_screen_cascades) newOptions.gi1_rc_stride = 4;
    if (newOptions.gi1_rc_stride != 4 && newOptions.gi1_rc_stride != 8 && newOptions.gi1_rc_stride != 16)
        newOptions.gi1_rc_stride = newOptions.gi1_rc_fast ? 8 : 4;
    newOptions.gi1_rc_fast = newOptions.gi1_rc_stride > 4;
    RENDER_OPTION_GET(gi1_rc_threshold, newOptions, options)
    RENDER_OPTION_GET(gi1_rc_fraction, newOptions, options)
    if (!newOptions.gi1_screen_cascades || newOptions.gi1_rc_fallback > 3)
        newOptions.gi1_rc_fallback = 0;
    switch (newOptions.gi1_rc_fallback)
    {
#ifdef GI1_BRIXELIZER_SDK
    case 2:
        newOptions.gi1_software_trace = newOptions.gi1_brixelizer = true;
        newOptions.gi1_brix_mode = 0;
        newOptions.gi1_brix_accel = 2;
        break;
#endif
#ifdef GI1_HAS_TINYBVH
    case 3: newOptions.gi1_software_trace = newOptions.gi1_tinybvh = true; break;
#endif
    case 1: break;
    default: newOptions.gi1_rc_fallback = 0; break;
    }
    if (newOptions.gi1_rc_fallback) newOptions.gi1_use_dxr10 = false;
    RENDER_OPTION_GET(gi1_rc_thickness, newOptions, options)
    RENDER_OPTION_GET(gi1_use_resampling, newOptions, options)
    if (newOptions.gi1_sparse_rc) newOptions.gi1_use_resampling = false;
    newOptions.gi1_disable_alpha_testing = *std::get_if<bool>(
        &options.at("visibility_buffer_disable_alpha_testing")); // Map the option from visibility buffer
    RENDER_OPTION_GET(gi1_use_direct_lighting, newOptions, options)
    RENDER_OPTION_GET(gi1_use_temporal_feedback, newOptions, options)
    RENDER_OPTION_GET(gi1_use_multibounce, newOptions, options)
    if (newOptions.gi1_sparse_rc) newOptions.gi1_use_multibounce = false;
    RENDER_OPTION_GET(gi1_disable_albedo_textures, newOptions, options)
    RENDER_OPTION_GET(gi1_disable_specular_materials, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_cell_size, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_min_cell_size, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_tile_cell_ratio, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_num_buckets, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_num_tiles_per_bucket, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_max_sample_count, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_discard_multibounce_ray_probability, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_max_multibounce_sample_count, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_debug_mip_level, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_debug_propagate, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_debug_max_cell_decay, newOptions, options)
    RENDER_OPTION_GET(gi1_hash_grid_cache_debug_stats, newOptions, options)
#if __has_include("../../../../../third_party/sharc/include/SharcCommon.h")
    RENDER_OPTION_GET(gi1_sharc, newOptions, options)
#ifdef GI1_NRD_SDK
    RENDER_OPTION_GET(gi1_nrd, newOptions, options)
    RENDER_OPTION_GET(gi1_nrd_performance, newOptions, options)
    RENDER_OPTION_GET(gi1_nrd_adaptive, newOptions, options)
    RENDER_OPTION_GET(gi1_nrd_half, newOptions, options)
    RENDER_OPTION_GET(gi1_nrd_split, newOptions, options)
    RENDER_OPTION_GET(gi1_sharc_hits, newOptions, options)
    RENDER_OPTION_GET(gi1_cortao_bent, newOptions, options)
    RENDER_OPTION_GET(gi1_cortao_probe_ao, newOptions, options)
    RENDER_OPTION_GET(gi1_sun, newOptions, options)
    RENDER_OPTION_GET(gi1_probe_rays, newOptions, options)
    RENDER_OPTION_GET(gi1_probe_cascades, newOptions, options)
    RENDER_OPTION_GET(gi1_probe_cell, newOptions, options)
    RENDER_OPTION_GET(gi1_probe_bias, newOptions, options)
    RENDER_OPTION_GET(gi1_probe_history, newOptions, options)
    RENDER_OPTION_GET(gi1_sharc_scale, newOptions, options)
    RENDER_OPTION_GET(gi1_nrd_cache, newOptions, options)
    RENDER_OPTION_GET(gi1_screen_probes, newOptions, options)
    RENDER_OPTION_GET(gi1_split_ours, newOptions, options)
    if (newOptions.gi1_split_ours)
    {
        // Split RC in our pipeline: its own rays and merge, our bounce at their hits.
        newOptions.gi1_screen_probes = false;
        newOptions.gi1_split_rc = true;
        for (bool *off : {&newOptions.gi1_split_hh1, &newOptions.gi1_hddagi, &newOptions.gi1_sdfgi,
                 &newOptions.gi1_sdfgi_legacy, &newOptions.gi1_screen_cascades})
            *off = false;
    }
    RENDER_OPTION_GET(gi1_quality, newOptions, options)
    RENDER_OPTION_GET(gi1_cortao, newOptions, options)
    RENDER_OPTION_GET(gi1_cortao_radius, newOptions, options)
    RENDER_OPTION_GET(gi1_cortao_samples, newOptions, options)
    if (newOptions.gi1_split_rc || newOptions.gi1_screen_cascades || newOptions.gi1_nrd > 3)
        newOptions.gi1_nrd = 0;
    if (newOptions.gi1_nrd) newOptions.gi1_sharc = true;
#endif
    // GI-1's screen probes in our pipeline trace with SHaRC's tracer, whose hits read our bounce.
    if (newOptions.gi1_screen_probes)
    {
        newOptions.gi1_nrd = 0;
        newOptions.gi1_split_rc = false;
        newOptions.gi1_screen_cascades = false;
        newOptions.gi1_rc_fallback = false;
        newOptions.gi1_sharc = true;
    }
    RENDER_OPTION_GET(gi1_sharc_rate, newOptions, options)
    newOptions.gi1_sharc_rate = std::clamp(newOptions.gi1_sharc_rate, 1u, 16u);
    if (newOptions.gi1_split_rc || (newOptions.gi1_screen_cascades && !newOptions.gi1_rc_fallback))
        newOptions.gi1_sharc = false;
    if (newOptions.gi1_sharc)
    {
        newOptions.gi1_use_dxr10 = false;
        newOptions.gi1_use_resampling = false;
        newOptions.gi1_hash_grid_cache_debug_stats = false;
    }
#endif
    RENDER_OPTION_GET(gi1_hash_grid_cache_debug_max_bucket_overflow, newOptions, options)
    RENDER_OPTION_GET(gi1_reservoir_cache_cell_size, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_halfres, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_denoiser_mode, newOptions, options)
#ifdef GI1_NRD_SDK
    RENDER_OPTION_GET(gi1_reflection_reblur, newOptions, options)
    if (newOptions.gi1_reflection_reblur > 2 || newOptions.gi1_nrd) newOptions.gi1_reflection_reblur = 0;
    if (newOptions.gi1_reflection_reblur)
    {
        // ReBLUR replaces the built-in filters and does its own checkerboard reconstruction.
        newOptions.gi1_glossy_reflections_denoiser_mode = 2;
        newOptions.gi1_glossy_reflections_halfres       = false;
    }
#endif
    RENDER_OPTION_GET(gi1_glossy_reflections_low_roughness_threshold, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_high_roughness_threshold, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_cleanup_fireflies, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_atrous_pass_count, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_full_radius, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_half_radius, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_mark_fireflies_half_radius, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_mark_fireflies_full_radius, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_mark_fireflies_half_low_threshold, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_mark_fireflies_full_low_threshold, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_mark_fireflies_half_high_threshold, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_mark_fireflies_full_high_threshold, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_cleanup_fireflies_half_radius, newOptions, options)
    RENDER_OPTION_GET(gi1_glossy_reflections_cleanup_fireflies_full_radius, newOptions, options)
    RENDER_OPTION_GET(gi1_mirror, newOptions, options)
    bool const cascades = newOptions.gi1_split_rc && !newOptions.gi1_hddagi && !newOptions.gi1_split_hh1 &&
        !newOptions.gi1_sparse_rc && !newOptions.gi1_split_gather;
    if (!cascades || newOptions.gi1_disable_specular_materials || newOptions.gi1_mirror > 3) newOptions.gi1_mirror = 0;
    if (newOptions.gi1_mirror == 3) newOptions.gi1_hybrid_reflections = true;
    RENDER_OPTION_GET(gi1_hybrid_cones, newOptions, options)
    if (newOptions.gi1_mirror) newOptions.gi1_hybrid_cones = newOptions.gi1_mirror == 3;
    if (!cascades || newOptions.gi1_disable_specular_materials || !newOptions.gi1_hybrid_reflections)
        newOptions.gi1_hybrid_cones = false;
    if (newOptions.gi1_hybrid_cones) newOptions.gi1_split_specular = true;
    if (newOptions.gi1_mirror)
    {
        // One exact direction per pixel has no noise, and the denoisers would blur by the real roughness.
        newOptions.gi1_glossy_reflections_cleanup_fireflies = false;
        newOptions.gi1_reflection_reblur                = 0;
        newOptions.gi1_glossy_reflections_denoiser_mode = 2;
        newOptions.gi1_glossy_reflections_halfres       = false;
    }
    return newOptions;
}

ComponentList GI1::getComponents() const noexcept
{
    ComponentList components;
    components.emplace_back(COMPONENT_MAKE(BrdfLut));
    components.emplace_back(COMPONENT_MAKE(PrefilterIBL));
    components.emplace_back(COMPONENT_MAKE(LightSamplerGridStream));
    components.emplace_back(COMPONENT_MAKE(BlueNoiseSampler));
    components.emplace_back(COMPONENT_MAKE(RandomNumberGenerator));
    return components;
}

SharedBufferList GI1::getSharedBuffers() const noexcept
{
    SharedBufferList buffers;
    buffers.push_back({.name = "Exposure", .access = SharedBuffer::Access::Read});
    return buffers;
}

SharedTextureList GI1::getSharedTextures() const noexcept
{
    SharedTextureList textures;
    textures.push_back({.name = "Debug", .access = SharedTexture::Access::Write});
    textures.push_back({.name = "GlobalIllumination",
        .access               = SharedTexture::Access::Write,
        .flags                = SharedTexture::Flags::None,
        .format               = DXGI_FORMAT_R16G16B16A16_FLOAT});
    // Debug views: GI-1's indirect diffuse irradiance, and CORTAO's occlusion.
    textures.push_back({.name = "IndirectDiffuse",
        .access               = SharedTexture::Access::Write,
        .flags                = SharedTexture::Flags::None,
        .format               = DXGI_FORMAT_R16G16B16A16_FLOAT});
    textures.push_back({.name = "AmbientOcclusion",
        .access               = SharedTexture::Access::Write,
        .flags                = SharedTexture::Flags::None,
        .format               = DXGI_FORMAT_R16G16B16A16_FLOAT});
    textures.push_back({.name = "Reflection",
        .access               = SharedTexture::Access::Write,
        .flags                = SharedTexture::Flags::None,
        .format               = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .backup_name          = "PrevReflection"});
    textures.push_back({.name = "VisibilityDepth", .backup_name = "PrevVisibilityDepth"});
    textures.push_back({.name = "GeometryNormal", .backup_name = "PrevGeometryNormal"});
    textures.push_back({.name = "ShadingNormal", .backup_name = "PrevShadingNormal"});
    textures.push_back({.name = "VertexNormal"});
    textures.push_back({.name = "Velocity"});
    textures.push_back({.name = "Gradients"});
    textures.push_back({.name = "Roughness", .backup_name = "PrevRoughness"});
    textures.push_back({.name = "OcclusionAndBentNormal"});
    textures.push_back({.name = "NearFieldGlobalIllumination"});
    textures.push_back({.name = "Visibility"});
    textures.push_back({.name = "PrevCombinedIllumination"});
    textures.push_back({.name = "DisocclusionMask"});
    return textures;
}

DebugViewList GI1::getDebugViews() const noexcept
{
    DebugViewList views;
    views.emplace_back("RadianceCache");
    views.emplace_back("RadianceCachePerDirection");
    views.emplace_back("HashGridCache_Radiance");
    views.emplace_back("HashGridCache_RadianceSampleCount");
    views.emplace_back("HashGridCache_FilteredRadiance");
    views.emplace_back("HashGridCache_FilteredGain");
    views.emplace_back("HashGridCache_FilteredSampleCount");
    views.emplace_back("HashGridCache_FilteredMipLevel");
    views.emplace_back("HashGridCache_Occupancy");
    views.emplace_back("Reflection");
    return views;
}

bool GI1::init(CapsaicinInternal const &capsaicin) noexcept
{
    draw_command_buffer_ = gfxCreateBuffer<uint4>(gfx_, 1);
    draw_command_buffer_.setName("GI1_DrawCommandBuffer");

    dispatch_command_buffer_ =
        gfxCreateBuffer(gfx_, GFX_MAX(sizeof(DispatchCommand), sizeof(DispatchRaysCommand)));
    dispatch_command_buffer_.setName("GI1_DispatchCommandBuffer");

    // Set up the base defines based on available features
    auto const                light_sampler = capsaicin.getComponent<LightSamplerGridStream>();
    std::vector const         defines(light_sampler->getShaderDefines(capsaicin));
    std::vector<char const *> base_defines;
    base_defines.reserve(defines.size());
    for (auto const &i : defines)
    {
        base_defines.push_back(i.c_str());
    }
    if (options_.gi1_disable_alpha_testing)
    {
        base_defines.push_back("DISABLE_ALPHA_TESTING");
    }
    if (capsaicin.hasSharedTexture("OcclusionAndBentNormal"))
    {
        base_defines.push_back("HAS_OCCLUSION");
    }
    if (options_.gi1_disable_specular_materials)
    {
        base_defines.push_back("DISABLE_SPECULAR_MATERIALS");
    }
    if (options_.gi1_use_multibounce)
    {
        base_defines.push_back("USE_MULTI_BOUNCE");
    }
    if (options_.gi1_sharc)
    {
        base_defines.push_back("GI1_SHARC");
        if (options_.gi1_nrd) base_defines.push_back("GI1_NRD");
        if (options_.gi1_nrd == 2) base_defines.push_back("GI1_NRD_FULL");
        if (options_.gi1_nrd == 3) base_defines.push_back("GI1_NRD_PROBABILISTIC");
        if (options_.gi1_nrd_half)
        {
            base_defines.push_back("GI1_NRD_HALF");
            if (nrdSplit()) base_defines.push_back("GI1_NRD_SPLIT");
        }
        if (probesCache()) base_defines.push_back("GI1_NRD_PROBES");
        if (sharcHits()) base_defines.push_back("GI1_SHARC_HITS");
        if (probesCache() && options_.gi1_sun) base_defines.push_back("GI1_SUN");
        if (oursHits() && options_.gi1_nrd_cache == 1)
        {
            base_defines.push_back("GI1_NRD_GODOT");
            if (options_.gi1_sdfgi_occlusion) base_defines.push_back("GODOT_OCCLUSION");
        }
        if (GetEnvironmentVariableA("GI1_VALIDATE_SHARC", nullptr, 0)) base_defines.push_back("SHARC_STATS");
    }
    if (options_.gi1_screen_probes) base_defines.push_back("GI1_SCREEN_OURS");
    if (options_.gi1_split_ours)
    {
        base_defines.push_back("GI1_SPLIT_OURS");
        if (splitSharc()) base_defines.push_back("GI1_SPLIT_SHARC");
        if (probesCache()) base_defines.push_back("GI1_NRD_PROBES");
        if (probesCache() && options_.gi1_sun) base_defines.push_back("GI1_SUN");
    }
    if (options_.gi1_split_gather) base_defines.push_back("SPLIT_GI1_GATHER");
    if (options_.gi1_split_rc)
    {
        base_defines.push_back("GI1_SPLIT_RC");
        if (options_.gi1_sdfgi && !options_.gi1_sdfgi_legacy)
        {
            base_defines.push_back("GODOT_SDFGI");
            if (options_.gi1_sdfgi_occlusion) base_defines.push_back("GODOT_OCCLUSION");
        }
        if (options_.gi1_sdfgi) base_defines.push_back("GI1_SDFGI");
        if (options_.gi1_hddagi) base_defines.push_back("GI1_HDDA");
        if (options_.gi1_hh1_reflections) base_defines.push_back("HH_NATIVE_GLOSSY");
        if (options_.gi1_split_hh1) base_defines.push_back("SPLIT_HH1");
        if (options_.gi1_sparse_rc) base_defines.push_back("GI1_SPARSE_RC");
        if (options_.gi1_split_stride > 1) base_defines.push_back("SPLIT_INTERLEAVED");
        if (options_.gi1_split_stabilize) base_defines.push_back("SPLIT_STABILIZE");
        if (options_.gi1_split_cm1 > 0.0F)
        {
            base_defines.push_back("SPLIT_CM1");
            if (options_.gi1_split_cm1_mode == 2) base_defines.push_back("SPLIT_CM1_DIRECTIONAL");
        }
        if (options_.gi1_split_specular || (options_.gi1_mirror & 1)) base_defines.push_back("SPLIT_SPECULAR");
        if (options_.gi1_hybrid_cones) base_defines.push_back("SPLIT_CONE_FALLBACK");
        if (options_.gi1_mirror & 1) base_defines.push_back("SPLIT_MIRROR_CONES");
        if (options_.gi1_mirror & 2) base_defines.push_back("SPLIT_MIRROR_RAYS");
        if (options_.gi1_split_budget) base_defines.push_back("SPLIT_BUDGET");
        if (options_.gi1_split_adaptive) base_defines.push_back("SPLIT_ADAPTIVE");
    }
    // The screen tracer shares helpers with the inline ray tracing path.
    if (options_.gi1_hybrid_reflections && !options_.gi1_use_dxr10)
        base_defines.push_back("GI1_HYBRID_SSR");
    if (options_.gi1_reflection_reblur) base_defines.push_back("GI1_REBLUR_REFLECTIONS");
    if (options_.gi1_reflection_reblur == 1) base_defines.push_back("GI1_REBLUR_CHECKER");
    if (options_.gi1_rc_fallback) base_defines.push_back("RC_FALLBACK");
    if (options_.gi1_rc_fast) base_defines.push_back("RC_FAST");
    if (options_.gi1_rc_share) base_defines.push_back("RC_SHARE");
    if (options_.gi1_rc_stride == 16) base_defines.push_back("RC_GRID_16");
    if (options_.gi1_software_trace) base_defines.push_back("GI1_SOFTWARE");
    if (options_.gi1_brixelizer)
    {
        base_defines.push_back("GI1_BRIXELIZER");
        if (options_.gi1_brix_accel)
        {
            base_defines.push_back(options_.gi1_brix_accel == 1 ? "BRIX_TREE" : "BRIX_BOXES");
            if (options_.gi1_brix_accel >= 3) base_defines.push_back("BRIX_MASKS");
            if (options_.gi1_brix_accel == 4) base_defines.push_back("BRIX_MASK_REFINE");
            if (options_.gi1_brix_accel == 5) base_defines.push_back("BRIX_OCTANTS");
            if (GetEnvironmentVariableA("GI1_VALIDATE_BRICKS", nullptr, 0))
                base_defines.push_back("BRIX_COMPARE");
        }
        if (options_.gi1_brix_mode == 1) base_defines.push_back("BRIX_REFINE");
        if (options_.gi1_brix_mode == 2) base_defines.push_back("BRIX_TRIANGLES");
    }
    if (options_.gi1_tinybvh) base_defines.push_back("GI1_TINYBVH");
    if (options_.gi1_sdf_trace) base_defines.push_back("GI1_SDF_TRACE");
    if (options_.gi1_sdf_trace || options_.gi1_brixelizer) base_defines.push_back("GI1_SW_SURFACE");
    if (options_.gi1_software_trace && !options_.gi1_brixelizer && !options_.gi1_sdf_trace && GetEnvironmentVariableA("GI1_VALIDATE_SW", nullptr, 0))
        base_defines.push_back("GI1_VALIDATE_SW");
    auto const base_define_count = static_cast<uint32_t>(base_defines.size());

    std::vector<char const *> resampling_defines = base_defines;
    if (options_.gi1_use_resampling)
    {
        resampling_defines.push_back("USE_RESAMPLING");
    }
    auto const resampling_define_count = static_cast<uint32_t>(resampling_defines.size());

    std::vector<char const *> debug_hash_cells_defines = base_defines;
    if (debug_view_.starts_with("HashGridCache_"))
    {
        debug_hash_cells_defines.push_back("DEBUG_HASH_CELLS");
    }
    if (options_.gi1_hash_grid_cache_debug_stats)
    {
        debug_hash_cells_defines.push_back("DEBUG_HASH_STATS");
    }
    auto const debug_hash_cells_define_count = static_cast<uint32_t>(debug_hash_cells_defines.size());

    // We need to clear the radiance cache when toggling the hash cells debug mode;
    // that is because we only populate the 'packedCell' buffer when visualizing the
    // cells as this is required to recover the position & orientation of a given cell.
    // However, we skip this completely during normal rendering as it introduces some
    // unnecessary overhead.
    // We therefore need to clear the radiance cache each time we toggle the debug views
    // to make sure all spawned cells have their packed descriptors available.
    if (debug_hash_cells_define_count > 0)
    {
        clearHashGridCache(); // clear the radiance cache
    }

    GfxDrawState const resolve_lighting_draw_state;
    gfxDrawStateSetColorTarget(
        resolve_lighting_draw_state, 0, capsaicin.getSharedTexture("GlobalIllumination").getFormat());

    GfxDrawState const debug_screen_probes_draw_state;
    gfxDrawStateSetColorTarget(
        debug_screen_probes_draw_state, 0, capsaicin.getSharedTexture("Debug").getFormat());

    GfxDrawState const debug_hash_grid_cells_draw_state;
    gfxDrawStateSetColorTarget(
        debug_hash_grid_cells_draw_state, 0, capsaicin.getSharedTexture("Debug").getFormat());
    gfxDrawStateSetDepthStencilTarget(debug_hash_grid_cells_draw_state, depth_buffer_.getFormat());
    gfxDrawStateSetCullMode(debug_hash_grid_cells_draw_state, D3D12_CULL_MODE_NONE);
    gfxDrawStateSetDepthFunction(debug_hash_grid_cells_draw_state, D3D12_COMPARISON_FUNC_GREATER);

    GfxDrawState const debug_reflection_draw_state;
    gfxDrawStateSetColorTarget(
        debug_reflection_draw_state, 0, capsaicin.getSharedTexture("Debug").getFormat());

    gi1_program_        = capsaicin.createProgram("render_techniques/gi1/gi1");
    resolve_gi1_kernel_ = gfxCreateGraphicsKernel(gfx_, gi1_program_, resolve_lighting_draw_state,
        "ResolveGI1", base_defines.data(), base_define_count);
    clear_counters_kernel_ =
        gfxCreateComputeKernel(gfx_, gi1_program_, "ClearCounters", base_defines.data(), base_define_count);
    generate_draw_kernel_ =
        gfxCreateComputeKernel(gfx_, gi1_program_, "GenerateDraw", base_defines.data(), base_define_count);
    generate_dispatch_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "GenerateDispatch", base_defines.data(), base_define_count);
    generate_update_tiles_dispatch_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "GenerateUpdateTilesDispatch", base_defines.data(), base_define_count);
    debug_screen_probes_kernel_ = gfxCreateGraphicsKernel(gfx_, gi1_program_, debug_screen_probes_draw_state,
        "DebugScreenProbes", base_defines.data(), base_define_count);
    debug_hash_grid_cells_kernel_ = gfxCreateGraphicsKernel(gfx_, gi1_program_,
        debug_hash_grid_cells_draw_state, "DebugHashGridCells", base_defines.data(), base_define_count);
    debug_reflection_kernel_      = gfxCreateGraphicsKernel(gfx_, gi1_program_, debug_reflection_draw_state,
             "DebugReflection", base_defines.data(), base_define_count);

    clear_probe_mask_kernel_ =
        gfxCreateComputeKernel(gfx_, gi1_program_, "ClearProbeMask", base_defines.data(), base_define_count);
    filter_probe_mask_kernel_ =
        gfxCreateComputeKernel(gfx_, gi1_program_, "FilterProbeMask", base_defines.data(), base_define_count);
    init_cached_tile_lru_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "InitCachedTileLRU", base_defines.data(), base_define_count);
    reproject_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "ReprojectScreenProbes", base_defines.data(), base_define_count);
    count_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "CountScreenProbes", base_defines.data(), base_define_count);
    scatter_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "ScatterScreenProbes", base_defines.data(), base_define_count);
    spawn_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "SpawnScreenProbes", base_defines.data(), base_define_count);
    compact_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "CompactScreenProbes", base_defines.data(), base_define_count);
    patch_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "PatchScreenProbes", base_defines.data(), base_define_count);
    if (godotCache())
    {
        // Godot SDFGI's field and probes light ReBLUR's hits; GI-1 resolves the pixels.
        char const *passes[] = {"HDClear", "HDVoxelize", "HDOcclusion", "SDFIntegrate", "SDFFilter", "",
            "HDLightVoxels", "SDFSeed", "SDFJump", "SDFScroll"};
        for (uint32_t i = 0; i < 10; ++i)
            if (i != 5)
                hddaPass_[i] = gfxCreateComputeKernel(gfx_, gi1_program_, passes[i], base_defines.data(), base_define_count);
    }
    else if (options_.gi1_sdf_trace)
    {
        // The software tracer needs only the passes that build the field.
        for (uint32_t i : {0u, 1u, 7u, 8u, 9u})
        {
            char const *passes[] = {"HDClear", "HDVoxelize", "", "", "", "", "", "SDFSeed", "SDFJump", "SDFScroll"};
            hddaPass_[i] = gfxCreateComputeKernel(gfx_, gi1_program_, passes[i], base_defines.data(), base_define_count);
        }
    }
    if (options_.gi1_hddagi && options_.gi1_godot45)
        createGodot45Kernels(base_defines.data(), base_define_count);
    else if (options_.gi1_hddagi)
    {
        bool const sdf = options_.gi1_sdfgi;
        char const *passes[] = {"HDClear", "HDVoxelize", "HDOcclusion", sdf ? "SDFIntegrate" : "HDIntegrate",
            sdf ? "SDFFilter" : "HDFilter", "HDResolve", "HDLightVoxels", "SDFSeed", "SDFJump", "SDFScroll"};
        for (uint32_t i = 0; i < (sdf ? (options_.gi1_sdfgi_legacy ? 9u : 10u) : 7u); ++i)
            hddaPass_[i] = gfxCreateComputeKernel(gfx_, gi1_program_, passes[i], base_defines.data(), base_define_count);
    }
    else if (options_.gi1_split_rc)
    {
        char const *passes[] = {"SplitAllocate", "SplitParents", "SplitCount", "SplitPropagate",
            "SplitOffsets", "SplitTrace", "SplitMerge", "SplitIrradiance", "SplitGather", "SplitSampleProbes",
            "SplitAllocateSecondary", "SplitKeepSecondary", "SplitTraceSecondary", "SplitClearActive",
            "SparseAverage", "SparseTrace", "SparseReduce", "SplitHH1", "SplitUpscale",
            "SplitCm1", "SplitPixelCount", "SplitRates", "SplitStatsUp"};
        for (uint32_t i = 0; i < std::size(passes); ++i)
        {
            if (options_.gi1_sparse_rc ? ((i >= 2 && i <= 5) || (i >= 9 && i <= 13)) : (i >= 14 && i <= 16)) continue;
            if (options_.gi1_split_hh1 ? (i >= 2 && i <= 4) : (i == 17 || i == 18)) continue;
            if (i == 19 && options_.gi1_split_cm1 <= 0.0F) continue;
            if ((i == 20 || i == 21) && !options_.gi1_split_budget) continue;
            if (i == 22 && !options_.gi1_split_adaptive) continue;
            if (i == 7 && options_.gi1_split_gather && !options_.gi1_use_multibounce) continue;
            if (i == 8 && options_.gi1_split_gather) continue;
            if (i == 9 && !options_.gi1_split_gather) continue;
            if (i >= 10 && i <= 12 && !options_.gi1_use_multibounce) continue;
            split_kernels_[i] = gfxCreateComputeKernel(gfx_, gi1_program_, passes[i], base_defines.data(), base_define_count);
        }
    }
    if (options_.gi1_sharc)
    {
#ifdef GI1_NRD_SDK
        if (options_.gi1_nrd) nrd_unpack_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GIUnpackNrd", base_defines.data(), base_define_count);
#endif
        auto updateDefines = base_defines;
        updateDefines.push_back("GI1_SHARC_UPDATE");
        sharc_trace_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GISharcIntersect", base_defines.data(), base_define_count);
        sharc_update_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GISharcUpdate", updateDefines.data(),
            static_cast<uint32_t>(updateDefines.size()));
        sharc_resolve_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GISharcResolve", base_defines.data(), base_define_count);
        sharc_query_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GISharcQuery", base_defines.data(), base_define_count);
        if (probesCache())
        {
            // Writing SHaRC's cache needs its update build.
            auto traceDefines = sharcHits() ? updateDefines : base_defines;
            probe_trace_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GIProbeTrace", traceDefines.data(),
                static_cast<uint32_t>(traceDefines.size()));
            probe_scroll_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GIProbeScroll", base_defines.data(), base_define_count);
            probe_blend_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GIProbeBlend", base_defines.data(), base_define_count);
        }
        if (probesCache() && options_.gi1_sun) gi_sun_extract_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GISunExtract", base_defines.data(), base_define_count);
        if (options_.gi1_nrd && options_.gi1_hybrid_reflections && !options_.gi1_use_dxr10)
        {
            sharc_screen_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GISharcScreen", base_defines.data(), base_define_count);
            sharc_args_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GISharcArgs", base_defines.data(), base_define_count);
            sharc_march_diffuse_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GISharcMarchDiffuse", base_defines.data(), base_define_count);
            acs_depth_kernel_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GIAcsDepth", base_defines.data(), base_define_count);
            sharc_march_specular_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GISharcMarchSpecular", base_defines.data(), base_define_count);
        }
    }
    if (splitSharc())
    {
        auto updateDefines = base_defines;
        updateDefines.push_back("GI1_SHARC_UPDATE");
        split_sharc_update_ = gfxCreateComputeKernel(gfx_, gi1_program_, "SplitSharcUpdate", updateDefines.data(),
            static_cast<uint32_t>(updateDefines.size()));
        sharc_resolve_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GISharcResolve", base_defines.data(), base_define_count);
    }
    if (options_.gi1_split_ours && probesCache())
    {
        // Split RC's hits read the world probes, traced with SHaRC's tracer (no cache writes).
        probe_trace_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GIProbeTrace", base_defines.data(), base_define_count);
        probe_scroll_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GIProbeScroll", base_defines.data(), base_define_count);
        probe_blend_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GIProbeBlend", base_defines.data(), base_define_count);
        if (options_.gi1_sun)
            gi_sun_extract_ = gfxCreateComputeKernel(gfx_, gi1_program_, "GISunExtract", base_defines.data(), base_define_count);
    }
    if (options_.gi1_rc_fallback)
    {
        rc_fallback_ = gfxCreateComputeKernel(gfx_, gi1_program_, "RCFallback", base_defines.data(), base_define_count);
        rc_combine_ = gfxCreateComputeKernel(gfx_, gi1_program_, "RCCombine", base_defines.data(), base_define_count);
    }
    rc_prepare_ = gfxCreateComputeKernel(gfx_, gi1_program_, "RCPrepare", base_defines.data(), base_define_count);
    rc_reduce_ = gfxCreateComputeKernel(gfx_, gi1_program_, "RCReduce", base_defines.data(), base_define_count);
    rc_trace_ = gfxCreateComputeKernel(gfx_, gi1_program_, "RCTrace", base_defines.data(), base_define_count);
    rc_resolve_ = gfxCreateComputeKernel(gfx_, gi1_program_, "RCResolve", base_defines.data(), base_define_count);
    sample_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "SampleScreenProbes", base_defines.data(), base_define_count);
    if (options_.gi1_use_dxr10)
    {
        std::vector<char const *> base_subobjects;
        base_subobjects.push_back("MyShaderConfig");
        base_subobjects.push_back("MyPipelineConfig");

        std::vector<char const *> populate_screen_probes_exports;
        populate_screen_probes_exports.push_back(kPopulateScreenProbesRaygenShaderName);
        populate_screen_probes_exports.push_back(kPopulateScreenProbesMissShaderName);
        populate_screen_probes_exports.push_back(kPopulateScreenProbesAnyHitShaderName);
        populate_screen_probes_exports.push_back(kPopulateScreenProbesClosestHitShaderName);
        std::vector<char const *> populate_screen_probes_subobjects = base_subobjects;
        populate_screen_probes_subobjects.push_back(kPopulateScreenProbesHitGroupName);
        populate_screen_probes_kernel_ =
            gfxCreateRaytracingKernel(gfx_, gi1_program_, nullptr, 0, populate_screen_probes_exports.data(),
                static_cast<uint32_t>(populate_screen_probes_exports.size()),
                populate_screen_probes_subobjects.data(),
                static_cast<uint32_t>(populate_screen_probes_subobjects.size()),
                debug_hash_cells_defines.data(), debug_hash_cells_define_count);

        if (options_.gi1_use_multibounce)
        {
            std::vector<char const *> populate_multibounce_cells_exports;
            populate_multibounce_cells_exports.push_back(kPopulateMultibounceCellsRaygenShaderName);
            populate_multibounce_cells_exports.push_back(kPopulateMultibounceCellsMissShaderName);
            populate_multibounce_cells_exports.push_back(kPopulateMultibounceCellsAnyHitShaderName);
            populate_multibounce_cells_exports.push_back(kPopulateMultibounceCellsClosestHitShaderName);
            std::vector<char const *> populate_multibounce_cells_subobjects = base_subobjects;
            populate_multibounce_cells_subobjects.push_back(kPopulateMultibounceCellsHitGroupName);
            populate_multibounce_cells_kernel_ = gfxCreateRaytracingKernel(gfx_, gi1_program_, nullptr, 0,
                populate_multibounce_cells_exports.data(),
                static_cast<uint32_t>(populate_multibounce_cells_exports.size()),
                populate_multibounce_cells_subobjects.data(),
                static_cast<uint32_t>(populate_multibounce_cells_subobjects.size()),
                debug_hash_cells_defines.data(), debug_hash_cells_define_count);
        }

        std::vector<char const *> populate_cells_kernel_exports;
        populate_cells_kernel_exports.push_back(kPopulateCellsRaygenShaderName);
        populate_cells_kernel_exports.push_back(kPopulateCellsMissShaderName);
        populate_cells_kernel_exports.push_back(kPopulateCellsAnyHitShaderName);
        populate_cells_kernel_exports.push_back(kPopulateCellsClosestHitShaderName);
        std::vector<char const *> populate_cells_kernel_subobjects = base_subobjects;
        populate_cells_kernel_subobjects.push_back(kPopulateCellsHitGroupName);
        populate_cells_kernel_ = gfxCreateRaytracingKernel(gfx_, gi1_program_, nullptr, 0,
            populate_cells_kernel_exports.data(), static_cast<uint32_t>(populate_cells_kernel_exports.size()),
            populate_cells_kernel_subobjects.data(),
            static_cast<uint32_t>(populate_cells_kernel_subobjects.size()), resampling_defines.data(),
            resampling_define_count);

        std::vector<char const *> trace_reflections_kernel_exports;
        trace_reflections_kernel_exports.push_back(kTraceReflectionsRaygenShaderName);
        trace_reflections_kernel_exports.push_back(kTraceReflectionsMissShaderName);
        trace_reflections_kernel_exports.push_back(kTraceReflectionsAnyHitShaderName);
        trace_reflections_kernel_exports.push_back(kTraceReflectionsClosestHitShaderName);
        std::vector<char const *> trace_reflections_kernel_subobjects = base_subobjects;
        trace_reflections_kernel_subobjects.push_back(kTraceReflectionsHitGroupName);
        trace_reflections_kernel_ =
            gfxCreateRaytracingKernel(gfx_, gi1_program_, nullptr, 0, trace_reflections_kernel_exports.data(),
                static_cast<uint32_t>(trace_reflections_kernel_exports.size()),
                trace_reflections_kernel_subobjects.data(),
                static_cast<uint32_t>(trace_reflections_kernel_subobjects.size()), base_defines.data(),
                base_define_count);

        generate_dispatch_rays_kernel_ = gfxCreateComputeKernel(
            gfx_, gi1_program_, "GenerateDispatchRays", base_defines.data(), base_define_count);

        uint32_t entry_count[kGfxShaderGroupType_Count] {
            capsaicin.getSbtStrideInEntries(kGfxShaderGroupType_Raygen),
            capsaicin.getSbtStrideInEntries(kGfxShaderGroupType_Miss),
            gfxSceneGetInstanceCount(capsaicin.getScene())
                * capsaicin.getSbtStrideInEntries(kGfxShaderGroupType_Hit),
            capsaicin.getSbtStrideInEntries(kGfxShaderGroupType_Callable)};
        if (options_.gi1_use_multibounce)
        {
            GfxKernel sbt_kernels[] {populate_screen_probes_kernel_, populate_multibounce_cells_kernel_,
                populate_cells_kernel_, trace_reflections_kernel_};
            sbt_ = gfxCreateSbt(gfx_, sbt_kernels, ARRAYSIZE(sbt_kernels), entry_count);
        }
        else
        {
            GfxKernel sbt_kernels[] {
                populate_screen_probes_kernel_, populate_cells_kernel_, trace_reflections_kernel_};
            sbt_ = gfxCreateSbt(gfx_, sbt_kernels, ARRAYSIZE(sbt_kernels), entry_count);
        }
    }
    else
    {
        populate_screen_probes_kernel_ = gfxCreateComputeKernel(gfx_, gi1_program_,
            "PopulateScreenProbesMain", debug_hash_cells_defines.data(), debug_hash_cells_define_count);
        if (options_.gi1_use_multibounce)
        {
            populate_multibounce_cells_kernel_ =
                gfxCreateComputeKernel(gfx_, gi1_program_, "PopulateMultibounceCellsMain",
                    debug_hash_cells_defines.data(), debug_hash_cells_define_count);
        }
        populate_cells_kernel_ = gfxCreateComputeKernel(
            gfx_, gi1_program_, "PopulateCellsMain", resampling_defines.data(), resampling_define_count);
        trace_reflections_kernel_ = gfxCreateComputeKernel(
            gfx_, gi1_program_, "TraceReflectionsMain", base_defines.data(), base_define_count);
        if (options_.gi1_hybrid_reflections)
            ssr_depth_kernel_ = gfxCreateComputeKernel(gfx_, gi1_program_, "SsrDepth", base_defines.data(), base_define_count);
    }
    if (options_.gi1_use_multibounce)
    {
        update_multibounce_cells_kernel_ = gfxCreateComputeKernel(gfx_, gi1_program_,
            "UpdateMultibounceCellsMain", debug_hash_cells_defines.data(), debug_hash_cells_define_count);
    }
    blend_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "BlendScreenProbes", base_defines.data(), base_define_count);
    reorder_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "ReorderScreenProbes", base_defines.data(), base_define_count);
    filter_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "FilterScreenProbes", base_defines.data(), base_define_count);
    project_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "ProjectScreenProbes", base_defines.data(), base_define_count);
    interpolate_screen_probes_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "InterpolateScreenProbes", base_defines.data(), base_define_count);

    purge_tiles_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "PurgeTiles", debug_hash_cells_defines.data(), debug_hash_cells_define_count);
    update_tiles_kernel_ =
        gfxCreateComputeKernel(gfx_, gi1_program_, "UpdateTiles", base_defines.data(), base_define_count);
    resolve_cells_kernel_ =
        gfxCreateComputeKernel(gfx_, gi1_program_, "ResolveCells", base_defines.data(), base_define_count);

    if (options_.gi1_hash_grid_cache_debug_stats)
    {
        clear_bucket_overflow_count_kernel_ = gfxCreateComputeKernel(gfx_, gi1_program_,
            "ClearBucketOverflowCount", debug_hash_cells_defines.data(), debug_hash_cells_define_count);
        clear_bucket_occupancy_kernel_  = gfxCreateComputeKernel(gfx_, gi1_program_, "ClearBucketOccupancy",
             debug_hash_cells_defines.data(), debug_hash_cells_define_count);
        clear_bucket_overflow_kernel_   = gfxCreateComputeKernel(gfx_, gi1_program_, "ClearBucketOverflow",
              debug_hash_cells_defines.data(), debug_hash_cells_define_count);
        build_bucket_stats_kernel_      = gfxCreateComputeKernel(gfx_, gi1_program_, "BuildBucketStatistics",
                 debug_hash_cells_defines.data(), debug_hash_cells_define_count);
        format_bucket_occupancy_kernel_ = gfxCreateComputeKernel(gfx_, gi1_program_, "FormatBucketOccupancy",
            debug_hash_cells_defines.data(), debug_hash_cells_define_count);
        format_bucket_overflow_kernel_  = gfxCreateComputeKernel(gfx_, gi1_program_, "FormatBucketOverflow",
             debug_hash_cells_defines.data(), debug_hash_cells_define_count);
    }

    clear_reservoirs_kernel_    = gfxCreateComputeKernel(gfx_, gi1_program_, "ClearReservoirs");
    generate_reservoirs_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "GenerateReservoirs", resampling_defines.data(), resampling_define_count);
    if (options_.gi1_use_multibounce)
    {
        generate_multibounce_reservoirs_kernel_ = gfxCreateComputeKernel(gfx_, gi1_program_,
            "GenerateMultibounceReservoirs", resampling_defines.data(), resampling_define_count);
    }
    compact_reservoirs_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "CompactReservoirs", base_defines.data(), base_define_count);
    resample_reservoirs_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "ResampleReservoirs", base_defines.data(), base_define_count);

    mark_fireflies_kernel_ =
        gfxCreateComputeKernel(gfx_, gi1_program_, "MarkFireflies", base_defines.data(), base_define_count);
    cleanup_fireflies_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "CleanupFireflies", base_defines.data(), base_define_count);
    resolve_reflections_kernels_[0] = gfxCreateComputeKernel(gfx_, gi1_program_,
        "ResolveReflections_SplitRatioEstimatorX", base_defines.data(), base_define_count);
    resolve_reflections_kernels_[1] = gfxCreateComputeKernel(gfx_, gi1_program_,
        "ResolveReflections_SplitRatioEstimatorY", base_defines.data(), base_define_count);
    resolve_reflections_kernels_[2] = gfxCreateComputeKernel(gfx_, gi1_program_,
        "ResolveReflections_AtrousRatioEstimator_First", base_defines.data(), base_define_count);
    resolve_reflections_kernels_[3] = gfxCreateComputeKernel(gfx_, gi1_program_,
        "ResolveReflections_AtrousRatioEstimator_Iter", base_defines.data(), base_define_count);
    resolve_reflections_kernels_[4] = gfxCreateComputeKernel(gfx_, gi1_program_,
        "ResolveReflections_AtrousRatioEstimator_Last", base_defines.data(), base_define_count);
    reproject_reflections_kernel_   = gfxCreateComputeKernel(
        gfx_, gi1_program_, "ReprojectReflections", base_defines.data(), base_define_count);
    no_denoiser_reflections_kernel_ = gfxCreateComputeKernel(
        gfx_, gi1_program_, "NoDenoiserReflections", base_defines.data(), base_define_count);
#ifdef GI1_NRD_SDK
    if (options_.gi1_reflection_reblur)
    {
        reblur_kernels_[0] = gfxCreateComputeKernel(gfx_, gi1_program_, "ReblurPack", base_defines.data(), base_define_count);
        reblur_kernels_[1] = gfxCreateComputeKernel(gfx_, gi1_program_, "ReblurUnpack", base_defines.data(), base_define_count);
    }
#endif

    reproject_gi_kernel_ =
        gfxCreateComputeKernel(gfx_, gi1_program_, "ReprojectGI", base_defines.data(), base_define_count);
    filter_gi_kernel_ =
        gfxCreateComputeKernel(gfx_, gi1_program_, "FilterGI", base_defines.data(), base_define_count);

    // Ensure our scratch memory is allocated
    screen_probes_.ensureMemoryIsAllocated(capsaicin);
    hash_grid_cache_.ensureMemoryIsAllocated(options_, debug_view_);
    world_space_restir_.ensureMemoryIsAllocated();
    glossy_reflections_.ensureMemoryIsAllocated(capsaicin);
    gi_denoiser_.ensureMemoryIsAllocated(capsaicin);

    // Ensure our fullscreen render target is allocated
    depth_buffer_      = capsaicin.createRenderTexture(DXGI_FORMAT_D32_FLOAT, "GI_DepthBuffer");
    irradiance_buffer_ = capsaicin.createRenderTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, "GI_IrradianceBuffer");

    // Reserve position values with light bounds sampler
    light_sampler->reserveBoundsValues(
        screen_probes_.max_ray_count * (options_.gi1_use_multibounce ? 2 : 1), this);

    return !!filter_gi_kernel_ && (!options_.gi1_sharc ||
        (sharc_trace_ && sharc_update_ && sharc_resolve_ && sharc_query_ && trace_reflections_kernel_));
}

// The hardware ray traced GI as quality tiers. Each sets the options the tier needs; they take
// effect from the next frame, and Custom leaves them alone. Both are AC Shadows' layout (SIGGRAPH
// 2025): diffuse rays at quarter resolution (one per 2x2 pixels, ReBLUR diffuse SH) and reflection
// rays at half resolution (ReBLUR specular), each marched in screen space before the world, the hits
// lit directly and from NVIDIA SHaRC's cache, as stock GI-1's SHaRC option lights its probes'. The
// tiers differ in CORTAO's samples only:
//   Low:  8, CORTAO's Low.
//   High: 16, as CORTAO's reference passes.
// The GI methods compared, each set whole: every option a method sets is set by all of them, so
// switching between them leaves nothing behind.
void GI1::applyQuality(CapsaicinInternal &capsaicin, uint32_t const quality) noexcept
{
    RenderOptions const defaults {};
    capsaicin.setOption<bool>("gi1_sdf_trace", false);
    for (char const *option : {"gi1_split_rc", "gi1_sparse_rc", "gi1_split_hh1", "gi1_hddagi", "gi1_sdfgi",
             "gi1_sdfgi_legacy", "gi1_screen_cascades", "gi1_rc_fallback", "gi1_disable_specular_materials"})
        capsaicin.setOption<bool>(option, false);
    capsaicin.setOption<bool>("gi1_screen_probes", quality == 3);
    capsaicin.setOption<bool>("gi1_split_ours", quality == 4);
    capsaicin.setOption<bool>("gi1_use_multibounce", true);
    capsaicin.setOption<uint32_t>("gi1_reflection_reblur", 0u);
    if (quality <= 1)
    {
        // Stock GI-1: its screen probes, lit from its hash grid or SHaRC, its own denoiser.
        capsaicin.setOption<uint32_t>("gi1_nrd", 0u);
        capsaicin.setOption<bool>("gi1_sharc", quality == 1);
        capsaicin.setOption<bool>("gi1_cortao", false);
        capsaicin.setOption<bool>("gi1_hybrid_reflections", defaults.gi1_hybrid_reflections);
        capsaicin.setOption<bool>("gi1_sharc_hits", defaults.gi1_sharc_hits);
        capsaicin.setOption<uint32_t>("gi1_sharc_rate", defaults.gi1_sharc_rate);
        capsaicin.setOption<float>("gi1_sharc_scale", defaults.gi1_sharc_scale);
        return;
    }
    // Our rays, their hits lit directly and from SHaRC's cache (1 in 4 written, coarse cells).
    capsaicin.setOption<uint32_t>("gi1_nrd", quality == 2 ? 1u : 0u);
    capsaicin.setOption<bool>("gi1_sharc", true);
    capsaicin.setOption<uint32_t>("gi1_nrd_cache", 0u);
    capsaicin.setOption<bool>("gi1_nrd_half", true);
    capsaicin.setOption<bool>("gi1_nrd_split", true);
    capsaicin.setOption<bool>("gi1_split_rc", quality == 4);
    // Screen space first for ReBLUR's reflections; GI-1's own reflections for the other two.
    capsaicin.setOption<bool>("gi1_hybrid_reflections", quality == 2);
    capsaicin.setOption<bool>("gi1_sharc_hits", true);
    capsaicin.setOption<uint32_t>("gi1_sharc_rate", 4);
    capsaicin.setOption<float>("gi1_sharc_scale", 16.0F);
    // Full resolution CORTAO for contact detail below the rays, and its bent normal for the
    // diffuse; its samples change every frame and rely on TAA (FSR here) to average them.
    capsaicin.setOption<bool>("gi1_cortao", true);
    capsaicin.setOption<bool>("gi1_cortao_bent", true);
    capsaicin.setOption<bool>("gi1_cortao_probe_ao", false);
    capsaicin.setOption<bool>("taa_enable", true);
    capsaicin.setOption<float>("gi1_cortao_radius", 0.0F);
    capsaicin.setOption<uint32_t>("gi1_cortao_samples", 8u);
}

// The bounce lighting our rays' hits read, the sun, and CORTAO's own passes: before the rays,
// whichever filter (ReBLUR, or GI-1's screen probes) takes them.
void GI1::prepareBounce(CapsaicinInternal &capsaicin) noexcept
{
    if (godotCache())
    {
        TimedSection const timer(*this, "Godot SDFGI");
        renderHDDA(capsaicin, uint2(0));
    }
    if (probesCache())
    {
        // The sun, found in the environment map each frame, as the light AC Shadows has.
        if (!gi_sun_) gi_sun_ = gfxCreateBuffer<float4>(gfx_, 3);
        gfxProgramSetParameter(gfx_, gi1_program_, "g_GISun", gi_sun_);
        if (options_.gi1_sun)
        {
            gfxCommandBindKernel(gfx_, gi_sun_extract_);
            gfxCommandDispatch(gfx_, 1, 1, 1);
        }
        if (sharcHits()) sharcCache(); // the probe rays write their hits into it
        renderProbes(capsaicin);
    }
    else
        releaseProbes();
    // CORTAO's own passes first: the lighting below reads its bent normal.
    if (options_.gi1_cortao)
        renderCortao(capsaicin, false);
    else
    {
        gfxProgramSetParameter(gfx_, gi1_program_, "g_CortaoBent", irradiance_buffer_); // unread
        gfxProgramSetParameter(gfx_, gi1_program_, "g_UseCortaoBent", 0u);
    }
}

void GI1::render(CapsaicinInternal &capsaicin) noexcept
{
    dims_ = capsaicin.getRenderDimensions();
    if (uint32_t const quality = capsaicin.getOption<uint32_t>("gi1_quality"); quality != applied_quality_)
    {
        applied_quality_ = quality;
        if (applied_quality_ < 5) applyQuality(capsaicin, applied_quality_);
    }
    RenderOptions const options            = convertOptions(capsaicin.getOptions());
    auto                light_sampler      = capsaicin.getComponent<LightSamplerGridStream>();
    auto                brdf_lut           = capsaicin.getComponent<BrdfLut>();
    auto                prefilter_ibl      = capsaicin.getComponent<PrefilterIBL>();
    auto                blue_noise_sampler = capsaicin.getComponent<BlueNoiseSampler>();
    auto const          rng                = capsaicin.getComponent<RandomNumberGenerator>();

    // The mirror test is shown through the Reflection debug view.
    if (bool const mirror = options.gi1_mirror != 0; mirror != mirror_shown_)
    {
        if (mirror) capsaicin.setDebugView("Reflection");
        else if (capsaicin.getCurrentDebugView() == "Reflection") capsaicin.setDebugView("None");
        mirror_shown_ = mirror;
    }
    auto const debug_view = capsaicin.getCurrentDebugView();
    bool const needs_debug_view =
        debug_view != debug_view_
        && ((debug_view_.starts_with("HashGridCache_") && !debug_view.starts_with("HashGridCache_"))
            || (!debug_view_.starts_with("HashGridCache_") && debug_view.starts_with("HashGridCache_")));

    bool const sw_changed = options.gi1_sdfgi_legacy != options_.gi1_sdfgi_legacy ||
        options.gi1_godot45 != options_.gi1_godot45 ||
        options.gi1_sdfgi_occlusion != options_.gi1_sdfgi_occlusion ||
        options.gi1_sdfgi != options_.gi1_sdfgi ||
        options.gi1_hddagi != options_.gi1_hddagi ||
        options.gi1_hh1_reflections != options_.gi1_hh1_reflections ||
        options.gi1_split_hh1 != options_.gi1_split_hh1 ||
        (options.gi1_split_rc && options.gi1_split_stride != options_.gi1_split_stride) ||
        options.gi1_split_stabilize != options_.gi1_split_stabilize ||
        (options.gi1_split_cm1 > 0.0F) != (options_.gi1_split_cm1 > 0.0F) ||
        options.gi1_split_cm1_mode != options_.gi1_split_cm1_mode ||
        options.gi1_split_specular != options_.gi1_split_specular ||
        options.gi1_mirror != options_.gi1_mirror ||
        options.gi1_hybrid_cones != options_.gi1_hybrid_cones ||
        (options.gi1_split_budget != 0) != (options_.gi1_split_budget != 0) ||
        options.gi1_split_adaptive != options_.gi1_split_adaptive ||
        options.gi1_hybrid_reflections != options_.gi1_hybrid_reflections ||
        options.gi1_reflection_reblur != options_.gi1_reflection_reblur ||
        options.gi1_split_gather != options_.gi1_split_gather ||
        options.gi1_split_rc != options_.gi1_split_rc ||
        options.gi1_sparse_rc != options_.gi1_sparse_rc ||
        options.gi1_nrd != options_.gi1_nrd || options.gi1_nrd_half != options_.gi1_nrd_half ||
        options.gi1_screen_probes != options_.gi1_screen_probes ||
        options.gi1_split_ours != options_.gi1_split_ours ||
        options.gi1_nrd_split != options_.gi1_nrd_split || options.gi1_sharc_hits != options_.gi1_sharc_hits ||
        options.gi1_cortao != options_.gi1_cortao ||
        options.gi1_nrd_cache != options_.gi1_nrd_cache || options.gi1_sun != options_.gi1_sun ||
        options.gi1_sharc != options_.gi1_sharc ||
        (options.gi1_sharc && (options.gi1_use_direct_lighting != options_.gi1_use_direct_lighting ||
            options.gi1_disable_albedo_textures != options_.gi1_disable_albedo_textures)) ||
        options.gi1_rc_stride != options_.gi1_rc_stride ||
        options.gi1_rc_share != options_.gi1_rc_share ||
        options.gi1_rc_fallback != options_.gi1_rc_fallback || options.gi1_brix_accel != options_.gi1_brix_accel || options.gi1_brix_mode != options_.gi1_brix_mode || options.gi1_brixelizer != options_.gi1_brixelizer || options.gi1_tinybvh != options_.gi1_tinybvh || options.gi1_software_trace != options_.gi1_software_trace || options.gi1_sdf_trace != options_.gi1_sdf_trace;
    bool const needs_recompile = sw_changed ||
        options.gi1_use_resampling != options_.gi1_use_resampling
        || options.gi1_disable_alpha_testing != options_.gi1_disable_alpha_testing
        || options.gi1_disable_specular_materials != options_.gi1_disable_specular_materials
        || options.gi1_use_multibounce != options_.gi1_use_multibounce
        || light_sampler->needsRecompile(capsaicin) || needs_debug_view
        || options_.gi1_use_dxr10 != options.gi1_use_dxr10
        || options_.gi1_hash_grid_cache_debug_stats != options.gi1_hash_grid_cache_debug_stats;

    bool const trace_changed = sw_changed || options.gi1_hdda_cell != options_.gi1_hdda_cell || options.gi1_split_spacing != options_.gi1_split_spacing ||
        (options.gi1_split_rc && options.gi1_use_direct_lighting != options_.gi1_use_direct_lighting) || options.gi1_screen_cascades != options_.gi1_screen_cascades || options.gi1_nrd_cache != options_.gi1_nrd_cache;
    if (trace_changed)
    {
        releaseCascades();
        for (auto &mask : screen_probes_.probe_mask_buffers_)
        {
            gfxDestroyTexture(gfx_, mask);
            mask = {};
        }
    }
    bool const needs_hash_grid_clear = trace_changed ||
        options_.gi1_hash_grid_cache_cell_size != options.gi1_hash_grid_cache_cell_size
        || options_.gi1_hash_grid_cache_min_cell_size != options.gi1_hash_grid_cache_min_cell_size
        || options_.gi1_hash_grid_cache_debug_mip_level != options.gi1_hash_grid_cache_debug_mip_level
        || options_.gi1_hash_grid_cache_debug_propagate != options.gi1_hash_grid_cache_debug_propagate
        || options_.gi1_use_multibounce != options.gi1_use_multibounce || capsaicin.getFrameIndex() == 0;

    options_    = options;
    debug_view_ = debug_view;

    if (needs_recompile)
    {
        terminate();
        init(capsaicin);
    }

    if (needs_debug_view)
    {
        gfxDestroyKernel(gfx_, debug_screen_probes_kernel_);
        gfxDestroyKernel(gfx_, debug_hash_grid_cells_kernel_);
        gfxDestroyKernel(gfx_, debug_reflection_kernel_);

        GfxDrawState const debug_screen_probes_draw_state;
        gfxDrawStateSetColorTarget(
            debug_screen_probes_draw_state, 0, capsaicin.getSharedTexture("Debug").getFormat());

        GfxDrawState const debug_hash_grid_cells_draw_state;
        gfxDrawStateSetColorTarget(
            debug_hash_grid_cells_draw_state, 0, capsaicin.getSharedTexture("Debug").getFormat());
        gfxDrawStateSetDepthStencilTarget(debug_hash_grid_cells_draw_state, depth_buffer_.getFormat());
        gfxDrawStateSetCullMode(debug_hash_grid_cells_draw_state, D3D12_CULL_MODE_NONE);
        gfxDrawStateSetDepthFunction(debug_hash_grid_cells_draw_state, D3D12_COMPARISON_FUNC_GREATER);

        GfxDrawState const debug_reflection_draw_state;
        gfxDrawStateSetColorTarget(
            debug_reflection_draw_state, 0, capsaicin.getSharedTexture("Debug").getFormat());

        debug_screen_probes_kernel_ =
            gfxCreateGraphicsKernel(gfx_, gi1_program_, debug_screen_probes_draw_state, "DebugScreenProbes");
        debug_hash_grid_cells_kernel_ = gfxCreateGraphicsKernel(
            gfx_, gi1_program_, debug_hash_grid_cells_draw_state, "DebugHashGridCells");
        debug_reflection_kernel_ =
            gfxCreateGraphicsKernel(gfx_, gi1_program_, debug_reflection_draw_state, "DebugReflection");
    }

#ifdef GI1_BRIXELIZER_SDK
    if (options_.gi1_brixelizer && !updateBrixelizer(capsaicin))
    {
        capsaicin.setOption<bool>("gi1_brixelizer",false);
        if (options_.gi1_rc_fallback) capsaicin.setOption<uint32_t>("gi1_rc_fallback",0);
        return;
    }
#endif
#ifdef GI1_SW
    if (options_.gi1_software_trace && ((!options_.gi1_brixelizer && !options_.gi1_sdf_trace) || options_.gi1_tinybvh))
        updateSoftwareTree(capsaicin);
#endif
    // Clear the hash-grid cache if user's changed the cell size
    if (needs_hash_grid_clear)
    {
        clearHashGridCache(); // clear the radiance cache
    }

    // Ensure our scratch memory is allocated
    screen_probes_.ensureMemoryIsAllocated(capsaicin);
    hash_grid_cache_.ensureMemoryIsAllocated(options_, debug_view_);
    world_space_restir_.ensureMemoryIsAllocated();
    glossy_reflections_.ensureMemoryIsAllocated(capsaicin);
    gi_denoiser_.ensureMemoryIsAllocated(capsaicin);

    if (capsaicin.getRenderDimensionsUpdated())
    {
        depth_buffer_      = capsaicin.resizeRenderTexture(depth_buffer_);
        irradiance_buffer_ = capsaicin.resizeRenderTexture(irradiance_buffer_);

        gfxFinish(gfx_);
    }

    // Allocate and populate our constant data
    GfxBuffer const gi1_constants             = capsaicin.allocateConstantBuffer<GI1Constants>(1);
    GfxBuffer const screen_probes_constants   = capsaicin.allocateConstantBuffer<ScreenProbesConstants>(1);
    GfxBuffer const hash_grid_cache_constants = capsaicin.allocateConstantBuffer<HashGridCacheConstants>(1);
    GfxBuffer const world_space_restir_constants =
        capsaicin.allocateConstantBuffer<WorldSpaceReSTIRConstants>(1);
    GfxBuffer const glossy_reflections_constants =
        capsaicin.allocateConstantBuffer<GlossyReflectionsConstants>(1);

    GI1Constants gi_constant_data   = {};
    auto const  &camera_matrices    = capsaicin.getCameraMatrices(capsaicin.getOption<bool>("taa_enable"));
    gi_constant_data.view_proj      = camera_matrices.view_projection;
    gi_constant_data.view_proj_prev = camera_matrices.view_projection_prev;
    gi_constant_data.view_proj_inv  = camera_matrices.inv_view_projection;
    gi_constant_data.view_proj_inv_prev = camera_matrices.inv_view_projection_prev;
    gi_constant_data.reprojection       = camera_matrices.reprojection;
    if (options.gi1_use_dxr10)
    {
        gfxSbtGetGpuVirtualAddressRangeAndStride(gfx_, sbt_,
            reinterpret_cast<D3D12_GPU_VIRTUAL_ADDRESS_RANGE *>(
                &gi_constant_data.ray_generation_shader_record),
            reinterpret_cast<D3D12_GPU_VIRTUAL_ADDRESS_RANGE_AND_STRIDE *>(
                &gi_constant_data.miss_shader_table),
            reinterpret_cast<D3D12_GPU_VIRTUAL_ADDRESS_RANGE_AND_STRIDE *>(&gi_constant_data.hit_group_table),
            reinterpret_cast<D3D12_GPU_VIRTUAL_ADDRESS_RANGE_AND_STRIDE *>(
                &gi_constant_data.callable_shader_table));
    }

    gfxBufferGetData<GI1Constants>(gfx_, gi1_constants)[0] = gi_constant_data;

    auto const            render_dimensions           = capsaicin.getRenderDimensions();
    ScreenProbesConstants screen_probes_constant_data = {};
    auto const           &camera                      = capsaicin.getCamera();
    screen_probes_constant_data.cell_size =
        tanf(camera.fovY * ScreenProbes::probe_size_
             * GFX_MAX(1.0F / static_cast<float>(render_dimensions.y),
                 static_cast<float>(render_dimensions.y)
                     / static_cast<float>(render_dimensions.x * render_dimensions.x)));
    screen_probes_constant_data.probe_size            = ScreenProbes::probe_size_;
    screen_probes_constant_data.probe_count           = screen_probes_.probe_count_;
    screen_probes_constant_data.probe_mask_mip_count  = screen_probes_.probe_mask_buffers_->getMipLevels();
    screen_probes_constant_data.probe_spawn_tile_size = ScreenProbes::probe_spawn_tile_size_;
    screen_probes_constant_data.debug_mode            = SCREENPROBES_DEBUG_RADIANCE;
    if (debug_view_ == "RadianceCachePerDirection")
    {
        screen_probes_constant_data.debug_mode = SCREENPROBES_DEBUG_RADIANCE_PER_DIRECTION;
    }
    gfxBufferGetData<ScreenProbesConstants>(gfx_, screen_probes_constants)[0] = screen_probes_constant_data;

    uint32_t const         frame_index = capsaicin.getFrameIndex();
    float const            cell_size   = tanf(camera.fovY * options_.gi1_hash_grid_cache_cell_size
                                              * GFX_MAX(1.0F / static_cast<float>(render_dimensions.y),
                                                  static_cast<float>(render_dimensions.y)
                                                      / static_cast<float>(render_dimensions.x * render_dimensions.x)));
    HashGridCacheConstants hash_grid_cache_constant_data = {};
    hash_grid_cache_constant_data.cell_size              = cell_size;
    hash_grid_cache_constant_data.min_cell_size          = options_.gi1_hash_grid_cache_min_cell_size;
    hash_grid_cache_constant_data.tile_size =
        cell_size * static_cast<float>(options_.gi1_hash_grid_cache_tile_cell_ratio);
    hash_grid_cache_constant_data.tile_cell_ratio =
        static_cast<float>(options_.gi1_hash_grid_cache_tile_cell_ratio);
    hash_grid_cache_constant_data.num_buckets                 = hash_grid_cache_.num_buckets_;
    hash_grid_cache_constant_data.num_cells                   = hash_grid_cache_.num_cells_;
    hash_grid_cache_constant_data.num_tiles                   = hash_grid_cache_.num_tiles_;
    hash_grid_cache_constant_data.num_tiles_per_bucket        = hash_grid_cache_.num_tiles_per_bucket_;
    hash_grid_cache_constant_data.size_tile_mip0              = hash_grid_cache_.size_tile_mip0_;
    hash_grid_cache_constant_data.size_tile_mip1              = hash_grid_cache_.size_tile_mip1_;
    hash_grid_cache_constant_data.size_tile_mip2              = hash_grid_cache_.size_tile_mip2_;
    hash_grid_cache_constant_data.size_tile_mip3              = hash_grid_cache_.size_tile_mip3_;
    hash_grid_cache_constant_data.num_cells_per_tile_mip0     = hash_grid_cache_.num_cells_per_tile_mip0_;
    hash_grid_cache_constant_data.num_cells_per_tile_mip1     = hash_grid_cache_.num_cells_per_tile_mip1_;
    hash_grid_cache_constant_data.num_cells_per_tile_mip2     = hash_grid_cache_.num_cells_per_tile_mip2_;
    hash_grid_cache_constant_data.num_cells_per_tile_mip3     = hash_grid_cache_.num_cells_per_tile_mip3_;
    hash_grid_cache_constant_data.num_cells_per_tile          = hash_grid_cache_.num_cells_per_tile_;
    hash_grid_cache_constant_data.first_cell_offset_tile_mip0 = hash_grid_cache_.first_cell_offset_tile_mip0_;
    hash_grid_cache_constant_data.first_cell_offset_tile_mip1 = hash_grid_cache_.first_cell_offset_tile_mip1_;
    hash_grid_cache_constant_data.first_cell_offset_tile_mip2 = hash_grid_cache_.first_cell_offset_tile_mip2_;
    hash_grid_cache_constant_data.first_cell_offset_tile_mip3 = hash_grid_cache_.first_cell_offset_tile_mip3_;
    hash_grid_cache_constant_data.buffer_ping_pong = hash_grid_cache_.radiance_cache_hash_buffer_ping_pong_;
    hash_grid_cache_constant_data.max_sample_count = options_.gi1_hash_grid_cache_max_sample_count;
    hash_grid_cache_constant_data.discard_multibounce_ray_probability =
        options_.gi1_hash_grid_cache_discard_multibounce_ray_probability;
    hash_grid_cache_constant_data.max_multibounce_sample_count =
        options_.gi1_hash_grid_cache_max_multibounce_sample_count;
    hash_grid_cache_constant_data.debug_mip_level      = options_.gi1_hash_grid_cache_debug_mip_level;
    hash_grid_cache_constant_data.debug_propagate      = options_.gi1_hash_grid_cache_debug_propagate ? 1 : 0;
    hash_grid_cache_constant_data.debug_max_cell_decay = options_.gi1_hash_grid_cache_debug_max_cell_decay;
    hash_grid_cache_constant_data.debug_bucket_occupancy_histogram_size =
        hash_grid_cache_.debug_bucket_occupancy_histogram_size_;
    hash_grid_cache_constant_data.debug_bucket_overflow_histogram_size =
        hash_grid_cache_.debug_bucket_overflow_histogram_size_;
    hash_grid_cache_constant_data.debug_mode = HASHGRIDCACHE_DEBUG_RADIANCE;
    if (debug_view_ == "HashGridCache_RadianceSampleCount")
    {
        hash_grid_cache_constant_data.debug_mode = HASHGRIDCACHE_DEBUG_RADIANCE_SAMPLE_COUNT;
    }
    else if (debug_view_ == "HashGridCache_FilteredRadiance")
    {
        hash_grid_cache_constant_data.debug_mode = HASHGRIDCACHE_DEBUG_FILTERED_RADIANCE;
    }
    else if (debug_view_ == "HashGridCache_FilteredGain")
    {
        hash_grid_cache_constant_data.debug_mode = HASHGRIDCACHE_DEBUG_FILTERING_GAIN;
    }
    else if (debug_view_ == "HashGridCache_FilteredSampleCount")
    {
        hash_grid_cache_constant_data.debug_mode = HASHGRIDCACHE_DEBUG_FILTERED_SAMPLE_COUNT;
    }
    else if (debug_view_ == "HashGridCache_FilteredMipLevel")
    {
        hash_grid_cache_constant_data.debug_mode = HASHGRIDCACHE_DEBUG_FILTERED_MIP_LEVEL;
    }
    else if (debug_view_ == "HashGridCache_Occupancy")
    {
        hash_grid_cache_constant_data.debug_mode = HASHGRIDCACHE_DEBUG_TILE_OCCUPANCY;
    }
    if (debug_view_.starts_with("HashGridCache_Filtered"))
    {
        options_.gi1_hash_grid_cache_debug_mip_level = 0; // Filtering is adaptive...
    }
    if (debug_view_.starts_with("HashGridCache_Filtered") || debug_view_ == "HashGridCache_Occupancy")
    {
        options_.gi1_hash_grid_cache_debug_propagate = false;
    }
    else if (capsaicin.getOption<uint32_t>("gi1_hash_grid_cache_debug_mip_level") > 0)
    {
        options_.gi1_hash_grid_cache_debug_propagate = true;
    }

    gfxBufferGetData<HashGridCacheConstants>(gfx_, hash_grid_cache_constants)[0] =
        hash_grid_cache_constant_data;

    WorldSpaceReSTIRConstants world_space_restir_constant_data = {};
    world_space_restir_constant_data.cell_size =
        tanf(camera.fovY * options_.gi1_reservoir_cache_cell_size
             * GFX_MAX(1.0F / static_cast<float>(render_dimensions.y),
                 static_cast<float>(render_dimensions.y)
                     / static_cast<float>(render_dimensions.x * render_dimensions.x)));
    world_space_restir_constant_data.num_cells            = WorldSpaceReSTIR::kConstant_NumCells;
    world_space_restir_constant_data.num_entries_per_cell = WorldSpaceReSTIR::kConstant_NumEntriesPerCell;
    gfxBufferGetData<WorldSpaceReSTIRConstants>(gfx_, world_space_restir_constants)[0] =
        world_space_restir_constant_data;

    GlossyReflectionsConstants glossy_reflections_constant_data = {};
    glossy_reflections_constant_data.full_res                   = render_dimensions;
    glossy_reflections_constant_data.full_radius =
        static_cast<int32_t>(options.gi1_glossy_reflections_full_radius);
    glossy_reflections_constant_data.half_radius =
        static_cast<int32_t>(options.gi1_glossy_reflections_half_radius);
    glossy_reflections_constant_data.mark_fireflies_half_radius =
        static_cast<int32_t>(options.gi1_glossy_reflections_mark_fireflies_half_radius);
    glossy_reflections_constant_data.mark_fireflies_full_radius =
        static_cast<int32_t>(options.gi1_glossy_reflections_mark_fireflies_full_radius);
    glossy_reflections_constant_data.mark_fireflies_half_low_threshold =
        options.gi1_glossy_reflections_mark_fireflies_half_low_threshold;
    glossy_reflections_constant_data.mark_fireflies_full_low_threshold =
        options.gi1_glossy_reflections_mark_fireflies_full_low_threshold;
    glossy_reflections_constant_data.mark_fireflies_half_high_threshold =
        options.gi1_glossy_reflections_mark_fireflies_half_high_threshold;
    glossy_reflections_constant_data.mark_fireflies_full_high_threshold =
        options.gi1_glossy_reflections_mark_fireflies_full_high_threshold;
    glossy_reflections_constant_data.cleanup_fireflies_half_radius =
        static_cast<int32_t>(options.gi1_glossy_reflections_cleanup_fireflies_half_radius);
    glossy_reflections_constant_data.cleanup_fireflies_full_radius =
        static_cast<int32_t>(options.gi1_glossy_reflections_cleanup_fireflies_full_radius);
    glossy_reflections_constant_data.low_roughness_threshold =
        options.gi1_glossy_reflections_low_roughness_threshold;
    // The Reflection debug view can be created without shader defines.
    // SDFGI provides directional lighting even for fully rough surfaces.
    glossy_reflections_constant_data.high_roughness_threshold =
        options.gi1_sdfgi && !options.gi1_sdfgi_legacy ? 1.0F : options.gi1_glossy_reflections_high_roughness_threshold;
    // Cascade cones take over where the lobe is wide enough for the probe directions.
    if (options.gi1_mirror)
        glossy_reflections_constant_data.high_roughness_threshold = 1.0F;
    else if (options.gi1_split_specular)
        glossy_reflections_constant_data.high_roughness_threshold =
            std::min(glossy_reflections_constant_data.high_roughness_threshold, 0.4F);
    glossy_reflections_constant_data.half_res = options.gi1_glossy_reflections_halfres ? 1 : 0;
    gfxBufferGetData<GlossyReflectionsConstants>(gfx_, glossy_reflections_constants)[0] =
        glossy_reflections_constant_data;

    // Bind the shader parameters
    float const near_far[] = {camera.nearZ, camera.farZ};

    gfxProgramSetParameter(gfx_, gi1_program_, "g_Exposure", capsaicin.getSharedBuffer("Exposure"));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Eye", camera.eye);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_NearFar", near_far);
    GfxBuffer validation;
    bool const compareBricks = options_.gi1_brix_accel && GetEnvironmentVariableA("GI1_VALIDATE_BRICKS", nullptr, 0);
    if (compareBricks || (options_.gi1_software_trace && !options_.gi1_brixelizer && GetEnvironmentVariableA("GI1_VALIDATE_SW", nullptr, 0)))
    {
        validation = gfxCreateBuffer<uint32_t>(gfx_,32);
        gfxCommandClearBuffer(gfx_,validation);
        gfxProgramSetParameter(gfx_,gi1_program_,"g_SWValidation",validation);
    }
    gfxProgramSetParameter(gfx_, gi1_program_, "g_FrameIndex", frame_index);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_PreviousEye", capsaicin.getPrevCamera().eye);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_BufferDimensions", capsaicin.getRenderDimensions());
    // Test hook. GI1_TEST_VIEW=name selects a debug view, so benchmark runs can dump raw buffers.
    char viewText[64] = {};
    if (frame_index == 2 && GetEnvironmentVariableA("GI1_TEST_VIEW", viewText, sizeof(viewText)))
        capsaicin.setDebugView(viewText);
    // Test hook. GI1_TEST_HYBRID=N switches hybrid reflections at frame N, as the menu does.
    char hybridText[16] = {};
    if (GetEnvironmentVariableA("GI1_TEST_HYBRID", hybridText, sizeof(hybridText)) &&
        frame_index == static_cast<uint32_t>(atoi(hybridText)))
        capsaicin.setOption<bool>("gi1_hybrid_reflections", !options.gi1_hybrid_reflections);
    // Test hook. GI1_SPLIT_TEST_FLIP=N turns hit lighting off from frame N to check the response.
    char flipText[16] = {};
    bool const flipped = GetEnvironmentVariableA("GI1_SPLIT_TEST_FLIP", flipText, sizeof(flipText)) &&
        frame_index >= static_cast<uint32_t>(atoi(flipText));
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_UseDirectLighting", options_.gi1_use_direct_lighting && !flipped ? 1 : 0);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_UseTemporalFeedback",
        options_.gi1_use_temporal_feedback ? (options.gi1_use_multibounce ? 0 : 1) : 0);
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_DisableAlbedoTextures", options_.gi1_disable_albedo_textures ? 1 : 0);
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_DepthBuffer", capsaicin.getSharedTexture("VisibilityDepth"));
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_GeometryNormalBuffer", capsaicin.getSharedTexture("GeometryNormal"));
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_ShadingNormalBuffer", capsaicin.getSharedTexture("ShadingNormal"));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_VelocityBuffer", capsaicin.getSharedTexture("Velocity"));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_GradientsBuffer", capsaicin.getSharedTexture("Gradients"));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_RoughnessBuffer", capsaicin.getSharedTexture("Roughness"));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_OcclusionAndBentNormalBuffer",
        capsaicin.getSharedTexture("OcclusionAndBentNormal"));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_NearFieldGlobalIlluminationBuffer",
        capsaicin.getSharedTexture("NearFieldGlobalIllumination"));
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_VisibilityBuffer", capsaicin.getSharedTexture("Visibility"));
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_PreviousDepthBuffer", capsaicin.getSharedTexture("PrevVisibilityDepth"));
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_PreviousNormalBuffer", capsaicin.getSharedTexture("PrevGeometryNormal"));
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_PreviousDetailsBuffer", capsaicin.getSharedTexture("PrevShadingNormal"));
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_PreviousRoughnessBuffer", capsaicin.getSharedTexture("PrevRoughness"));

    blue_noise_sampler->addProgramParameters(capsaicin, gi1_program_);

    brdf_lut->addProgramParameters(capsaicin, gi1_program_);

    rng->addProgramParameters(capsaicin, gi1_program_);

    gfxProgramSetParameter(gfx_, gi1_program_, "g_IndexBuffer", capsaicin.getIndexBuffer());
    gfxProgramSetParameter(gfx_, gi1_program_, "g_VertexBuffer", capsaicin.getVertexBuffer());
    gfxProgramSetParameter(gfx_, gi1_program_, "g_VertexDataIndex", capsaicin.getVertexDataIndex());
    gfxProgramSetParameter(gfx_, gi1_program_, "g_InstanceBuffer", capsaicin.getInstanceBuffer());
    gfxProgramSetParameter(gfx_, gi1_program_, "g_MaterialBuffer", capsaicin.getMaterialBuffer());
    gfxProgramSetParameter(gfx_, gi1_program_, "g_TransformBuffer", capsaicin.getTransformBuffer());

    gfxProgramSetParameter(gfx_, gi1_program_, "g_IrradianceBuffer", irradiance_buffer_);
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_ReflectionBuffer", capsaicin.getSharedTexture("Reflection"));
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_PreviousReflectionBuffer", capsaicin.getSharedTexture("PrevReflection"));

    gfxProgramSetParameter(gfx_, gi1_program_, "g_DrawCommandBuffer", draw_command_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_DispatchCommandBuffer", dispatch_command_buffer_);
    if (options_.gi1_use_dxr10)
    {
        gfxProgramSetParameter(gfx_, gi1_program_, "g_DispatchRaysCommandBuffer", dispatch_command_buffer_);
    }
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_GlobalIlluminationBuffer", capsaicin.getSharedTexture("GlobalIllumination"));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_PrevCombinedIlluminationBuffer",
        capsaicin.getSharedTexture("PrevCombinedIllumination"));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_OcclusionAndBentNormalBuffer",
        capsaicin.getSharedTexture("OcclusionAndBentNormal"));

    gfxProgramSetParameter(gfx_, gi1_program_, "g_Scene", capsaicin.getAccelerationStructure());

    light_sampler->addProgramParameters(capsaicin, gi1_program_);

    gfxProgramSetParameter(gfx_, gi1_program_, "g_EnvironmentBuffer", capsaicin.getEnvironmentBuffer());

    prefilter_ibl->addProgramParameters(capsaicin, gi1_program_);

    auto const &textures = capsaicin.getTextures();
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_TextureMaps", textures.data(), static_cast<uint32_t>(textures.size()));

    gfxProgramSetParameter(gfx_, gi1_program_, "g_NearestSampler", capsaicin.getNearestSampler());
    gfxProgramSetParameter(gfx_, gi1_program_, "g_LinearSampler", capsaicin.getLinearSampler());
    gfxProgramSetParameter(gfx_, gi1_program_, "g_TextureSampler", capsaicin.getLinearSampler());

    gfxProgramSetParameter(gfx_, gi1_program_, "g_GI1Constants", gi1_constants);
    // The field must be current before any software ray, and needs the scene bound above.
    // With Godot's probes the field is built with them, once the light sampler is current.
    if (options_.gi1_sdf_trace && !godotCache()) buildSDFTraceField(capsaicin);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbesConstants", screen_probes_constants);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_HashGridCacheConstants", hash_grid_cache_constants);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_WorldSpaceReSTIRConstants", world_space_restir_constants);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_GlossyReflectionsConstants", glossy_reflections_constants);

    // Bind the screen probes shader parameters
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeMask",
        screen_probes_.probe_mask_buffers_[screen_probes_.probe_buffer_index_]);

    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeBuffer",
        screen_probes_.probe_buffers_[screen_probes_.probe_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeMaskBuffer",
        screen_probes_.probe_mask_buffers_[screen_probes_.probe_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_PreviousProbeBuffer",
        screen_probes_.probe_buffers_[1 - screen_probes_.probe_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_PreviousProbeMaskBuffer",
        screen_probes_.probe_mask_buffers_[1 - screen_probes_.probe_buffer_index_]);

    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeSHBuffer",
        screen_probes_.probe_sh_buffers_[screen_probes_.probe_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_PreviousProbeSHBuffer",
        screen_probes_.probe_sh_buffers_[1 - screen_probes_.probe_buffer_index_]);

    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_ScreenProbes_ProbeSpawnBuffer", screen_probes_.probe_spawn_buffers_[0]);
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_ScreenProbes_ProbeSpawnScanBuffer", screen_probes_.probe_spawn_scan_buffer_);
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_ScreenProbes_ProbeSpawnIndexBuffer", screen_probes_.probe_spawn_index_buffer_);
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_ScreenProbes_ProbeSpawnProbeBuffer", screen_probes_.probe_spawn_probe_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeSpawnSampleBuffer",
        screen_probes_.probe_spawn_sample_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeSpawnRadianceBuffer",
        screen_probes_.probe_spawn_radiance_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_PreviousProbeSpawnBuffer",
        screen_probes_.probe_spawn_buffers_[1]);

    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_ScreenProbes_EmptyTileBuffer", screen_probes_.probe_empty_tile_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_EmptyTileCountBuffer",
        screen_probes_.probe_empty_tile_count_buffer_);
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_ScreenProbes_OverrideTileBuffer", screen_probes_.probe_override_tile_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_OverrideTileCountBuffer",
        screen_probes_.probe_override_tile_count_buffer_);

    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileBuffer", screen_probes_.probe_cached_tile_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileIndexBuffer",
        screen_probes_.probe_cached_tile_index_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileLRUBuffer",
        screen_probes_.probe_cached_tile_lru_buffers_[screen_probes_.probe_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileLRUFlagBuffer",
        screen_probes_.probe_cached_tile_lru_flag_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileLRUCountBuffer",
        screen_probes_.probe_cached_tile_lru_count_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileLRUIndexBuffer",
        screen_probes_.probe_cached_tile_lru_index_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileMRUBuffer",
        screen_probes_.probe_cached_tile_mru_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileMRUCountBuffer",
        screen_probes_.probe_cached_tile_mru_count_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileListBuffer",
        screen_probes_.probe_cached_tile_list_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileListCountBuffer",
        screen_probes_.probe_cached_tile_list_count_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileListIndexBuffer",
        screen_probes_.probe_cached_tile_list_index_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileListElementBuffer",
        screen_probes_.probe_cached_tile_list_element_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeCachedTileListElementCountBuffer",
        screen_probes_.probe_cached_tile_list_element_count_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_PreviousProbeCachedTileLRUBuffer",
        screen_probes_.probe_cached_tile_lru_buffers_[1 - screen_probes_.probe_buffer_index_]);

    // Bind the hash-grid cache shader parameters
    gfxProgramSetParameter(gfx_, gi1_program_, "g_HashGridCache_BuffersFloat",
        hash_grid_cache_.radiance_cache_hash_buffer_float_,
        ARRAYSIZE(hash_grid_cache_.radiance_cache_hash_buffer_float_));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_HashGridCache_BuffersUint",
        hash_grid_cache_.radiance_cache_hash_buffer_uint_,
        ARRAYSIZE(hash_grid_cache_.radiance_cache_hash_buffer_uint_));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_HashGridCache_BuffersUint2",
        hash_grid_cache_.radiance_cache_hash_buffer_uint2_,
        ARRAYSIZE(hash_grid_cache_.radiance_cache_hash_buffer_uint2_));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_HashGridCache_BuffersFloat4",
        hash_grid_cache_.radiance_cache_hash_buffer_float4_,
        ARRAYSIZE(hash_grid_cache_.radiance_cache_hash_buffer_float4_));

    // Bind the world-space ReSTIR shader parameters
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_HashBuffer",
        world_space_restir_
            .reservoir_hash_buffers_[world_space_restir_.reservoir_indirect_sample_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_HashCountBuffer",
        world_space_restir_
            .reservoir_hash_count_buffers_[world_space_restir_.reservoir_indirect_sample_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_HashIndexBuffer",
        world_space_restir_
            .reservoir_hash_index_buffers_[world_space_restir_.reservoir_indirect_sample_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_HashValueBuffer",
        world_space_restir_
            .reservoir_hash_value_buffers_[world_space_restir_.reservoir_indirect_sample_buffer_index_]);
    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_Reservoir_HashListBuffer", world_space_restir_.reservoir_hash_list_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_HashListCountBuffer",
        world_space_restir_.reservoir_hash_list_count_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_PreviousHashBuffer",
        world_space_restir_
            .reservoir_hash_buffers_[1 - world_space_restir_.reservoir_indirect_sample_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_PreviousHashCountBuffer",
        world_space_restir_
            .reservoir_hash_count_buffers_[1 - world_space_restir_.reservoir_indirect_sample_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_PreviousHashIndexBuffer",
        world_space_restir_
            .reservoir_hash_index_buffers_[1 - world_space_restir_.reservoir_indirect_sample_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_PreviousHashValueBuffer",
        world_space_restir_
            .reservoir_hash_value_buffers_[1 - world_space_restir_.reservoir_indirect_sample_buffer_index_]);

    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_IndirectSampleBuffer",
        world_space_restir_.reservoir_indirect_sample_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_IndirectSampleNormalBuffer",
        world_space_restir_.reservoir_indirect_sample_normal_buffers_[world_space_restir_
                .reservoir_indirect_sample_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_IndirectSampleMaterialBuffer",
        world_space_restir_.reservoir_indirect_sample_material_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_IndirectSampleReservoirBuffer",
        world_space_restir_.reservoir_indirect_sample_reservoir_buffers_[world_space_restir_
                .reservoir_indirect_sample_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_PreviousIndirectSampleNormalBuffer",
        world_space_restir_.reservoir_indirect_sample_normal_buffers_
            [1 - world_space_restir_.reservoir_indirect_sample_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_Reservoir_PreviousIndirectSampleReservoirBuffer",
        world_space_restir_.reservoir_indirect_sample_reservoir_buffers_
            [1 - world_space_restir_.reservoir_indirect_sample_buffer_index_]);

    // Bind the glossy reflections shader parameters
    gfxProgramSetParameter(gfx_, gi1_program_, "g_GlossyReflections_TextureFloat",
        glossy_reflections_.texture_float_, ARRAYSIZE(glossy_reflections_.texture_float_));
    gfxProgramSetParameter(gfx_, gi1_program_, "g_GlossyReflections_TextureFloat4",
        glossy_reflections_.texture_float4_, ARRAYSIZE(glossy_reflections_.texture_float4_));

    gfxProgramSetParameter(
        gfx_, gi1_program_, "g_GlossyReflections_RtSampleBuffer", glossy_reflections_.rt_sample_buffer_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_GlossyReflections_RtSampleCountBuffer",
        glossy_reflections_.rt_sample_count_buffer_);

    // Bind the GI denoiser shader parameters
    gfxProgramSetParameter(gfx_, gi1_program_, "g_GIDenoiser_BlurMask", gi_denoiser_.blur_mask_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_GIDenoiser_ColorBuffer",
        gi_denoiser_.color_buffers_[gi_denoiser_.color_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_GIDenoiser_ColorDeltaBuffer",
        gi_denoiser_.color_delta_buffers_[gi_denoiser_.color_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_GIDenoiser_PreviousColorBuffer",
        gi_denoiser_.color_buffers_[1 - gi_denoiser_.color_buffer_index_]);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_GIDenoiser_PreviousColorDeltaBuffer",
        gi_denoiser_.color_delta_buffers_[1 - gi_denoiser_.color_buffer_index_]);

#ifdef GI1_NRD_SDK
    if (options.gi1_nrd)
    {
        light_sampler->update(capsaicin, this);
        prepareBounce(capsaicin);
        if (!renderNrd(capsaicin, needs_hash_grid_clear || needs_recompile))
        {
            GFX_PRINTLN("REBLUR failed, returning to GI-1.");
            capsaicin.setOption<uint32_t>("gi1_nrd", 0u);
            return;
        }
        if (options_.gi1_cortao)
            renderCortao(capsaicin, true);
        if (debug_view_ == "IndirectDiffuse")
            gfxCommandCopyTexture(gfx_, capsaicin.getSharedTexture("IndirectDiffuse"), irradiance_buffer_);
    }
    else
#endif
    {
    // Clear bucket overflow count
    if (options_.gi1_hash_grid_cache_debug_stats)
    {
        TimedSection const timed_section(*this, "ClearBucketOverflowCount");

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, clear_bucket_overflow_count_kernel_);
        uint32_t const  num_groups_x = (hash_grid_cache_.num_buckets_ + num_threads[0] - 1) / num_threads[0];

        gfxCommandBindKernel(gfx_, clear_bucket_overflow_count_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
    }

    if (options.gi1_sharc)
    {
        gfxCommandBindKernel(gfx_, clear_counters_kernel_);
        gfxCommandDispatch(gfx_, 1, 1, 1);
    }
    else // Purge the unused tiles within the native hash-grid cache
    {
        TimedSection const timed_section(*this, "PurgeRadianceCache");

        GfxBuffer const radiance_cache_packed_tile_count_buffer =
            (hash_grid_cache_.radiance_cache_hash_buffer_ping_pong_ != 0
                    ? hash_grid_cache_.radiance_cache_packed_tile_count_buffer0_
                    : hash_grid_cache_.radiance_cache_packed_tile_count_buffer1_);

        uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, purge_tiles_kernel_);
        generateDispatch(radiance_cache_packed_tile_count_buffer, num_threads[0]);

        gfxCommandBindKernel(gfx_, clear_counters_kernel_);
        gfxCommandDispatch(gfx_, 1, 1, 1);
        gfxCommandBindKernel(gfx_, purge_tiles_kernel_);
        gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
    }

    if (options.gi1_hddagi)
    {
        light_sampler->update(capsaicin, this);
        if (options.gi1_godot45)
        {
            TimedSection const timer(*this, "Godot 4.5 SDFGI");
            renderGodot45(capsaicin, render_dimensions);
        }
        else
            renderHDDA(capsaicin, render_dimensions);
    }
    else if (options.gi1_split_rc)
    {
        // Both gathers share the same world-space trace and merge.
        light_sampler->update(capsaicin, this);
        // Native Split RC can accumulate at the same pixel while the camera is still.
        // Compare unjittered matrices so TAA jitter doesn't reset the history.
        auto const &view = capsaicin.getCameraMatrices(false);
        bool const resetSplit = trace_changed || needs_recompile || frame_index == 0 ||
            capsaicin.getRenderDimensionsUpdated();
        // 1 discards the display history, 2 reprojects it because the camera moved.
        bool const moved = view.view_projection != view.view_projection_prev;
        gfxProgramSetParameter(gfx_, gi1_program_, "g_RCReset", resetSplit ? 1U : moved ? 2U : 0U);
        if (options.gi1_split_ours) prepareBounce(capsaicin);
        if (splitSharc())
        {
            // SHaRC's update and resolve before Split RC's rays read it.
            if (sharcCache() || resetSplit)
            {
                gfxCommandClearBuffer(gfx_, sharc_keys_);
                gfxCommandClearBuffer(gfx_, sharc_accum_);
                gfxCommandClearBuffer(gfx_, sharc_data_);
            }
            uint32_t const stride = std::max(options_.gi1_split_stride, 1u);
            uint2 const cells = (render_dimensions + stride - 1u) / stride;
            gfxProgramSetParameter(gfx_, gi1_program_, "g_SplitStride", options_.gi1_split_stride);
            {
                TimedSection const timer(*this, "SHARC Update");
                gfxCommandBindKernel(gfx_, split_sharc_update_);
                gfxCommandDispatch(gfx_, (cells.x + 7) / 8, (cells.y + 7) / 8, 1);
            }
            TimedSection const timer(*this, "SHARC Resolve");
            gfxCommandBindKernel(gfx_, sharc_resolve_);
            gfxCommandDispatch(gfx_, (1u << 21) / 64, 1, 1);
        }
        traceSplit(render_dimensions);
        // GI1_VALIDATE_SPLIT=N logs the counters at frame N. Values below 2 mean frame 32.
        char validateText[16] = {};
        bool const validate = GetEnvironmentVariableA("GI1_VALIDATE_SPLIT", validateText, sizeof(validateText)) != 0;
        uint32_t const validateFrame = atoi(validateText) < 2 ? 32u : static_cast<uint32_t>(atoi(validateText));
        // GI1_VALIDATE_SPLIT=A-B logs every frame in that range.
        char const *rangeEnd = strchr(validateText, '-');
        uint32_t const validateLast = rangeEnd ? static_cast<uint32_t>(atoi(rangeEnd + 1)) : validateFrame;
        if (validate && frame_index >= validateFrame && frame_index <= validateLast)
        {
            auto readback = gfxCreateBuffer<uint32_t>(gfx_, 8, nullptr, kGfxCpuAccess_Read);
            gfxCommandCopyBuffer(gfx_, readback, split_counts_);
            gfxFinish(gfx_);
            auto const *v = gfxBufferGetData<uint32_t>(gfx_, readback);
            if (v)
                GFX_PRINTLN("%s probes %u %u %u %u, rays %u, hash overflows %u, secondary %u, changed %u",
                    options.gi1_sparse_rc ? "Sparse" : "Split", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
            gfxDestroyBuffer(gfx_, readback);
        }
    }
    if (!options.gi1_split_rc || options.gi1_split_gather)
    {
    // Reproject the previous screen probes into the current frame
    {
        TimedSection const timed_section(*this, "ReprojectScreenProbes");

        uint32_t const probe_count[] = {
            (render_dimensions.x + ScreenProbes::probe_size_ - 1) / ScreenProbes::probe_size_,
            (render_dimensions.y + ScreenProbes::probe_size_ - 1) / ScreenProbes::probe_size_};

        uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, reproject_screen_probes_kernel_);
        uint32_t const  num_groups_x =
            (probe_count[0] * ScreenProbes::probe_size_ + num_threads[0] - 1) / num_threads[0];
        uint32_t const num_groups_y =
            (probe_count[1] * ScreenProbes::probe_size_ + num_threads[1] - 1) / num_threads[1];

        gfxCommandBindKernel(gfx_, reproject_screen_probes_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
    }

    // Look up our cached probes into the current view space
    {
        TimedSection const timed_section(*this, "LookupScreenProbes");

        uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, count_screen_probes_kernel_);
        uint32_t const  num_groups_x =
            (screen_probes_.probe_count_[0] * screen_probes_.probe_count_[1] + num_threads[0] - 1)
            / num_threads[0];

        gfxCommandClearBuffer(gfx_, screen_probes_.probe_cached_tile_list_count_buffer_);
        gfxCommandBindKernel(gfx_, count_screen_probes_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
        gfxCommandScanSum(gfx_, kGfxDataType_Uint, screen_probes_.probe_cached_tile_list_index_buffer_,
            screen_probes_.probe_cached_tile_list_count_buffer_);
        generateDispatch(screen_probes_.probe_cached_tile_list_element_count_buffer_,
            *gfxKernelGetNumThreads(gfx_, scatter_screen_probes_kernel_));
        gfxCommandBindKernel(gfx_, scatter_screen_probes_kernel_);
        gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
    }

    // Spawn our new screen probes
    {
        TimedSection const timed_section(*this, "SpawnScreenProbes");

        uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, spawn_screen_probes_kernel_);
        uint32_t const  num_groups_x =
            (screen_probes_.max_probe_spawn_count + num_threads[0] - 1) / num_threads[0];
        GFX_ASSERT(*num_threads == *gfxKernelGetNumThreads(gfx_, compact_screen_probes_kernel_));

        gfxCommandBindKernel(gfx_, spawn_screen_probes_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
        gfxCommandScanSum(gfx_, kGfxDataType_Uint, screen_probes_.probe_spawn_index_buffer_,
            screen_probes_.probe_spawn_scan_buffer_);
        gfxCommandBindKernel(gfx_, compact_screen_probes_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
    }

    // Stochastically patch the overridable tiles using empty ones (a.k.a., adaptive sampling)
    {
        TimedSection const timed_section(*this, "PatchScreenProbes");

        uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, patch_screen_probes_kernel_);
        generateDispatch(screen_probes_.probe_empty_tile_count_buffer_, num_threads[0]);

        gfxCommandBindKernel(gfx_, patch_screen_probes_kernel_);
        gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
    }

    // Importance sample the spawned probes
    {
        TimedSection const timed_section(*this, "SampleScreenProbes");

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, sample_screen_probes_kernel_);
        uint32_t const  num_groups_x = (screen_probes_.max_ray_count + num_threads[0] - 1) / num_threads[0];

        gfxCommandBindKernel(gfx_, sample_screen_probes_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
    }

    if (options.gi1_sharc && !options.gi1_rc_fallback)
    {
        light_sampler->update(capsaicin, this);
        if (options.gi1_screen_probes) prepareBounce(capsaicin);
        traceSharc(needs_hash_grid_clear || needs_recompile, frame_index);
    }
    else if (options.gi1_split_gather)
    {
        TimedSection const timer(*this, "SplitSampleProbes");
        gfxCommandBindKernel(gfx_, split_kernels_[9]);
        gfxCommandDispatch(gfx_, (screen_probes_.max_ray_count + 63) / 64, 1, 1);
    }
    else if (options.gi1_screen_cascades)
    {
        traceCascades(render_dimensions, trace_changed || frame_index == 0);
        if (options.gi1_rc_fallback && frame_index == 32 && GetEnvironmentVariableA("GI1_VALIDATE_RC", nullptr, 0))
        {
            auto readback = gfxCreateBuffer<uint32_t>(gfx_, 1, nullptr, kGfxCpuAccess_Read);
            gfxCommandCopyBuffer(gfx_, readback, rc_count_);
            gfxFinish(gfx_);
            if (auto const *count = gfxBufferGetData<uint32_t>(gfx_, readback))
                GFX_PRINTLN("RC stride %u, primary fallback rays %u, GI-1 sample capacity %u",
                    options.gi1_rc_stride, count[0], screen_probes_.max_ray_count);
            gfxDestroyBuffer(gfx_, readback);
        }
    }
    else
    {
        // Now we go and populate the newly spawned probes
        {
            TimedSection const timed_section(*this, "PopulateScreenProbesCells");

            if (options.gi1_use_dxr10)
            {
                gfxSbtSetShaderGroup(
                    gfx_, sbt_, kGfxShaderGroupType_Raygen, 0, kPopulateScreenProbesRaygenShaderName);
                gfxSbtSetShaderGroup(
                    gfx_, sbt_, kGfxShaderGroupType_Miss, 0, kPopulateScreenProbesMissShaderName);
                for (uint32_t i = 0; i < capsaicin.getRaytracingPrimitiveCount(); i++)
                {
                    gfxSbtSetShaderGroup(gfx_, sbt_, kGfxShaderGroupType_Hit,
                        i * capsaicin.getSbtStrideInEntries(kGfxShaderGroupType_Hit),
                        kPopulateScreenProbesHitGroupName);
                }
                gfxCommandBindKernel(gfx_, populate_screen_probes_kernel_);
                gfxCommandDispatchRays(gfx_, sbt_, screen_probes_.max_ray_count, 1, 1);
            }
            else
            {
                uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, populate_screen_probes_kernel_);
                uint32_t const  num_groups_x =
                    (screen_probes_.max_ray_count + num_threads[0] - 1) / num_threads[0];

                gfxCommandBindKernel(gfx_, populate_screen_probes_kernel_);
                gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
            }
        }

    }
    if (options.gi1_sharc && options.gi1_rc_fallback)
    {
        light_sampler->update(capsaicin, this);
        traceSharc(needs_hash_grid_clear || needs_recompile, frame_index);
    }
    else if (options.gi1_rc_fallback)
    {
        TimedSection const timed_section(*this, "TraceRCFallback");
        generateDispatch(rc_count_, 64);
        gfxCommandBindKernel(gfx_, rc_fallback_);
        gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
    }
    if (!options.gi1_sharc && !options.gi1_split_rc && (!options.gi1_screen_cascades || options.gi1_rc_fallback))
    {
        // Discover indirect cells we need for multibounce
        if (options.gi1_use_multibounce)
        {
            TimedSection const timed_section(*this, "PopulateMultibounceCells");

            if (options.gi1_use_dxr10)
            {
                gfxSbtSetShaderGroup(
                    gfx_, sbt_, kGfxShaderGroupType_Raygen, 0, kPopulateMultibounceCellsRaygenShaderName);
                gfxSbtSetShaderGroup(
                    gfx_, sbt_, kGfxShaderGroupType_Miss, 0, kPopulateMultibounceCellsMissShaderName);
                for (uint32_t i = 0; i < capsaicin.getRaytracingPrimitiveCount(); i++)
                {
                    gfxSbtSetShaderGroup(gfx_, sbt_, kGfxShaderGroupType_Hit,
                        i * capsaicin.getSbtStrideInEntries(kGfxShaderGroupType_Hit),
                        kPopulateMultibounceCellsHitGroupName);
                }

                generateDispatchRays(hash_grid_cache_.radiance_cache_visibility_count_buffer0_);

                gfxCommandBindKernel(gfx_, populate_multibounce_cells_kernel_);
                gfxCommandDispatchRaysIndirect(gfx_, sbt_, dispatch_command_buffer_);
            }
            else
            {
                uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, populate_multibounce_cells_kernel_);
                generateDispatch(hash_grid_cache_.radiance_cache_visibility_count_buffer0_, num_threads[0]);

                gfxCommandBindKernel(gfx_, populate_multibounce_cells_kernel_);
                gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
            }
        }

        // Update light sampling data structure
        {
            light_sampler->update(capsaicin, this);
        }

        // Clear our cache prior to generating new reservoirs
        if (options_.gi1_use_resampling)
        {
            TimedSection const timed_section(*this, "ClearReservoirs");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, clear_reservoirs_kernel_);
            uint32_t const  num_groups_x =
                (WorldSpaceReSTIR::kConstant_NumEntries + num_threads[0] - 1) / num_threads[0];

            gfxCommandBindKernel(gfx_, clear_reservoirs_kernel_);
            gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
        }

        // Generate reservoirs for our secondary hit points
        {
            TimedSection const timed_section(*this, "GenerateReservoirs");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, generate_reservoirs_kernel_);
            generateDispatch(hash_grid_cache_.radiance_cache_visibility_count_buffer0_, num_threads[0]);

            gfxCommandBindKernel(gfx_, generate_reservoirs_kernel_);
            gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
        }

        if (options.gi1_use_multibounce)
        {
            TimedSection const timed_section(*this, "GenerateMultibounceReservoirs");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, generate_multibounce_reservoirs_kernel_);
            generateDispatch(hash_grid_cache_.radiance_cache_visibility_count_buffer1_, num_threads[0]);

            gfxCommandBindKernel(gfx_, generate_multibounce_reservoirs_kernel_);
            gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
        }

        // Compact the reservoir caching structure
        if (options_.gi1_use_resampling)
        {
            TimedSection const timed_section(*this, "CompactReservoirs");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, compact_reservoirs_kernel_);
            generateDispatch(world_space_restir_.reservoir_hash_list_count_buffer_, num_threads[0]);

            gfxCommandScanSum(gfx_, kGfxDataType_Uint,
                world_space_restir_
                    .reservoir_hash_index_buffers_[world_space_restir_.reservoir_indirect_sample_buffer_index_],
                world_space_restir_
                    .reservoir_hash_count_buffers_[world_space_restir_.reservoir_indirect_sample_buffer_index_]);
            gfxCommandBindKernel(gfx_, compact_reservoirs_kernel_);
            gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
        }

        // Perform world-space reservoir reuse if enabled
        if (options_.gi1_use_resampling)
        {
            TimedSection const timed_section(*this, "ResampleReservoirs");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, resample_reservoirs_kernel_);
            generateDispatch(hash_grid_cache_.radiance_cache_visibility_ray_count_buffer_, num_threads[0]);

            gfxCommandBindKernel(gfx_, resample_reservoirs_kernel_);
            gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
        }

        // Populate the cells of our world-space hash-grid radiance cache
        {
            TimedSection const timed_section(*this, "PopulateRadianceCache");

            if (options.gi1_use_dxr10)
            {
                gfxSbtSetShaderGroup(gfx_, sbt_, kGfxShaderGroupType_Raygen, 0, kPopulateCellsRaygenShaderName);
                gfxSbtSetShaderGroup(gfx_, sbt_, kGfxShaderGroupType_Miss, 0, kPopulateCellsMissShaderName);
                for (uint32_t i = 0; i < capsaicin.getRaytracingPrimitiveCount(); i++)
                {
                    gfxSbtSetShaderGroup(gfx_, sbt_, kGfxShaderGroupType_Hit,
                        i * capsaicin.getSbtStrideInEntries(kGfxShaderGroupType_Hit), kPopulateCellsHitGroupName);
                }

                generateDispatchRays(hash_grid_cache_.radiance_cache_visibility_ray_count_buffer_);

                gfxCommandBindKernel(gfx_, populate_cells_kernel_);
                gfxCommandDispatchRaysIndirect(gfx_, sbt_, dispatch_command_buffer_);
            }
            else
            {
                uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, populate_cells_kernel_);
                generateDispatch(hash_grid_cache_.radiance_cache_visibility_ray_count_buffer_, num_threads[0]);

                gfxCommandBindKernel(gfx_, populate_cells_kernel_);
                gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
            }
        }

        // Update our tiles using the result of the raytracing
        {
            TimedSection const timed_section(*this, "UpdateRadianceCache");

            gfxCommandBindKernel(gfx_, generate_update_tiles_dispatch_kernel_);
            gfxCommandDispatch(gfx_, 1, 1, 1);

            gfxCommandBindKernel(gfx_, update_tiles_kernel_);
            gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
        }

        // Resolve bounce 1 cells into first bounce cells using last frame
        if (options.gi1_use_multibounce)
        {
            TimedSection const timed_section(*this, "UpdateMultibounceCells");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, update_multibounce_cells_kernel_);
            generateDispatch(hash_grid_cache_.radiance_cache_visibility_count_buffer1_, num_threads[0]);

            gfxCommandBindKernel(gfx_, update_multibounce_cells_kernel_);
            gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
        }

        // Resolve first bounce cells into screen probes
        {
            TimedSection const timed_section(*this, "ResolveCells");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, resolve_cells_kernel_);
            generateDispatch(options_.gi1_use_multibounce
                                 ? hash_grid_cache_.radiance_cache_resolve_count_buffer_
                                 : hash_grid_cache_.radiance_cache_visibility_ray_count_buffer_,
                num_threads[0]);

            gfxCommandBindKernel(gfx_, resolve_cells_kernel_);
            gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
        }

    }

    if (options.gi1_rc_fallback)
    {
        TimedSection const timed_section(*this, "CombineRCFallback");
        generateDispatch(rc_count_, 64);
        gfxCommandBindKernel(gfx_, rc_combine_);
        gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
    }

    // Blend the new results into the probe grid
    {
        TimedSection const timed_section(*this, "BlendScreenProbes");

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, blend_screen_probes_kernel_);
        uint32_t const  num_groups_x = (screen_probes_.max_ray_count + num_threads[0] - 1) / num_threads[0];

        gfxCommandBindKernel(gfx_, blend_screen_probes_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
        gfxCommandCopyTexture(gfx_, screen_probes_.probe_buffers_[1 - screen_probes_.probe_buffer_index_],
            screen_probes_.probe_buffers_[screen_probes_.probe_buffer_index_]);
    }

    // Re-order the cached probes so the least-recently used entries are evicted first
    {
        TimedSection const timed_section(*this, "ReorderScreenProbes");

        uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, reorder_screen_probes_kernel_);
        uint32_t const  num_groups_x =
            (screen_probes_.probe_count_[0] * screen_probes_.probe_count_[1] + num_threads[0] - 1)
            / num_threads[0];

        gfxCommandScanSum(gfx_, kGfxDataType_Uint, screen_probes_.probe_cached_tile_lru_index_buffer_,
            screen_probes_.probe_cached_tile_lru_flag_buffer_);
        gfxCommandBindKernel(gfx_, reorder_screen_probes_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
    }

    // Filter the probe mask
    {
        TimedSection const timed_section(*this, "FilterProbeMask");

        uint32_t const probe_count[] = {
            (render_dimensions.x + ScreenProbes::probe_size_ - 1) / ScreenProbes::probe_size_,
            (render_dimensions.y + ScreenProbes::probe_size_ - 1) / ScreenProbes::probe_size_};

        uint32_t const *num_threads          = gfxKernelGetNumThreads(gfx_, filter_probe_mask_kernel_);
        uint32_t const  probe_mask_mip_count = gfxCalculateMipCount(probe_count[0], probe_count[1]);

        gfxCommandBindKernel(gfx_, filter_probe_mask_kernel_);

        for (uint32_t i = 1; i < probe_mask_mip_count; ++i)
        {
            gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_InProbeMaskBuffer",
                screen_probes_.probe_mask_buffers_[screen_probes_.probe_buffer_index_], i - 1);
            gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_OutProbeMaskBuffer",
                screen_probes_.probe_mask_buffers_[screen_probes_.probe_buffer_index_], i);

            uint32_t const num_groups_x =
                (GFX_MAX(probe_count[0] >> i, 1U) + num_threads[0] - 1) / num_threads[0];
            uint32_t const num_groups_y =
                (GFX_MAX(probe_count[1] >> i, 1U) + num_threads[1] - 1) / num_threads[1];

            gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
        }
    }

    // Filter the screen probes
    {
        TimedSection const timed_section(*this, "FilterScreenProbes");

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, filter_screen_probes_kernel_);
        uint32_t const  num_groups_x = (screen_probes_.max_ray_count + num_threads[0] - 1) / num_threads[0];

        gfxCommandBindKernel(gfx_, filter_screen_probes_kernel_);

        for (uint32_t i = 0; i < 2; ++i)
        {
            bool const is_first_pass = (i == 0);

            int32_t const blur_direction[] = {is_first_pass ? 1 : 0, is_first_pass ? 0 : 1};

            gfxProgramSetParameter(gfx_, gi1_program_, "g_BlurDirection", blur_direction);

            gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_ProbeBuffer",
                screen_probes_.probe_buffers_[is_first_pass ? 1 - screen_probes_.probe_buffer_index_
                                                            : screen_probes_.probe_buffer_index_]);
            gfxProgramSetParameter(gfx_, gi1_program_, "g_ScreenProbes_PreviousProbeBuffer",
                screen_probes_.probe_buffers_[is_first_pass ? screen_probes_.probe_buffer_index_
                                                            : 1 - screen_probes_.probe_buffer_index_]);

            gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
        }
    }

    // Project the screen probes into SH basis
    {
        TimedSection const timed_section(*this, "ProjectScreenProbes");

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, project_screen_probes_kernel_);
        uint32_t const  num_groups_x = (screen_probes_.max_ray_count + num_threads[0] - 1) / num_threads[0];

        gfxCommandBindKernel(gfx_, project_screen_probes_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
    }

    // Interpolate the screen probes to target resolution
    {
        TimedSection const timed_section(*this, "InterpolateScreenProbes");

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, interpolate_screen_probes_kernel_);
        uint32_t const  num_groups_x = (render_dimensions.x + num_threads[0] - 1) / num_threads[0];
        uint32_t const  num_groups_y = (render_dimensions.y + num_threads[1] - 1) / num_threads[1];

        gfxCommandBindKernel(gfx_, interpolate_screen_probes_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
    }

    }

    if (!options.gi1_hddagi && (!options.gi1_split_hh1 || options.gi1_hh1_reflections) && options.gi1_mirror != 1)
    {
    // Ray traced reflections for surface with roughness under gi1_glossy_reflections_low_roughness_threshold
    if (options_.gi1_disable_specular_materials)
    {
        gfxCommandClearTexture(gfx_, capsaicin.getSharedTexture("Reflection"));
    }
    else
    {
        if (sharc_stats_ && frame_index == 192)
        {
            auto readback = gfxCreateBuffer<uint32_t>(gfx_, 1, nullptr, kGfxCpuAccess_Read);
            gfxCommandCopyBuffer(gfx_, readback, glossy_reflections_.rt_sample_count_buffer_);
            gfxFinish(gfx_);
            if (auto const *v = gfxBufferGetData<uint32_t>(gfx_, readback))
                GFX_PRINTLN("SHARC reflection queue %u", v[0]);
            gfxDestroyBuffer(gfx_, readback);
        }
        if (options.gi1_hybrid_reflections) buildSsrPyramid(capsaicin);
        TimedSection const timed_section(*this, "TraceReflections");

        gfxProgramSetParameter(gfx_, gi1_program_, "g_TextureSampler", capsaicin.getAnisotropicSampler());

        if (options.gi1_use_dxr10)
        {
            gfxSbtSetShaderGroup(
                gfx_, sbt_, kGfxShaderGroupType_Raygen, 0, kTraceReflectionsRaygenShaderName);
            gfxSbtSetShaderGroup(gfx_, sbt_, kGfxShaderGroupType_Miss, 0, kTraceReflectionsMissShaderName);
            for (uint32_t i = 0; i < capsaicin.getRaytracingPrimitiveCount(); i++)
            {
                gfxSbtSetShaderGroup(gfx_, sbt_, kGfxShaderGroupType_Hit,
                    i * capsaicin.getSbtStrideInEntries(kGfxShaderGroupType_Hit),
                    kTraceReflectionsHitGroupName);
            }

            generateDispatchRays(glossy_reflections_.rt_sample_count_buffer_);

            gfxCommandBindKernel(gfx_, trace_reflections_kernel_);
            gfxCommandDispatchRaysIndirect(gfx_, sbt_, dispatch_command_buffer_);
        }
        else
        {
            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, trace_reflections_kernel_);
            generateDispatch(glossy_reflections_.rt_sample_count_buffer_, num_threads[0]);

            gfxCommandBindKernel(gfx_, trace_reflections_kernel_);
            gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
        }

        gfxProgramSetParameter(gfx_, gi1_program_, "g_TextureSampler", capsaicin.getLinearSampler());
    }

    // Mark fireflies
    if (!options_.gi1_disable_specular_materials && options_.gi1_glossy_reflections_cleanup_fireflies)
    {
        TimedSection const timed_section(*this, "MarkFireflies");

        uint32_t const spec_buffer_dimensions[] = {glossy_reflections_.specular_buffer_.getWidth(),
            glossy_reflections_.specular_buffer_.getHeight()};

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, mark_fireflies_kernel_);
        uint32_t const  num_groups_x = (spec_buffer_dimensions[0] + num_threads[0] - 1) / num_threads[0];
        uint32_t const  num_groups_y = (spec_buffer_dimensions[1] + num_threads[1] - 1) / num_threads[1];

        gfxCommandBindKernel(gfx_, mark_fireflies_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
    }

    // Cleanup fireflies from reflections
    if (!options_.gi1_disable_specular_materials && options_.gi1_glossy_reflections_cleanup_fireflies)
    {
        TimedSection const timed_section(*this, "CleanupFireflies");

        uint32_t const gloss_buffer_dimensions[] = {glossy_reflections_.specular_buffer_.getWidth(),
            glossy_reflections_.specular_buffer_.getHeight()};

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, cleanup_fireflies_kernel_);
        uint32_t const  num_groups_x = (gloss_buffer_dimensions[0] + num_threads[0] - 1) / num_threads[0];
        uint32_t const  num_groups_y = (gloss_buffer_dimensions[1] + num_threads[1] - 1) / num_threads[1];

        gfxCommandBindKernel(gfx_, cleanup_fireflies_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
    }

    // Resolve the reflections using the BRDF-based ratio estimator
    if (!options_.gi1_disable_specular_materials && options.gi1_glossy_reflections_denoiser_mode == 0)
    {
        // X
        {
            TimedSection const timed_section(*this, "ResolveReflections Split X");

            GfxKernel const resolve_reflections_kernel_x = resolve_reflections_kernels_[0];

            uint32_t const reflect_buffer_dimensions[] = {glossy_reflections_.reflections_buffer0_.getWidth(),
                glossy_reflections_.reflections_buffer0_.getHeight()};

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, resolve_reflections_kernel_x);
            uint32_t const  num_groups_x =
                (reflect_buffer_dimensions[0] + num_threads[0] - 1) / num_threads[0];
            uint32_t const num_groups_y =
                (reflect_buffer_dimensions[1] + num_threads[1] - 1) / num_threads[1];

            gfxCommandBindKernel(gfx_, resolve_reflections_kernel_x);
            gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
        }

        // Y
        {
            TimedSection const timed_section(*this, "ResolveReflections Split Y");

            GfxKernel const resolve_reflections_kernel_y = resolve_reflections_kernels_[1];

            uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, resolve_reflections_kernel_y);
            uint32_t const  num_groups_x = (render_dimensions.x + num_threads[0] - 1) / num_threads[0];
            uint32_t const  num_groups_y = (render_dimensions.y + num_threads[1] - 1) / num_threads[1];

            gfxCommandBindKernel(gfx_, resolve_reflections_kernel_y);
            gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
        }
    }
    else if (!options_.gi1_disable_specular_materials && options.gi1_glossy_reflections_denoiser_mode == 1)
    {
        constexpr std::string_view section_names[] = {"ResolveReflections Atrous 1",
            "ResolveReflections Atrous 2", "ResolveReflections Atrous 3", "ResolveReflections Atrous 4",
            "ResolveReflections Atrous 5", "ResolveReflections Atrous 6", "ResolveReflections Atrous 7"};
        GFX_ASSERT((options.gi1_glossy_reflections_atrous_pass_count - 1)
                   <= static_cast<int32_t>(std::size(section_names)));

        GfxKernel const atrous_kernels[] = {resolve_reflections_kernels_[2], resolve_reflections_kernels_[3],
            resolve_reflections_kernels_[4]};

        // First
        {
            TimedSection const timed_section(*this, "ResolveReflections Atrous First");

            GfxBuffer const glossy_reflections_atrous_constants =
                capsaicin.allocateConstantBuffer<GlossyReflectionsAtrousConstants>(1);
            GlossyReflectionsAtrousConstants glossy_reflections_atrous_constant_data = {};
            glossy_reflections_atrous_constant_data.ping_pong                        = 0;
            glossy_reflections_atrous_constant_data.full_step                        = 1;
            glossy_reflections_atrous_constant_data.pass_index                       = 0;
            gfxBufferGetData<GlossyReflectionsAtrousConstants>(gfx_, glossy_reflections_atrous_constants)[0] =
                glossy_reflections_atrous_constant_data;
            gfxProgramSetParameter(gfx_, gi1_program_, "g_GlossyReflectionsAtrousConstants",
                glossy_reflections_atrous_constants);

            uint32_t const gloss_buffer_dimensions[] = {glossy_reflections_.reflections_buffer0_.getWidth(),
                glossy_reflections_.reflections_buffer0_.getHeight()};

            uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, atrous_kernels[0]);
            uint32_t const  num_groups_x = (gloss_buffer_dimensions[0] + num_threads[0] - 1) / num_threads[0];
            uint32_t const  num_groups_y = (gloss_buffer_dimensions[1] + num_threads[1] - 1) / num_threads[1];

            gfxCommandBindKernel(gfx_, atrous_kernels[0]);
            gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);

            gfxDestroyBuffer(gfx_, glossy_reflections_atrous_constants);
        }

        for (uint32_t pass_index = 1; pass_index < options.gi1_glossy_reflections_atrous_pass_count - 1;
            ++pass_index)
        {
            // Iter
            {
                TimedSection const timed_section(*this, section_names[pass_index - 1]);

                GfxBuffer const glossy_reflections_atrous_constants =
                    capsaicin.allocateConstantBuffer<GlossyReflectionsAtrousConstants>(1);
                GlossyReflectionsAtrousConstants glossy_reflections_atrous_constant_data = {};
                glossy_reflections_atrous_constant_data.ping_pong =
                    static_cast<int32_t>((pass_index + 1) % 2);
                glossy_reflections_atrous_constant_data.full_step  = 1 << pass_index;
                glossy_reflections_atrous_constant_data.pass_index = static_cast<int32_t>(pass_index);
                gfxBufferGetData<GlossyReflectionsAtrousConstants>(
                    gfx_, glossy_reflections_atrous_constants)[0] = glossy_reflections_atrous_constant_data;
                gfxProgramSetParameter(gfx_, gi1_program_, "g_GlossyReflectionsAtrousConstants",
                    glossy_reflections_atrous_constants);

                uint32_t const refl_buffer_dimensions[] = {
                    glossy_reflections_.reflections_buffer0_.getWidth(),
                    glossy_reflections_.reflections_buffer0_.getHeight()};

                uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, atrous_kernels[1]);
                uint32_t const  num_groups_x =
                    (refl_buffer_dimensions[0] + num_threads[0] - 1) / num_threads[0];
                uint32_t const num_groups_y =
                    (refl_buffer_dimensions[1] + num_threads[1] - 1) / num_threads[1];

                gfxCommandBindKernel(gfx_, atrous_kernels[1]);
                gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);

                gfxDestroyBuffer(gfx_, glossy_reflections_atrous_constants);
            }
        }

        // Last
        {
            TimedSection const timed_section(*this, "ResolveReflections Atrous Last");

            GfxBuffer const glossy_reflections_atrous_constants =
                capsaicin.allocateConstantBuffer<GlossyReflectionsAtrousConstants>(1);
            GlossyReflectionsAtrousConstants glossy_reflections_atrous_constant_data = {};
            uint32_t const pass_index = options.gi1_glossy_reflections_atrous_pass_count - 1;
            glossy_reflections_atrous_constant_data.ping_pong  = static_cast<int32_t>(pass_index) % 2;
            glossy_reflections_atrous_constant_data.full_step  = 1 << pass_index;
            glossy_reflections_atrous_constant_data.pass_index = static_cast<int32_t>(pass_index);
            gfxBufferGetData<GlossyReflectionsAtrousConstants>(gfx_, glossy_reflections_atrous_constants)[0] =
                glossy_reflections_atrous_constant_data;
            gfxProgramSetParameter(gfx_, gi1_program_, "g_GlossyReflectionsAtrousConstants",
                glossy_reflections_atrous_constants);

            uint32_t const gloss_buffer_dimensions[] = {glossy_reflections_.reflections_buffer_.getWidth(),
                glossy_reflections_.reflections_buffer_.getHeight()};

            uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, atrous_kernels[2]);
            uint32_t const  num_groups_x = (gloss_buffer_dimensions[0] + num_threads[0] - 1) / num_threads[0];
            uint32_t const  num_groups_y = (gloss_buffer_dimensions[1] + num_threads[1] - 1) / num_threads[1];

            gfxCommandBindKernel(gfx_, atrous_kernels[2]);
            gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);

            gfxDestroyBuffer(gfx_, glossy_reflections_atrous_constants);
        }

        // Unset deleted buffer
        GfxBuffer const invalid_buffer {};
        gfxProgramSetParameter(gfx_, gi1_program_, "g_GlossyReflectionsAtrousConstants", invalid_buffer);
    }

    // Reproject the previous frame's reflections
    if (!options_.gi1_disable_specular_materials && options.gi1_glossy_reflections_denoiser_mode < 2)
    {
        TimedSection const timed_section(*this, "ReprojectReflections");

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, reproject_reflections_kernel_);
        uint32_t const  num_groups_x = (render_dimensions.x + num_threads[0] - 1) / num_threads[0];
        uint32_t const  num_groups_y = (render_dimensions.y + num_threads[1] - 1) / num_threads[1];

        gfxCommandBindKernel(gfx_, reproject_reflections_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
    }

#ifdef GI1_NRD_SDK
    if (!options_.gi1_disable_specular_materials && options.gi1_reflection_reblur && reblur_kernels_[0] &&
        reblur_kernels_[1])
    {
        if (!renderReblurReflections(capsaicin, needs_recompile))
        {
            GFX_PRINTLN("ReBLUR reflections failed, returning to the GI-1 denoiser.");
            capsaicin.setOption<uint32_t>("gi1_reflection_reblur", 0u);
        }
    }
    else
#endif
    // No denoiser
    if (!options_.gi1_disable_specular_materials && options.gi1_glossy_reflections_denoiser_mode == 2)
    {
        TimedSection const timed_section(*this, "NoDenoiserReflections");

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, no_denoiser_reflections_kernel_);
        uint32_t const  num_groups_x = (render_dimensions.x + num_threads[0] - 1) / num_threads[0];
        uint32_t const  num_groups_y = (render_dimensions.y + num_threads[1] - 1) / num_threads[1];

        gfxCommandBindKernel(gfx_, no_denoiser_reflections_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
    }

    } // Native reflections. HH1 resolves glossy from C0, cone specular from all cascades.

    if (!options.gi1_split_rc || options.gi1_split_gather)
    {
    // Reproject the previous frame's global illumination
    {
        TimedSection const timed_section(*this, "ReprojectGI");

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, reproject_gi_kernel_);
        uint32_t const  num_groups_x = (render_dimensions.x + num_threads[0] - 1) / num_threads[0];
        uint32_t const  num_groups_y = (render_dimensions.y + num_threads[1] - 1) / num_threads[1];

        gfxProgramSetParameter(gfx_, gi1_program_, "g_GIDenoiser_ColorBuffer",
            gi_denoiser_.color_buffers_[gi_denoiser_.color_buffer_index_]);
        gfxProgramSetParameter(gfx_, gi1_program_, "g_GIDenoiser_PreviousColorBuffer",
            gi_denoiser_.color_buffers_[1 - gi_denoiser_.color_buffer_index_]);

        gfxCommandBindKernel(gfx_, reproject_gi_kernel_);
        gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
    }

    // And blur our disocclusions
    {
        TimedSection const timed_section(*this, "FilterGI");

        uint32_t const *num_threads  = gfxKernelGetNumThreads(gfx_, filter_gi_kernel_);
        uint32_t const  num_groups_x = (render_dimensions.x + num_threads[0] - 1) / num_threads[0];
        uint32_t const  num_groups_y = (render_dimensions.y + num_threads[1] - 1) / num_threads[1];

        gfxCommandBindKernel(gfx_, filter_gi_kernel_);

        for (uint32_t i = 0; i < 2; ++i)
        {
            bool const is_first_pass = (i == 0);

            int32_t const blur_direction[] = {is_first_pass ? 1 : 0, is_first_pass ? 0 : 1};

            gfxProgramSetParameter(gfx_, gi1_program_, "g_BlurDirection", blur_direction);

            gfxProgramSetParameter(gfx_, gi1_program_, "g_GIDenoiser_ColorBuffer",
                gi_denoiser_.color_buffers_[is_first_pass ? 1 - gi_denoiser_.color_buffer_index_
                                                          : gi_denoiser_.color_buffer_index_]);
            gfxProgramSetParameter(gfx_, gi1_program_, "g_GIDenoiser_PreviousColorBuffer",
                gi_denoiser_.color_buffers_[is_first_pass ? gi_denoiser_.color_buffer_index_
                                                          : 1 - gi_denoiser_.color_buffer_index_]);
            gfxProgramSetParameter(gfx_, gi1_program_, "g_IrradianceBuffer", irradiance_buffer_);

            gfxCommandDispatch(gfx_, num_groups_x, num_groups_y, 1);
        }
    }

    gfxProgramSetParameter(gfx_, gi1_program_, "g_IrradianceBuffer", irradiance_buffer_);

    }
    // GI-1's screen probes in our pipeline: CORTAO over their filtered gather.
    // GI-1's screen probes or Split RC in our pipeline: CORTAO's occlusion over their filtered
    // gather only if asked; their rays already hold the contact occlusion.
    if ((options.gi1_screen_probes || options.gi1_split_ours) && options.gi1_cortao && options.gi1_cortao_probe_ao)
        renderCortao(capsaicin, true);
    if (!oursHits()) releaseProbes();

    }

    // Finally, we can resolve the filtered lighting with the per-pixel material details
    {
        gfxProgramSetParameter(gfx_, gi1_program_, "g_TextureSampler", capsaicin.getAnisotropicSampler());

        TimedSection const timed_section(*this, "ResolveGI1");

        gfxCommandBindColorTarget(gfx_, 0, capsaicin.getSharedTexture("GlobalIllumination"));
        gfxCommandBindKernel(gfx_, resolve_gi1_kernel_);
        gfxCommandDraw(gfx_, 3);
    }

    // Debug hash grid cache bucket occupancy (as histogram)
    if (options_.gi1_hash_grid_cache_debug_stats)
    {
        auto &free_bucket_count          = hash_grid_cache_.debug_free_bucket_count_;
        auto &used_bucket_count          = hash_grid_cache_.debug_used_bucket_count_;
        auto &bucket_occupancy_histogram = hash_grid_cache_.debug_bucket_occupancy_histogram_;
        auto &bucket_overflow_histogram  = hash_grid_cache_.debug_bucket_overflow_histogram_;

        // Build histogram
        {
            TimedSection const timed_section(*this, "ClearBucketOccupancy");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, clear_bucket_occupancy_kernel_);
            uint32_t const  num_groups_x =
                (hash_grid_cache_.debug_bucket_occupancy_histogram_size_ + num_threads[0] - 1)
                / num_threads[0];

            gfxCommandBindKernel(gfx_, clear_bucket_occupancy_kernel_);
            gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
        }
        {
            TimedSection const timed_section(*this, "ClearBucketOverflow");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, clear_bucket_overflow_kernel_);
            uint32_t const  num_groups_x =
                (hash_grid_cache_.debug_bucket_overflow_histogram_size_ + num_threads[0] - 1)
                / num_threads[0];

            gfxCommandBindKernel(gfx_, clear_bucket_overflow_kernel_);
            gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
        }
        {
            TimedSection const timed_section(*this, "BuildBucketStats");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, build_bucket_stats_kernel_);
            uint32_t const  num_groups_x =
                (hash_grid_cache_.num_buckets_ + num_threads[0] - 1) / num_threads[0];

            gfxCommandBindKernel(gfx_, build_bucket_stats_kernel_);
            gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
        }
        {
            TimedSection const timed_section(*this, "FormatBucketOccupancy");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, format_bucket_occupancy_kernel_);
            uint32_t const  num_groups_x =
                (hash_grid_cache_.debug_bucket_occupancy_histogram_size_ + num_threads[0] - 1)
                / num_threads[0];

            gfxCommandBindKernel(gfx_, format_bucket_occupancy_kernel_);
            gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
        }
        {
            TimedSection const timed_section(*this, "FormatBucketOverflow");

            uint32_t const *num_threads = gfxKernelGetNumThreads(gfx_, format_bucket_overflow_kernel_);
            uint32_t const  num_groups_x =
                (hash_grid_cache_.debug_bucket_overflow_histogram_size_ + num_threads[0] - 1)
                / num_threads[0];

            gfxCommandBindKernel(gfx_, format_bucket_overflow_kernel_);
            gfxCommandDispatch(gfx_, num_groups_x, 1, 1);
        }

        // Copy stats buffer for delayed read-back
        {
            TimedSection const timed_section(*this, "CopyBucketStats");

            uint32_t const copy_index = (frame_index + 0) % kGfxConstant_BackBufferCount;

            GfxBuffer const destination_buffer =
                hash_grid_cache_.radiance_cache_debug_stats_readback_buffers_[copy_index];
            gfxCommandCopyBuffer(
                gfx_, destination_buffer, hash_grid_cache_.radiance_cache_debug_stats_buffer_);

            GFX_ASSERT(!hash_grid_cache_.radiance_cache_debug_stats_readback_is_pending_[copy_index]);
            hash_grid_cache_.radiance_cache_debug_stats_readback_is_pending_[copy_index] = true;
        }

        // Read-back stats
        if (uint32_t const readback_index = (frame_index + 1) % kGfxConstant_BackBufferCount;
            hash_grid_cache_.radiance_cache_debug_stats_readback_is_pending_[readback_index])
        {
            GfxBuffer const readback_buffer =
                hash_grid_cache_.radiance_cache_debug_stats_readback_buffers_[readback_index];

            bucket_occupancy_histogram.resize(hash_grid_cache_.debug_bucket_occupancy_histogram_size_);
            bucket_overflow_histogram.resize(hash_grid_cache_.debug_bucket_overflow_histogram_size_);

            float const *formatted_data = static_cast<float *>(gfxBufferGetData(gfx_, readback_buffer));
            float const *formatted_data_cursor = formatted_data;

            free_bucket_count = formatted_data_cursor[0];
            used_bucket_count = formatted_data_cursor[1];
            formatted_data_cursor += 2;

            std::copy_n(
                formatted_data_cursor, bucket_occupancy_histogram.size(), bucket_occupancy_histogram.begin());
            formatted_data_cursor += bucket_occupancy_histogram.size();

            std::copy_n(
                formatted_data_cursor, bucket_overflow_histogram.size(), bucket_overflow_histogram.begin());

            hash_grid_cache_.radiance_cache_debug_stats_readback_is_pending_[readback_index] = false;
        }
        else
        {
            free_bucket_count = 0;
            used_bucket_count = 0;
            bucket_occupancy_histogram.clear();
            bucket_overflow_histogram.clear();
        }
    }

    // Debug the screen-space radiance cache if asked to do so
    if (debug_view_.starts_with("RadianceCache"))
    {
        TimedSection const timed_section(*this, "DebugScreenProbes");

        gfxCommandBindColorTarget(gfx_, 0, capsaicin.getSharedTexture("Debug"));
        gfxCommandBindKernel(gfx_, debug_screen_probes_kernel_);
        gfxCommandDraw(gfx_, 3);
    }

    // Debug the hash-grid cells if asked to do so
    if (debug_view_.starts_with("HashGridCache_"))
    {
        TimedSection const timed_section(*this, "DebugRadianceCache");

        gfxCommandBindKernel(gfx_, generate_draw_kernel_);
        gfxCommandDispatch(gfx_, 1, 1, 1);
        gfxCommandClearTexture(gfx_, depth_buffer_);
        gfxCommandBindColorTarget(gfx_, 0, capsaicin.getSharedTexture("Debug"));
        gfxCommandBindDepthStencilTarget(gfx_, depth_buffer_);
        gfxCommandBindKernel(gfx_, debug_hash_grid_cells_kernel_);
        gfxCommandMultiDrawIndirect(gfx_, draw_command_buffer_, 1);
    }

    // Debug reflections
    if (debug_view_ == "Reflection")
    {
        TimedSection const timed_section(*this, "DebugReflection");
        gfxCommandBindColorTarget(gfx_, 0, capsaicin.getSharedTexture("Debug"));
        gfxCommandBindKernel(gfx_, debug_reflection_kernel_);
        gfxCommandDraw(gfx_, 3);
    }

    if (validation)
    {
        if (frame_index == 16 || frame_index == 32)
        {
            auto readback = gfxCreateBuffer<uint32_t>(gfx_,32,nullptr,kGfxCpuAccess_Read);
            gfxCommandCopyBuffer(gfx_,readback,validation);
            gfxFinish(gfx_);
            auto const *v = gfxBufferGetData<uint32_t>(gfx_,readback);
            for (uint32_t i=0; i<4; ++i,v+=8)
            {
                if (compareBricks)
                    GFX_PRINTLN("Bricks %u pass %u rays %u missed %u extra %u otherBrick %u distance %u gridHits %u",frame_index,i,v[0],v[1],v[2],v[3],v[4],v[5]);
                else
                    GFX_PRINTLN("SW validation %u pass %u rays %u missed %u extra %u differentId %u face %u distance %u bary %u",frame_index,i,v[0],v[1],v[2],v[3],v[4],v[5],v[6]);
            }
            gfxDestroyBuffer(gfx_,readback);
        }
        gfxDestroyBuffer(gfx_,validation);
    }
    // Release our constant buffers
    gfxDestroyBuffer(gfx_, gi1_constants);
    gfxDestroyBuffer(gfx_, screen_probes_constants);
    gfxDestroyBuffer(gfx_, hash_grid_cache_constants);
    gfxDestroyBuffer(gfx_, world_space_restir_constants);
    gfxDestroyBuffer(gfx_, glossy_reflections_constants);

    // Flip the buffers
    screen_probes_.probe_buffer_index_ = (1 - screen_probes_.probe_buffer_index_);
    hash_grid_cache_.radiance_cache_hash_buffer_ping_pong_ =
        (1 - hash_grid_cache_.radiance_cache_hash_buffer_ping_pong_);
    world_space_restir_.reservoir_indirect_sample_buffer_index_ =
        (1 - world_space_restir_.reservoir_indirect_sample_buffer_index_);
    gi_denoiser_.color_buffer_index_ = (1 - gi_denoiser_.color_buffer_index_);
}

void GI1::terminate() noexcept
{
#ifdef GI1_NRD_SDK
    releaseNrd();
    gfxDestroyKernel(gfx_, nrd_unpack_);
    nrd_unpack_ = {};
    for (auto &kernel : reblur_kernels_)
    {
        gfxDestroyKernel(gfx_, kernel);
        kernel = {};
    }
#endif
    releaseProbes();
    releaseCortao();
    gfxDestroyBuffer(gfx_, gi_sun_);
    gi_sun_ = {};
    for (auto kernel : {&sharc_trace_, &sharc_update_, &sharc_resolve_, &sharc_query_, &sharc_screen_, &sharc_args_, &sharc_march_diffuse_, &sharc_march_specular_, &acs_depth_kernel_, &gi_sun_extract_, &probe_scroll_, &probe_trace_, &probe_blend_, &split_sharc_update_})
    {
        gfxDestroyKernel(gfx_, *kernel);
        *kernel = {};
    }
    for (auto buffer : {&sharc_keys_, &sharc_accum_, &sharc_data_, &sharc_hits_, &sharc_stats_, &sharc_list_, &sharc_list_count_, &sharc_resume_, &sharc_dirs_})
    {
        gfxDestroyBuffer(gfx_, *buffer);
        *buffer = {};
    }
    gfxDestroyTexture(gfx_, acs_depth_half_);
    gfxDestroyTexture(gfx_, acs_depth_quarter_);
    acs_depth_half_ = {};
    acs_depth_quarter_ = {};
#ifdef GI1_BRIXELIZER_SDK
    releaseBrixelizer();
#endif
    gfxDestroyTexture(gfx_, depth_buffer_);
    gfxDestroyTexture(gfx_, irradiance_buffer_);
    gfxDestroyBuffer(gfx_, draw_command_buffer_);
    gfxDestroyBuffer(gfx_, dispatch_command_buffer_);

    gfxDestroyProgram(gfx_, gi1_program_);
    gfxDestroyKernel(gfx_, resolve_gi1_kernel_);
    gfxDestroyKernel(gfx_, clear_counters_kernel_);
    gfxDestroyKernel(gfx_, generate_draw_kernel_);
    gfxDestroyKernel(gfx_, generate_dispatch_kernel_);
    gfxDestroyKernel(gfx_, generate_dispatch_rays_kernel_);
    generate_dispatch_rays_kernel_ = {};
    gfxDestroyKernel(gfx_, generate_update_tiles_dispatch_kernel_);
    gfxDestroyKernel(gfx_, debug_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, debug_hash_grid_cells_kernel_);
    gfxDestroyKernel(gfx_, debug_reflection_kernel_);

    gfxDestroyKernel(gfx_, clear_probe_mask_kernel_);
    gfxDestroyKernel(gfx_, filter_probe_mask_kernel_);
    gfxDestroyKernel(gfx_, init_cached_tile_lru_kernel_);
    gfxDestroyKernel(gfx_, reproject_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, count_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, scatter_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, spawn_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, compact_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, patch_screen_probes_kernel_);
    releaseCascades();
    gfxDestroyBuffer(gfx_, sw_nodes_);
    gfxDestroyBuffer(gfx_, sw_triangles_);
    sw_nodes_ = {};
    sw_triangles_ = {};
    for (auto &kernel : hddaPass_)
    {
        gfxDestroyKernel(gfx_, kernel);
        kernel = {};
    }
    releaseGodot45();
    for (auto &kernel : split_kernels_)
    {
        gfxDestroyKernel(gfx_, kernel);
        kernel = {};
    }
    gfxDestroyKernel(gfx_, rc_fallback_);
    gfxDestroyKernel(gfx_, rc_combine_);
    rc_fallback_ = rc_combine_ = {};
    gfxDestroyKernel(gfx_, rc_prepare_);
    gfxDestroyKernel(gfx_, rc_reduce_);
    gfxDestroyKernel(gfx_, rc_trace_);
    gfxDestroyKernel(gfx_, rc_resolve_);
    gfxDestroyKernel(gfx_, sample_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, populate_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, blend_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, reorder_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, filter_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, project_screen_probes_kernel_);
    gfxDestroyKernel(gfx_, interpolate_screen_probes_kernel_);

    gfxDestroyKernel(gfx_, purge_tiles_kernel_);
    gfxDestroyKernel(gfx_, populate_multibounce_cells_kernel_);
    gfxDestroyKernel(gfx_, update_multibounce_cells_kernel_);
    gfxDestroyKernel(gfx_, populate_cells_kernel_);
    gfxDestroyKernel(gfx_, update_tiles_kernel_);
    gfxDestroyKernel(gfx_, resolve_cells_kernel_);
    gfxDestroyKernel(gfx_, clear_bucket_overflow_count_kernel_);
    gfxDestroyKernel(gfx_, clear_bucket_occupancy_kernel_);
    gfxDestroyKernel(gfx_, clear_bucket_overflow_kernel_);
    gfxDestroyKernel(gfx_, build_bucket_stats_kernel_);
    gfxDestroyKernel(gfx_, format_bucket_occupancy_kernel_);
    gfxDestroyKernel(gfx_, format_bucket_overflow_kernel_);

    gfxDestroyKernel(gfx_, clear_reservoirs_kernel_);
    gfxDestroyKernel(gfx_, generate_reservoirs_kernel_);
    gfxDestroyKernel(gfx_, generate_multibounce_reservoirs_kernel_);
    gfxDestroyKernel(gfx_, compact_reservoirs_kernel_);
    gfxDestroyKernel(gfx_, resample_reservoirs_kernel_);

    gfxDestroyKernel(gfx_, trace_reflections_kernel_);
    gfxDestroyKernel(gfx_, ssr_depth_kernel_);
    ssr_depth_kernel_ = {};
    gfxDestroyTexture(gfx_, ssr_depth_);
    ssr_depth_ = {};
    for (auto const &resolve_reflections_kernel : resolve_reflections_kernels_)
    {
        gfxDestroyKernel(gfx_, resolve_reflections_kernel);
    }
    gfxDestroyKernel(gfx_, reproject_reflections_kernel_);
    gfxDestroyKernel(gfx_, mark_fireflies_kernel_);
    gfxDestroyKernel(gfx_, cleanup_fireflies_kernel_);
    gfxDestroyKernel(gfx_, no_denoiser_reflections_kernel_);

    gfxDestroyKernel(gfx_, reproject_gi_kernel_);
    gfxDestroyKernel(gfx_, filter_gi_kernel_);

    gfxDestroySbt(gfx_, sbt_);
    sbt_ = {};

    irradiance_buffer_                      = {};
    clear_bucket_overflow_count_kernel_     = {};
    clear_bucket_occupancy_kernel_          = {};
    clear_bucket_overflow_kernel_           = {};
    build_bucket_stats_kernel_              = {};
    format_bucket_occupancy_kernel_         = {};
    format_bucket_overflow_kernel_          = {};
    populate_multibounce_cells_kernel_      = {};
    update_multibounce_cells_kernel_        = {};
    generate_multibounce_reservoirs_kernel_ = {};
}

void GI1::releaseCascades() noexcept
{
    auto release = [this](GfxTexture &tex) {
        gfxDestroyTexture(gfx_, tex);
        tex = {};
    };
    auto releaseBuffer = [this](GfxBuffer &b) {
        gfxDestroyBuffer(gfx_, b);
        b = {};
    };
    releaseBuffer(hddaTriangles_);
    releaseBuffer(hddaVoxels_);
    releaseBuffer(hddaBlocks_);
    releaseBuffer(hddaRegions_);
    releaseBuffer(hddaVisibility_);
    releaseBuffer(hddaLighting_);
    release(sdfField_);
    for (auto &seed : sdfSeeds_) releaseBuffer(seed);
    releaseBuffer(hddaCache_);
    releaseBuffer(hddaHistory_);
    releaseBuffer(hddaSum_);
    releaseBuffer(hddaKeys_);
    release(hddaDiffuse_);
    release(hddaSpecular_);
    hddaFrame_ = 0;
    releaseBuffer(split_hits_);
    for (auto &age : split_age_) releaseBuffer(age);
    releaseBuffer(split_counts_);
    releaseBuffer(split_frame_);
    releaseBuffer(sparse_positions_);
    releaseBuffer(sparse_fluence_);
    releaseBuffer(split_merged_);
    releaseBuffer(split_cm1_);
    releaseBuffer(split_pixels_);
    releaseBuffer(split_stats_);
    releaseBuffer(split_estimator_[0]);
    releaseBuffer(split_estimator_[1]);
    for (uint32_t i = 0; i < 2; ++i)
    {
        releaseBuffer(split_nodes_[i]);
        releaseBuffer(split_table_[i]);
        releaseBuffer(split_history_[i]);
        releaseBuffer(split_hh_[i]);
        releaseBuffer(split_display_[i]);
    }
    release(split_irr_);
    gfxDestroyBuffer(gfx_, rc_list_);
    gfxDestroyBuffer(gfx_, rc_count_);
    rc_list_ = rc_count_ = {};
    release(rc_light_);
    release(rc_depth_);
    for (uint32_t i = 0; i < rc_levels; ++i)
    {
        release(rc_bounds_[i]);
        release(rc_atlas_[i]);
        release(rc_distance_[i]);
    }
}

// The hybrid screen tracer's depth pyramid, with last frame's light at level zero.
void GI1::buildSsrPyramid(CapsaicinInternal const &capsaicin) noexcept
{
    if (!ssr_depth_kernel_) return;
    TimedSection const timed(*this, "HybridDepthPyramid");
    uint2 const render_dimensions = capsaicin.getRenderDimensions();
    uint32_t const width = render_dimensions.x + std::max(1u, render_dimensions.x >> 1);
    if (ssr_depth_.getWidth() != width || ssr_depth_.getHeight() != render_dimensions.y)
    {
        gfxDestroyTexture(gfx_, ssr_depth_);
        ssr_depth_ = gfxCreateTexture2D(gfx_, width, render_dimensions.y, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, nullptr,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    }
    gfxProgramSetParameter(gfx_, gi1_program_, "g_SsrDebug", options_.gi1_hybrid_debug);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_SsrThickness", options_.gi1_hybrid_thickness);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_SsrWrite", ssr_depth_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_SsrDepth", ssr_depth_);
    for (uint32_t i = 0; i < 7; ++i)
    {
        gfxProgramSetParameter(gfx_, gi1_program_, "g_SsrLevel", i);
        gfxCommandBindKernel(gfx_, ssr_depth_kernel_);
        gfxCommandDispatch(gfx_, (std::max(1u, render_dimensions.x >> i) + 7) / 8,
            (std::max(1u, render_dimensions.y >> i) + 7) / 8, 1);
    }
}

// SHaRC's hash grid, made and bound on first use. True when it was just made, and so is empty.
bool GI1::sharcCache() noexcept
{
    constexpr uint32_t entries = 1u << 21;
    bool made = false;
    if (!sharc_keys_)
    {
        sharc_keys_ = gfxCreateBuffer<uint64_t>(gfx_, entries);
        sharc_accum_ = gfxCreateBuffer<uint4>(gfx_, entries);
        sharc_data_ = gfxCreateBuffer<uint4>(gfx_, entries);
        if (GetEnvironmentVariableA("GI1_VALIDATE_SHARC", nullptr, 0))
            sharc_stats_ = gfxCreateBuffer<uint32_t>(gfx_, 3);
        gfxCommandClearBuffer(gfx_, sharc_keys_);
        gfxCommandClearBuffer(gfx_, sharc_accum_);
        gfxCommandClearBuffer(gfx_, sharc_data_);
        made = true;
    }
    gfxProgramSetParameter(gfx_, gi1_program_, "g_SharcKeys", sharc_keys_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_SharcAccum", sharc_accum_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_SharcData", sharc_data_);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_SharcRate", options_.gi1_sharc_rate);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_SharcScale", options_.gi1_sharc_scale);
    return made;
}

void GI1::traceSharc(bool reset, uint32_t frame, uint32_t rays) noexcept
{
    constexpr uint32_t entries = 1u << 21;
    if (!rays) rays = screen_probes_.max_ray_count;
    if (sharcCache()) reset = true;
    if (sharc_hits_.getCount() != rays)
    {
        gfxDestroyBuffer(gfx_, sharc_hits_);
        gfxDestroyBuffer(gfx_, sharc_dirs_);
        sharc_hits_ = gfxCreateBuffer<uint4>(gfx_, rays);
        sharc_dirs_ = gfxCreateBuffer<uint32_t>(gfx_, rays);
        reset = true;
    }
    if (sharc_screen_ && sharc_list_.getCount() != 3 * rays)
    {
        // World, diffuse and specular lists, one after another.
        gfxDestroyBuffer(gfx_, sharc_list_);
        gfxDestroyBuffer(gfx_, sharc_resume_);
        sharc_list_ = gfxCreateBuffer<uint32_t>(gfx_, 3 * rays);
        sharc_resume_ = gfxCreateBuffer<float>(gfx_, rays);
        if (!sharc_list_count_) sharc_list_count_ = gfxCreateBuffer<uint32_t>(gfx_, 3);
    }
    // With the probes feeding the cache, their rays wrote this frame's samples before this runs.
    if (reset && !sharcHits())
    {
        gfxCommandClearBuffer(gfx_, sharc_keys_);
        gfxCommandClearBuffer(gfx_, sharc_accum_);
        gfxCommandClearBuffer(gfx_, sharc_data_);
    }
    auto bind = [this](char const *name, auto const &v) { gfxProgramSetParameter(gfx_, gi1_program_, name, v); };
    bind("g_SharcHits", sharc_hits_);
    bind("g_SharcDirs", sharc_dirs_);
    bind("g_SharcRate", options_.gi1_sharc_rate);
    if (sharc_stats_)
    {
        gfxCommandClearBuffer(gfx_, sharc_stats_);
        bind("g_SharcStats", sharc_stats_);
    }
    // gfx inserts UAV barriers on repeated writes between these dispatches.
    auto run = [this](GfxKernel kernel, uint32_t count) {
        gfxCommandBindKernel(gfx_, kernel);
        uint32_t const groups = (count + 63) / 64;
        if (groups <= 65535) gfxCommandDispatch(gfx_, groups, 1, 1);
        else gfxCommandDispatch(gfx_, 32768, (groups + 32767) / 32768, 1);
    };
    if (sharc_screen_)
    {
        bind("g_SharcList", sharc_list_);
        bind("g_SharcListCount", sharc_list_count_);
        bind("g_SharcResume", sharc_resume_);
        bind("g_DispatchCommandBuffer", dispatch_command_buffer_);
        // Dispatch a kernel over one of the lists the screen passes build.
        auto overList = [&](GfxKernel kernel, uint32_t list) {
            bind("g_SharcArgsList", list);
            gfxCommandBindKernel(gfx_, sharc_args_);
            gfxCommandDispatch(gfx_, 1, 1, 1);
            gfxCommandBindKernel(gfx_, kernel);
            gfxCommandDispatchIndirect(gfx_, dispatch_command_buffer_);
        };
        {
            // The depth the marches read, at the diffuse and reflection ray rates.
            TimedSection const timer(*this, "SHARC Depth");
            uint32_t const w = (dims_.x + 1) / 2;
            if (acs_depth_half_.getWidth() != w || acs_depth_half_.getHeight() != dims_.y)
            {
                gfxDestroyTexture(gfx_, acs_depth_half_);
                gfxDestroyTexture(gfx_, acs_depth_quarter_);
                acs_depth_half_ = gfxCreateTexture2D(gfx_, w, dims_.y, DXGI_FORMAT_R32_FLOAT);
                acs_depth_quarter_ = gfxCreateTexture2D(gfx_, w, (dims_.y + 1) / 2, DXGI_FORMAT_R32_FLOAT);
            }
            gfxProgramSetParameter(gfx_, gi1_program_, "g_AcsDepthHalf", acs_depth_half_);
            gfxProgramSetParameter(gfx_, gi1_program_, "g_AcsDepthQuarter", acs_depth_quarter_);
            gfxCommandBindKernel(gfx_, acs_depth_kernel_);
            gfxCommandDispatch(gfx_, (w + 7) / 8, (dims_.y + 7) / 8, 1);
        }
        {
            TimedSection const timer(*this, "SHARC Screen");
            gfxCommandClearBuffer(gfx_, sharc_list_count_);
            run(sharc_screen_, rays);
        }
        {
            TimedSection const timer(*this, "SHARC March Diffuse");
            overList(sharc_march_diffuse_, 1);
        }
        {
            TimedSection const timer(*this, "SHARC March Specular");
            overList(sharc_march_specular_, 2);
        }
        TimedSection const timer(*this, "SHARC Intersect");
        overList(sharc_trace_, 0);
    }
    else
    {
        TimedSection const timer(*this, "SHARC Intersect");
        run(sharc_trace_, rays);
    }
    if (!godotCache() && (!probesCache() || sharcHits()))
    {
        if (!sharcHits())
        {
            TimedSection const timer(*this, "SHARC Update");
            run(sharc_update_, rays);
        }
        TimedSection const timer(*this, "SHARC Resolve");
        run(sharc_resolve_, entries);
    }
    {
        TimedSection const timer(*this, "SHARC Query");
        run(sharc_query_, rays);
    }
    if (sharc_stats_ && (frame == 32 || frame == 192))
    {
        auto readback = gfxCreateBuffer<uint32_t>(gfx_, 3, nullptr, kGfxCpuAccess_Read);
        gfxCommandCopyBuffer(gfx_, readback, sharc_stats_);
        gfxFinish(gfx_);
        if (auto const *v = gfxBufferGetData<uint32_t>(gfx_, readback))
            GFX_PRINTLN("SHARC frame %u, updates %u, eligible %u, hits %u", frame, v[0], v[1], v[2]);
        gfxDestroyBuffer(gfx_, readback);
    }
}

void GI1::buildSDFTraceField(CapsaicinInternal &cap) noexcept
{
    TimedSection const timer(*this, "SDFTraceField");
    renderHDDA(cap, uint2(0));
}

void GI1::renderHDDA(CapsaicinInternal &cap, uint2 size) noexcept
{
    // GI-1's software tracer reuses the SDFGI field and skips the probes and the resolve. ReBLUR with
    // Godot's probes keeps the probes and skips the resolve.
    bool const probesOnly = godotCache();
    bool const fieldOnly = options_.gi1_sdf_trace && !probesOnly;
    bool const sdf = options_.gi1_sdfgi || fieldOnly || probesOnly;
    bool const godot = sdf && !options_.gi1_sdfgi_legacy;
    uint32_t const height = godot ? 128 : 64, rows = height / 8 + 1;
    uint32_t const cells = 4 * 128 * height * 128, probes = 4 * 17 * rows * 17, rays = probes * 64;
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
        hddaTriangles_ = gfxCreateBuffer<uint2>(gfx_, uint32_t(triangles.size()), triangles.data());
    }
    if (!hddaVoxels_)
    {
        hddaVoxels_ = gfxCreateBuffer<uint32_t>(gfx_, cells);
        hddaRegions_ = gfxCreateBuffer<uint32_t>(gfx_, godot ? cells : cells / 512);
        hddaBlocks_ = gfxCreateBuffer<uint2>(gfx_, godot ? cells : cells / 64);
        hddaVisibility_ = gfxCreateBuffer<uint32_t>(gfx_, cells);
        hddaLighting_ = gfxCreateBuffer<uint2>(gfx_, cells);
        if (sdf)
        {
            for (auto &seed : sdfSeeds_) seed = gfxCreateBuffer<uint32_t>(gfx_, cells);
            sdfField_ = gfxCreateTexture3D(gfx_, 128, height, 512, DXGI_FORMAT_R16_FLOAT, 1, nullptr,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        }
        else hddaCache_ = gfxCreateBuffer<uint32_t>(gfx_, rays * 8);
        uint32_t const bins = godot ? probes * 16 : sdf ? probes * 9 : rays;
        hddaHistory_ = gfxCreateBuffer<uint2>(gfx_, bins * (godot ? 30 : 8));
        hddaSum_ = gfxCreateBuffer<float4>(gfx_, bins);
        hddaKeys_ = gfxCreateBuffer<uint2>(gfx_, probes);
        for (auto target : {&hddaDiffuse_, &hddaSpecular_})
            *target = gfxCreateTexture2D(gfx_, godot ? 136 : 170, rows * 17 * 4 * (godot ? 8 : 10), DXGI_FORMAT_R16G16B16A16_FLOAT,
                1, nullptr, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    }
    if (geometry || cap.getEnvironmentMapUpdated())
    {
        gfxCommandClearBuffer(gfx_, hddaKeys_);
        gfxCommandClearTexture(gfx_, hddaDiffuse_);
        hddaFrame_ = 0;
    }
    auto bind = [this](char const *name, auto const &v) { gfxProgramSetParameter(gfx_, gi1_program_, name, v); };
    auto run = [this](uint32_t pass, uint32_t x, uint32_t y, uint32_t z) {
        gfxCommandBindKernel(gfx_, hddaPass_[pass]);
        gfxCommandDispatch(gfx_, x, y, z);
    };
    uint32_t dirty = 0;
    float4 shift[4] {};
    for (uint32_t c = 0; c < 4; ++c)
    {
        float const step = options_.gi1_hdda_cell * float(8u << c);
        float3 origin = glm::floor(float3(cap.getCamera().eye) / step);
        if (godot)
        {
            float3 const cell = glm::floor(float3(cap.getCamera().eye) * float3(1, 1.5F, 1) * 8.0F / step);
            origin = geometry ? glm::floor((cell + 4.0F) / 8.0F) : hddaOrigin_[c];
            for (int axis = 0; axis < 3; ++axis)
            {
                float const delta = cell[axis] - origin[axis] * 8;
                if (std::abs(delta) > 4) origin[axis] += std::copysign(std::ceil((std::abs(delta) - 4) / 8), delta);
            }
        }
        if (geometry || origin != hddaOrigin_[c]) dirty |= 1u << c;
        shift[c] = float4(geometry ? float3(32) : origin - hddaOrigin_[c], 0);
        hddaOrigin_[c] = origin;
    }
    uint32_t const count = hddaTriangles_.getCount();
    struct HDParams
    {
        uint32_t count, dirty, frame, debugView;
        float4 cell, scroll[4], origin[4];
    };
    auto params = cap.allocateConstantBuffer<HDParams>(1);
    *gfxBufferGetData<HDParams>(gfx_, params) = {count, dirty, hddaFrame_, options_.gi1_hdda_debug,
        float4(options_.gi1_hdda_cell), {shift[0], shift[1], shift[2], shift[3]},
        {float4(hddaOrigin_[0], 0), float4(hddaOrigin_[1], 0), float4(hddaOrigin_[2], 0), float4(hddaOrigin_[3], 0)}};
    bind("g_HD", params);
    bind("g_HDTriangles", hddaTriangles_);
    bind("g_HDVoxels", hddaVoxels_);
    bind("g_HDRegions", hddaRegions_);
    bind("g_HDBlocks", hddaBlocks_);
    bind("g_HDVisibility", hddaVisibility_);
    bind("g_HDLighting", hddaLighting_);
    if (sdf)
    {
        bind("g_SDFField", sdfField_);
        bind("g_SDFWrite", sdfField_);
        bind("g_SDFNearest", sdfSeeds_[1]);
    }
    else bind("g_HDCache", hddaCache_);
    bind("g_HDHistory", hddaHistory_);
    bind("g_HDSum", hddaSum_);
    bind("g_HDKeys", hddaKeys_);
    bind("g_HDDiffuse", hddaDiffuse_);
    bind("g_HDWriteDiffuse", hddaDiffuse_);
    bind("g_HDSpecular", hddaSpecular_);
    bind("g_HDWriteSpecular", hddaSpecular_);
    if (dirty)
    {
        TimedSection const timer(*this, sdf ? "SDFVoxelize" : "HDDAVoxelize");
        if (!sdf) gfxCommandClearBuffer(gfx_, hddaCache_);
        run(0, height * 64, 4, 1);
        if (count) run(1, std::min(65535u, (count + 63) / 64), 4, (count + 4194239) / 4194240);
        if (godot)
        {
            if (options_.gi1_sdfgi_occlusion && !fieldOnly) run(2, 17, 17, 68);
            if (hddaFrame_ && !geometry) run(9, 17, 17, 51);
        }
        else run(2, 16, 8, 64);
    }
    {
        if (sdf && dirty)
        {
            TimedSection const timer(*this, "SDFJumpFlood");
            bind("g_SDFDst", sdfSeeds_[0]);
            run(7, 16, height / 8, 128);
            for (uint32_t i = 0; i < 7; ++i)
            {
                bind("g_SDFStride", 64u >> i);
                bind("g_SDFSrc", sdfSeeds_[i & 1]);
                bind("g_SDFDst", sdfSeeds_[1 - (i & 1)]);
                run(8, 16, height / 8, 128);
            }
        }
    }
    if (fieldOnly)
    {
        ++hddaFrame_;
        return;
    }
    {
        TimedSection const timer(*this, sdf ? "SDFLightVoxels" : "HDDALightVoxels");
        run(6, height * 64, 4, 1);
    }
    {
        TimedSection const timer(*this, sdf ? "SDFIntegrate" : "HDDAIntegrate");
        run(3, 17, rows, 68);
    }
    {
        TimedSection const timer(*this, sdf ? "SDFFilter" : "HDDAFilter");
        run(4, 17, rows, 68);
    }
    if (!probesOnly)
    {
        TimedSection const timer(*this, sdf ? "SDFResolve" : "HDDAResolve");
        run(5, (size.x + 7) / 8, (size.y + 7) / 8, 1);
    }
    ++hddaFrame_;
}

void GI1::traceSplit(uint2 size) noexcept
{
    // Off-screen hit probes can exceed the Sponza preset's top pool at 6 cm.
    uint32_t const top = options_.gi1_use_multibounce && options_.gi1_split_spacing < 0.09F ? 4096 : 2048;
    uint32_t const capacity = 131072 + 32768 + 8192 + top;
    bool const hh = options_.gi1_split_hh1;
    uint32_t const directions = hh ? 7u << 20 : 3 * (1u << 22) + top * 2048;
    uint32_t const stride = options_.gi1_split_stride;
    uint32_t const secondaryStride = hh || stride == 1 ? stride : stride * 2;
    uint2 const hitSize = (size + secondaryStride - 1u) / secondaryStride;
    bool const bounce = options_.gi1_use_multibounce;
    // In our pipeline the world probes carry the further bounces, so Split RC's own secondary
    // cache is neither allocated nor traced (its buffers stay bound for the shaders).
    bool const secondary = bounce && !(options_.gi1_split_ours && probesCache());
    bool const sparse = options_.gi1_sparse_rc;
    if (bounce && split_hits_.getCount() != hitSize.x * hitSize.y)
    {
        gfxDestroyBuffer(gfx_, split_hits_);
        split_hits_ = gfxCreateBuffer<uint4>(gfx_, hitSize.x * hitSize.y);
        gfxCommandClearBuffer(gfx_, split_hits_);
    }
    if (!split_counts_)
    {
        split_counts_ = gfxCreateBuffer<uint32_t>(gfx_, 8);
        if (sparse)
        {
            sparse_positions_ = gfxCreateBuffer<uint4>(gfx_, capacity);
            // Finish each level's merge before reusing its interval buffer.
            sparse_fluence_ = gfxCreateBuffer<uint2>(gfx_, 1u << 22);
        }
        else split_frame_ = gfxCreateBuffer<uint4>(gfx_, directions);
        split_merged_ = gfxCreateBuffer<uint2>(gfx_, 1u << 23);
        for (uint32_t i = 0; i < (sparse ? 1u : 2u); ++i)
        {
            if (bounce)
            {
                split_age_[i] = gfxCreateBuffer<uint32_t>(gfx_, 131072);
                gfxCommandClearBuffer(gfx_, split_age_[i]);
            }
            if (hh) split_display_[i] = gfxCreateBuffer<uint2>(gfx_, 1u << 22);
            if (options_.gi1_split_adaptive)
            {
                struct Estimator { float fast[2], slow[2], var[2], boost, count, change, pad; };
                split_estimator_[i] = gfxCreateBuffer<Estimator>(gfx_, capacity);
                gfxCommandClearBuffer(gfx_, split_estimator_[i]);
            }
            split_table_[i] = gfxCreateBuffer<uint2>(gfx_, capacity * 4);
            split_nodes_[i] = gfxCreateBuffer<uint4>(gfx_, capacity);
            struct History { uint32_t rg, bt, weight; };
            if (!sparse) split_history_[i] = gfxCreateBuffer<History>(gfx_, directions);
            gfxCommandClearBuffer(gfx_, split_table_[i]);
        }
        if (options_.gi1_split_budget) split_pixels_ = gfxCreateBuffer<uint32_t>(gfx_, 131072);
        if (options_.gi1_split_adaptive) split_stats_ = gfxCreateBuffer<uint4>(gfx_, capacity);
        if (!options_.gi1_split_gather || bounce)
            split_irr_ = gfxCreateTexture2D(gfx_, 4096, 2048, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    }
    uint32_t const a = sparse ? 0 : split_index_, b = 1 - a;
    split_index_ = b;
    auto bind = [this](char const *name, auto const &v) { gfxProgramSetParameter(gfx_, gi1_program_, name, v); };
    if (hh)
    {
        for (uint32_t i = 0; i < 2; ++i)
        {
            uint32_t const step = 4u >> i;
            uint2 const dim = (size + step - 1u) / step;
            uint32_t const count = dim.x * dim.y * 4;
            if (split_hh_[i].getCount() != count)
            {
                gfxDestroyBuffer(gfx_, split_hh_[i]);
                split_hh_[i] = gfxCreateBuffer<float4>(gfx_, count);
            }
        }
        bind("g_HHQuarter", split_hh_[0]);
        bind("g_HHHalf", split_hh_[1]);
        bind("g_HHDisplay", split_display_[a]);
        bind("g_HHPrevious", split_display_[b]);
    }
    uint32_t const rays = hh && stride == 2 ? options_.gi1_hh1_rays_per_8 : 2u;
    uint32_t const slices = (rays + 1) / 2;
    if (hh) bind("g_HHRaysPerEight", rays);
    bind("g_SplitTop", top);
    bind("g_SplitStride", stride);
    if (bounce)
    {
        bind("g_SplitHits", split_hits_);
        bind("g_SplitAge", split_age_[a]);
        bind("g_SplitOldAge", split_age_[b]);
    }
    bind("g_SplitCounts", split_counts_);
    bind("g_SplitSpacing", options_.gi1_split_spacing);
    bind("g_SplitTable", split_table_[a]);
    bind("g_SplitNodes", split_nodes_[a]);
    if (sparse)
    {
        bind("g_SparsePositions", sparse_positions_);
        bind("g_SparseFluence", sparse_fluence_);
    }
    else
    {
        bind("g_SplitOldTable", split_table_[b]);
        bind("g_SplitOldNodes", split_nodes_[b]);
        bind("g_SplitFrame", split_frame_);
        bind("g_SplitHistory", split_history_[a]);
        bind("g_SplitOldHistory", split_history_[b]);
    }
    bind("g_SplitMerged", split_merged_);
    bool const cm1 = options_.gi1_split_cm1 > 0.0F;
    bool const budget = options_.gi1_split_budget != 0;
    bool const adaptive = options_.gi1_split_adaptive;
    if (cm1)
    {
        if (split_cm1_.getCount() != size.x * size.y)
        {
            gfxDestroyBuffer(gfx_, split_cm1_);
            split_cm1_ = gfxCreateBuffer<uint32_t>(gfx_, size.x * size.y);
        }
        bind("g_SplitCm1", options_.gi1_split_cm1);
        bind("g_SplitCm1Mask", split_cm1_);
    }
    if (budget)
    {
        bind("g_SplitBudget", options_.gi1_split_budget);
        bind("g_SplitPixels", split_pixels_);
    }
    if (adaptive)
    {
        bind("g_SplitStats", split_stats_);
        bind("g_SplitEstimator", split_estimator_[a]);
        bind("g_SplitOldEstimator", split_estimator_[b]);
    }
    if (split_irr_)
    {
        bind("g_SplitWriteIrr", split_irr_);
        bind("g_SplitIrr", split_irr_);
    }
    auto run = [this, slices](uint32_t pass, uint32_t x, uint32_t y = 1) {
        gfxCommandBindKernel(gfx_, split_kernels_[pass]);
        gfxCommandDispatch(gfx_, x, y, pass == 0 || pass == 5 ? slices : 1);
    };
    uint32_t const x = (size.x + 7) / 8, y = (size.y + 7) / 8;
    {
        TimedSection const timer(*this, sparse ? "SparseAllocateAndAverage" : "SplitAllocateAndDistribute");
        gfxCommandClearBuffer(gfx_, split_counts_);
        gfxCommandClearBuffer(gfx_, split_table_[a]);
        if (bounce) gfxCommandClearBuffer(gfx_, split_age_[a]);
        if (budget) gfxCommandClearBuffer(gfx_, split_pixels_);
        if (adaptive) gfxCommandClearBuffer(gfx_, split_stats_);
        if (hh) run(0, (x + stride - 1) / stride, (y + stride - 1) / stride);
        else run(0, x, y);
        if (secondary)
        {
            run(10, (hitSize.x + 7) / 8, (hitSize.y + 7) / 8);
            run(11, 2048);
        }
        for (uint32_t c = 0; c < 3; ++c)
        {
            bind("g_SplitLevel", c);
            run(1, 2048u >> (2 * c));
        }
        if (sparse)
        {
            gfxCommandClearBuffer(gfx_, sparse_positions_);
            run(14, x, y);
            for (uint32_t c = 0; c < 3; ++c)
            {
                bind("g_SplitLevel", c);
                run(16, 2048u >> (2 * c));
            }
        }
        else
        {
            // One row clears 65536 bins. The shader skips rows outside active nodes.
            run(13, 256, directions >> 16);
            if (!hh)
            {
                if (budget)
                {
                    // Count candidate pixels, then fix each probe's firing chance.
                    run(20, (x + stride - 1) / stride, (y + stride - 1) / stride);
                    run(21, 2048);
                }
                run(2, (x + stride - 1) / stride, (y + stride - 1) / stride);
                for (uint32_t c = 0; c < 3; ++c)
                {
                    bind("g_SplitLevel", c);
                    run(3, 2048u >> (2 * c));
                }
                for (uint32_t c = 3; c > 0; --c)
                {
                    bind("g_SplitLevel", c);
                    run(4, c == 3 ? top / 64 : 2048u >> (2 * c));
                }
            }
        }
    }
    if (secondary)
    {
        TimedSection const timer(*this, "SplitSecondary");
        run(12, (hitSize.x + 7) / 8, (hitSize.y + 7) / 8);
    }
    if (!sparse)
    {
        TimedSection const timer(*this, "SplitTraceAndDeposit");
        run(5, (x + stride - 1) / stride, (y + stride - 1) / stride);
        if (adaptive)
        {
            for (uint32_t c = 0; c < 3; ++c)
            {
                bind("g_SplitLevel", c);
                run(22, 2048u >> (2 * c));
            }
        }
    }
    {
        TimedSection const timer(*this, sparse ? "SparseTraceAndMerge" : "SplitMerge");
        for (uint32_t c = 4; c-- > 0;)
        {
            bind("g_SplitLevel", c);
            if (sparse) run(15, 1024, 64);
            run(6, 1024, c == 3 ? top / 1024 : 128u >> (2 * c));
        }
    }
    if (split_irr_)
    {
        TimedSection const timer(*this, sparse ? "SparseIrradianceAndGather" : "SplitIrradianceAndGather");
        if (cm1) run(19, x, y);
        run(7, 1024, 128);
        if (hh)
        {
            run(17, (x + 3) / 4, (y + 3) / 4);
            run(18, (x + 1) / 2, (y + 1) / 2);
        }
        if (!options_.gi1_split_gather) run(8, x, y);
    }
}

void GI1::traceCascades(uint2 size, bool reset) noexcept
{
    TimedSection const timed_section(*this, "TraceScreenCascades");
    if (rc_depth_.getWidth() != size.x || rc_depth_.getHeight() != size.y)
    {
        releaseCascades();
        reset = true;
        constexpr auto flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        rc_light_ = gfxCreateTexture2D(gfx_, size.x, size.y, DXGI_FORMAT_R16G16B16A16_FLOAT, rc_levels, nullptr, flags);
        rc_depth_ = gfxCreateTexture2D(gfx_, size.x, size.y, DXGI_FORMAT_R32G32B32A32_FLOAT, rc_levels, nullptr, flags);
        for (uint32_t i = 0; i < rc_levels; ++i)
        {
            uint32_t const stride = options_.gi1_rc_stride << i;
            uint32_t const w = (size.x + stride - 1) / stride;
            uint32_t const h = (size.y + stride - 1) / stride;
            rc_bounds_[i] = gfxCreateTexture2D(gfx_, w, h, DXGI_FORMAT_R32G32_FLOAT, 1, nullptr, flags);
            rc_atlas_[i] = gfxCreateTexture3D(gfx_, w, h, 32U << i, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, nullptr, flags);
            rc_distance_[i] = gfxCreateTexture3D(gfx_, w, h, 32U << i, DXGI_FORMAT_R16_FLOAT, 1, nullptr, flags);
        }
    }

    auto bind = [this](char const *name, auto const &value) { gfxProgramSetParameter(gfx_, gi1_program_, name, value); };
    auto run = [this](GfxKernel kernel, GfxTexture target, uint32_t z = 1) {
        gfxCommandBindKernel(gfx_, kernel);
        gfxCommandDispatch(gfx_, (target.getWidth() + 7) / 8, (target.getHeight() + 7) / 8, z);
    };
    if (options_.gi1_rc_fallback)
    {
        if (!rc_count_)
        {
            rc_count_ = gfxCreateBuffer<uint32_t>(gfx_, 1);
            rc_list_ = gfxCreateBuffer<uint4>(gfx_, screen_probes_.max_ray_count);
        }
        gfxCommandClearBuffer(gfx_, rc_count_);
        bind("g_RCCount", rc_count_);
        bind("g_RCList", rc_list_);
        bind("g_RCThreshold", options_.gi1_rc_threshold);
        bind("g_RCFraction", options_.gi1_rc_fraction);
    }
    bind("g_RCReset", reset ? 1U : 0U);
    bind("g_RCThickness", options_.gi1_rc_thickness);
    bind("g_RCWriteLight", rc_light_);
    bind("g_RCWriteDepth", rc_depth_);
    run(rc_prepare_, rc_depth_);
    gfxCommandGenerateMips(gfx_, rc_light_);
    gfxCommandGenerateMips(gfx_, rc_depth_);
    bind("g_RCLight", rc_light_);
    bind("g_RCDepth", rc_depth_);
    for (uint32_t i = 0; i < rc_levels; ++i)
    {
        bind("g_RCLevel", i);
        bind("g_RCSource", i ? rc_bounds_[i - 1] : rc_depth_);
        bind("g_RCWriteBounds", rc_bounds_[i]);
        run(rc_reduce_, rc_bounds_[i]);
    }
    auto parent = [&](uint32_t i) {
        bind("g_RCParentBounds", rc_bounds_[i]);
        bind("g_RCParent", rc_atlas_[i]);
        bind("g_RCParentDistance", rc_distance_[i]);
    };
    for (uint32_t i = rc_levels; i-- > 0;)
    {
        bind("g_RCLevel", i);
        bind("g_RCHasParent", i + 1 < rc_levels ? 1U : 0U);
        parent((i + 1) % rc_levels); // Unused, distinct SRV on the coarsest dispatch.
        bind("g_RCBounds", rc_bounds_[i]);
        bind("g_RCWriteAtlas", rc_atlas_[i]);
        bind("g_RCWriteDistance", rc_distance_[i]);
        run(rc_trace_, rc_bounds_[i], 8U << i);
    }
    parent(0);
    gfxCommandBindKernel(gfx_, rc_resolve_);
    gfxCommandDispatch(gfx_, (screen_probes_.max_ray_count + 63) / 64, 1, 1);
}

void GI1::renderGUI(CapsaicinInternal &capsaicin) const noexcept
{
    // The GI methods compared: stock GI-1 on its two caches, and our rays filtered three ways, all
    // lit beyond direct light by SHaRC. Custom keeps the options given on the command line.
    int method = static_cast<int>(std::min(options_.gi1_quality, 5u));
    char const *methods[] = {"GI-1 (hash grid)", "GI-1 (SHaRC)", "ReBLUR, quarter res + CORTAO",
        "GI-1 screen probes + CORTAO", "Split RC + CORTAO", "Custom (command line)"};
    if (ImGui::Combo("GI method", &method, methods, 6))
        capsaicin.setOption<uint32_t>("gi1_quality", static_cast<uint32_t>(method));
}

void GI1::generateDispatch(GfxBuffer const &count_buffer, uint32_t const group_size) const
{
    gfxProgramSetParameter(gfx_, gi1_program_, "g_GroupSize", group_size);
    gfxProgramSetParameter(gfx_, gi1_program_, "g_CountBuffer", count_buffer);

    gfxCommandBindKernel(gfx_, generate_dispatch_kernel_);
    gfxCommandDispatch(gfx_, 1, 1, 1);
}

void GI1::generateDispatchRays(GfxBuffer const &count_buffer) const
{
    gfxProgramSetParameter(gfx_, gi1_program_, "g_CountBuffer", count_buffer);

    gfxCommandBindKernel(gfx_, generate_dispatch_rays_kernel_);
    gfxCommandDispatch(gfx_, 1, 1, 1);
}

void GI1::clearHashGridCache() const
{
    if (hash_grid_cache_.radiance_cache_hash_buffer_)
    {
        gfxCommandClearBuffer(gfx_, hash_grid_cache_.radiance_cache_hash_buffer_); // clear the radiance cache
        gfxCommandClearBuffer(gfx_, hash_grid_cache_.radiance_cache_packed_tile_count_buffer0_);
        gfxCommandClearBuffer(gfx_, hash_grid_cache_.radiance_cache_packed_tile_count_buffer1_);
    }
}
} // namespace Capsaicin
