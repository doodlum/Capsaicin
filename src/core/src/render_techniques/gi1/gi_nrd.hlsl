// NRD's REBLUR input is incident radiance without the primary surface material.
#include "../../../../../../third_party/NRD/Shaders/NRD.hlsli"
RWTexture2D<float> g_NrdViewZ;
RWTexture2D<float4> g_NrdNormals, g_NrdDiffuse, g_NrdSpecular;
Texture2D<float4> g_NrdFilteredDiff, g_NrdFilteredSpec;
#ifdef GI1_NRD_PROBABILISTIC
// The lobe each pixel traces, signed by its probability: positive diffuse, negative specular.
RWTexture2D<float> g_NrdLobe;
#endif

#ifdef GI1_NRD_HALF
// ReBLUR at quarter resolution: one sample per 2x2 block of pixels, denoised as spherical harmonics
// and resolved at full resolution with each pixel's own normal. The block's sample is its nearest
// surface pixel where (x+y) is even and its farthest where odd, so each 2x2 of blocks holds both
// sides of a depth edge. NrdPrepare stores each block's pick for the rest of the frame.
#define NRD_BLOCK 2
RWTexture2D<float4> g_NrdDiffuseSh1, g_NrdSpecularSh1;
Texture2D<float4> g_NrdFilteredDiffSh1, g_NrdFilteredSpecSh1;
RWTexture2D<float2> g_NrdMotion;
RWTexture2D<uint> g_NrdPick; // each block's sample pixel, x | y << 16
uint2 NrdGrid() { return (g_BufferDimensions+NRD_BLOCK-1)/NRD_BLOCK; }
#ifdef GI1_NRD_SPLIT
// As AC Shadows: the 2x2 blocks trace diffuse only, and reflections trace and are denoised at half
// resolution: one sample per horizontal pair of pixels, on a fixed checkerboard (the pair's left
// pixel on even rows, its right on odd), denoised by a ReBLUR specular instance of their own on
// that half width grid and upscaled in the unpack. Samples past the diffuse ones are reflections.
RWTexture2D<float> g_NrdSpecViewZ;
RWTexture2D<float4> g_NrdSpecNormals;
RWTexture2D<float2> g_NrdSpecMotion;
uint NrdDiffCount() { return NrdGrid().x*NrdGrid().y; }
uint2 NrdSpecGrid() { return uint2((g_BufferDimensions.x+1)/2,g_BufferDimensions.y); }
uint2 NrdSpecPixel(uint2 c)
{
    return uint2(min(2*c.x+(c.y&1),g_BufferDimensions.x-1),c.y);
}
#endif

// The block's nearest or farthest surface pixel; its first pixel if it shows only sky.
uint2 NrdPickPixel(uint2 cell)
{
    bool nearest=((cell.x+cell.y)&1)==0;
    uint2 source=min(cell*NRD_BLOCK,g_BufferDimensions-1);
    float chosen=nearest ? 1e30f : -1;
    [unroll] for(uint y=0;y<NRD_BLOCK;++y) [unroll] for(uint x=0;x<NRD_BLOCK;++x)
    {
        uint2 p=min(cell*NRD_BLOCK+uint2(x,y),g_BufferDimensions-1);
        if(!any(g_GeometryNormalBuffer[p].xyz)) continue;
        float z=toLinearDepth(g_DepthBuffer[p].x,g_NearFar);
        if(nearest ? z<chosen : z>chosen) { chosen=z; source=p; }
    }
    return source;
}
uint2 NrdPicked(uint2 cell) { uint v=g_NrdPick[cell]; return uint2(v&0xffffu,v>>16); }
#else
uint2 NrdGrid() { return g_BufferDimensions; }
#endif

#ifndef GI1_NRD_SPLIT
uint NrdDiffCount() { return NrdGrid().x*NrdGrid().y; }
#endif

// The number of samples traced each frame.
uint NrdRayCount()
{
    uint rays=NrdDiffCount();
#ifdef GI1_NRD_FULL
    rays*=2;
#endif
#ifdef GI1_NRD_SPLIT
    rays+=NrdSpecGrid().x*NrdSpecGrid().y;
#endif
    return rays;
}

// The sample's place in ReBLUR's grid.
uint2 NrdCell(uint i)
{
#ifdef GI1_NRD_SPLIT
    if(i>=NrdDiffCount())
    {
        uint j=i-NrdDiffCount();
        return uint2(j%NrdSpecGrid().x,j/NrdSpecGrid().x);
    }
#endif
    uint2 grid=NrdGrid();
    return uint2(i%grid.x,(i/grid.x)%grid.y);
}

// The full resolution pixel the sample traces from.
uint2 NrdPixel(uint i)
{
#ifdef GI1_NRD_SPLIT
    if(i>=NrdDiffCount()) return NrdSpecPixel(NrdCell(i));
#endif
#ifdef GI1_NRD_HALF
    return NrdPicked(NrdCell(i));
#else
    return NrdCell(i);
#endif
}

bool NrdSpec(uint i,uint2 unused)
{
    uint2 pixel=NrdCell(i);
#ifdef GI1_NRD_SPLIT
    return i>=NrdDiffCount();
#elif defined(GI1_NRD_FULL)
    return i>=NrdGrid().x*NrdGrid().y;
#elif defined(GI1_NRD_PROBABILISTIC)
    return g_NrdLobe[pixel]<0;
#else
    // REBLUR BLACK alternates diffuse on black and specular on white.
    return ((pixel.x+pixel.y+g_FrameIndex)&1)!=0;
#endif
}

#ifndef DISABLE_SPECULAR_MATERIALS
// Karis' fit of the split-sum environment term: the energy the specular lobe reflects.
float3 NrdEnvironmentTerm(float3 f0,float NoV,float roughness)
{
    float4 r=roughness*float4(-1,-0.0275f,-0.572f,0.022f)+float4(1,0.0425f,1.04f,-0.04f);
    float a=min(r.x*r.x,exp2(-9.28f*NoV))*r.x+r.y;
    float2 ab=float2(-1.04f,1.04f)*a+r.zw;
    return saturate(f0*ab.x+ab.y);
}
#endif

// Write the guides for one pixel and, with probabilistic sampling, pick the lobe it traces.
void NrdPrepare(uint2 cell,uint2 pixel,bool valid,float3 n)
{
    float roughness=g_RoughnessBuffer[pixel].x;
    float material=0;
    float diffuse=1;
    if(valid)
    {
        float4 visibility=g_VisibilityBuffer[pixel];
        Instance instance=g_InstanceBuffer[asuint(visibility.z)];
        UVs uvs=fetchUVs(instance,asuint(visibility.w));
        float2 uv=interpolate(uvs.uv0,uvs.uv1,uvs.uv2,visibility.xy);
        MaterialEvaluated evaluated=MakeMaterialEvaluated(g_MaterialBuffer[instance.material_index],uv);
#ifndef DISABLE_SPECULAR_MATERIALS
        // Material ID 1 marks metals, which REBLUR keeps apart from dielectrics in its diffuse
        // filters, as NVIDIA's sample does.
        material=evaluated.metallicity>0.5f ? 1 : 0;
        MaterialBRDF brdf=MakeMaterialBRDF(evaluated);
        float3 view=normalize(g_Eye-SplitPosition(pixel));
        float3 env=NrdEnvironmentTerm(brdf.F0,saturate(dot(n,view)),roughness);
        float spec=dot(env,float3(0.2126f,0.7152f,0.0722f));
        float diff=dot(brdf.albedo*(1-env),float3(0.2126f,0.7152f,0.0722f));
        diffuse=diff/max(diff+spec,1e-6f);
        // As in the sample: a lobe under 0.5% is never traced, and the others stay between 1/4
        // and 3/4, so every 3x3 block holds both lobes for REBLUR's hit distance reconstruction.
        diffuse=diffuse<0.005f ? 0 : diffuse>0.995f ? 1 : clamp(diffuse,0.25f,0.75f);
#endif
    }
    g_NrdViewZ[cell]=valid ? toLinearDepth(g_DepthBuffer[pixel].x,g_NearFar) : 1e6f;
    g_NrdNormals[cell]=NRD_FrontEnd_PackNormalAndRoughness(n,roughness,material);
#ifdef GI1_NRD_HALF
    g_NrdMotion[cell]=g_VelocityBuffer[pixel].xy;
#endif
#ifdef GI1_NRD_PROBABILISTIC
    // Bayer dithering with a screen-wide Weyl offset each frame, as in the sample, spreads the
    // choices evenly where white noise would leave holes.
    static const uint bayer[16]={0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5};
    float rnd=frac((bayer[(cell.y&3)*4+(cell.x&3)]+0.5f)/16+g_FrameIndex*0.37796447f);
    g_NrdLobe[cell]=rnd<diffuse ? max(diffuse,1e-3f) : -max(1-diffuse,1e-3f);
#endif
}

#ifdef GI1_NRD_SPLIT
// The reflection instance's guides, on its half width grid, from each cell's traced pixel.
void NrdPrepareSpec(uint2 c)
{
    uint2 p=NrdSpecPixel(c);
    bool valid=any(g_GeometryNormalBuffer[p].xyz);
    float3 n=valid ? normalize(2*g_ShadingNormalBuffer[p].xyz-1) : float3(0,0,1);
    g_NrdSpecViewZ[c]=valid ? toLinearDepth(g_DepthBuffer[p].x,g_NearFar) : 1e6f;
    g_NrdSpecNormals[c]=NRD_FrontEnd_PackNormalAndRoughness(n,g_RoughnessBuffer[p].x,0);
    g_NrdSpecMotion[c]=g_VelocityBuffer[p].xy;
}
#endif

float3 NrdDirection(uint i)
{
    uint2 pixel=NrdPixel(i);
    bool spec=NrdSpec(i,pixel);
    float3 n=normalize(2*g_ShadingNormalBuffer[pixel].xyz-1);
    BlueNoiseSampler noise=MakeBlueNoiseSampler(pixel,g_FrameIndex,spec ? 2 : 0);
    float2 xi=noise.rand2();
    if(!spec)
    {
        float3 u,v;
        GetOrthoVectors(n,u,v);
        float sn,cs;
        sincos(2*PI*xi.x,sn,cs);
        float3 dir=sqrt(xi.y)*(u*cs+v*sn)+sqrt(1-xi.y)*n;
        // Normal maps tilt the lobe below the real surface; such rays would hit it from behind.
        // Mirror them back above it, keeping the lobe's shape.
        float3 ng=normalize(2*g_GeometryNormalBuffer[pixel].xyz-1);
        float below=dot(dir,ng);
        return below<0 ? dir-2*below*ng : dir;
    }
    float3 view=normalize(g_Eye-SplitPosition(pixel));
    float rough=g_RoughnessBuffer[pixel].x;
    Quaternion rotation=QuaternionRotationZ(n);
    float3 local=rotation.transform(view);
    float3 l=rough==0 ? local*float3(-1,-1,1) :
        sampleGGX(ClampAlphaRoughness(ConvertPerceptualRoughnessToAlpha(rough)),local,xi);
    return normalize(rotation.inverse().transform(l));
}

RWStructuredBuffer<uint> g_SharcDirs;      // Each ray's direction, octahedral 16:16, from the prepare pass.

uint GIPackDir(float3 d)
{
    float2 p=d.xy/(abs(d.x)+abs(d.y)+abs(d.z));
    if(d.z<0) p=(1-abs(p.yx))*select(p>=0,1.0f,-1.0f);
    uint2 q=uint2(round(saturate(0.5f*p+0.5f)*65535));
    return q.x|(q.y<<16);
}

float3 GIUnpackDir(uint v)
{
    float2 p=float2(v&0xffffu,v>>16)*(2.0f/65535)-1;
    float3 d=float3(p,1-abs(p.x)-abs(p.y));
    float t=saturate(-d.z);
    d.xy+=select(d.xy>=0,-t,t);
    return normalize(d);
}

// The direction the prepare pass sampled for ray i (GISharcBegin).
float3 NrdRayDir(uint i) { return GIUnpackDir(g_SharcDirs[i]); }

// dist is the normalised hit distance, as REBLUR_FrontEnd_GetNormHitDist gives it.
void NrdStoreNorm(uint i,float3 light,float dist)
{
    uint2 pixel=NrdPixel(i);
    uint2 cell=NrdCell(i);
    bool spec=NrdSpec(i,pixel);
#ifdef GI1_NRD_PROBABILISTIC
    // Divide by the chance of tracing this lobe. The other lobe gets no sample, and REBLUR
    // rebuilds its hit distance from the neighbours.
    light/=abs(g_NrdLobe[cell]);
#endif
#ifdef GI1_NRD_SPLIT
    if(spec)
    {
        g_NrdSpecular[cell]=REBLUR_FrontEnd_PackRadianceAndNormHitDist(light,dist,true);
        return;
    }
    float4 diffuse1;
    g_NrdDiffuse[cell]=REBLUR_FrontEnd_PackSh(light,dist,NrdRayDir(i),diffuse1,true);
    g_NrdDiffuseSh1[cell]=diffuse1;
    return;
#endif
#ifdef GI1_NRD_HALF
    float4 packed1;
    float4 packed=REBLUR_FrontEnd_PackSh(light,dist,NrdRayDir(i),packed1,true);
#else
    float4 packed=REBLUR_FrontEnd_PackRadianceAndNormHitDist(light,dist,true);
#endif
#ifdef GI1_NRD_PROBABILISTIC
    g_NrdSpecular[cell]=spec ? packed : 0;
    g_NrdDiffuse[cell]=spec ? 0 : packed;
#ifdef GI1_NRD_HALF
    g_NrdSpecularSh1[cell]=spec ? packed1 : 0;
    g_NrdDiffuseSh1[cell]=spec ? 0 : packed1;
#endif
#else
#ifndef GI1_NRD_FULL
    cell.x>>=1;
#endif
    if(spec) g_NrdSpecular[cell]=packed;
    else g_NrdDiffuse[cell]=packed;
#ifdef GI1_NRD_HALF
    if(spec) g_NrdSpecularSh1[cell]=packed1;
    else g_NrdDiffuseSh1[cell]=packed1;
#endif
#endif
}

void NrdStore(uint i,float3 light,float t)
{
    uint2 pixel=NrdPixel(i);
    bool spec=NrdSpec(i,pixel);
    float z=toLinearDepth(g_DepthBuffer[pixel].x,g_NearFar);
    float rough=spec ? g_RoughnessBuffer[pixel].x : 1;
    NrdStoreNorm(i,light,REBLUR_FrontEnd_GetNormHitDist(t,z,float3(3,0.1f,20),rough));
}

#ifdef GI1_NRD_SPLIT
// Reflections from their half width grid: the 3x3 cells around the pixel, on the same surface.
float3 NrdUnpackSpec(uint2 pixel,float3 position,float3 geometry,float z)
{
    float3 spec=0;
    float total=0;
    int2 base=int2(pixel.x/2,pixel.y);
    int2 last=int2(NrdSpecGrid())-1;
    [unroll] for(int y=-1;y<=1;++y) [unroll] for(int x=-1;x<=1;++x)
    {
        int2 cell=clamp(base+int2(x,y),0,last);
        float w=GIBlockWeight(pixel,position,geometry,z,NrdSpecPixel(cell),2);
        if(w<=0) continue;
        spec+=w*REBLUR_BackEnd_UnpackRadianceAndNormHitDist(g_NrdFilteredSpec[cell]).rgb;
        total+=w;
    }
    return total>1e-4f ? spec/total :
        REBLUR_BackEnd_UnpackRadianceAndNormHitDist(g_NrdFilteredSpec[min(base,last)]).rgb;
}
#endif

[numthreads(8,8,1)]
void GIUnpackNrd(uint2 pixel : SV_DispatchThreadID)
{
    if(any(pixel>=g_BufferDimensions)) return;
    bool valid=any(g_GeometryNormalBuffer[pixel].xyz);
#ifdef GI1_NRD_HALF
    // Blend the SH of the neighbouring half resolution samples on the same surface, then resolve
    // them with this pixel's own normal.
    float z=toLinearDepth(g_DepthBuffer[pixel].x,g_NearFar);
    float3 geometry=normalize(2*g_GeometryNormalBuffer[pixel].xyz-1);
    float3 position=SplitPosition(pixel);
    float4 d0=0,s0=0;
    float3 d1=0,s1=0;
    float3 sourceN=0;
    float total=0;
    int2 base=int2(pixel/NRD_BLOCK);
    int2 last=int2(NrdGrid())-1;
    [unroll] for(int y=-1;y<=1;++y)
    {
        [unroll] for(int x=-1;x<=1;++x)
        {
            int2 cell=clamp(base+int2(x,y),0,last);
            uint2 source=NrdPicked(cell);
            float w=valid ? GIBlockWeight(pixel,position,geometry,z,source,NRD_BLOCK) : 0;
            if(w<=0) continue;
            d0+=w*g_NrdFilteredDiff[cell];
            sourceN+=w*normalize(2*g_ShadingNormalBuffer[source].xyz-1);
            d1+=w*g_NrdFilteredDiffSh1[cell].xyz;
#ifndef GI1_NRD_SPLIT
            s0+=w*g_NrdFilteredSpec[cell];
            s1+=w*g_NrdFilteredSpecSh1[cell].xyz;
#endif
            total+=w;
        }
    }
    if(total<1e-4f)
    {
        int2 cell=min(base,last);
        d0=g_NrdFilteredDiff[cell]; d1=g_NrdFilteredDiffSh1[cell].xyz;
        sourceN=normalize(2*g_ShadingNormalBuffer[NrdPicked(cell)].xyz-1);
#ifndef GI1_NRD_SPLIT
        s0=g_NrdFilteredSpec[cell]; s1=g_NrdFilteredSpecSh1[cell].xyz;
#endif
        total=1;
    }
    float3 n=normalize(2*g_ShadingNormalBuffer[pixel].xyz-1);
    float3 view=normalize(g_Eye-SplitPosition(pixel));
    // The rays were cosine sampled about the source pixels' normals, so the SH's mean already is
    // the cosine weighted average: NRD_SH_ResolveDiffuse, made for projected radiance, applied
    // the cosine a second time and scaled light from the side by as little as a half. Its
    // directional term is kept as detail only, relative to the normals the rays were cast about.
    NRD_SG diffSh=REBLUR_BackEnd_UnpackSh(d0/total,d1/total);
    float3 baseN=normalize(sourceN+1e-6f*n);
    float3 bentN=GIDiffuseNormal(pixel,n);
    float detail=(diffSh.c0/3+dot(diffSh.c1,bentN))/max(diffSh.c0/3+dot(diffSh.c1,baseN),1e-6f);
    float3 diff=_NRD_YCoCgToLinear_Corrected(diffSh.c0*clamp(detail,0,2),diffSh.c0,diffSh.chroma);
#ifdef GI1_NRD_SPLIT
    float3 spec=valid ? NrdUnpackSpec(pixel,position,geometry,z) : 0;
#else
    float3 spec=NRD_SG_ResolveSpecular(REBLUR_BackEnd_UnpackSh(s0/total,s1/total),n,view,g_RoughnessBuffer[pixel].x);
#endif
    diff=max(diff,0);
    spec=max(spec,0);
#else
    float3 diff=REBLUR_BackEnd_UnpackRadianceAndNormHitDist(g_NrdFilteredDiff[pixel]).rgb;
    float3 spec=REBLUR_BackEnd_UnpackRadianceAndNormHitDist(g_NrdFilteredSpec[pixel]).rgb;
#endif
#ifdef GI1_NRD_HALF
    float occlusion=d0.w/total;
#else
    float occlusion=g_NrdFilteredDiff[pixel].w;
#endif
    // Normalised hit distance: 0 where the diffuse rays hit right away, 1 where they reach far.
    g_AmbientOcclusion[pixel]=float4(valid ? saturate(occlusion).xxx : 1,1);
    g_IrradianceBuffer[pixel]=float4(valid ? PI*diff : 0,1);
    g_ReflectionBuffer[pixel]=float4(valid ? spec : 0,1);
}
