// Screen-space interval tracing for GI-1. Each azimuth stores four elevation
// cones at both ends of the tile's radial depth range. RGB and the distance
// moment are premultiplied by visibility loss. Alpha is residual transmission.
#ifdef RC_FALLBACK
RWStructuredBuffer<uint4> g_RCList;
RWStructuredBuffer<uint> g_RCCount;
float g_RCThreshold, g_RCFraction;
#endif
// Direction count stays fixed when spatial probe density changes.
#ifdef RC_GRID_16
static const uint rcGridScale = 4;
#elif defined(RC_FAST)
static const uint rcGridScale = 2;
#else
static const uint rcGridScale = 1;
#endif
uint g_RCLevel, g_RCHasParent, g_RCReset;
float g_RCThickness;
RWTexture2D<float4> g_RCWriteLight;
RWTexture2D<float4> g_RCWriteDepth;
RWTexture2D<float2> g_RCWriteBounds;
Texture2D<float2> g_RCDepth, g_RCSource, g_RCBounds, g_RCParentBounds;
Texture2D<float4> g_RCLight;
Texture3D<float4> g_RCParent;
Texture3D<float> g_RCParentDistance;
RWTexture3D<float4> g_RCWriteAtlas;
RWTexture3D<float> g_RCWriteDistance;

float3 RCView(float2 uv)
{
    return normalize(transformPointProjection(uv, 0.5f, g_ViewProjectionInverse) - g_Eye);
}

[numthreads(8,8,1)]
void RCPrepare(uint2 p : SV_DispatchThreadID)
{
    if (any(p >= g_BufferDimensions)) return;
    float2 uv = (p + 0.5f) / g_BufferDimensions;
    float z = g_DepthBuffer[p].x;
    bool valid = any(g_GeometryNormalBuffer[p].xyz);
    float r = valid ? distance(g_Eye, transformPointProjection(uv,z,g_ViewProjectionInverse)) : 0;
    g_RCWriteDepth[p] = float4(r,r*r,0,0);
    float2 prev = uv - g_VelocityBuffer[p].xy;
    float3 light = 0;
    if (valid && !g_RCReset && all(prev > 0) && all(prev < 1))
    {
        uint2 q = uint2(prev * g_BufferDimensions);
        float expected = toLinearDepth(transformPointProjection(uv,z,g_Reprojection).z,g_NearFar);
        float actual = toLinearDepth(g_PreviousDepthBuffer[q].x,g_NearFar);
        if (abs(actual - expected) < 0.02f * expected &&
            dot(2*g_PreviousNormalBuffer[q].xyz-1,2*g_GeometryNormalBuffer[p].xyz-1) > 0.8f)
            light = clamp(g_PrevCombinedIlluminationBuffer[q].rgb,0,60000);
    }
    g_RCWriteLight[p] = float4(light,valid ? 1 : 0);
}

[numthreads(8,8,1)]
void RCReduce(uint2 p : SV_DispatchThreadID)
{
    uint stepSize = g_RCLevel ? 2 : 4*rcGridScale;
    uint2 dims;
    g_RCSource.GetDimensions(dims.x,dims.y);
    if (any(p*stepSize >= dims)) return;
    float2 bounds = float2(1e30f,0);
    for (uint y=0; y<stepSize; ++y)
    for (uint x=0; x<stepSize; ++x)
    {
        float2 d = g_RCSource.Load(int3(p*stepSize+uint2(x,y),0));
        if (d.x <= 0) continue;
        bounds = float2(min(bounds.x,d.x),max(bounds.y,g_RCLevel ? d.y : d.x));
    }
    g_RCWriteBounds[p] = bounds.y > 0 ? bounds : 0;
}

// Depth-aware trilinear lookup. Keep the sampler strictly within one cone's two slices.
float3 RCCoord(float2 pixel, float r, uint stride)
{
    stride *= rcGridScale;
    uint2 dims = (g_BufferDimensions + stride - 1) / stride;
    float2 uv = clamp(pixel/stride,0.5f,float2(dims)-0.5f) / dims;
    float2 b = g_RCParentBounds.SampleLevel(g_LinearSampler,uv,0);
    return float3(uv,saturate((r-b.x)/max(b.y-b.x,1e-5f)));
}

float4 RCRead(float3 coord, uint slice, uint stride, out float moment)
{
    coord.z = (slice*2 + coord.z + 0.5f)/(stride*8);
    moment = g_RCParentDistance.SampleLevel(g_LinearSampler,coord,0);
    return g_RCParent.SampleLevel(g_LinearSampler,coord,0);
}

// Integral of a uniform thickness interval convolved with a box of equal
// variance to the footprint. Evaluate its CDF at the 16 sub-cone boundaries.
float4 RCCdf(float4 x, float mid, float width, float spread)
{
    float4 a = min(abs(x-mid),width+spread);
    float4 b = max(0,a-abs(width-spread));
    return sign(x-mid)*min(1,width/max(spread,1e-7f)) *
        (a - b*b/max(4*min(width,spread),1e-7f));
}

float RCPolar(float3 delta, float3 view)
{
    return 0.5f-0.5f*dot(delta,view)*rsqrt(max(dot(delta,delta),1e-12f));
}

[numthreads(8,8,1)]
void RCTrace(uint3 id : SV_DispatchThreadID)
{
    uint stride = 4u << g_RCLevel;
    uint spacing = stride*rcGridScale;
    // Preserve 8x8 march coverage when decimating the probe grid to 16x16.
    uint marchScale = min(rcGridScale,2u);
    if (any(id.xy*spacing >= g_BufferDimensions)) return;
    uint layer = id.z & 1;
    float r = g_RCBounds[id.xy][layer];
    float2 pixel = id.xy*spacing + spacing*0.5f;
    float3 view = RCView(pixel/g_BufferDimensions);
    float3 origin = view*r;
    float3 parentCoord = 0;
    if (g_RCHasParent) parentCoord = RCCoord(pixel,r,stride*2);
    float scale = 1u << g_RCLevel;
    float start = 4 + 2.4f*(scale*scale-1);
    float end = 4 + 2.4f*(4*scale*scale-1);
    float4 result[4];
    float4 moments = 0;
    [unroll] for (uint c=0;c<4;++c) result[c]=0;
#ifdef RC_SHARE
    // One central march covers a pair of adjacent far-field directions.
    const uint childCount=1;
#else
    const uint childCount=2;
#endif
    for (uint child=0;child<childCount;++child)
    {
        uint az = (id.z & ~1u)+child;
        float angle = (az+1.0f/childCount)*3.14159265f/stride;
        float2 dir = float2(cos(angle),sin(angle));
        float4 trans[4];
        [unroll] for (uint c=0;c<4;++c) trans[c]=1;
        [loop] for (float s=start; s<=end && r>0; s+=stride*marchScale)
        {
            float2 uv = (pixel + dir*s)/g_BufferDimensions;
            if (any(uv<=0) || any(uv>=1)) break;
            uint mip = min(g_RCLevel + (marchScale-1),5u);
            float4 light = g_RCLight.SampleLevel(g_LinearSampler,uv,mip);
            if (light.a<1e-4f) continue;
            float2 d = g_RCDepth.SampleLevel(g_LinearSampler,uv,mip)/light.a;
            float sigma = sqrt(max(0,d.y-d.x*d.x));
            float3 ray = RCView(uv);
            float3 delta = ray*d.x-origin;
            float v = RCPolar(delta,view);
            float low = RCPolar(delta+ray*g_RCThickness,view);
            float spread = 1.73205f*abs(v-RCPolar(delta+ray*sigma,view));
            [unroll] for (uint c=0;c<4;++c)
            {
                float4 x = c*0.25f + float4(0,1,2,3)/16;
                float mid = (low+v)*0.5f, width = max(0,(v-low)*0.5f);
                float4 coverage = saturate(16*light.a*(RCCdf(x+0.0625f,mid,width,spread)-RCCdf(x,mid,width,spread)));
                float4 next = trans[c]*pow(1-coverage,scale);
                float weight = dot(trans[c]-next,(0.25f/childCount).xxxx);
                result[c].rgb += light.rgb*(weight/light.a);
                moments[c] += weight*length(delta);
                trans[c]=next;
            }
        }
        [unroll] for (uint c=0;c<4;++c)
        {
            float t = dot(trans[c],(0.25f/childCount).xxxx);
            float m=0;
            float4 farLight=float4(0,0,0,1);
            if (g_RCHasParent && r>0) farLight=RCRead(parentCoord,az*4+c,stride*2,m);
#ifdef RC_SHARE
            if (g_RCHasParent && r>0)
            {
                float otherMoment;
                float4 other=RCRead(parentCoord,(az+1)*4+c,stride*2,otherMoment);
                farLight=0.5f*(farLight+other);
                m=0.5f*(m+otherMoment);
            }
#endif
            result[c]+=t*farLight;
            moments[c]+=t*m;
        }
    }
    [unroll] for (uint c=0;c<4;++c)
    {
        uint3 addr=uint3(id.xy,(id.z/2)*8+c*2+layer);
        g_RCWriteAtlas[addr]=result[c];
        g_RCWriteDistance[addr]=min(65000,moments[c]);
    }
}

[numthreads(64,1,1)]
void RCResolve(uint did : SV_DispatchThreadID)
{
    uint tile = g_ScreenProbesConstants.probe_spawn_tile_size;
    uint2 dims = (g_BufferDimensions+tile-1)/tile;
    uint last = dims.x*dims.y-1;
    uint count = g_ScreenProbes_ProbeSpawnScanBuffer[last]+g_ScreenProbes_ProbeSpawnIndexBuffer[last];
    uint index = ScreenProbes_GetCellAndProbeIndex(did).y;
    if (index>=count) return;
    uint2 seed = ScreenProbes_UnpackSeed(g_ScreenProbes_ProbeSpawnBuffer[index]);
    if (!any(g_GeometryNormalBuffer[seed].xyz)) return;
    float3 dir = ScreenProbes_UnpackSample(g_ScreenProbes_ProbeSpawnSampleBuffer[did]);
    float2 uv=(seed+0.5f)/g_BufferDimensions;
    float3 pos=transformPointProjection(uv,g_DepthBuffer[seed].x,g_ViewProjectionInverse)-g_Eye;
    float3 coord=RCCoord(seed+0.5f,length(pos),4);
    float4 clip=mul(g_ViewProjection,float4(dir,0));
    float2 slope=(clip.xy-(uv*2-1)*float2(1,-1)*clip.w)*float2(g_BufferDimensions)*float2(1,-1);
    float az=atan2(slope.y,slope.x)*(2/3.14159265f)+3.5f;
    float polar=clamp(RCPolar(dir,normalize(pos))*4-0.5f,0,3);
    float4 result=0;
    float moment=0;
    [unroll] for (uint i=0;i<4;++i)
    {
        uint slice=((uint(az)+i/2)%4)*4+min(3u,uint(polar)+i%2);
        float weight=(i>=2 ? frac(az) : 1-frac(az))*(i%2 ? frac(polar) : 1-frac(polar));
        float m;
        result+=weight*RCRead(coord,slice,4,m);
        moment+=weight*m;
    }
    {
        // Only a visible background pixel confirms sky in screen space.
        bool onScreen = clip.w>0 && all(abs(clip.xy)<clip.w);
#ifdef RC_FALLBACK
        // Rotate the subset each frame, without favouring early screen tiles.
        uint rank=(did*37u+index*13u+g_FrameIndex*23u)&63u;
        if (!onScreen && result.a>0 && result.a>=g_RCThreshold && rank<g_RCFraction*64)
        {
            uint slot=0;
            uint active=WaveActiveCountBits(true);
            if (WaveIsFirstLane()) InterlockedAdd(g_RCCount[0],active,slot);
            slot=WaveReadLaneFirst(slot)+WavePrefixCountBits(true);
            g_RCList[slot]=uint4(did,ScreenProbes_PackRadiance(result),asuint(moment));
            return;
        }
#endif
        if (onScreen && g_UseDirectLighting && result.a>0)
        {
            float2 skyUV = 0.5f+float2(0.5f,-0.5f)*clip.xy/clip.w;
            uint2 pixel = min(uint2(skyUV*g_BufferDimensions),g_BufferDimensions-1);
            if (!any(g_GeometryNormalBuffer[pixel].xyz))
                result.rgb+=result.a*g_EnvironmentBuffer.SampleLevel(g_TextureSampler,dir,0).rgb;
        }
    }
    float dist=result.a<0.999f ? moment/(1-result.a) : MAX_HIT_DISTANCE;
    g_ScreenProbes_ProbeSpawnRadianceBuffer[did]=ScreenProbes_PackRadiance(float4(result.rgb,dist));
}
