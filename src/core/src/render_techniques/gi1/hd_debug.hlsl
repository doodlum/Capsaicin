/**********************************************************************
Copyright (c) 2025 Advanced Micro Devices, Inc. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
********************************************************************/

#ifndef HD_DEBUG_HLSL
#define HD_DEBUG_HLSL

// Debug views shared by the Godot SDFGI and HDDAGI ports.
// 4: the voxel scene as the probes see it (lit voxels along the camera ray)
// 5: surface normals of the voxel scene
// 6: gathered irradiance without albedo
// 7: probe spheres of the finest cascade, lit by their stored irradiance, over view 6
// Views 4 and up are written with alpha 2. The material pass then shows them as they are.
static const float hdRawDebug = 2.0f;

// Camera ray against the probe spheres of one cascade. Walks the probe cells with a DDA and
// tests the eight corner probes of each cell. Positions are in the cascade's tracing space.
// Returns the hit distance, or -1.
float HDProbeSpheres(float3 eye, float3 dir, float tmax, int3 origin, int3 dims, float spacing,
    float radius, out int3 probe, out float3 normal)
{
    probe  = 0;
    normal = 0;
    float3 g   = eye / spacing - float3(origin);
    float3 inv = 1.0f / select(abs(dir) > 1e-7f, dir, 1e-7f);
    float3 t0  = -g * inv;
    float3 t1  = (float3(dims - 1) - g) * inv;
    float  tn  = max(max(min(t0.x, t1.x), min(t0.y, t1.y)), max(min(t0.z, t1.z), 0.0f));
    float  tf  = min(min(max(t0.x, t1.x), max(t0.y, t1.y)), min(max(t0.z, t1.z), tmax / spacing));
    if (tn > tf) return -1;
    float  r     = radius / spacing;
    float  best  = 1e30f;
    int3   cell  = clamp(int3(floor(g + dir * tn)), 0, dims - 2);
    int3   stepv = select(dir > 0, 1, -1);
    float3 next  = (float3(cell) + select(dir > 0, 1.0f, 0.0f) - g) * inv;
    float3 delta = abs(inv);
    [loop]
    for (uint i = 0; i < 96; i++)
    {
        [unroll]
        for (uint k = 0; k < 8; k++)
        {
            int3   q  = cell + int3((k.xxx >> uint3(0, 1, 2)) & 1);
            float3 oc = g - float3(q);
            float  b  = dot(oc, dir);
            float  h  = b * b - (dot(oc, oc) - r * r);
            if (h < 0) continue;
            float t = -b - sqrt(h);
            if (t > 0 && t < best && t <= tf)
            {
                best   = t;
                probe  = q;
                normal = normalize(oc + dir * t);
            }
        }
        float tnext = min(next.x, min(next.y, next.z));
        if (tnext > best || tnext > tf) break;
        if (next.x == tnext) { cell.x += stepv.x; next.x += delta.x; }
        else if (next.y == tnext) { cell.y += stepv.y; next.y += delta.y; }
        else { cell.z += stepv.z; next.z += delta.z; }
        if (any(cell < 0) || any(cell > dims - 2)) break;
    }
    return best < 1e30f ? best * spacing : -1;
}

#endif // HD_DEBUG_HLSL
