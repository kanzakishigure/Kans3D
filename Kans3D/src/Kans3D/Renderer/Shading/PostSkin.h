#pragma once
#include "DeformerContract.h"
#include "FrameDeformation.h"

namespace Kans
{
    inline constexpr char DeformerKernel[] = R"(
layout(set=1,binding=5) uniform sampler2D maskMap;
vec3 read3(uint k){return vec3(src[k],src[k+1],src[k+2]);}
vec3 bind3(uint k){return vec3(rest[k],rest[k+1],rest[k+2]);}
vec3 work3(uint k){return vec3(tmp[k],tmp[k+1],tmp[k+2]);}
void put(uint k,vec3 v){dst[k]=v.x;dst[k+1]=v.y;dst[k+2]=v.z;}
vec3 unit(vec3 v,vec3 fallback){return dot(v,v)>1e-16?normalize(v):fallback;}
mat3 basis(vec3 t,vec3 n){
    t=unit(t-n*dot(t,n),unit(cross(n,abs(n.y)<.9?vec3(0,1,0):vec3(1,0,0)),vec3(1,0,0)));
    return mat3(t,cross(n,t),n);
}
void main(){
    uint i=gl_GlobalInvocationID.x;
    if(i>=count)return;
    uint k=i*16;
    if(operation==-1){
        for(uint j=0;j<16;++j) dst[k+j]=rest[k+j];
        put(k,read3(i*13));put(k+3,read3(i*13+3));put(k+12,read3(i*13+6));
        dst[k+15]=src[i*13+9];return;
    }
    vec3 p=read3(k),n=read3(k+3);
    // Jacobi iteration on both surfaces, including unmasked neighbours.
    if(operation==4 || operation==5){
        vec3 a=vec3(0),b=vec3(0);
        for(uint j=adj[i];j<adj[i+1];j+=2){
            uint v=adj[j]*16;
            float weight=uintBitsToFloat(adj[j+1]);
            a+=weight*(operation==4?read3(v):work3(v));
            b+=weight*(operation==4?bind3(v):work3(v+3));
        }
        float f=.5;
        if(adj[i]==adj[i+1]){put(k,p);put(k+3,bind3(k));return;}
        put(k,.5*(operation==4?p:work3(k))+f*a);
        put(k+3,.5*(operation==4?bind3(k):work3(k+3))+f*b);return;
    }
    for(uint j=0;j<16;++j) dst[k+j]=src[k+j];
    float mask=maskChannel<0||maskChannel>=4?1:clamp(src[k+8+maskChannel],0,1);
    if(maskChannel>=4) mask=clamp(textureLod(maskMap,vec2(src[k+6],src[k+7]),0.)[maskChannel-4],0.,1.);
    if(maskChannel==-2) mask=0;
    if(operation==6){put(k+8,vec3(mask));dst[k+11]=1;return;}
    float w=mask*shape.w;
    if(w==0)return;
    if(operation==7){
        // Oriented incident triangles. Cross products already include twice the face area.
        vec3 sum=vec3(0);
        for(uint j=adj[i];j<adj[i+1];j+=2)
            sum+=cross(read3(adj[j]*16)-p,read3(adj[j+1]*16)-p);
        vec3 normal=unit(sum,n);
        put(k+3,normal);
        put(k+12,basis(read3(k+12),normal)[0]);
        return;
    }
    mat3 frame=basis(read3(k+12),n);
    vec3 delta=vec3(0);
    if(operation==0){
        delta=n*offsetAmount.w;
        if(space==1)delta=frame*vec3(0,0,offsetAmount.w);
        if(space==2)delta=mat3(entity)*unit(transpose(mat3(entity))*n,n)*offsetAmount.w;
    }else if(operation==1){
        vec3 local=(inverse(entity)*vec4(p,1)).xyz-offsetAmount.xyz;
        vec3 radial=local-vec3(0,clamp(local.y,-shape.y,shape.y),0);
        float r=length(radial);
        if(r>=shape.x+shape.z)return;
        float shoulder=shape.z>0?shape.z*.25*(1-smoothstep(0.,shape.z,abs(r-shape.x))):0;
        delta=mat3(entity)*unit(radial,vec3(1,0,0))*(max(0.,shape.x-r)+shoulder);
    }else if(operation==2){
        vec3 detail=bind3(k)-work3(k+3);
        mat3 original=basis(bind3(k+12),bind3(k+3));
        delta=work3(k)-p+frame*(transpose(original)*detail);
    }else if(operation==3){
        delta=work3(k);
        if(space==1){frame[1]*=src[k+15];delta=frame*delta;}
        if(space==2)delta=mat3(entity)*delta;
        vec3 dn=work3(k+3);
        if(any(notEqual(dn,vec3(0))))put(k+3,unit(n+w*dn,n));
    }
    put(k,p+w*delta);
}
)";
    struct PostSkinCache
    {
        using Buffer   = RenderHardware::Handle<RenderHardware::Buffer>;
        using Pipeline = RenderHardware::Handle<RenderHardware::ComputePipeline>;
        Buffer                                                             Rest, Adjacency, Faces;
        RenderHardware::Handle<RenderHardware::Sampler>                    MaskSampler;
        Pipeline                                                           Builtin;
        std::map<AssetID, std::pair<Ref<const ShaderDataAsset>, Pipeline>> Custom;
        std::vector<std::shared_ptr<FrameUniforms>>                        Pool;
        GpuMesh                                                            Result;
        struct Params
        {
            glm::mat4 Entity {1};
            glm::vec4 OffsetAmount {}, Shape {};
            uint32_t  Count;
            int       Mask = -1, Space = 0, Operation = -1;
        };
        static_assert(sizeof(Params) == 112);

        const GpuMesh* Run(RenderAssetCache& assets, AssetManager& manager, const DynamicVertexStream& stream)
        {
            using namespace RenderHardware;
            const auto& post = *stream.Post;
            auto        mesh = assets.GetMesh(post.Source);
            if (!mesh || !mesh->Vertices || mesh->VertexCount != stream.Data.Vertices.size())
                return nullptr;
            auto&  device = *mesh->Device;
            Params params;
            params.Count          = mesh->VertexCount;
            const size_t bytes    = size_t(params.Count) * sizeof(MeshVertexData);
            auto         pipeline = [&](const ShaderData& data, bool builtin = false) {
                BindGroupLayoutDesc layout {1};
                for (uint32_t j = 0; j < 4; ++j)
                    layout.Entries.push_back({j, BindingType::ReadOnlyStorageBuffer});
                layout.Entries.push_back({4, BindingType::StorageBuffer});
                if (builtin)
                    layout.Entries.push_back({5, BindingType::CombinedTextureSampler});
                return device.CreateComputePipeline(
                    {device.CreateShader(data), {device.CreateBindGroupLayout(layout)}, sizeof(Params), "Post skin"});
            };
            if (!Builtin)
            {
                const auto& shader =
                    GetInternalComputeShaderData("Post skin", std::string(DeformerContract) + DeformerKernel);
                if (auto error = std::get_if<AssetError>(&shader))
                    throw std::runtime_error(error->Message);
                Builtin = pipeline(std::get<ShaderData>(shader), true);
                SamplerDesc sampler;
                sampler.U = sampler.V = AddressMode::ClampToEdge;
                sampler.MaxLod        = 0;
                MaskSampler           = device.CreateSampler(sampler);
                Rest                  = device.CreateBuffer({bytes, BufferUsage::Storage, MemoryUsage::Upload});
                Rest->Write(0, stream.Data.Vertices.data(), bytes);
                // Rest-pose cotangents avoid directional bias from the diagonals of triangulated quads.
                std::vector<std::map<uint32_t, float>> rings(params.Count);
                auto                                   point = [&](uint32_t i) {
                    const auto& p = stream.Data.Vertices.at(i).Position;
                    return glm::vec3(p[0], p[1], p[2]);
                };
                const auto& indices = stream.Data.Indices;
                for (size_t j = 0; j + 2 < indices.size(); j += 3)
                    for (unsigned a = 0; a < 3; ++a)
                    {
                        auto  x = indices[j + a], y = indices[j + (a + 1) % 3], z = indices[j + (a + 2) % 3];
                        auto  u = point(x) - point(z), v = point(y) - point(z);
                        float area = glm::length(glm::cross(u, v));
                        if (area <= 1e-12f)
                            continue;
                        float cotangent = glm::dot(u, v) / area;
                        rings[x][y] += cotangent;
                        rings[y][x] += cotangent;
                    }
                std::vector<uint32_t> csr(params.Count + 1);
                for (uint32_t j = 0; j < params.Count; ++j)
                {
                    csr[j]      = uint32_t(csr.size());
                    float total = 0;
                    for (auto [index, w] : rings[j])
                        total += std::max(w, 0.f);
                    for (auto [index, w] : rings[j])
                        if (w > 0)
                        {
                            csr.push_back(index);
                            csr.push_back(glm::floatBitsToUint(w / total));
                        }
                }
                csr[params.Count] = uint32_t(csr.size());
                Adjacency         = device.CreateBuffer({csr.size() * 4, BufferUsage::Storage, MemoryUsage::Upload});
                Adjacency->Write(0, csr.data(), csr.size() * 4);
            }
            if (!Faces && std::any_of(post.Settings.Stack.begin(), post.Settings.Stack.end(), [](const auto& d) {
                    return d.RebuildNormals();
                }))
            {
                const auto&           indices = stream.Data.Indices;
                std::vector<uint32_t> offsets(params.Count + 1);
                for (auto i : indices)
                    offsets.at(i + 1) += 2;
                offsets[0] = params.Count + 1;
                for (uint32_t i = 0; i < params.Count; ++i)
                    offsets[i + 1] += offsets[i];
                auto faces = offsets;
                faces.resize(offsets.back());
                for (size_t j = 0; j + 2 < indices.size(); j += 3)
                    for (unsigned a = 0; a < 3; ++a)
                    {
                        auto& pos    = offsets[indices[j + a]];
                        faces[pos++] = indices[j + (a + 1) % 3];
                        faces[pos++] = indices[j + (a + 2) % 3];
                    }
                Faces = device.CreateBuffer({faces.size() * 4, BufferUsage::Storage, MemoryUsage::Upload});
                Faces->Write(0, faces.data(), faces.size() * 4);
            }
            auto textureFor = [&](const std::optional<AssetID>& id) -> Handle<RenderHardware::Texture> {
                if (!id || !id->IsValid())
                    return {};
                auto image = assets.GetTextureResource(*id);
                return image && image->GetDesc().Dimension == TextureDimension::Texture2D ? image : nullptr;
            };
            Handle<RenderHardware::Texture> mask;
            auto                            selectMask = [&](const Deformer& d) {
                mask        = textureFor(d.MaskTexture);
                params.Mask = !d.MaskTexture ? d.Mask : mask ? 4 + std::max(0, d.Mask) : -2;
            };
            RenderGraph      graph;
            FrameDeformation deformation(graph, &assets, device);
            auto             lease = FrameUniforms::Acquire(Pool);
            auto             usage = BufferUsage::Storage | BufferUsage::Vertex | BufferUsage::CopySource;
            if (device.GetRayTracingCapabilities().AccelerationStructures)
                usage = usage | BufferUsage::AccelerationStructureInput;
            auto dispatch = [&](int operation, Pipeline program, Buffer input, Buffer scratch) {
                params.Operation = operation;
                auto output =
                    lease->AcquireBuffer(device, {bytes, usage, MemoryUsage::DeviceLocal, "Post skin vertices"});
                BindGroupDesc         group {program->GetDesc().GroupLayouts.front()};
                std::vector<GraphUse> uses;
                uint32_t              slot = 0;
                for (auto& buffer : {input, Rest, operation == 7 ? Faces : Adjacency, scratch, output})
                {
                    auto id = graph.ImportBuffer("Deformer stream", buffer);
                    if (std::none_of(uses.begin(), uses.end(), [&](auto u) { return u.Texture == id.Index; }))
                        uses.emplace_back(id, slot == 4 ? GraphAccess::StorageWrite : GraphAccess::StorageRead);
                    group.Entries.push_back({slot++, buffer, 0, buffer->GetDesc().Bytes});
                }
                if (program == Builtin)
                    group.Entries.push_back({5, {}, 0, 0, mask ? mask : assets.GetWhiteAO(), MaskSampler});
                graph.AddPass("Post skin",
                              GraphPassKind::Compute,
                              std::move(uses),
                              [lease, program, bindings = lease->Group(device, group), params](auto& c) {
                                  c.Commands.Retain(lease);
                                  c.Commands.BindComputePipeline(program);
                                  c.Commands.BindGroup(bindings);
                                  c.Commands.PushConstants(0, &params, sizeof(params));
                                  c.Commands.Dispatch((params.Count + 63) / 64, 1, 1);
                              });
                return output;
            };
            Buffer current = Rest;
            if (post.Source.Stream)
            {
                current =
                    lease->AcquireBuffer(device, {bytes, BufferUsage::Storage, MemoryUsage::Upload, "Cache input"});
                current->Write(0, post.Source.Stream->Data.Vertices.data(), bytes);
            }
            else if (mesh->Skin)
            {
                auto        palette  = assets.GetSkinningPalette(post.Pose, mesh);
                const auto& settings = post.Settings;
                unsigned    variant  = !palette || !mesh->HasSkeletonSkin || settings.Mode == SkinningMode::Linear ? 0 :
                                       settings.Mode == SkinningMode::DQS ? 1 :
                                                                            2 + settings.BlendChannel;
                if (palette)
                {
                    auto blend = variant >= 2 ? textureFor(settings.BlendTexture) : nullptr;
                    if (variant >= 2 && settings.BlendTexture)
                        variant = blend ? variant + 4 : 0;
                    auto skinned = deformation.Get(*mesh, palette, post.Pose, true, variant, blend, MaskSampler);
                    if (!skinned.Vertices)
                        return nullptr;
                    current = dispatch(-1, Builtin, skinned.Vertices, Rest);
                }
            }
            for (size_t j = 0; j < post.Settings.Stack.size(); ++j)
            {
                const auto& d = post.Settings.Stack[j];
                if (!d.Enabled || d.Weight <= 0)
                    continue;
                params.Entity = post.Entities.at(j);
                selectMask(d);
                params.Space        = int(d.Space);
                params.OffsetAmount = glm::vec4(d.Offset, d.Amount);
                params.Shape        = {d.Radius, d.HalfLength, d.Falloff, d.Weight};
                Buffer scratch      = Rest;
                if (d.Type == DeformerType::DeltaMush)
                {
                    scratch = dispatch(4, Builtin, current, scratch);
                    for (int iteration = 1; iteration < 4; ++iteration)
                        scratch = dispatch(5, Builtin, current, scratch);
                }
                if (d.Type == DeformerType::Custom)
                {
                    if (!d.Shader.IsValid())
                        continue;
                    auto  status = manager.Request<ShaderDataAsset>(d.Shader);
                    auto& last   = Custom[d.Shader];
                    if (status.IsReady() && last.first != status.Asset)
                    {
                        const auto& data = status.Asset->GetData();
                        if (ValidDeformerShader(data))
                            last = {status.Asset, pipeline(data)};
                    }
                    if (!last.second)
                        continue;
                    scratch = dispatch(3, last.second, current, scratch);
                }
                current = dispatch(int(d.Type), Builtin, current, scratch);
                if (d.RebuildNormals())
                    current = dispatch(7, Builtin, current, Rest);
            }
            if (post.Preview >= 0 && size_t(post.Preview) < post.Settings.Stack.size())
            {
                selectMask(post.Settings.Stack[post.Preview]);
                current = dispatch(6, Builtin, current, Rest);
            }
            if (current == Rest)
                return mesh;
            auto finalId = graph.ImportBuffer("Post skin output", current);
            graph.AddPass("Publish vertices", {{finalId, GraphAccess::VertexRead}}, [](auto&) {}, true);
            graph.Compile();
            graph.ExecuteImportedPrefix(device);
            lease->End();
            Result.Deformed = true;
            Result.Meshlets = mesh->Meshlets;
            Result.MeshletVertices = mesh->MeshletVertices;
            Result.MicroIndices = mesh->MicroIndices;
            Result.MeshletBounds = mesh->MeshletBounds;
            Result.MeshletRanges = mesh->MeshletRanges;
            Result.MeshletCount = mesh->MeshletCount;
            Result.Device        = mesh->Device;
            Result.Vertices      = Buffer(lease, current.get());
            Result.Indices       = mesh->Indices;
            Result.Sections      = mesh->Sections;
            Result.VertexCount   = mesh->VertexCount;
            Result.IndexCount    = mesh->IndexCount;
            Result.MaterialSlots = mesh->MaterialSlots;
            Result.LocalBounds   = stream.Data.LocalBounds;
            Result.UvSpan        = mesh->UvSpan;
            return &Result;
        }
    };
} // namespace Kans
