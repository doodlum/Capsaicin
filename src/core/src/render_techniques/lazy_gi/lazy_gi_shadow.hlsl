// LazyGI for Capsaicin. Released under the same MIT terms as Capsaicin.

#ifndef LAZY_GI_SHADOW_HLSL
#define LAZY_GI_SHADOW_HLSL

ConstantBuffer<LazyGIConstants> g_LazyGIConstants;
uint                            g_ShadowCascade;
StructuredBuffer<float4>        g_BvhTriangles;
StructuredBuffer<uint>          g_IndexBuffer;
StructuredBuffer<Vertex>        g_VertexBuffer;
uint                            g_VertexDataIndex;
StructuredBuffer<Instance>      g_InstanceBuffer;
StructuredBuffer<float3x4>      g_TransformBuffer;
StructuredBuffer<Material>      g_MaterialBuffer;
Texture2D                       g_TextureMaps[] : register(space99);
SamplerState                    g_TextureSampler;

#include "geometry/mesh.hlsl"
#include "materials/material_evaluation.hlsl"
#include "lazy_gi_sun.hlsl"

struct ShadowParams
{
    float4               position : SV_Position;
    float2               uv : TEXCOORD0;
    nointerpolation uint material : MATERIAL_ID;
};

#endif // LAZY_GI_SHADOW_HLSL
