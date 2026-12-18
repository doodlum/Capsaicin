// Split Radiance Cascades. Chandra dce8a0b, Sponza preset.
// Four probe pools with an expandable top level. Rebuild the sparse index
// and carry history by exact world key for the reference's one-frame lifetime.
uint g_SplitLevel, g_SplitStride, g_SplitTop;
#ifdef USE_MULTI_BOUNCE
RWStructuredBuffer<uint4> g_SplitHits;
RWStructuredBuffer<uint> g_SplitAge;
StructuredBuffer<uint> g_SplitOldAge;
#endif
float g_SplitSpacing;
RWStructuredBuffer<uint> g_SplitCounts;
RWStructuredBuffer<uint2> g_SplitTable;
StructuredBuffer<uint2> g_SplitOldTable;
RWStructuredBuffer<uint4> g_SplitNodes; // key, rays, sequence offset, quality
StructuredBuffer<uint4> g_SplitOldNodes;
RWStructuredBuffer<uint4> g_SplitFrame; // integer light sums, hit/open counts
RWStructuredBuffer<uint3> g_SplitHistory;
StructuredBuffer<uint3> g_SplitOldHistory;
RWStructuredBuffer<uint2> g_SplitMerged;
RWTexture2D<float4> g_SplitWriteIrr;
Texture2D<float4> g_SplitIrr;
#ifdef SPLIT_CM1
// Cascade -1 length in probe widths, and one occlusion bit per base direction.
float g_SplitCm1;
RWStructuredBuffer<uint> g_SplitCm1Mask;
#endif
#ifdef SPLIT_BUDGET
// Visible pixels per base probe, then the 24-bit chance that one of them fires.
uint g_SplitBudget;
RWStructuredBuffer<uint> g_SplitPixels;
#endif
#ifdef SPLIT_ADAPTIVE
// Two-scale mean of each probe's ray luminance and stop level.
struct SplitEstimator { float2 fast, slow, var; float boost, count, change, pad; };
RWStructuredBuffer<uint4> g_SplitStats; // luminance, stop level, rays
RWStructuredBuffer<SplitEstimator> g_SplitEstimator;
StructuredBuffer<SplitEstimator> g_SplitOldEstimator;
#endif

// Set when the last probe lookup at a hit found usable light.
static bool splitLit=false;
static const uint splitBegin[4]={0,131072,163840,172032};
uint SplitCapacity(uint c) { return c==3 ? g_SplitTop : 131072u>>(2*c); }
#ifdef SPLIT_HH1
RWStructuredBuffer<uint2> g_HHDisplay;
StructuredBuffer<uint2> g_HHPrevious;
// C0 and C1 have equal angular resolution. Higher levels quadruple it.
uint SplitDirs(uint c) { return 32u<<(2*(max(1u,c)-1)); }
uint SplitOffset(uint c) { return c==0 ? 0 : (3+c)<<20; }
uint SplitReduced(uint c,uint i) { return c==1 ? i-4194304u : i/4; }
#else
uint SplitDirs(uint c) { return 32u<<(2*c); }
uint SplitOffset(uint c) { return c<<22; }
uint SplitReduced(uint c,uint i) { return i/4-1048576u; }
#endif
uint SplitStart(uint c,uint node) { return SplitOffset(c)+(node-splitBegin[c])*SplitDirs(c); }
uint SplitKey(int3 p,uint lod)
{
    // Three LOD bits include the two extra secondary levels.
    uint3 b=uint3(p+int3(512,256,512))&uint3(1023,511,1023);
    return b.x|(b.y<<10)|(b.z<<19)|(lod<<29);
}
int3 SplitCell(uint key) { return int3((key.xxx>>uint3(0,10,19))&uint3(1023,511,1023))-int3(512,256,512); }

uint SplitLookup(uint key,uint c,bool previous)
{
    if(!key) return ~0u;
    uint mask=4*SplitCapacity(c)-1;
    uint first=SplitHash(key);
    [loop] for(uint j=0;j<32;j++)
    {
        uint i=4*splitBegin[c]+((first+j)&mask);
        uint2 v=previous ? g_SplitOldTable[i] : g_SplitTable[i];
        if(!v.x) break;
        if(v.x==key) return v.y;
    }
    return ~0u;
}
void SplitInsert(uint key,uint c)
{
    if(!key) return;
    uint mask=4*SplitCapacity(c)-1;
    uint first=SplitHash(key);
    [loop] for(uint j=0;j<32;j++)
    {
        uint i=4*splitBegin[c]+((first+j)&mask);
        uint seen;
        InterlockedCompareExchange(g_SplitTable[i].x,0,key,seen);
        if(seen==key) return;
        if(seen) continue;
        uint index;
        InterlockedAdd(g_SplitCounts[c],1,index);
        if(index>=SplitCapacity(c)) { g_SplitTable[i].y=~0u; return; }
        uint n=splitBegin[c]+index;
#ifdef GI1_SPARSE_RC
        uint quality=1;
#else
        uint prev=SplitLookup(key,c,true);
        uint quality=prev==~0u ? 0 : uint(0.97f*g_SplitOldNodes[prev].w);
#endif
        g_SplitNodes[n]=uint4(key,0,0,quality);
#ifdef SPLIT_ADAPTIVE
        SplitEstimator state=(SplitEstimator)0;
        if(prev!=~0u) state=g_SplitOldEstimator[prev];
        g_SplitEstimator[n]=state;
#endif
#ifdef SPLIT_HH1
        g_SplitNodes[n].z=first;
#endif
#ifdef USE_MULTI_BOUNCE
        if(c==0 && prev!=~0u) g_SplitAge[n]=max(1u,g_SplitOldAge[prev])-1;
#endif
        g_SplitTable[i].y=n;
        return;
    }
    InterlockedAdd(g_SplitCounts[5],1);
}
uint SplitLOD(float3 pos,out float weight)
{
    float3 d=abs(pos-g_Eye);
    float l=clamp(log2(max(1e-6f,max(d.x,max(d.y,d.z)) / 12.0f)),-0.9f,4.0f);
    weight=saturate((1-frac(l))/log2(1.1f));
    return uint(max(ceil(l),0.0f));
}
float3 SplitSphere(float2 uv);
// A rotating primary stratum covers every pixel. In interleaved modes one
// of four neighbouring primary lanes also seeds next frame's secondary ray.
uint2 SplitPixel(uint2 lane)
{
    uint s=g_SplitStride;
#ifdef SPLIT_HH1
    return min(lane*s+s/2,g_BufferDimensions-1);
#else
    uint phase=g_FrameIndex%(s*s);
    return lane*s+uint2(phase%s,phase/s);
#endif
}
#ifdef USE_MULTI_BOUNCE
uint2 SplitHitSize()
{
#ifdef SPLIT_HH1
    uint s=g_SplitStride;
#else
    uint s=g_SplitStride==1 ? 1 : 2*g_SplitStride;
#endif
    return (g_BufferDimensions+s-1)/s;
}
uint SplitSecondaryLod(float3 pos)
{
    float w;
    return SplitLOD(pos,w)+2;
}
uint SplitSecondaryKey(float3 pos)
{
    uint lod=SplitSecondaryLod(pos);
    return SplitKey(int3(floor(pos/(g_SplitSpacing*(1u<<lod)))),lod);
}
[numthreads(8,8,1)]
void SplitAllocateSecondary(uint2 p : SV_DispatchThreadID)
{
    uint2 dim=SplitHitSize();
    if(any(p>=dim)) return;
    uint4 hit=g_SplitHits[p.x+dim.x*p.y];
    if(hit.w) SplitInsert(SplitSecondaryKey(asfloat(hit.xyz)),0);
}
[numthreads(64,1,1)]
void SplitKeepSecondary(uint id : SV_DispatchThreadID)
{
    if(g_SplitOldAge[id]>1) SplitInsert(g_SplitOldNodes[id].x,0);
}
float3 SplitHemisphere(float3 pos,float3 normal)
{
    splitLit=false;
    uint n=SplitLookup(SplitSecondaryKey(pos),0,true);
    if(n==~0u) return 0;
#if (defined(SPLIT_INTERLEAVED) || defined(SPLIT_GI1_GATHER)) && !defined(SPLIT_HH1)
    // Reuse the previous frame's cosine-convolved 6x6 probe tile.
    float2 oct=normal.xy/dot(abs(normal),1.0f.xxx);
    if(normal.z<0) oct=(1-abs(oct.yx))*(2*step(0,oct)-1);
    float2 uv=(uint2(n%512,n/512)*8+4+3*oct)/float2(4096,2048);
    float4 sum=g_SplitIrr.SampleLevel(g_LinearSampler,uv,0);
#else
    // Native mode uses the reference's 32-direction cosine sum.
    float4 sum=0;
    [unroll] for(uint i=0;i<32;++i)
    {
        uint x=(i&1)|((i>>1)&2)|((i>>2)&4);
        uint y=((i>>1)&1)|((i>>2)&2);
        float3 d=SplitSphere((float2(x,y)+0.5f)/float2(8,4));
        sum+=max(0,dot(normal,d))*unpackHalf4(g_SplitMerged[4194304+32*n+i]);
    }
#endif
    splitLit=sum.w>1e-4f;
    return sum.rgb/max(sum.w,1e-5f);
}
#endif

// Cosine-weighted light at a reflection hit, read from the field merged this
// frame. Try the off-screen probe a diffuse ray left there, then the on-screen
// probes. Without this a shadowed hit is black and the reflection flickers.
float3 SplitHitLight(float3 pos,float3 normal)
{
    splitLit=false;
    float blend;
    uint lod=SplitLOD(pos,blend);
    static const uint steps[3]={2,0,1};
    [loop] for(uint k=0;k<3;++k)
    {
        uint level=lod+steps[k];
        uint n=SplitLookup(SplitKey(int3(floor(pos/(g_SplitSpacing*(1u<<level)))),level),0,false);
        if(n==~0u) continue;
        float4 sum=0;
        [loop] for(uint i=0;i<32;++i)
        {
            uint x=(i&1)|((i>>1)&2)|((i>>2)&4);
            uint y=((i>>1)&1)|((i>>2)&2);
            float4 value=unpackHalf4(g_SplitMerged[4194304+32*n+i]);
            if(value.w>0) sum+=max(0,dot(normal,SplitSphere((float2(x,y)+0.5f)/float2(8,4))))*float4(value.rgb,1);
        }
        if(sum.w>0) { splitLit=true; return sum.rgb/sum.w; }
    }
    return 0;
}

bool SplitVisible(uint2 p)
{
    return all(p<g_BufferDimensions) && any(g_GeometryNormalBuffer[p].xyz);
}
#ifdef SPLIT_HH1
uint g_HHRaysPerEight;
// Slice zero also owns the secondary hit. Extra slices cover the opposite
// diagonal first, then the two remaining pixels in the 2x2 tile.
bool HHPrimary(uint3 id,out uint2 pixel)
{
    pixel=SplitPixel(id.xy);
    if(any(id.xy*g_SplitStride>=g_BufferDimensions)) return false;
    if(id.z==0) return true;
    if(2*id.z+((id.x^id.y)&1u)>=g_HHRaysPerEight) return false;
    pixel=id.xy*2+uint2(id.z==2,id.z==3);
    return all(pixel<g_BufferDimensions) && all(id.xy*2+1<g_BufferDimensions);
}
#endif
[numthreads(8,8,1)]
void SplitAllocate(uint3 id : SV_DispatchThreadID)
{
    uint2 p=id.xy;
#ifdef SPLIT_HH1
    if(!HHPrimary(id,p)) return;
#endif
    if(!SplitVisible(p)) return;
    float3 pos=SplitPosition(p);
    float w;
    uint lod=SplitLOD(pos,w);
    int3 cell=int3(floor(pos/(g_SplitSpacing*(1u<<lod))));
    SplitInsert(SplitKey(cell,lod),0);
    if(w<1) SplitInsert(SplitKey(cell>>1,lod+1),0);
}
[numthreads(64,1,1)]
void SplitParents(uint id : SV_DispatchThreadID)
{
    uint c=g_SplitLevel;
    if(id>=min(g_SplitCounts[c],SplitCapacity(c))) return;
    uint key=g_SplitNodes[splitBegin[c]+id].x;
    SplitInsert(SplitKey(SplitCell(key)>>1,key>>29),c+1);
}
// All nodes in a level have contiguous bin ranges. Clear those ranges once
// after allocation, before either trace pass begins accumulating into them.
[numthreads(256,1,1)]
void SplitClearActive(uint2 id : SV_DispatchThreadID)
{
    uint i=id.x+(id.y<<16);
#ifdef SPLIT_HH1
    uint c=i<4194304 ? 0 : (i>>20)-3;
#else
    uint c=min(i>>22,3u);
#endif
    uint end=SplitOffset(c)+min(SplitCapacity(c),g_SplitCounts[c])*SplitDirs(c);
    if(i>=end) return;
    g_SplitFrame[i]=0;
#ifdef SPLIT_GI1_GATHER
    if(c==0) g_SplitMerged[4194304+i]=0;
#endif
}

#ifdef SPLIT_BUDGET
// A fixed ray budget per probe replaces one ray per pixel. Near probes
// cover up to four times the pixels of far probes in the same LOD.
[numthreads(8,8,1)]
void SplitPixelCount(uint2 lane : SV_DispatchThreadID)
{
    uint2 p=SplitPixel(lane);
    if(!SplitVisible(p)) return;
    float3 pos=SplitPosition(p);
    float w;
    uint lod=SplitLOD(pos,w);
    uint n=SplitLookup(SplitKey(int3(floor(pos/(g_SplitSpacing*(1u<<lod)))),lod),0,false);
    if(n!=~0u) InterlockedAdd(g_SplitPixels[n],1);
}
[numthreads(64,1,1)]
void SplitRates(uint id : SV_DispatchThreadID)
{
    if(id>=min(g_SplitCounts[0],SplitCapacity(0))) return;
    float rate=float(g_SplitBudget);
#ifdef SPLIT_ADAPTIVE
    // New and changing probes keep the full budget. Settled ones use a quarter.
    float settled=saturate(g_SplitNodes[id].w/(32.0f*128.0f));
    rate*=lerp(1.0f,0.25f,settled*(1-saturate(g_SplitEstimator[id].boost)));
#endif
    g_SplitPixels[id]=uint(16777216.0f*saturate(rate/max(1.0f,float(g_SplitPixels[id]))));
}
// The count and trace passes must agree, so the chance is fixed beforehand.
bool SplitSelected(uint2 p,uint n)
{
    uint chance=g_SplitPixels[n];
    if(chance>=16777216u) return true;
    float u=frac(SplitHash(p.x+p.y*g_BufferDimensions.x)/4294967296.0f+(g_FrameIndex&1023u)*0.61803399f);
    return u*16777216.0f<chance;
}
#endif
[numthreads(8,8,1)]
void SplitCount(uint2 lane : SV_DispatchThreadID)
{
    uint2 p=SplitPixel(lane);
    if(!SplitVisible(p)) return;
    float3 pos=SplitPosition(p);
    float w;
    uint lod=SplitLOD(pos,w);
    uint n=SplitLookup(SplitKey(int3(floor(pos/(g_SplitSpacing*(1u<<lod)))),lod),0,false);
#ifdef SPLIT_BUDGET
    if(n!=~0u && !SplitSelected(p,n)) return;
#endif
    if(n!=~0u) InterlockedAdd(g_SplitNodes[n].y,1);
}
[numthreads(64,1,1)]
void SplitPropagate(uint id : SV_DispatchThreadID)
{
    uint c=g_SplitLevel;
    if(id>=min(g_SplitCounts[c],SplitCapacity(c))) return;
    uint4 node=g_SplitNodes[splitBegin[c]+id];
    uint parent=SplitLookup(SplitKey(SplitCell(node.x)>>1,node.x>>29),c+1,false);
    if(parent!=~0u) InterlockedAdd(g_SplitNodes[parent].y,node.y);
}
#ifdef SPLIT_ADAPTIVE
[numthreads(64,1,1)]
void SplitStatsUp(uint id : SV_DispatchThreadID)
{
    uint c=g_SplitLevel;
    if(id>=min(g_SplitCounts[c],SplitCapacity(c))) return;
    uint n=splitBegin[c]+id;
    uint4 stats=g_SplitStats[n];
    if(!stats.z) return;
    uint key=g_SplitNodes[n].x;
    uint parent=SplitLookup(SplitKey(SplitCell(key)>>1,key>>29),c+1,false);
    if(parent==~0u) return;
    InterlockedAdd(g_SplitStats[parent].x,stats.x>>2);
    InterlockedAdd(g_SplitStats[parent].y,stats.y);
    InterlockedAdd(g_SplitStats[parent].z,stats.z);
}
#endif
[numthreads(64,1,1)]
void SplitOffsets(uint id : SV_DispatchThreadID)
{
    uint c=g_SplitLevel;
    if(id>=min(g_SplitCounts[c],SplitCapacity(c))) return;
    uint n=splitBegin[c]+id;
    uint4 node=g_SplitNodes[n];
    uint offset=node.z;
    if(c==3)
    {
        InterlockedAdd(g_SplitCounts[4],node.y,offset);
        g_SplitNodes[n].z=offset;
    }
    [unroll] for(uint i=0;i<8;++i)
    {
        int3 cell=SplitCell(node.x)*2+int3((i.xxx>>uint3(0,1,2))&1);
        uint child=SplitLookup(SplitKey(cell,node.x>>29),c-1,false);
        if(child!=~0u)
        {
            g_SplitNodes[child].z=offset;
            offset+=g_SplitNodes[child].y;
        }
    }
}
float3 SplitSphere(float2 uv)
{
    float z=2*uv.y-1;
    float s,t;
    sincos(2*PI*uv.x,s,t);
    return float3(float2(t,s)*sqrt(saturate(1-z*z)),z);
}
float3 SplitDirection(uint seq,float3 normal)
{
    uint3 v=uint3(g_FrameIndex,29,968)*1664525u+1013904223u;
    v.x+=v.y*v.z; v.y+=v.z*v.x; v.z+=v.x*v.y;
    v^=v>>16;
    v.x+=v.y*v.z; v.y+=v.z*v.x; v.z+=v.x*v.y;
    float2 uv=frac((float2(seq*uint2(3242174889u,2447445413u))+float2(v.xy))/4294967296.0f);
    float3 dir=SplitSphere(uv*float2(0.5,1));
    return dot(dir,normal)<0 ? -dir : dir;
}
uint SplitSpread(uint x)
{
    x=(x|(x<<4))&0x0f0f;
    x=(x|(x<<2))&0x3333;
    return (x|(x<<1))&0x5555;
}
// Secondary rays use ~0u to skip seed writes. Reflections also skip
// feedback because the merged field has already advanced by then.
static const uint splitReflection=~1u;

// Adapt reference hit shading to Capsaicin's light sampler and scene materials.
float3 SplitShade(HitInfo hit,float3 incoming,uint rng,uint save)
{
    Instance inst=g_InstanceBuffer[hit.instanceIndex];
    float3x4 tr=g_TransformBuffer[inst.transform_index];
    TriangleNormUV tri=fetchVerticesNormUV(inst,hit.primitiveIndex);
    float2 uv=interpolate(tri.uv0,tri.uv1,tri.uv2,hit.barycentrics);
    float3 pos=transformPoint(interpolate(tri.v0,tri.v1,tri.v2,hit.barycentrics),tr);
    float3 normal=normalize(transformNormal(cross(tri.v1-tri.v0,tri.v2-tri.v0),tr));
    if(dot(normal,incoming)>0) normal=-normal;
#if defined(USE_MULTI_BOUNCE) && !(defined(GI1_SPLIT_OURS) && defined(GI1_NRD_PROBES))
    if(save<splitReflection)
    {
        float2 oct=normal.xy/dot(abs(normal),1.0f.xxx);
        if(normal.z<0) oct=(1-abs(oct.yx))*(2*step(0,oct)-1);
        g_SplitHits[save]=uint4(asuint(pos),max(1u,packHalf4(float4(oct,0,0)).x));
    }
#endif
    Material mat=g_MaterialBuffer[inst.material_index];
    if(hit.frontFace && any(mat.emissivity.xyz>0)) return emissiveAlphaScaled(mat,uv).xyz;
    MaterialBRDF brdf=MakeMaterialBRDF(mat,uv);
#if defined(GI1_SPLIT_OURS) && defined(GI1_NRD_PROBES)
    // Our pipeline: the probes carry the sky and every further bounce, as at ReBLUR's hits; the
    // other lights and the sun with a shadow ray.
    return GIHitDirect(pos,normal,incoming,brdf,rng,true)+brdf.albedo/PI*GIProbeIrradiance(pos,normal,incoming);
#endif
    float3 reflectance=brdf.albedo;
#ifndef DISABLE_SPECULAR_MATERIALS
    // Same diffuse and specular split as the final composite. Albedo alone loses the specular
    // part again at every bounce.
    float dotNV=saturate(-dot(normal,incoming));
    float3 halfway=normalize(calculateGGXSpecularDirection(normal,-incoming,sqrt(brdf.roughnessAlpha))-incoming);
    float2 lut=g_LutBuffer.SampleLevel(g_LinearSampler,float2(dotNV,sqrt(brdf.roughnessAlpha)),0).xy;
    reflectance=brdf.albedo*diffuseCompensation(brdf.F0,saturate(-dot(incoming,halfway)))
        +saturate(brdf.F0*lut.x+(1-brdf.F0)*lut.y);
#endif
    float3 indirect=0;
#ifdef USE_MULTI_BOUNCE
    // Reflection shading runs after the merge and doesn't read old probe indices.
    if(save!=splitReflection) indirect=reflectance*SplitHemisphere(pos,normal);
#endif
    if(save==splitReflection) indirect=reflectance*SplitHitLight(pos,normal);
    // Probe rays that miss or reach an emitter already carry that light.
    return indirect+GIHitDirect(pos,normal,incoming,brdf,rng,splitLit);
}
#ifdef GI1_SPARSE_RC
#include "sparse_rc.hlsl"
#endif

void SplitShoot(float3 pos,float3 normal,float3 dir,uint lod,float w,uint rng,uint save)
{
    float spacing=g_SplitSpacing*(1u<<lod);
    int3 cell=int3(floor(pos/spacing));
    RayInfo ray=MakeRayInfoClosest(pos,normal,dir,MAX_HIT_DISTANCE);
    // Cascade -1 covers the first stretch per pixel, but only sees what is on screen. Starting
    // the ray beyond it would put it behind nearby walls and leak in the sky.
#ifdef GI1_SW_SURFACE
    brixNormal=normal;
#endif
    HitInfo hit;
    float t=MAX_HIT_DISTANCE;
#ifdef GI1_SOFTWARE
    bool found=SWWalk(ray,false,hit,t,0);
#else
    ClosestRayQuery query=TraceRay<ClosestRayQuery>(ray);
    bool found=query.CommittedStatus()!=COMMITTED_NOTHING;
    if(found) { t=query.CommittedRayT(); hit=GetHitInfoRtInlineCommitted(query); }
#endif
    float3 rgb=0;
    if(g_UseDirectLighting)
    {
#ifdef GI1_SPLIT_SHARC
        // Our pipeline on SHaRC: the hit's light from SHaRC's cache, else its direct light, as
        // GI-1's probe rays read it with its SHaRC option.
        if(found) rgb=GISharcLighting(hit,pos,dir,t,rng,true);
#else
        if(found) rgb=SplitShade(hit,dir,rng,save);
#endif
        else rgb=g_EnvironmentBuffer.SampleLevel(g_TextureSampler,dir,0).rgb;
    }
    uint3 energy=uint3(round(clamp(rgb,0,255)*4096));
    float2 sphere=float2(frac(atan2(dir.y,dir.x)/(2*PI)),dir.z*0.5f+0.5f);
    uint2 xy=min(uint2(sphere*uint2(64,32)),uint2(63,31));
    uint morton=SplitSpread(xy.x)|(SplitSpread(xy.y)<<1);
#ifdef SPLIT_ADAPTIVE
    uint lumBits=uint(round(32768*min(4.0f,dot(rgb,float3(0.2126f,0.7152f,0.0722f)))));
#endif
    [loop] for(uint l=0;l<(w<1?2u:1u);++l)
    {
        float dist=spacing*(1u<<l)*sqrt(32.0f/FOUR_PI);
#ifdef SPLIT_ADAPTIVE
        // Every probe on the path sees the same ray, whichever level stores it.
        float reach=spacing*(1u<<l)*sqrt(32.0f/FOUR_PI);
        uint level=!found || t>16*reach ? 3 : t>4*reach ? 2 : t>reach ? 1 : 0;
#endif
        [loop] for(uint c=0;c<4;++c)
        {
            uint n=SplitLookup(SplitKey(cell>>(c+l),lod+l),c,false);
            if(n==~0u) break;
            uint i=SplitStart(c,n)+(morton>>(11-firstbithigh(SplitDirs(c))));
#ifdef SPLIT_GI1_GATHER
            // Reuse the base output range as a distance accumulator until merge.
            // Bounded reciprocal distances keep sky misses from dominating hits.
            if(c==0 && found)
                InterlockedAdd(g_SplitMerged[4194304+i].x,uint(round(65535.0f/(1+max(0,t)))));
#endif
            bool stop=c==3 || (found && t<=dist);
#if defined(SPLIT_HH1) && defined(USE_MULTI_BOUNCE)
            // A jittered raster can skip entire rows of grazing cells.
            // Keep their angular history through short coverage gaps.
            if(c==0) InterlockedMax(g_SplitAge[n],8u);
#endif
            InterlockedAdd(g_SplitNodes[n].w,32u);
#ifdef SPLIT_ADAPTIVE
            // Base probes only. SplitStatsUp sums them into the coarser levels.
            if(c==0)
            {
                InterlockedAdd(g_SplitStats[n].x,lumBits);
                InterlockedAdd(g_SplitStats[n].y,level);
                InterlockedAdd(g_SplitStats[n].z,1u);
            }
#endif
            InterlockedAdd(g_SplitFrame[i].w,stop ? 1u : 65536u);
            if(stop)
            {
                InterlockedAdd(g_SplitFrame[i].x,energy.x);
                InterlockedAdd(g_SplitFrame[i].y,energy.y);
                InterlockedAdd(g_SplitFrame[i].z,energy.z);
                break;
            }
            dist*=4;
        }
    }
}

#ifdef USE_MULTI_BOUNCE
[numthreads(8,8,1)]
void SplitTraceSecondary(uint2 p : SV_DispatchThreadID)
{
    uint2 dim=SplitHitSize();
    if(any(p>=dim)) return;
    uint index=p.x+p.y*dim.x;
    uint4 hit=g_SplitHits[index];
    if(!hit.w) return;
    float3 pos=asfloat(hit.xyz);
    uint n=SplitLookup(SplitSecondaryKey(pos),0,false);
    if(n==~0u) return;
    InterlockedMax(g_SplitAge[n],10u);
    InterlockedAdd(g_SplitCounts[6],1);
    float2 oct=unpackHalf4(uint2(hit.w,0)).xy;
    float3 normal=float3(oct,1-dot(abs(oct),1.0f.xx));
    if(normal.z<0) normal.xy=(1-abs(oct.yx))*(2*step(0,oct)-1);
    normal=normalize(normal);
    uint3 v=uint3(index,g_FrameIndex,173)*1664525u+1013904223u;
    v.x+=v.y*v.z; v.y+=v.z*v.x; v.z+=v.x*v.y;
    v^=v>>16;
    v.x+=v.y*v.z; v.y+=v.z*v.x; v.z+=v.x*v.y;
    float3 dir=SplitSphere(float2(v.xy)/4294967296.0f*float2(0.5f,1));
    if(dot(dir,normal)<0) dir=-dir;
    uint lod=SplitSecondaryLod(pos);
    SplitShoot(pos,normal,dir,lod,1.0f,index^0x83acf53du,~0u);
}
#endif

[numthreads(8,8,1)]
void SplitTrace(uint3 id : SV_DispatchThreadID)
{
    uint2 lane=id.xy;
#ifdef SPLIT_HH1
    uint2 p;
    if(!HHPrimary(id,p)) return;
#else
    uint2 p=SplitPixel(lane);
#endif
    uint save=~0u;
#ifdef USE_MULTI_BOUNCE
    uint2 dim=SplitHitSize();
#ifdef SPLIT_HH1
    uint block=1;
#else
    uint block=g_SplitStride==1 ? 1 : 2;
#endif
    uint2 slot=lane/block;
    if(any(slot>=dim)) return;
    uint phase=(g_FrameIndex/(g_SplitStride*g_SplitStride))&3;
    uint2 pick=uint2(phase&1,phase>>1);
    uint2 primarySize=(g_BufferDimensions+g_SplitStride-1)/g_SplitStride;
    if(id.z==0 && (block==1 || all(lane==min(slot*2+pick,primarySize-1))))
    {
        save=slot.x+slot.y*dim.x;
        g_SplitHits[save]=0;
    }
#endif
    if(!SplitVisible(p)) return;
    float3 pos=SplitPosition(p);
    float3 normal=normalize(2*g_GeometryNormalBuffer[p].xyz-1);
    float w;
    uint lod=SplitLOD(pos,w);
    float spacing=g_SplitSpacing*(1u<<lod);
    uint base=SplitLookup(SplitKey(int3(floor(pos/spacing)),lod),0,false);
    if(base==~0u) return;
#ifdef SPLIT_BUDGET
    if(!SplitSelected(p,base)) return;
#endif
#ifdef SPLIT_HH1
    uint rays=WaveActiveCountBits(true);
    if(WaveIsFirstLane()) InterlockedAdd(g_SplitCounts[4],rays);
#endif
    uint seq;
    InterlockedAdd(g_SplitNodes[base].z,1,seq);
    SplitShoot(pos,normal,SplitDirection(seq,normal),lod,w,p.x+p.y*g_BufferDimensions.x,save);
}

#if defined(GI1_SPLIT_SHARC) && defined(GI1_SHARC_UPDATE)
// SHaRC's update for Split RC: one cosine-weighted ray from 1 in g_SharcRate of the pixels Split RC
// traces from, its hit and one bounce added to the cache, as GI-1 updates SHaRC from its probe rays.
[numthreads(8,8,1)]
void SplitSharcUpdate(uint2 cell : SV_DispatchThreadID)
{
    uint stride=max(g_SplitStride,1u);
    uint2 p=cell*stride+uint2(g_FrameIndex%stride,(g_FrameIndex/stride)%stride);
    if(!SplitVisible(p)) return;
    uint did=p.x+p.y*g_BufferDimensions.x;
    if(!g_UseDirectLighting || (SplitHash(did)+g_FrameIndex)%g_SharcRate!=0) return;
    float3 pos=SplitPosition(p);
    float3 normal=normalize(2*g_GeometryNormalBuffer[p].xyz-1);
    Random rng=MakeRandom(did^0x5f356495u,g_FrameIndex);
    float3 u,v;
    GetOrthoVectors(normal,u,v);
    float r=rng.rand(),sn,cs;
    sincos(2*PI*rng.rand(),sn,cs);
    float3 dir=sqrt(r)*(u*cs+v*sn)+sqrt(1-r)*normal;
    RayInfo ray=MakeRayInfoClosest(pos,normal,dir,MAX_HIT_DISTANCE);
    HitInfo hit;
    float t;
    if(!GISharcTrace(ray,normal,0,hit,t)) return;
    GISharcUpdatePath(hit,pos+dir*t,dir,did);
}
#endif

uint3 SplitCorner(uint i) { return (i.xxx>>uint3(0,1,2))&1; }
float SplitWeight(uint i,float3 f)
{
    float3 v=lerp(1-f,f,float3(SplitCorner(i)));
    return v.x*v.y*v.z;
}
groupshared uint parentStart[8];
groupshared float parentWeight[8];
groupshared uint oldStart;
groupshared float splitKeep;
groupshared float4 splitValues[64];

[numthreads(64,1,1)]
void SplitMerge(uint2 group : SV_GroupID,uint lane : SV_GroupIndex)
{
    uint c=g_SplitLevel;
    uint id=group.x+group.y*1024;
    if(id>=min(SplitCapacity(c),g_SplitCounts[c])) return;
    uint node=splitBegin[c]+id;
    uint key=g_SplitNodes[node].x;
    uint start=SplitStart(c,node);
#ifndef GI1_SPARSE_RC
    if(lane==0)
    {
        uint old=SplitLookup(key,c,true);
        oldStart=old==~0u ? ~0u : SplitStart(c,old);
        splitKeep=1;
#ifdef SPLIT_ADAPTIVE
        // Compare a short and a long running mean of what this probe's rays saw.
        // A gap well beyond the frame-to-frame noise means lighting or geometry
        // changed, so the old intervals lose weight and the probe gets more rays.
        uint4 stats=g_SplitStats[node];
        SplitEstimator e=g_SplitEstimator[node];
        e.boost*=0.9f;
        // A base probe sees too few rays to tell a change from noise. The
        // coarser probe that contains it sees thousands and was merged
        // first, so its verdict carries down the hierarchy.
        float change=0;
        if(c<3)
        {
            uint up=SplitLookup(SplitKey(SplitCell(key)>>1,key>>29),c+1,false);
            if(up!=~0u) change=g_SplitEstimator[up].change;
        }
        if(stats.z)
        {
            // SplitStatsUp quarters the luminance sum at each level.
            float2 y=float2(stats.x*float(1u<<(2*c))/32768.0f,stats.y)/stats.z;
            if(e.count<1) { e.fast=y; e.slow=y; e.var=0; }
            else
            {
                // Judge the gap against the noise measured before this frame,
                // so a step change can't hide inside its own variance.
                float2 d=y-e.slow;
                e.fast=lerp(e.fast,y,0.25f);
                float2 slack=float2(0.03f*e.slow.x+1e-5f,0.03f);
                float2 z=abs(e.fast-e.slow)/sqrt(e.var/7+slack*slack);
                // Only probes with enough rays this frame judge for themselves,
                // and only when two frames in a row agree. A lone outlier frame
                // would otherwise throw away good history and show as a flash.
                float seen=e.count>=16 && stats.z>=64 ? smoothstep(5.0f,10.0f,max(z.x,z.y)) : 0;
                change=max(change,min(seen,e.pad));
                e.pad=seen;
                // Bound each update so a step can't pass itself off as noise
                // before the short mean has had time to move away.
                e.var=lerp(e.var,min(d*d,16*(e.var+slack*slack)),0.05f*(1-change));
                e.slow=lerp(e.slow,y,max(0.03f,change));
                e.fast=lerp(e.fast,y,change);
            }
            e.count=min(e.count+1,65535.0f);
        }
        splitKeep=1-change;
        if(change>0.5f) InterlockedAdd(g_SplitCounts[7],1);
        e.change=change;
        e.boost=max(e.boost,change);
        g_SplitEstimator[node]=e;
#endif
    }
#endif
    if(lane<8 && c<3)
    {
        float3 pos=SplitCell(key)*0.5f-0.25f;
        int3 cell=int3(floor(pos))+int3(SplitCorner(lane));
        uint next=SplitLookup(SplitKey(cell,key>>29),c+1,false);
        parentStart[lane]=next==~0u ? ~0u : SplitReduced(c+1,SplitStart(c+1,next));
        parentWeight[lane]=next==~0u ? 0 : SplitWeight(lane,frac(pos))*g_SplitNodes[next].w;
    }
    GroupMemoryBarrierWithGroupSync();
    [loop] for(uint j=0;j<SplitDirs(c);j+=64)
    {
        uint dir=j+lane;
        float4 value=0;
        if(dir<SplitDirs(c))
        {
            uint i=start+dir;
#ifdef GI1_SPARSE_RC
            float4 fluence=unpackHalf4(g_SparseFluence[i-(c<<22)]);
            {
#else
            uint4 sums=g_SplitFrame[i];
            float weight=(sums.w>>16)+(sums.w&65535);
            float4 fluence=float4(float3(sums.xyz)/4096.0f,sums.w>>16);
#ifdef SPLIT_GI1_GATHER
            float invSum=c==0 ? float(g_SplitMerged[4194304+i].x)/65535.0f : 0;
#endif
            if(oldStart!=~0u)
            {
                uint3 prev=g_SplitOldHistory[oldStart+dir];
                float prevW=asfloat(prev.z)*splitKeep;
#ifdef SPLIT_GI1_GATHER
                if(c==0)
                {
                    prevW=f16tof32(prev.z)*splitKeep;
                    invSum+=prevW*f16tof32(prev.z>>16);
                }
#endif
                fluence+=unpackHalf4(prev.xy)*prevW;
                weight+=prevW;
            }
            if(weight>0)
            {
                fluence/=weight;
#endif
                float4 farValue=0;
                if(c<3 && fluence.a>0)
                {
                    [unroll] for(uint k=0;k<8;++k)
                    {
                        if(parentStart[k]!=~0u)
                            farValue+=parentWeight[k]*unpackHalf4(g_SplitMerged[parentStart[k]+dir]);
                    }
                }
                value=float4(fluence.rgb+fluence.a*farValue.rgb/max(1e-6f,farValue.a),1);
            }
#ifndef GI1_SPARSE_RC
            float nextWeight=weight>2 ? weight*0.97f : weight;
            uint historyBits=asuint(nextWeight);
#ifdef SPLIT_GI1_GATHER
            if(c==0)
            {
                float invMean=saturate(invSum/max(weight,1e-6f));
                historyBits=f32tof16(min(nextWeight,65504.0f))|(f32tof16(invMean)<<16);
                if(weight>0) value.w=1+invMean;
            }
#endif
            g_SplitHistory[i]=uint3(packHalf4(fluence),historyBits);
#endif
            if(c==0) g_SplitMerged[4194304+i]=packHalf4(value);
        }
#ifdef SPLIT_HH1
        if(c==1)
        {
            if(dir<32) g_SplitMerged[SplitReduced(c,start+dir)]=packHalf4(value);
        }
        else
#endif
        if(c>0)
        {
            // Four consecutive Morton bins form one parent direction. The
            // full wave participates so both shuffles read live lanes.
            float4 sum=value+WaveReadLaneAt(value,WaveGetLaneIndex()^1u);
            sum+=WaveReadLaneAt(sum,WaveGetLaneIndex()^2u);
            if((lane&3)==0)
                g_SplitMerged[SplitReduced(c,start+dir)]=packHalf4(float4(sum.rgb/max(1,sum.w),saturate(sum.w)));
        }
    }
}
uint2 SplitTile(uint n) { return uint2(n%512,n/512)*8; }
groupshared float3 splitDirections[32];

[numthreads(32,1,1)]
void SplitIrradiance(uint2 group : SV_GroupID,uint lane : SV_GroupIndex)
{
    uint n=group.x+group.y*1024;
    if(n>=min(g_SplitCounts[0],SplitCapacity(0))) return;
    float4 baseValue=unpackHalf4(g_SplitMerged[4194304+n*32+lane]);
#ifdef SPLIT_HH1
    // Keep the display filter out of the recursive lighting estimator.
    uint4 node=g_SplitNodes[n];
    uint old=SplitLookup(node.x,0,true);
    if(old!=~0u && baseValue.w>0)
    {
        float4 previous=unpackHalf4(g_HHPrevious[old*32+lane]);
        float alpha=lerp(0.15f,1.0f,smoothstep(32,192,node.w/1024.0f));
        if(previous.w>0) baseValue.rgb=lerp(previous.rgb,baseValue.rgb,alpha);
    }
    g_HHDisplay[n*32+lane]=packHalf4(baseValue);
#endif
    // In GI-1 gather mode alpha also carries a reciprocal distance.
    splitValues[lane]=float4(baseValue.xyz,saturate(baseValue.w));
    uint x=(lane&1)|((lane>>1)&2)|((lane>>2)&4);
    uint y=((lane>>1)&1)|((lane>>2)&2);
    splitDirections[lane]=SplitSphere((float2(x,y)+0.5f)/float2(8,4));
    GroupMemoryBarrierWithGroupSync();
    for(uint j=lane;j<64;j+=32)
    {
        uint2 texel=uint2(j%8,j/8);
        uint2 src=texel;
        if(src.x==0 || src.x==7) src=uint2(clamp(src.x,1u,6u),7-src.y);
        if(src.y==0 || src.y==7) src=uint2(7-src.x,clamp(src.y,1u,6u));
        float2 oct=(float2(src)-0.5f)/3-1;
        float3 normal=float3(oct,1-dot(abs(oct),1.0f.xx));
        if(normal.z<0) normal.xy=(1-abs(oct.yx))*(2*step(0,oct)-1);
        normal=normalize(normal);
        float4 sum=0;
        [unroll] for(uint i=0;i<32;i++)
            sum+=max(0,dot(normal,splitDirections[i]))*splitValues[i];
        g_SplitWriteIrr[SplitTile(n)+texel]=sum;
    }
}
#ifdef SPLIT_HH1
#include "split_hh1.hlsl"
#else
uint2 SplitBin(uint i) { return uint2((i&1)|((i>>1)&2)|((i>>2)&4),((i>>1)&1)|((i>>2)&2)); }
#ifdef SPLIT_CM1
uint3 SplitPcg(uint3 v)
{
    v=v*1664525u+1013904223u;
    v.x+=v.y*v.z; v.y+=v.z*v.x; v.z+=v.x*v.y;
    v^=v>>16;
    v.x+=v.y*v.z; v.y+=v.z*v.x; v.z+=v.x*v.y;
    return v;
}
// Mean cosine across one base direction bin.
float SplitLambert(uint bin,float3 normal)
{
    float2 corner=float2(SplitBin(bin));
    float sum=0;
    [unroll] for(uint k=0;k<16;++k)
        sum+=max(0,dot(normal,SplitSphere((corner+(float2(k&3,k>>2)+0.5f)/4)/float2(8,4))));
    return sum/16;
}
// Cascade -1. March each base direction across the depth buffer for the
// distance the world rays skip, and record which directions are blocked.
[numthreads(8,8,1)]
void SplitCm1(uint2 p : SV_DispatchThreadID)
{
    if(any(p>=g_BufferDimensions)) return;
    uint mask=0;
    if(SplitVisible(p))
    {
        float3 pos=SplitPosition(p);
        float w;
        float len=g_SplitCm1*g_SplitSpacing*(1u<<SplitLOD(pos,w));
        // The depth buffer is a staircase one pixel wide. An occluder has to rise
        // above this surface by more than that, or cloth and slopes shadow themselves.
        float3 normal=normalize(2*g_GeometryNormalBuffer[p].xyz-1);
        float bias=1.5f*length(pos-g_Eye)/g_BufferDimensions.y;
        uint salt=0;
#ifdef SPLIT_STABILIZE
        salt=32*(g_FrameIndex&1023); // The display history averages the directions.
#endif
        [loop] for(uint i=0;i<32;++i)
        {
            float2 jitter=float2(SplitPcg(uint3(p,i+salt)).xy)/4294967296.0f;
            float3 dir=SplitSphere((float2(SplitBin(i))+jitter)/float2(8,4));
            if(dot(dir,normal)<=0) continue;
            [loop] for(uint j=0;j<4;++j)
            {
                float3 q=pos+dir*len*((j+0.5f)/4);
                float4 h=mul(g_ViewProjection,float4(q,1));
                if(h.w<=0) continue;
                float2 uv=float2(0.5f,-0.5f)*h.xy/h.w+0.5f;
                if(any(uv<0) || any(uv>=1)) continue;
                uint2 s=uint2(uv*g_BufferDimensions);
                if(!SplitVisible(s)) continue;
                float sampleDepth=length(q-g_Eye);
                float3 object=SplitPosition(s);
                float objectDepth=length(object-g_Eye);
                if(dot(object-pos,normal)<bias) continue;
                if(objectDepth<sampleDepth*0.9992f && !(sampleDepth>objectDepth+len))
                {
                    mask|=1u<<i;
                    break;
                }
            }
        }
    }
    g_SplitCm1Mask[p.x+p.y*g_BufferDimensions.x]=mask;
}
#endif
#ifdef SPLIT_SPECULAR
// Four bilinear taps on the (8<<m)x(4<<m) equal-area direction grid.
void SplitAngular(float3 dir,uint m,out uint bins[4],out float weights[4])
{
    uint2 size=uint2(8u<<m,4u<<m);
    float2 uv=float2(frac(atan2(dir.y,dir.x)/(2*PI)),dir.z*0.5f+0.5f)*size-0.5f;
    float2 f=frac(uv);
    [unroll] for(uint j=0;j<4;++j)
    {
        int2 corner=int2(j&1,j>>1);
        int2 xy=int2(floor(uv))+corner;
        bins[j]=SplitSpread(uint(xy.x)&(size.x-1))|(SplitSpread(uint(clamp(xy.y,0,int(size.y)-1)))<<1);
        float2 v=lerp(1-f,f,float2(corner));
        weights[j]=v.x*v.y;
    }
}
// Merged radiance of one cascade, which already contains every farther one.
float4 SplitCone(float3 pos,uint lod,uint c,float3 dir)
{
    uint bins[4];
    float weights[4];
    SplitAngular(dir,c>0 ? c-1 : 0,bins,weights);
    float3 grid=pos/(g_SplitSpacing*(1u<<(lod+c)))-0.5f;
    float4 sum=0;
    [loop] for(uint i=0;i<8;++i)
    {
        uint n=SplitLookup(SplitKey(int3(floor(grid))+int3(SplitCorner(i)),lod),c,false);
        if(n==~0u) continue;
        float spatial=SplitWeight(i,frac(grid));
        uint start=c>0 ? SplitReduced(c,SplitStart(c,n)) : 4194304+32*n;
        [unroll] for(uint k=0;k<4;++k)
        {
            float4 value=unpackHalf4(g_SplitMerged[start+bins[k]]);
            if(value.w>0) sum+=spatial*weights[k]*float4(value.rgb,1);
        }
    }
    return sum;
}
// Ray-weighted radiance and transmittance of one cascade's own interval.
float4 SplitInterval(float3 pos,uint lod,uint c,float3 dir,out float mass)
{
    uint bins[4];
    float weights[4];
    SplitAngular(dir,c,bins,weights);
    float3 grid=pos/(g_SplitSpacing*(1u<<(lod+c)))-0.5f;
    float4 sum=0;
    mass=0;
    [loop] for(uint i=0;i<8;++i)
    {
        uint n=SplitLookup(SplitKey(int3(floor(grid))+int3(SplitCorner(i)),lod),c,false);
        if(n==~0u) continue;
        float spatial=SplitWeight(i,frac(grid));
        uint start=SplitStart(c,n);
        [unroll] for(uint k=0;k<4;++k)
        {
            uint3 history=g_SplitHistory[start+bins[k]];
            float weight=spatial*weights[k]*asfloat(history.z);
            sum+=weight*unpackHalf4(history.xy);
            mass+=weight;
        }
    }
    return sum/max(mass,1e-6f);
}
// Rough specular as a cone. Start at the cascade whose angular bins match
// the lobe, then composite the nearer intervals in front of it.
float3 SplitSpecular(float3 pos,uint lod,float3 dir,float roughness,float3 fallback)
{
    float lobe=max(2*roughness*roughness,1e-3f);
    int c=int(clamp(ceil(log2(0.627f/lobe))+1,0.0f,3.0f));
    float4 cone=0;
    [loop] for(;c>=0;--c)
    {
        cone=SplitCone(pos,lod,uint(c),dir);
        if(cone.w>0) break;
    }
    float3 light=cone.w>0 ? cone.rgb/cone.w : fallback;
    [loop] for(--c;c>=0;--c)
    {
        float mass;
        float4 interval=SplitInterval(pos,lod,uint(c),dir,mass);
        if(mass>0) light=interval.rgb+interval.a*light;
    }
    return light;
}
#endif
[numthreads(8,8,1)]
void SplitGather(uint2 p : SV_DispatchThreadID)
{
    if(any(p>=g_BufferDimensions)) return;
    if(!SplitVisible(p))
    {
#ifndef GI1_SPARSE_RC
        g_GIDenoiser_ColorBuffer[p]=0;
#endif
        g_IrradianceBuffer[p]=0;
        g_ReflectionBuffer[p]=0;
        return;
    }
    float3 pos=SplitPosition(p);
    float3 normal=normalize(2*g_GeometryNormalBuffer[p].xyz-1);
#ifdef GI1_SPLIT_OURS
    // Our pipeline: the irradiance read along CORTAO's bent normal; the probes still picked by the
    // surface's own normal.
    float3 readNormal=GIDiffuseNormal(p,normalize(2*g_ShadingNormalBuffer[p].xyz-1));
#else
    float3 readNormal=normal;
#endif
    float2 oct=readNormal.xy/dot(abs(readNormal),1.0f.xxx);
    if(readNormal.z<0) oct=(1-abs(oct.yx))*(2*step(0,oct)-1);
    float w;
    uint lod=SplitLOD(pos,w);
    float4 sum=0;
    float changed=0, mass=0;
#ifdef SPLIT_CM1
    uint blocked=g_SplitCm1Mask[p.x+p.y*g_BufferDimensions.x];
    float lambert[32];
    float open=0, hemisphere=0;
    [loop] for(uint b=0;b<32;++b)
    {
        lambert[b]=SplitLambert(b,normal);
        hemisphere+=lambert[b];
        if(!((blocked>>b)&1u)) open+=lambert[b];
    }
#endif
    [loop] for(uint l=0;l<(w<1?2u:1u);++l)
    {
        float3 grid=pos/(g_SplitSpacing*(1u<<(lod+l)))-0.5f;
        [loop] for(uint i=0;i<8;i++)
        {
            uint key=SplitKey(int3(floor(grid))+int3(SplitCorner(i)),lod+l);
            uint n=SplitLookup(key,0,false);
            if(n==~0u) continue;
            float weight=SplitWeight(i,frac(grid))*(l ? 1-w : w)*g_SplitNodes[n].w;
#ifdef SPLIT_ADAPTIVE
            changed+=weight*saturate(g_SplitEstimator[n].boost);
            mass+=weight;
#endif
#ifdef SPLIT_CM1_DIRECTIONAL
            // Per-direction gather. A blocked direction contributes darkness
            // in place of whatever the probe saw past the occluder.
            [loop] for(uint d=0;d<32;++d)
            {
                if(lambert[d]<=0) continue;
                float4 value=unpackHalf4(g_SplitMerged[4194304+32*n+d]);
                if(value.w>0) sum+=weight*lambert[d]*float4(((blocked>>d)&1u) ? 0 : value.rgb,1);
            }
#else
            float2 uv=(SplitTile(n)+4+3*oct)/float2(4096,2048);
            sum+=weight*g_SplitIrr.SampleLevel(g_LinearSampler,uv,0);
#endif
        }
    }
    float3 light=sum.rgb/max(1e-5f,sum.a);
#if defined(SPLIT_CM1) && !defined(SPLIT_CM1_DIRECTIONAL)
    // Ambient form. Scale the interpolated light by the unblocked cosine share.
    light*=open/max(hemisphere,1e-5f);
#endif
#if !defined(GI1_SPARSE_RC) && defined(SPLIT_STABILIZE)
    // Native gather bypasses GI-1's denoiser. Its ping-pong textures are
    // available here, so stabilize only the displayed light, never feedback.
    float count=1;
    // Probes that detected a change also shorten the display history.
    float limit=lerp(64.0f,2.0f,changed/max(mass,1e-6f));
    if(g_RCReset==2)
    {
        // The camera moved. Follow the surface to where it was last frame and
        // blend the four nearest pixels that still show it.
        float2 uv=(p+0.5f)/g_BufferDimensions;
        float2 at=(uv-g_VelocityBuffer[p].xy)*g_BufferDimensions-0.5f;
        float expected=toLinearDepth(transformPointProjection(uv,g_DepthBuffer[p].x,g_Reprojection).z,g_NearFar);
        int2 corner=int2(floor(at));
        float2 f=at-corner;
        float4 history=0;
        float total=0;
        [unroll] for(int t=0;t<4;++t)
        {
            int2 q=corner+int2(t&1,t>>1);
            if(any(q<0) || any(q>=int2(g_BufferDimensions))) continue;
            float stored=toLinearDepth(g_PreviousDepthBuffer[q].x,g_NearFar);
            float3 before=2*g_PreviousNormalBuffer[q].xyz-1;
            if(abs(stored-expected)>0.03f*expected || dot(normal,before)<0.8f) continue;
            float tap=((t&1) ? f.x : 1-f.x)*((t>>1) ? f.y : 1-f.y);
            history+=tap*g_GIDenoiser_PreviousColorBuffer.Load(int3(q,0));
            total+=tap;
        }
        if(total>0.05f)
        {
            history/=total;
            count=min(min(limit,32.0f),history.w+1);
            light=lerp(history.rgb,light,1.0f/count);
        }
    }
    else if(g_RCReset==0 && all(abs(g_VelocityBuffer[p].xy*g_BufferDimensions)<1.5f))
    {
        float depth=toLinearDepth(g_DepthBuffer[p].x,g_NearFar);
        float prevDepth=toLinearDepth(g_PreviousDepthBuffer[p].x,g_NearFar);
        float3 prevNormal=2*g_PreviousNormalBuffer[p].xyz-1;
        if(abs(depth-prevDepth)<0.01f*depth && dot(normal,prevNormal)>0.9f)
        {
            float4 history=g_GIDenoiser_PreviousColorBuffer.Load(int3(p,0));
            count=min(limit,history.w+1);
            light=lerp(history.rgb,light,1.0f/count);
        }
    }
    g_GIDenoiser_ColorBuffer[p]=float4(light,count);
#elif !defined(GI1_SPARSE_RC)
    g_GIDenoiser_ColorBuffer[p]=float4(light,1);
#endif
    g_IrradianceBuffer[p]=float4(PI*light,1);
#ifndef DISABLE_SPECULAR_MATERIALS
    g_ReflectionBuffer[p]=float4(light,1);
    bool traced=g_RoughnessBuffer[p].x<=g_GlossyReflectionsConstants.high_roughness_threshold;
#ifdef SPLIT_MIRROR_CONES
    traced=false;
#endif
    bool queued=traced;
#ifdef SPLIT_MIRROR_RAYS
    queued=true;
#endif
#ifdef SPLIT_SPECULAR
    // Cones are only as sharp as the probe directions, so they serve the rough
    // surfaces. Smoother ones keep their screen-space or world rays.
#ifdef SPLIT_CONE_FALLBACK
    // Smooth surfaces also get one, for rays the screen can't settle.
#else
    if(!traced)
#endif
    {
        float3 shading=normalize(2*g_ShadingNormalBuffer[p].xyz-1);
        float3 mirror=reflect(normalize(pos-g_Eye),shading);
        if(dot(mirror,normal)<0) mirror=reflect(mirror,normal);
        float roughness=g_RoughnessBuffer[p].x;
#ifdef SPLIT_MIRROR_CONES
        roughness=0;
#endif
        float3 glossy=SplitSpecular(pos,lod,mirror,roughness,light);
        g_ReflectionBuffer[p]=float4(lerp(glossy,light,roughness*roughness),1);
    }
#endif
    if(queued && GlossyReflections_QueueSample(p))
    {
        uint slot;
        InterlockedAdd(g_GlossyReflections_RtSampleCountBuffer[0],1,slot);
        g_GlossyReflections_RtSampleBuffer[slot]=GlossyReflections_PackSample(p);
    }
#endif
}

#endif
#ifdef SPLIT_GI1_GATHER
// Read the merged directional field before cosine convolution. GI-1 does
// its own SH projection and diffuse convolution after temporal filtering.
[numthreads(64,1,1)]
void SplitSampleProbes(uint id : SV_DispatchThreadID)
{
    uint tile=g_ScreenProbesConstants.probe_spawn_tile_size;
    uint2 dims=(g_BufferDimensions+tile-1)/tile;
    uint last=dims.x*dims.y-1;
    uint probe=ScreenProbes_GetCellAndProbeIndex(id).y;
    if(probe>=g_ScreenProbes_ProbeSpawnScanBuffer[last]+g_ScreenProbes_ProbeSpawnIndexBuffer[last]) return;
    uint2 p=ScreenProbes_UnpackSeed(g_ScreenProbes_ProbeSpawnBuffer[probe]);
    g_ScreenProbes_ProbeSpawnRadianceBuffer[id]=0;
    if(!SplitVisible(p)) return;
    float3 pos=SplitPosition(p);
    float3 dir=ScreenProbes_UnpackSample(g_ScreenProbes_ProbeSpawnSampleBuffer[id]);
    float2 sphere=float2(frac(atan2(dir.y,dir.x)/(2*PI)),dir.z*0.5f+0.5f);
    float2 uv=sphere*float2(8,4)-0.5f;
    float2 f=frac(uv);
    uint bins[4];
    float weights[4];
    [unroll] for(uint j=0;j<4;++j)
    {
        int2 corner=int2(j&1,j>>1);
        int2 xy=int2(floor(uv))+corner;
        bins[j]=SplitSpread(uint(xy.x)&7u)|(SplitSpread(uint(clamp(xy.y,0,3)))<<1);
        float2 v=lerp(1-f,f,float2(corner));
        weights[j]=v.x*v.y;
    }
    float w;
    uint lod=SplitLOD(pos,w);
    float4 sum=0;
    float mass=0;
    [loop] for(uint l=0;l<(w<1?2u:1u);++l)
    {
        float3 grid=pos/(g_SplitSpacing*(1u<<(lod+l)))-0.5f;
        [loop] for(uint i=0;i<8;++i)
        {
            uint key=SplitKey(int3(floor(grid))+int3(SplitCorner(i)),lod+l);
            uint n=SplitLookup(key,0,false);
            if(n==~0u) continue;
            float spatial=SplitWeight(i,frac(grid))*(l ? 1-w : w)*g_SplitNodes[n].w;
            [unroll] for(uint k=0;k<4;++k)
            {
                float4 value=unpackHalf4(g_SplitMerged[4194304+32*n+bins[k]]);
                if(value.w>0)
                {
                    float factor=spatial*weights[k];
                    sum+=factor*value;
                    mass+=factor;
                }
            }
        }
    }
    if(mass>0)
    {
        sum/=mass;
        // Invert the blended reciprocal distance. Sky maps to the far limit.
        float distanceHint=clamp(rcp(max(1e-6f,sum.w-1))-1,0.001f,1024.0f);
        g_ScreenProbes_ProbeSpawnRadianceBuffer[id]=ScreenProbes_PackRadiance(float4(sum.rgb,distanceHint));
    }
}
#endif
