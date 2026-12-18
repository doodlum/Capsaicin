/**************************************************************************/
/*  physx_gi_effect.cpp                                                   */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

// Adapted from Wild Ox PXTGI walk_world, feature/physx5-module at 5f48a869.
// Triangle leaves preserve GI-1's instance, primitive, UV and alpha semantics.
#ifdef GI1_SOFTWARE
#if defined(GI1_SDF_TRACE)
#ifdef GI1_TINYBVH
#define SWTraverse TinyTraverse
#include "tiny_traversal.hlsl"
#undef SWTraverse
#endif
#include "sdf_trace.hlsl"
#elif defined(GI1_BRIXELIZER)
#include "brixelizer_trace.hlsl"
#ifdef GI1_TINYBVH
#define SWTraverse TinyReflectionTraverse
#include "tiny_traversal.hlsl"
#undef SWTraverse
#endif
#elif defined(GI1_TINYBVH)
#include "tiny_traversal.hlsl"
#else
struct SWNode { float4 lx,ly,lz,hx,hy,hz; uint4 child; };
struct SWTriangle { float3 a; uint inst; float3 e1; uint prim; float3 e2; uint pad; };
StructuredBuffer<SWNode> g_SWNodes;
StructuredBuffer<SWTriangle> g_SWTriangles;

float4 SWEntries(SWNode n,float3 o,float3 inv,float limit)
{
    float4 ax=(n.lx-o.x)*inv.x, bx=(n.hx-o.x)*inv.x;
    float4 ay=(n.ly-o.y)*inv.y, by=(n.hy-o.y)*inv.y;
    float4 az=(n.lz-o.z)*inv.z, bz=(n.hz-o.z)*inv.z;
    float4 lo=max(max(min(ax,bx),min(ay,by)),max(min(az,bz),0));
    float4 hi=min(min(max(ax,bx),max(ay,by)),min(max(az,bz),limit));
    return select(and(lo<=hi,n.child!=0xffffffffu),lo,1e30f.xxxx);
}

bool SWTraverse(RayInfo ray, bool shadow, out HitInfo hit, out float t)
{
    hit=(HitInfo)0;
    t=ray.range.y;
    float3 o=ray.origin, d=ray.direction;
    float3 inv=clamp(rcp(d),-1e30f,1e30f);
    uint2 stack[72];
    uint top=0, node=0;
    bool found=false;
    [loop] while (true)
    {
        uint count=node>>28;
        if (count==0)
        {
            SWNode n=g_SWNodes[node];
            float4 entry=SWEntries(n,o,inv,t);
            float nearest=min(min(entry.x,entry.y),min(entry.z,entry.w));
            if (nearest<1e30f)
            {
                uint i=entry.x==nearest ? 0 : (entry.y==nearest ? 1 : (entry.z==nearest ? 2 : 3));
                node=n.child[i];
                [unroll] for (uint j=0;j<4;++j)
                    if (j!=i && entry[j]<1e30f) stack[top++]=uint2(n.child[j],asuint(entry[j]));
                continue;
            }
        }
        else
        {
            [loop] for (uint i=0;i<count;++i)
            {
                SWTriangle f=g_SWTriangles[(node&0x0fffffffu)+i];
                float3 p=cross(d,f.e2);
                float det=dot(f.e1,p);
                if (abs(det)<1e-12f) continue;
                float3 s=o-f.a, q=cross(s,f.e1);
                float2 uv=float2(dot(s,p),dot(d,q))/det;
                float time=dot(f.e2,q)/det;
                if (any(uv<0) || uv.x+uv.y>1 || time<ray.range.x || time>=t) continue;
                HitInfo candidate;
                candidate.instanceIndex=f.inst;
                candidate.geometryIndex=0;
                candidate.primitiveIndex=f.prim;
                candidate.barycentrics=uv;
                candidate.frontFace=det>0;
#ifndef DISABLE_ALPHA_TESTING
                uint mat=g_InstanceBuffer[f.inst].material_index;
                if (asuint(g_MaterialBuffer[mat].normal_alpha_side.w)!=0 && !AlphaTest(candidate)) continue;
#endif
                found=true;
                t=time;
                hit=candidate;
                if (shadow) return true;
            }
        }
        bool pending=false;
        [loop] while (top>0)
        {
            uint2 entry=stack[--top];
            node=entry.x;
            if (asfloat(entry.y)<=t) { pending=true; break; }
        }
        if (!pending) break;
    }
    return found;
}
#endif
#if defined(GI1_VALIDATE_SW) || defined(BRIX_COMPARE)
RWStructuredBuffer<uint> g_SWValidation;
#endif

// Debug-only same-ray comparison. The software result always drives shading.
bool SWWalk(RayInfo ray, bool shadow, out HitInfo hit, out float t, uint passIndex)
{
#ifdef BRIX_COMPARE
    bool testHit;
    uint testCell;
    bool found=SWTraverse(ray,shadow,hit,t,testHit,testCell);
#elif defined(BRIX_REFINE) || defined(BRIX_TRIANGLES)
    bool found=BrickTraverse(ray,shadow,hit,t,passIndex);
#elif defined(GI1_BRIXELIZER) && defined(GI1_TINYBVH)
    bool found;
    if(passIndex==3) found=TinyReflectionTraverse(ray,shadow,hit,t);
    else found=SWTraverse(ray,shadow,hit,t);
#else
    bool found=SWTraverse(ray,shadow,hit,t);
#endif
#ifdef BRIX_COMPARE
    RayInfo checkRay=ray;
    checkRay.origin+=brixNormal*(g_BrixGrid[0].w*g_BrixBias);
    float gridT;
    uint gridCell;
    bool gridHit=BrixFast(checkRay,false,gridT,gridCell);
    uint base=8*passIndex;
    InterlockedAdd(g_SWValidation[base],1);
    if(gridHit) InterlockedAdd(g_SWValidation[base+5],1);
    if(gridHit!=testHit) InterlockedAdd(g_SWValidation[base+(gridHit?1:2)],1);
    if(gridHit && testHit)
    {
        if(gridCell!=testCell) InterlockedAdd(g_SWValidation[base+3],1);
        if(abs(gridT-t)>1e-4f*max(1,gridT)) InterlockedAdd(g_SWValidation[base+4],1);
    }
#elif defined(GI1_VALIDATE_SW)
    uint base=8*passIndex;
    ClosestRayQuery refQuery=TraceRay<ClosestRayQuery>(ray);
    bool refFound=refQuery.CommittedStatus()!=COMMITTED_NOTHING;
    InterlockedAdd(g_SWValidation[base],1);
    if (found!=refFound)
        InterlockedAdd(g_SWValidation[base+(found ? 2 : 1)],1);
    else if (found && !shadow)
    {
        HitInfo other=GetHitInfoRtInlineCommitted(refQuery);
        if (hit.instanceIndex!=other.instanceIndex || hit.primitiveIndex!=other.primitiveIndex)
            InterlockedAdd(g_SWValidation[base+3],1);
        if (hit.frontFace!=other.frontFace) InterlockedAdd(g_SWValidation[base+4],1);
        if (abs(t-refQuery.CommittedRayT())>1e-4f*max(1,t)) InterlockedAdd(g_SWValidation[base+5],1);
        if (any(abs(hit.barycentrics-other.barycentrics)>1e-3f)) InterlockedAdd(g_SWValidation[base+6],1);
    }
#endif
    return found;
}
#endif
