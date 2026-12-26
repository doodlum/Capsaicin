// LazyGI for Capsaicin. Released under the same MIT terms as Capsaicin.
//
// Circular occluder ray traced ambient occlusion, for the contact shadows that are finer than the probes' spacing.
// The files in CORTAO are Carbon Engine's, unchanged but for their include paths. Its view space looks down -z.

#ifndef LAZY_GI_OCCLUSION_HLSL
#define LAZY_GI_OCCLUSION_HLSL

#include "lazy_gi_shared.h"

ConstantBuffer<LazyGIOcclusionConstants> g_OcclusionConstants;
Texture2D    g_ShadingNormalBuffer;
SamplerState g_PointBorderSampler;

#define O g_OcclusionConstants

float3 CortaoLoadNormal(int2 pixel)
{
    float3 normal = normalize(2.0f * g_ShadingNormalBuffer.Load(int3(pixel, 0)).xyz - 1.0f);
    return normalize(mul((float3x3)O.view, normal)) * float3(1.0f, 1.0f, O.view_z);
}

#endif // LAZY_GI_OCCLUSION_HLSL
