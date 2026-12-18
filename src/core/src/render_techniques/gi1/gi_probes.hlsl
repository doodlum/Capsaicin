// GI-1's world probes: camera cascades of irradiance probes traced with hardware rays.
//
// Godot SDFGI's probes (Godot 4.5, servers/rendering/renderer_rd/environment/gi.cpp and
// shaders/environment/sdfgi_integrate.glsl, MIT licence), laid out as stock Godot: cascades of
// 17x17x17 probes, one every 8 cells of 128, each cascade twice the last, the height scaled by
// Godot's 75% y scale. Every probe takes the same rays every frame, so the cost is fixed whether
// the camera moves or not, and a probe that scrolls into a cascade starts from the coarser
// cascade's light where it is, not from black. What hardware rays change: the rays are traced
// against the triangles, and Godot reads its distance field for visibility; with rays only, each probe keeps the
// mean and mean square of its ray lengths about each direction and a surface weighs a probe by a
// Chebyshev test against them, as in Majercik et al., "Dynamic Diffuse Global Illumination with
// Ray-Traced Irradiance Fields" (JCGT 2019).
//
// Each probe owns a tile in two octahedral atlases, each with a one texel border for bilinear
// filtering: 8x8 of irradiance (the cosine weighted mean radiance), and 16x16 of ray length
// moments, which must place walls more finely. Each texel keeps weighted sums, the weights in its
// last channel, fading by the same share each frame: a texel no ray came near this frame barely
// changes, where an average of whatever rays there were would take a direction far off for it.
#ifndef GI_PROBES_HLSL
#define GI_PROBES_HLSL

struct GIProbeParams
{
    uint4  dims;        // probes across x, y, z in a cascade; w the cascades
    uint4  misc;        // x rays per probe a frame, y frame, z the cascade the scroll pass seeds
    float4 tune;        // x history kept per update, y normal bias, z view bias (of the spacing), w depth sharpness
    float4 rotation[3]; // this frame's rotation of the ray pattern
    int4   origin[4];   // each cascade's lowest probe, in its own probe lattice
    float4 spacing;     // each cascade's probe spacing across
    float4 axis;        // the spacing on each axis, as a share of that: Godot's y scale
};
ConstantBuffer<GIProbeParams> g_GIProbes;
RWStructuredBuffer<float4> g_GIProbeRays;     // radiance, and the length (negative: a back face)
RWStructuredBuffer<uint4>  g_GIProbeState;    // key of the lattice point held, age, back face share (1/1000), offset
RWTexture2D<float4> g_GIProbeIrradianceRW;
RWTexture2D<float4> g_GIProbeDepthRW;
Texture2D<float4>   g_GIProbeIrradiance;
Texture2D<float4>   g_GIProbeDepth;

#define GIP_DIMS g_GIProbes.dims.xyz
#define GIP_CASCADES g_GIProbes.dims.w
#define GIP_RAYS g_GIProbes.misc.x

float2 GIPSignNotZero(float2 v) { return float2(v.x>=0 ? 1 : -1,v.y>=0 ? 1 : -1); }
float2 GIPOctEncode(float3 n)
{
    float2 p=n.xy/(abs(n.x)+abs(n.y)+abs(n.z));
    return n.z<0 ? (1-abs(p.yx))*GIPSignNotZero(p) : p;
}
float3 GIPOctDecode(float2 e)
{
    float3 v=float3(e,1-abs(e.x)-abs(e.y));
    if(v.z<0) v.xy=(1-abs(v.yx))*GIPSignNotZero(v.xy);
    return normalize(v);
}

int3 GIPOrigin(uint c) { return g_GIProbes.origin[c].xyz; }
float GIPSpacing(uint c) { return g_GIProbes.spacing[c]; }
float3 GIPStep(uint c) { return g_GIProbes.spacing[c]*g_GIProbes.axis.xyz; }
// The cascade's slot holding lattice point w: the cascades wrap as they scroll.
uint3 GIPSlot(int3 w) { int3 d=int3(GIP_DIMS); return uint3((w%d+d)%d); }
uint GIPProbe(uint3 slot,uint c) { return slot.x+GIP_DIMS.x*(slot.y+GIP_DIMS.y*(slot.z+GIP_DIMS.z*c)); }
// The lattice point a slot holds this frame.
int3 GIPWorld(uint3 slot,uint c)
{
    int3 o=GIPOrigin(c);
    return o+int3((int3(slot)-int3(GIPSlot(o))+int3(GIP_DIMS))%int3(GIP_DIMS));
}
float3 GIPPosition(int3 w,uint c) { return float3(w)*GIPStep(c); }
// A probe moves off nearby surfaces and out of geometry, by up to 0.45 of the spacing, kept in
// three 10 bit signed fields.
uint GIPPackOffset(float3 o)
{
    int3 q=int3(round(clamp(o/0.45f,-1,1)*511));
    return uint(q.x&1023)|(uint(q.y&1023)<<10)|(uint(q.z&1023)<<20);
}
float3 GIPUnpackOffset(uint v)
{
    int3 q=(int3(uint3(v,v>>10,v>>20)<<22))>>22;
    return float3(q)*(0.45f/511);
}
// Where the probe in a slot stands, moved.
float3 GIPProbePosition(int3 w,uint probe,uint c)
{
    return GIPPosition(w,c)+GIPUnpackOffset(g_GIProbeState[probe].w)*GIPStep(c);
}
uint GIPKey(int3 w,uint c) { return 0x80000000u|(c<<30)|(uint(w.x&1023)<<20)|(uint(w.y&1023)<<10)|uint(w.z&1023); }
#define GIP_IRRADIANCE 8
#define GIP_DEPTH 16
#define GIP_LENIENT 1
#define GIP_FLOOR(x) max(0.05f,x)
uint2 GIPTile(uint3 slot,uint c,uint size=GIP_IRRADIANCE) { return uint2(slot.x+GIP_DIMS.x*slot.y,slot.z+GIP_DIMS.z*c)*size; }
float2 GIPUV(uint3 slot,uint c,float3 dir,uint size=GIP_IRRADIANCE)
{
    float2 atlas=float2(GIP_DIMS.x*GIP_DIMS.y,GIP_DIMS.z*GIP_CASCADES)*size;
    return (GIPTile(slot,c,size)+1+(GIPOctEncode(dir)*0.5f+0.5f)*(size-2))/atlas;
}
// The direction a tile's texel stands for, the border texels the interior texel they copy.
float3 GIPTexelDirection(uint texel,uint size=GIP_IRRADIANCE)
{
    uint last=size-1;
    uint2 q=uint2(texel%size,texel/size);
    if(q.x==0||q.x==last) q=uint2(clamp(q.x,1u,last-1),last-q.y);
    if(q.y==0||q.y==last) q=uint2(last-q.x,clamp(q.y,1u,last-1));
    return GIPOctDecode((float2(q-1)+0.5f)/(0.5f*(size-2))-1);
}
float3 GIPRayDirection(uint ray)
{
    // Spherical Fibonacci, turned each frame.
    float z=1-(2*ray+1)/float(GIP_RAYS);
    float phi=ray*2.39996323f;
    float3 d=float3(sqrt(saturate(1-z*z))*float2(cos(phi),sin(phi)),z);
    return normalize(float3(dot(g_GIProbes.rotation[0].xyz,d),dot(g_GIProbes.rotation[1].xyz,d),dot(g_GIProbes.rotation[2].xyz,d)));
}
// How far inside a cascade a point lies: 1 a spacing in from its outer probes, 0 at them.
float GIPCascadeWeight(float3 p,uint c)
{
    float s=GIPSpacing(c);
    float3 lo=GIPPosition(GIPOrigin(c),c),hi=GIPPosition(GIPOrigin(c)+int3(GIP_DIMS)-1,c);
    float3 inside=min(p-lo,hi-p)/GIPStep(c);
    return saturate(min(inside.x,min(inside.y,inside.z)));
}
// A probe inside geometry sees mostly back faces, and is passed over.
bool GIPProbeLive(uint probe) { return g_GIProbeState[probe].z<250; }

// Irradiance at p, facing n, from one cascade: its eight probes about the point, each weighed by
// how far it lies behind the surface and whether it can see the point. view runs to the surface.
float3 GIPCascadeIrradiance(float3 p,float3 n,float3 view,uint c,out float found,bool strict=true)
{
    float s=GIPSpacing(c);
    float3 biased=p+(n*g_GIProbes.tune.y-view*g_GIProbes.tune.z)*s;
    float3 grid=biased/GIPStep(c)-float3(GIPOrigin(c));
    float3 base=clamp(floor(grid),0,float3(GIP_DIMS)-2);
    float3 a=saturate(grid-base);
    float3 sum=0;
    float total=0;
    [unroll] for(uint k=0;k<8;k++)
    {
        uint3 off=uint3(k&1,(k>>1)&1,k>>2);
        int3 w=GIPOrigin(c)+int3(base)+int3(off);
        uint3 slot=GIPSlot(w);
        uint index=GIPProbe(slot,c);
        if(!GIPProbeLive(index)) continue;
        float3 probe=GIPProbePosition(w,index,c);
        float3 tri=select(off!=0,a,1-a);
        float weight=1;
        float wrap=(dot(normalize(probe-p),n)+1)*0.5f;
        weight*=wrap*wrap+0.2f;
        float3 out_=biased-probe;
        float d=length(out_);
        float4 sums=g_GIProbeDepth.SampleLevel(g_LinearSampler,GIPUV(slot,c,d>1e-5f ? out_/d : n,GIP_DEPTH),0);
        float2 m=sums.z>1e-6f ? sums.xy/sums.z : 0;
        // Back faces toward the point: the probe is behind geometry from it, outside the room it
        // lights. Rays grazing past the wall would otherwise let the Chebyshev test through.
        float backShare=sums.z>1e-6f ? sums.w/sums.z : 0;
        if(strict) weight*=pow(saturate(1-backShare),4);
        if(strict && m.x>0 && d>m.x)
        {
            float variance=abs(m.y-m.x*m.x),delta=d-m.x;
            float chebyshev=variance/(variance+delta*delta);
            weight*=GIP_FLOOR(chebyshev*chebyshev*chebyshev);
        }
        weight=max(weight,1e-6f);
        if(weight<0.2f) weight*=weight*weight/0.04f;
        weight*=tri.x*tri.y*tri.z;
        float4 e=g_GIProbeIrradiance.SampleLevel(g_LinearSampler,GIPUV(slot,c,n),0);
        sum+=weight*e.rgb/max(e.a,1e-6f);
        total+=weight;
    }
    found=total>1e-7f ? 1 : 0;
    return found ? PI*sum/total : 0;
}

// Irradiance at a surface, from the finest cascade holding it, blended into the next one out near
// its edge. Where the cascades holding it leave weight over, near the last one's edge, what they
// gave is scaled up to stand for all of it: the sky stands in only past every cascade. Where no
// probe passes the visibility test, the probes are read without it, as Godot's last resort.
// view runs from the viewer, or a ray's origin, to the surface.
float3 GIProbesIrradiance(float3 position,float3 normal,float3 view)
{
    float3 irradiance=0;
    float remaining=1;
    int inside=-1;
    [loop] for(uint c=0;c<GIP_CASCADES && remaining>0;++c)
    {
        float weight=GIPCascadeWeight(position,c);
        if(weight<=0) continue;
        if(inside<0) inside=c;
        float found;
        float3 e=GIPCascadeIrradiance(position,normal,view,c,found);
        weight*=found;
        irradiance+=remaining*weight*e;
        remaining*=1-weight;
    }
    if(remaining<1) return irradiance/(1-remaining);
    if(inside>=0 && GIP_LENIENT)
    {
        float found;
        return GIPCascadeIrradiance(position,normal,view,inside,found,false);
    }
    return g_UseDirectLighting ? PI*g_EnvironmentBuffer.SampleLevel(g_TextureSampler,normal,6).rgb : 0;
}

// Slots whose lattice point changed scrolled in: they start from the coarser cascade's light
// where they now stand, as Godot's scroll seeds them from the parent cascade. One cascade a pass,
// coarsest first, so a parent is seeded before its children read it.
[numthreads(64,1,1)]
void GIProbeScroll(uint3 group:SV_GroupID,uint lane:SV_GroupIndex)
{
    uint c=g_GIProbes.misc.z;
    uint index=group.x;
    uint3 slot=uint3(index%GIP_DIMS.x,(index/GIP_DIMS.x)%GIP_DIMS.y,index/(GIP_DIMS.x*GIP_DIMS.y));
    int3 w=GIPWorld(slot,c);
    uint probe=GIPProbe(slot,c);
    uint key=GIPKey(w,c);
    if(g_GIProbeState[probe].x==key) return;
    float3 position=GIPPosition(w,c);
    float3 dir=GIPTexelDirection(lane);
    float3 seeded=0;
    uint age=0;
    uint parent=c+1;
    if(parent<GIP_CASCADES && GIPCascadeWeight(position,parent)>0)
    {
        // The parent's eight probes about this one, weighed by distance and facing, read at the
        // nearest texel: the atlas is written here, so it is not sampled.
        float s=GIPSpacing(parent);
        float3 grid=position/GIPStep(parent)-float3(GIPOrigin(parent));
        float3 base=clamp(floor(grid),0,float3(GIP_DIMS)-2);
        float3 a=saturate(grid-base);
        float total=0;
        uint parentAge=0;
        [unroll] for(uint k=0;k<8;k++)
        {
            uint3 off=uint3(k&1,(k>>1)&1,k>>2);
            int3 pw=GIPOrigin(parent)+int3(base)+int3(off);
            uint3 ps=GIPSlot(pw);
            uint pp=GIPProbe(ps,parent);
            if(!GIPProbeLive(pp)) continue;
            float3 tri=select(off!=0,a,1-a);
            float weight=tri.x*tri.y*tri.z*(0.2f+saturate(dot(normalize(GIPPosition(pw,parent)-position+1e-4f),dir)));
            float2 texel=GIPTile(ps,parent)+1+(GIPOctEncode(dir)*0.5f+0.5f)*6;
            float4 e=g_GIProbeIrradianceRW[uint2(texel)];
            seeded+=weight*e.rgb/max(e.a,1e-6f);
            total+=weight;
            parentAge=max(parentAge,g_GIProbeState[pp].y);
        }
        seeded=total>0 ? seeded/total : 0;
        // The parent's light stands for a couple of updates' worth, once the parent has some.
        age=parentAge>=8 && total>0 ? 2 : 0;
    }
    uint2 texel=GIPTile(slot,c)+uint2(lane%8,lane/8);
    // The parent's light weighs about two frames' rays.
    float seedWeight=age>0 ? 0.25f*GIP_RAYS : 0;
    g_GIProbeIrradianceRW[texel]=float4(seeded*seedWeight,seedWeight);
    // No lengths yet: the first update replaces them.
    [unroll] for(uint k=0;k<4;k++)
    {
        uint t=lane+64*k;
        g_GIProbeDepthRW[GIPTile(slot,c,GIP_DEPTH)+uint2(t%GIP_DEPTH,t/GIP_DEPTH)]=0;
    }
    if(!lane) g_GIProbeState[probe]=uint4(key,age,0,0);
}

// One thread a ray: x the ray, y the probe in its cascade, z the cascade.
[numthreads(32,1,1)]
void GIProbeTrace(uint3 id:SV_DispatchThreadID)
{
    uint ray=id.x,c=id.z;
    if(ray>=GIP_RAYS) return;
    uint index=id.y;
    uint3 slot=uint3(index%GIP_DIMS.x,(index/GIP_DIMS.x)%GIP_DIMS.y,index/(GIP_DIMS.x*GIP_DIMS.y));
    uint probe=GIPProbe(slot,c);
    float3 origin=GIPProbePosition(GIPWorld(slot,c),probe,c);
    float3 dir=GIPRayDirection(ray);
    RayInfo info;
    info.origin=origin;
    info.direction=dir;
    info.range=float2(0,1e4f);
    HitInfo hit;
    float t;
    uint slotIndex=probe*GIP_RAYS+ray;
    if(!GISharcTrace(info,0,0,hit,t))
    {
        // The probes carry the sky; the sun, too small for their rays, is a light at each hit.
#ifdef GI1_SUN
        g_GIProbeRays[slotIndex]=float4(GISkyWithoutSun(dir,GISharcSky(dir)),1e4f);
#else
        g_GIProbeRays[slotIndex]=float4(GISharcSky(dir),1e4f);
#endif
        return;
    }
    if(!hit.frontFace)
    {
        g_GIProbeRays[slotIndex]=float4(0,0,0,-t);
        return;
    }
    MaterialBRDF brdf;
    float3 emission;
    SharcHitData surface=GISharcSurface(hit,dir,origin+dir*t,brdf,emission);
    float3 radiance=emission;
    uint seed=SplitHash(probe*1031+ray+g_GIProbes.misc.y*7919);
    if(g_UseDirectLighting)
        radiance+=GIHitDirect(surface.positionWorld,surface.normalWorld,dir,brdf,seed,true);
    // Further bounces from the probes themselves.
    radiance+=min(brdf.albedo,0.9f)/PI*GIProbesIrradiance(surface.positionWorld,surface.normalWorld,dir);
    g_GIProbeRays[slotIndex]=float4(radiance,t);
#if defined(GI1_SHARC_HITS) && defined(GI1_SHARC_UPDATE)
    // The same lit hit, kept in SHaRC's cache, where the screen's rays read their hits' light.
    if(!any(emission) && (SplitHash(probe*7919+ray)+g_FrameIndex)%g_SharcRate==0)
    {
        SharcState state;
        SharcInit(state);
        SharcUpdateHit(GISharcParams(),state,surface,radiance,(SplitHash(seed^0x5bd1e995u)>>8)*(1.0f/16777216));
    }
#endif
}

groupshared float4 gsGIPRay[64];
groupshared float3 gsGIPDir[64];
// One group a probe, one thread an atlas texel: this frame's rays folded into the history, which
// keeps all of it at first and then a fixed share, as Godot's running window does.
[numthreads(64,1,1)]
void GIProbeBlend(uint3 group:SV_GroupID,uint lane:SV_GroupIndex)
{
    uint c=group.y,index=group.x;
    uint3 slot=uint3(index%GIP_DIMS.x,(index/GIP_DIMS.x)%GIP_DIMS.y,index/(GIP_DIMS.x*GIP_DIMS.y));
    uint probe=GIPProbe(slot,c);
    uint rays=min(GIP_RAYS,64u);
    if(lane<rays)
    {
        gsGIPRay[lane]=g_GIProbeRays[probe*GIP_RAYS+lane];
        gsGIPDir[lane]=GIPRayDirection(lane);
    }
    GroupMemoryBarrierWithGroupSync();
    float3 dir=GIPTexelDirection(lane);
    float maxDepth=2*GIPSpacing(c);
    float3 radiance=0;
    float weight=0,back=0;
    for(uint r=0;r<rays;r++)
    {
        float4 sample=gsGIPRay[r];
        float cosine=dot(dir,gsGIPDir[r]);
        if(sample.w<0) back+=1;
        else if(cosine>0)
        {
            radiance+=cosine*sample.rgb;
            weight+=cosine;
        }
    }
    uint4 state=g_GIProbeState[probe];
    // A young probe forgets faster: its first updates read bounces from probes still dark, so a
    // white room took a hundred frames to light after the probes were made.
    float keep=min(g_GIProbes.tune.x,0.5f+0.025f*state.y);
    uint2 texel=GIPTile(slot,c)+uint2(lane%8,lane/8);
    g_GIProbeIrradianceRW[texel]=keep*g_GIProbeIrradianceRW[texel]+float4(radiance,weight);
    [loop] for(uint k=0;k<4;k++)
    {
        uint t=lane+64*k;
        float3 depthDir=GIPTexelDirection(t,GIP_DEPTH);
        float depthWeight=0,backWeight=0;
        float2 moments=0;
        for(uint r=0;r<rays;r++)
        {
            float4 sample=gsGIPRay[r];
            // A back face counts as very close, so the probe sees nothing past it.
            float d=sample.w<0 ? 0.05f*min(-sample.w,maxDepth) : min(sample.w,maxDepth);
            float dw=pow(saturate(dot(depthDir,gsGIPDir[r])),g_GIProbes.tune.w);
            moments+=dw*float2(d,d*d);
            depthWeight+=dw;
            backWeight+=sample.w<0 ? dw : 0;
        }
        uint2 at=GIPTile(slot,c,GIP_DEPTH)+uint2(t%GIP_DEPTH,t/GIP_DEPTH);
        g_GIProbeDepthRW[at]=keep*g_GIProbeDepthRW[at]+float4(moments,depthWeight,backWeight);
    }
    if(!lane)
    {
        // Relocation, as DDGI's: mostly back faces, the probe is inside geometry and steps
        // through the nearest one; else a front face too close pushes it away.
        float s=GIPSpacing(c);
        float nearBack=1e30f,nearFront=1e30f;
        float3 backDir=0,frontDir=0;
        for(uint r=0;r<rays;r++)
        {
            float d=gsGIPRay[r].w;
            if(d<0 && -d<nearBack) { nearBack=-d; backDir=gsGIPDir[r]; }
            if(d>=0 && d<nearFront) { nearFront=d; frontDir=gsGIPDir[r]; }
        }
        float3 offset=GIPUnpackOffset(state.w)*GIPStep(c);
        float minFront=0.3f*s;
        if(back>0.25f*rays) offset+=backDir*(nearBack+0.5f*minFront);
        else if(nearFront<minFront) offset-=frontDir*(minFront-nearFront);
        state.w=GIPPackOffset(offset/GIPStep(c));
        float share=back/rays;
        float oldShare=state.z/1000.0f;
        state.z=uint(round(1000*lerp(share,oldShare,state.y==0 ? 0 : 0.9f)));
        state.y=min(state.y+1,255u);
        g_GIProbeState[probe]=state;
    }
}

#endif
