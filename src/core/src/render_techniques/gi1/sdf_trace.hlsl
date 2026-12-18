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

// GI-1's software rays traced through the cascaded distance field of Godot SDFGI. The field is
// rebuilt on the GPU as the camera moves, so there is no BVH to build on the CPU. Each voxel
// keeps the triangle that filled it, so a hit still returns an instance, a primitive and
// barycentrics, and GI-1 shades it exactly as it shades a hardware hit.
#ifndef SDF_TRACE_HLSL
#define SDF_TRACE_HLSL
#include "sdf_field.hlsl"

// Surface normal at the ray origin, set by each pass before it traces.
static float3 brixNormal;
// Offset of the ray origin from its surface, in voxels of the cascade that holds it.
static const float sdfBias = 1.1f;

// Finest cascade whose grid holds a point in field space, keeping a margin for the bias.
uint SDFCascadeOf(float3 p)
{
    [loop] for(uint c=0;c<3;c++)
    {
        float3 v=p/HDStep(c)-HDOrigin(c)*8;
        if(all(v>=2)&&all(v<126)) return c;
    }
    return 3;
}

// TraceField without the soft visibility term. A larger hit threshold, or moving rays to coarser
// cascades after a few metres, saved under 0.1 ms in Sponza and darkened the result.
bool SDFMarch(float3 origin,float3 dir,uint first,float limit,out float3 hit,out uint cascade)
{
    float3 inv=(2*step(0,dir)-1)/max(abs(dir),1e-7f);
    float t=0;
    hit=0; cascade=first;
    [loop] for(uint c=first;c<4&&t<limit;c++)
    {
        float size=HDStep(c);
        float3 start=(origin+dir*t)/size-HDOrigin(c)*8;
        if(!InGrid(int3(floor(start)))) continue;
        float3 end=max(-start*inv,(128-start)*inv);
        float stop=min((limit-t)/size,min(end.x,min(end.y,end.z)));
        float u=0;
        [loop] for(uint j=0;j<512&&u<stop;j++)
        {
            float3 p=start+dir*u;
            float d=Field(p,c);
            if(d<0.05f) { hit=p; cascade=c; return true; }
            u+=d;
        }
        t+=size*(stop+0.0001f);
    }
    return false;
}
bool SWTraverse(RayInfo ray, bool shadow, out HitInfo hit, out float t)
{
    hit=(HitInfo)0;
    t=ray.range.y;
    // The field squashes the vertical axis by 1.5. Trace in its space, then return world distances.
    float3 dir=ray.direction*yScale;
    float scale=length(dir);
    dir/=scale;
    float3 normal=brixNormal/yScale;
    normal=dot(normal,normal)>1e-12f?normalize(normal):0;
    float3 origin=ray.origin*yScale;
    uint first=SDFCascadeOf(origin);
    // A surface fills the voxel around it, so the field is negative at the ray origin. Lift the
    // origin out of that voxel along the surface normal, further if the corner is thicker.
    float3 start=origin+normal*(sdfBias*HDStep(first));
    if(Field(start/HDStep(first)-HDOrigin(first)*8,first)<0.25f)
    {
        start=origin+normal*(2*sdfBias*HDStep(first));
#ifdef GI1_TINYBVH
        // Still inside: the origin sits in a corner, where the neighbouring surface's voxels reach
        // it. The march would stop at once on the pixel's own surface and shade it with its own
        // direct light, so walls glowed along every corner. Trace the ray exactly instead.
        if(Field(start/HDStep(first)-HDOrigin(first)*8,first)<0.25f)
            return TinyTraverse(ray,shadow,hit,t);
#endif
        // Without TinyBVH such corners keep the march's first hit, and glow with their own light.
        // Stepping out along the ray, and passing hits in the origin's own plane, both made the
        // breakfast room worse.
    }
    float limit=max(0,ray.range.y*scale-dot(start-origin,dir));
    float3 p; uint level;
    if(!SDFMarch(start,dir,first,limit,p,level)) return false;
    float cell=HDStep(level);
    float3 fieldHit=(p+HDOrigin(level)*8)*cell/yScale;
    t=max(0,dot(fieldHit-ray.origin,ray.direction));
    // The nearest filled voxel holds the triangle to shade.
    uint seed=g_SDFNearest[SDFIndex(uint3(clamp(int3(floor(p)),0,127)))+(level<<21)];
    if(!seed) return false;
    uint voxel=HDIndex(uint3(SDFUnpack(seed-1)),level);
#ifdef GI1_TINYBVH
    // Only a long, narrow triangle reached this voxel. The field cannot tell a slat from the gap
    // beside it, so trace the rest of the ray exactly against the triangles. Without TinyBVH the
    // voxel stays solid: thin geometry then blocks too much light, but none leaks through it.
    if(!(g_HDRegions[voxel]&63))
    {
        RayInfo rest=ray;
        rest.range.x=max(ray.range.x,t-3*cell);
        return TinyTraverse(rest,shadow,hit,t);
    }
#endif
    if(shadow) return true;
    uint id=g_HDVoxels[voxel];
    if(!id) return false;
    uint2 ref=g_HDTriangles[id-1];
    hit.instanceIndex=ref.x;
    hit.primitiveIndex=ref.y;
    Instance inst=g_InstanceBuffer[ref.x];
    Triangle tri=fetchVertices(inst,ref.y);
    float3x4 world=g_TransformBuffer[inst.transform_index];
    float3 a=transformPoint(tri.v0,world);
    float3 e=transformPoint(tri.v1,world)-a;
    float3 f=transformPoint(tri.v2,world)-a;
    float3 n=cross(e,f);
    // The field crosses zero about half a voxel in front of the surface. The triangle's plane gives
    // the exact distance when it lies within a voxel or two of that crossing.
    float facing=dot(n,ray.direction);
    if(abs(facing)>1e-12f)
    {
        float exact=dot(n,a-ray.origin)/facing;
        if(exact>0 && abs(exact-t)<2*cell) t=exact;
    }
    if(t>ray.range.y) return false;
    float3 pos=ray.origin+ray.direction*t;
    float2 uv=saturate(float2(dot(cross(pos-a,f),n),dot(cross(e,pos-a),n))/max(1e-24f,dot(n,n)));
    hit.barycentrics=uv/max(1,uv.x+uv.y);
    // The march starts in open space, so it reaches the outside of the voxel volume. A voxel can
    // hold a triangle facing away, such as the far side of a thin wall; shade it as front facing.
    hit.frontFace=true;
    return true;
}
#endif
