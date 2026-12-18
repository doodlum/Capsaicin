// NRD ReBLUR as the denoiser for traced glossy reflections. The pack kernel
// converts GI-1's reflection samples to ReBLUR inputs and the unpack kernel
// writes the filtered result where the built-in denoisers would.
#include "../../../../../../third_party/NRD/Shaders/NRD.hlsli"
RWTexture2D<float> g_NrdViewZ;
RWTexture2D<float4> g_NrdNormals, g_NrdSpecular;
Texture2D<float4> g_NrdFilteredSpec;

static const float3 reblurHitDistance = float3(3, 0.1f, 20); // NRD's default hit distance scaling.

[numthreads(8, 8, 1)]
void ReblurPack(uint2 p : SV_DispatchThreadID)
{
    if (any(p >= g_BufferDimensions)) return;
    bool valid = any(g_GeometryNormalBuffer[p].xyz);
    float z = valid ? toLinearDepth(g_DepthBuffer[p].x, g_NearFar) : 1e6f;
    float roughness = g_RoughnessBuffer[p].x;
    g_NrdViewZ[p] = z;
    g_NrdNormals[p] = NRD_FrontEnd_PackNormalAndRoughness(normalize(2 * g_ShadingNormalBuffer[p].xyz - 1), roughness, 0);
    if (!valid) return;
#ifdef GI1_REBLUR_CHECKER
    // ReBLUR reads specular from the white squares of a half-width texture.
    if (!GlossyReflections_QueueSample(p)) return;
    uint2 target = uint2(p.x >> 1, p.y);
#else
    uint2 target = p;
#endif
    float3 light;
    float distance;
    if (roughness <= g_GlossyReflectionsConstants.high_roughness_threshold)
    {
        float4 traced = g_GlossyReflections_SpecularBuffer[p];
        light = traced.rgb / max(1 - traced.rgb, 1e-3f); // Undo the tracer's range compression.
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
