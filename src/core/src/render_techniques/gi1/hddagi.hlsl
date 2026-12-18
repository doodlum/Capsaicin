/* Derived from Godot HDDAGI, PR 119869, da1410fa3516d08cc31b6e86bd6673b9ce776316
Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md).
Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

struct HDParams
{
    uint count,dirty,frame,debugView;
    float4 cell;
    float4 shift[4];
};
ConstantBuffer<HDParams> g_HD;
#define g_HDCount g_HD.count
#define g_HDDirty g_HD.dirty
#define g_HDFrame g_HD.frame
#define g_HDDebug g_HD.debugView
#define g_HDCell g_HD.cell.x
RWStructuredBuffer<uint2> g_HDLighting;
StructuredBuffer<uint2> g_HDTriangles;
RWStructuredBuffer<uint> g_HDVoxels, g_HDRegions, g_HDVisibility, g_HDCache;
RWStructuredBuffer<uint2> g_HDBlocks, g_HDHistory, g_HDKeys;
RWStructuredBuffer<float4> g_HDSum;
RWTexture2D<float4> g_HDWriteDiffuse, g_HDWriteSpecular;
Texture2D<float4> g_HDDiffuse, g_HDSpecular;
static const int3 hdSize=int3(128,64,128),hdDim=int3(17,9,17);
float HDStep(uint c) { return g_HDCell*(1u<<c); }
int3 HDOrigin(uint c) { return int3(floor(g_Eye/(8*HDStep(c))))-int3(8,4,8); }
// Each cascade scrolls by whole 8-cell regions. Only exposed slabs
// need new voxel data and occlusion. Unchanged world cells keep their slot.
int3 HDShift(uint c)
{
    return 8*int3(g_HD.shift[c].xyz);
}
bool HDExposed(uint3 v,uint c)
{
    int3 old=int3(v)+HDShift(c);
    return any(old<0)||any(old>=hdSize);
}
uint3 HDWrapCell(uint3 p,uint c) { return uint3(int3(p)+HDOrigin(c)*8)&uint3(hdSize-1); }
uint HDIndex(uint3 p,uint c) { p=HDWrapCell(p,c); return p.x+128*(p.y+64*(p.z+128*c)); }
uint HDRegion(uint3 p,uint c) { p=HDWrapCell(p,c); return (p.x>>3)+16*((p.y>>3)+8*((p.z>>3)+16*c)); }
uint HDBlock(uint3 p,uint c) { p=HDWrapCell(p,c); return (p.x>>2)+32*((p.y>>2)+16*((p.z>>2)+32*c)); }
uint HDLane(uint3 p) { return (p.x&3)+4*(p.y&3)+16*(p.z&3); }
[numthreads(256,1,1)]
void HDClear(uint3 id:SV_DispatchThreadID)
{
    if(!(g_HDDirty&(1u<<id.y))) return;
    uint3 v=uint3(id.x&127,(id.x>>7)&63,id.x>>13);
    if(!HDExposed(v,id.y)) return;
    g_HDVoxels[HDIndex(v,id.y)]=0;
    if(!any(v&3)) g_HDBlocks[HDBlock(v,id.y)]=0;
    if(!any(v&7)) g_HDRegions[HDRegion(v,id.y)]=0;
}

float3 HDPermute(float3 v,uint a) { return a==0?v.yzx:a==1?v.zxy:v; }
bool HDEdge(float2 a,float2 b,float2 p,float signZ)
{
    float2 n=float2(a.y-b.y,b.x-a.x)*signZ;
    return dot(n,p-a)>=0;
}
// Conservative compute rasterization in the dominant plane. The stored
// primitive ID lets integration fetch Capsaicin's textured hit material.
[numthreads(64,1,1)]
void HDVoxelize(uint3 id:SV_DispatchThreadID)
{
    uint i=id.x+4194240*id.z,c=id.y;
    if(i>=g_HDCount || !(g_HDDirty&(1u<<c))) return;
    uint2 ref=g_HDTriangles[i];
    Instance inst=g_InstanceBuffer[ref.x];
    TriangleNormUV tri=fetchVerticesNormUV(inst,ref.y);
    float3x4 tr=g_TransformBuffer[inst.transform_index];
    float3 origin=HDOrigin(c)*8;
    float3 a=transformPoint(tri.v0,tr)/HDStep(c)-origin;
    float3 b=transformPoint(tri.v1,tr)/HDStep(c)-origin;
    float3 d=transformPoint(tri.v2,tr)/HDStep(c)-origin;
    if(any(max(a,max(b,d))<0)||any(min(a,min(b,d))>=hdSize)) return;
    int3 shift=HDShift(c);
    if(all(min(a,min(b,d))+shift>=0)&&all(max(a,max(b,d))+shift<hdSize)) return;
    float3 n=abs(cross(b-a,d-a));
    uint axis=n.x>max(n.y,n.z)?0:n.y>n.z?1:2;
    a=HDPermute(a,axis); b=HDPermute(b,axis); d=HDPermute(d,axis);
    n=cross(b-a,d-a);
    if(abs(n.z)<1e-9f) return;
    int3 dim=int3(HDPermute(hdSize,axis));
    int2 lo=max(0,int2(floor(min(a,min(b,d)).xy)));
    int2 hi=min(dim.xy-1,int2(floor(max(a,max(b,d)).xy)));
    [loop] for(int y=lo.y;y<=hi.y;y++)
    [loop] for(int x=lo.x;x<=hi.x;x++)
    {
        float2 p=float2(x,y)+0.5f;
        if(!HDEdge(a.xy,b.xy,p,sign(n.z))||!HDEdge(b.xy,d.xy,p,sign(n.z))||!HDEdge(d.xy,a.xy,p,sign(n.z))) continue;
#ifndef DISABLE_ALPHA_TESTING
        Material material=g_MaterialBuffer[inst.material_index];
        if(asuint(material.normal_alpha_side.w)!=0)
        {
            float2 bc=saturate(float2(dot(p-a.xy,float2(d.y-a.y,a.x-d.x)),
                dot(p-a.xy,float2(a.y-b.y,b.x-a.x)))/n.z);
            float2 uv=interpolate(tri.uv0,tri.uv1,tri.uv2,bc/max(1,bc.x+bc.y));
            if(MakeMaterialAlpha(material,uv).alpha<=0.5f) continue;
        }
#endif
        int z=int(floor(a.z-dot(p-a.xy,n.xy)/n.z));
        if(z<0 || z>=dim.z) continue;
        uint3 v=axis==0?uint3(z,x,y):axis==1?uint3(y,z,x):uint3(x,y,z);
        if(!HDExposed(v,c)) continue;
        InterlockedMax(g_HDVoxels[HDIndex(v,c)],i+1);
        uint bit=HDLane(v);
        InterlockedOr(g_HDBlocks[HDBlock(v,c)][bit>>5],1u<<(bit&31));
        InterlockedOr(g_HDRegions[HDRegion(v,c)],1u);
    }
}

// Godot MODE_OCCLUSION: propagate visibility from the eight corners of
// each region in Manhattan shells. Pack eight 4-bit weights per voxel.
groupshared float hdOcc[4096];
[numthreads(8,8,8)]
void HDOcclusion(uint3 group:SV_GroupID,uint3 local:SV_GroupThreadID,uint lane:SV_GroupIndex)
{
    uint c=group.z>>4;
    if(!(g_HDDirty&(1u<<c))) return;
    uint3 p=(group&15)*8+local;
    if(!HDExposed(p,c)) return;
    uint id=HDIndex(p,c);
    if(!g_HDRegions[HDRegion(p,c)]) { g_HDVisibility[id]=~0u; return; }
    bool solid=g_HDVoxels[id]!=0;
    [loop] for(int stepId=0;stepId<=21;stepId++)
    {
        [unroll] for(uint j=0;j<8;j++)
        {
            int3 corner=SplitCorner(j);
            int3 delta=abs(int3(local)-corner*7);
            if(delta.x+delta.y+delta.z!=stepId) continue;
            int base=int(j*512+lane);
            int3 inc=(corner*2-1)*int3(1,8,64);
            float sum=0;
            if(delta.x>0) sum+=hdOcc[base+inc.x];
            if(delta.y>0) sum+=hdOcc[base+inc.y];
            if(delta.z>0) sum+=hdOcc[base+inc.z];
            hdOcc[base]=solid?0:stepId==0?1:sum/max(1,dot(sign(float3(delta)),1.0f.xxx));
        }
        GroupMemoryBarrierWithGroupSync();
    }
    uint bits=0;
    [unroll] for(uint j=0;j<8;j++) bits|=uint(round(15*hdOcc[j*512+lane]))<<(4*j);
    g_HDVisibility[id]=bits;
}

#ifdef GI1_SDFGI
#include "sdfgi_trace.hlsl"
#else
// Hierarchical DDA. Skip 8^3 regions, then 4^3 bit masks, then empty
// voxels. Carry the same world ray across cascade boundaries.
uint HDTrace(float3 origin,float3 dir,uint first,float limit)
{
    float3 inv=(2*step(0,dir)-1)/max(abs(dir),1e-7f);
    float t=0;
    [loop] for(uint c=first;c<4;c++)
    {
        float size=HDStep(c);
        float3 start=origin/size-HDOrigin(c)*8;
        float u=t/size;
        [loop] for(uint iter=0;iter<324;iter++)
        {
            float3 p=start+dir*u;
            if(any(p<0)||any(p>=hdSize)) break;
            uint3 v=uint3(p);
            uint span=8;
            if(g_HDRegions[HDRegion(v,c)])
            {
                uint2 mask=g_HDBlocks[HDBlock(v,c)];
                span=4;
                if(any(mask))
                {
                    uint lane=HDLane(v);
                    if(mask[lane>>5]&(1u<<(lane&31))) return HDIndex(v,c)+1;
                    span=1;
                }
            }
            float3 edge=float3(v&~(span-1u))+step(0,dir)*span;
            float3 dt=(edge-p)*inv;
            u+=max(0,min(dt.x,min(dt.y,dt.z)))+0.0002f;
            if(u*size>=limit) return 0;
        }
        t=u*size;
    }
    return 0;
}
#endif
bool HDSolid(float3 cell,uint c)
{
    if(any(cell<0)||any(cell>=hdSize)) return false;
    return g_HDVoxels[HDIndex(uint3(cell),c)]!=0;
}
// Whether a probe can see a point. A probe behind a wall otherwise lights the room with the
// sky it sees outside. The ray stops just short of the probe, so a probe in a solid voxel is
// blocked but one next to a surface is not.
float HDProbeSees(float3 start,int3 q,uint c)
{
    float3 probe=float3(HDOrigin(c)*8+q*8)*HDStep(c);
    float3 delta=probe-start;
    float len=length(delta);
    if(len<1e-4f) return 1;
    return HDTrace(start,delta/len,c,len)?0:1;
}
// Move a point off a surface into an empty voxel. Near a corner the normal offset can land in
// the neighbouring wall. The camera ray reached the point through open space, so step back along it.
float3 HDFreeSpace(float3 world,float3 toEye,uint c)
{
    [loop] for(uint i=0;i<6;i++)
    {
        float3 q=world+toEye*(0.75f*i*HDStep(c));
        if(!HDSolid(q/HDStep(c)-HDOrigin(c)*8,c)) return q;
    }
    return world;
}
float3 HDDecode(float2 uv)
{
    float2 xy=2*uv-1;
    float3 v=float3(xy,1-dot(abs(xy),1.0f.xx));
    if(v.z<0) v.xy=(1-abs(xy.yx))*(2*step(0,xy)-1);
    return normalize(v);
}
float2 HDEncode(float3 v)
{
    float2 p=v.xy/max(1e-6f,dot(abs(v),1.0f.xxx));
    if(v.z<0) p=(1-abs(p.yx))*(2*step(0,p)-1);
    return 5+4*p;
}
uint HDProbe(int3 world,uint c)
{
    int3 p=(world%hdDim+hdDim)%hdDim;
    return p.x+17*(p.y+9*(p.z+17*c));
}
uint2 HDTile(uint probe) { return uint2(probe%17,probe/17)*10; }
float2 HDUV(uint probe,float3 n) { return (HDTile(probe)+HDEncode(n))/float2(170,6120); }
float3 HDLight(uint hit,float3 incoming)
{
    if(!g_UseDirectLighting) return 0;
    if(!hit) return g_EnvironmentBuffer.SampleLevel(g_TextureSampler,incoming,2).rgb;
    uint2 data=g_HDLighting[hit-1];
    float2 xy=float2((data.y>>16)&255,data.y>>24)/255.0f;
    return dot(HDDecode(xy),incoming)<0 ? unpackHalf4(data).rgb : 0;
}
[numthreads(256,1,1)]
void HDLightVoxels(uint3 id:SV_DispatchThreadID)
{
    uint voxel=id.x+(id.y<<20);
    if(g_HDVoxels[voxel]==0) return;
    uint rng=voxel;
    uint c=voxel>>20;
    uint3 v=uint3(voxel&127,(voxel>>7)&63,(voxel>>13)&127);
    v=uint3(int3(v)-HDOrigin(c)*8)&uint3(hdSize-1);
    uint2 ref=g_HDTriangles[g_HDVoxels[voxel]-1];
    Instance inst=g_InstanceBuffer[ref.x];
    TriangleNormUV tri=fetchVerticesNormUV(inst,ref.y);
    float3x4 tr=g_TransformBuffer[inst.transform_index];
    float3 a=transformPoint(tri.v0,tr), b=transformPoint(tri.v1,tr)-a, d=transformPoint(tri.v2,tr)-a;
    float3 n=cross(b,d);
    float3 pos=(HDOrigin(c)*8+float3(v)+0.5f)*HDStep(c);
    float2 bc=saturate(float2(dot(cross(pos-a,d),n),dot(cross(b,pos-a),n))/max(dot(n,n),1e-16f));
    bc/=max(1,bc.x+bc.y);
    float2 uv=interpolate(tri.uv0,tri.uv1,tri.uv2,bc);
    n=normalize(n);

    Material mat=g_MaterialBuffer[inst.material_index];
    MaterialBRDF brdf=MakeMaterialBRDF(mat,uv);
    float3 rgb=emissiveAlphaScaled(mat,uv).xyz;
#ifdef GI1_SDFGI
    Random random=MakeRandom(rng,g_FrameIndex);
    Reservoir sampleLight=sampleLightsListCone<1>(random,pos,n,n,FOUR_PI/12000,brdf);
    if(sampleLight.isValid())
    {
        Light light=getLight(sampleLight.lightSample.index);
        float3 dir,lightPos;
        float3 power=evaluateLightConeSampledAM(light,pos,n,sampleLight.lightSample.sampleParams,
            FOUR_PI/12000,dir,lightPos);
        RayInfo shadow=MakeRayInfoShadow(pos,n,lightPos,dir,light);
        if(dot(n,dir)>0 && !HDTrace(pos+n*HDStep(c)*1.1f,dir,c,max(0,shadow.range.y-HDStep(c))))
            rgb+=power*sampleLight.W*evaluateLambert(brdf.albedo)*saturate(dot(n,dir));
    }
#else
    // Every delta light, every update, as Godot does. A single random light per voxel and frame
    // changes the voxel light from frame to frame and the probes carry that into the image.
    // Area lights reach the voxels as emissive surfaces and the sky through probe misses.
    [loop] for(uint li=0;li<getNumberLights();li++)
    {
        Light light=getLight(li);
        if(!isDeltaLight(light)) continue;
        float3 dir,lightPos;
        float3 power=evaluateLightConeSampledAM(light,pos,n,0.5f.xx,FOUR_PI/12000,dir,lightPos);
        RayInfo shadow=MakeRayInfoShadow(pos,n,lightPos,dir,light);
        if(dot(n,dir)>0 && !HDTrace(pos+n*HDStep(c)*1.1f,dir,c,max(0,shadow.range.y-HDStep(c))))
            rgb+=power*evaluateLambert(brdf.albedo)*saturate(dot(n,dir));
    }
#endif
#ifdef USE_MULTI_BOUNCE
    // Sample the previous diffuse atlas through the outward voxel's
    // corner visibility. Avoid feeding wrapped slots back after scrolling.
    float3 cell=clamp(float3(v)+0.5f+1.2f*n,0.001f,float3(hdSize)-0.001f);
    uint occ=g_HDVisibility[HDIndex(uint3(cell),c)];
    float3 grid=cell/8;
    int3 base=int3(floor(grid));
    float4 indirect=0;
    [loop] for(uint j=0;j<8;j++)
    {
        int3 q=base+int3(SplitCorner(j));
        float vis=((occ>>(4*j))&15)/15.0f;
        float weight=vis*SplitWeight(j,frac(grid))*max(0.005f,dot(n,normalize(float3(q)-grid)));
        if(weight>0) weight*=HDProbeSees((HDOrigin(c)*8+cell)*HDStep(c),q,c);
        int3 oldProbe=q+HDShift(c)/8;
        if(weight>0 && all(oldProbe>=0) && all(oldProbe<hdDim))
        {
            uint probe=HDProbe(HDOrigin(c)+q,c);
            indirect+=weight*g_HDDiffuse.SampleLevel(g_LinearSampler,HDUV(probe,n),0);
        }
    }
    rgb+=min(0.95f,brdf.albedo)*indirect.rgb/max(1e-6f,indirect.w);
#endif
#ifdef GI1_SDFGI
    // Capsaicin samples a single light per voxel. Stabilize that estimate
    // only while the same world voxel is resident.
    if(g_HDFrame>0 && !HDExposed(v,c))
    {
        float3 previous=unpackHalf4(g_HDLighting[voxel]).rgb;
        rgb=lerp(previous,rgb,rcp(float(min(12u,g_HDFrame+1))));
    }
#endif
    uint2 pack=packHalf4(float4(clamp(rgb,0,255),0));
    uint2 oct=uint2(round(saturate((HDEncode(n)-1)/8)*255));
    pack.y|=(oct.x<<16)|(oct.y<<24);
    g_HDLighting[voxel]=pack;

}

#ifdef GI1_SDFGI
#include "sdfgi_integrate.hlsl"
#else
groupshared uint3 hdSplat[64];
uint HDWrap(int2 q)
{
    if(q.x<0 || q.x>7) q=int2(clamp(q.x,0,7),7-q.y);
    if(q.y<0 || q.y>7) q=int2(7-q.x,clamp(q.y,0,7));
    return q.x+8*q.y;
}
// Eight subpixel phases per octahedral texel, with cached voxel hits and
// an exact sliding average. Ring slots belong to world-space probe keys.
[numthreads(8,8,1)]
void HDIntegrate(uint3 group:SV_GroupID,uint lane:SV_GroupIndex,uint3 tid:SV_GroupThreadID)
{
    uint c=group.z/17;
    int3 world=HDOrigin(c)+int3(group.x,group.y,group.z%17);
    uint probe=HDProbe(world,c);
    uint key=SplitHash(uint(world.x))^SplitHash(uint(world.y)+9357)^SplitHash(uint(world.z)+73821);
    uint2 old=g_HDKeys[probe];
    uint age=old.x==key?old.y:0;
    uint bin=probe*64+lane;
    uint index=bin*8+(g_HDFrame&7);
    uint h=SplitHash(key^SplitHash(lane*8+(g_HDFrame&7)));
    float2 jitter=float2(h&65535,h>>16)/65536.0f;
    float3 dir=HDDecode((tid.xy+jitter)/8);
    uint hit=g_HDCache[index];
    if(!hit || !age)
    {
        float3 start=(float3(world)*8+dir*1.1f/max(abs(dir.x),max(abs(dir.y),abs(dir.z))))*HDStep(c);
        hit=1+HDTrace(start,dir,c,1e5f);
        g_HDCache[index]=hit;
    }
    float3 light=clamp(HDLight(hit-1,dir),0,255);
    hdSplat[lane]=0;
    GroupMemoryBarrierWithGroupSync();
    float2 local=float2(tid.xy)+jitter*2-1;
    [unroll] for(uint j=0;j<4;j++)
    {
        int2 corner=int2(j&1,j>>1);
        uint binOut=HDWrap(int2(floor(local))+corner);
        float2 w=lerp(1-frac(local),frac(local),float2(corner));
        uint3 energy=uint3(round(light*(16384*w.x*w.y)));
        InterlockedAdd(hdSplat[binOut].x,energy.x);
        InterlockedAdd(hdSplat[binOut].y,energy.y);
        InterlockedAdd(hdSplat[binOut].z,energy.z);
    }
    GroupMemoryBarrierWithGroupSync();
    light=float3(hdSplat[lane])/16384;
    float3 sum=age?g_HDSum[bin].rgb:0;
    if(age>=8) sum-=unpackHalf4(g_HDHistory[index]).rgb;
    uint2 packed=packHalf4(float4(light,0));
    g_HDHistory[index]=packed;
    g_HDSum[bin]=float4(max(0,sum+unpackHalf4(packed).rgb),min(age+1,8u));
    AllMemoryBarrierWithGroupSync();
    if(!lane) g_HDKeys[probe]=uint2(key,min(age+1,8u));
}

groupshared float3 hdRadiance[64], hdDirection[64];
[numthreads(8,8,1)]
void HDFilter(uint3 group:SV_GroupID,uint lane:SV_GroupIndex,uint3 tid:SV_GroupThreadID)
{
    uint probe=group.x+17*(group.y+9*group.z);
    float4 sum=g_HDSum[probe*64+lane];
    hdRadiance[lane]=sum.rgb/max(1,sum.w);
    hdDirection[lane]=HDDecode((tid.xy+0.5f)/8);
    GroupMemoryBarrierWithGroupSync();
    for(uint j=lane;j<100;j+=64)
    {
        uint2 p=uint2(j%10,j/10);
        uint2 q=p;
        if(q.x==0||q.x==9) q=uint2(clamp(q.x,1u,8u),9-q.y);
        if(q.y==0||q.y==9) q=uint2(9-q.x,clamp(q.y,1u,8u));
        uint bin=q.x-1+8*(q.y-1);
        float3 n=hdDirection[bin];
        float4 accum=0;
        [unroll] for(uint i=0;i<64;i++)
        {
            float3 dir=hdDirection[i];
            float jac=dot(abs(dir),1.0f.xxx);
            float weight=max(0,dot(n,dir))*jac*jac*jac;
            accum+=float4(hdRadiance[i],1)*weight;
        }
        g_HDWriteDiffuse[HDTile(probe)+p]=float4(accum.rgb/max(1e-6f,accum.w),1);
#ifndef DISABLE_SPECULAR_MATERIALS
        g_HDWriteSpecular[HDTile(probe)+p]=float4(hdRadiance[bin],1);
#endif
    }
}
#endif
// Linear visibility interpolation across region boundaries. Adjacent
// regions reverse the corner bits along each axis that crossed an edge.
void HDVisibility(float3 cell,uint c,out float4 low,out float4 high)
{
    low=0; high=0;
    int3 region=int3(cell)>>3;
    float3 grid=cell-0.5f;
    [unroll] for(uint k=0;k<8;k++)
    {
        int3 v=clamp(int3(floor(grid))+int3(SplitCorner(k)),0,hdSize-1);
        uint packed=g_HDVisibility[HDIndex(v,c)];
        int3 flip=region^(v>>3);
        if(flip.x&1) packed=((packed&0x0f0f0f0f)<<4)|((packed>>4)&0x0f0f0f0f);
        if(flip.y&1) packed=((packed&0x00ff00ff)<<8)|((packed>>8)&0x00ff00ff);
        if(flip.z&1) packed=(packed<<16)|(packed>>16);
        float weight=SplitWeight(k,frac(grid))/15;
        low+=weight*float4((packed.xxxx>>uint4(0,4,8,12))&15);
        high+=weight*float4((packed.xxxx>>uint4(16,20,24,28))&15);
    }
}
static float gatherSeen;
static float3 gatherToEye;
// Off only for the last resort, where every probe in reach is blocked: then Godot's weights apply.
static bool gatherStrict=true;
float3 HDGather(float3 pos,float3 geom,float3 norm,float3 dir,uint c,out float3 glossy,out float visibility)
{
    int3 origin=HDOrigin(c);
    float3 cell=clamp(pos/HDStep(c)-origin*8+geom*1.1f,0.001f,float3(hdSize)-0.001f);
    float3 start=HDFreeSpace((cell+origin*8)*HDStep(c),gatherToEye,c);
    float4 low,high;
    HDVisibility(cell,c,low,high);
    float3 grid=cell/8;
    int3 base=int3(floor(grid));
    float4 sum=0;
    glossy=0;
    visibility=0;
    [unroll] for(uint i=0;i<8;i++)
    {
        int3 q=base+int3(SplitCorner(i));
        float weight=SplitWeight(i,frac(grid))*max(0.005f,dot(normalize(float3(q)-grid),geom));
        float vis=i<4?low[i&3]:high[i&3];
        visibility+=vis*SplitWeight(i,frac(grid));
        weight*=max(0.01f,vis);
        // A blocked probe gets no weight. Even a small one returns the outdoor light at full
        // strength once the sum is normalized and every probe is blocked.
        if(gatherStrict) weight*=HDProbeSees(start,q,c);
        uint probe=HDProbe(q+origin,c);
        sum+=weight*g_HDDiffuse.SampleLevel(g_LinearSampler,HDUV(probe,norm),0);
#ifndef DISABLE_SPECULAR_MATERIALS
        glossy+=weight*g_HDSpecular.SampleLevel(g_LinearSampler,HDUV(probe,dir),0).rgb;
#endif
    }
    glossy/=max(1e-7f,sum.w);
    gatherSeen=sum.w;
    return sum.rgb/max(1e-7f,sum.w);
}
#include "hd_debug.hlsl"
[numthreads(8,8,1)]
void HDResolve(uint2 p:SV_DispatchThreadID)
{
    if(any(p>=g_BufferDimensions)) return;
    if(!SplitVisible(p)) { g_IrradianceBuffer[p]=0; g_ReflectionBuffer[p]=0; return; }
    float3 pos=SplitPosition(p),n=normalize(2*g_ShadingNormalBuffer[p].xyz-1);
    float3 geom=normalize(2*g_GeometryNormalBuffer[p].xyz-1);
    float3 dir=reflect(normalize(pos-g_Eye),n);
    uint c=0;
    float edge=0;
    [loop] for(;c<4;c++)
    {
        float3 cell=pos/HDStep(c)-HDOrigin(c)*8;
        float3 border=min(cell,hdSize-cell);
        edge=min(border.x,min(border.y,border.z));
        if(edge>1) break;
    }
    float3 diffuse=0,glossy=0;
    float vis=0;
    gatherToEye=normalize(g_Eye-pos);
    if(c<4)
    {
        diffuse=HDGather(pos,geom,n,dir,c,glossy,vis);
        // No probe in reach sees this point. Try the coarser cascades, whose probes are farther apart.
        uint used=c;
        [loop] while(gatherSeen<=0 && used<3) { used++; float v2; diffuse=HDGather(pos,geom,n,dir,used,glossy,v2); }
        if(gatherSeen<=0) { gatherStrict=false; diffuse=HDGather(pos,geom,n,dir,c,glossy,vis); gatherStrict=true; }
        if(edge<9 && c<3 && used==c)
        {
            float3 other; float v;
            float3 farLight=HDGather(pos,geom,n,dir,c+1,other,v);
            float t=gatherSeen>0?smoothstep(1,9,edge):1;
            diffuse=lerp(farLight,diffuse,t);
            glossy=lerp(other,glossy,t);
        }
    }
    if(c>=3 && edge<9 && g_UseDirectLighting)
    {
        float3 sky=g_EnvironmentBuffer.SampleLevel(g_TextureSampler,n,6).rgb;
        diffuse=lerp(sky,diffuse,smoothstep(1,9,edge));
        glossy=lerp(sky,glossy,smoothstep(1,9,edge));
    }
#ifndef DISABLE_SPECULAR_MATERIALS
    float r=g_RoughnessBuffer[p].x;
    if(r<0.3f && c<4)
    {
        uint hit=HDTrace(pos+geom*1.2f*HDStep(c),dir,c,1e5f);
        float3 sharp=HDLight(hit,dir);
        glossy=lerp(sharp,glossy,smoothstep(0.08f,0.3f,r));
    }
#endif
    if(g_HDDebug==1) diffuse=c==0?float3(0,1,0):c==1?float3(0,0,1):c==2?float3(1,0,0):float3(1,1,0);
    if(g_HDDebug==2) diffuse=vis.xxx;
    if(g_HDDebug==3)
    {
        uint id=HDTrace(g_Eye,normalize(pos-g_Eye),0,1e5f);
        diffuse=id?frac(float3(0.135f,0.921f,0.387f)*float(SplitHash(g_HDVoxels[id-1])&65535)):0;
    }
    float raw=1;
    if(g_HDDebug==4 || g_HDDebug==5)
    {
        uint id=HDTrace(g_Eye,normalize(pos-g_Eye),0,1e5f);
        uint2 data=id?g_HDLighting[id-1]:0;
        float3 voxelNormal=HDDecode(float2((data.y>>16)&255,data.y>>24)/255.0f);
        diffuse=!id?0:g_HDDebug==4?unpackHalf4(data).rgb:0.5f+0.5f*voxelNormal;
        raw=hdRawDebug;
    }
    if(g_HDDebug==6 || g_HDDebug==7) raw=hdRawDebug;
    if(g_HDDebug==7 && c<4)
    {
        int3 q; float3 sn;
        float3 view=pos-g_Eye;
        if(HDProbeSpheres(g_Eye,normalize(view),length(view),HDOrigin(0),hdDim,8*HDStep(0),0.6f*HDStep(0),q,sn)>=0)
            diffuse=g_HDDiffuse.SampleLevel(g_LinearSampler,HDUV(HDProbe(HDOrigin(0)+q,0),sn),0).rgb;
    }
    if(raw>1) { g_IrradianceBuffer[p]=float4(diffuse,raw); g_ReflectionBuffer[p]=0; return; }
    g_IrradianceBuffer[p]=float4(PI*diffuse,1);
    float rough=g_RoughnessBuffer[p].x;
    g_ReflectionBuffer[p]=float4(lerp(glossy,diffuse,rough*rough),1);
}
