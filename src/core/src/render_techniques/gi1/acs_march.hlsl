// Screen tracing as Ubisoft describes it for Assassin's Creed Shadows (SIGGRAPH 2025 Advances,
// "Raytracing the world of Assassin's Creed Shadows", slides 13-15 and 53-73):
// - Diffuse and specular rays are traced in separate passes.
// - Each ray first marches the depth buffer in screen space with linear steps. Specular rays then
//   refine the crossing with a binary search and a secant step.
// - A step is a hit when the ray is behind the depth buffer by less than a threshold.
// - A ray that leaves the screen, or passes too far behind the depth buffer, backtracks to its last
//   visible position and continues as a world ray from there, from at least 0.05 m.
// - Hits are lit again, with their material from the G-buffer; last frame's lighting is not reused.
// - Diffuse rays reach further from origins further from the camera. Specular rays reach less
//   far as roughness grows.
// - Rough specular rays, and rays far from the mirror direction, are not traced. They take the
//   diffuse SH in their direction instead.
// The talk gives no step counts, lengths or thresholds; the values below are this renderer's.
#ifndef ACS_MARCH_HLSL
#define ACS_MARCH_HLSL

#define ACS_DIFFUSE_STEPS 16
#define ACS_SPECULAR_STEPS 16
#define ACS_REFINE_STEPS 4          // Binary search iterations before the secant step.
#define ACS_MIN_T 0.05f             // Slide 55: minimum start distance against self intersection.
#define ACS_PROBE_RANGE 2.0f        // Slide 122: nearest probes 2 m apart.
#define ACS_CASCADE_DISTANCE 16.0f  // Range doubles each time the distance from the camera does past this.
#define ACS_SKIP_ROUGHNESS 0.6f     // Slide 66: specular rays above this roughness take the diffuse SH.
#define ACS_SKIP_COSINE 0.8f        // Slide 66: and those this far from the mirror direction.

// Slide 54: "Trace cascade probe range * 2", further for origins further from the camera.
float AcsDiffuseLength(float3 origin)
{
    float dist=length(origin-g_Eye);
    return 2*ACS_PROBE_RANGE*max(1,exp2(floor(log2(max(dist,1e-3f)/ACS_CASCADE_DISTANCE))+1));
}

// Slide 66: maxDist * (1 - roughness^2 + 0.1).
float AcsSpecularLength(float3 origin,float roughness)
{
    return AcsDiffuseLength(origin)*(1-roughness*roughness+0.1f);
}

float2 AcsUv(float4 clip) { return float2(0.5f*clip.x/clip.w+0.5f,0.5f-0.5f*clip.y/clip.w); }

// The depth the rays march, at their own rates: reflections trace one ray per horizontal pair of
// pixels, diffuse one per 2x2 block. Each texel holds the nearest linear depth of its pixels, so
// thin geometry stays; the sky is 1e30.
RWTexture2D<float> g_AcsDepthHalf;    // (W+1)/2 x H
RWTexture2D<float> g_AcsDepthQuarter; // (W+1)/2 x (H+1)/2

float AcsLinearDepth(uint2 p)
{
    float d=g_DepthBuffer[min(p,g_BufferDimensions-1)].x;
    return d>0 ? toLinearDepth(d,g_NearFar) : 1e30f;
}

[numthreads(8,8,1)]
void GIAcsDepth(uint2 c : SV_DispatchThreadID)
{
    if(c.x>=(g_BufferDimensions.x+1)/2 || c.y>=g_BufferDimensions.y) return;
    float pair=min(AcsLinearDepth(uint2(2*c.x,c.y)),AcsLinearDepth(uint2(2*c.x+1,c.y)));
    g_AcsDepthHalf[c]=pair;
    if((c.y&1)==0)
        g_AcsDepthQuarter[uint2(c.x,c.y/2)]=min(pair,
            min(AcsLinearDepth(uint2(2*c.x,c.y+1)),AcsLinearDepth(uint2(2*c.x+1,c.y+1))));
}

// One step at screen parameter s: the ray parameter u in [0,1], the full resolution pixel, and the
// gap from the ray to the marched depth, positive in front. False off screen. Branch free, so a
// batch of steps issues its depth reads together.
bool AcsSample(float4 h0,float4 h1,float s,bool spec,out float u,out uint2 pixel,out float gap)
{
    // Screen positions are linear in s; recover the point on the ray, perspective correct.
    u=(s/h1.w)/((1-s)/h0.w+s/h1.w);
    float4 h=lerp(h0,h1,u);
    float2 uv=AcsUv(h);
    bool on=all(uv>0) && all(uv<1);
    pixel=min(uint2(saturate(uv)*g_BufferDimensions),g_BufferDimensions-1);
    uint2 cell=uint2(pixel.x/2,spec ? pixel.y : pixel.y/2);
    float scene=spec ? g_AcsDepthHalf[cell] : g_AcsDepthQuarter[cell];
    gap=scene-toLinearDepth(h.z/h.w,g_NearFar);
    return on;
}

#define ACS_BATCH 4 // linear steps whose depth reads are issued together

// Marches reach metres from origin. Returns true with the hit pixel and its distance, or false
// with the distance the world ray resumes from. steps is a multiple of ACS_BATCH.
bool AcsMarch(float3 origin,float3 dir,float reach,uint steps,bool refine,float jitter,out uint2 hitPixel,out float t)
{
    hitPixel=0;
    t=0;
    float thickness=g_SsrThickness;
    float4 h0=mul(g_ViewProjection,float4(origin,1));
    float4 hd=mul(g_ViewProjection,float4(dir,0));
    // Stay in front of the camera.
    if(hd.w<0) reach=min(reach,0.9f*(h0.w-g_NearFar.x)/-hd.w);
    if(reach<=ACS_MIN_T) return false;
    float4 h1=h0+hd*reach;
    float lastS=0,lastU=0,lastGap=1e-3f;
    [loop] for(uint i=0;i<steps;i+=ACS_BATCH)
    {
        float bs[ACS_BATCH],bu[ACS_BATCH],bgap[ACS_BATCH];
        uint2 bpixel[ACS_BATCH];
        bool bon[ACS_BATCH];
        [unroll] for(uint k=0;k<ACS_BATCH;++k)
        {
            bs[k]=(i+k+jitter)/steps;
            bon[k]=AcsSample(h0,h1,bs[k],refine,bu[k],bpixel[k],bgap[k]);
        }
        [unroll] for(uint k=0;k<ACS_BATCH;++k)
        {
            float s=bs[k],u=bu[k],gap=bgap[k];
            uint2 pixel=bpixel[k];
            // Slide 54: a ray that leaves the screen backtracks to its last visible position.
            if(!bon[k]) { t=lastU*reach; return false; }
            if(u*reach<ACS_MIN_T) { lastS=s; lastU=u; lastGap=max(gap,1e-3f); continue; }
            if(gap<0)
            {
                // Too far behind the depth: also backtrack.
                if(-gap>thickness) { t=lastU*reach; return false; }
                if(refine)
                {
                    // Slide 66: linear step, binary search, secant.
                    float a=lastS,b=s,ga=lastGap,gb=gap;
                    [loop] for(uint r=0;r<ACS_REFINE_STEPS;++r)
                    {
                        float m=0.5f*(a+b),um,gm;
                        uint2 pm;
                        AcsSample(h0,h1,m,true,um,pm,gm);
                        if(gm>=0) { a=m; ga=gm; } else { b=m; gb=gm; }
                    }
                    float m=a+(b-a)*ga/max(ga-gb,1e-6f),um,gm;
                    uint2 pm;
                    if(AcsSample(h0,h1,m,true,um,pm,gm)) { pixel=pm; u=um; }
                }
                hitPixel=pixel;
                t=u*reach;
                return true;
            }
            lastS=s;
            lastU=u;
            lastGap=gap;
        }
    }
    // The end of the ray. Ubisoft reads their probe volume there; SHaRC caches surfaces only, so the
    // ray continues in the world.
    t=reach;
    return false;
}

#endif
