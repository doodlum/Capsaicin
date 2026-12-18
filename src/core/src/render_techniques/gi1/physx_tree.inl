#ifdef GI1_PHYSX
#include <PxPhysicsAPI.h>
#endif
#if __has_include("../../../../../third_party/tinybvh/tiny_bvh.h")
#define GI1_HAS_TINYBVH
#pragma warning(push, 0)
#define TINYBVH_IMPLEMENTATION
#define NO_DOUBLE_PRECISION_SUPPORT
#include "../../../../../third_party/tinybvh/tiny_bvh.h"
#pragma warning(pop)
#endif
#if defined(GI1_PHYSX) || defined(GI1_HAS_TINYBVH)
#define GI1_SW

namespace Capsaicin
{
namespace
{
#ifdef GI1_PHYSX
struct PxErrors final : physx::PxErrorCallback
{
    void reportError(physx::PxErrorCode::Enum, char const *message, char const *, int) override
    {
        GFX_PRINTLN("PhysX BVH: %s", message);
    }
};

// Adapt PhysX's depth-first traversal to the PXTGI node convention. A zero
// count marks an internal node, left is implicit and first points to right.
struct PxTree final : physx::PxBVH::TraversalCallback
{
    struct Node { float3 lo; uint32_t first; float3 hi; uint32_t count; };
    static_assert(sizeof(Node) == 32);
    std::vector<Node> nodes;
    std::vector<uint32_t> open;
    std::vector<uint32_t> order;
    uint32_t maxDepth = 0;

    bool visitNode(physx::PxBounds3 const &bounds) override
    {
        uint32_t const id = static_cast<uint32_t>(nodes.size());
        if (!open.empty() && open.back() + 1 != id)
        {
            nodes[open.back()].first = id;
            open.pop_back();
        }
        open.push_back(id);
        maxDepth = std::max(maxDepth, static_cast<uint32_t>(open.size()));
        auto const &a = bounds.minimum;
        auto const &b = bounds.maximum;
        nodes.push_back({{a.x,a.y,a.z},0,{b.x,b.y,b.z},0});
        return true;
    }

    bool reportLeaf(physx::PxU32 count, physx::PxU32 const *ids) override
    {
        nodes.back().count = count;
        nodes.back().first = static_cast<uint32_t>(order.size());
        order.insert(order.end(),ids,ids+count);
        open.pop_back();
        return true;
    }
};

#endif
struct SoftwareTriangle
{
    float3 a; uint32_t instance;
    float3 e1; uint32_t primitive;
    float3 e2; uint32_t padding;
};
static_assert(sizeof(SoftwareTriangle) == 48);
}

void GI1::updateSoftwareTree(CapsaicinInternal const &capsaicin)
{
    if (!sw_nodes_ || capsaicin.getMeshesUpdated() || capsaicin.getInstancesUpdated()
        || capsaicin.getTransformsUpdated() || capsaicin.getSceneUpdated())
    {
        // Use exactly the reordered, LOD-selected triangles bound to GI-1. Only
        // synchronize on scene changes. This path prioritizes static comparisons.
        auto read = [this](GfxBuffer src) {
            auto dst = gfxCreateBuffer(gfx_,src.getSize(),nullptr,kGfxCpuAccess_Read);
            gfxCommandCopyBuffer(gfx_,dst,src);
            return dst;
        };
        auto vb = read(capsaicin.getVertexBuffer());
        auto ib = read(capsaicin.getIndexBuffer());
        auto tb = read(capsaicin.getTransformBuffer());
        gfxFinish(gfx_);
        auto const *vertices = gfxBufferGetData<Vertex>(gfx_,vb);
        auto const *indices = gfxBufferGetData<uint32_t>(gfx_,ib);
        auto const *transforms = gfxBufferGetData<glm::mat4x3>(gfx_,tb);
#ifdef GI1_PHYSX
        std::vector<physx::PxBounds3> boxes;
        std::vector<SoftwareTriangle> tris;
#endif
#ifdef GI1_HAS_TINYBVH
        std::vector<uint2> ids;
        std::vector<tinybvh::bvhvec4> positions;
#endif
        for (auto id : capsaicin.getInstanceIdData())
        {
            auto const &inst = capsaicin.getInstanceData()[id];
            auto const &world = transforms[inst.transform_index];
            auto const base = inst.vertex_offset_idx[capsaicin.getVertexDataIndex()];
            auto pointAt = [&](uint32_t i) {
                auto const &v = vertices[base + indices[inst.index_offset_idx+i]];
                return world * float4(float3(v.position_uvx),1.0F);
            };
            for (uint32_t i=0; i+2<inst.index_count; i+=3)
            {
                auto const a = pointAt(i), b = pointAt(i+1), c = pointAt(i+2);
#ifdef GI1_HAS_TINYBVH
                if (options_.gi1_tinybvh)
                {
                    for (auto const &v : {a,b,c}) positions.emplace_back(v.x,v.y,v.z,0.0F);
                    ids.emplace_back(id,i/3);
                    continue;
                }
#endif
#ifdef GI1_PHYSX
                auto const lo = glm::min(a,glm::min(b,c))-float3(1e-5F);
                auto const hi = glm::max(a,glm::max(b,c))+float3(1e-5F);
                boxes.emplace_back(physx::PxVec3(lo.x,lo.y,lo.z),physx::PxVec3(hi.x,hi.y,hi.z));
                tris.push_back({a,id,b-a,i/3,c-a,0});
#endif
            }
        }
        gfxDestroyBuffer(gfx_,vb);
        gfxDestroyBuffer(gfx_,ib);
        gfxDestroyBuffer(gfx_,tb);
#ifdef GI1_HAS_TINYBVH
        if (options_.gi1_tinybvh)
        {
            tinybvh::BVH8_CWBVH tree;
            if (!ids.empty()) tree.Build(positions.data(),static_cast<uint32_t>(ids.size()));
            // TinyBVH permutes triangles. Preserve the two GI-1 identifiers
            // in the unused W lanes of the uncompressed edge vectors.
            for (uint32_t i=0; i<tree.usedTriBlocks; i+=3)
            {
                uint32_t const id=glm::floatBitsToUint(tree.bvh8Tris[i+2].w);
                tree.bvh8Tris[i].w=glm::uintBitsToFloat(ids.at(id).x);
                tree.bvh8Tris[i+1].w=glm::uintBitsToFloat(ids.at(id).y);
            }
            GFX_PRINTLN("TinyBVH: %u nodes, %u triangles",tree.usedBlocks/5,tree.usedTriBlocks/3);
            gfxDestroyBuffer(gfx_,sw_nodes_);
            gfxDestroyBuffer(gfx_,sw_triangles_);
            sw_nodes_=gfxCreateBuffer<float4>(gfx_,tree.usedBlocks,tree.bvh8Data);
            sw_triangles_=gfxCreateBuffer<float4>(gfx_,tree.usedTriBlocks,tree.bvh8Tris);
        }
#endif
#ifdef GI1_PHYSX
        if (!options_.gi1_tinybvh)
        {
            physx::PxDefaultAllocator allocator;
            PxErrors errors;
            auto *foundation = PxCreateFoundation(PX_PHYSICS_VERSION,allocator,errors);
            physx::PxBVHDesc desc;
            desc.bounds.data = boxes.data();
            desc.bounds.count = static_cast<uint32_t>(boxes.size());
            desc.bounds.stride = sizeof(physx::PxBounds3);
            desc.buildStrategy = physx::PxBVHBuildStrategy::eSAH;
            desc.numPrimsPerLeaf = 4;
            PxTree tree;
            if (foundation && !boxes.empty())
            {
                if (auto *bvh = PxCreateBVH(desc))
                {
                    bvh->traverse(tree);
                    bvh->release();
                }
            }
            if (foundation) foundation->release();
            GFX_PRINTLN("PXTGI: PhysX built %zu nodes for %zu triangles, stack %u",tree.nodes.size(),tree.order.size(),tree.maxDepth);
            std::vector<SoftwareTriangle> ordered;
            ordered.reserve(tris.size());
            for (auto i : tree.order) ordered.push_back(tris[i]);
            if (tree.nodes.empty() || tree.maxDepth > 48 || ordered.size() != tris.size())
            {
                GFX_PRINTLN("PXTGI: unsupported scene, software rays will miss");
                tree.nodes = {{{0,0,0},0,{0,0,0},1}};
                ordered = {SoftwareTriangle{}};
            }
            // Collapse two levels of the PhysX binary tree per GPU node.
            // Child bounds are transposed for vector slab tests. Unused slots
            // have a sentinel reference and are masked before traversal.
            struct WideNode { float4 lx,ly,lz,hx,hy,hz; uint4 child; };
            static_assert(sizeof(WideNode)==112);
            std::vector<WideNode> branches;
            branches.reserve(tree.nodes.size()/2+1);
            auto pack = [&](auto &&self, uint32_t id) -> uint32_t {
                auto const &n = tree.nodes[id];
                if (n.count) return n.first | (n.count<<28);
                uint32_t const index = static_cast<uint32_t>(branches.size());
                branches.emplace_back();
                WideNode w{};
                w.child = uint4(UINT32_MAX);
                int slot = 0;
                auto add = [&](uint32_t i) {
                    auto const &v = tree.nodes[i];
                    w.lx[slot]=v.lo.x; w.ly[slot]=v.lo.y; w.lz[slot]=v.lo.z;
                    w.hx[slot]=v.hi.x; w.hy[slot]=v.hi.y; w.hz[slot]=v.hi.z;
                    w.child[slot++]=self(self,i);
                };
                for (auto i : {id+1,n.first})
                {
                    if (tree.nodes[i].count) add(i);
                    else { add(i+1); add(tree.nodes[i].first); }
                }
                branches[index]=w;
                return index;
            };
            auto const root = pack(pack,0);
            if (branches.empty())
            {
                auto const &v=tree.nodes[0];
                branches.push_back({float4(v.lo.x),float4(v.lo.y),float4(v.lo.z),
                    float4(v.hi.x),float4(v.hi.y),float4(v.hi.z),uint4(root,UINT32_MAX,UINT32_MAX,UINT32_MAX)});
            }
            gfxDestroyBuffer(gfx_,sw_nodes_);
            gfxDestroyBuffer(gfx_,sw_triangles_);
            sw_nodes_ = gfxCreateBuffer<WideNode>(gfx_,static_cast<uint32_t>(branches.size()),branches.data());
            sw_triangles_ = gfxCreateBuffer<SoftwareTriangle>(gfx_,static_cast<uint32_t>(ordered.size()),ordered.data());
        }
#endif
    }
    gfxProgramSetParameter(gfx_,gi1_program_,"g_SWNodes",sw_nodes_);
    gfxProgramSetParameter(gfx_,gi1_program_,"g_SWTriangles",sw_triangles_);
}
}
#endif
