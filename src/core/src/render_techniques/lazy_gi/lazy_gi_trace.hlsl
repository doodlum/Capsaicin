// LazyGI for Capsaicin. Released under the same MIT terms as Capsaicin.
//
// Software ray traversal of the LazyGI BVH (lazy_gi_bvh.comp). Requires g_BvhNodes, g_BvhTriangles and the
// scene's instance, material and texture data (for alpha tested triangles).

#ifndef LAZY_GI_TRACE_HLSL
#define LAZY_GI_TRACE_HLSL

#ifndef LAZYGI_FRONT_FACE_SIGN
#define LAZYGI_FRONT_FACE_SIGN 1.0f // which winding is the front (+1: the triangle's determinant positive)
#endif

struct LazyGIHit
{
    float  t;
    uint   instance;
    uint   primitive;
    float2 barycentrics;
    bool   frontFace;
    bool   twoSided;
};

// Slab test: the entry distance, or a miss
bool LazyGIRayBox(float3 origin, float3 inverseDirection, float3 boxMin, float3 boxMax, float tMax, out float tEnter)
{
    float3 t0 = (boxMin - origin) * inverseDirection;
    float3 t1 = (boxMax - origin) * inverseDirection;
    float3 tNear = min(t0, t1), tFar = max(t0, t1);
    tEnter = max(max(tNear.x, tNear.y), max(tNear.z, 0.0f));
    float tExit = min(min(tFar.x, tFar.y), min(tFar.z, tMax));
    return tEnter <= tExit;
}

// Alpha tested triangle: Capsaicin's rule (single sided alpha surfaces drop their back face, then the mask)
bool LazyGIAlphaPass(uint instanceIndex, uint primitive, float2 barycentrics, bool frontFace)
{
    Instance instance = g_InstanceBuffer[instanceIndex];
    Material material = g_MaterialBuffer[instance.material_index];
    if (!frontFace && asuint(material.normal_alpha_side.z) == 0u)
    {
        return false;
    }
    TriangleUV vertices = fetchVerticesUV(instance, primitive);
    float2 uv = interpolate(vertices.uv0, vertices.uv1, vertices.uv2, barycentrics);
    MaterialAlpha mask = MakeMaterialAlpha(material, uv);
    return mask.alpha > 0.5f;
}

// Closest hit (anyHit: the first hit found, for shadows)
bool LazyGITraceInternal(float3 origin, float3 direction, float tMax, bool anyHit, out LazyGIHit hit)
{
    hit = (LazyGIHit)0;
    hit.t = tMax;
    bool found = false;
    float3 inverseDirection = 1.0f / select(abs(direction) < 1e-12f, select(direction >= 0.0f, 1e-12f, -1e-12f), direction);

    uint stack[LAZYGI_BVH_STACK];
    uint depth = 0;
    float tEnter;
    if (!LazyGIRayBox(origin, inverseDirection, g_BvhNodes[0].xyz, g_BvhNodes[1].xyz, tMax, tEnter))
    {
        return false;
    }
    stack[depth++] = 0u;

    while (depth > 0u)
    {
        uint node = stack[--depth];
        float4 lo = g_BvhNodes[node * 2u + 0u];
        float4 hi = g_BvhNodes[node * 2u + 1u];
        if (asuint(hi.w) == LAZYGI_INVALID)
        {
            // A leaf: its triangle
            uint tri = asuint(lo.w);
            float4 a = g_BvhTriangles[tri * 3u + 0u];
            float4 b = g_BvhTriangles[tri * 3u + 1u];
            float4 c = g_BvhTriangles[tri * 3u + 2u];
            float3 e1 = b.xyz - a.xyz, e2 = c.xyz - a.xyz;
            float3 p = cross(direction, e2);
            float det = dot(e1, p);
            if (abs(det) < 1e-14f) continue;
            float inverseDet = 1.0f / det;
            float3 s = origin - a.xyz;
            float u = dot(s, p) * inverseDet;
            if (u < 0.0f || u > 1.0f) continue;
            float3 q = cross(s, e1);
            float v = dot(direction, q) * inverseDet;
            if (v < 0.0f || u + v > 1.0f) continue;
            float t = dot(e2, q) * inverseDet;
            if (t < 0.0f || t >= hit.t) continue;
            uint flags = asuint(c.w);
            bool frontFace = det * LAZYGI_FRONT_FACE_SIGN > 0.0f;
            if ((flags & 1u) != 0u && !LazyGIAlphaPass(asuint(a.w), asuint(b.w), float2(u, v), frontFace)) continue;
            hit.t = t;
            hit.instance = asuint(a.w);
            hit.primitive = asuint(b.w);
            hit.barycentrics = float2(u, v);
            hit.frontFace = frontFace;
            hit.twoSided = (flags & 2u) != 0u;
            found = true;
            if (anyHit) return true;
            continue;
        }

        // An internal node: its children nearest first
        uint left = asuint(lo.w), right = asuint(hi.w);
        float tLeft, tRight;
        bool hitLeft = LazyGIRayBox(origin, inverseDirection, g_BvhNodes[left * 2u].xyz, g_BvhNodes[left * 2u + 1u].xyz, hit.t, tLeft);
        bool hitRight = LazyGIRayBox(origin, inverseDirection, g_BvhNodes[right * 2u].xyz, g_BvhNodes[right * 2u + 1u].xyz, hit.t, tRight);
        if (hitLeft && hitRight)
        {
            if (tLeft > tRight)
            {
                uint swap = left;
                left = right;
                right = swap;
            }
            if (depth + 2u <= LAZYGI_BVH_STACK)
            {
                stack[depth++] = right;
                stack[depth++] = left;
            }
        }
        else if (hitLeft && depth < LAZYGI_BVH_STACK)
        {
            stack[depth++] = left;
        }
        else if (hitRight && depth < LAZYGI_BVH_STACK)
        {
            stack[depth++] = right;
        }
    }
    return found;
}

bool LazyGITraceClosest(float3 origin, float3 direction, float tMax, out LazyGIHit hit)
{
    return LazyGITraceInternal(origin, direction, tMax, false, hit);
}

bool LazyGITraceShadow(float3 origin, float3 direction, float tMax)
{
    LazyGIHit hit;
    return LazyGITraceInternal(origin, direction, tMax, true, hit);
}

#endif // LAZY_GI_TRACE_HLSL
