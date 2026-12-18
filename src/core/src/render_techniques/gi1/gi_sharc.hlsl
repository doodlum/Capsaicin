// NVIDIA SHaRC 1.8.3, default RGB storage. One entry is 8 + 16 + 16 bytes.
#ifdef GI1_SHARC_UPDATE
#define SHARC_UPDATE 1
#define SHARC_QUERY 0
#else
#define SHARC_UPDATE 0
#define SHARC_QUERY 1
#endif
#define SHARC_ENABLE_RESPONSIVE_LIGHTING 0
#include "../../../../../third_party/sharc/include/SharcCommon.h"

RWStructuredBuffer<uint64_t> g_SharcKeys;
RWStructuredBuffer<SharcAccumulationData> g_SharcAccum;
RWStructuredBuffer<SharcPackedData> g_SharcData;
RWStructuredBuffer<uint4> g_SharcHits;
uint g_SharcRate;
float g_SharcScale;
#ifdef SHARC_STATS
RWStructuredBuffer<uint> g_SharcStats;
#endif

SharcParameters GISharcParams()
{
    SharcParameters p;
    p.hashGridParameters.cameraPosition=g_Eye;
    p.hashGridParameters.logarithmBase=SHARC_GRID_LOGARITHM_BASE;
    p.hashGridParameters.levelBias=SHARC_GRID_LEVEL_BIAS;
    p.hashGridParameters.sceneScale=g_SharcScale;
    uint stride;
    g_SharcKeys.GetDimensions(p.hashGridData.capacity,stride);
    p.hashGridData.hashEntriesBuffer=g_SharcKeys;
    p.accumulationBuffer=g_SharcAccum;
    p.resolvedBuffer=g_SharcData;
    p.radianceScale=65536;
    return p;
}

// position is where the ray met the surface. The software field tracer names a triangle near the
// hit, which can be the far face of a wall, so its barycentrics can place the hit outside the room
// and SHaRC would store outdoor light in cells shared with the room.
SharcHitData GISharcSurface(HitInfo hit,float3 incoming,float3 position,out MaterialBRDF brdf,out float3 emission)
{
    Instance inst=g_InstanceBuffer[hit.instanceIndex];
    float3x4 tr=g_TransformBuffer[inst.transform_index];
    TriangleNormUV tri=fetchVerticesNormUV(inst,hit.primitiveIndex);
    float2 uv=interpolate(tri.uv0,tri.uv1,tri.uv2,hit.barycentrics);
    Material mat=g_MaterialBuffer[inst.material_index];
    brdf=MakeMaterialBRDF(mat,uv);
    emission=0;
    if(hit.frontFace && any(mat.emissivity.xyz>0)) emission=emissiveAlphaScaled(mat,uv).xyz;
    SharcHitData surface;
    surface.positionWorld=transformPoint(interpolate(tri.v0,tri.v1,tri.v2,hit.barycentrics),tr);
#ifdef GI1_SDF_TRACE
    surface.positionWorld=position;
#endif
    float3 normal=normalize(transformNormal(cross(tri.v1-tri.v0,tri.v2-tri.v0),tr));
    surface.normalWorld=dot(normal,incoming)>0 ? -normal : normal;
    return surface;
}

bool GISharcTrace(RayInfo ray,float3 normal,uint passIndex,out HitInfo hit,out float t)
{
    t=MAX_HIT_DISTANCE;
#ifdef GI1_SW_SURFACE
    brixNormal=normal;
#endif
#ifdef GI1_SOFTWARE
    return SWWalk(ray,false,hit,t,passIndex);
#else
    ClosestRayQuery q=TraceRay<ClosestRayQuery>(ray);
    hit=(HitInfo)0;
    if(q.CommittedStatus()==COMMITTED_NOTHING) return false;
    hit=GetHitInfoRtInlineCommitted(q);
    t=q.CommittedRayT();
    return true;
#endif
}

// True when anything blocks a shadow ray.
bool GISharcOccluded(RayInfo ray,float3 normal)
{
#ifdef GI1_SW_SURFACE
    brixNormal=normal;
#endif
#ifdef GI1_SOFTWARE
    HitInfo blocker;
    float t;
    return SWWalk(ray,true,blocker,t,2);
#else
    ShadowRayQuery q=TraceRay<ShadowRayQuery>(ray);
    return q.CommittedStatus()!=COMMITTED_NOTHING;
#endif
}

#ifdef GI1_NRD_GODOT
float3 GodotDiffuse(float3 world,float3 normal,float3 toward);
#endif
#ifdef GI1_NRD_PROBES
// Bounce light at the rays' ends: GI-1's probes (gi_probes.hlsl).
float3 GIProbesIrradiance(float3 position,float3 normal,float3 view);
#define GIProbeIrradiance GIProbesIrradiance
#endif

#ifndef GI1_SHARC_BOUNCES
#define GI1_SHARC_BOUNCES 4
#endif

float3 GISharcSky(float3 dir)
{
    return g_UseDirectLighting ? g_EnvironmentBuffer.SampleLevel(g_TextureSampler,dir,0).rgb : 0;
}

#ifdef GI1_NRD
#include "gi_nrd.hlsl"
#endif

bool GISharcSample(uint slot,out uint did)
{
#ifdef GI1_NRD
    did=slot;
    return did<NrdRayCount();
#elif defined(RC_FALLBACK)
    did=0;
    if(slot>=g_RCCount[0]) return false;
    did=g_RCList[slot].x;
    return true;
#else
    did=slot;
    uint tile=g_ScreenProbesConstants.probe_spawn_tile_size;
    uint2 dims=(g_BufferDimensions+tile-1)/tile;
    uint last=dims.x*dims.y-1;
    return ScreenProbes_GetCellAndProbeIndex(did).y <
        g_ScreenProbes_ProbeSpawnScanBuffer[last]+g_ScreenProbes_ProbeSpawnIndexBuffer[last];
#endif
}

// Where each sample's ray starts: the pixel's surface.
float3 GISharcOrigin(uint did)
{
#ifdef GI1_NRD
    return SplitPosition(NrdPixel(did));
#elif defined(RC_FALLBACK)
    return 0; // Not used: the cascade fallback has no SDF tracer permutation.
#else
    uint index=ScreenProbes_GetCellAndProbeIndex(did).y;
    return SplitPosition(ScreenProbes_UnpackSeed(g_ScreenProbes_ProbeSpawnBuffer[index]));
#endif
}

HitInfo GISharcDecode(uint4 v)
{
    HitInfo hit=(HitInfo)0;
    hit.instanceIndex=v.x;
    hit.primitiveIndex=v.y&0x7fffffffu;
    hit.frontFace=(v.y>>31)!=0;
    hit.barycentrics=unpackHalf4(uint2(v.z,0)).xy;
    return hit;
}

#if defined(GI1_NRD) && defined(GI1_HYBRID_SSR)
// Screen space first, scheduled as in Assassin's Creed Shadows (acs_march.hlsl). GISharcScreen
// prepares every sample and lists it by lobe. Each lobe is marched in its own pass, and the rays
// the screen does not answer are listed for GISharcIntersect.
#define GI1_SHARC_SPLIT
#include "acs_march.hlsl"
RWStructuredBuffer<uint> g_SharcList;      // Three lists of g_SharcRays slots: world, diffuse, specular.
RWStructuredBuffer<uint> g_SharcListCount;
RWStructuredBuffer<float> g_SharcResume;   // Distance along the ray the world ray starts from.

uint g_SharcArgsList;
#endif

// Prepares a sample: the pixel, the ray, and the cases that need no ray. Returns false when the
// sample is already stored.
bool GISharcBegin(uint slot,uint did,bool prepare,out uint2 pixel,out float3 pos,out float3 normal,out float3 dir)
{
#ifdef GI1_NRD
#ifdef GI1_NRD_HALF
    // The prepare pass picks each block's sample and stores it; later passes read it back.
    if(prepare && did<NrdDiffCount())
    {
        pixel=NrdPickPixel(NrdCell(did));
        g_NrdPick[NrdCell(did)]=pixel.x|(pixel.y<<16);
    }
    else
        pixel=NrdPixel(did);
#else
    pixel=NrdPixel(did);
#endif
    if(prepare && did<NrdDiffCount())
    {
        bool valid=any(g_GeometryNormalBuffer[pixel].xyz);
        NrdPrepare(NrdCell(did),pixel,valid,valid ? normalize(2*g_ShadingNormalBuffer[pixel].xyz-1) : float3(0,0,1));
    }
#ifdef GI1_NRD_SPLIT
    if(prepare && did>=NrdDiffCount()) NrdPrepareSpec(NrdCell(did));
#endif
#else
    uint index=ScreenProbes_GetCellAndProbeIndex(did).y;
    pixel=ScreenProbes_UnpackSeed(g_ScreenProbes_ProbeSpawnBuffer[index]);
#endif
    normal=g_GeometryNormalBuffer[pixel].xyz;
    pos=0;
#ifdef GI1_NRD
    // Sampling the direction (blue noise, GGX) is done once, in the prepare pass; the passes after
    // read it back.
    if(prepare) { dir=NrdDirection(did); g_SharcDirs[slot]=GIPackDir(dir); }
    else dir=GIUnpackDir(g_SharcDirs[slot]);
#else
    dir=ScreenProbes_UnpackSample(g_ScreenProbes_ProbeSpawnSampleBuffer[did]);
#endif
    if(!prepare) { normal=normalize(2*normal-1); pos=SplitPosition(pixel); return true; }
    g_SharcHits[slot]=uint4(~0u,0,0,0);
    if(!any(normal))
    {
#ifdef GI1_NRD
        NrdStore(did,0,MAX_HIT_DISTANCE);
#else
        g_ScreenProbes_ProbeSpawnRadianceBuffer[did]=0;
#endif
        return false;
    }
    normal=normalize(2*normal-1);
    pos=SplitPosition(pixel);
#ifdef GI1_NRD
    if(dot(normal,dir)<=0)
    {
        NrdStore(did,0,0.001f);
        return false;
    }
#endif
    return true;
}

void GISharcWorld(uint slot,uint did,float3 pos,float3 normal,float3 dir,float resume)
{
    HitInfo hit;
    float t;
    RayInfo ray=MakeRayInfoClosest(pos,normal,dir,MAX_HIT_DISTANCE);
    if(resume>0)
    {
        // From where the screen march stopped, in open space: no surface offset.
        ray.origin=pos+dir*resume;
        // From the resume point itself: it lies at least ACS_MIN_T off the origin's surface, and
        // skipping a further 5 cm let rays that stopped just in front of a chair back or table
        // edge start beyond it and leak through (the breakfast room read 5% bright).
        ray.range=float2(0,MAX_HIT_DISTANCE);
        normal=0;
    }
    bool found=GISharcTrace(ray,normal,0,hit,t);
    t+=resume;
    if(!found)
    {
#ifdef GI1_NRD
        NrdStore(did,GISharcSky(dir),MAX_HIT_DISTANCE);
#else
        g_ScreenProbes_ProbeSpawnRadianceBuffer[did]=ScreenProbes_PackRadiance(float4(GISharcSky(dir),MAX_HIT_DISTANCE));
#endif
        return;
    }
    // Cache the actual first intersection. Query never retraces this ray.
    g_SharcHits[slot]=uint4(hit.instanceIndex,hit.primitiveIndex|(uint(hit.frontFace)<<31),
        packHalf4(float4(hit.barycentrics,0,0)).x,asuint(t));
}

#ifdef GI1_SHARC_SPLIT
uint GISharcRays()
{
    return NrdRayCount();
}

// One atomic per wave keeps the lists cheap to build.
void GISharcAppend(uint list,uint slot)
{
    uint count=WaveActiveCountBits(true),base;
    if(WaveIsFirstLane()) InterlockedAdd(g_SharcListCount[list],count,base);
    base=WaveReadLaneFirst(base);
    g_SharcList[list*GISharcRays()+base+WavePrefixCountBits(true)]=slot;
}

[numthreads(64,1,1)]
void GISharcScreen(uint2 lane : SV_DispatchThreadID)
{
    uint slot=lane.x+(lane.y<<21);
    uint did;
    if(!GISharcSample(slot,did)) return;
    uint2 pixel;
    float3 pos,normal,dir;
    if(!GISharcBegin(slot,did,true,pixel,pos,normal,dir)) return;
    g_SharcResume[slot]=0;
    bool spec=NrdSpec(did,pixel);
    if(spec)
    {
        // Slide 66: rough specular rays, and those far from the mirror direction, take the diffuse
        // SH in their direction instead of a ray. Here that is last frame's denoised diffuse.
        float3 view=normalize(g_Eye-pos);
        float3 n=normalize(2*g_ShadingNormalBuffer[pixel].xyz-1);
        float3 mirror=reflect(-view,n);
        float2 previous=(pixel+0.5f)/g_BufferDimensions-g_VelocityBuffer[pixel].xy;
        if((g_RoughnessBuffer[pixel].x>ACS_SKIP_ROUGHNESS || dot(dir,mirror)<ACS_SKIP_COSINE) &&
            all(previous>0) && all(previous<1))
        {
#ifdef GI1_NRD_PROBES
            // The probes in the ray's direction, on both tiers. Last frame's denoised diffuse,
            // read below where there are no probes, went through NRD_SH_ResolveDiffuse, which
            // applies the cosine a second time: Sponza's rough stone reflected 5-10% too dark.
            NrdStoreNorm(did,GIProbeIrradiance(pos,dir,normalize(pos-g_Eye))/PI,1);
            return;
#endif
            uint2 cell=min(uint2(previous*NrdGrid()),NrdGrid()-1);
            float4 d0=g_NrdFilteredDiff[cell];
#ifdef GI1_NRD_HALF
            float3 light=NRD_SH_ResolveDiffuse(REBLUR_BackEnd_UnpackSh(d0,g_NrdFilteredDiffSh1[cell].xyz),dir);
#else
            float3 light=REBLUR_BackEnd_UnpackRadianceAndNormHitDist(d0).rgb;
#endif
            NrdStoreNorm(did,max(light,0),d0.w);
            return;
        }
    }
    GISharcAppend(spec ? 2 : 1,slot);
}

// Both lobes march with the same code; the lobe is fixed per kernel so each pass is specialised.
void GISharcMarch(uint2 lane,bool spec)
{
    uint index=lane.x+(lane.y<<21);
    uint list=spec ? 2 : 1;
    if(index>=g_SharcListCount[list]) return;
    uint slot=g_SharcList[list*GISharcRays()+index];
    uint did;
    GISharcSample(slot,did);
    uint2 pixel;
    float3 pos,normal,dir;
    GISharcBegin(slot,did,false,pixel,pos,normal,dir);
    float jitter=(SplitHash(did^(g_FrameIndex*0x9e3779b9u))&0xffffu)/65536.0f+1.0f/65536;
    float3 origin=offsetPosition(pos,normal);
    float reach=spec ? AcsSpecularLength(pos,g_RoughnessBuffer[pixel].x) : AcsDiffuseLength(pos);
    uint2 hitPixel;
    float t;
    bool hit=AcsMarch(origin,dir,reach,spec ? ACS_SPECULAR_STEPS : ACS_DIFFUSE_STEPS,spec,jitter,hitPixel,t);
    // The depth test passes wherever the ray runs behind the visible surface. If that surface
    // faces away from the ray, the ray went behind it, and lighting it from that side would
    // light its back: such rays go to the world from their origin instead.
    if(hit && dot(normalize(2*g_GeometryNormalBuffer[hitPixel].xyz-1),dir)>0)
    {
        g_SharcResume[slot]=0;
        GISharcAppend(0,slot);
        return;
    }
    if(hit)
    {
        // Slides 55 and 69: keep the hit, take its material from the G-buffer, and light it as any
        // other hit. The visibility buffer names the triangle there.
        float4 visibility=g_VisibilityBuffer[hitPixel];
        float distance=length(SplitPosition(hitPixel)-pos);
        g_SharcHits[slot]=uint4(asuint(visibility.z),asuint(visibility.w)|(1u<<31),
            packHalf4(float4(visibility.xy,0,0)).x,asuint(distance));
        return;
    }
    g_SharcResume[slot]=t;
    GISharcAppend(0,slot);
}

[numthreads(64,1,1)]
void GISharcMarchDiffuse(uint2 lane : SV_DispatchThreadID) { GISharcMarch(lane,false); }

[numthreads(64,1,1)]
void GISharcMarchSpecular(uint2 lane : SV_DispatchThreadID) { GISharcMarch(lane,true); }

[numthreads(1,1,1)]
void GISharcArgs()
{
    uint groups=(g_SharcListCount[g_SharcArgsList]+63)/64;
    DispatchCommand dispatch;
    dispatch.num_groups_x=min(groups,32768u);
    dispatch.num_groups_y=(groups+32767)/32768;
    dispatch.num_groups_z=1;
    dispatch.padding=0;
    g_DispatchCommandBuffer[0]=dispatch;
}
#endif

[numthreads(64,1,1)]
void GISharcIntersect(uint2 lane : SV_DispatchThreadID)
{
    uint slot=lane.x+(lane.y<<21);
#ifdef GI1_SHARC_SPLIT
    if(slot>=g_SharcListCount[0]) return;
    slot=g_SharcList[slot];
    float resume=g_SharcResume[slot];
#else
    float resume=0;
#endif
    uint did;
    if(!GISharcSample(slot,did)) return;
    uint2 pixel;
    float3 pos,normal,dir;
#ifdef GI1_SHARC_SPLIT
    GISharcBegin(slot,did,false,pixel,pos,normal,dir);
#else
    if(!GISharcBegin(slot,did,true,pixel,pos,normal,dir)) return;
#endif
    GISharcWorld(slot,did,pos,normal,dir,resume);
}

#ifdef GI1_SHARC_UPDATE
void GISharcUpdatePath(HitInfo hit,float3 position,float3 dir,uint did);
[numthreads(64,1,1)]
void GISharcUpdate(uint2 lane : SV_DispatchThreadID)
{
    uint slot=lane.x+(lane.y<<21);
    uint did;
    if(!GISharcSample(slot,did)) return;
    if(!g_UseDirectLighting || (SplitHash(did)+g_FrameIndex)%g_SharcRate!=0) return;
    uint4 vHit=g_SharcHits[slot];
    if(vHit.x==~0u) return;
#ifdef GI1_NRD
    float3 dir=NrdRayDir(did);
#else
    float3 dir=ScreenProbes_UnpackSample(g_ScreenProbes_ProbeSpawnSampleBuffer[did]);
#endif
    GISharcUpdatePath(GISharcDecode(vHit),GISharcOrigin(did)+dir*asfloat(vHit.w),dir,did);
}

// SHaRC's update from a ray's first hit: its direct light, then one cosine-weighted bounce.
void GISharcUpdatePath(HitInfo hit,float3 position,float3 dir,uint did)
{
    float t;
    SharcParameters p=GISharcParams();
    SharcState state;
    SharcInit(state);
    Random rng=MakeRandom(did^0x19cd672bu,g_FrameIndex);
    MaterialBRDF brdf;
    float3 emission;
    SharcHitData surface=GISharcSurface(hit,dir,position,brdf,emission);
    if(any(emission)) return;
    float3 direct=GIHitDirect(surface.positionWorld,surface.normalWorld,dir,brdf,did);
#ifdef SHARC_STATS
    InterlockedAdd(g_SharcStats[0],1);
#endif
    if(!SharcUpdateHit(p,state,surface,direct,rng.rand())) return;
#ifdef USE_MULTI_BOUNCE
    // Cosine-weighted Lambert continuation (the PDF cancels cos(theta)/pi), for as long as SHaRC
    // asks: SharcUpdateHit stops the path where it reads the cache instead. Stopping after the
    // second hit lost every further bounce, and indoor scenes came out a third too dark. Each hit's
    // direct light already samples the sky and the area lights, so a bounce that misses or meets an
    // emitter adds nothing: adding it as well counted the sky twice outdoors.
    for(uint bounce=1;bounce<=GI1_SHARC_BOUNCES;++bounce)
    {
        float3 u,v;
        GetOrthoVectors(surface.normalWorld,u,v);
        float r=rng.rand(),sn,cs;
        sincos(2*PI*rng.rand(),sn,cs);
        dir=sqrt(r)*(u*cs+v*sn)+sqrt(1-r)*surface.normalWorld;
        SharcSetThroughput(state,brdf.albedo);
        RayInfo next=MakeRayInfoClosest(surface.positionWorld,surface.normalWorld,dir,MAX_HIT_DISTANCE);
        if(!GISharcTrace(next,surface.normalWorld,1,hit,t)) return;
        surface=GISharcSurface(hit,dir,next.origin+dir*t,brdf,emission);
        if(any(emission)) return;
        direct=GIHitDirect(surface.positionWorld,surface.normalWorld,dir,brdf,did^(0x93752abu*bounce));
        if(!SharcUpdateHit(p,state,surface,direct,rng.rand())) return;
    }
#endif
}
#endif

[numthreads(64,1,1)]
void GISharcResolve(uint i : SV_DispatchThreadID)
{
    SharcResolveParameters r;
    r.cameraPositionPrev=g_PreviousEye;
    r.accumulationFrameNum=32;
    r.responsiveFrameNum=1;
    r.staleFrameNumMax=32;
    r.frameIndex=g_FrameIndex;
    SharcResolveEntry(i,GISharcParams(),r);
}

float3 GISharcLighting(HitInfo hit,float3 origin,float3 dir,float t,uint seed,bool probe)
{
    if(!g_UseDirectLighting) return 0;
    MaterialBRDF brdf;
    float3 emission;
    SharcHitData surface=GISharcSurface(hit,dir,origin+dir*t,brdf,emission);
    if(any(emission)) return emission;
#ifdef GI1_NRD_PROBES
#ifdef GI1_SHARC_HITS
    // The probe rays keep their lit hits in SHaRC's cache (GIProbeTrace). Where it holds this
    // hit's cell, that light is read and the hit's shadow rays and probe read are spared.
    {
        SharcParameters p=GISharcParams();
        uint level=HashGridGetLevel(surface.positionWorld,p.hashGridParameters);
        float3 cached;
        if(t>HashGridGetVoxelSize(level,p.hashGridParameters) && SharcGetCachedRadiance(p,surface,cached,false))
            return cached;
    }
#endif
    // The probes carry the sky and every further bounce, as they do when read alone: the other
    // lights and the sun with a shadow ray, the rest from the probes.
    return GIHitDirect(surface.positionWorld,surface.normalWorld,dir,brdf,seed,true)+
        brdf.albedo/PI*GIProbeIrradiance(surface.positionWorld,surface.normalWorld,dir);
#endif
#ifdef GI1_NRD_GODOT
    // Direct light exactly, and the further bounces from Godot SDFGI's probes. The probes already
    // hold the sky and emissive surfaces, so with them the direct light takes only the delta lights:
    // sampling the environment here as well counted the sky twice, and the breakfast room came out
    // twice as bright as the path tracer.
#ifdef USE_MULTI_BOUNCE
    return GIHitDirect(surface.positionWorld,surface.normalWorld,dir,brdf,seed,true)+
        brdf.albedo*GodotDiffuse(surface.positionWorld,surface.normalWorld,-dir);
#else
    return GIHitDirect(surface.positionWorld,surface.normalWorld,dir,brdf,seed);
#endif
#endif
    SharcParameters p=GISharcParams();
    uint level=HashGridGetLevel(surface.positionWorld,p.hashGridParameters);
    float size=HashGridGetVoxelSize(level,p.hashGridParameters);
    // Reject short segments to avoid reading a cache cell at the ray origin.
    if(t>size)
    {
#ifdef SHARC_STATS
        if(probe) InterlockedAdd(g_SharcStats[1],1);
#endif
        float3 radiance;
        if(SharcGetCachedRadiance(p,surface,radiance,false))
        {
#ifdef SHARC_STATS
            if(probe) InterlockedAdd(g_SharcStats[2],1);
#endif
            return radiance;
        }
    }
    // As in native GI-1, reflection rays only read cached lighting here.
    if(!probe) return 0;
    return GIHitDirect(surface.positionWorld,surface.normalWorld,dir,brdf,seed);
}

[numthreads(64,1,1)]
void GISharcQuery(uint2 lane : SV_DispatchThreadID)
{
    uint slot=lane.x+(lane.y<<21);
    uint did;
    if(!GISharcSample(slot,did)) return;
    uint4 v=g_SharcHits[slot];
    if(v.x==~0u) return;
    HitInfo hit=GISharcDecode(v);
    float t=asfloat(v.w);
#ifdef GI1_NRD
    float3 dir=NrdRayDir(did);
#else
    float3 dir=ScreenProbes_UnpackSample(g_ScreenProbes_ProbeSpawnSampleBuffer[did]);
#endif
    float3 radiance=GISharcLighting(hit,GISharcOrigin(did),dir,t,did,true);
#ifdef GI1_NRD
    NrdStore(did,radiance,t);
#else
    g_ScreenProbes_ProbeSpawnRadianceBuffer[did]=ScreenProbes_PackRadiance(float4(radiance,t));
#endif
}

