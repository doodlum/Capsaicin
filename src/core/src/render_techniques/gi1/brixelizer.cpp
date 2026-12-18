#ifdef GI1_BRIXELIZER_SDK
#include "gi1.h"
#include "capsaicin_internal.h"
#pragma warning(push,0)
#include <FidelityFX/host/ffx_brixelizer.h>
#include <FidelityFX/host/backends/dx12/ffx_dx12.h>
#pragma warning(pop)
#include <numeric>
#include <algorithm>
#include <cfloat>

namespace Capsaicin
{
namespace
{
constexpr uint32_t levels = 1;
constexpr uint32_t cells = 64 * 64 * 64;

// Ordered records for a stackless walk. A triangle occupies three float4s.
// A branch occupies two and stores the absolute end offset in the high-bit tag.
struct BrickTriangles
{
    struct Tri { float3 a; uint32_t instance; float3 b; uint32_t primitive; float3 c; };
    std::vector<Tri> tris;
    std::vector<std::vector<uint32_t>> bins{cells};
    std::vector<float4> records;
    std::vector<uint2> ranges;

    void add(float3 a,float3 b,float3 c,uint2 id,float3 origin,float size)
    {
        uint32_t index=static_cast<uint32_t>(tris.size());
        tris.push_back({a,id.x,b,id.y,c});
        a=(a-origin)/size; b=(b-origin)/size; c=(c-origin)/size;
        // Conservative triangle-box SAT. Include both sides of shared faces.
        int3 lo=glm::max(int3(0),int3(glm::floor(glm::min(a,glm::min(b,c))-0.0002F)));
        int3 hi=glm::min(int3(63),int3(glm::floor(glm::max(a,glm::max(b,c))+0.0002F)));
        struct Plane { float3 axis; float low,high; };
        Plane planes[10];
        int count=0;
        auto axis=[&](float3 n) {
            auto d=glm::abs(n);
            float r=0.5002F*(d.x+d.y+d.z);
            float x=glm::dot(a,n),y=glm::dot(b,n),z=glm::dot(c,n);
            planes[count++]={n,glm::min(x,glm::min(y,z))-r,glm::max(x,glm::max(y,z))+r};
        };
        axis(glm::cross(b-a,c-a));
        for(auto e:{b-a,c-b,a-c})
        {
            axis({0,e.z,-e.y});
            axis({-e.z,0,e.x});
            axis({e.y,-e.x,0});
        }
        for(int z=lo.z;z<=hi.z;++z)
        for(int y=lo.y;y<=hi.y;++y)
        for(int x=lo.x;x<=hi.x;++x)
        {
            float3 p=float3(x,y,z)+0.5F;
            bool overlap=true;
            for(auto const &plane:planes)
            {
                float d=glm::dot(p,plane.axis);
                if(d<plane.low || d>plane.high) { overlap=false; break; }
            }
            if(overlap) bins[x+64*y+4096*z].push_back(index);
        }
    }

    using Iter=std::vector<uint32_t>::iterator;
    void emit(Iter first,Iter last)
    {
        if(last-first<=4)
        {
            for(;first!=last;++first)
            {
                auto const &t=tris[*first];
                records.emplace_back(t.a,glm::uintBitsToFloat(t.instance));
                records.emplace_back(t.b-t.a,glm::uintBitsToFloat(t.primitive));
                records.emplace_back(t.c-t.a,0.F);
            }
            return;
        }
        float3 lo(FLT_MAX),hi(-FLT_MAX);
        for(auto it=first;it!=last;++it)
        {
            auto const &t=tris[*it];
            lo=glm::min(lo,glm::min(t.a,glm::min(t.b,t.c)));
            hi=glm::max(hi,glm::max(t.a,glm::max(t.b,t.c)));
        }
        auto extent=hi-lo;
        int k=extent.y>extent.x?1:0;
        if(extent.z>extent[k]) k=2;
        auto mid=first+(last-first)/2;
        auto key=[&](uint32_t i) { auto const &t=tris[i]; return t.a[k]+t.b[k]+t.c[k]; };
        std::nth_element(first,mid,last,[&](uint32_t a,uint32_t b){return key(a)<key(b);});
        auto at=records.size();
        records.emplace_back(lo-1e-6F,0.F);
        records.emplace_back(hi+1e-6F,0.F);
        emit(first,mid);
        emit(mid,last);
        records[at].w=glm::uintBitsToFloat(0x80000000U|static_cast<uint32_t>(records.size()));
    }

    void pack()
    {
        std::vector<size_t> counts;
        size_t refs=0;
        for(auto &bin:bins)
        {
            auto start=static_cast<uint32_t>(records.size());
            if(!bin.empty())
            {
                counts.push_back(bin.size());
                refs+=bin.size();
                emit(bin.begin(),bin.end());
            }
            ranges.emplace_back(start,static_cast<uint32_t>(records.size()));
        }
        if(counts.empty()) return;
        std::sort(counts.begin(),counts.end());
        GFX_PRINTLN("Brick triangles: %zu cells, %zu refs, median %zu, p95 %zu, max %zu, %zu bytes",
            counts.size(),refs,counts[counts.size()/2],counts[counts.size()*95/100],counts.back(),records.size()*sizeof(float4));
    }
};

bool checkBrix(FfxErrorCode code, char const *operation)
{
    if (code == FFX_OK) return true;
    GFX_PRINTLN("Brixelizer %s failed: %x",operation,static_cast<unsigned>(code));
    return false;
}

FfxResource external(ID3D12Resource *resource, wchar_t const *name, bool writable)
{
    auto desc = ffxGetResourceDescriptionDX12(resource);
    if (desc.type == FFX_RESOURCE_TYPE_BUFFER) desc.stride = 4;
    return ffxGetResourceDX12(resource,desc,name,
        writable ? FFX_RESOURCE_STATE_UNORDERED_ACCESS : FFX_RESOURCE_STATE_COMPUTE_READ);
}

float edgeDistance2(float3 p, float3 edge)
{
    auto d = p - edge * glm::clamp(glm::dot(p,edge) / glm::max(glm::dot(edge,edge),1e-20F),0.F,1.F);
    return glm::dot(d,d);
}

// One representative surface per world-space brick for GI-1 material decoding.
// No alpha, triangle ray queries or changes to Brixelizer occupancy.
void assignMaterial(std::vector<uint2> &ids, std::vector<float> &costs, uint32_t offset,
    float3 a, float3 b, float3 c, uint2 id)
{
    int3 lo = int3(glm::max(glm::floor(glm::min(a,glm::min(b,c))-0.25F),float3(0)));
    int3 hi = int3(glm::min(glm::floor(glm::max(a,glm::max(b,c))+0.25F),float3(63)));
    auto ab=b-a, bc=c-b, ca=a-c;
    auto n=glm::cross(ab,c-a);
    float n2=glm::dot(n,n);
    if (n2<1e-20F) return;
    n*=glm::inversesqrt(n2);
    auto x0=glm::cross(n,ab),x1=glm::cross(n,bc),x2=glm::cross(n,ca);
    for(int z=lo.z;z<=hi.z;++z)
    for(int y=lo.y;y<=hi.y;++y)
    for(int x=lo.x;x<=hi.x;++x)
    {
        uint32_t idx=offset+static_cast<uint32_t>(x+64*y+4096*z);
        float3 q=float3(x,y,z)+0.5F;
        float d=glm::dot(q-a,n);
        d*=d;
        if(d>=costs[idx]) continue;
        if(glm::dot(q-a,x0)<0 || glm::dot(q-b,x1)<0 || glm::dot(q-c,x2)<0)
            d=glm::min(edgeDistance2(q-a,ab),glm::min(edgeDistance2(q-b,bc),edgeDistance2(q-c,ca)));
        if(d<costs[idx]) { costs[idx]=d; ids[idx]=id; }
    }
}
}

// The SDK context has explicit alignment requirements.
#pragma warning(push)
#pragma warning(disable:4324)
struct GI1::BrixState
{
    GfxTexture atlas;
    GfxBuffer surfaces, skip;
    GfxBuffer gridInfo, ranges, records, nodes, ids, masks;
};

// Temporary geometry and SDK resources are released after baking.
struct BrixBake
{
    FfxBrixelizerContext context{};
    FfxBrixelizerBakedUpdateDescription baked{};
    std::vector<uint8_t> backend;
    GfxTexture atlas;
    GfxBuffer trees[levels], maps[levels], bounds, scratch, positions, indices, surfaces, skip;
    BrickTriangles triangles;
    GfxBuffer ranges, records, nodes, brickIds, masks;
    float4 gridInfo{};
    float3 center{};
    bool initialized = false;

    bool create(CapsaicinInternal const &cap,uint32_t mode)
    {
        auto gfx=cap.getGfx();
        auto const [lo,hi]=cap.getSceneBounds();
        auto span=hi-lo;
        float const base=glm::max(0.08F,glm::max(span.x,glm::max(span.y,span.z))/60.F);
        center=(lo+hi)*0.5F;
        FfxBrixelizerContextDescription setup{};
        setup.numCascades=levels;
        for (uint32_t i=0;i<levels;++i)
        {
            setup.cascadeDescs[i].flags=FFX_BRIXELIZER_CASCADE_STATIC;
            setup.cascadeDescs[i].voxelSize=base*static_cast<float>(1U<<i);
        }
        float3 const minimum=(glm::floor(center/base)-32.F)*base;
        gridInfo=float4(minimum,base);
        if(mode!=2 && !createSdk(gfx,setup)) return false;
        auto read=[gfx](GfxBuffer src) {
            auto dst=gfxCreateBuffer(gfx,src.getSize(),nullptr,kGfxCpuAccess_Read);
            gfxCommandCopyBuffer(gfx,dst,src);
            return dst;
        };
        auto vb=read(cap.getVertexBuffer()),ib=read(cap.getIndexBuffer()),tb=read(cap.getTransformBuffer());
        gfxFinish(gfx);
        auto const *v=gfxBufferGetData<Vertex>(gfx,vb);
        auto const *ind=gfxBufferGetData<uint32_t>(gfx,ib);
        auto const *transforms=gfxBufferGetData<glm::mat4x3>(gfx,tb);
        std::vector<float3> points;
        std::vector<uint2> ids(levels*cells,uint2(UINT32_MAX));
        std::vector<float> costs(levels*cells,2.F);
        for(auto id:cap.getInstanceIdData())
        {
            auto const &inst=cap.getInstanceData()[id];
            auto const &world=transforms[inst.transform_index];
            auto const start=inst.vertex_offset_idx[cap.getVertexDataIndex()];
            auto pointAt=[&](uint32_t j) {
                return world*float4(float3(v[start+ind[inst.index_offset_idx+j]].position_uvx),1.F);
            };
            for(uint32_t j=0;j+2<inst.index_count;j+=3)
            {
                auto a=pointAt(j),b=pointAt(j+1),c=pointAt(j+2);
                if(mode!=0) triangles.add(a,b,c,uint2(id,j/3),minimum,base);
                if(mode==2) continue;
                points.insert(points.end(),{a,b,c});
                for(uint32_t i=0;i<levels;++i)
                {
                    float step=setup.cascadeDescs[i].voxelSize;
                    auto origin=glm::floor(center/step)-32.F;
                    assignMaterial(ids,costs,i*cells,a/step-origin,b/step-origin,c/step-origin,uint2(id,j/3));
                }
            }
        }
        gfxDestroyBuffer(gfx,vb); gfxDestroyBuffer(gfx,ib); gfxDestroyBuffer(gfx,tb);
        if(mode!=0)
        {
            triangles.pack();
            if(triangles.records.empty()) return false;
            ranges=gfxCreateBuffer<uint2>(gfx,cells,triangles.ranges.data());
            records=gfxCreateBuffer<float4>(gfx,static_cast<uint32_t>(triangles.records.size()),triangles.records.data());
            if(mode==2)
            {
                std::vector<uint32_t> grid(cells,UINT32_MAX);
                for(uint32_t i=0;i<cells;++i)
                    if(!triangles.bins[i].empty()) grid[i]=0;
                return buildSkip(gfx,grid);
            }
        }
        if(points.empty()) return false;
        uint32_t count=static_cast<uint32_t>(points.size());
        std::vector<uint32_t> seq(count);
        std::iota(seq.begin(),seq.end(),0U);
        positions=gfxCreateBuffer<float3>(gfx,count,points.data());
        indices=gfxCreateBuffer<uint32_t>(gfx,count,seq.data());
        surfaces=gfxCreateBuffer<uint2>(gfx,levels*cells,ids.data());
        gfxBufferSetResourceState(gfx,positions,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        gfxBufferSetResourceState(gfx,indices,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        FfxBrixelizerInstanceDescription inst{};
        FfxBrixelizerBufferDescription buffers[2]{};
        buffers[0].buffer=external(gfxBufferGetResource(gfx,positions),L"Brix vertices",false);
        buffers[0].outIndex=&inst.vertexBuffer;
        buffers[1].buffer=external(gfxBufferGetResource(gfx,indices),L"Brix indices",false);
        buffers[1].outIndex=&inst.indexBuffer;
        if (!checkBrix(ffxBrixelizerRegisterBuffers(&context,buffers,2),"geometry")) return false;
        for(uint32_t i=0;i<3;++i)
        {
            inst.transform[5*i]=1;
            inst.aabb.min[i]=lo[i];
            inst.aabb.max[i]=hi[i];
        }
        inst.vertexStride=sizeof(float3);
        inst.vertexCount=count;
        inst.vertexFormat=FFX_SURFACE_FORMAT_R32G32B32_FLOAT;
        inst.indexFormat=FFX_INDEX_TYPE_UINT32;
        inst.triangleCount=count/3;
        inst.maxCascade=levels-1;
        FfxBrixelizerInstanceID instanceID{};
        inst.outInstanceID=&instanceID;
        GFX_PRINTLN("Brixelizer: %u opaque triangles, brick size %f",count/3,base);
        return checkBrix(ffxBrixelizerCreateInstances(&context,&inst,1),"instances");
    }

    bool createSdk(GfxContext gfx,FfxBrixelizerContextDescription &setup)
    {
        std::copy_n(&center.x,3,setup.sdfCenter);
        backend.resize(ffxGetScratchMemorySizeDX12(2));
        if (!checkBrix(ffxGetInterfaceDX12(&setup.backendInterface,ffxGetDeviceDX12(gfxGetDevice(gfx)),
            backend.data(),backend.size(),2),"interface")) return false;
        if (!checkBrix(ffxBrixelizerContextCreate(&setup,&context),"create")) return false;
        initialized=true;
        atlas=gfxCreateTexture3D(gfx,512,512,512,DXGI_FORMAT_R8_UNORM,1,nullptr,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        bounds=gfxCreateBuffer<uint32_t>(gfx,FFX_BRIXELIZER_BRICK_AABBS_SIZE/4);
        for(uint32_t i=0;i<levels;++i)
        {
            trees[i]=gfxCreateBuffer<uint32_t>(gfx,FFX_BRIXELIZER_CASCADE_AABB_TREE_SIZE/4);
            maps[i]=gfxCreateBuffer<uint32_t>(gfx,FFX_BRIXELIZER_CASCADE_BRICK_MAP_SIZE/4);
        }
        return true;
    }

    bool bake(CapsaicinInternal const &cap,uint32_t accel,bool compare)
    {
        auto gfx=cap.getGfx();
        auto uav=[gfx](GfxBuffer b,wchar_t const *name) {
            gfxBufferSetResourceState(gfx,b,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            return external(gfxBufferGetResource(gfx,b),name,true);
        };
        FfxBrixelizerUpdateDescription desc{};
        std::copy_n(&center.x,3,desc.sdfCenter);
        desc.frameIndex=0;
        desc.maxReferences=8U<<20;
        desc.maxBricksPerBake=1U<<15;
        desc.triangleSwapSize=64U<<20;
        gfxTextureSetResourceState(gfx,atlas,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        desc.resources.sdfAtlas=external(gfxTextureGetResource(gfx,atlas),L"Brix SDF",true);
        desc.resources.brickAABBs=uav(bounds,L"Brix bounds");
        for(uint32_t i=0;i<levels;++i)
        {
            desc.resources.cascadeResources[i].aabbTree=uav(trees[i],L"Brix tree");
            desc.resources.cascadeResources[i].brickMap=uav(maps[i],L"Brix map");
        }
        size_t bytes=0;
        desc.outScratchBufferSize=&bytes;
        if (!checkBrix(ffxBrixelizerBakeUpdate(&context,&desc,&baked),"bake")) return false;
        if(!scratch || scratch.getSize()<bytes)
        {
            gfxDestroyBuffer(gfx,scratch);
            scratch=gfxCreateBuffer<uint32_t>(gfx,static_cast<uint32_t>((bytes+3)/4));
            GFX_PRINTLN("Brixelizer scratch: %zu bytes",bytes);
        }
        auto result=ffxBrixelizerUpdate(&context,&baked,uav(scratch,L"Brix scratch"),
            ffxGetCommandListDX12(gfxGetCommandList(gfx)));
        gfxResetCommandListState(gfx);
        if(!checkBrix(result,"update")) return false;
        FfxBrixelizerContextInfo ci{};
        if(!checkBrix(ffxBrixelizerGetContextInfo(&context,&ci),"context info")) return false;
        // Unwrap the SDK map and flood out from occupied cells in Chebyshev
        // distance. A cell at distance n can skip a cube of radius n-1.
        auto readback=gfxCreateBuffer<uint32_t>(gfx,cells,nullptr,kGfxCpuAccess_Read);
        gfxCommandCopyBuffer(gfx,readback,maps[0]);
        gfxFinish(gfx);
        auto const *map=gfxBufferGetData<uint32_t>(gfx,readback);
        auto const &offset=ci.cascades[0].clipmap_offset;
        std::vector<uint32_t> grid(cells,UINT32_MAX);
        for(uint32_t i=0;i<cells;++i)
        {
            auto x=(i+offset[0])&63, y=((i>>6)+offset[1])&63, z=((i>>12)+offset[2])&63;
            uint32_t id=map[x+64*y+4096*z]&FFX_BRIXELIZER_BRICK_ID_MASK;
            if(id==FFX_BRIXELIZER_INVALID_ID) continue;
            grid[i]=id;
        }
        gfxDestroyBuffer(gfx,readback);
        auto const &c=ci.cascades[0];
        gridInfo=float4(c.grid_min[0],c.grid_min[1],c.grid_min[2],c.voxel_size);
        if(accel==1)
        {
            if(!buildTree(gfx,grid)) return false;
            if(!compare) return true;
        }
        if(accel>=3)
        {
            if(!buildMasks(cap,grid,accel==4)) return false;
            if(accel==5 && !buildOctants(gfx,grid)) return false;
            // Mask comparisons use the original skip boxes and SDF on the same rays.
            if(accel!=4 && !compare)
            {
                gfxDestroyTexture(gfx,atlas);
                atlas={};
            }
            if(accel==5 && !compare) return true;
            return buildSkip(gfx,grid,true,false);
        }
        return buildSkip(gfx,grid,accel==2,compare);
    }

    // For each octant sweep back from the far corner. A cell only sees
    // occupied cells in its forward octant. Maximum finite L1 distance is 189.
    bool buildOctants(GfxContext gfx,std::vector<uint32_t> const &grid)
    {
        std::vector<uint2> packed(cells,uint2(0));
        std::vector<uint32_t> dist(cells);
        for(uint32_t oct=0;oct<8;++oct)
        {
            uint32_t flip=((oct&1)?63U:0U)|((oct&2)?4032U:0U)|((oct&4)?258048U:0U);
            for(uint32_t n=0;n<cells;++n)
            {
                auto i=n^flip;
                if(grid[i]!=UINT32_MAX)
                {
                    dist[n]=0;
                    packed[i].x=grid[i]<<8;
                    continue;
                }
                uint32_t d=255;
                if(n&63) d=std::min(d,dist[n-1]+1);
                if(n&4032) d=std::min(d,dist[n-64]+1);
                if(n>>12) d=std::min(d,dist[n-4096]+1);
                dist[n]=d;
                packed[i][oct>>2]|=d<<(8*(oct&3));
            }
        }
        nodes=gfxCreateBuffer<uint2>(gfx,cells,packed.data());
        return bool(nodes);
    }

    bool buildMasks(CapsaicinInternal const &cap,std::vector<uint32_t> const &grid,bool refine)
    {
        auto gfx=cap.getGfx();
        std::vector<uint32_t> active;
        for(auto id:grid) if(id!=UINT32_MAX) active.push_back(id);
        if(active.empty() || active.size()>65535) return false;
        auto count=static_cast<uint32_t>(active.size());
        auto groups=refine ? 1U : 8U;
        auto length=(*std::max_element(active.begin(),active.end())+1U)*groups;
        auto program=cap.createProgram("render_techniques/gi1/brick_masks");
        char const *define="MASK_REFINE";
        auto kernel=gfxCreateComputeKernel(gfx,program,"BuildBrickMasks",&define,refine ? 1U : 0U);
        auto list=gfxCreateBuffer<uint32_t>(gfx,count,active.data());
        masks=gfxCreateBuffer<uint2>(gfx,length);
        bool ok=false;
        if(program && kernel && list && masks)
        {
            gfxProgramSetParameter(gfx,program,"g_InputAtlas",atlas);
            gfxProgramSetParameter(gfx,program,"g_ActiveBricks",list);
            gfxProgramSetParameter(gfx,program,"g_OutputMasks",masks);
            gfxCommandBindKernel(gfx,kernel);
            ok=gfxCommandDispatch(gfx,count,groups,1)==kGfxResult_NoError;
            gfxFinish(gfx);
            GFX_PRINTLN("Packed %u bricks into %u mask bytes",count,length*8);
        }
        gfxDestroyBuffer(gfx,list);
        gfxDestroyKernel(gfx,kernel);
        gfxDestroyProgram(gfx,program);
        return ok;
    }

    // The 64^3 domain has exactly three levels of 4x4x4 children.
    // Precompute the largest aligned empty block for each empty leaf.
    // A ray then needs only one lookup to find the hierarchy's skip distance.
    bool buildTree(GfxContext gfx,std::vector<uint32_t> const &grid)
    {
        std::vector<uint4> treeMasks(1+64+4096,uint4(0));
        std::vector<uint32_t> packed;
        auto mark=[](uint4 &m,uint32_t bit){m[bit>>5]|=1U<<(bit&31);};
        for(uint32_t tile=0;tile<4096;++tile)
        {
            uint32_t x=tile&15,y=(tile>>4)&15,z=tile>>8;
            auto &leaf=treeMasks[65+tile];
            for(uint32_t bit=0;bit<64;++bit)
            {
                if((bit&31)==0) leaf[2+(bit>>5)]=static_cast<uint32_t>(packed.size());
                auto i=4*x+(bit&3)+64*(4*y+((bit>>2)&3))+4096*(4*z+(bit>>4));
                if(grid[i]==UINT32_MAX) continue;
                mark(leaf,bit);
                packed.push_back(grid[i]);
            }
            if(!(leaf.x|leaf.y)) continue;
            auto parent=(x>>2)+4*(y>>2)+16*(z>>2);
            mark(treeMasks[1+parent],(x&3)+4*(y&3)+16*(z&3));
            mark(treeMasks[0],parent);
        }
        if(packed.empty()) return false;
        auto emptySpan=[](uint4 const &node,uint32_t bit) {
            uint32_t word=node[bit>>5];
            if(word & (1U<<(bit&31))) return 0U;
            return (word & (0x00330033U<<(bit&10))) ? 1U : 2U;
        };
        for(uint32_t tile=0;tile<4096;++tile)
        {
            auto &leaf=treeMasks[65+tile];
            if(leaf.x|leaf.y) continue;
            uint32_t x=tile&15,y=(tile>>4)&15,z=tile>>8;
            auto parent=(x>>2)+4*(y>>2)+16*(z>>2);
            auto bit=(x&3)+4*(y&3)+16*(z&3);
            leaf.z=std::max(4*emptySpan(treeMasks[1+parent],bit),16*emptySpan(treeMasks[0],parent));
        }
        // Nonempty leaves store two half treeMasks in XY and their ID list offsets in ZW.
        nodes=gfxCreateBuffer<uint4>(gfx,4096,treeMasks.data()+65);
        brickIds=gfxCreateBuffer<uint32_t>(gfx,static_cast<uint32_t>(packed.size()),packed.data());
        GFX_PRINTLN("SDF tree: %zu occupied bricks, %zu bytes",packed.size(),4096*sizeof(uint4)+packed.size()*4);
        return nodes && brickIds;
    }

    // Grow six independent faces around each empty cell. A 3D prefix sum
    // checks a proposed box in constant time. Extents fit in six 5-bit fields.
    static void expandBoxes(std::vector<uint32_t> &grid)
    {
        std::vector<int> sum(65*65*65);
        auto at=[&](int x,int y,int z)->int& { return sum[x+65*y+4225*z]; };
        auto count=[&](int3 lo,int3 hi) {
            int x=lo.x,y=lo.y,z=lo.z;
            int a=hi.x,b=hi.y,c=hi.z;
            return at(a,b,c)-at(x,b,c)-at(a,y,c)-at(a,b,z)
                  +at(x,y,c)+at(x,b,z)+at(a,y,z)-at(x,y,z);
        };
        for(int z=0;z<64;++z)
        for(int y=0;y<64;++y)
        for(int x=0;x<64;++x)
        {
            int3 cell(x,y,z);
            int occupied=(grid[x+64*y+4096*z]>>31)==0 ? 1 : 0;
            at(x+1,y+1,z+1)=occupied-count(cell,cell+1);
        }
        for(uint32_t i=0;i<cells;++i)
        {
            if(!(grid[i]>>31)) continue;
            int3 cell(i&63,(i>>6)&63,i>>12);
            int r=static_cast<int>(std::min(31u,grid[i]&63));
            int3 lo=glm::max(cell-r,int3(0)), hi=glm::min(cell+r+1,int3(64));
            uint32_t bits=0x80000000u;
            for(int k=0;k<3;++k)
            {
                while(lo[k]>0 && cell[k]-lo[k]<31)
                {
                    --lo[k];
                    if(count(lo,hi)) { ++lo[k]; break; }
                }
                while(hi[k]<64 && hi[k]-cell[k]<=31)
                {
                    ++hi[k];
                    if(count(lo,hi)) { --hi[k]; break; }
                }
                bits|=static_cast<uint32_t>(cell[k]-lo[k])<<(5*k);
                bits|=static_cast<uint32_t>(hi[k]-cell[k]-1)<<(15+5*k);
            }
            grid[i]=bits;
        }
    }

    bool buildSkip(GfxContext gfx,std::vector<uint32_t> &grid,bool boxes=false,bool compare=false)
    {
        std::vector<uint32_t> queue;
        queue.reserve(cells);
        for(uint32_t i=0;i<cells;++i)
            if(grid[i]!=UINT32_MAX) queue.push_back(i);
        GFX_PRINTLN("Occupied bricks: %zu",queue.size());
        for(size_t k=0;k<queue.size();++k)
        {
            uint32_t i=queue[k];
            uint32_t value=grid[i]>>31 ? grid[i]+1 : 0x80000000U;
            for(int dz=-1;dz<=1;++dz)
            for(int dy=-1;dy<=1;++dy)
            for(int dx=-1;dx<=1;++dx)
            {
                auto x=(i&63)+dx, y=((i>>6)&63)+dy, z=(i>>12)+dz;
                if((x|y|z)>=64) continue;
                uint32_t next=x+64*y+4096*z;
                if(grid[next]!=UINT32_MAX) continue;
                grid[next]=value;
                queue.push_back(next);
            }
        }
        if(queue.empty()) return false;
        if(!boxes || compare) skip=gfxCreateBuffer<uint32_t>(gfx,cells,grid.data());
        if(boxes)
        {
            expandBoxes(grid);
            brickIds=gfxCreateBuffer<uint32_t>(gfx,cells,grid.data());
            GFX_PRINTLN("SDF skip boxes: %u bytes",cells*4);
        }
        return boxes ? bool(brickIds) : bool(skip);
    }

    void finish(GfxContext gfx)
    {
        if(initialized) ffxBrixelizerContextDestroy(&context);
        for (auto b:trees) gfxDestroyBuffer(gfx,b);
        for (auto b:maps) gfxDestroyBuffer(gfx,b);
        for (auto b:{bounds,scratch,positions,indices}) gfxDestroyBuffer(gfx,b);
    }
};
#pragma warning(pop)

void GI1::releaseBrixelizer()
{
    if (!brix_) return;
    gfxDestroyTexture(gfx_,brix_->atlas);
    gfxDestroyBuffer(gfx_,brix_->surfaces);
    gfxDestroyBuffer(gfx_,brix_->skip);
    gfxDestroyBuffer(gfx_,brix_->gridInfo);
    gfxDestroyBuffer(gfx_,brix_->ranges);
    gfxDestroyBuffer(gfx_,brix_->records);
    gfxDestroyBuffer(gfx_,brix_->nodes);
    gfxDestroyBuffer(gfx_,brix_->ids);
    gfxDestroyBuffer(gfx_,brix_->masks);
    delete brix_;
    brix_=nullptr;
}

bool GI1::updateBrixelizer(CapsaicinInternal const &cap)
{
    if (!brix_ || cap.getSceneUpdated() || cap.getTransformsUpdated() || cap.getMeshesUpdated() || cap.getInstancesUpdated())
    {
        releaseBrixelizer();
        TimedSection const timed_section(*this,"BrixelizerBake");
        auto build=std::make_unique<BrixBake>();
        bool ok=build->create(cap,options_.gi1_brix_mode==3 ? 0U : options_.gi1_brix_mode) && (options_.gi1_brix_mode==2 || build->bake(cap,options_.gi1_brix_accel,GetEnvironmentVariableA("GI1_VALIDATE_BRICKS",nullptr,0)!=0));
        if(!ok) gfxFinish(gfx_);
        build->finish(gfx_);
        brix_=new BrixState{build->atlas,build->surfaces,build->skip,gfxCreateBuffer<float4>(gfx_,1,&build->gridInfo),build->ranges,build->records,build->nodes,build->brickIds,build->masks};
        if(!ok)
        {
            releaseBrixelizer();
            return false;
        }
    }
    if(options_.gi1_brix_mode!=2)
    {
        if(brix_->atlas) gfxProgramSetParameter(gfx_,gi1_program_,"g_BrixAtlas",brix_->atlas);
        gfxProgramSetParameter(gfx_,gi1_program_,"g_BrixSurfaces",brix_->surfaces);
    }
    if(options_.gi1_brix_mode==1 || options_.gi1_brix_mode==2)
    {
        gfxProgramSetParameter(gfx_,gi1_program_,"g_BrickRanges",brix_->ranges);
        gfxProgramSetParameter(gfx_,gi1_program_,"g_BrickRecords",brix_->records);
    }
    if(options_.gi1_brix_accel)
    {
        if(brix_->nodes) gfxProgramSetParameter(gfx_,gi1_program_,"g_BrixNodes",brix_->nodes);
        if(brix_->masks) gfxProgramSetParameter(gfx_,gi1_program_,"g_BrixMasks",brix_->masks);
        if(brix_->ids) gfxProgramSetParameter(gfx_,gi1_program_,"g_BrixIds",brix_->ids);
    }
    if(brix_->skip) gfxProgramSetParameter(gfx_,gi1_program_,"g_BrixSkip",brix_->skip);
    gfxProgramSetParameter(gfx_,gi1_program_,"g_BrixGrid",brix_->gridInfo);
    gfxProgramSetParameter(gfx_,gi1_program_,"g_BrixBias",options_.gi1_brix_bias);
    return true;
}
}
#endif
