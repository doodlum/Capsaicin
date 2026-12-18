// Opaque baseline. Geometry coverage and hit distance come from the AMD SDF.
// The per-cell table is consulted only for material attributes after a hit.
Texture3D<float> g_BrixAtlas;
StructuredBuffer<uint2> g_BrixSurfaces;
StructuredBuffer<float4> g_BrixGrid; // minimum world coordinate and brick size
float g_BrixBias;
static float3 brixNormal;
static const float kSolveEpsilon = 0.5f / 8.0f;

// Low-overhead DDA in brick units, with a conservative empty cube per cell.
// The map stores either an AMD brick ID or the high bit and a safe skip radius.
StructuredBuffer<uint> g_BrixSkip;
#ifdef BRIX_TREE
StructuredBuffer<uint4> g_BrixNodes;
StructuredBuffer<uint> g_BrixIds;

uint TreeBit(uint3 p)
{
    return (p.x&3) | ((p.y&3)<<2) | ((p.z&3)<<4);
}

// An empty child pair on each axis lets us skip an aligned 2x2x2 block.
uint TreeSpan(uint2 mask, uint bit)
{
    uint word=mask[bit>>5];
    if(word & (1u<<(bit&31))) return 0;
    return (word & (0x00330033u<<(bit&10))) ? 1 : 2;
}
#endif

#ifdef BRIX_BOXES
StructuredBuffer<uint> g_BrixIds;
#endif
#ifdef BRIX_MASKS
StructuredBuffer<uint2> g_BrixMasks;
#ifdef BRIX_OCTANTS
StructuredBuffer<uint2> g_BrixNodes;
#endif

// Conservative direction mask in a tile of 4x4x4 bits. Exclude columns,
// rows and slices behind the ray, without a per-direction lookup texture.
uint2 ForwardMask(uint3 c,float3 side)
{
    uint x=side.x ? (15u<<c.x)&15u : (1u<<(c.x+1))-1u;
    uint y=side.y ? (65535u<<(4*c.y))&65535u : (16u<<(4*c.y))-1u;
    uint xy=(x*0x11111111u)&(y*0x00010001u);
    uint z=side.z ? (15u<<c.z)&15u : (1u<<(c.z+1))-1u;
    uint2 slices=(z.xx>>uint2(0,2))&3;
    return xy.xx & (((slices&1)*65535u)|((slices&2)*0x7fff8000u));
}

#ifndef BRIX_MASK_REFINE
// March only the occupied brick, with one bit per atlas sample. The nearest
// sample changes at half-integer coordinates of the seven-interval lattice.
bool MaskTrace(uint id,float3 localOrigin,float3 d,float3 inv,float3 side,
               float entry,float exitT,out float result)
{
    result=entry;
    float3 origin=localOrigin*7+0.5f;
    float3 vel=d*7;
    float3 invVel=inv/7;
    [loop] for(uint k=0;k<22 && result<exitT;++k)
    {
        uint3 v=uint3(clamp(floor(origin+vel*result),0,7));
        uint tile=(v.x>>2)|((v.y>>2)<<1)|((v.z>>2)<<2);
        uint2 mask=g_BrixMasks[id*8+tile];
        uint3 c=v&3;
        uint bit=c.x+4*c.y+16*c.z;
        uint word=mask[bit>>5];
        if(word&(1u<<(bit&31))) return true;
        uint span=any(mask&ForwardMask(c,side)) ?
            ((word & (0x00330033u<<(bit&10))) ? 1u : 2u) : 4u;
        float3 edge=float3(v & ~(span-1u))+side*span;
        float3 times=(edge-origin)*invVel;
        result=min(times.x,min(times.y,times.z))+0.00001f;
    }
    return false;
}
#endif
#endif

bool BrixFast(RayInfo ray, bool accelerated, out float t, out uint surface)
{
    surface=0;
    float3 o=(ray.origin-g_BrixGrid[0].xyz)/g_BrixGrid[0].w;
    float3 d=ray.direction;
    float3 inv=(step(0,d)*2-1)/max(abs(d),1e-9f);
    float3 side=step(0,d);
    float u=ray.range.x/g_BrixGrid[0].w;
    float end=min(ray.range.y,1e6f)/g_BrixGrid[0].w;
    t=ray.range.y;
#ifdef BRIX_OCTANTS
    uint oct=uint(side.x)+2*uint(side.y)+4*uint(side.z);
    float invL1=rcp(dot(abs(d),1.0f.xxx));
#endif
    [loop] for(uint j=0;j<48 && u<end;j++)
    {
        float3 p=o+d*u;
        int3 cell=int3(floor(p));
        if(any(uint3(cell)>=64)) break;
        uint index=cell.x+64*cell.y+4096*cell.z;
        uint id=0;
        bool empty;
        float3 edge;
#ifdef BRIX_TREE
        if(accelerated)
        {
            uint3 c=uint3(cell);
            uint leafIndex=(c.x>>2)+16*(c.y>>2)+256*(c.z>>2);
            uint4 leaf=g_BrixNodes[leafIndex];
            uint bit=TreeBit(c);
            uint span=(leaf.x|leaf.y) ? TreeSpan(leaf.xy,bit) : leaf.z;
            empty=span!=0;
            span=max(1u,span);
            edge=float3(c & ~(span-1u))+side*span;
            if(!empty)
            {
                uint halfWord=bit>>5;
                uint preceding=(1u<<(bit&31))-1u;
                id=g_BrixIds[leaf[2+halfWord]+countbits(leaf[halfWord]&preceding)];
            }
        }
        else
#elif defined(BRIX_BOXES)
#ifdef BRIX_OCTANTS
        if(accelerated)
        {
            uint2 fields=g_BrixNodes[index];
            empty=(fields.x&255u)!=0;
            id=fields.x>>8;
            edge=float3(cell)+side;
            if(empty)
            {
                uint distanceL1=(fields[oct>>2]>>(8*(oct&3)))&255u;
                if(distanceL1==255u) break;
                // Distance to the nearest possible entry plane along the ray.
                float3 progress=(p-cell)*(side*2-1)+(1-side);
                float advance=(float(distanceL1)-dot(progress,1.0f.xxx))*invL1;
                float3 cellExit=(edge-o)*inv;
                u=max(u+advance,min(cellExit.x,min(cellExit.y,cellExit.z)))+0.0005f;
                continue;
            }
        }
        else
#endif
#ifdef BRIX_MASKS
        if(true) // The diagnostic reference uses skip boxes, not skip cubes.
#else
        if(accelerated)
#endif
        {
            id=g_BrixIds[index];
            empty=(id>>31)!=0;
            uint3 shifts=uint3(0,5,10)+uint3(side)*15;
            float3 extents=float3((id.xxx>>shifts)&31u);
            edge=float3(cell)+side+(side*2-1)*(empty ? extents : 0);
        }
        else
#endif
        {
            id=g_BrixSkip[index];
            empty=(id>>31)!=0;
            float radius=empty ? float(id&63) : 0;
            edge=float3(cell)+side+(side*2-1)*radius;
        }
        float3 times=(edge-o)*inv;
        float limit=min(times.x,min(times.y,times.z));
        if(!empty)
        {
#ifdef BRIX_MASKS
            if(accelerated)
            {
#ifdef BRIX_MASK_REFINE
                uint3 start=uint3(clamp(floor((p-cell)*4),0,3));
                uint3 finish=uint3(clamp(floor((o-cell+d*min(end,limit))*4),0,3));
                uint2 possible=ForwardMask(start,side)&ForwardMask(finish,1-side);
                if(!any(g_BrixMasks[id]&possible))
                {
                    u=limit+0.0005f;
                    continue;
                }
#else
                float hitU;
                if(MaskTrace(id,o-cell,d,inv,side,u,min(limit,end),hitU))
                {
                    surface=index;
                    t=hitU*g_BrixGrid[0].w;
                    return true;
                }
                u=limit+0.0005f;
                continue;
#endif
            }
#endif
            // FidelityFX 1.1.4 packs 64 bricks per atlas axis with 8 samples per brick.
            float3 atlas=float3(id&63,(id>>6)&63,(id>>12)&63)*8+0.5f;
            [loop] for(uint k=0;k<8;k++)
            {
                float3 uvw=(o-cell)+d*u;
                float dist=g_BrixAtlas.SampleLevel(g_LinearSampler,(atlas+saturate(uvw)*7)/512,0);
                if(dist<2*kSolveEpsilon)
                {
                    surface=index;
                    t=u*g_BrixGrid[0].w;
                    return true;
                }
                u+=dist-kSolveEpsilon;
                if(u>limit || u>=end) break;
            }
        }
        u=limit+0.0005f;
    }
    return false;
}

bool SWTraverse(RayInfo ray, bool shadow, out HitInfo hit, out float t
#ifdef BRIX_COMPARE
    , out bool rawHit, out uint rawCell
#endif
)
{
    hit=(HitInfo)0;
    ray.origin+=brixNormal*(g_BrixGrid[0].w*g_BrixBias);
    uint surface;
#ifdef BRIX_COMPARE
    rawHit=BrixFast(ray,true,t,surface);
    rawCell=surface;
    if(!rawHit) return false;
#elif defined(BRIX_TREE) || defined(BRIX_BOXES)
    if (!BrixFast(ray,true,t,surface)) return false;
#else
    if (!BrixFast(ray,false,t,surface)) return false;
#endif
    if (shadow) return true;

    float3 pos=ray.origin+ray.direction*t;
    uint2 ids=g_BrixSurfaces[surface];
    if (ids.x==~0u) return false;
    hit.instanceIndex=ids.x;
    hit.primitiveIndex=ids.y;
    Instance inst=g_InstanceBuffer[ids.x];
    Triangle tri=fetchVertices(inst,ids.y);
    float3x4 world=g_TransformBuffer[inst.transform_index];
    float3 a=transformPoint(tri.v0,world);
    float3 e=transformPoint(tri.v1,world)-a;
    float3 f=transformPoint(tri.v2,world)-a;
    float3 n=cross(e,f);
    float2 uv=saturate(float2(dot(cross(pos-a,f),n),dot(cross(e,pos-a),n))/max(1e-24f,dot(n,n)));
    hit.barycentrics=uv/max(1,uv.x+uv.y);
    hit.frontFace=dot(ray.direction,n)<0;
    return true;
}

#if defined(BRIX_REFINE) || defined(BRIX_TRIANGLES)
StructuredBuffer<uint2> g_BrickRanges;
StructuredBuffer<float4> g_BrickRecords;

bool TraceBrick(uint index, RayInfo ray, float3 inv, float nearT, float farT,
                bool shadow, inout HitInfo hit, inout float closest)
{
    uint2 range=g_BrickRanges[index];
    bool found=false;
    [loop] for(uint i=range.x;i<range.y;)
    {
        float4 a=g_BrickRecords[i];
        float4 b=g_BrickRecords[i+1];
        uint tag=asuint(a.w);
        if(tag>>31)
        {
            float3 p=(a.xyz-ray.origin)*inv, q=(b.xyz-ray.origin)*inv;
            float3 lo=min(p,q), hi=max(p,q);
            float enter=max(nearT,max(lo.x,max(lo.y,lo.z)));
            float leave=min(min(farT,closest),min(hi.x,min(hi.y,hi.z)));
            i=enter<=leave ? i+2 : tag&0x7fffffffu;
            continue;
        }
        float3 e=g_BrickRecords[i+2].xyz;
        i+=3;
        float3 p=cross(ray.direction,e);
        float det=dot(b.xyz,p);
        float3 delta=ray.origin-a.xyz;
        float3 q=cross(delta,b.xyz);
        float3 uvT=float3(dot(delta,p),dot(ray.direction,q),dot(e,q))/det;
        if(abs(det)<1e-12f || any(uvT.xy<0) || uvT.x+uvT.y>1 ||
           uvT.z<nearT || uvT.z>farT || uvT.z>=closest) continue;
        closest=uvT.z;
        if(shadow) return true;
        hit.instanceIndex=tag;
        hit.primitiveIndex=asuint(b.w);
        hit.barycentrics=uvT.xy;
        hit.frontFace=det>0;
        found=true;
    }
    return found;
}

bool BrickTraverse(RayInfo ray, bool shadow, out HitInfo hit, out float t, uint passIndex)
{
#ifdef BRIX_REFINE
    if(passIndex!=3) return SWTraverse(ray,shadow,hit,t);
#endif
    // Preserve the original ray for exact tests, including the first brick.
    hit=(HitInfo)0;
    t=ray.range.y;
    float size=g_BrixGrid[0].w;
    float3 o=(ray.origin-g_BrixGrid[0].xyz)/size;
    float3 d=ray.direction, side=step(0,d);
    float3 inv=(side*2-1)/max(abs(d),1e-12f);
    float u=ray.range.x/size, end=min(ray.range.y,1e6f)/size;
    // A ray crosses at most 3*64 grid planes. Clip triangles to the current
    // segment so a triangle spanning many cells cannot hide an earlier hit.
    [loop] for(uint j=0;j<193 && u<end;j++)
    {
        int3 cell=int3(floor(o+d*u));
        if(any(uint3(cell)>=64)) break;
        uint index=cell.x+64*cell.y+4096*cell.z;
        uint id=g_BrixSkip[index];
        bool empty=(id>>31)!=0;
        float radius=empty ? float(id&63) : 0;
        float3 times=(float3(cell)+side+(side*2-1)*radius-o)*inv;
        float limit=min(times.x,min(times.y,times.z));
        if(!empty)
        {
            bool candidate=true;
#ifdef BRIX_REFINE
            candidate=false;
            float3 atlas=float3(id&63,(id>>6)&63,(id>>12)&63)*8+0.5f;
            float cursor=u;
            [loop] for(uint k=0;k<8 && cursor<=limit && cursor<end;k++)
            {
                float3 uvw=saturate((o-cell)+d*cursor);
                float dist=g_BrixAtlas.SampleLevel(g_LinearSampler,(atlas+uvw*7)/512,0);
                if(dist<2*kSolveEpsilon) { candidate=true; break; }
                cursor+=dist-kSolveEpsilon;
            }
#endif
            if(candidate)
            {
                float nearT=max(ray.range.x,(u-0.00012f)*size);
                if(TraceBrick(index,ray,inv,nearT,(limit+0.00002f)*size,shadow,hit,t)) return true;
            }
        }
        u=limit+0.0001f;
    }
    return false;
}
#endif
