// Godot 4.5's SDFGI voxelisation drawn with the raster pipeline, as Godot draws it
// (RenderForwardClustered::_render_sdfgi, scene_forward_clustered.glsl MODE_RENDER_SDF): an
// orthographic draw of the region along each axis, one pixel a cell, double sided, no colour
// output. The rasteriser decides coverage and interpolates the view space position, so a fragment
// lands in the cell Godot's does on the same hardware. Built as gi1.vert/gi1.frag with GODOT45_RASTER.

#ifndef USE_INLINE_RT
#define USE_INLINE_RT 1
#endif

#include "gi1_shared.h"

//!
//! GI-1 shader bindings.
//!

float3 g_Eye;
float2 g_NearFar;
uint   g_GroupSize;
uint   g_FrameIndex;
float3 g_PreviousEye;
int2   g_BlurDirection;
uint2  g_BufferDimensions;
uint   g_UseDirectLighting;
uint   g_UseTemporalFeedback;

Texture2D g_DepthBuffer;
Texture2D g_GeometryNormalBuffer;
Texture2D g_ShadingNormalBuffer;
Texture2D g_VelocityBuffer;
Texture2D g_RoughnessBuffer;
Texture2D g_OcclusionAndBentNormalBuffer;
Texture2D g_NearFieldGlobalIlluminationBuffer;
Texture2D g_VisibilityBuffer;
Texture2D g_PreviousDepthBuffer;
Texture2D g_PreviousNormalBuffer;
Texture2D g_PreviousDetailsBuffer;
Texture2D g_PreviousRoughnessBuffer;

StructuredBuffer<uint> g_CountBuffer;

StructuredBuffer<uint>     g_IndexBuffer;
StructuredBuffer<Vertex>   g_VertexBuffer;
uint                       g_VertexDataIndex;
StructuredBuffer<Instance> g_InstanceBuffer;
StructuredBuffer<Material> g_MaterialBuffer;
StructuredBuffer<float3x4> g_TransformBuffer;
StructuredBuffer<float>    g_Exposure;

RWTexture2D<float4>                     g_IrradianceBuffer;
RWTexture2D<float4>                     g_ReflectionBuffer;
Texture2D                               g_PreviousReflectionBuffer;
RWStructuredBuffer<uint4>               g_DrawCommandBuffer;
RWStructuredBuffer<DispatchCommand>     g_DispatchCommandBuffer;
RWStructuredBuffer<DispatchRaysCommand> g_DispatchRaysCommandBuffer;
RWTexture2D<float4>                     g_GlobalIlluminationBuffer;
Texture2D                               g_PrevCombinedIlluminationBuffer;

RaytracingAccelerationStructure g_Scene;

TextureCube g_EnvironmentBuffer;
TextureCube g_PrefilteredEnvironmentBuffer;
Texture2D   g_TextureMaps[] : register(space99);

SamplerState g_NearestSampler;
SamplerState g_TextureSampler; // Is a linear sampler

//required for normalized brdf evaluation in reservoir.hlsl
Texture2D g_LutBuffer;
SamplerState g_LinearSampler;

ConstantBuffer<GI1Constants>               g_GI1Constants;
ConstantBuffer<ScreenProbesConstants>      g_ScreenProbesConstants;
ConstantBuffer<HashGridCacheConstants>     g_HashGridCacheConstants;
ConstantBuffer<WorldSpaceReSTIRConstants>  g_WorldSpaceReSTIRConstants;
ConstantBuffer<GlossyReflectionsConstants> g_GlossyReflectionsConstants;
ConstantBuffer<GlossyReflectionsAtrousConstants> g_GlossyReflectionsAtrousConstants;

#define g_ViewProjection                g_GI1Constants.view_proj
#define g_PreviousViewProjection        g_GI1Constants.view_proj_prev
#define g_ViewProjectionInverse         g_GI1Constants.view_proj_inv
#define g_PreviousViewProjectionInverse g_GI1Constants.view_proj_inv_prev
#define g_Reprojection                  g_GI1Constants.reprojection

//!
//! GI-1 shader includes.
//!

#define LIGHT_SAMPLER_ENABLE_RESERVOIR
#include "components/light_sampler_grid_stream/light_sampler_grid_stream.hlsl"
#include "components/blue_noise_sampler/blue_noise_sampler.hlsl"
#include "components/random_number_generator/random_number_generator.hlsl"
#include "geometry/geometry.hlsl"
#include "geometry/mesh.hlsl"
#include "lights/lights.hlsl"
#include "materials/materials.hlsl"
#include "materials/material_sampling.hlsl"
#include "math/color.hlsl"
#include "math/hash.hlsl"
#include "math/spherical_harmonics.hlsl"
#include "math/pack.hlsl"
#include "ray_tracing/trace_ray.hlsl"

#include "gi1.hlsl"
#include "screen_probes.hlsl"
#include "hash_grid_cache.hlsl"
#include "world_space_restir.hlsl"
#include "glossy_reflections.hlsl"
#include "gi_denoiser.hlsl"

#define MAX_HIT_DISTANCE 1e9f
#include "radiance_cascades.hlsl"
#include "software_trace.hlsl"

#include "godot45.hlsl"

struct G45RasterVaryings
{
    float4 position : SV_Position;
    float3 view : VIEW;     // Godot's vertex_interp: modelview * vertex
    float3 normal : NORMAL; // world space; Godot's cam_normal is inv_view * normal_interp
    float2 uv : TEXCOORD0;
    nointerpolation uint instance : INSTANCE;
};

// g_G45Rast: the camera (its origin, in the bounds' axes) and sdf_to_bounds' scale and offset,
// per bounds axis: g_G45RastEye, g_G45RastScale, g_G45RastOffset; xyz are the bounds' axes.
float4 g_G45RastEye;
float4 g_G45RastScale;
float4 g_G45RastOffset;
float4 g_G45RastHalf; // the orthographic projection's scales: 1 / h, 1 / v (as 2 / (r - l)), 1 / depth

#ifdef G45_RASTER_VS
G45RasterVaryings G45Raster(uint vid : SV_VertexID)
{
    G45RasterVaryings o;
    uint2 ref = g_G45Triangles[vid / 3];
    uint corner = vid % 3;
    Instance inst = g_InstanceBuffer[ref.x];
    float3x4 tr = g_TransformBuffer[inst.transform_index];
    TriangleNormUV tri = fetchVerticesNormUV(inst, ref.y);
    float3 v = corner == 0 ? tri.v0 : corner == 1 ? tri.v1 : tri.v2;
    float3 n = corner == 0 ? tri.n0 : corner == 1 ? tri.n1 : tri.n2;
    float2 uv = corner == 0 ? tri.uv0 : corner == 1 ? tri.uv1 : tri.uv2;
    uint axis = g_G45Axis, right = (axis + 1) % 3, up = (axis + 2) % 3;
    // view_matrix is the camera's inverse: rows right, up, axis, less the camera; modelview takes the
    // model's rows in that order, its translation the model's plus the view's.
    uint rows[3] = {right, up, axis};
    float3 view;
    for (uint i = 0; i < 3; i++)
    {
        uint a = rows[i];
        float4 m = float4(tr[a][0], tr[a][1], tr[a][2], tr[a][3]);
        float t = m.w + -g_G45RastEye[a];
        view[i] = ((m.x * v.x + m.y * v.y) + m.z * v.z) + t;
    }
    o.view = view;
    // set_orthogonal(-h, h, -v, v, 0, d): x / h, y / v; depth 0 at the camera to 1 at the far face.
    o.position = float4(view.x * g_G45RastHalf.x, view.y * g_G45RastHalf.y, -view.z * g_G45RastHalf.z, 1.0f);
    o.normal = transformNormal(n, tr);
    o.uv = uv;
    o.instance = ref.x;
    return o;
}
#endif

#ifdef G45_RASTER_PS
void G45Raster(G45RasterVaryings i)
{
    uint axis = g_G45Axis, right = (axis + 1) % 3, up = (axis + 2) % 3;
    // local_pos = sdf_to_bounds * vec4(vertex, 1); grid_pos = sdf_offset + ivec3(local_pos * sdf_size)
    float3 viewByAxis;
    viewByAxis[right] = i.view.x;
    viewByAxis[up] = i.view.y;
    viewByAxis[axis] = i.view.z;
    float3 local = g_G45RastScale.xyz * viewByAxis + g_G45RastOffset.xyz;
    int3 size = g_G45To.xyz - g_G45From.xyz;
    int3 grid = g_G45From.xyz + int3(local * float3(size));
    if (any(grid < g_G45From.xyz) || any(grid >= g_G45To.xyz)) return;
    Instance inst = g_InstanceBuffer[i.instance];
    Material mat = g_MaterialBuffer[inst.material_index];
    uint albedoTex = asuint(mat.albedo.w);
    float4 texel = 1.0f;
    if (albedoTex != uint(-1))
        texel = g_TextureMaps[NonUniformResourceIndex(albedoTex)].Sample(g_G45MaterialSampler, i.uv);
    bool masked = asuint(mat.normal_alpha_side.w) != 0 && g_G45.pad0 != 10; // TEMP grey: Godot's grey test has no alpha
    if (masked && mat.normal_alpha_side.y * texel.w < 0.5f) return; // alpha scissor
    float3 albedo = mat.albedo.xyz * texel.xyz;
    float4 areaEmissivity = emissiveAlphaScaled(mat, 0.0f.xx);
    uint emissiveTex = asuint(areaEmissivity.w);
    float3 emission = areaEmissivity.xyz;
    if (emissiveTex != uint(-1) && any(emission > 0.0f))
        emission *= g_TextureMaps[NonUniformResourceIndex(emissiveTex)].Sample(g_G45MaterialSampler, i.uv).xyz;
    if (g_G45.pad0 == 10) albedo = 0.5f; // TEMP grey
    G45WriteFragment(grid, albedo, normalize(i.normal), emission);
}
#endif
