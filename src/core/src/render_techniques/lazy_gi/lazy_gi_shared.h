// LazyGI for Capsaicin. Released under the same MIT terms as Capsaicin.

#ifndef LAZY_GI_SHARED_H
#define LAZY_GI_SHARED_H

#include "gpu_shared.h"

// LazyGI: camera centred cascades of world space irradiance probes, traced in software against a GPU built
// BVH, updated lazily under a fixed per frame ray budget.

#define LAZYGI_MAX_CASCADES    8
#define LAZYGI_RAYS_PER_PROBE  256
#define LAZYGI_IRR_INTERIOR    6  // irradiance texels per probe side (plus a one texel border)
#define LAZYGI_IRR_TILE        8
#define LAZYGI_VIS_INTERIOR    14 // visibility (distance moments) texels per probe side (plus a border)
#define LAZYGI_VIS_TILE        16
#define LAZYGI_RAD_INTERIOR    30 // texels per side of what a probe holds for reflections (plus a border)
#define LAZYGI_RAD_TILE        32
#define LAZYGI_RAD_SHARPNESS   229.6f // as below, for these: as wide as they are apart
#define LAZYGI_VIS_SHARPNESS   50.0f // cosine power of what a texel of it gathers
#define LAZYGI_SKY_SIZE        128 // the filtered sky's face
#define LAZYGI_SKY_MIPS        6
#define LAZYGI_BLOCK           8  // upscale block side (pixels)
#define LAZYGI_BVH_ROW         32768u // groups a row of the build's dispatches (one row holds 4 million triangles)
#define LAZYGI_BVH_STACK       64
#define LAZYGI_INVALID         0xFFFFFFFFu
#define LAZYGI_IRR_GAMMA       5.0f // irradiance is stored as E^(1/gamma): blended and filtered perceptually
#define LAZYGI_MAX_MOVES       8  // relocations before a probe stays where it is
#define LAZYGI_MAX_EVENTS      4095 // probe events reported to the CPU a frame
#define LAZYGI_STATS           4u   // probe counts a cascade (while the probes are shown): active, moved off the
                                    // grid, inside geometry, nearer a surface than relocation wants
#define LAZYGI_UNSETTLED       (LAZYGI_MAX_EVENTS + 1u + LAZYGI_MAX_CASCADES * LAZYGI_STATS) // sum (in 4096ths), count
#define LAZYGI_SHOW_LIGHTING   1u   // probe view: the light a white wall would get from it
#define LAZYGI_SHOW_STATE      2u   // probe view: coloured by its state
#define LAZYGI_EVENT_RETRACE   1u   // trace all its rays again
#define LAZYGI_EVENT_INACTIVE  2u
#define LAZYGI_EVENT_ACTIVE    3u   // (and trace all its rays again)

// Trace list entry: x = probe index | slice << 24 (slice ignored for a full trace), y = the probe's cycle
// Probe info: bits 0-15 back facing rays, bit 16 traced at least once, bit 17 inactive
// Probe data: xyz offset from its grid position (world units), w the first cycle it may move again
// Probe events: [0] count, then probe | event << 24 (LAZYGI_MAX_EVENTS), then LAZYGI_STATS counts a cascade

#define LAZYGI_SUN_CASCADES 4
#define LAZYGI_SUN_SIDE     2048   // texels of a cascade's side
#define LAZYGI_SUN_RANGE    500.0f // depth to either side of the camera

struct LazyGIConstants
{
    float4   sun_direction;       // towards the sun; w 1: its shadow map lights the screen
    float4   sun_right;
    float4   sun_up;
    float4   sun_window[LAZYGI_SUN_CASCADES]; // centre along right and up, half the side
    float4x4 inv_view_proj;
    float4   eye;                 // .w unused
    uint2    dimensions;
    uint     frame_index;
    uint     cascade_count;
    int4     probe_counts;        // xyz probes per cascade side, w probes per cascade
    float4   cascade_origin[LAZYGI_MAX_CASCADES]; // xyz the point the cascades follow, w spacing
    float4   grid_scale;          // xyz a cell's sides in the first cascade, in spacings, w: 1 rays turn every cycle
    float4   grid_offset;         // xyz where the first cascade's probe coordinate 0 is, w: 1 it is a fixed volume
    int4     cascade_base[LAZYGI_MAX_CASCADES];   // xyz world probe coordinate of grid index 0
    uint     full_count;          // entries tracing all their rays (first in the list)
    uint     slice_count;         // entries tracing one slice
    uint     slice_rays;          // rays in a slice (k)
    uint     slice_stride;        // slices per probe (256 / k)
    float    hysteresis;          // per frame
    float    vis_sharpness;
    float    normal_bias;         // world units
    float    view_bias;
    uint     delta_light_start;
    uint     delta_light_count;
    uint     triangle_count;
    uint     multibounce;
    uint     relocation;          // probes move out of geometry
    uint     classification;      // probes in geometry or far from any surface turn inactive
    float    min_frontface_distance; // relocation keeps probes at least this far (world units) from surfaces
    float    irradiance_threshold; // a texel change above this (perceptual units) cuts its hysteresis
    float    brightness_threshold; // a texel change above this is damped (one update cannot jump far)
    uint     upscale;             // gather at two pixels of each 8x8 block (nearest, farthest), then upscale
    uint     blocks_x;            // 8x8 blocks across the screen
    float    variability_threshold; // a probe whose lighting changes by more than this fraction asks for a full retrace
    float    variability_scale;   // change (a fraction) at which its hysteresis reaches zero
    float    variability_rate;    // the change's running average: the new frame's share
    uint     show_probes;         // 0 off, or LAZYGI_SHOW_*
    uint     show_cascade;        // the cascade shown (cascade_count or more: all)
    uint     reflections;         // shiny surfaces reflect the probes' light
    uint     pad_reflections;
    uint     reflection_rays;     // rays a pixel of a smooth surface traces, blended with the probes
    float    reflection_max_roughness; // from here on the probes give all of a reflection
    float    reflection_random_roughness; // the rays spread at random as if up to this rough (0: mirror)
    uint     one_probe;           // one random probe answers: 1 at reflection ray hits, 2 for reflections too, 3 for all
    uint     random_rays;         // seven rays in eight look in new directions every cycle of slices
    uint     sky_in_probes;       // the probes hold the sky's light too, instead of how much of it is in sight
    uint     occlusion;           // the probes' light is dimmed by the ambient occlusion
    uint     reflection_bounces;  // what a surface seen in a reflection reflects: 0 nothing, 1 the probes, 2 a ray
};

#define LAZYGI_OCCLUSION_RADIUS 0.2f // of the screen's height

struct LazyGIOcclusionConstants
{
    float4x4 view;
    float2   projection;        // the projection's scale, x and y
    float    depth_scale;       // one over the linear depth is depth * depth_scale + depth_offset
    float    depth_offset;
    uint     packed_resolution; // 16:16
    uint     random_seed;
    uint     mip_count;
    float    view_z;            // -1 where the camera looks down +z
};

#endif // LAZY_GI_SHARED_H
