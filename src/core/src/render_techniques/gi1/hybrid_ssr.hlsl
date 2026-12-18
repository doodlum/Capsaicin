// Hybrid reflections after AMD's FidelityFX SSSR. Each stochastic GGX ray runs
// AMD's hierarchical depth march first. A hit its validation trusts is shaded
// from last frame's image, and every other ray is traced in the world.
#define SSR_STEPS 128     // Maximum depth lookups per ray.
#define SSR_OCCUPANCY 4   // Leave the march when this few lanes of the wave remain.
#define SSR_CONFIDENCE 0.5f // Below this the world ray decides.
// The reflection kernel's root signature is nearly full, so everything the
// tracer needs lives in one atlas. Level zero sits at the origin and the
// others are stacked to its right. Alpha is the nearest device depth. At level zero
// the colour is last frame's light at that pixel, negative where unusable.
// The unused bottom right corner holds the tracer's parameters: four rows of
// the view projection matrix, four of its inverse, then the thickness and debug settings.
Texture2D<float4> g_SsrDepth;
RWTexture2D<float4> g_SsrWrite;
uint g_SsrLevel;
float g_SsrThickness; // Assumed surface thickness in metres.
uint g_SsrDebug; // Colour reflections by how the ray was settled.

static const float ssrSky = 0; // Reversed depth.

uint2 SsrSize(uint level) { return max(1u.xx, g_BufferDimensions >> level); }

float4 SsrParameter(uint index)
{
    return g_SsrDepth.Load(int3(g_BufferDimensions.x + index, g_BufferDimensions.y - 1, 0));
}

uint2 SsrOrigin(uint level)
{
    uint2 origin = 0;
    if (level > 0) origin.x = g_BufferDimensions.x;
    for (uint i = 1; i < level; ++i) origin.y += SsrSize(i).y;
    return origin;
}

float SsrNearest(uint level, uint2 cell)
{
    return g_SsrDepth.Load(int3(SsrOrigin(level) + min(cell, SsrSize(level) - 1), 0)).a;
}

// Last frame's lit colour of a visible surface, if it was visible then too.
float3 SsrPreviousLight(uint2 pixel)
{
    float3 encoded = g_GeometryNormalBuffer[pixel].xyz;
    float3 normal = normalize(2 * encoded - 1);
    float2 uv = (pixel + 0.5f) / g_BufferDimensions;
    float2 previous = uv - g_VelocityBuffer[pixel].xy;
    if (any(previous <= 0) || any(previous >= 1)) return -1;
    float expected = toLinearDepth(transformPointProjection(uv, g_DepthBuffer[pixel].x, g_Reprojection).z, g_NearFar);
    float stored = toLinearDepth(g_PreviousDepthBuffer.SampleLevel(g_NearestSampler, previous, 0).x, g_NearFar);
    float3 before = normalize(2 * g_PreviousNormalBuffer.SampleLevel(g_NearestSampler, previous, 0).xyz - 1);
    if (dot(before, normal) < 0.5f || abs(stored - expected) > 0.05f * expected) return -1;
    float3 light = g_PrevCombinedIlluminationBuffer.SampleLevel(g_NearestSampler, previous, 0).xyz;
    return all(isfinite(light)) ? max(light, 0) : -1;
}

// Level zero stores the depth buffer. Each coarser level
// keeps the nearest of its children, including the odd row and column.
[numthreads(8, 8, 1)]
void SsrDepth(uint2 p : SV_DispatchThreadID)
{
    uint2 size = SsrSize(g_SsrLevel);
    if (any(p >= size)) return;
    float depth = ssrSky;
    float3 light = -1;
    if (g_SsrLevel == 0)
    {
        if (any(g_GeometryNormalBuffer[p].xyz))
        {
            depth = g_DepthBuffer[p].x;
            light = SsrPreviousLight(p);
        }
    }
    else
    {
        uint2 source = SsrSize(g_SsrLevel - 1);
        uint2 from = SsrOrigin(g_SsrLevel - 1);
        [unroll] for (uint y = 0; y < 3; ++y)
        {
            [unroll] for (uint x = 0; x < 3; ++x)
            {
                uint2 q = 2 * p + uint2(x, y);
                bool edge = (x < 2 || p.x == size.x - 1) && (y < 2 || p.y == size.y - 1);
                if (edge && all(q < source)) depth = max(depth, g_SsrWrite[from + q].a);
            }
        }
    }
    g_SsrWrite[SsrOrigin(g_SsrLevel) + p] = float4(light, depth);
    if (g_SsrLevel == 0 && !any(p))
    {
        uint2 corner = uint2(g_BufferDimensions.x, g_BufferDimensions.y - 1);
        for (uint i = 0; i < 4; ++i)
        {
            g_SsrWrite[corner + uint2(i, 0)] = g_ViewProjection[i];
            g_SsrWrite[corner + uint2(4 + i, 0)] = g_ViewProjectionInverse[i];
        }
        g_SsrWrite[corner + uint2(8, 0)] = float4(g_SsrThickness, g_SsrDebug, 0, 0);
    }
}

float FFX_SSSR_LoadDepth(int2 cell, int level) { return SsrNearest(level, uint2(max(cell, 0))); }
float3 FFX_SSSR_LoadWorldSpaceNormal(int2 pixel) { return normalize(2 * g_GeometryNormalBuffer[pixel].xyz - 1); }

static float4x4 ssrInverse;
// The validation only measures a distance, so world space serves as well as view space.
float3 FFX_SSSR_ScreenSpaceToViewSpace(float3 p)
{
    float4 world = mul(ssrInverse, float4(2 * p.x - 1, 1 - 2 * p.y, p.z, 1));
    return world.xyz / world.w;
}

#include "ffx_sssr_march.hlsl"

static uint ssrWhy = 0; // Debug: 1 left the screen, 2 not trusted, 3 no usable start.

// March one ray from a pixel. Returns whether the hit can stand in for a world ray.
// range limits the march in metres; 0 marches until the ray leaves the screen.
bool SsrTrace(uint2 pixel, float3 direction, bool mirror, out uint2 hitPixel, out float hitDistance, uint steps = SSR_STEPS,
    float range = 0)
{
    ssrWhy = 3;
    hitPixel = 0;
    hitDistance = 0;
    ssrInverse = float4x4(SsrParameter(4), SsrParameter(5), SsrParameter(6), SsrParameter(7));
    float4x4 projection = float4x4(SsrParameter(0), SsrParameter(1), SsrParameter(2), SsrParameter(3));
    float2 size = g_BufferDimensions;
    float3 origin = float3((pixel + 0.5f) / size, SsrNearest(0, pixel));
    if (origin.z <= 0) return false;
    float3 world = FFX_SSSR_ScreenSpaceToViewSpace(origin);
    float4 from = mul(projection, float4(world, 1));
    float4 along = mul(projection, float4(direction, 0));
    // AMD projects a point one unit along the ray. Stay in front of the camera.
    float unit = along.w < 0 ? min(1.0f, -0.5f * from.w / along.w) : 1.0f;
    float4 to = from + unit * along;
    float3 end = float3(0.5f * to.x / to.w + 0.5f, 0.5f - 0.5f * to.y / to.w, to.z / to.w);
    bool valid;
    // t = 1 is unit metres along the ray, and t grows with distance.
    float limit = range > 0 ? range / unit : FFX_SSSR_FLOAT_MAX;
    if (along.w < 0) limit = min(limit, -0.95f * from.w / (unit * along.w)); // Stay in front of the camera.
    float3 hit = FFX_SSSR_HierarchicalRaymarch(origin, end - origin, mirror, size, 0, SSR_OCCUPANCY, steps, limit, valid);
    if (any(hit.xy <= 0) || any(hit.xy >= 1)) { ssrWhy = 1; return false; }
    ssrWhy = 2;
    float confidence = valid ? FFX_SSSR_ValidateHit(hit, origin.xy, direction, size, SsrParameter(8).x) : 0;
    if (!(confidence >= SSR_CONFIDENCE)) return false;
    hitPixel = min(uint2(hit.xy * size), g_BufferDimensions - 1);
    hitDistance = length(FFX_SSSR_ScreenSpaceToViewSpace(hit) - world);
    return range <= 0 || hitDistance <= range;
}

// Last frame's light at a hit, if that surface was visible then.
bool SsrHitLight(uint2 pixel, out float3 light)
{
    light = g_SsrDepth.Load(int3(pixel, 0)).rgb;
    return light.r >= 0;
}
