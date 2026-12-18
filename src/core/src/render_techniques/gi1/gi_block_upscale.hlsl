#ifndef GI_BLOCK_UPSCALE_HLSL
#define GI_BLOCK_UPSCALE_HLSL

// The upscale shared by both quality tiers. Each block of pixels was lit at one picked pixel (its
// nearest or farthest surface, by a checkerboard), and every full resolution pixel blends the
// 3x3 blocks around it: a tent about the picked pixels' own positions, times how close each
// picked pixel lies to this pixel's surface plane and how well the normals agree. As PoE2's
// screen space radiance cascades interpolate, only samples on the same surface contribute; the
// plane distance, unlike a depth difference, keeps slanted surfaces such as floors smooth.
RWTexture2D<float4> g_AmbientOcclusion; // the debug view, upscaled like the lighting

// CORTAO's bent normal, world space as 0.5 * n + 0.5 (w 1 where valid): the mean unoccluded
// direction at each full resolution pixel. As Lumen reads its screen probes along the bent normal
// of its short range AO, the diffuse lighting is read along it.
RWTexture2D<float4> g_CortaoBent;
uint g_UseCortaoBent;

float3 GIDiffuseNormal(uint2 pixel,float3 normal)
{
    if(g_UseCortaoBent==0) return normal;
    float4 bent=g_CortaoBent[pixel];
    return bent.w>0 ? normalize(2*bent.xyz-1) : normal;
}

float GIBlockWeight(uint2 pixel, float3 position, float3 normal, float z, uint2 source, uint block)
{
    float3 sourceNormal=g_GeometryNormalBuffer[source].xyz;
    if(!any(sourceNormal)) return 0;
    float2 offset=float2(source)-float2(pixel);
    float w=max(0,1.5f-abs(offset.x)/block)*max(0,1.5f-abs(offset.y)/block);
    float plane=abs(dot(normal,SplitPosition(source)-position));
    w*=exp(-plane/(0.01f*z+1e-3f));
    w*=pow(saturate(dot(normalize(2*sourceNormal-1),normal)),8);
    return w;
}
#endif
