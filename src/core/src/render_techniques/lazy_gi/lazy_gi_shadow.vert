// LazyGI for Capsaicin. Released under the same MIT terms as Capsaicin.
//
// Every triangle of the scene, in world space, as the sun sees it.

#define USE_INLINE_RT 0
#include "lazy_gi_shared.h"
#include "lazy_gi_shadow.hlsl"

ShadowParams main(uint vertex : SV_VertexID)
{
    uint tri = vertex / 3u, corner = vertex % 3u;
    float3 position = g_BvhTriangles[tri * 3u + corner].xyz;
    uint instanceIndex = asuint(g_BvhTriangles[tri * 3u + 0u].w);
    uint primitive = asuint(g_BvhTriangles[tri * 3u + 1u].w);
    uint flags = asuint(g_BvhTriangles[tri * 3u + 2u].w);

    ShadowParams params;
    params.position = float4(LazyGISunPosition(g_LazyGIConstants, g_ShadowCascade, position), 1.0f);
    params.uv = 0.0f.xx;
    params.material = LAZYGI_INVALID;
    if ((flags & 1u) != 0u)
    {
        Instance instance = g_InstanceBuffer[instanceIndex];
        TriangleUV vertices = fetchVerticesUV(instance, primitive);
        params.uv = corner == 0u ? vertices.uv0 : corner == 1u ? vertices.uv1 : vertices.uv2;
        params.material = instance.material_index;
    }
    return params;
}
