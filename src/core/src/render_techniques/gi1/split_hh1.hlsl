// Directional irradiance in a world-space first order hemispherical basis.
// The fourth vector carries rough specular radiance and a valid-site flag.
struct HHField { float4 r, g, b, glossy; };
RWStructuredBuffer<float4> g_HHQuarter;
RWStructuredBuffer<float4> g_HHHalf;

float2 HHOct(float3 v)
{
    float2 oct=v.xy/dot(abs(v),1.0f.xxx);
    return v.z<0 ? (1-abs(oct.yx))*(2*step(0,oct)-1) : oct;
}

uint2 HHSite(uint2 tile,uint stride)
{
    return min(tile*stride+stride/2,g_BufferDimensions-1);
}

[numthreads(8,8,1)]
void SplitHH1(uint2 tile : SV_DispatchThreadID)
{
    uint2 dim=(g_BufferDimensions+3)/4;
    if(any(tile>=dim)) return;
    uint index=4*(tile.x+tile.y*dim.x);
    uint2 p=HHSite(tile,4);
    HHField field=(HHField)0;
    if(SplitVisible(p))
    {
        // At grazing angles adjacent rows can be several cells apart.
        // Use the represented primary site if the requested cell has no rays.
        float3 pos=SplitPosition(p);
        float coverage;
        uint level=SplitLOD(pos,coverage);
        int3 cell=int3(floor(pos/(g_SplitSpacing*(1u<<level))));
        uint leaf=SplitLookup(SplitKey(cell,level),0,false);
        if(leaf==~0u)
        {
            uint2 seed=SplitPixel(p/g_SplitStride);
            if(SplitVisible(seed) && dot(2*g_GeometryNormalBuffer[seed].xyz-1,2*g_GeometryNormalBuffer[p].xyz-1)>0.85f)
                pos=SplitPosition(seed);
        }
        float3 z=normalize(2*g_GeometryNormalBuffer[p].xyz-1);
        float3 x=normalize(cross(abs(z.z)<0.99f ? float3(0,0,1) : float3(0,1,0),z));
        float3 y=cross(z,x);
        float2 oct[5]={HHOct(z),HHOct(x),HHOct(-x),HHOct(y),HHOct(-y)};
        float4 sums[5];
        [unroll] for(uint k=0;k<5;k++) sums[k]=0;
        float4 gloss=0;
#if !defined(DISABLE_SPECULAR_MATERIALS) && !defined(HH_NATIVE_GLOSSY)
        float3 dir=reflect(normalize(pos-g_Eye),normalize(2*g_ShadingNormalBuffer[p].xyz-1));
        float2 uv=float2(atan2(dir.y,dir.x)*4/PI,2+2*dir.z)-0.5f;
        uint bins[4];
        float weights[4];
        [unroll] for(uint j=0;j<4;++j)
        {
            int2 corner=int2(j&1,j>>1);
            int2 xy=int2(floor(uv))+corner;
            bins[j]=SplitSpread(uint(xy.x)&7u)|(SplitSpread(uint(clamp(xy.y,0,3)))<<1);
            float2 v=lerp(1-frac(uv),frac(uv),float2(corner));
            weights[j]=v.x*v.y;
        }
#endif
        float w;
        uint lod=SplitLOD(pos,w);
        [loop] for(uint l=0;l<(w<1?2u:1u);++l)
        {
            float3 grid=pos/(g_SplitSpacing*(1u<<(lod+l)))-0.5f;
            [loop] for(uint i=0;i<8;i++)
            {
                uint key=SplitKey(int3(floor(grid))+int3(SplitCorner(i)),lod+l);
                uint n=SplitLookup(key,0,false);
                if(n==~0u) continue;
                float weight=SplitWeight(i,frac(grid))*(l ? 1-w : w)*g_SplitNodes[n].w;
                [unroll] for(uint k=0;k<5;k++)
                    sums[k]+=weight*g_SplitIrr.SampleLevel(g_LinearSampler,
                        (SplitTile(n)+4+3*oct[k])/float2(4096,2048),0);
#if !defined(DISABLE_SPECULAR_MATERIALS) && !defined(HH_NATIVE_GLOSSY)
                [unroll] for(uint j=0;j<4;++j)
                    gloss+=weight*weights[j]*unpackHalf4(g_HHDisplay[n*32+bins[j]]);
#endif
            }
        }
        [unroll] for(uint k=0;k<5;k++) sums[k].rgb/=max(sums[k].a,1e-6f);
        float3 dc=0.25f*(sums[1]+sums[2]+sums[3]+sums[4]).rgb;
        float3 dx=0.5f*(sums[1]-sums[2]).rgb, dy=0.5f*(sums[3]-sums[4]).rgb;
        float3 dz=sums[0].rgb-dc;
        field.r=float4(dc.r,x*dx.r+y*dy.r+z*dz.r);
        field.g=float4(dc.g,x*dx.g+y*dy.g+z*dz.g);
        field.b=float4(dc.b,x*dx.b+y*dy.b+z*dz.b);
        field.glossy=float4(gloss.w>0 ? gloss.rgb/max(1e-6f,gloss.w) : sums[0].rgb,sums[0].w>0);
    }
    g_HHQuarter[index]=field.r;
    g_HHQuarter[index+1]=field.g;
    g_HHQuarter[index+2]=field.b;
    g_HHQuarter[index+3]=field.glossy;
}

HHField HHResolve(uint2 p,uint stride)
{
    HHField field=(HHField)0;
    if(!SplitVisible(p)) return field;
    uint2 dim=(g_BufferDimensions+stride-1)/stride;
    float2 uv=float2(p)/stride-0.5f;
    float3 pos=SplitPosition(p);
    float3 normal=normalize(2*g_GeometryNormalBuffer[p].xyz-1);
    float radius=max(1e-4f,length(pos-g_Eye)*stride/g_BufferDimensions.y);
    float mass=0;
    [unroll] for(uint j=0;j<4;j++)
    {
        int2 corner=int2(j&1,j>>1);
        uint2 tile=uint2(clamp(int2(floor(uv))+corner,0,int2(dim)-1));
        uint2 q=HHSite(tile,stride);
        float3 delta=(SplitPosition(q)-pos)/radius;
        float3 other=2*g_GeometryNormalBuffer[q].xyz-1;
        float2 v=lerp(1-frac(uv),frac(uv),float2(corner));
        float plane=dot(delta,normal);
        float weight=v.x*v.y*exp2(-min(20.0f,4*plane*plane+0.05f*dot(delta,delta)))*
            max(0.001f,saturate(dot(normal,other)));
        uint index=4*(tile.x+dim.x*tile.y);
        float4 a=stride==4 ? g_HHQuarter[index] : g_HHHalf[index];
        float4 b=stride==4 ? g_HHQuarter[index+1] : g_HHHalf[index+1];
        float4 c=stride==4 ? g_HHQuarter[index+2] : g_HHHalf[index+2];
        float4 g=stride==4 ? g_HHQuarter[index+3] : g_HHHalf[index+3];
        weight=g.w>0 ? weight : 0;
        field.r+=weight*a;
        field.g+=weight*b;
        field.b+=weight*c;
        field.glossy+=weight*g;
        mass+=weight;
    }
    float inv=rcp(max(mass,1e-12f));
    field.r*=inv;
    field.g*=inv;
    field.b*=inv;
    field.glossy*=inv;
    return field;
}

[numthreads(8,8,1)]
void SplitUpscale(uint2 tile : SV_DispatchThreadID)
{
    uint2 dim=(g_BufferDimensions+1)/2;
    if(any(tile>=dim)) return;
    uint index=4*(tile.x+tile.y*dim.x);
    HHField f=HHResolve(HHSite(tile,2),4);
    g_HHHalf[index]=f.r;
    g_HHHalf[index+1]=f.g;
    g_HHHalf[index+2]=f.b;
    g_HHHalf[index+3]=f.glossy;
}

[numthreads(8,8,1)]
void SplitGather(uint2 p : SV_DispatchThreadID)
{
    if(any(p>=g_BufferDimensions)) return;
    HHField f=HHResolve(p,2);
    float4 basis=float4(1,normalize(2*g_ShadingNormalBuffer[p].xyz-1));
    float3 light=max(0,float3(dot(f.r,basis),dot(f.g,basis),dot(f.b,basis)));
    g_IrradianceBuffer[p]=float4(PI*light,1);
#ifdef DISABLE_SPECULAR_MATERIALS
    g_ReflectionBuffer[p]=0;
#elif defined(HH_NATIVE_GLOSSY)
    g_ReflectionBuffer[p]=float4(light,1);
#ifndef DISABLE_SPECULAR_MATERIALS
    if(SplitVisible(p) && g_RoughnessBuffer[p].x<=g_GlossyReflectionsConstants.high_roughness_threshold &&
       GlossyReflections_QueueSample(p))
    {
        uint slot;
        InterlockedAdd(g_GlossyReflections_RtSampleCountBuffer[0],1,slot);
        g_GlossyReflections_RtSampleBuffer[slot]=GlossyReflections_PackSample(p);
    }
#endif
#else
    float roughness=g_RoughnessBuffer[p].x;
    g_ReflectionBuffer[p]=float4(lerp(f.glossy.rgb,light,roughness*roughness),1);
#endif
}
