#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "../../RenderFrame.h"
#include "ClusterInspection.h"
#include "Kans3D/Renderer/Shading/Deformation/FrameDeformation.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPass.h"

namespace Kans
{
    namespace ClusterDetail
    {
        using namespace RenderHardware;
        using BufferRef = Handle<RenderHardware::Buffer>;
        struct Params
        {
            glm::mat4 ViewProjection;
            glm::vec4 Camera;
            uint32_t  Jobs, Flags, Capacity, History, Pages, Early, Late, Spill;
        };
        struct Item
        {
            glm::uvec4 Streams, Range, Draw, Skin;
            glm::vec4  Section;
        };
        static_assert(sizeof(Item) == 80 && sizeof(Params) == 112);
        constexpr auto Common = R"(
layout(local_size_x=64) in;
layout(push_constant) uniform Settings {
    mat4 vp;
    vec4 camera;
    uint jobs, flags, capacity, historyBase, pageBase, earlyBase, lateBase, spillBase;
};
struct Item { uvec4 streams, range, draw, skin; vec4 section; };
struct Instance { mat4 world, normal; vec4 lower, upper; };
struct Transform { mat4 clip; vec4 eye; };
struct Matrices { mat4 world, normal; };
struct Command { uint indices, instances, start, base, instance, limit; };
struct Bounds { vec4 sphere, apex, cone; };
layout(std430,set=0,binding=0) readonly buffer Table { Item items[]; };
layout(std430,set=0,binding=1) buffer State {
    uint pageX,pageY,pageZ,pageCount;
    uint earlyX,earlyY,earlyZ,earlyCount;
    uint lateX,lateY,lateZ,lateCount;
    uint tested,frustum,backface,hidden,triangles,overflow;
    uint entries[];
};
layout(std430,set=0,binding=2) buffer Draws { Command commands[]; };
layout(std430,set=0,binding=3) buffer Transforms { Transform transforms[]; };
uint groupID(){return gl_WorkGroupID.x+gl_WorkGroupID.y*65535u;}
bool outside(vec4 plane, vec4 s) {
    return dot(plane, vec4(s.xyz,1)) < -length(plane.xyz)*s.w - 1e-5*(1+dot(abs(plane),vec4(abs(s.xyz),1)));
}
bool clipped(mat4 m,vec4 s) {
    mat4 r=transpose(m);
    return outside(r[3]+r[0],s)||outside(r[3]-r[0],s)||outside(r[3]+r[1],s)||
           outside(r[3]-r[1],s)||outside(r[2],s)||outside(r[3]-r[2],s);
}
#ifdef INSTANCE
layout(std430,set=0,binding=4) readonly buffer Source {Instance source[];};
layout(std430,set=0,binding=5) writeonly buffer Output {Matrices matrices[];};
void main(){
    uint id=groupID()*64+gl_LocalInvocationIndex;
    if(id>=jobs)return;
    Item j=items[id];
    Instance inst=source[j.draw.x];
    matrices[id]=Matrices(inst.world,inst.normal);
    Command cmd=Command(0,1,j.range.w,j.draw.y,j.draw.z,jobs-id);
    commands[id]=cmd;
    commands[jobs+id]=cmd;
    commands[jobs*2+id]=cmd;
    commands[jobs*3+id]=Command(0,1,j.range.w,0,0,1);
    mat4 m=vp*inst.world;
    if(j.section.w>=0 && clipped(m,j.section)){
        if((flags&4u)!=0){atomicAdd(tested,j.range.y);atomicAdd(frustum,j.range.y);}
        return;
    }
    vec4 eye=vec4(0);
    float det=determinant(mat3(inst.world));
    if(j.draw.w!=0 && abs(det)>1e-9){
        eye=inverse(inst.world)*camera;
        eye.w=sign(det);
        if(camera.w==0){eye.xyz=normalize(eye.xyz);eye.w*=2;}
    }
    transforms[id]=Transform(m,eye);
    // Allocate pages of 64 candidates, independently of draw submission order.
    uint n=(j.range.y+63)/64;
    uint start=atomicAdd(pageCount,n);
    for(uint k=0;k<n;k++){
        entries[pageBase+2*(start+k)]=id;
        entries[pageBase+2*(start+k)+1]=k*64;
    }
    atomicMax(pageX,min(start+n,65535u));
    atomicMax(pageY,(start+n+65534)/65535);
}
#else
layout(std430,set=0,binding=4) readonly buffer Atlas {uint words[];};
uvec4 recordAt(Item j,uint i){
    uint a=j.streams.x+4*(j.range.x+i);
    return uvec4(words[a],words[a+1],words[a+2],words[a+3]);
}
vec4 vectorAt(uint a){return uintBitsToFloat(uvec4(words[a],words[a+1],words[a+2],words[a+3]));}
#endif
)";
        constexpr auto Cull   = R"(
layout(std430,set=0,binding=5) readonly buffer Refit {vec4 spheres[];};
#ifdef HIZ
layout(set=0,binding=6) uniform sampler2D pyramid;
bool occluded(mat4 clip,vec4 sphere) {
    vec2 minimumUV = vec2(1), maximumUV = vec2(0);
    float nearestDepth = 1;
    for (uint corner = 0; corner < 8; ++corner) {
        bvec3 upper = notEqual(uvec3(corner) & uvec3(1,2,4), uvec3(0));
        vec4 p = clip * vec4(sphere.xyz + mix(vec3(-sphere.w), vec3(sphere.w), upper), 1);
        if (any(isnan(p)) || any(isinf(p)) || p.w <= 1e-5 || p.z <= 0) return false;
        vec3 ndc = p.xyz / p.w;
        vec2 uv = ndc.xy * 0.5 + 0.5;
        minimumUV = min(minimumUV, uv);
        maximumUV = max(maximumUV, uv);
        nearestDepth = min(nearestDepth, ndc.z);
    }
    ivec2 size = textureSize(pyramid, 0);
    ivec2 lower = max(ivec2(floor(clamp(minimumUV, 0, 1) * size)) - 1, ivec2(0));
    ivec2 upper = min(ivec2(ceil(clamp(maximumUV, 0, 1) * size)) + 1, size - 1);
    ivec2 extent = max(upper - lower + 1, ivec2(1));
    int level = min(findMSB(max(extent.x, extent.y)), textureQueryLevels(pyramid) - 1);
    ivec2 last = textureSize(pyramid, level) - 1;
    lower = min(lower >> level, last);
    upper = min(upper >> level, last);
    for (int y = lower.y; y <= upper.y; ++y)
        for (int x = lower.x; x <= upper.x; ++x)
            if (!(texelFetch(pyramid, ivec2(x,y), level).r + 0.0001 < nearestDepth)) return false;
    return true;
}
#endif

void main(){
    uint g=groupID();
    if(g>=pageCount)return;
    uint id=entries[pageBase+2*g];
    Item j=items[id];
    uint i=entries[pageBase+2*g+1]+gl_LocalInvocationIndex;
    if(i>=j.range.y)return;
    uint key=j.range.z+i;
    bool early=(flags&1u)!=0;
    bool previous=(flags&2u)!=0 && entries[historyBase+key]!=0;
    if(early && !previous)return;
    uint a=j.streams.w+12*(j.range.x+i);
    vec4 s=j.skin.y!=0?spheres[key]:vectorAt(a);
    mat4 clip=transforms[id].clip;
    if(!early && previous){
        if(entries[historyBase+key]==3) entries[historyBase+key]=0;
#ifdef HIZ
        else if(occluded(clip,s))entries[historyBase+key]=0;
#endif
        return;
    }
    atomicAdd(tested,1);
    entries[historyBase+key]=early?3:0;
    if(j.skin.z==0){
        if(clipped(clip,s)){atomicAdd(frustum,1);return;}
        vec4 eye=transforms[id].eye;
        vec4 cone=vectorAt(a+8);
        bool ortho=abs(eye.w)>1;
        vec3 v=ortho?eye.xyz:s.xyz-eye.xyz;
        float threshold=cone.w*length(v)+(ortho?0:s.w);
        if(eye.w!=0 && cone.w<1 && dot(v,cone.xyz)*sign(eye.w) > threshold+1e-5){
            atomicAdd(backface,1);return;
        }
#ifdef HIZ
        if(occluded(clip,s)){atomicAdd(hidden,1);return;}
#endif
    }
    entries[historyBase+key]=1;
    uint slot;
    if(early){
        slot=atomicAdd(earlyCount,1);
        atomicMax(earlyX,min(slot+1,65535u));
        atomicMax(earlyY,slot/65535+1);
    }else{
        slot=atomicAdd(lateCount,1);
        atomicMax(lateX,min(slot+1,65535u));
        atomicMax(lateY,slot/65535+1);
    }
    uint dst=(early?earlyBase:lateBase)+2*slot;
    if(slot>=capacity){
        atomicAdd(overflow,1);
        dst=spillBase+2*(slot-capacity);
    }
    entries[dst]=id; entries[dst+1]=i;
}
)";
        constexpr auto Expand = R"(
layout(std430,set=0,binding=5) writeonly buffer Expanded {uint result[];};
shared uint start;
void main(){
    uint g=groupID();
    bool early=(flags&1u)!=0;
    if(g>=(early?earlyCount:lateCount))return;
    uint src=g>=capacity?spillBase+2*(g-capacity):(early?earlyBase:lateBase)+2*g;
    uint id=entries[src];
    Item j=items[id];
    uvec4 record=recordAt(j,entries[src+1]);
    uint size=record.w*3;
    if(gl_LocalInvocationIndex==0){
        start=j.range.w+atomicAdd(commands[id].indices,size);
        atomicAdd(commands[3*jobs+id].indices,size);
        if(early){
            atomicAdd(commands[jobs+id].indices,size);
            atomicAdd(commands[2*jobs+id].start,size);
        }else atomicAdd(commands[2*jobs+id].indices,size);
        atomicAdd(triangles,record.w);
    }
    barrier();
    for(uint k=gl_LocalInvocationIndex;k<size;k+=64){
        uint pos=record.y+k;
        uint vertex=(words[j.streams.z+(pos>>2)]>>((pos&3)*8))&255u;
        result[start+k]=words[j.streams.y+record.x+vertex];
    }
}
)";
        constexpr auto Refit  = R"(
layout(std430,set=0,binding=5) writeonly buffer Output { vec4 spheres[]; };
layout(std430,set=0,binding=6) readonly buffer Positions {float positions[];};
void main(){
    uint g=groupID();
    if(g>=pageCount)return;
    Item j=items[entries[pageBase+2*g]];
    uint i=entries[pageBase+2*g+1]+gl_LocalInvocationIndex;
    if(i>=j.range.y||j.skin.y==0)return;
    uvec4 record=recordAt(j,i);
    vec3 lo=vec3(3.4e38),hi=-lo;
    for(uint k=0;k<record.z;k++){
        uint a=j.skin.x+words[j.streams.y+record.x+k]*j.skin.y;
        vec3 p=vec3(positions[a],positions[a+1],positions[a+2]);
        lo=min(lo,p);hi=max(hi,p);
    }
    spheres[j.range.z+i]=vec4((lo+hi)*0.5,length(hi-lo)*0.50001+1e-5);
}
)";

        struct Region
        {
            uint32_t First = 0, Count = 0;
            bool     Gpu = false;
        };
        struct Copy
        {
            BufferRef Source;
            size_t    Offset;
        };
        struct AtlasEntry
        {
            std::weak_ptr<RenderHardware::Buffer> Identity;
            glm::uvec4                            Streams;
        };
        struct Atlas
        {
            BufferRef                                   Buffer;
            size_t                                      Bytes = 0;
            std::unordered_map<const void*, AtlasEntry> Offsets;
            std::vector<Copy>                           Uploads;
            glm::uvec4                                  Add(const GpuMesh& mesh)
            {
                auto& e = Offsets[mesh.Meshlets.get()];
                if (e.Identity.expired())
                {
                    e.Identity = mesh.Meshlets;
                    unsigned i = 0;
                    for (auto& stream : {mesh.Meshlets, mesh.MeshletVertices, mesh.MicroIndices, mesh.MeshletBounds})
                    {
                        Uploads.push_back({stream, Bytes});
                        e.Streams[i++] = uint32_t(Bytes / 4);
                        Bytes += stream->GetDesc().Bytes;
                    }
                }
                return e.Streams;
            }
        };
        void Upload(RenderGraph& graph, const char* name, const BufferRef& dest, std::vector<Copy> copies)
        {
            if (copies.empty())
                return;
            std::vector<GraphUse>        uses {{graph.ImportBuffer(name, dest), GraphAccess::TransferWrite}};
            std::unordered_set<uint32_t> seen;
            for (auto& copy : copies)
            {
                auto id = graph.ImportBuffer(name, copy.Source);
                if (seen.insert(id.Index).second)
                    uses.push_back({id, GraphAccess::TransferRead});
            }
            graph.AddPass(name, GraphPassKind::Transfer, std::move(uses), [dest, copies = std::move(copies)](auto& c) {
                for (auto& copy : copies)
                    c.Commands.CopyBuffer(copy.Source, 0, dest, copy.Offset, copy.Source->GetDesc().Bytes);
            });
        }
    } // namespace ClusterDetail
    struct ClusterHistory
    {
        using BufferRef = ClusterDetail::BufferRef;
        ClusterDetail::Atlas                                                   Geometry;
        std::array<RenderHardware::Handle<RenderHardware::ComputePipeline>, 5> Pipelines;
        RenderHardware::Handle<RenderHardware::Sampler>                        Point;
        BufferRef              Table, State, Draws, Matrices, Transforms, Indices, Positions, Spheres, Args, Zero;
        std::vector<BufferRef> Pending;
        std::vector<ClusterDetail::Region> Regions;
        std::vector<ClusterDetail::Item>   Items;
        std::vector<size_t>                Dynamic;
        GpuMeshSource                      Fallback;
        uint32_t                           Count = 0, Pages = 0, Capacity = 0;
        size_t                             IndexCount = 0;
        uint64_t                           Scene = 0, Frame = 0, Key = 0;
        glm::uvec2                         Size {};
        glm::vec3                          Camera {};
        ClusterStatistics                  Latest;
        uint32_t                           Samples = 0, Cooldown = 0;
    };
    // Resume a saved visibility stream after intervening comparison frames on the same target.
    void ResumeClusterHistory(ViewTarget& target)
    {
        if (target.Clusters)
            target.Clusters->Frame = target.GetFrameNumber();
    }
    ClusterInspection InspectClusters(const ViewTarget& target)
    {
        if (auto& h = target.Clusters; h && !h->Cooldown)
            return {h->Draws, h->Indices, h->Items.size()};
        return {};
    }
    struct ClusterFrame
    {
        ClusterDetail::Params Params {};
        GraphBuffer Table, State, Draws, Matrices, Transforms, Indices, Positions, Spheres, Args, Atlas, Source;
    };
    static void AllocateWork(RenderGraph& graph, ClusterHistory& history, ClusterFrame& f,
                             const std::shared_ptr<RenderHardware::Device>& device, bool reset,
                             uint32_t samples, uint32_t capacity, size_t streamBytes, bool shadow = false)
    {
        using namespace RenderHardware;
        using namespace ClusterDetail;
        constexpr size_t header = 72;
        auto& p = f.Params;
        auto allocate  = [&](BufferRef& buffer, size_t size, BufferUsage usage, const char* name) {
            if (!buffer || buffer->GetDesc().Bytes < size)
                buffer = device->CreateBuffer({size, usage, MemoryUsage::DeviceLocal, name});
            return graph.ImportBuffer(name, buffer);
        };
        p.Jobs = uint32_t(history.Items.size());
        if (!history.Capacity)
            history.Capacity = capacity ? capacity : history.Count;
        p.Capacity   = (std::min)(history.Count, history.Capacity);
        p.Pages      = history.Count;
        p.Early      = p.Pages + 2 * history.Pages;
        p.Late       = p.Early + 2 * p.Capacity;
        p.Spill      = p.Late + 2 * p.Capacity;
        size_t bytes = header + 4ull * (p.Spill + 2ull * (history.Count - p.Capacity));
        if (!history.State || history.State->GetDesc().Bytes < bytes)
            reset = true;
        p.Flags = shadow ? 4 : !reset && samples == 1 ? 2 : 0;
        f.State = allocate(history.State,
                           bytes,
                           BufferUsage::Storage | BufferUsage::CopySource | BufferUsage::CopyDestination,
                           "Cluster work");
        f.Args  = allocate(history.Args, 48, BufferUsage::Indirect | BufferUsage::CopyDestination, "Cluster dispatch");
        f.Draws =
            allocate(history.Draws, 96ull * p.Jobs, BufferUsage::Storage | BufferUsage::Indirect | BufferUsage::CopySource, "Cluster draws");
        f.Matrices =
            allocate(history.Matrices, 128ull * p.Jobs, BufferUsage::Storage | BufferUsage::Vertex, "Cluster matrices");
        f.Transforms = allocate(history.Transforms, 80ull * p.Jobs, BufferUsage::Storage, "Cluster transforms");
        f.Spheres =
            allocate(history.Spheres, streamBytes ? 16ull * history.Count : 16, BufferUsage::Storage, "Cluster refit");
        f.Indices = allocate(
            history.Indices, 4ull * history.IndexCount, BufferUsage::Storage | BufferUsage::Index | BufferUsage::CopySource, "Cluster indices");
        if (!history.Zero)
        {
            uint32_t init[18] = {0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1};
            history.Zero      = device->CreateBuffer({header, BufferUsage::CopySource, MemoryUsage::Upload});
            history.Zero->Write(0, init, header);
        }
        Upload(graph, shadow ? "Shadow reset cluster counters" : "Reset cluster counters", history.State, {{history.Zero, 0}});
    }

    // Main and shadow views consume the same GD2 counters without waiting for the GPU.
    static ClusterStatistics ReadClusterCounters(const ClusterDetail::BufferRef& buffer, uint32_t* capacity = nullptr)
    {
        uint32_t w[18];
        auto raw = buffer->Read(0, sizeof(w));
        std::memcpy(w, raw.data(), sizeof(w));
        if (capacity && w[17])
            *capacity = (std::max)({*capacity, w[7], w[11]});
        return {w[12], w[13], w[14], w[15], uint64_t(w[7]) + w[11], w[16], w[17]};
    }

    void RenderFrame::PrepareClusters(RenderGraph& graph)
    {
        using namespace RenderHardware;
        using namespace ClusterDetail;
        if (ClusterMeshes.empty())
        {
            Output.Clusters.reset();
            return;
        }
        if (!Output.Clusters)
            Output.Clusters = std::make_shared<ClusterHistory>();
        auto& history = *Output.Clusters;
        auto  device  = GetDevice();
        Clusters      = std::make_shared<ClusterFrame>();
        auto& f       = *Clusters;
        auto& p       = f.Params;
        auto  camera  = View.Scene.sceneCamera.Position;
        auto  frame   = Output.GetFrameNumber();
        bool  reset   = View.CameraCut || history.Scene != World.GetIdentity() || history.Size != View.Viewport ||
                        glm::distance(history.Camera, camera) > 10.f || history.Frame + 1 != frame;
        if (history.Scene != World.GetIdentity())
            history.Geometry = {};
        // Eligibility alone does not describe the indirect command table. Camera batches
        // can change membership or split while the candidate meshes stay the same.
        const auto& batches = GetCameraBatches();
        for (auto b : batches.Depth)
        {
            const auto& batch = batches.Ordered.Groups[b];
            ClusterKey = (ClusterKey ^ batch.Count()) * 1099511628211ull;
            VisitCameraBatch(batch, [&](size_t i) { ClusterKey = (ClusterKey ^ i) * 1099511628211ull; });
        }
        if (reset || history.Key != ClusterKey || View.ClusterCulling != ClusterMode::Auto)
            history.Samples = history.Cooldown = 0;
        if (history.Cooldown && --history.Cooldown == 0)
            reset = true;
        if (reset)
        {
            history.Pending.clear();
            history.Latest = {};
        }
        history.Scene           = World.GetIdentity();
        history.Size            = View.Viewport;
        history.Camera          = camera;
        history.Frame           = frame;
        while (!history.Pending.empty() && history.Pending.front()->IsReadbackReady())
        {
            history.Latest = ReadClusterCounters(history.Pending.front(), &history.Capacity);
            if (View.ClusterCulling == ClusterMode::Auto && history.Samples < ClusterFeedbackSamples)
                ++history.Samples;
            history.Pending.erase(history.Pending.begin());
        }
        // The first pyramid starts empty. Sample only after both phases have warmed up.
        // In pooled views the existing instance path already removes whole objects.
        // Recheck low-occlusion views periodically, or immediately on cuts/topology changes.
        if (GpuCulling && history.Samples >= ClusterFeedbackSamples && !history.Cooldown &&
            history.Latest.Occluded * 4 < history.Latest.Drawn)
        {
            history.Cooldown = 60;
            history.Samples = 0;
            history.Pending.clear();
            history.Latest = {};
        }
        if (history.Cooldown)
        {
            Clusters.reset();
            return;
        }
        Stats.Clusters = history.Latest;
        auto allocate  = [&](BufferRef& buffer, size_t size, BufferUsage usage, const char* name) {
            if (!buffer || buffer->GetDesc().Bytes < size)
                buffer = device->CreateBuffer({size, usage, MemoryUsage::DeviceLocal, name});
            return graph.ImportBuffer(name, buffer);
        };
        auto&       atlas   = history.Geometry;
        auto&       items   = history.Items;
        f.Source            = CameraCullSource;
        if (f.Source == GraphBuffer {})
            f.Source = history.Fallback.Update(graph, *device, std::move(ClusterSource));
        // Build the LOD table only on a topology or material order change. The instance stage
        // reads transforms directly from the renderer's dirty-slot source.
        const bool rebuild =
            history.Key != ClusterKey || !history.Table || !atlas.Buffer || history.Regions.size() != View.Draws.size();
        if (rebuild)
        {
            history.Key   = ClusterKey;
            history.Count = history.Pages = 0;
            history.IndexCount            = 0;
            history.Regions.assign(View.Draws.size(), {});
            items.clear();
            history.Dynamic.clear();
            for (auto b : batches.Depth)
            {
                auto&    batch   = batches.Ordered.Groups[b];
                uint32_t ordinal = 0;
                VisitCameraBatch(batch, [&](size_t i) {
                    auto mesh = ClusterMeshes[i];
                    if (!mesh)
                        return;
                    auto&    d      = View.Draws[i];
                    auto     range  = mesh->MeshletRanges[size_t(d.Lod) * mesh->Sections.size() + d.Section];
                    uint32_t id     = uint32_t(items.size());
                    auto&    region = history.Regions[i];
                    region          = {id, batch.Count(), d.GpuCull};
                    Item j {};
                    j.Streams      = atlas.Add(*mesh);
                    j.Range        = {range.FirstIndex, range.IndexCount, history.Count, uint32_t(history.IndexCount)};
                    auto& geometry = GetCameraGeometry(i, *mesh);
                    j.Draw         = {uint32_t(i),
                                      geometry ? uint32_t(geometry->VertexOffset) : 0,
                                      d.GpuCull ? id : ordinal,
                                      uint32_t(!d.Render.DoubleSided && !mesh->Deformed)};
                    ++ordinal;
                    auto& bounds = mesh->Sections[d.Section].LocalBounds;
                    j.Section    = glm::vec4(0, 0, 0, -1);
                    if (!mesh->Deformed && bounds.IsValid())
                        j.Section = glm::vec4(bounds.Center(), glm::distance(bounds.Min, bounds.Max) * .50001f);
                    if (mesh->Deformed)
                        history.Dynamic.push_back(id);
                    items.push_back(j);
                    history.Count += range.IndexCount;
                    history.Pages += (range.IndexCount + 63) / 64;
                    history.IndexCount += mesh->IndexRange(d.Section, d.Lod).IndexCount;
                });
            }
            reset = true;
        }
        // Only depth participants have a region. Publish that same set to early depth,
        // main and both velocity passes, including when reusing the table.
        for (size_t i = 0; i < ClusterMeshes.size(); ++i)
            if (!history.Regions[i].Count)
                ClusterMeshes[i] = nullptr;
        if (items.empty())
        {
            Clusters.reset();
            return;
        }
        if (!atlas.Buffer || atlas.Buffer->GetDesc().Bytes < atlas.Bytes)
        {
            auto old = atlas.Buffer;
            atlas.Buffer.reset();
            if (old)
                atlas.Uploads.insert(atlas.Uploads.begin(), {old, 0});
        }
        f.Atlas = allocate(atlas.Buffer,
                           atlas.Bytes,
                           BufferUsage::Storage | BufferUsage::CopyDestination | BufferUsage::CopySource,
                           "Cluster geometry");
        Upload(graph, "Upload cluster geometry", atlas.Buffer, std::move(atlas.Uploads));
        atlas.Uploads.clear();
        FrameDeformation  deformation(graph, Assets(), *device);
        std::vector<Copy> streams;
        size_t            streamBytes = 0;
        bool              dirty       = rebuild;
        for (auto id : history.Dynamic)
        {
            auto&    j      = items[id];
            auto     i      = j.Draw.x;
            auto     mesh   = ClusterMeshes[i];
            auto     stream = mesh->Vertices;
            uint32_t stride = sizeof(MeshVertexData) / 4;
            auto&    draw   = View.Draws[i];
            if (mesh->Skin)
            {
                auto result =
                    deformation.Get(*mesh, Assets()->GetSkinningPalette(draw.SkinPose, mesh), draw.SkinPose, false);
                stream = result.Vertices;
                stride = result.Stride / 4;
            }
            glm::uvec4 skin(0, 0, 1, 0);
            if (stream && (uint32_t(stream->GetDesc().Usage) & uint32_t(BufferUsage::CopySource)))
            {
                skin = {uint32_t(streamBytes / 4), stride, 0, 0};
                streams.push_back({stream, streamBytes});
                streamBytes += stream->GetDesc().Bytes;
            }
            dirty |= j.Skin != skin;
            j.Skin = skin;
        }
        if (streamBytes)
        {
            f.Positions = allocate(history.Positions,
                                   streamBytes,
                                   BufferUsage::Storage | BufferUsage::CopyDestination,
                                   "Cluster positions");
            Upload(graph, "Gather deformed positions", history.Positions, std::move(streams));
        }
        if (dirty)
        {
            size_t bytes  = items.size() * sizeof(Item);
            history.Table = device->CreateBuffer({bytes, BufferUsage::Storage, MemoryUsage::Upload, "Cluster table"});
            history.Table->Write(0, items.data(), bytes);
        }
        f.Table          = graph.ImportBuffer("Cluster table", history.Table);
        p.ViewProjection = CameraCullProjection(true);
        p.Camera         = glm::vec4(camera, 1);
        if (View.Scene.sceneCamera.camera.GetProjectionMatrix()[3][3] != 0)
            p.Camera = glm::inverse(View.Scene.sceneCamera.viewMatrix) * glm::vec4(0, 0, -1, 0);
        AllocateWork(graph, history, f, device, reset, Samples, View.ClusterCapacity, streamBytes);
    }

    static void DispatchClusters(RenderGraph& graph, ClusterHistory& history, ClusterFrame f,
                                 std::shared_ptr<RenderHardware::Device> device, bool early, bool initialize,
                                 GraphTexture pyramid, bool shadow = false)
    {
        using namespace ClusterDetail;
        using namespace RenderHardware;
        auto  p       = f.Params;
        if (early)
            p.Flags |= 1;
        const auto dispatch = [&](unsigned kind, const char* name, std::vector<GraphBuffer> buffers, size_t arg = 0) {
            const bool            hiz      = kind == 1;
            auto&                 pipeline = history.Pipelines[kind];
            BindGroupLayoutDesc   desc {0, {}};
            std::vector<GraphUse> uses;
            for (uint32_t i = 0; i < buffers.size(); ++i)
            {
                bool writable = (i >= 1 && i <= 3) || (i == 5 && kind >= 2);
                desc.Entries.push_back({i, writable ? BindingType::StorageBuffer : BindingType::ReadOnlyStorageBuffer});
                uses.push_back({buffers[i], writable ? GraphAccess::StorageReadWrite : GraphAccess::StorageRead});
            }
            if (hiz)
            {
                desc.Entries.push_back({6, BindingType::CombinedTextureSampler});
                uses.push_back({pyramid, GraphAccess::SampledRead});
                if (!history.Point)
                {
                    SamplerDesc sampler;
                    sampler.Min = sampler.Mag = sampler.Mip = Filter::Nearest;
                    history.Point                           = device->CreateSampler(sampler);
                }
            }
            if (kind != 4)
                uses.push_back({f.Args, GraphAccess::IndirectRead});
            if (!pipeline)
            {
                const auto& shader = Shaders::ClusterCull(kind).Product();
                if (auto error = std::get_if<AssetError>(&shader))
                    throw std::runtime_error(error->Message);
                pipeline = device->CreateComputePipeline({device->CreateShader(std::get<ShaderData>(shader)),
                                                          {device->CreateBindGroupLayout(desc)},
                                                          sizeof(Params),
                                                          name});
            }
            graph.AddPass(shadow ? std::string("Shadow ") + name : name, GraphPassKind::Compute, std::move(uses), [=, point = history.Point](auto& c) {
                BindGroupDesc group {pipeline->GetDesc().GroupLayouts.front()};
                for (uint32_t j = 0; j < buffers.size(); ++j)
                {
                    auto buffer = c.Buffer(buffers[j]);
                    group.Entries.push_back({j, buffer, 0, buffer->GetDesc().Bytes});
                }
                if (hiz)
                    group.Entries.push_back({6, {}, 0, 0, c.Texture(pyramid), point});
                c.Commands.BindComputePipeline(pipeline);
                c.Commands.BindGroup(c.Device.CreateBindGroup(group));
                c.Commands.PushConstants(0, &p, sizeof(p));
                if (kind == 4)
                {
                    uint32_t groups = (p.Jobs + 63) / 64;
                    c.Commands.Dispatch((std::min)(65535u, groups), (groups + 65534) / 65535);
                }
                else
                    c.Commands.DispatchIndirect(c.Buffer(f.Args), arg);
            });
        };
        const auto publish = [&](size_t offset) {
            graph.AddPass(
                shadow ? "Shadow cluster dispatch counts" : "Cluster dispatch counts",
                GraphPassKind::Transfer,
                {{f.State, GraphAccess::TransferRead}, {f.Args, GraphAccess::TransferWrite}},
                [=](auto& c) { c.Commands.CopyBuffer(c.Buffer(f.State), offset, c.Buffer(f.Args), offset, 12); });
        };
        if (initialize)
        {
            dispatch(4, "Cluster instances", {f.Table, f.State, f.Draws, f.Transforms, f.Source, f.Matrices});
            publish(0);
            if (f.Positions != GraphBuffer {})
                dispatch(3,
                         "Cluster sphere refit",
                         {f.Table, f.State, f.Draws, f.Transforms, f.Atlas, f.Spheres, f.Positions});
        }
        bool hiz = !early && pyramid != GraphTexture(-1);
        dispatch(hiz ? 1 : 0,
                 hiz ? "Cluster Hi-Z" : "Cluster frustum",
                 {f.Table, f.State, f.Draws, f.Transforms, f.Atlas, f.Spheres});
        size_t offset = early ? 16 : 32;
        publish(offset);
        dispatch(2, "Cluster index expansion", {f.Table, f.State, f.Draws, f.Transforms, f.Atlas, f.Indices}, offset);
        if (!early)
        {
            auto readback =
                device->CreateBuffer({72, BufferUsage::CopyDestination, MemoryUsage::Readback, "Cluster counters"});
            history.Pending.push_back(readback);
            graph.AddPass(
                shadow ? "Shadow read cluster counters" : "Read cluster counters",
                GraphPassKind::Transfer,
                {{f.State, GraphAccess::TransferRead},
                 {graph.ImportBuffer("Cluster counters", readback), GraphAccess::TransferWrite}},
                [=](auto& c) { c.Commands.CopyBuffer(c.Buffer(f.State), 0, readback, 0, 72); },
                true);
        }
    }
    void RenderFrame::CullClusters(RenderGraph& graph, bool early)
    {
        if (Clusters)
            DispatchClusters(graph, *Output.Clusters, *Clusters, GetDevice(), early, early || Samples > 1, CameraCullDepth);
    }

    struct ShadowClusterStorage
    {
        ClusterHistory Work;
        struct Sample
        {
            uint64_t Frame;
            unsigned Kind;
            ClusterDetail::BufferRef Buffer;
            std::weak_ptr<uint32_t> LowSamples;
        };
        std::vector<Sample> Samples;
    };

    static auto& ShadowCounters(RenderFrame& frame, unsigned type)
    {
        auto& stats = frame.Stats;
        return type == 0 ? stats.Cascades : type == 1 ? stats.Spots : stats.PointFaces;
    }

    void PollShadowClusters(RenderFrame& frame, const std::shared_ptr<ShadowClusterStorage>& storage)
    {
        if (!storage)
            return;
        auto& queue = storage->Samples;
        uint64_t latest = 0;
        size_t consumed = 0;
        for (const auto& sample : queue)
        {
            if (!sample.Buffer->IsReadbackReady())
                break;
            if (sample.Frame != latest)
            {
                latest = sample.Frame;
                for (unsigned type = 0; type < 3; ++type)
                    ShadowCounters(frame, type).Counts = {};
            }
            const auto result = ReadClusterCounters(sample.Buffer);
            auto& counts = ShadowCounters(frame, sample.Kind).Counts;
            counts.Tested += result.Tested;
            counts.Frustum += result.Frustum;
            counts.Backface += result.Backface;
            counts.Drawn += result.Drawn;
            counts.Triangles += result.Triangles;
            // Old readbacks lose their owner when a light or caster changes.
            if (auto low = sample.LowSamples.lock(); low && *low < ClusterFeedbackSamples && result.Tested)
                *low = result.Frustum * 4 < result.Tested ? *low + 1 : 0;
            ++consumed;
        }
        queue.erase(queue.begin(), queue.begin() + consumed);
    }

    ShadowClusterDraw CullShadowClusters(RenderGraph& graph, RenderFrame& frame,
                                         std::shared_ptr<ShadowClusterStorage>& storage, GraphBuffer source,
                                         const std::vector<ShadowClusterInput>& inputs, glm::mat4 matrix, glm::vec4 eye,
                                         unsigned kind, std::vector<GraphUse>& uses, const std::shared_ptr<uint32_t>& lowSamples)
    {
        using namespace ClusterDetail;
        using namespace RenderHardware;
        if (!storage)
            storage = std::make_shared<ShadowClusterStorage>();
        auto& h = storage->Work;
        auto device = frame.GetDevice();
        auto serial = frame.Output.GetFrameNumber();
        // The graph orders each index/vertex/indirect consumer before reuse of the same scratch buffers.
        // Tables are immutable per submission since recording precedes execution.
        h.Items.clear();
        h.Pages = h.Count = h.Capacity = 0;
        h.IndexCount = 0;
        auto& atlas = h.Geometry;
        std::vector<Copy> positions;
        size_t positionBytes = 0;
        for (auto& input : inputs)
        {
            auto& mesh = *input.Mesh;
            auto range = mesh.MeshletRanges[input.Lod * mesh.Sections.size() + input.Section];
            Item item {};
            item.Streams = atlas.Add(mesh);
            item.Range = {range.FirstIndex, range.IndexCount, h.Count, uint32_t(h.IndexCount)};
            item.Draw = {input.Slot, input.VertexOffset, uint32_t(h.Items.size()), uint32_t(input.Cone && !mesh.Deformed)};
            item.Section = glm::vec4(0, 0, 0, -1);
            const auto& bounds = mesh.Sections[input.Section].LocalBounds;
            if (!mesh.Deformed && !input.Positions && bounds.IsValid())
                item.Section = glm::vec4(bounds.Center(), glm::distance(bounds.Min, bounds.Max) * .50001f);
            item.Skin.z = mesh.Deformed ? 1u : 0u;
            if (input.Positions)
            {
                item.Skin = {uint32_t(positionBytes / 4), input.Stride / 4, 0, 0};
                positions.push_back({input.Positions, positionBytes});
                positionBytes += input.Positions->GetDesc().Bytes;
            }
            h.Items.push_back(item);
            h.Count += range.IndexCount;
            h.Pages += (range.IndexCount + 63) / 64;
            h.IndexCount += mesh.IndexRange(input.Section, input.Lod).IndexCount;
        }
        if (!atlas.Buffer || atlas.Buffer->GetDesc().Bytes < atlas.Bytes)
        {
            if (atlas.Buffer)
                atlas.Uploads.insert(atlas.Uploads.begin(), {atlas.Buffer, 0});
            atlas.Buffer = device->CreateBuffer({atlas.Bytes, BufferUsage::Storage | BufferUsage::CopyDestination |
                                                  BufferUsage::CopySource, MemoryUsage::DeviceLocal, "Shadow cluster geometry"});
        }
        Upload(graph, "Upload shadow cluster geometry", atlas.Buffer, std::move(atlas.Uploads));
        atlas.Uploads.clear();
        auto size = h.Items.size() * sizeof(Item);
        h.Table = device->CreateBuffer({size, BufferUsage::Storage, MemoryUsage::Upload, "Shadow cluster table"});
        h.Table->Write(0, h.Items.data(), size);
        ClusterFrame f;
        f.Table = graph.ImportBuffer("Shadow cluster table", h.Table);
        f.Atlas = graph.ImportBuffer("Shadow cluster geometry", atlas.Buffer);
        f.Source = source;
        f.Params.ViewProjection = matrix;
        f.Params.Camera = eye;
        if (positionBytes)
        {
            if (!h.Positions || h.Positions->GetDesc().Bytes < positionBytes)
                h.Positions = device->CreateBuffer({positionBytes, BufferUsage::Storage | BufferUsage::CopyDestination,
                                                    MemoryUsage::DeviceLocal, "Shadow cluster positions"});
            f.Positions = graph.ImportBuffer("Shadow cluster positions", h.Positions);
            Upload(graph, "Shadow gather positions", h.Positions, std::move(positions));
        }
        AllocateWork(graph, h, f, device, true, 1, 0, positionBytes, true);
        DispatchClusters(graph, h, f, device, false, true, GraphTexture(-1), true);
        storage->Samples.push_back({serial, kind, std::move(h.Pending.back()), lowSamples});
        h.Pending.pop_back();
        ++ShadowCounters(frame, kind).Runs;
        ShadowCounters(frame, kind).Dispatches += positionBytes ? 4 : 3;
        uses.push_back({f.Draws, GraphAccess::IndirectRead});
        uses.push_back({f.Indices, GraphAccess::IndexRead});
        uses.push_back({f.Matrices, GraphAccess::VertexRead});
        return {{{h.Matrices, 0}, h.Draws, 0, 20, uint32_t(inputs.size()), 24}, h.Indices};
    }
    void RenderFrame::BindClusters(size_t index, MaterialPassData& data, bool velocity)
    {
        if (!Clusters || !ClusterMeshes[index])
            return;
        auto&       h = *Output.Clusters;
        const auto& r = h.Regions[index];
        if (!r.Count)
            return;
        size_t phase           = velocity ? 3 : ClusterEarly ? 1 : data.DepthPrepass ? 2 : 0;
        data.ClusterIndices    = h.Indices;
        data.IndirectArguments = h.Draws;
        data.IndirectOffset    = 24 * (phase * h.Items.size() + r.First);
        data.IndirectStride    = 24;
        data.IndirectCommands  = velocity ? 1 : r.Count;
        if (!velocity)
        {
            if (r.Gpu)
                data.Instances = {h.Matrices, 0};
            if (GetDevice()->GetIndirectCapabilities().DrawCount)
                data.IndirectCount = data.IndirectOffset + 20;
        }
    }
    void RenderFrame::UseClusters(std::vector<GraphUse>& uses)
    {
        if (!Clusters)
            return;
        uses.push_back({Clusters->Draws, GraphAccess::IndirectRead});
        uses.push_back({Clusters->Indices, GraphAccess::IndexRead});
        uses.push_back({Clusters->Matrices, GraphAccess::VertexRead});
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::ClusterCull {5, [](unsigned i) -> Shaders::Source {
                                                    using namespace ClusterDetail;
                                                    const unsigned kind   = i;
                                                    const bool     hiz    = i == 1;
                                                    auto           source = std::string("#version 450\n") +
                                                                            (hiz       ? "#define HIZ\n" :
                                                                             kind == 4 ? "#define INSTANCE\n" :
                                                                                         "") +
                                                                            Common +
                                                                            (kind == 4 ? "" :
                                                                             kind == 3 ? Refit :
                                                                             kind == 2 ? Expand :
                                                                                         Cull);

                                                    return {"Cluster culling", {}, {}, std::move(source)};
                                                }};
#endif

} // namespace Kans
