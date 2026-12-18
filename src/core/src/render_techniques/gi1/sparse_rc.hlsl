// Conventional sparse radiance cascades, Chandra dce8a0b Sponza configuration.
// Each occupied cell traces its own complete set of angular intervals.
RWStructuredBuffer<uint4> g_SparsePositions;
RWStructuredBuffer<uint2> g_SparseFluence;

// Cell-local fixed point keeps sums within uint even for a full-screen probe.
float SparseScale()
{
    return min(4096u,0xffffffffu/(g_BufferDimensions.x*g_BufferDimensions.y));
}

[numthreads(8,8,1)]
void SparseAverage(uint2 p : SV_DispatchThreadID)
{
    if(!SplitVisible(p)) return;
    float3 pos=SplitPosition(p);
    float w;
    uint lod=SplitLOD(pos,w);
    float3 grid=pos/(g_SplitSpacing*(1u<<lod));
    [loop] for(uint l=0;l<(w<1?2u:1u);++l)
    {
        float3 q=grid/float(1u<<l);
        uint n=SplitLookup(SplitKey(int3(floor(q)),lod+l),0,false);
        if(n==~0u) continue;
        uint3 offset=uint3(round(frac(q)*SparseScale()));
        InterlockedAdd(g_SparsePositions[n].x,offset.x);
        InterlockedAdd(g_SparsePositions[n].y,offset.y);
        InterlockedAdd(g_SparsePositions[n].z,offset.z);
        InterlockedAdd(g_SparsePositions[n].w,1);
#ifdef GI1_SW_SURFACE
        // Keep a deterministic surface sample for the SDF's normal bias.
        InterlockedMax(g_SplitNodes[n].y,1u+p.x+p.y*g_BufferDimensions.x);
#endif
    }
}

// Transform each child sum to parent coordinates, retaining the pixel count.
// This avoids sending every visible pixel to the same coarse-cell atomics.
[numthreads(64,1,1)]
void SparseReduce(uint id : SV_DispatchThreadID)
{
    uint c=g_SplitLevel;
    if(id>=min(SplitCapacity(c),g_SplitCounts[c])) return;
    uint child=splitBegin[c]+id;
    uint key=g_SplitNodes[child].x;
    int3 cell=SplitCell(key);
    uint n=SplitLookup(SplitKey(cell>>1,key>>29),c+1,false);
    if(n==~0u) return;
    uint4 sum=g_SparsePositions[child];
    uint3 shift=(uint3(cell)&1u)*(sum.w*uint(SparseScale()));
    // Overflow-safe (sum + shift) / 2.
    uint3 offset=(sum.xyz&shift)+((sum.xyz^shift)>>1);
    InterlockedAdd(g_SparsePositions[n].x,offset.x);
    InterlockedAdd(g_SparsePositions[n].y,offset.y);
    InterlockedAdd(g_SparsePositions[n].z,offset.z);
    InterlockedAdd(g_SparsePositions[n].w,sum.w);
#ifdef GI1_SW_SURFACE
    InterlockedMax(g_SplitNodes[n].y,g_SplitNodes[child].y);
#endif
}

uint SparseCompact(uint x)
{
    x &= 0x555u;
    x=(x|(x>>1))&0x333u;
    x=(x|(x>>2))&0xf0fu;
    return (x|(x>>4))&63u;
}

[numthreads(64,1,1)]
void SparseTrace(uint2 id : SV_DispatchThreadID)
{
    uint c=g_SplitLevel;
    uint i=id.x+(id.y<<16);
    uint dirs=SplitDirs(c);
    uint index=i/dirs;
    if(index>=min(SplitCapacity(c),g_SplitCounts[c])) return;
    uint n=splitBegin[c]+index;
    uint key=g_SplitNodes[n].x;
    uint bin=i%dirs;
    if(bin==0) InterlockedAdd(g_SplitCounts[4],dirs);

    float h=g_SplitSpacing*(1u<<(key>>29));
    float spacing=h*(1u<<c);
    float3 cell=SplitCell(key);
    // Recover the packed cell's nearest periodic image around the camera.
    float3 period=float3(1024,512,1024);
    cell+=period*round((g_Eye/spacing-cell)/period);
    uint4 sum=g_SparsePositions[n];
    float3 local=sum.w ? float3(sum.xyz)/(SparseScale()*sum.w) : 0.5f;
    float2 xy=float2(SparseCompact(bin),SparseCompact(bin>>1));
    float boundary=h*sqrt(32.0f/FOUR_PI)*float(1u<<(2*c));
    RayInfo ray;
    ray.origin=(cell+local)*spacing;
    ray.direction=SplitSphere((xy+0.5f)/(float2(8,4)*(1u<<c)));
    ray.range=float2(c==0 ? h : 0.9f*boundary*0.25f,c==3 ? MAX_HIT_DISTANCE : boundary);
    HitInfo hit;
#ifdef GI1_SW_SURFACE
    uint sampleIndex=max(1u,g_SplitNodes[n].y)-1;
    uint2 pixel=uint2(sampleIndex%g_BufferDimensions.x,sampleIndex/g_BufferDimensions.x);
    brixNormal=normalize(2*g_GeometryNormalBuffer[pixel].xyz-1);
#endif
#ifdef GI1_SOFTWARE
    float t=ray.range.y;
    bool found=SWWalk(ray,false,hit,t,0);
#else
    ClosestRayQuery query=TraceRay<ClosestRayQuery>(ray);
    bool found=query.CommittedStatus()!=COMMITTED_NOTHING;
    if(found) hit=GetHitInfoRtInlineCommitted(query);
#endif
    float3 light=0;
    if(g_UseDirectLighting)
    {
        if(found) light=SplitShade(hit,ray.direction,SplitHash(key^SplitHash(bin+(c<<22))),~0u);
        else if(c==3) light=g_EnvironmentBuffer.SampleLevel(g_TextureSampler,ray.direction,0).rgb;
    }
    // A finite miss transmits the next cascade. Only the last interval sees sky.
    g_SparseFluence[i]=packHalf4(float4(min(light,65504.0f),!found && c<3 ? 1 : 0));
}
