#include "kspch.h"
#include "RenderAssetCache.h"
#include <chrono>
#include <numeric>
#include <type_traits>
#include <unordered_set>
#include <glm/gtc/type_ptr.hpp>
#include "Kans3D/Asset/Runtime/MaterialBindings.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "Kans3D/Renderer/Resource/GpuBuildError.h"
#include "Kans3D/Renderer/Shading/Pipeline/MeshInstances.h"
#include "Kans3D/Renderer/Shading/Deformation/PostSkin.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFault.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Entity.h"

namespace Kans
{
    RenderHardware::Handle<RenderHardware::Texture> RenderAssetCache::GetEmptyVolume()
    {
        if (!m_EmptyVolume)
        {
            RenderHardware::TextureDesc desc;
            desc.Dimension = RenderHardware::TextureDimension::Texture3D;
            desc.Width = desc.Height = 1;
            desc.PixelFormat = RenderHardware::Format::RGBA8Unorm;
            desc.Usage = RenderHardware::TextureUsage::Sampled;
            m_EmptyVolume = GetDevice()->CreateTexture(desc);
        }
        return m_EmptyVolume;
    }
    RenderHardware::Handle<RenderHardware::Texture> RenderAssetCache::GetWhiteAO()
    {
        if (!m_WhiteAO)
        {
            RenderHardware::TextureDesc d;
            d.PixelFormat = RenderHardware::Format::RGBA8Unorm;
            d.Usage       = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::CopyDestination;
            const uint32_t white = 0xffffffff;
            m_WhiteAO            = GetDevice()->CreateTexture(d);
            auto buffer          = GetDevice()->CreateBuffer(
                {4, RenderHardware::BufferUsage::CopySource, RenderHardware::MemoryUsage::Upload});
            buffer->Write(0, &white, 4);
            auto commands = GetDevice()->CreateCommandList();
            commands->CopyBufferToTexture(buffer, 0, m_WhiteAO);
            GetDevice()->Submit(commands);
        }
        return m_WhiteAO;
    }

    namespace
    {
        GpuMesh MeshMetadata(const MeshData& data, std::shared_ptr<RenderHardware::Device> device)
        {
            GpuMesh mesh;
            mesh.Device           = std::move(device);
            mesh.Deformed = data.IsDeformed();
            mesh.MeshletCount = uint32_t(data.Meshlets.Records.size());
            mesh.MeshletRanges = data.Meshlets.Ranges;
            mesh.VertexCount      = uint32_t(data.Vertices.size());
            mesh.IndexCount       = uint32_t(data.Indices.size());
            mesh.LocalBounds      = data.LocalBounds;
            const auto density    = data.UvDensity >= 0.f ? data.UvDensity : ComputeMeshUvDensity(data);
            mesh.UvSpan =
                mesh.LocalBounds.IsValid() ? density * glm::length(mesh.LocalBounds.Max - mesh.LocalBounds.Min) : 0.f;
            mesh.Sections         = data.Sections;
            uint32_t offset       = mesh.IndexCount;
            for (const auto& source : data.Lods)
            {
                GpuMesh::Lod lod {{}, source.ScreenSize};
                lod.Sections.reserve(source.SectionCounts.size());
                for (auto count : source.SectionCounts)
                {
                    lod.Sections.push_back({offset, count});
                    offset += count;
                }
                mesh.Lods.push_back(std::move(lod));
            }
            mesh.MaterialSlots    = data.MaterialSlots;
            mesh.Material         = data.Material;
            mesh.AuthoredMaterial = data.AuthoredMaterial;
            mesh.HasSkeletonSkin  = !data.Skin.empty();
            return mesh;
        }

        std::vector<float>
        UploadNormalLines(const GpuMesh& mesh, const MeshData& data, const std::vector<MeshVertexData>& vertices)
        {
            using namespace RenderHardware;
            // Two endpoints per indexed vertex preserve the legacy per-triangle normal lines.
            std::vector<float> lines(data.Indices.size() * 14);
            size_t             cursor = 0;
            for (uint32_t index : data.Indices)
                for (float end : {0.0f, 1.0f})
                {
                    const auto& v = vertices[index];
                    for (auto value : v.Position)
                        lines[cursor++] = value;
                    for (auto value : v.Normal)
                        lines[cursor++] = value;
                    lines[cursor++] = end;
                }
            auto buffer = mesh.Device->CreateBuffer(
                {lines.size() * sizeof(float), BufferUsage::Vertex, MemoryUsage::Upload, {}, true});
            buffer->Write(0, lines.data(), lines.size() * sizeof(float));
            mesh.NormalLines = std::move(buffer);
            return lines;
        }

        size_t MeshIndexStreamSize(const MeshData& data)
        {
            size_t total = data.Indices.size();
            for (const auto& lod : data.Lods)
                total += lod.Indices.size();
            return total;
        }

        void WriteMeshIndices(RenderHardware::Buffer& buffer, size_t offset, const MeshData& data)
        {
            const auto write = [&](const auto& indices) {
                const size_t bytes = indices.size() * sizeof(uint32_t);
                buffer.Write(offset, indices.data(), bytes);
                offset += bytes;
            };
            write(data.Indices);
            for (const auto& lod : data.Lods)
                write(lod.Indices);
        }

        template<class Upload>
        void UploadClusters(const GpuMesh& mesh, const MeshletData& data, Upload upload)
        {
            if (mesh.Meshlets || data.Records.empty())
                return;
            using RenderHardware::BufferUsage;
            // Byte offsets remain packed. Only pad the final storage word for uint loads.
            std::vector<uint32_t> words((data.Triangles.size() + 3) / 4);
            std::memcpy(words.data(), data.Triangles.data(), data.Triangles.size());
            mesh.MeshletVertices = upload(data.Vertices, BufferUsage::Storage | BufferUsage::CopySource);
            mesh.MicroIndices = upload(words, BufferUsage::Storage | BufferUsage::CopySource);
            mesh.MeshletBounds = upload(data.Bounds, BufferUsage::Storage | BufferUsage::CopySource);
            mesh.Meshlets = upload(data.Records, BufferUsage::Storage | BufferUsage::CopySource);
        }

        void UploadMeshStreams(const GpuMesh&                           mesh,
                               const MeshData&                          data,
                               const std::vector<MeshVertexData>&       vertices,
                               const std::vector<std::array<float, 3>>& smooth)
        {
            using namespace RenderHardware;
            std::vector<InitialUpload> copies;
            const auto                 allocate = [&](size_t bytes, BufferUsage usage) {
                if (!mesh.UseTransferUpload)
                {
                    auto buffer = mesh.Device->CreateBuffer({bytes, usage, MemoryUsage::Upload, {}, true});
                    return std::make_pair(buffer, buffer);
                }
                auto staging = mesh.Device->CreateBuffer({bytes, BufferUsage::CopySource, MemoryUsage::Upload});
                auto target  = mesh.Device->CreateBuffer(
                    {bytes, usage | BufferUsage::CopyDestination, MemoryUsage::DeviceLocal, {}, true});
                copies.push_back({staging, target, {}, {}});
                return std::make_pair(std::move(staging), std::move(target));
            };
            const auto upload = [&](const auto& stream, BufferUsage usage) {
                const auto bytes       = stream.size() * sizeof(stream[0]);
                auto [staging, target] = allocate(bytes, usage);
                staging->Write(0, stream.data(), bytes);
                return target;
            };
            // A failed transfer must not leave meshlets referencing copies that were never submitted.
            GpuMesh clusters;
            if (!mesh.Meshlets)
                UploadClusters(clusters, data.Meshlets, upload);
            const auto vertexUsage = BufferUsage::Vertex | BufferUsage::Storage | BufferUsage::CopySource;
            auto       vertexBuffer  = upload(vertices, vertexUsage);
            auto [indexStaging, indexBuffer] =
                allocate(MeshIndexStreamSize(data) * sizeof(uint32_t), BufferUsage::Index);
            WriteMeshIndices(*indexStaging, 0, data);
            auto       smoothBuffer  = data.HasSmoothNormals() ? upload(smooth, vertexUsage) : nullptr;
            if (!copies.empty())
                SubmitVulkanInitialUploads(*mesh.Device, copies);
            if (clusters.Meshlets)
            {
                mesh.MeshletVertices = std::move(clusters.MeshletVertices);
                mesh.MicroIndices    = std::move(clusters.MicroIndices);
                mesh.MeshletBounds   = std::move(clusters.MeshletBounds);
                mesh.Meshlets        = std::move(clusters.Meshlets);
            }
            mesh.Vertices      = std::move(vertexBuffer);
            mesh.Indices       = std::move(indexBuffer);
            mesh.SmoothNormals = std::move(smoothBuffer);
        }
    } // namespace

    void GpuMesh::UploadMeshlets(const MeshletData& data) const
    {
        MeshletRanges = data.Ranges;
        MeshletCount = uint32_t(data.Records.size());
        UploadClusters(*this, data, [&](const auto& stream, RenderHardware::BufferUsage usage) {
            const auto bytes = stream.size() * sizeof(stream[0]);
            auto buffer = Device->CreateBuffer({bytes, usage, RenderHardware::MemoryUsage::Upload, {}, true});
            buffer->Write(0, stream.data(), bytes);
            return buffer;
        });
    }

    bool GpuMesh::EnsureBuffers(bool normalLines) const
    {
        if (!DeferredSource || (Vertices && (!normalLines || NormalLines)))
            return true;
        if (BufferError && BufferError->Code != AssetErrorCode::ResourceUnavailable)
            return false;
        const auto& data = DeferredSource->GetData();
        try
        {
            if (!Vertices)
                UploadMeshStreams(*this, data, data.Vertices, data.SmoothNormals);
            if (normalLines && !NormalLines)
                UploadNormalLines(*this, data, data.Vertices);
            BufferError.reset();
            return true;
        }
        catch (const std::exception& error)
        {
            auto failure = GpuBuildError(error);
            if ((!BufferError || BufferError->Code != failure.Code) && Log::GetCoreLogger())
                CORE_ERROR("Mesh {}: {}", DeferredSource->assetID.ToString(), failure.Message);
            BufferError = std::move(failure);
            return false;
        }
    }

    bool GpuMesh::HasSmoothNormals() const
    {
        return SmoothNormals || (DeferredSource && DeferredSource->GetData().HasSmoothNormals());
    }

    std::shared_ptr<const void> GpuMesh::GeometryIdentity() const
    {
        if (DeferredSource)
            return DeferredSource;
        return Vertices;
    }

    static std::variant<GpuMesh, AssetError>
    UploadMeshImpl(const MeshData& data, std::shared_ptr<RenderHardware::Device> device, bool writable)
    {
        KANS_PROFILE_SCOPE("Complete and upload mesh asset");
        auto valid = ValidateMeshData(data);
        if (auto* error = std::get_if<AssetError>(&valid))
            return *error;
        if (!device)
        {
            if (RenderHardware::GetBackend() == RenderHardware::Backend::None)
                return AssetError {AssetErrorCode::NotImplemented, "Mesh upload is unavailable for this backend"};
            try
            {
                device = RenderHardware::GetSharedDevice();
            }
            catch (const std::exception& e)
            {
                return AssetError {AssetErrorCode::InvalidArgument, e.what()};
            }
        }
        std::vector<MeshVertexData> canonical;
        const auto*                 vertices = &data.Vertices;
        if (!data.Skin.empty())
        {
            canonical               = data.Vertices;
            const auto transform    = data.SkinBindTransform;
            const auto normalMatrix = glm::transpose(glm::inverse(glm::mat3(transform)));
            for (auto& vertex : canonical)
            {
                const auto p = transform * glm::vec4(vertex.Position[0], vertex.Position[1], vertex.Position[2], 1);
                const auto n =
                    glm::normalize(normalMatrix * glm::vec3(vertex.Normal[0], vertex.Normal[1], vertex.Normal[2]));
                const auto t    = glm::normalize(glm::mat3(transform) *
                                                 glm::vec3(vertex.Tangent[0], vertex.Tangent[1], vertex.Tangent[2]));
                vertex.Position = {p.x, p.y, p.z};
                vertex.Normal   = {n.x, n.y, n.z};
                vertex.Tangent  = {
                    t.x, t.y, t.z, vertex.Tangent[3] * (glm::determinant(glm::mat3(transform)) < 0 ? -1.f : 1.f)};
            }
            vertices = &canonical;
        }
        static_assert(sizeof(MeshVertexData) == 64 && std::is_standard_layout_v<MeshVertexData>);
        auto                        mesh = MeshMetadata(data, device);
        if (data.Meshlets.Records.empty())
            mesh.UploadMeshlets(BuildMeshlets(data));
        std::vector<MeshSkinVertex> morphSkin;
        const auto*                 skinStream = &data.Skin;
        if (data.Skin.empty() && !data.MorphTargets.empty())
        {
            morphSkin.resize(data.Vertices.size());
            skinStream = &morphSkin;
        }
        if (!data.MorphTargets.empty())
        {
            KANS_PROFILE_SCOPE("Upload mesh morph targets");
            // Word 0 points to the debug-normal corner map. Each key has five words:
            // count, indices, positions, optional normals, optional tangents (absolute word offsets).
            // Indices stay integer; stream values are IEEE float bits, avoiding std430 vec3 padding.
            std::vector<uint32_t> sparse(1 + data.MorphTargets.size() * 5, 0);
            const auto            transform    = glm::mat3(data.SkinBindTransform);
            const auto            normalMatrix = glm::transpose(glm::inverse(transform));
            const auto            nonzero      = [](const auto& v) { return v[0] != 0 || v[1] != 0 || v[2] != 0; };
            auto                  append       = [&](glm::vec3 value) {
                for (int c = 0; c < 3; ++c)
                {
                    uint32_t bits;
                    std::memcpy(&bits, &value[c], sizeof(bits));
                    sparse.push_back(bits);
                }
            };
            for (size_t t = 0; t < data.MorphTargets.size(); ++t)
            {
                const auto& target = data.MorphTargets[t];
                mesh.MorphTargets.push_back({target.Name, target.DefaultWeight});
                size_t count   = 0;
                bool   normals = false, tangents = false;
                for (const auto& d : target.Deltas)
                {
                    count += nonzero(d.Position) || nonzero(d.Normal) || nonzero(d.Tangent);
                    normals |= nonzero(d.Normal);
                    tangents |= nonzero(d.Tangent);
                }
                const size_t descriptor = 1 + t * 5;
                sparse[descriptor]      = uint32_t(count);
                sparse[descriptor + 1]  = uint32_t(sparse.size());
                for (const auto& d : target.Deltas)
                    if (nonzero(d.Position) || nonzero(d.Normal) || nonzero(d.Tangent))
                        sparse.push_back(d.Vertex);
                for (int stream = 0; stream < 3; ++stream)
                {
                    if ((stream == 1 && !normals) || (stream == 2 && !tangents))
                        continue;
                    sparse[descriptor + 2 + stream] = uint32_t(sparse.size());
                    for (const auto& d : target.Deltas)
                    {
                        if (!nonzero(d.Position) && !nonzero(d.Normal) && !nonzero(d.Tangent))
                            continue;
                        const auto& raw   = stream == 0 ? d.Position : stream == 1 ? d.Normal : d.Tangent;
                        auto        value = glm::vec3(raw[0], raw[1], raw[2]);
                        if (!data.Skin.empty())
                        {
                            const auto& v = data.Vertices[d.Vertex];
                            if (stream == 0)
                                value = transform * value;
                            else if (stream == 1)
                                value = normalMatrix * value /
                                        std::max(glm::length(normalMatrix *
                                                             glm::vec3(v.Normal[0], v.Normal[1], v.Normal[2])),
                                                 1e-20f);
                            else
                                value = transform * value /
                                        std::max(glm::length(transform *
                                                             glm::vec3(v.Tangent[0], v.Tangent[1], v.Tangent[2])),
                                                 1e-20f);
                        }
                        append(value);
                    }
                }
            }
            // Two debug-normal endpoints share the original indexed corner's source vertex.
            sparse[0] = uint32_t(sparse.size());
            sparse.insert(sparse.end(), data.Indices.begin(), data.Indices.end());
            mesh.MorphDeltas = device->CreateBuffer({sparse.size() * sizeof(uint32_t),
                                                     RenderHardware::BufferUsage::Storage,
                                                     RenderHardware::MemoryUsage::Upload});
            mesh.MorphDeltas->Write(0, sparse.data(), sparse.size() * sizeof(uint32_t));
        }
        const auto*                       smooth = &data.SmoothNormals;
        std::vector<std::array<float, 3>> canonicalSmooth;
        if (data.HasSmoothNormals() && !data.Skin.empty())
        {
            canonicalSmooth         = data.SmoothNormals;
            const auto normalMatrix = glm::transpose(glm::inverse(glm::mat3(data.SkinBindTransform)));
            for (auto& n : canonicalSmooth)
            {
                const auto transformed = glm::normalize(normalMatrix * glm::vec3(n[0], n[1], n[2]));
                n                      = {transformed.x, transformed.y, transformed.z};
            }
            smooth                 = &canonicalSmooth;
            mesh.BindSmoothNormals = device->CreateBuffer({smooth->size() * sizeof((*smooth)[0]),
                                                           RenderHardware::BufferUsage::Vertex,
                                                           RenderHardware::MemoryUsage::Upload});
            mesh.BindSmoothNormals->Write(0, data.SmoothNormals.data(), smooth->size() * sizeof((*smooth)[0]));
        }
        // Meshlet traversal is spatial, so large immutable vertex streams must tolerate
        // random fetches without going back across the host bus on discrete GPUs.
        mesh.UseTransferUpload = !writable && !mesh.Deformed && vertices->size() * sizeof(MeshVertexData) >= 1024 * 1024 &&
                                 RenderHardware::GetBackend() == RenderHardware::Backend::Vulkan;
        UploadMeshStreams(mesh, data, *vertices, *smooth);
        auto lines = UploadNormalLines(mesh, data, *vertices);
        if (!skinStream->empty())
        {
            mesh.BindVertices = device->CreateBuffer({data.Vertices.size() * sizeof(MeshVertexData),
                                                      RenderHardware::BufferUsage::Vertex,
                                                      RenderHardware::MemoryUsage::Upload});
            mesh.BindVertices->Write(0, data.Vertices.data(), data.Vertices.size() * sizeof(MeshVertexData));
            size_t cursor = 0;
            for (uint32_t index : data.Indices)
                for (float end : {0.0f, 1.0f})
                {
                    const auto& v = data.Vertices[index];
                    for (auto value : v.Position)
                        lines[cursor++] = value;
                    for (auto value : v.Normal)
                        lines[cursor++] = value;
                    lines[cursor++] = end;
                }
            mesh.BindNormalLines = device->CreateBuffer({lines.size() * sizeof(float),
                                                         RenderHardware::BufferUsage::Vertex,
                                                         RenderHardware::MemoryUsage::Upload});
            mesh.BindNormalLines->Write(0, lines.data(), lines.size() * sizeof(float));
            mesh.Skin =
                device->CreateBuffer({skinStream->size() * sizeof(MeshSkinVertex),
                                      RenderHardware::BufferUsage::Vertex | RenderHardware::BufferUsage::Storage,
                                      RenderHardware::MemoryUsage::Upload});
            mesh.Skin->Write(0, skinStream->data(), skinStream->size() * sizeof(MeshSkinVertex));
            std::vector<MeshSkinVertex> normalSkin;
            normalSkin.reserve(data.Indices.size() * 2);
            for (auto index : data.Indices)
            {
                normalSkin.push_back((*skinStream)[index]);
                normalSkin.push_back((*skinStream)[index]);
            }
            mesh.NormalSkin = device->CreateBuffer({normalSkin.size() * sizeof(MeshSkinVertex),
                                                    RenderHardware::BufferUsage::Vertex,
                                                    RenderHardware::MemoryUsage::Upload});
            mesh.NormalSkin->Write(0, normalSkin.data(), normalSkin.size() * sizeof(MeshSkinVertex));
            mesh.VertexBindings.push_back({1, 32, false});
            mesh.Attributes.push_back({5, 1, 0, RenderHardware::VertexFormat::Uint4});
            mesh.Attributes.push_back({6, 1, 16, RenderHardware::VertexFormat::Float4});
            // Without an animator the scene still supplies the source node transform. Cancel the canonical
            // mesh-to-model upload transform when applying default morphs through the skin variant.
            const auto fallback =
                !data.Skin.empty() && !data.MorphTargets.empty() ? glm::inverse(data.SkinBindTransform) : glm::mat4(1);
            std::vector<glm::mat4> identity(std::max(size_t(1), data.JointBounds.size()), fallback);
            mesh.RestPaletteData.assign(identity.size(),
                                        data.Skin.empty() ? glm::mat4(1) : glm::inverse(data.SkinBindTransform));
            if (!data.MorphTargets.empty())
            {
                const auto joints = identity.size();
                size_t     active = 0;
                for (size_t t = 0; t < mesh.MorphTargets.size(); ++t)
                    if (mesh.MorphTargets[t].DefaultWeight != 0)
                    {
                        glm::mat4 item(0);
                        item[0] = glm::vec4(mesh.MorphTargets[t].DefaultWeight, float(t), 0, 0);
                        identity.push_back(item);
                        ++active;
                    }
                glm::mat4 header(0);
                header[0] =
                    glm::vec4(float(joints), float(active), float(mesh.VertexCount), float(mesh.MorphTargets.size()));
                header[3][3] = -2718;
                identity.push_back(header);
            }
            mesh.BindPalette = device->CreateBuffer({identity.size() * sizeof(glm::mat4),
                                                     RenderHardware::BufferUsage::Storage,
                                                     RenderHardware::MemoryUsage::Upload});
            mesh.BindPalette->Write(0, identity.data(), identity.size() * sizeof(glm::mat4));
            mesh.BindPaletteData = identity;
        }
        return mesh;
    }

    std::variant<GpuMesh, AssetError> UploadMesh(const MeshData& data, std::shared_ptr<RenderHardware::Device> device)
    {
        return UploadMeshImpl(data, std::move(device), false);
    }

    const std::vector<glm::mat4>& RenderAssetCache::GetSkinningPaletteData(const Ref<const SkinningPose>& pose,
                                                                           const GpuMesh*                 mesh)
    {
        auto palette = GetSkinningPalette(pose, mesh);
        if (!palette)
            return mesh->RestPaletteData;
        if (!pose || pose->Palette.empty())
            return mesh->BindPaletteData;
        return m_Palettes.at({pose.get(), mesh->MorphTargets.empty() ? nullptr : mesh}).Packed;
    }

    RenderHardware::Handle<RenderHardware::Buffer>
    RenderAssetCache::GetSkinningPalette(const Ref<const SkinningPose>& pose, const GpuMesh* mesh)
    {
        if (mesh && !mesh->Skin)
            return {};
        if (!pose || pose->Palette.empty())
        {
            bool active = false;
            if (mesh)
                for (const auto& t : mesh->MorphTargets)
                    active |= t.DefaultWeight != 0;
            return mesh && active ? mesh->BindPalette : RenderHardware::Handle<RenderHardware::Buffer>();
        }
        // Preserve A1 palette sharing for meshes without morph data.
        if (mesh && mesh->MorphTargets.empty())
            mesh = nullptr;
        auto& entry = m_Palettes[{pose.get(), mesh}];
        if (entry.Source.lock() != pose || (mesh && entry.MeshSource.lock() != mesh->Vertices))
        {
            entry        = {};
            entry.Source = pose;
            if (mesh)
                entry.MeshSource = mesh->Vertices;
            if (mesh)
            {
                // Catalog topology is immutable for a prepared instance. Bind names once, never in the frame loop.
                entry.ShapeIndices.assign(mesh->MorphTargets.size(), -1);
                for (size_t t = 0; t < mesh->MorphTargets.size(); ++t)
                    for (size_t k = 0; k < pose->ShapeKeys.size(); ++k)
                        if (pose->ShapeKeys[k].Name == mesh->MorphTargets[t].Name)
                        {
                            entry.ShapeIndices[t] = int32_t(k);
                            break;
                        }
            }
            entry.Pool.reserve(4);
        }
        entry.Frame = m_Frame;
        if (entry.Version == pose->Version && (!mesh || entry.MorphWeights == pose->MorphWeights) && (entry.Current || !entry.Packed.empty()))
            return entry.Current;
        entry.Current.reset();
        entry.Packed = pose->Palette;
        if (mesh)
            entry.MorphWeights = pose->MorphWeights;
        if (mesh && !mesh->MorphTargets.empty())
        {
            const auto joints = entry.Packed.size();
            size_t     active = 0;
            entry.Packed.reserve(joints + mesh->MorphTargets.size() + 1);
            for (size_t t = 0; t < mesh->MorphTargets.size(); ++t)
            {
                float      weight = mesh->MorphTargets[t].DefaultWeight;
                const auto key    = entry.ShapeIndices[t];
                if (key >= 0 && size_t(key) < pose->MorphWeights.size())
                    weight = pose->MorphWeights[key];
                if (weight == 0 || !std::isfinite(weight))
                    continue;
                glm::mat4 item(0);
                item[0] = glm::vec4(weight, float(t), 0, 0);
                entry.Packed.push_back(item);
                ++active;
            }
            if (active == 0 && !mesh->HasSkeletonSkin)
            {
                entry.Version = pose->Version;
                return {};
            }
            glm::mat4 header(0);
            header[0] =
                glm::vec4(float(joints), float(active), float(mesh->VertexCount), float(mesh->MorphTargets.size()));
            header[3][3] = -2718;
            entry.Packed.resize(joints + mesh->MorphTargets.size(), glm::mat4(0));
            entry.Packed.push_back(header);
        }
        // Allocate capacity for all targets once; active counts may change without reallocating.
        const size_t bytes =
            (pose->Palette.size() + (mesh && !mesh->MorphTargets.empty() ? mesh->MorphTargets.size() + 1 : 0)) *
            sizeof(glm::mat4);
        for (const auto& buffer : entry.Pool)
            if (buffer.use_count() == 1 && buffer->GetDesc().Bytes == bytes)
            {
                entry.Current = buffer;
                break;
            }
        if (!entry.Current)
        {
            entry.Current = GetDevice()->CreateBuffer(
                {bytes, RenderHardware::BufferUsage::Storage, RenderHardware::MemoryUsage::Upload});
            entry.Pool.push_back(entry.Current);
        }
        entry.Current->Write(0, entry.Packed.data(), bytes);
        entry.Version = pose->Version;
        return entry.Current;
    }

    std::variant<ModelInstances, AssetError> FlattenModel(const ModelData& data)
    {
        const size_t           count = data.Nodes.size();
        std::vector<glm::mat4> world(count);
        // 0 = unvisited, 1 = in progress, 2 = done.
        std::vector<uint8_t> state(count, 0);
        std::vector<size_t>  chain;
        for (size_t start = 0; start < count; ++start)
        {
            // Walk up to the first resolved ancestor, then resolve back down.
            for (int64_t node = static_cast<int64_t>(start); node >= 0; node = data.Nodes[node].Parent)
            {
                if (static_cast<size_t>(node) >= count || state[node] == 1)
                    return AssetError {AssetErrorCode::InvalidData, "Model node hierarchy is not a tree"};
                if (state[node] == 2)
                    break;
                state[node] = 1;
                chain.push_back(static_cast<size_t>(node));
            }
            for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            {
                const auto& node = data.Nodes[*it];
                // LocalTransform is row-major; glm matrices are column-major.
                const glm::mat4 local = glm::transpose(glm::make_mat4(node.LocalTransform.data()));
                world[*it]            = node.Parent < 0 ? local : world[node.Parent] * local;
                state[*it]            = 2;
            }
            chain.clear();
        }
        ModelInstances result;
        for (size_t i = 0; i < count; ++i)
            for (AssetID mesh : data.Nodes[i].Meshes)
            {
                bool mapped = false;
                for (const auto& identity : data.SectionIdentities)
                    if (identity.Mesh == mesh)
                    {
                        result.Instances.push_back({mesh, world[i], identity.Section, identity.OldMesh});
                        mapped = true;
                    }
                if (!mapped)
                    result.Instances.push_back({mesh, world[i], 0, {}, true});
            }
        return result;
    }

    GpuMaterial MakeGpuMaterial(const MaterialData& data)
    {
        GpuMaterial material;
        material.Shader = IsStandardShader(data.Shader) || !data.Bindings ? StandardShaderID() : data.Shader;
        return material;
    }

    static std::variant<GpuMaterialBindings, AssetError>
    MakeGpuMaterialBindings(const MaterialData&                       material,
                            const std::vector<ShaderStageReflection>& reflection,
                            ShaderDomain                              domain,
                            std::shared_ptr<RenderHardware::Device>   device)
    {
        KANS_PROFILE_SCOPE("Reflect material bindings");
        if (!material.Bindings)
            return AssetError {AssetErrorCode::InvalidArgument, "Material has no Shader bindings"};
        auto packed = PackMaterialUniforms(material, reflection, *material.Bindings, 64 * 1024 * 1024, domain);
        if (auto* error = std::get_if<AssetError>(&packed))
            return std::move(*error);
        GpuMaterialBindings bindings;
        bindings.Shader = material.Shader;
        bindings.Render = material.Render;
        bindings.DisabledPasses = material.DisabledPasses;
        for (const auto& block : std::get<std::vector<MaterialUniformBlock>>(packed))
            bindings.Blocks.emplace_back(block.Binding,
                                         GpuUniformBuffer(block.Bytes.size(), block.Bytes.data(), device));
        bindings.Defaults = std::move(std::get<std::vector<MaterialUniformBlock>>(packed));
        const auto reflected = MaterialShaderResources(reflection);
        for (const auto& resource : reflected)
            for (const auto& member : resource.Members)
                if (member.Type == ShaderUniformType::Float && member.Columns == 1 && member.ArrayCount == 1 &&
                    (member.Components >= 1 && member.Components <= 4))
                    for (size_t i = 0; i < bindings.Defaults.size(); ++i)
                        if (bindings.Defaults[i].Binding == resource.Binding)
                            bindings.ParameterSlots.push_back(
                                {member.Name, i, size_t(member.Offset), member.Components});
        for (const auto& texture : material.Bindings->Textures)
            bindings.Textures.emplace_back(texture.Binding, material.Textures[texture.TextureIndex].Texture);
        return bindings;
    }

    std::variant<GpuMaterialBindings, AssetError>
    MakeGpuMaterialBindings(const MaterialData&                     material,
                            const ShaderData&                       shader,
                            std::shared_ptr<RenderHardware::Device> device)
    {
        auto reflection = InspectShaderProgram(shader.Code);
        if (const auto* error = std::get_if<AssetError>(&reflection))
            return *error;
        return MakeGpuMaterialBindings(
            material, std::get<std::vector<ShaderStageReflection>>(reflection), shader.Domain, std::move(device));
    }

    uint8_t GpuMaterialBindings::StandardFeatures(const InstanceMaterialParameters* drivers) const
    {
        uint8_t features = 0;
        for (const auto& slot : ParameterSlots)
        {
            float value[4] {};
            std::memcpy(value, Defaults[slot.Block].Bytes.data() + slot.Offset, slot.Components * sizeof(float));
            features |= StandardParameterFeature(slot.Name, value);
        }
        if (drivers)
            for (const auto& driver : *drivers)
                features |= StandardParameterFeature(driver.Parameter);
        return features;
    }

    bool GpuMaterialBindings::UsesTransmission() const
    {
        for (const auto& slot : ParameterSlots)
            if (slot.Name == "TransmissionEnabled")
            {
                float value;
                std::memcpy(&value, Defaults[slot.Block].Bytes.data() + slot.Offset, sizeof(value));
                return value >= .5f;
            }
        return false;
    }

    // Standard appends height, detail and puddle after the original eight
    // samplers. Keep all descriptors valid, but only import possible reads.
    bool GpuMaterialBindings::UsesSurfaceMaps() const
    {
        if (!IsStandardShader(Shader))
            return true;
        unsigned found = 0;
        for (const auto& slot : ParameterSlots)
            if (slot.Name == "HeightScale" || slot.Name == "DetailNormalStrength" || slot.Name == "Wetness")
            {
                float value;
                std::memcpy(&value, Defaults[slot.Block].Bytes.data() + slot.Offset, sizeof(value));
                if (value > 0)
                    return true;
                ++found;
            }
        return found != 3;
    }

    const GpuMaterialBindings*
    RenderAssetCache::GetInstanceMaterialBindings(const GpuMaterialBindings&                   base,
                                                  const Ref<const InstanceMaterialParameters>& parameters)
    {
        if (!parameters || base.Blocks.empty())
            return &base;
        bool any = false;
        for (const auto& slot : base.ParameterSlots)
            for (const auto& value : *parameters)
                any |=
                    value.Resolved && (value.RuntimeOverride || slot.Components >= 3) && value.Parameter == slot.Name;
        if (!any)
            return &base;
        const auto baseBuffer = base.Blocks.front().second.Resource();
        auto&      entry      = m_InstanceBindings[{parameters.get(), baseBuffer.get()}];
        if (entry.Source.lock() != parameters || entry.Base.lock() != baseBuffer)
        {
            entry         = {};
            entry.Source  = parameters;
            entry.Base    = baseBuffer;
            entry.Scratch = base.Defaults;
        }
        entry.LastUsedFrame = m_Frame;
        for (size_t i = 0; i < entry.Scratch.size(); ++i)
            std::memcpy(entry.Scratch[i].Bytes.data(), base.Defaults[i].Bytes.data(), base.Defaults[i].Bytes.size());
        for (const auto& slot : base.ParameterSlots)
            for (const auto& value : *parameters)
                if (value.Resolved && (value.RuntimeOverride || slot.Components >= 3) && value.Parameter == slot.Name)
                    std::memcpy(entry.Scratch[slot.Block].Bytes.data() + slot.Offset,
                                value.Value.data(),
                                slot.Components * sizeof(float));
        // Identical bytes are immutable and can be shared by all passes, even while in flight.
        for (const auto& candidate : entry.Pool)
            if (candidate->Textures == base.Textures && candidate->Defaults.size() == entry.Scratch.size() &&
                std::equal(entry.Scratch.begin(),
                           entry.Scratch.end(),
                           candidate->Defaults.begin(),
                           [](const auto& a, const auto& b) { return a.Bytes == b.Bytes; }))
            {
                candidate->SnapshotFrame = m_Frame;
                return candidate.get();
            }
        GpuMaterialBindings* result = nullptr;
        for (auto& candidate : entry.Pool)
        {
            auto& retired = candidate->RetiredGroups;
            retired.erase(std::remove_if(retired.begin(), retired.end(), [](const auto& g) { return g.expired(); }),
                          retired.end());
            // A descriptor published this frame is never rewritten, including after synchronous
            // command retirement. BeginFrame waits for GPU completion before advancing m_Frame;
            // descriptor ownership also protects commands not submitted at that boundary.
            const bool biasedAvailable =
                std::all_of(candidate->BiasedGroups.begin(), candidate->BiasedGroups.end(), [&](const auto& item) {
                    return !item.second.Group ||
                           (candidate->SnapshotFrame != m_Frame && item.second.Group.use_count() == 1);
                });
            if (retired.empty() && biasedAvailable &&
                (!candidate->Group || (candidate->SnapshotFrame != m_Frame && candidate->Group.use_count() == 1)))
            {
                result = candidate.get();
                break;
            }
        }
        if (!result)
        {
            // Keep one unbound staging slot at first use. CPU-only parameter edits can then
            // reuse it without allocating, while the published snapshot remains immutable.
            const size_t count = entry.Pool.empty() ? 2 : 1;
            for (size_t n = 0; n < count; ++n)
            {
                auto instance            = CreateScope<GpuMaterialBindings>();
                instance->Shader         = base.Shader;
                instance->Render         = base.Render;
                instance->DisabledPasses = base.DisabledPasses;
                instance->Textures       = base.Textures;
                instance->Defaults       = base.Defaults;
                instance->ParameterSlots = base.ParameterSlots;
                for (const auto& block : base.Defaults)
                    instance->Blocks.emplace_back(
                        block.Binding, GpuUniformBuffer(block.Bytes.size(), block.Bytes.data(), GetDevice()));
                if (!result)
                    result = instance.get();
                entry.Pool.push_back(std::move(instance));
            }
        }
        result->Textures = base.Textures;
        for (size_t i = 0; i < entry.Scratch.size(); ++i)
        {
            const auto& bytes = entry.Scratch[i].Bytes;
            result->Blocks[i].second.Update(bytes.data(), bytes.size());
            std::memcpy(result->Defaults[i].Bytes.data(), bytes.data(), bytes.size());
        }
        result->SnapshotFrame = m_Frame;
        return result;
    }

    template<typename T, typename Resource, typename Build>
    Resource*
    RenderAssetCache::Resolve(std::unordered_map<AssetID, Entry<T, Resource>>& entries, AssetID id, Build&& build)
    {
        if (!id.IsValid())
            return nullptr;
        auto& entry         = entries[id];
        entry.LastUsedFrame = m_Frame;
        auto status         = m_Assets.Request<T>(id);
        if (status.State == AssetLoadState::Ready && status.Asset != entry.Source && status.Asset != entry.FailedSource)
        {
            ++entry.BuildAttempts;
            auto built = TryGpuBuild([&] {
                if constexpr (std::is_invocable_v<Build, const Ref<const T>&>)
                    return build(status.Asset);
                else
                    return build(*status.Asset);
            });
            if (auto* error = std::get_if<AssetError>(&built))
            {
                if (error->Code != AssetErrorCode::ResourceUnavailable && error->Code != AssetErrorCode::NotFound)
                    entry.FailedSource = status.Asset;
                status.Error = std::move(*error);
            }
            else
            {
                auto next = CreateScope<Resource>(std::get<Resource>(std::move(built)));
                if constexpr (std::is_same_v<T, MeshAsset>)
                    if (id.IsRuntime() && status.Asset->Revision && entry.Value && entry.Value->Vertices &&
                        entry.Value->Vertices != next->Vertices && entry.Value->VertexCount == next->VertexCount &&
                        entry.Value->IndexCount == next->IndexCount)
                    {
                        entry.Value->DeferredSource.reset();
                        entry.Retired.push_back(std::move(entry.Value));
                    }
                entry.Value  = std::move(next);
                entry.Source = status.Asset;
                entry.FailedSource.reset();
                entry.ReportedError.reset();
            }
        }
        if (status.Error && (!entry.ReportedError || entry.ReportedError->Code != status.Error->Code ||
                             entry.ReportedError->Message != status.Error->Message))
        {
            if (Log::GetCoreLogger())
                CORE_ERROR("Asset {}: {}", id.ToString(), status.Error->Message);
            entry.ReportedError = status.Error;
        }
        if (id.IsRuntime() && !status.IsReady())
        {
            if constexpr (std::is_same_v<T, MeshAsset>)
                entry.Retired.clear();
            entry.Value.reset();
            entry.Source.reset();
        }
        if (status.IsReady() && entry.ReportedError)
            m_Assets.RecordLoadIssue(id, T::GetStaticType(), entry.ReportedError);
        return entry.Value.get();
    }

    const ModelInstances* RenderAssetCache::GetModel(AssetID id)
    {
        if (auto product = m_Assets.GetRegistry()->Find(id, m_Assets.GetTarget());
            product && product->Metadata.Type == AssetType::Prefab)
        {
            auto& entry         = m_Models[id];
            entry.LastUsedFrame = m_Frame;
            auto status         = m_Assets.Request<AuthoredPrefabAsset>(id);
            if (!status.IsReady() || entry.Source == status.Asset->GetData().Hierarchy)
                return entry.Value.get();
            const auto revision = m_Assets.GetChangeRevision();
            if (entry.FailedSource == status.Asset->GetData().Hierarchy && entry.FailedRevision == revision)
                return entry.Value.get();
            entry.FailedSource   = status.Asset->GetData().Hierarchy;
            entry.FailedRevision = revision;
            ++entry.BuildAttempts;
            Scene preview;
            preview.InstantiatePrefab(id);
            preview.UpdatePrefabs(m_Assets);
            if (!preview.GetLoadState().IsReady())
                return entry.Value.get();
            auto result = CreateScope<ModelInstances>();
            for (auto entity : preview.GetMeshEntities())
                if (entity.HasComponent<MeshComponent>())
                {
                    const auto& mesh = entity.GetComponent<MeshComponent>();
                    if (mesh.Visible)
                        result->Instances.push_back({mesh.Mesh,
                                                     preview.GetWorldTransform(entity),
                                                     mesh.Section.value_or(0),
                                                     {},
                                                     !mesh.Section});
                }
            entry.Source = status.Asset->GetData().Hierarchy;
            entry.Value  = std::move(result);
            return entry.Value.get();
        }
        return Resolve(m_Models, id, [](const ModelAsset& asset) { return FlattenModel(asset.GetMeshData()); });
    }

    const GpuMesh* RenderAssetCache::GetMesh(const MeshKey& id, bool requireBuffers)
    {
        if (id.Stream)
        {
            auto& e = m_Streams[id.Stream.get()];
            if (e.Source.lock() != id.Stream)
            {
                e        = {};
                e.Source = id.Stream;
            }
            if (e.Version == id.Stream->Version)
                return e.Current;
            if (id.Stream->Post)
            {
                if (!e.Post)
                    e.Post = std::make_shared<PostSkinCache>();
                const auto* result = e.Post->Run(*this, m_Assets, *id.Stream);
                if (result == &e.Post->Result)
                {
                    e.Current = &e.Post->Result;
                    e.Version = id.Stream->Version;
                }
                return result;
            }
            const auto& d = id.Stream->Data;
            auto*       previous = e.Current;
            e.Current            = nullptr;
            for (auto& mesh : e.Pool)
                if (mesh->VertexCount == d.Vertices.size() && mesh->IndexCount == d.Indices.size() &&
                    mesh->Vertices.use_count() == 1 && mesh->Indices.use_count() == 1 &&
                    bool(mesh->SmoothNormals) == d.HasSmoothNormals() &&
                    (!mesh->SmoothNormals || mesh->SmoothNormals.use_count() == 1) &&
                    mesh->NormalLines.use_count() == 1)
                {
                    e.Current = mesh.get();
                    break;
                }
            if (!e.Current)
            {
                // A growing trail can have a different length every frame. Retire
                // obsolete sizes once no command references their buffers.
                e.Pool.erase(std::remove_if(e.Pool.begin(),
                                            e.Pool.end(),
                                            [&](const auto& candidate) {
                                                return candidate.get() != previous &&
                                                       candidate->Vertices.use_count() == 1 &&
                                                       candidate->Indices.use_count() == 1 &&
                                                       candidate->NormalLines.use_count() == 1 &&
                                                       (candidate->VertexCount != d.Vertices.size() ||
                                                        candidate->IndexCount != d.Indices.size());
                                            }),
                             e.Pool.end());
                auto built = TryGpuBuild([&] { return UploadMeshImpl(d, GetDevice(), true); });
                if (auto error = std::get_if<AssetError>(&built))
                {
                    if (Log::GetCoreLogger())
                        CORE_ERROR("Cloth stream upload: {}", error->Message);
                    if (error->Code != AssetErrorCode::ResourceUnavailable)
                        e.Version = id.Stream->Version;
                    e.Current = previous;
                    return previous;
                }
                e.Pool.push_back(CreateScope<GpuMesh>(std::get<GpuMesh>(std::move(built))));
                e.Current = e.Pool.back().get();
            }
            else
            {
                e.Current->Indices->Write(0, d.Indices.data(), d.Indices.size() * sizeof(uint32_t));
                e.Current->Vertices->Write(0, d.Vertices.data(), d.Vertices.size() * sizeof(MeshVertexData));
                if (e.Current->SmoothNormals)
                    e.Current->SmoothNormals->Write(
                        0, d.SmoothNormals.data(), d.SmoothNormals.size() * sizeof(d.SmoothNormals[0]));
                e.Lines.resize(d.Indices.size() * 14);
                size_t cursor = 0;
                for (auto index : d.Indices)
                    for (float end : {0.f, 1.f})
                    {
                        const auto& v = d.Vertices[index];
                        for (float x : v.Position)
                            e.Lines[cursor++] = x;
                        for (float x : v.Normal)
                            e.Lines[cursor++] = x;
                        e.Lines[cursor++] = end;
                    }
                e.Current->NormalLines->Write(0, e.Lines.data(), e.Lines.size() * sizeof(float));
            }
            e.Current->Deformed = true;
            e.Current->LocalBounds = d.LocalBounds;
            e.Current->Sections.resize(id.Stream->Section + 1);
            e.Current->Sections[id.Stream->Section] = d.Sections[0];
            if (id.Stream->Section && !e.Current->MeshletRanges.empty())
            {
                const MeshIndexRange range {0,e.Current->MeshletCount};
                e.Current->MeshletRanges.assign(id.Stream->Section + 1, {});
                e.Current->MeshletRanges[id.Stream->Section] = range;
            }
            e.Version                               = id.Stream->Version;
            return e.Current;
        }
        if (!id.Runtime)
        {
            if (id.Asset.IsRuntime())
            {
                auto& entry   = m_Meshes[id.Asset];
                auto  current = m_Assets.GetLoaded<MeshAsset>(id.Asset);
                auto* prior   = entry.Value.get();
                if (current && current != entry.Source && current->Revision && prior && entry.Source)
                {
                    const auto& data    = current->GetGeometry();
                    auto        matches = [&](const GpuMesh& mesh) {
                        return mesh.VertexCount == data.Vertices.size() && mesh.IndexCount == data.Indices.size() &&
                               bool(mesh.SmoothNormals) == data.HasSmoothNormals() &&
                               bool(mesh.UV1) == !current->UV1.empty();
                    };
                    auto available = [](const GpuMesh& mesh) {
                        return mesh.Vertices.use_count() == 1 && mesh.Indices.use_count() == 1 &&
                               mesh.Vertices->GetDesc().Memory == RenderHardware::MemoryUsage::Upload &&
                               mesh.UV1.use_count() <= 1 && mesh.SmoothNormals.use_count() <= 1;
                    };
                    // The renderer may still be recording or executing an older revision.
                    // Retain only compatible streams and never write a referenced buffer.
                    auto& retired = entry.Retired;
                    retired.erase(std::remove_if(retired.begin(),
                                                 retired.end(),
                                                 [&](const auto& mesh) { return !matches(*mesh); }),
                                  retired.end());
                    bool consecutive = true;
                    if (!available(*prior) || !matches(*prior))
                        for (auto& candidate : retired)
                            if (available(*candidate))
                            {
                                entry.Value.swap(candidate);
                                candidate->DeferredSource.reset();
                                prior       = entry.Value.get();
                                consecutive = false;
                                break;
                            }
                    if (matches(*prior) && available(*prior))
                    {
                        const bool patch =
                            consecutive && current->ChangedCount && entry.Source->Revision + 1 == current->Revision;
                        size_t first = patch ? current->FirstChanged : 0;
                        size_t count = patch ? current->ChangedCount : data.Vertices.size();
                        prior->Vertices->Write(first * sizeof(MeshVertexData),
                                               data.Vertices.data() + first,
                                               count * sizeof(MeshVertexData));
                        if (!patch)
                        {
                            WriteMeshIndices(*prior->Indices, 0, data);
                            if (prior->UV1)
                                prior->UV1->Write(0, current->UV1.data(), current->UV1.size() * sizeof(glm::vec2));
                            if (prior->SmoothNormals)
                                prior->SmoothNormals->Write(0,
                                                            data.SmoothNormals.data(),
                                                            data.SmoothNormals.size() * sizeof(data.SmoothNormals[0]));
                        }
                        prior->NormalLines.reset();
                        prior->LocalBounds   = data.LocalBounds;
                        prior->Sections      = data.Sections;
                        prior->MaterialSlots = data.MaterialSlots;
                        prior->UvSpan =
                            ComputeMeshUvDensity(data) * glm::length(data.LocalBounds.Max - data.LocalBounds.Min);
                        prior->DeferredSource = current;
                        entry.Source          = current;
                        entry.ReportedError.reset();
                    }
                }
            }
            const auto* mesh = Resolve(
                m_Meshes, id.Asset, [&](const Ref<const MeshAsset>& asset) -> std::variant<GpuMesh, AssetError> {
                    if (const auto geometryID = asset->GetGeometryID(); geometryID != id.Asset)
                    {
                        const auto* geometry = GetMesh(geometryID, false);
                        if (!geometry)
                            return AssetError {AssetErrorCode::NotFound, "Mesh alias geometry is unavailable"};
                        if (!geometry->EnsureBuffers(true))
                            return AssetError {AssetErrorCode::NotFound, geometry->BufferError->Message};
                        auto mesh             = *geometry;
                        mesh.MaterialSlots    = asset->GetMaterialSlots();
                        mesh.Material         = mesh.MaterialSlots.front().DefaultMaterial;
                        mesh.AuthoredMaterial = mesh.MaterialSlots.front().AuthoredMaterial;
                        return mesh;
                    }
                    const auto& data = asset->GetGeometry();
                    if (!data.Skin.empty() || !data.MorphTargets.empty())
                        return UploadMesh(data, GetDevice());
                    auto valid = ValidateMeshData(data);
                    if (auto* error = std::get_if<AssetError>(&valid))
                        return *error;
                    auto metadata           = MeshMetadata(data, GetDevice());
                    metadata.DeferredSource = asset;
                    metadata.UseTransferUpload = AsyncMaterialPipelines() ||
                        (data.Vertices.size() * sizeof(MeshVertexData) >= 1024 * 1024 &&
                         RenderHardware::GetBackend() == RenderHardware::Backend::Vulkan);
                    if (id.Asset.IsRuntime())
                    {
                        // Keep the new source identity for bounds and ray tracing. Only
                        // recycle host-visible buffers after all old draws retire.
                        const auto& previous       = m_Meshes.at(id.Asset).Value;
                        metadata.UseTransferUpload = false;
                        if (!asset->UV1.empty())
                        {
                            using namespace RenderHardware;
                            size_t bytes = asset->UV1.size() * sizeof(glm::vec2);
                            metadata.UV1 = GetDevice()->CreateBuffer({bytes, BufferUsage::Vertex, MemoryUsage::Upload});
                            metadata.UV1->Write(0, asset->UV1.data(), bytes);
                            metadata.VertexBindings.push_back({1, sizeof(glm::vec2), false});
                            metadata.Attributes.push_back({6, 1, 0, VertexFormat::Float2});
                        }
                        if (previous && previous->VertexCount == data.Vertices.size() &&
                            previous->IndexCount == data.Indices.size() && !data.HasSmoothNormals() &&
                            previous->Vertices.use_count() == 1 && previous->Indices.use_count() == 1 &&
                            previous->Vertices->GetDesc().Memory == RenderHardware::MemoryUsage::Upload)
                        {
                            metadata.Vertices = previous->Vertices;
                            metadata.Indices  = previous->Indices;
                            metadata.Vertices->Write(
                                0, data.Vertices.data(), data.Vertices.size() * sizeof(MeshVertexData));
                            WriteMeshIndices(*metadata.Indices, 0, data);
                        }
                    }
                    if ((requireBuffers || m_Meshes.at(id.Asset).Value) &&
                        !metadata.EnsureBuffers(!id.Asset.IsRuntime()))
                        return *metadata.BufferError;
                    return metadata;
                });
            if (mesh && requireBuffers && !mesh->EnsureBuffers(!id.Asset.IsRuntime()))
                return nullptr;
            return mesh;
        }
        if (id.Runtime->Source->GetData().Indices.empty())
            return nullptr;
        auto& entry = m_EditableMeshes[id.Runtime->Identity];
        if (!entry.Value && (!entry.ReportedError || entry.ReportedError->Code == AssetErrorCode::ResourceUnavailable))
        {
            entry.Source     = id.Runtime;
            const auto start = std::chrono::steady_clock::now();
            try
            {
                auto built = UploadMesh(id.Runtime->Source->GetData(), GetDevice());
                if (auto* error = std::get_if<AssetError>(&built))
                    entry.ReportedError = *error;
                else
                {
                    entry.Value = CreateScope<GpuMesh>(std::get<GpuMesh>(std::move(built)));
                    entry.ReportedError.reset();
                    ++m_EditableStats.Uploads;
                    m_EditableStats.LastUploadMilliseconds =
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                }
            }
            catch (const std::exception& error)
            {
                entry.ReportedError = GpuBuildError(error);
            }
            if (entry.ReportedError && Log::GetCoreLogger())
                CORE_ERROR("Runtime mesh {}: {}", id.Runtime->Identity, entry.ReportedError->Message);
        }
        return entry.Value.get();
    }

    class StaticGeometryPool
    {
        struct Range
        {
            size_t Start, Count;
        };

        struct Ranges
        {
            std::vector<Range> Free;

            explicit Ranges(size_t count) : Free {{0, count}} {}

            auto Find(size_t count)
            {
                return std::find_if(Free.begin(), Free.end(), [count](Range range) { return range.Count >= count; });
            }

            void Take(std::vector<Range>::iterator it, size_t count)
            {
                it->Start += count;
                it->Count -= count;
                if (!it->Count)
                    Free.erase(it);
            }

            void Release(Range range)
            {
                auto next = std::lower_bound(
                    Free.begin(), Free.end(), range.Start, [](Range free, size_t start) { return free.Start < start; });
                if (next != Free.begin())
                {
                    auto previous = std::prev(next);
                    if (previous->Start + previous->Count == range.Start)
                    {
                        range.Start = previous->Start;
                        range.Count += previous->Count;
                        next = Free.erase(previous);
                    }
                }
                if (next != Free.end() && range.Start + range.Count == next->Start)
                {
                    range.Count += next->Count;
                    *next = range;
                }
                else
                    Free.insert(next, range);
            }
        };

        struct Lease
        {
            std::weak_ptr<StaticGeometry> Geometry;
            Range                         Vertices, Indices;
        };

        struct Chunk
        {
            Ranges                                         VertexRanges, IndexRanges;
            RenderHardware::Handle<RenderHardware::Buffer> Vertices, Indices, SmoothNormals;
            std::vector<Lease>                             Leases;
        };

    public:
        std::shared_ptr<StaticGeometry> Upload(RenderHardware::Device& device, const MeshData& data)
        {
            using namespace RenderHardware;
            constexpr size_t vertexStride = sizeof(MeshVertexData), indexStride = sizeof(uint32_t);
            constexpr size_t smoothStride = sizeof(std::array<float, 3>);
            const auto       limits       = device.GetBufferLimits();
            const size_t     atom         = limits.NonCoherentAtomBytes;
            const auto       align        = [atom](size_t count, size_t stride) {
                // Adjacent leases may be written and read concurrently. Never share a flush atom.
                const size_t step = atom / std::gcd(atom, stride);
                return (count + step - 1) / step * step;
            };
            const bool smooth = data.HasSmoothNormals();
            const auto vertices =
                align(data.Vertices.size(), smooth ? std::gcd(vertexStride, smoothStride) : vertexStride);
            const auto indices     = align(MeshIndexStreamSize(data), indexStride);
            const auto bufferLimit = (std::min<uint64_t>)(limits.MaxBufferBytes, 128ull * 1024 * 1024);
            if (vertices > bufferLimit / vertexStride || indices > bufferLimit / indexStride)
                return {};

            const auto place = [&](Chunk& chunk) -> std::shared_ptr<StaticGeometry> {
                const auto vertex = chunk.VertexRanges.Find(vertices);
                const auto index  = chunk.IndexRanges.Find(indices);
                if (vertex == chunk.VertexRanges.Free.end() || index == chunk.IndexRanges.Free.end())
                    return {};
                auto geometry = std::make_shared<StaticGeometry>(StaticGeometry {chunk.Vertices,
                                                                                 chunk.Indices,
                                                                                 chunk.SmoothNormals,
                                                                                 uint32_t(index->Start),
                                                                                 int32_t(vertex->Start)});
                // Pool leases share a destination buffer. Use the graphics queue for partial
                // copies so live ranges never transfer ownership to a dedicated queue.
                auto commands = device.CreateCommandList();
                const size_t vertexBytes = data.Vertices.size() * vertexStride;
                const size_t indexBytes = MeshIndexStreamSize(data) * indexStride;
                auto staging = device.CreateBuffer(
                    {vertexBytes + indexBytes, BufferUsage::CopySource, MemoryUsage::Upload});
                staging->Write(0, data.Vertices.data(), vertexBytes);
                WriteMeshIndices(*staging, vertexBytes, data);
                commands->CopyBuffer(staging, 0, geometry->Vertices, vertex->Start * vertexStride, vertexBytes);
                commands->CopyBuffer(staging, vertexBytes, geometry->Indices, index->Start * indexStride, indexBytes);
                device.Submit(commands);
                if (smooth)
                    geometry->SmoothNormals->Write(vertex->Start * smoothStride,
                                                   data.SmoothNormals.data(),
                                                   data.SmoothNormals.size() * smoothStride);
                chunk.Leases.push_back({geometry, {vertex->Start, vertices}, {index->Start, indices}});
                chunk.VertexRanges.Take(vertex, vertices);
                chunk.IndexRanges.Take(index, indices);
                return geometry;
            };
            auto& chunks = m_Chunks[size_t(smooth)];
            for (auto& chunk : chunks)
                if (auto geometry = place(chunk))
                    return geometry;

            // Start small and double per chunk up to 32 MiB / 8 MiB, so a small scene does not
            // reserve far more pool memory than its geometry needs.
            const size_t     growth           = size_t(1) << (std::min)(chunks.size(), size_t(3));
            const size_t     vertexChunkBytes = size_t(4) * 1024 * 1024 * growth;
            const size_t     indexChunkBytes  = size_t(1) * 1024 * 1024 * growth;
            const auto       vertexCapacity =
                (std::max)(vertices, size_t((std::min<uint64_t>)(bufferLimit, vertexChunkBytes)) / vertexStride);
            const auto indexCapacity =
                (std::max)(indices, size_t((std::min<uint64_t>)(bufferLimit, indexChunkBytes)) / indexStride);
            Chunk chunk {Ranges(vertexCapacity),
                         Ranges(indexCapacity),
                         device.CreateBuffer({vertexCapacity * vertexStride,
                                              BufferUsage::Vertex | BufferUsage::CopyDestination,
                                              MemoryUsage::DeviceLocal,
                                              "Static geometry vertices",
                                              true}),
                         device.CreateBuffer({indexCapacity * indexStride,
                                              BufferUsage::Index | BufferUsage::CopyDestination,
                                              MemoryUsage::DeviceLocal,
                                              "Static geometry indices",
                                              true}),
                         smooth ? device.CreateBuffer({vertexCapacity * smoothStride,
                                                       BufferUsage::Vertex,
                                                       MemoryUsage::Upload,
                                                       "Static geometry smooth normals",
                                                       true}) :
                                  nullptr,
                         {}};
            auto geometry = place(chunk);
            chunks.push_back(std::move(chunk));
            return geometry;
        }

        void Reclaim()
        {
            for (auto& chunks : m_Chunks)
                for (auto& chunk : chunks)
                    chunk.Leases.erase(std::remove_if(chunk.Leases.begin(),
                                                      chunk.Leases.end(),
                                                      [&](const Lease& lease) {
                                                          if (!lease.Geometry.expired())
                                                              return false;
                                                          chunk.VertexRanges.Release(lease.Vertices);
                                                          chunk.IndexRanges.Release(lease.Indices);
                                                          return true;
                                                      }),
                                       chunk.Leases.end());
        }

    private:
        // Each chunk uses the canonical static vertex layout, with or without the smooth-normal stream.
        std::array<std::vector<Chunk>, 2> m_Chunks;
    };

    std::shared_ptr<StaticGeometry> RenderAssetCache::GetStaticGeometry(const MeshKey& key, const GpuMesh& mesh)
    {
        if (mesh.Geometry)
            return mesh.Geometry;
        if (key.Asset.IsRuntime() || key.Runtime || key.Stream || mesh.Skin || !mesh.MorphTargets.empty())
            return {};
        const auto it = m_Meshes.find(key.Asset);
        if (it == m_Meshes.end() || it->second.Value.get() != &mesh || it->second.ReportedError)
            return {};
        auto& cached = *it->second.Value;
        if (!cached.TriedGeometryUpload)
        {
            cached.TriedGeometryUpload = true;
            const auto* enabled        = std::getenv("KANS_SHARED_GEOMETRY");
            if (enabled && std::string_view(enabled) == "0")
                return {};
            if (!m_StaticGeometry)
                m_StaticGeometry = std::make_shared<StaticGeometryPool>();
            try
            {
                const auto& source = it->second.Source->GetData();
                cached.Geometry = m_StaticGeometry->Upload(*GetDevice(), source);
                if (cached.Geometry && !cached.Meshlets)
                    cached.UploadMeshlets(source.Meshlets);
            }
            catch (const RenderHardware::AllocationFailure&)
            {
                cached.TriedGeometryUpload = false;
            }
            catch (const std::runtime_error&)
            {
                // A shared allocation is optional. Draws can use the per-mesh streams.
            }
        }
        return cached.Geometry;
    }

    void RenderAssetCache::WarnMaterialDomain(AssetID id, bool postList)
    {
        auto& warned = postList ? m_WarnedPost : m_WarnedMesh;
        if (Log::GetCoreLogger() && warned.insert(id).second)
            CORE_WARN("Material {} ignored: incompatible shader domain for {}",
                      id.ToString(),
                      postList ? "post-process list" : "mesh");
    }
    const GpuMaterial* RenderAssetCache::GetMaterial(AssetID id)
    {
        return Resolve(m_Materials, id, [](const MaterialDataAsset& asset) {
            KANS_PROFILE_SCOPE("Complete material asset");
            return std::variant<GpuMaterial, AssetError>(MakeGpuMaterial(asset.GetData()));
        });
    }

    std::shared_ptr<RenderHardware::Device> RenderAssetCache::GetDevice()
    {
        if (!m_Device)
            m_Device = RenderHardware::GetSharedDevice();
        return m_Device;
    }
    void RenderAssetCache::SetTextureSampler(AssetID id, const RenderHardware::SamplerDesc& desc)
    {
        m_TextureSamplers[id] = GetDevice()->CreateSampler(desc);
        ++m_MaterialSamplerRevision;
        for (auto* entries : {&m_Bindings, &m_StandardBindings})
            for (auto& [key, entry] : *entries)
                if (entry.Value)
                    entry.Value->Group.reset();
    }
    static void RetireMaterialGroup(const GpuMaterialBindings&                               bindings,
                                    const RenderHardware::Handle<RenderHardware::BindGroup>& group)
    {
        // A recorded command can outlive publication of a replacement texture.
        if (group && group.use_count() > 1)
            bindings.RetiredGroups.push_back(group);
    }

    void RenderAssetCache::InvalidateTextureBindings()
    {
        ++m_MaterialSamplerRevision;
        const auto clear = [](GpuMaterialBindings& binding) {
            binding.Prepared = {};
            auto& retired    = binding.RetiredGroups;
            retired.erase(
                std::remove_if(retired.begin(), retired.end(), [](const auto& group) { return group.expired(); }),
                retired.end());
            RetireMaterialGroup(binding, binding.Group);
            for (const auto& [bias, cached] : binding.BiasedGroups)
                RetireMaterialGroup(binding, cached.Group);
            binding.Group.reset();
            binding.Images.clear();
            binding.BiasedGroups.clear();
            binding.Bindless.clear();
        };
        for (auto* entries : {&m_Bindings, &m_StandardBindings})
            for (auto& [key, entry] : *entries)
                if (entry.Value)
                    clear(*entry.Value);
        for (auto& [key, entry] : m_InstanceBindings)
            for (auto& value : entry.Pool)
                clear(*value);
    }

    void RenderAssetCache::BeginTextureStreaming(bool lowQuality)
    {
        if (!m_TextureStreaming.Enabled())
            return;
        auto               device     = GetDevice();
        const auto&        settings   = KansFileSystem::GetProjectTextureStreamingSettings();
        constexpr uint64_t mib        = 1024 * 1024;
        const auto [frame, completed] = device->GetFrameSerials();
        if (!settings.PoolMiB && (!m_TextureBudgetFrame || frame - m_TextureBudgetFrame >= 60))
        {
            const auto memory     = device->GetMemoryProfile();
            uint64_t   heapBudget = 0;
            for (uint32_t i = 0; i < memory.HeapCount; ++i)
                if (memory.Heaps[i].DeviceLocal)
                    heapBudget = (std::max)(heapBudget, memory.Heaps[i].BudgetBytes);
            const uint64_t reserve   = memory.RenderTargetBytes + memory.MeshBytes + 512 * mib;
            m_AutomaticTextureBudget = heapBudget > reserve ? heapBudget - reserve : 0;
            m_TextureBudgetFrame     = frame;
        }
        const auto budget = settings.PoolMiB ? settings.PoolMiB * mib : m_AutomaticTextureBudget / (lowQuality ? 2 : 1);
        // Headless loading and warmup have no presentation deadline. The residency
        // budget still constrains the requested detail.
        const auto uploadBudget = m_HeadlessTextureWarmup ? UINT64_MAX : uint64_t(settings.UploadKiB) * 1024;
        bool changed;
        try
        {
            changed = m_TextureStreaming.BeginFrame(*device, budget, uploadBudget, AsyncMaterialPipelines());
        }
        catch (const RenderHardware::AllocationFailure& error)
        {
            // Completed uploads before the failed staging request may have changed views.
            if (Log::GetCoreLogger())
                CORE_WARN("Texture streaming: {}", error.what());
            changed = true;
        }
        if (changed)
        {
            InvalidateTextureBindings();
            for (auto& [id, state] : m_RenderTextures)
                for (const auto& [input, extent] : state.StreamedExtents)
                    if (const auto image = GetStreamedTextureResource(input);
                        image && std::max(image->GetDesc().Width, image->GetDesc().Height) > extent)
                    {
                        state.DetailChanged = true;
                        m_PendingRenderTextures.insert(id);
                        break;
                    }
        }
    }

    void
    RenderAssetCache::WantMaterialTextures(const GpuMaterialBindings& bindings, float projectedPixels, float uvSpan)
    {
        for (const auto& [slot, id] : bindings.Textures)
            WantTexture(id, projectedPixels, uvSpan);
    }

    void RenderAssetCache::WantTexture(AssetID id, float projectedPixels, float uvSpan)
    {
        if (const auto found = m_Textures.find(id); found != m_Textures.end())
            found->second.LastUsedFrame = m_Frame;
        m_TextureStreaming.Want(id, projectedPixels, uvSpan);
    }

    TextureStreamingStats RenderAssetCache::GetTextureStreamingStats() const
    {
        auto stats = m_TextureStreaming.GetStats();
        stats.UploadMilliseconds += m_FullTextureUploadMilliseconds;
        return stats;
    }

    Ref<Texture2D> RenderAssetCache::GetTexture(AssetID id, bool projectedDemand)
    {
        auto* texture = Resolve(m_Textures, id, [&](const Ref<const TextureAsset>& source) {
            KANS_PROFILE_SCOPE("Complete and upload texture asset");
            const auto&                              asset = *source;
            std::variant<Ref<Texture2D>, AssetError> uploaded;
            if (asset.Resident().RenderTexture)
            {
                const auto& spec = *asset.Resident().RenderTexture;
                using namespace RenderHardware;
                TextureDesc desc;
                desc.Width  = spec.Width;
                desc.Height = spec.Height;
                desc.PixelFormat =
                    spec.Format == RenderTextureFormat::RGBA16F ? Format::RGBA16Float : Format::RGBA8Srgb;
                desc.Usage = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::RenderTarget |
                             RenderHardware::TextureUsage::CopySource | RenderHardware::TextureUsage::CopyDestination;
                if (spec.Mips)
                    for (uint32_t size = std::max(desc.Width, desc.Height); size > 1; size >>= 1)
                        ++desc.MipLevels;
                auto        device = GetDevice();
                auto        image  = device->CreateTexture(desc);
                SamplerDesc sampling;
                sampling.U = sampling.V = sampling.W = AddressMode::ClampToEdge;
                auto texture                         = CreateRef<Texture2D>(device, image, sampling);
                texture->assetID                     = asset.assetID;
                auto          commands               = device->CreateCommandList();
                RenderingDesc render;
                render.Colors.push_back({image, {}, LoadOp::Clear, StoreOp::Store, spec.ClearColor});
                commands->BeginRendering(render);
                commands->EndRendering();
                if (desc.MipLevels > 1)
                    commands->GenerateMips(image);
                device->Submit(commands);
                m_TextureStreaming.Remove(id);
                m_RenderTextures.erase(id);
                m_VideoTextures.erase(id);
                uploaded = texture;
            }
            else if (id.IsRuntime())
            {
                auto  device   = GetDevice();
                auto& data     = asset.Resident();
                auto  image    = device->CreateTexture(Texture2D::ProductDescription(data, 0));
                auto  commands = device->CreateCommandList();
                Texture2D::RecordProductRegion(*device, *commands, image, data, 0, 0, 0, 0, data.Width, data.Height);
                if (image->GetDesc().MipLevels > 1)
                    commands->GenerateMips(image);
                device->Submit(commands);
                uploaded                   = CreateRef<Texture2D>(device, image, Texture2D::ProductSampling(data));
                m_Textures.at(id).Uploaded = asset.UpdateRequests();
            }
            else if (m_TextureStreaming.Active() && asset.Resident().Kind == TextureKind::Texture2D)
            {
                m_TextureStreaming.Load(source, GetDevice());
                uploaded = Ref<Texture2D>();
            }
            else
            {
                const auto start = std::chrono::steady_clock::now();
                uploaded         = Texture2D::CreateFromProduct(asset.GetData(), GetDevice(), AsyncMaterialPipelines());
                if (std::holds_alternative<Ref<Texture2D>>(uploaded))
                    m_TextureStreaming.Remove(id);
                m_FullTextureUploadMilliseconds +=
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            }
            if (std::holds_alternative<Ref<Texture2D>>(uploaded))
            {
                // Drop obsolete cached descriptors. Recorded commands still retain their snapshots.
                for (auto* entries : {&m_Bindings, &m_StandardBindings})
                    for (auto& [key, entry] : *entries)
                        if (entry.Value)
                        {
                            entry.Value->Group.reset();
                            entry.Value->Images.clear();
                        }
            }
            return uploaded;
        });
        if (texture)
            if (const auto& spec = m_Textures.at(id).Source->Resident().RenderTexture;
                spec && spec->Update != RenderTextureUpdate::Video)
                m_PendingRenderTextures.insert(id);
        if (texture && *texture)
            return *texture;
        if (!projectedDemand)
            m_TextureStreaming.Want(id, std::numeric_limits<float>::infinity(), 1.f);
        return m_TextureStreaming.Get(id);
    }
    RenderHardware::Handle<RenderHardware::Texture> RenderAssetCache::GetTextureResource(AssetID id,
                                                                                         bool    projectedDemand)
    {
        auto view = GetTexture(id, projectedDemand);
        return view ? view->GetResource() : nullptr;
    }

    static const std::variant<MaterialData, AssetError>& DefaultStandardMaterial()
    {
        static const auto resolved = ResolveStandardMaterial(MaterialData {});
        return resolved;
    }

    bool RenderAssetCache::PrepareStandardShader()
    {
        const auto id    = StandardShaderID();
        auto&      entry = m_Shaders[id];
        if (entry.Value)
        {
            entry.LastUsedFrame = m_Frame;
            // Draw preparation asks for the instanced variant even for a single section.
            auto  program   = entry.Value->Program;
            auto& instances = m_InstancedPrograms[program.get()];
            if (!instances.Source.expired())
                return true;
            if (!m_StandardInstances.valid())
            {
                auto device = GetDevice();
                auto job    = std::make_shared<std::packaged_task<InstancedProgram()>>([owner = device.get(), program] {
                    return InstancedProgram {program, MakeInstancedMaterialProgram(*owner, *program)};
                });
                device->QueueRayCompilation([job] { (*job)(); });
                m_StandardInstances = job->get_future();
            }
            if (m_StandardInstances.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return false;
            auto result = m_StandardInstances.get();
            if (result.Source.lock() != program)
                return false;
            instances = std::move(result);
            GetShadowFallback();
            return false;
        }
        if (entry.ReportedError && entry.ReportedError->Code != AssetErrorCode::ResourceUnavailable)
            throw std::runtime_error(entry.ReportedError->Message);
        if (!m_StandardProgram.valid())
        {
            // Stage the shared fallback uploads alongside shader preparation.
            GetWhiteAO();
            auto device = GetDevice();
            auto job =
                std::make_shared<std::packaged_task<std::variant<GpuShader, AssetError>()>>([owner = device.get()] {
                    DefaultStandardMaterial();
                    return GpuShader::Compile(GetStandardShaderAsset()->GetData(), *owner);
                });
            device->QueueRayCompilation([job] { (*job)(); });
            m_StandardProgram = job->get_future();
        }
        if (m_StandardProgram.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return false;
        if (!GetShader(id))
            throw std::runtime_error(entry.ReportedError->Message);
        GetAreaLightFallback();
        return false;
    }

    const GpuShader* RenderAssetCache::GetShader(AssetID id)
    try
    {
        if (IsStandardShader(id) || id == SixWaySmokeShaderID())
        {
            const bool standard = IsStandardShader(id);
            auto&      entry    = m_Shaders[standard ? StandardShaderID() : id];
            entry.LastUsedFrame = m_Frame;
            if (!entry.Source)
                entry.Source = standard ? GetStandardShaderAsset() : GetSixWaySmokeShaderAsset();
            if (!entry.Value &&
                (!entry.ReportedError || entry.ReportedError->Code == AssetErrorCode::ResourceUnavailable))
            {
                auto built = TryGpuBuild([&] {
                    if (standard && m_StandardProgram.valid() &&
                        m_StandardProgram.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                        return GpuShader::Finish(m_StandardProgram.get(), GetDevice());
                    return GpuShader::Create(entry.Source->GetData(), GetDevice());
                });
                if (auto* error = std::get_if<AssetError>(&built))
                {
                    entry.ReportedError = *error;
                    if (Log::GetCoreLogger())
                        CORE_ERROR("{} Shader: {}", standard ? "Standard" : "Kans3D/SixWaySmoke", error->Message);
                }
                else
                {
                    entry.ReportedError.reset();
                    entry.Value = CreateScope<GpuShader>(std::get<GpuShader>(std::move(built)));
                }
            }
            return entry.Value.get();
        }
        const auto  status = m_Assets.Request<ShaderDataAsset>(id);
        const auto* shader = Resolve(m_Shaders, id, [&](const ShaderDataAsset& asset) {
            return GpuShader::Create(asset.GetData(), GetDevice());
        });
        // ResolveBindings uses the successful source paired with this program.
        return status.IsReady() ? shader : nullptr;
    }

    catch (const MissingShader&)
    {
        return nullptr;
    }

    Bounds RenderAssetCache::GetModelBounds(AssetID model)
    {
        Bounds bounds;
        if (const auto* instances = GetModel(model))
            for (const auto& instance : instances->Instances)
                if (const auto* mesh = GetMesh(instance.Mesh, false))
                {
                    // Preserve the former per-part bounds used for drop placement
                    // and camera focus. Transforming the union AABB first adds
                    // corners that belong to no section, even for tiny rotations.
                    const size_t first = instance.AllSections ? 0 : instance.Section;
                    const size_t end   = instance.AllSections ? mesh->Sections.size() : first + 1;
                    for (size_t i = first; i < end && i < mesh->Sections.size(); ++i)
                        bounds.Expand(mesh->Sections[i].LocalBounds.Transformed(instance.Transform));
                }
        return bounds;
    }

    const GpuMaterialBindings* RenderAssetCache::GetMaterialBindings(AssetID materialID, bool standard)
    {
        const auto*                  material = GetMaterial(materialID);
        Ref<const MaterialDataAsset> materialSource;
        if (material)
            materialSource = m_Materials.at(materialID).Source;
        auto instance = [&](const GpuMaterialBindings* base) {
            return base && materialSource && materialSource->RuntimeParameters ?
                       GetInstanceMaterialBindings(*base, materialSource->RuntimeParameters) :
                       base;
        };
        const auto            label = GetShaderLibrary() ? materialID.ToString() : std::string {};
        const ShaderDrawScope scope(label);
        if (material && !standard && !IsStandardShader(material->Shader) && GetShader(material->Shader))
            if (const auto* bindings =
                    ResolveBindings(materialID, materialSource, m_Shaders.at(material->Shader).Source, false))
                return instance(bindings);
        if (material && !standard && !IsStandardShader(material->Shader) && GetShaderLibrary())
            return nullptr;
        if (!GetShader(StandardShaderID()))
            return nullptr;
        return instance(ResolveBindings(materialID, materialSource, GetStandardShaderAsset(), true));
    }

    const GpuMaterialBindings* RenderAssetCache::ResolveBindings(AssetID                      materialID,
                                                                 Ref<const MaterialDataAsset> materialSource,
                                                                 Ref<const ShaderDataAsset>   shaderSource,
                                                                 bool                         standard)
    {
        auto& entry         = (standard ? m_StandardBindings : m_Bindings)[materialID];
        entry.LastUsedFrame = m_Frame;
        if (entry.Material != materialSource || entry.Shader != shaderSource)
        {
            KANS_PROFILE_SCOPE("Upload material parameter bindings");
            // Previous blocks can only be bound with the program they were packed for.
            if (entry.Shader != shaderSource)
                entry.Value.reset();
            MaterialData data = materialSource ? materialSource->GetData() : MaterialData {};
            if (standard)
            {
                // A custom recipe addresses another layout. Use the default Standard
                // material in debug views and while that Shader is unavailable.
                if (!IsStandardShader(data.Shader) && data.Bindings)
                {
                    const auto render = data.Render;
                    data = MaterialData {};
                    data.Render       = render;
                }
                auto resolved = materialSource ? ResolveStandardMaterial(data) : DefaultStandardMaterial();
                if (auto* error = std::get_if<AssetError>(&resolved))
                {
                    if (Log::GetCoreLogger())
                        CORE_ERROR("Material {}: {}", materialID.ToString(), error->Message);
                    entry.Material = materialSource;
                    entry.Shader   = shaderSource;
                    return entry.Value.get();
                }
                data = std::get<MaterialData>(std::move(resolved));
            }
            const auto& shader = *m_Shaders.at(standard ? StandardShaderID() : shaderSource->assetID).Value;
            auto        built  = TryGpuBuild(
                [&] { return MakeGpuMaterialBindings(data, shader.Source()->Reflection, shader.Domain, GetDevice()); });
            if (auto* error = std::get_if<AssetError>(&built);
                !error || error->Code != AssetErrorCode::ResourceUnavailable)
            {
                entry.Material = materialSource;
                entry.Shader   = shaderSource;
            }
            if (auto* error = std::get_if<AssetError>(&built))
            {
                if (Log::GetCoreLogger())
                    CORE_ERROR("Material {}: {}", materialID.ToString(), error->Message);
            }
            else
                entry.Value = CreateScope<GpuMaterialBindings>(std::get<GpuMaterialBindings>(std::move(built)));
        }
        return entry.Value.get();
    }

    RenderHardware::Handle<RenderHardware::BindGroup>
    RenderAssetCache::GetMaterialGroup(const GpuShader&               shader,
                                       const GpuMaterialBindings&     bindings,
                                       bool*                          result,
                                       float                          mipBias,
                                       RenderHardware::BindGroupDesc* resolved,
                                       bool                           reusePreparation)
    {
        auto&      prepared = bindings.Prepared;
        const auto revision = reusePreparation ? m_Assets.GetChangeRevision() : 0;
        if (reusePreparation && !resolved && prepared.Group && prepared.Assets == revision &&
            prepared.Samplers == m_MaterialSamplerRevision && prepared.MipBias == mipBias &&
            prepared.Layout == shader.MaterialLayout && prepared.Owner.lock() == m_MaterialPreparationOwner &&
            prepared.Textures == bindings.Textures &&
            std::equal(prepared.Blocks.begin(),
                       prepared.Blocks.end(),
                       bindings.Blocks.begin(),
                       bindings.Blocks.end(),
                       [](const auto& saved, const auto& block) {
                           return saved.first == block.first && saved.second == block.second.Resource();
                       }))
        {
            if (result)
                *result = true;
            if (bindings.Images != prepared.Images)
                bindings.Images = prepared.Images;
            return prepared.Group;
        }
        bool complete = true;
        bool                          stable   = reusePreparation && !resolved;
        RenderHardware::BindGroupDesc group;
        group.Layout = shader.MaterialLayout;
        std::vector<RenderHardware::Handle<RenderHardware::Texture>> images;
        if (!m_MaterialSampler)
            m_MaterialSampler = GetDevice()->CreateSampler();
        for (const auto& [binding, buffer] : bindings.Blocks)
            group.Entries.push_back({binding, buffer.Resource()});
        for (const auto& [binding, unit] : shader.MaterialSamplerFallbacks())
        {
            // Keep the descriptor valid without loading an inactive map. Reuse the
            // base image so velocity, particle and shadow passes add no new dependency.
            if (IsStandardShader(bindings.Shader) &&
                ((binding == 13 && images.size() == 12 && !(bindings.StandardFeatures() & StandardSubsurface)) ||
                 (binding == 12 && !bindings.UsesTransmission() && images.size() == 11)))
            {
                auto alias = group.Entries[bindings.Blocks.size()];
                alias.Slot = binding;
                images.push_back(alias.TextureResource);
                group.Entries.push_back(std::move(alias));
                continue;
            }
            Ref<Texture2D> texture;
            auto           sampler = m_MaterialSampler;
            for (const auto& [textureBinding, id] : bindings.Textures)
                if (textureBinding == binding && id.IsValid())
                {
                    const auto status = m_Assets.Request<TextureAsset>(id);
                    if (status.IsReady() && unit == ShaderTextureFallback::Normal &&
                        status.Asset->Resident().Usage != TextureUsage::Normal && Log::GetCoreLogger() &&
                        m_WarnedNormalMaps.insert(id).second)
                        CORE_WARN("Texture {} is used as a normal map. Set import usage to normal and reimport it.",
                                  id.ToString());
                    stable &= status.IsReady() && !status.Asset->Resident().RenderTexture;
                    texture = GetTexture(id, shader.Domain == ShaderDomain::Surface);
                    if (texture)
                    {
                        const auto& desc   = texture->GetSampling();
                        auto&       cached = m_ProductSamplers[{desc.Min, desc.U}];
                        if (!cached)
                            cached = GetDevice()->CreateSampler(desc);
                        sampler = cached;
                    }
                    if (auto found = m_TextureSamplers.find(id); found != m_TextureSamplers.end())
                        sampler = found->second;
                    if (texture && bindings.TileSheets[0].IsValid() &&
                        std::find(bindings.TileSheets.begin(), bindings.TileSheets.end(), id) != bindings.TileSheets.end())
                    {
                        auto desc = texture->GetSampling();
                        // Nearest sheets have no half-texel inset. Their companion maps must use the same footprint.
                        if (id != bindings.TileSheets[0])
                            if (auto base = GetTexture(bindings.TileSheets[0], shader.Domain == ShaderDomain::Surface);
                                base && base->GetSampling().Min == RenderHardware::Filter::Nearest)
                                desc.Min = desc.Mag = RenderHardware::Filter::Nearest;
                        desc.MaxLod = 0;
                        desc.U = desc.V = RenderHardware::AddressMode::ClampToEdge;
                        auto& tile = m_TileSamplers[desc.Min];
                        if (!tile)
                            tile = GetDevice()->CreateSampler(desc);
                        sampler = tile;
                    }
                    const auto& entry = m_Textures.at(id);
                    // A failed replacement upload may retain the previous GPU texture.
                    complete &= status.IsReady() && bool(texture) && !entry.ReportedError &&
                                entry.Source == status.Asset && !m_TextureStreaming.Replacing(id);
                }
            if (!texture)
            {
                const auto role     = shader.MaterialSamplerFallbacks().at(binding);
                auto&      fallback = m_FallbackTextures[size_t(role)];
                if (!fallback)
                {
                    // Float data represents the flat normal exactly (0.5, 0.5, 1).
                    const std::array<float, 4> pixel =
                        role == ShaderTextureFallback::Normal ? std::array<float, 4> {0.5f, 0.5f, 1, 1} :
                        role == ShaderTextureFallback::Black  ? std::array<float, 4> {0, 0, 0, 1} :
                                                                std::array<float, 4> {1, 1, 1, 1};
                    TextureData image;
                    image.Width = image.Height = 1;
                    image.Format               = TexturePixelFormat::RGBA32Float;
                    image.Usage                = TextureUsage::Data;
                    image.Mips.push_back({std::vector<std::byte>(sizeof(pixel))});
                    std::memcpy(image.Mips[0].Pixels.data(), pixel.data(), sizeof(pixel));
                    auto uploaded = Texture2D::CreateFromProduct(image, GetDevice());
                    if (auto* error = std::get_if<AssetError>(&uploaded))
                    {
                        if (Log::GetCoreLogger())
                            CORE_ERROR("Material fallback texture: {}", error->Message);
                        complete = false;
                        continue;
                    }
                    fallback = std::get<Ref<Texture2D>>(std::move(uploaded));
                }
                texture = fallback;
            }
            if (mipBias != 0)
            {
                auto& biased = m_BiasedSamplers[{sampler, mipBias}];
                if (!biased)
                {
                    auto desc = sampler->GetDesc();
                    desc.MipLodBias += mipBias;
                    biased = GetDevice()->CreateSampler(desc);
                }
                sampler = biased;
            }
            auto image = texture->GetResource();
            images.push_back(image);
            RenderHardware::BindGroupEntry entry;
            entry.Slot            = binding;
            entry.TextureResource = image;
            entry.SamplerResource = sampler;
            group.Entries.push_back(std::move(entry));
        }
        if (result)
            *result = complete;
        if (resolved)
            *resolved = group;
        if (group.Entries.size() != group.Layout->GetDesc().Entries.size())
        {
            bindings.Images = std::move(images);
            return nullptr; // Compatibility texture-only binding has no uniform blocks.
        }
        const auto save = [&](const RenderHardware::Handle<RenderHardware::BindGroup>& handle) {
            if (stable && complete && handle && revision == m_Assets.GetChangeRevision())
            {
                prepared.Owner    = m_MaterialPreparationOwner;
                prepared.Assets   = revision;
                prepared.Samplers = m_MaterialSamplerRevision;
                prepared.MipBias  = mipBias;
                prepared.Layout   = shader.MaterialLayout;
                prepared.Blocks.clear();
                for (const auto& [slot, block] : bindings.Blocks)
                    prepared.Blocks.emplace_back(slot, block.Resource());
                prepared.Textures = bindings.Textures;
                prepared.Images   = bindings.Images;
                prepared.Group    = handle;
            }
            return handle;
        };
        if (mipBias != 0)
        {
            // Keep the native group and the current scaled view. Commands own earlier rows and groups.
            for (auto it = bindings.BiasedGroups.begin(); it != bindings.BiasedGroups.end();)
                if (it->first != mipBias)
                {
                    bindings.Bindless.erase(it->first);
                    RetireMaterialGroup(bindings, it->second.Group);
                    it = bindings.BiasedGroups.erase(it);
                }
                else
                    ++it;
            auto&                                                        cached = bindings.BiasedGroups[mipBias];
            std::vector<RenderHardware::Handle<RenderHardware::Sampler>> samplers;
            for (const auto& entry : group.Entries)
                if (entry.SamplerResource)
                    samplers.push_back(entry.SamplerResource);
            if (!cached.Group || cached.Images != images || cached.Samplers != samplers)
            {
                RetireMaterialGroup(bindings, cached.Group);
                cached.Group    = GetDevice()->CreateBindGroup(group);
                cached.Images   = images;
                cached.Samplers = std::move(samplers);
            }
            if (bindings.Images != images)
            {
                RetireMaterialGroup(bindings, bindings.Group);
                bindings.Group.reset();
            }
            bindings.Images = std::move(images);
            return save(cached.Group);
        }
        if (!bindings.Group || bindings.Images != images)
        {
            auto& retired = bindings.RetiredGroups;
            retired.erase(std::remove_if(retired.begin(), retired.end(), [](const auto& g) { return g.expired(); }),
                          retired.end());
            RetireMaterialGroup(bindings, bindings.Group);
            bindings.Group  = GetDevice()->CreateBindGroup(group);
            bindings.Images = std::move(images);
        }
        return save(bindings.Group);
    }

    namespace
    {
        struct MaterialSlotPool
        {
            explicit MaterialSlotPool(uint32_t capacity) : Capacity(capacity) { Free.reserve(capacity); }
            uint32_t              Capacity, Next = 0;
            std::vector<uint32_t> Free;
        };
        struct MaterialSlot
        {
            std::shared_ptr<MaterialSlotPool> Pool;
            uint32_t                          Index = 0;
            ~MaterialSlot()
            {
                if (Pool)
                    Pool->Free.push_back(Index);
            }
        };
        bool AllocateMaterialSlot(MaterialSlot& slot, const std::shared_ptr<MaterialSlotPool>& pool)
        {
            if (!pool->Free.empty())
            {
                slot.Index = pool->Free.back();
                pool->Free.pop_back();
            }
            else if (pool->Next < pool->Capacity)
                slot.Index = pool->Next++;
            else
                return false;
            slot.Pool = pool;
            return true;
        }
        struct MaterialTextureSlot
        {
            MaterialSlot                                    Slot;
            RenderHardware::Handle<RenderHardware::Texture> Image;
            RenderHardware::Handle<RenderHardware::Sampler> Sampler;
        };
        struct StandardMaterialRow
        {
            std::array<std::byte, 192> Parameters {};
            std::array<uint32_t, 13>   Textures {};
            float                      AlphaCutoff = 0;
            std::array<std::byte, 8> Padding {};
        };
        static_assert(sizeof(StandardMaterialRow) == 256 && offsetof(StandardMaterialRow, Textures) == 192 &&
                      offsetof(StandardMaterialRow, AlphaCutoff) == 244);

        struct MaterialRowSlot
        {
            MaterialSlot                                        Slot;
            std::array<std::shared_ptr<MaterialTextureSlot>, 13> Textures;
            StandardMaterialRow                                 Row;
        };
    } // namespace

    class BindlessMaterialTable
    {
    public:
        explicit BindlessMaterialTable(RenderHardware::Device& device)
        {
            using namespace RenderHardware;
            const auto limit = device.GetBindlessTextureLimit();
            Textures         = std::make_shared<MaterialSlotPool>(limit);
            Rows             = std::make_shared<MaterialSlotPool>(4096);
            Parameters       = device.CreateBuffer({sizeof(StandardMaterialRow) * Rows->Capacity,
                                                    BufferUsage::Storage,
                                                    MemoryUsage::Upload,
                                                    "Bindless material parameters"});
            Layout           = device.CreateBindGroupLayout(
                {1, {{0, BindingType::ReadOnlyStorageBuffer}, {1, BindingType::CombinedTextureSampler, limit}}});
            Group = device.CreateBindGroup({Layout, {{0, Parameters}}});
        }
        std::shared_ptr<MaterialTextureSlot> Texture(RenderHardware::Device&               device,
                                                     const RenderHardware::BindGroupEntry& entry)
        {
            const auto key = std::make_pair(reinterpret_cast<uintptr_t>(entry.TextureResource.get()),
                                            reinterpret_cast<uintptr_t>(entry.SamplerResource.get()));
            if (const auto found = Images.find(key); found != Images.end())
                if (auto cached = found->second.lock())
                    return cached;
            auto slot = std::make_shared<MaterialTextureSlot>();
            if (!AllocateMaterialSlot(slot->Slot, Textures))
                return {};
            slot->Image   = entry.TextureResource;
            slot->Sampler = entry.SamplerResource;
            device.WriteBindlessTexture(Group, 1, slot->Slot.Index, slot->Image, slot->Sampler);
            Images[key] = slot;
            return slot;
        }
        void Prune()
        {
            for (auto it = Images.begin(); it != Images.end();)
                it = it->second.expired() ? Images.erase(it) : std::next(it);
        }
        std::shared_ptr<MaterialSlotPool>                                             Rows, Textures;
        RenderHardware::Handle<RenderHardware::Buffer>                                Parameters;
        RenderHardware::Handle<RenderHardware::BindGroupLayout>                       Layout;
        RenderHardware::Handle<RenderHardware::BindGroup>                             Group;
        RenderHardware::Handle<RenderHardware::Shader>                                ShadowProgram;
        std::map<std::pair<uintptr_t, uintptr_t>, std::weak_ptr<MaterialTextureSlot>> Images;
    };

    std::shared_ptr<BindlessMaterial>
    RenderAssetCache::GetBindlessMaterial(const GpuShader& shader, const GpuMaterialBindings& bindings, float mipBias)
    {
        auto device = GetDevice();
        if (!device->GetBindlessTextureLimit() || !IsStandardShader(bindings.Shader) || bindings.Defaults.size() != 1)
            return {};
        RenderHardware::BindGroupDesc resolved;
        bool                          complete;
        const auto                    classic = GetMaterialGroup(shader, bindings, &complete, mipBias, &resolved);
        if (!classic || !complete)
            return {};
        const auto&         bytes = bindings.Defaults.front().Bytes;
        StandardMaterialRow row;
        row.AlphaCutoff = bindings.Render.AlphaCutoff;
        if (resolved.Entries.size() != 14 || bytes.size() > row.Parameters.size())
            return {};
        std::memcpy(row.Parameters.data(), bytes.data(), bytes.size());
        try
        {
            if (!m_BindlessMaterials)
                m_BindlessMaterials = std::make_shared<BindlessMaterialTable>(*device);
            auto&      table   = *m_BindlessMaterials;
            auto&      cached  = bindings.Bindless[mipBias];
            auto       old     = cached ? std::static_pointer_cast<MaterialRowSlot>(cached->Slots) : nullptr;
            const bool current = old && old->Slot.Pool == table.Rows;
            std::array<std::shared_ptr<MaterialTextureSlot>, 13> textures;
            for (const auto& entry : resolved.Entries)
                if (entry.TextureResource)
                {
                    if (entry.Slot < 1 || entry.Slot > textures.size())
                        return {};
                    const size_t index = entry.Slot - 1;
                    textures[index]    = table.Texture(*device, entry);
                    if (!textures[index])
                        return {};
                    row.Textures[index] = textures[index]->Slot.Index;
                }
            if (std::any_of(textures.begin(), textures.end(), [](const auto& texture) { return !texture; }))
                return {};
            if (current && old->Textures == textures && old->Row.Parameters == row.Parameters &&
                old->Row.AlphaCutoff == row.AlphaCutoff && cached->ClassicGroup == classic)
                return cached;
            auto next = current && cached.use_count() == 1 ? std::move(old) : std::make_shared<MaterialRowSlot>();
            if (!next->Slot.Pool && !AllocateMaterialSlot(next->Slot, table.Rows))
                return {};
            auto material          = std::make_shared<BindlessMaterial>();
            material->Index        = next->Slot.Index;
            material->Features = bindings.StandardFeatures();
            material->UsesSurfaceMaps = bindings.UsesSurfaceMaps();
            material->Transmission = bindings.UsesTransmission();
            material->BaseColorTexture = row.Textures[0];
            material->EmissionTexture = row.Textures[4];
            std::memcpy(&material->AlphaFactor, row.Parameters.data() + 3 * sizeof(float), sizeof(float));
            material->ClassicGroup = classic;
            static_assert(std::tuple_size_v<decltype(material->Images)> == std::tuple_size_v<decltype(textures)>);
            for (size_t i = 0; i < textures.size(); ++i)
                material->Images[i] = textures[i]->Image;
            table.Parameters->Write(size_t(material->Index) * sizeof(row), &row, sizeof(row));
            next->Row       = row;
            next->Textures  = std::move(textures);
            material->Slots = std::move(next);
            cached          = material;
            return material;
        }
        catch (const std::runtime_error&)
        {
            return {}; // Driver pool exhaustion can occur with several live renderer caches.
        }
    }

    RenderHardware::Handle<RenderHardware::BindGroup> RenderAssetCache::GetBindlessMaterialGroup() const
    {
        return m_BindlessMaterials ? m_BindlessMaterials->Group : nullptr;
    }
    RenderHardware::Handle<RenderHardware::BindGroupLayout> RenderAssetCache::GetBindlessMaterialLayout() const
    {
        return m_BindlessMaterials->Layout;
    }
    RenderHardware::Handle<RenderHardware::Shader> RenderAssetCache::GetBindlessShadowProgram(const ShaderData& code)
    {
        auto& program = m_BindlessMaterials->ShadowProgram;
        if (!program)
            program = GetDevice()->CreateShader(code);
        return program;
    }

    const RenderHardware::Handle<RenderHardware::Shader>&
    RenderAssetCache::GetInstancedProgram(const RenderHardware::Handle<RenderHardware::Shader>& program)
    {
        auto& entry = m_InstancedPrograms[program.get()];
        if (entry.Source.expired())
        {
            try
            {
                entry.Variant = MakeInstancedMaterialProgram(*GetDevice(), *program);
                entry.Source  = program;
            }
            catch (const RenderHardware::AllocationFailure&)
            {
                // This variant is optional. Keep the individual draws and retry on demand.
                entry.Variant.reset();
            }
        }
        return entry.Variant;
    }

    void RenderAssetCache::KeepShadersResident(const std::shared_ptr<const std::set<AssetID>>& shaders)
    {
        m_ResidentShaderSets.emplace_back(shaders);
    }

    void RenderAssetCache::BeginFrame(uint64_t unusedFrames)
    {
        KANS_PROFILE_SCOPE("Render asset cache frame maintenance");
        for (auto it = m_BiasedSamplers.begin(); it != m_BiasedSamplers.end();)
            it = it->second.use_count() == 1 ? m_BiasedSamplers.erase(it) : std::next(it);
        m_FullTextureUploadMilliseconds = 0;
        // One submission for all edited pictures. Command lists retain each staging
        // buffer until its copy finishes, including when the script releases early.
        size_t uploadBytes  = 0;
        bool   havePictures = false;
        auto   aligned      = [](size_t bytes) { return (bytes + 255) & ~size_t(255); };
        auto   dirty        = [](const auto& entry) {
            return entry.Source && entry.Value && *entry.Value && !entry.Source->Resident().RenderTexture &&
                   entry.Uploaded != entry.Source->UpdateRequests();
        };
        for (auto& [id, entry] : m_Textures)
            if (id.IsRuntime())
            {
                if (!m_Assets.GetLoaded<TextureAsset>(id))
                {
                    entry.Source.reset();
                    entry.Value.reset();
                    continue;
                }
                havePictures = true;
                if (dirty(entry))
                    uploadBytes += aligned(entry.Source->Resident().Mips.front().Pixels.size());
            }
        if (!havePictures)
        {
            m_PictureUploads.clear();
            std::vector<std::byte>().swap(m_PictureRows);
        }
        if (uploadBytes)
        {
            using namespace RenderHardware;
            auto device = GetDevice();
            auto copies = device->CreateCommandList();
            auto it     = std::find_if(m_PictureUploads.begin(), m_PictureUploads.end(), [](const auto& buffer) {
                return buffer.use_count() == 1;
            });
            if (it == m_PictureUploads.end() || (*it)->GetDesc().Bytes < uploadBytes)
            {
                auto buffer = device->CreateBuffer({uploadBytes, BufferUsage::CopySource, MemoryUsage::Upload});
                if (it == m_PictureUploads.end())
                    it = m_PictureUploads.insert(it, std::move(buffer));
                else
                    *it = std::move(buffer);
            }
            size_t offset = 0;
            for (auto& [id, entry] : m_Textures)
            {
                if (!id.IsRuntime() || !dirty(entry))
                    continue;
                const auto&  data   = entry.Source->Resident();
                const auto&  pixels = data.Mips.front().Pixels;
                const size_t row    = pixels.size() / data.Height;
                const auto*  source = pixels.data();
                if (data.Origin == TextureOrigin::TopLeft)
                {
                    m_PictureRows.resize(pixels.size());
                    for (size_t y = 0; y < data.Height; ++y)
                        std::memcpy(m_PictureRows.data() + y * row, source + (data.Height - 1 - y) * row, row);
                    source = m_PictureRows.data();
                }
                (*it)->Write(offset, source, pixels.size());
                auto image = (*entry.Value)->GetResource();
                copies->CopyBufferToTexture(*it, offset, image);
                if (image->GetDesc().MipLevels > 1)
                    copies->GenerateMips(image);
                offset += aligned(pixels.size());
                entry.Uploaded = entry.Source->UpdateRequests();
            }
            device->Submit(copies);
        }
        for (auto it = m_InstanceBindings.begin(); it != m_InstanceBindings.end();)
            if (it->second.Source.expired() || it->second.Base.expired() ||
                m_Frame - it->second.LastUsedFrame > unusedFrames)
                it = m_InstanceBindings.erase(it);
            else
                ++it;

        for (auto it = m_InstancedPrograms.begin(); it != m_InstancedPrograms.end();)
            it = it->second.Source.expired() ? m_InstancedPrograms.erase(it) : std::next(it);

        m_PendingRenderTextures.clear();
        // Submitted commands retain immutable resources until their frame fence
        // retires. Mutable streams/palettes select only unreferenced pool entries.
        ++m_Frame;
        for (auto it = m_Palettes.begin(); it != m_Palettes.end();)
            if (it->second.Source.expired() || m_Frame - it->second.Frame > unusedFrames)
                it = m_Palettes.erase(it);
            else
                ++it;
        for (auto it = m_Streams.begin(); it != m_Streams.end();)
            if (it->second.Source.expired())
                it = m_Streams.erase(it);
            else
                ++it;
        for (auto it = m_EditableMeshes.begin(); it != m_EditableMeshes.end();)
            if (it->second.Source.expired())
            {
                it = m_EditableMeshes.erase(it);
                ++m_EditableStats.Releases;
            }
            else
                ++it;
        auto evict = [&](auto& entries) {
            for (auto it = entries.begin(); it != entries.end();)
                it = m_Frame - it->second.LastUsedFrame > unusedFrames ? entries.erase(it) : std::next(it);
        };
        evict(m_Models);
        evict(m_Meshes);
        if (m_StaticGeometry)
            m_StaticGeometry->Reclaim();
        evict(m_Materials);
        for (auto it = m_Textures.begin(); it != m_Textures.end();)
        {
            if (m_Frame - it->second.LastUsedFrame <= unusedFrames)
            {
                ++it;
                continue;
            }
            m_TextureStreaming.Remove(it->first);
            it = m_Textures.erase(it);
        }
        for (auto it = m_RenderTextures.begin(); it != m_RenderTextures.end();)
            it = !m_Textures.count(it->first) ? m_RenderTextures.erase(it) : std::next(it);
        for (auto it = m_VideoTextures.begin(); it != m_VideoTextures.end();)
            it = !m_Textures.count(it->first) ? m_VideoTextures.erase(it) : std::next(it);
        m_ResidentShaderSets.erase(std::remove_if(m_ResidentShaderSets.begin(),
                                                  m_ResidentShaderSets.end(),
                                                  [](const auto& shaders) { return shaders.expired(); }),
                                   m_ResidentShaderSets.end());
        for (auto it = m_Shaders.begin(); it != m_Shaders.end();)
        {
            if (m_Frame - it->second.LastUsedFrame <= unusedFrames ||
                std::any_of(m_ResidentShaderSets.begin(), m_ResidentShaderSets.end(), [&](const auto& resident) {
                    auto shaders = resident.lock();
                    return shaders && shaders->count(it->first);
                }))
                ++it;
            else
                it = m_Shaders.erase(it);
        }
        evict(m_Bindings);
        evict(m_StandardBindings);
        if (m_BindlessMaterials)
            m_BindlessMaterials->Prune();
    }

    void RenderAssetCache::Clear()
    {
        ++m_MaterialSamplerRevision;
        m_Palettes.clear();
        Deformations.reset();
        m_InstanceBindings.clear();
        m_InstancedPrograms.clear();
        m_BindlessMaterials.reset();

        m_Models.clear();
        m_Meshes.clear();
        m_StaticGeometry.reset();
        m_EditableStats.Releases += m_EditableMeshes.size();
        m_EditableMeshes.clear();
        m_Streams.clear();
        m_Materials.clear();
        m_PictureUploads.clear();
        m_PictureRows.clear();
        m_Textures.clear();
        m_TextureStreaming.Clear();
        m_RenderTextures.clear();
        m_VideoTextures.clear();
        m_VideoPipeline.reset();
        m_VideoLayout.reset();
        m_VideoSampler.reset();
        m_MaterialParameterBuffers.clear();
        m_EmptyMaterialParameters.reset();
        m_EmptyClusterLights.reset();
        m_EmptyVolume.reset();
        m_PendingRenderTextures.clear();
        m_Shaders.clear();
        m_Bindings.clear();
        m_StandardBindings.clear();
        m_FallbackTextures = {};
        m_WhiteAO.reset();
        m_MaterialSampler.reset();
        m_TextureSamplers.clear();
        m_ProductSamplers.clear();
        m_TileSamplers.clear();
        m_BiasedSamplers.clear();
        m_ShadowFallback.reset();
        m_AreaLightFallback.reset();
    }
} // namespace Kans

#include "Kans3D/Renderer/Lighting/ClusterLights.h"
#include "Kans3D/Renderer/Lighting/ShadowMaps.h"
namespace Kans
{
    RenderHardware::Handle<RenderHardware::Buffer> RenderAssetCache::GetEmptyClusterLights()
    {
        if (!m_EmptyClusterLights)
            m_EmptyClusterLights = CreateEmptyClusterLights(*GetDevice());
        return m_EmptyClusterLights;
    }
    std::shared_ptr<ShadowResources> RenderAssetCache::GetShadowFallback()
    {
        if (!m_ShadowFallback)
            m_ShadowFallback = CreateShadowFallback(*GetDevice());
        return m_ShadowFallback;
    }
} // namespace Kans
