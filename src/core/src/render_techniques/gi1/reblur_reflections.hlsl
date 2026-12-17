// NRD ReBLUR as the denoiser for traced glossy reflections. The pack kernel
// converts GI-1's reflection samples to ReBLUR inputs and the unpack kernel
// writes the filtered result where the built-in denoisers would.
#include "../../../../../../third_party/NRD/Shaders/NRD.hlsli"
RWTexture2D<float> g_NrdViewZ;
RWTexture2D<float4> g_NrdNormals, g_NrdSpecular;
Texture2D<float4> g_NrdFilteredSpec;

static const float3 reblurHitDistance = float3(3, 0.1f, 20); // NRD's default hit distance scaling.

// Full res, checkerboard: ReBLUR in place of all of GI-1's reflection filters.
[numthreads(8, 8, 1)]
void ReblurPack(uint2 p : SV_DispatchThreadID)
{
    if (any(p >= g_BufferDimensions)) return;
    bool valid = any(g_GeometryNormalBuffer[p].xyz);
    float z = valid ? toLinearDepth(g_DepthBuffer[p].x, g_NearFar) : 1e6f;
    float roughness = g_RoughnessBuffer[p].x;
    // Past the high threshold the resolve uses probe irradiance, not this filter's output: placing
    // those pixels beyond the denoising range lets ReBLUR skip them entirely.
    g_NrdViewZ[p] = roughness > g_GlossyReflectionsConstants.high_roughness_threshold ? 1e6f : z;
    g_NrdNormals[p] = NRD_FrontEnd_PackNormalAndRoughness(normalize(2 * g_ShadingNormalBuffer[p].xyz - 1), roughness, 0);
    if (!valid || !GlossyReflections_QueueSample(p)) return;
    uint2 target = uint2(p.x >> 1, p.y); // the white squares of a half-width texture
    float3 light;
    float distance;
    if (roughness <= g_GlossyReflectionsConstants.high_roughness_threshold)
    {
        float4 traced = g_GlossyReflections_SpecularBuffer[p];
        light = GlossyExpand(traced.rgb); // Undo the tracer's range compression.
        distance = traced.a < 0 ? 1e4f : min(traced.a, 1e4f);
    }
    else
    {
        // Too rough for a ray. The gather already stored its diffuse estimate.
        light = g_ReflectionBuffer[p].rgb;
        distance = 1;
    }
    if (any(isnan(light)) || any(isinf(light))) light = 0;
    float normalized = REBLUR_FrontEnd_GetNormHitDist(distance, z, reblurHitDistance, roughness);
    g_NrdSpecular[target] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(light, normalized, true);
}

[numthreads(8, 8, 1)]
void ReblurUnpack(uint2 p : SV_DispatchThreadID)
{
    if (any(p >= g_BufferDimensions) || !any(g_GeometryNormalBuffer[p].xyz)) return;
    if (g_RoughnessBuffer[p].x > g_GlossyReflectionsConstants.high_roughness_threshold) return;
    float3 light = REBLUR_BackEnd_UnpackRadianceAndNormHitDist(g_NrdFilteredSpec[p]).rgb;
    g_ReflectionBuffer[p] = float4(light, 1);
}
