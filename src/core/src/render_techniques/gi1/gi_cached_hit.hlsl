uint SplitHash(uint k)
{
    k^=k>>16; k*=0x7feb352du; k^=k>>15; k*=0x846ca68bu;
    return k^(k>>16);
}

float3 SplitPosition(uint2 p)
{
    return transformPointProjection((p+0.5f)/g_BufferDimensions,g_DepthBuffer[p].x,g_ViewProjectionInverse);
}

#ifdef GI1_SUN
// The sun, split out of the environment map as AC Shadows' renderer has it as a light of its
// own: [0] direction and the cosine of its cone, [1] its irradiance at normal incidence (w > 0
// when found), [2] the sky radiance around it. Inside the cone the environment counts as that
// surrounding sky, so the two together still hold the map's energy exactly once. Sampled by
// direction a small bright sun turns up once in ~10^5 samples, a few huge values that a
// cache or a probe update rarely sees: Sponza's second bounce came out at a third.
RWStructuredBuffer<float4> g_GISun;

float3 GICubeDirection(uint face,float2 uv)
{
    float2 c=2*uv-1;
    switch(face)
    {
    case 0: return normalize(float3(1,-c.y,-c.x));
    case 1: return normalize(float3(-1,-c.y,c.x));
    case 2: return normalize(float3(c.x,1,c.y));
    case 3: return normalize(float3(c.x,-1,-c.y));
    case 4: return normalize(float3(c.x,-c.y,1));
    default: return normalize(float3(-c.x,-c.y,-1));
    }
}

groupshared float4 gs_SunMax[256];
groupshared float4 gs_SunIn[256];
groupshared float4 gs_SunRing[256];

// One group scans a 64 texel mip of the cube map: the brightest texel gives the direction, the
// texels inside the cone its energy above the sky in the ring around it.
[numthreads(256,1,1)]
void GISunExtract(uint lane : SV_GroupIndex)
{
    uint width,height,mips;
    g_EnvironmentBuffer.GetDimensions(0,width,height,mips);
    uint mip=width>64 ? firstbithigh(width/64) : 0;
    uint size=max(width>>mip,1u);
    uint count=6*size*size;
    float4 best=float4(0,0,0,-1);
    for(uint i=lane;i<count;i+=256)
    {
        uint face=i/(size*size),texel=i%(size*size);
        float3 dir=GICubeDirection(face,(float2(texel%size,texel/size)+0.5f)/size);
        float lum=luminance(g_EnvironmentBuffer.SampleLevel(g_NearestSampler,dir,mip).rgb);
        if(lum>best.w) best=float4(dir,lum);
    }
    gs_SunMax[lane]=best;
    GroupMemoryBarrierWithGroupSync();
    for(uint stride=128;stride>0;stride>>=1)
    {
        if(lane<stride && gs_SunMax[lane+stride].w>gs_SunMax[lane].w) gs_SunMax[lane]=gs_SunMax[lane+stride];
        GroupMemoryBarrierWithGroupSync();
    }
    float3 sunDir=gs_SunMax[0].xyz;
    // Cone of 2.5 texels, ring out to 5.
    float texelAngle=0.5f*PI/size;
    float cosCone=cos(2.5f*texelAngle),cosRing=cos(5*texelAngle);
    float4 inside=0,ring=0;
    for(uint j=lane;j<count;j+=256)
    {
        uint face=j/(size*size),texel=j%(size*size);
        float2 uv=(float2(texel%size,texel/size)+0.5f)/size;
        float3 dir=GICubeDirection(face,uv);
        float c=dot(dir,sunDir);
        if(c<cosRing) continue;
        float2 st=2*uv-1;
        float omega=(4.0f/(size*size))*pow(1+dot(st,st),-1.5f);
        float3 radiance=g_EnvironmentBuffer.SampleLevel(g_NearestSampler,dir,mip).rgb;
        if(c>=cosCone) inside+=float4(radiance*omega,omega);
        else ring+=float4(radiance,1);
    }
    gs_SunIn[lane]=inside;
    gs_SunRing[lane]=ring;
    GroupMemoryBarrierWithGroupSync();
    for(uint stride2=128;stride2>0;stride2>>=1)
    {
        if(lane<stride2)
        {
            gs_SunIn[lane]+=gs_SunIn[lane+stride2];
            gs_SunRing[lane]+=gs_SunRing[lane+stride2];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if(lane!=0) return;
    float3 sky=gs_SunRing[0].rgb/max(gs_SunRing[0].w,1);
    float3 energy=max(gs_SunIn[0].rgb-sky*gs_SunIn[0].w,0);
    // A sun stands far above its sky; an overcast map has none, and nothing is split out.
    bool found=gs_SunMax[0].w>4*max(luminance(sky),1e-4f);
    g_GISun[0]=float4(sunDir,found ? cosCone : 2);
    g_GISun[1]=float4(found ? energy : 0,found ? 1 : 0);
    g_GISun[2]=float4(sky,gs_SunMax[0].w);
}

// The environment's radiance in a direction, with the sun's cone holding only the sky around it.
float3 GISkyWithoutSun(float3 dir,float3 radiance)
{
    return dot(dir,g_GISun[0].xyz)>=g_GISun[0].w ? g_GISun[2].rgb : radiance;
}

// The sun's light on a surface: its irradiance, the cosine and one shadow ray.
float3 GISunDirect(float3 pos,float3 normal,MaterialBRDF brdf)
{
    float4 sun=g_GISun[1];
    if(sun.w<=0) return 0;
    float3 dir=g_GISun[0].xyz;
    float cosine=dot(normal,dir);
    if(cosine<=0) return 0;
    RayInfo shadow;
    shadow.origin=offsetPosition(pos,normal);
    shadow.direction=dir;
    shadow.range=float2(0,FLT_MAX);
    ShadowRayQuery query=TraceRay<ShadowRayQuery>(shadow);
    if(query.CommittedStatus()!=COMMITTED_NOTHING) return 0;
    return sun.rgb*cosine*evaluateLambert(brdf.albedo);
}
#endif

// Shared one-sample diffuse lighting for cached and uncached hits.
// probeLit: cached light already holds the sky and emissive surfaces at this point, so only
// point, spot and directional lights may be added.
float3 GIHitDirectSampled(float3 pos,float3 normal,float3 incoming,MaterialBRDF brdf,uint rng,bool probeLit)
{
    Random random=MakeRandom(rng,g_FrameIndex);
    Reservoir sampleLight=sampleLightsListCone<1>(random,pos,normal,-incoming,FOUR_PI/12000,brdf);
    if(!sampleLight.isValid()) return 0;
    Light light=getLight(sampleLight.lightSample.index);
    LightType kind=light.get_light_type();
    if(probeLit && (kind==kLight_Environment || kind==kLight_Area)) return 0;
    float3 dir,lightPos;
    float3 power=evaluateLightConeSampledAM(light,pos,normal,sampleLight.lightSample.sampleParams,
        FOUR_PI/12000,dir,lightPos);
#ifdef GI1_SUN
    if(kind==kLight_Environment) power=GISkyWithoutSun(dir,power);
#endif
    RayInfo shadow=MakeRayInfoShadow(pos,normal,lightPos,dir,light);
#ifdef GI1_SW_SURFACE
    brixNormal=normal;
#endif
#ifdef GI1_SOFTWARE
    HitInfo blocker;
    float t;
    if(SWWalk(shadow,true,blocker,t,2)) return 0;
#else
    ShadowRayQuery query=TraceRay<ShadowRayQuery>(shadow);
    if(query.CommittedStatus()!=COMMITTED_NOTHING) return 0;
#endif
    return power*sampleLight.W*evaluateLambert(brdf.albedo)*saturate(dot(normal,dir));
}

float3 GIHitDirect(float3 pos,float3 normal,float3 incoming,MaterialBRDF brdf,uint rng,bool probeLit=false)
{
    float3 light=GIHitDirectSampled(pos,normal,incoming,brdf,rng,probeLit);
#ifdef GI1_SUN
    light+=GISunDirect(pos,normal,brdf);
#endif
    return light;
}
