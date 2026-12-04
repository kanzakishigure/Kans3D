#include "kspch.h"
#include "RenderGraph.h"
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <exception>
#include <queue>
#include <stdexcept>
#include "Kans3D/Core/Debug/ApplicationFrameProfile.h"
#include "Kans3D/Core/ParallelFor.h"
#include "Kans3D/RHI/ProfileSubmission.h"
#include "GraphCapture.h"

namespace Kans
{
    namespace
    {
        unsigned RecordingWorkerCount(unsigned requested)
        {
            if (!requested)
                if (const char* value = std::getenv("KANS_RENDER_RECORD_WORKERS"))
                {
                    const std::string_view text(value);
                    const auto             result = std::from_chars(text.data(), text.data() + text.size(), requested);
                    if (result.ec != std::errc {} || result.ptr != text.data() + text.size())
                        requested = 0;
                }
            // Serial by default: on scenes with small passes (Stellar: ~520 draws over ~215 passes) the
            // parallel dispatch and encoding overhead outweighs the recording it spreads. Opt in with
            // SetRecordingWorkers or KANS_RENDER_RECORD_WORKERS until passes are split by draw count.
            const auto hardware = (std::max)(1u, std::thread::hardware_concurrency());
            return (std::min)({requested ? requested : 1u, hardware, RenderHardware::MaxGraphRecordingWorkers});
        }

        bool Equal(const RenderHardware::TextureDesc& a, const RenderHardware::TextureDesc& b)
        {
            return a.Width == b.Width && a.Height == b.Height && a.MipLevels == b.MipLevels &&
                   a.Dimension == b.Dimension && a.ArrayLayers == b.ArrayLayers && a.PixelFormat == b.PixelFormat &&
                   a.Usage == b.Usage && a.Samples == b.Samples && a.Depth == b.Depth;
        }
        bool Equal(const RenderHardware::BufferDesc& a, const RenderHardware::BufferDesc& b)
        {
            return a.Bytes == b.Bytes && a.Usage == b.Usage && a.Memory == b.Memory;
        }
        bool Reads(GraphAccess a)
        {
            return a == GraphAccess::SampledRead || a == GraphAccess::TransferRead ||
                   a == GraphAccess::ColorReadWrite || a == GraphAccess::DepthReadWrite ||
                   a == GraphAccess::StorageRead || a == GraphAccess::StorageReadWrite ||
                   a == GraphAccess::IndirectRead || a == GraphAccess::VertexRead || a == GraphAccess::IndexRead ||
                   a == GraphAccess::UniformRead;
        }
        bool Writes(GraphAccess a)
        {
            return a == GraphAccess::ColorWrite || a == GraphAccess::ColorReadWrite || a == GraphAccess::DepthWrite ||
                   a == GraphAccess::DepthReadWrite || a == GraphAccess::TransferWrite ||
                   a == GraphAccess::StorageWrite || a == GraphAccess::StorageReadWrite;
        }
        void Validate(const RenderHardware::BufferDesc& d, GraphAccess a, const std::string& name)
        {
            using namespace RenderHardware;
            BufferUsage needed;
            switch (a)
            {
                case GraphAccess::StorageRead:
                case GraphAccess::StorageWrite:
                case GraphAccess::StorageReadWrite:
                    needed = BufferUsage::Storage;
                    break;
                case GraphAccess::IndirectRead:
                    needed = BufferUsage::Indirect;
                    break;
                case GraphAccess::VertexRead:
                    needed = BufferUsage::Vertex;
                    break;
                case GraphAccess::IndexRead:
                    needed = BufferUsage::Index;
                    break;
                case GraphAccess::UniformRead:
                    needed = BufferUsage::Uniform;
                    break;
                case GraphAccess::TransferRead:
                    needed = BufferUsage::CopySource;
                    break;
                case GraphAccess::TransferWrite:
                    needed = BufferUsage::CopyDestination;
                    break;
                default:
                    throw std::invalid_argument("RenderGraph: incompatible buffer access '" + name + "'");
            }
            if (!(uint32_t(d.Usage) & uint32_t(needed)))
                throw std::invalid_argument("RenderGraph: incompatible buffer usage '" + name + "'");
        }
        void Validate(const RenderHardware::TextureDesc& d, GraphAccess a, const std::string& name)
        {
            using namespace RenderHardware;
            if (a == GraphAccess::IndirectRead || a == GraphAccess::VertexRead || a == GraphAccess::IndexRead ||
                a == GraphAccess::UniformRead)
                throw std::invalid_argument("RenderGraph: buffer access on texture '" + name + "'");
            TextureUsage needed = (a == GraphAccess::StorageRead || a == GraphAccess::StorageWrite ||
                                   a == GraphAccess::StorageReadWrite) ?
                                      TextureUsage::Storage :
                                  a == GraphAccess::SampledRead   ? TextureUsage::Sampled :
                                  a == GraphAccess::TransferRead  ? TextureUsage::CopySource :
                                  a == GraphAccess::TransferWrite ? TextureUsage::CopyDestination :
                                  (a == GraphAccess::DepthWrite || a == GraphAccess::DepthReadWrite) ?
                                                                    TextureUsage::DepthStencil :
                                                                    TextureUsage::RenderTarget;
            const bool   depth  = d.PixelFormat == Format::Depth24Stencil8 || d.PixelFormat == Format::Depth32Float;
            if (!(uint32_t(d.Usage) & uint32_t(needed)) || (needed == TextureUsage::DepthStencil && !depth) ||
                (needed == TextureUsage::RenderTarget && depth))
                throw std::invalid_argument("RenderGraph: incompatible access for texture '" + name + "'");
        }
    } // namespace
    std::vector<RenderHardware::Handle<RenderHardware::Texture>>
    TransientTexturePool::Acquire(const std::vector<RenderHardware::TextureDesc>& descriptions, const Factory& create)
    {
        // A frame without transient consumers (e.g. deselection) must not discard
        // allocations needed again at the same viewport on the next frame.
        if (descriptions.empty())
            return {};
        if (descriptions.size() == m_Textures.size() &&
            std::equal(descriptions.begin(),
                       descriptions.end(),
                       m_Textures.begin(),
                       [](const auto& desc, const auto& texture) { return Equal(desc, texture->GetDesc()); }))
            return m_Textures;
        std::vector<RenderHardware::Handle<RenderHardware::Texture>> textures;
        textures.reserve(descriptions.size());
        std::vector<bool>                                            used(m_Textures.size(), false);
        for (const auto& desc : descriptions)
        {
            RenderHardware::Handle<RenderHardware::Texture> image;
            for (size_t i = 0; i < m_Textures.size(); ++i)
                if (!used[i] && Equal(desc, m_Textures[i]->GetDesc()))
                {
                    used[i] = true;
                    image   = m_Textures[i];
                    break;
                }
            if (!image)
                image = create(desc);
            if (!image || !Equal(desc, image->GetDesc()))
                throw std::invalid_argument("RenderGraph: texture factory returned an incompatible allocation");
            textures.push_back(std::move(image));
        }
        m_Textures = textures;
        return textures;
    }
    std::vector<RenderHardware::Handle<RenderHardware::Buffer>>
    TransientBufferPool::Acquire(const std::vector<RenderHardware::BufferDesc>& descriptions, const Factory& create)
    {
        if (descriptions.empty())
            return {};
        if (descriptions.size() == m_Buffers.size() &&
            std::equal(
                descriptions.begin(), descriptions.end(), m_Buffers.begin(), [](const auto& desc, const auto& buffer) {
                    return Equal(desc, buffer->GetDesc());
                }))
            return m_Buffers;
        std::vector<RenderHardware::Handle<RenderHardware::Buffer>> buffers;
        buffers.reserve(descriptions.size());
        std::vector<bool>                                           used(m_Buffers.size());
        for (const auto& desc : descriptions)
        {
            RenderHardware::Handle<RenderHardware::Buffer> buffer;
            for (size_t i = 0; i < m_Buffers.size(); ++i)
                if (!used[i] && Equal(desc, m_Buffers[i]->GetDesc()))
                {
                    used[i] = true;
                    buffer  = m_Buffers[i];
                    break;
                }
            if (!buffer)
                buffer = create(desc);
            if (!buffer || !Equal(desc, buffer->GetDesc()))
                throw std::invalid_argument("RenderGraph: incompatible buffer allocation");
            buffers.push_back(std::move(buffer));
        }
        m_Buffers = buffers;
        return buffers;
    }
    GraphBuffer RenderGraph::ImportBuffer(std::string name, RenderHardware::Handle<RenderHardware::Buffer> buffer)
    {
        if (!buffer)
            throw std::invalid_argument("RenderGraph: null imported buffer");
        const auto* identity = buffer.get();
        if (const auto existing = m_ImportedBuffers.find(identity); existing != m_ImportedBuffers.end())
            return existing->second;
        auto  handle      = CreateBuffer(std::move(name), buffer->GetDesc());
        auto& resource    = m_Resources[handle.Index];
        resource.Imported = true;
        resource.Data     = std::move(buffer);
        m_ImportedBuffers.emplace(identity, handle);
        return handle;
    }
    GraphBuffer RenderGraph::CreateBuffer(std::string name, RenderHardware::BufferDesc description)
    {
        if (!description.Bytes || !uint32_t(description.Usage))
            throw std::invalid_argument("RenderGraph: invalid buffer description");
        m_Compiled = false;
        Resource resource;
        resource.Name              = std::move(name);
        resource.IsBuffer          = true;
#ifndef KS_DIST
        if (!resource.Name.empty())
            description.DebugName = resource.Name;
#endif
        resource.BufferDescription = std::move(description);
        m_Resources.push_back(std::move(resource));
        return {uint32_t(m_Resources.size() - 1)};
    }
    void RenderGraph::ExportBuffer(GraphBuffer buffer)
    {
        if (buffer.Index >= m_Resources.size() || !m_Resources[buffer.Index].IsBuffer)
            throw std::invalid_argument("RenderGraph: invalid exported buffer");
        m_Compiled                         = false;
        m_Resources[buffer.Index].Exported = true;
    }
    void TransientTexturePool::DiscardMultisampled()
    {
        m_Textures.erase(std::remove_if(m_Textures.begin(),
                                        m_Textures.end(),
                                        [](const auto& t) { return t->GetDesc().Samples > 1; }),
                         m_Textures.end());
    }
    GraphTexture RenderGraph::ImportTexture(std::string name, RenderHardware::Handle<RenderHardware::Texture> image)
    {
        if (!image)
            throw std::invalid_argument("RenderGraph: null imported texture '" + name + "'");
        // One logical identity for an imported image, so repeated sampling creates real dependencies.
        const auto* identity = image.get();
        if (const auto existing = m_ImportedTextures.find(identity); existing != m_ImportedTextures.end())
            return existing->second;
        m_Compiled = false;
        const auto handle = uint32_t(m_Resources.size());
        auto       desc   = image->GetDesc();
        m_Resources.push_back({std::move(name), desc, std::move(image), true, false});
        m_ImportedTextures.emplace(identity, handle);
        return handle;
    }
    GraphTexture RenderGraph::CreateTexture(std::string name, RenderHardware::TextureDesc desc)
    {
        if (!desc.Width || !desc.Height || !desc.Depth ||
            (desc.Dimension == RenderHardware::TextureDimension::Texture3D ? desc.ArrayLayers != 1 : desc.Depth != 1) ||
            !desc.MipLevels || !desc.ArrayLayers ||
            (desc.Dimension == RenderHardware::TextureDimension::Cube && desc.ArrayLayers != 1) ||
            (desc.Dimension == RenderHardware::TextureDimension::Cube && desc.Width != desc.Height))
            throw std::invalid_argument("RenderGraph: invalid texture description '" + name + "'");
        m_Compiled = false;
#ifndef KS_DIST
        if (!name.empty())
            desc.DebugName = name;
#endif
        m_Resources.push_back({std::move(name), std::move(desc), {}, false, false});
        return uint32_t(m_Resources.size() - 1);
    }
    GraphPass RenderGraph::AddPass(std::string           name,
                                   std::vector<GraphUse> uses,
                                   Record                record,
                                   bool                  sideEffect,
                                   GraphPassKind         kind,
                                   Recording             recording)
    {
        m_Compiled = false;
        m_Passes.push_back({std::move(name), std::move(uses), std::move(record), sideEffect, {}});
        m_Passes.back().Kind = kind;
        m_Passes.back().RecordingMode = recording;
        return uint32_t(m_Passes.size() - 1);
    }
    GraphPass RenderGraph::AddRecordedPass(std::string                                         name,
                                           std::vector<GraphUse>                               uses,
                                           RenderHardware::Handle<RenderHardware::CommandList> commands,
                                           std::optional<double>                               cpuRecordMilliseconds,
                                           GraphPassKind                                       kind)
    {
        if (!commands)
            throw std::invalid_argument("RenderGraph: null recorded commands");
        auto pass                            = AddPass(std::move(name), std::move(uses), {}, false, kind);
        m_Passes[pass].Commands = std::move(commands);
        m_Passes[pass].CpuRecordMilliseconds = cpuRecordMilliseconds;
        return pass;
    }
    void RenderGraph::DependsOn(GraphPass pass, GraphPass prerequisite)
    {
        if (pass >= m_Passes.size() || prerequisite >= m_Passes.size())
            throw std::invalid_argument("RenderGraph: invalid pass dependency");
        m_Compiled = false;
        m_Passes[pass].Dependencies.push_back(prerequisite);
    }
    void RenderGraph::AddUse(GraphPass pass, GraphUse use)
    {
        m_Passes.at(pass).Uses.push_back(use);
        m_Compiled = false;
    }
    void RenderGraph::ExportTexture(GraphTexture texture)
    {
        if (texture >= m_Resources.size() || m_Resources[texture].IsBuffer)
            throw std::invalid_argument("RenderGraph: invalid exported texture");
        m_Compiled                    = false;
        m_Resources[texture].Exported = true;
    }
    void RenderGraph::OrderAfter(GraphPass pass, GraphPass predecessor)
    {
        if (pass >= m_Passes.size() || predecessor >= m_Passes.size() || pass == predecessor)
            throw std::invalid_argument("RenderGraph: invalid ordering predecessor");
        m_Compiled                      = false;
        m_Passes[pass].OrderPredecessor = predecessor;
    }
    const RenderGraph::CompiledPlan& RenderGraph::Plan() const
    {
        static const CompiledPlan empty;
        return m_Plan ? *m_Plan : empty;
    }
    void RenderGraph::ReserveDeclarations(const CompileCache& cache)
    {
        if (!cache.m_Plan)
            return;
        m_Passes.reserve(cache.m_Plan->Passes.size());
        m_Resources.reserve(cache.m_Plan->Resources.size());
        m_ImportedTextures.reserve(cache.m_TextureImports);
        m_ImportedBuffers.reserve(cache.m_BufferImports);
    }
    bool RenderGraph::Matches(const CompiledPlan& plan) const
    {
        KANS_PROFILE_SCOPE("FrameGraph match structural key");
        if (m_Passes.size() != plan.Passes.size() || m_Resources.size() != plan.Resources.size())
            return false;
        for (size_t r = 0; r < m_Resources.size(); ++r)
        {
            const auto& resource = m_Resources[r];
            const auto& compiled = plan.Resources[r];
            const auto& key      = plan.ResourceKeys[r];
            if (resource.Imported != compiled.Imported || resource.IsBuffer != compiled.IsBuffer ||
                resource.Exported != key.Exported || resource.Name != compiled.Name)
                return false;
            if (resource.Imported)
            {
                const auto* identity = resource.IsBuffer ? static_cast<const void*>(resource.Data.get()) :
                                                           static_cast<const void*>(resource.Image.get());
                if (key.Import.lock().get() != identity)
                    return false;
            }
            if (resource.IsBuffer ? !Equal(resource.BufferDescription, compiled.BufferDescription) ||
                                        resource.BufferDescription.DebugName != compiled.BufferDescription.DebugName :
                                    !Equal(resource.Description, compiled.Description) ||
                                        resource.Description.DebugName != compiled.Description.DebugName)
                return false;
        }
        for (size_t p = 0; p < m_Passes.size(); ++p)
        {
            const auto& pass     = m_Passes[p];
            const auto& compiled = plan.Passes[p];
            const auto& key      = plan.PassKeys[p];
            if (pass.Name != compiled.Name || pass.Kind != compiled.Kind || pass.Uses != compiled.Uses ||
                pass.SideEffect != key.SideEffect || pass.RecordingMode != key.RecordingMode ||
                pass.OrderPredecessor != key.OrderPredecessor || pass.Dependencies != key.Dependencies ||
                bool(pass.Commands) != key.Recorded)
                return false;
        }
        return true;
    }
    void RenderGraph::BindPlan(std::shared_ptr<const CompiledPlan> plan)
    {
        if (plan->Order.size() < m_Submitted.size() ||
            !std::equal(m_Submitted.begin(), m_Submitted.end(), plan->Order.begin()))
            throw std::invalid_argument("RenderGraph: new dependencies reorder an already submitted prefix");
        m_Statistics.clear();
        m_Statistics.reserve(plan->Passes.size());
        for (size_t p = 0; p < plan->Passes.size(); ++p)
        {
            const auto& info = plan->Passes[p];
            const auto& pass = m_Passes[p];
            m_Statistics.push_back(
                {info.ID, info.Name, info.ExecutionIndex, info.Culled, pass.CpuRecordMilliseconds, {}, pass.Draws});
            m_Statistics.back().Kind = info.Kind;
        }
        m_Plan     = std::move(plan);
        m_Compiled = true;
    }
    void RenderGraph::Compile(CompileCache* cache)
    {
        KANS_PROFILE_SCOPE("FrameGraph compile");
        m_Compiled = false;
        const auto* setting = cache ? std::getenv("KANS_RENDER_GRAPH_REUSE") : nullptr;
        const bool  reuse   = cache && (!setting || std::string_view(setting) != "0");
        if (reuse && cache->m_Plan && Matches(*cache->m_Plan))
        {
            KANS_PROFILE_SCOPE("FrameGraph reuse compiled plan");
            BindPlan(cache->m_Plan);
            ++cache->m_Reuses;
            return;
        }

        auto plan = std::make_shared<CompiledPlan>();
        CompilePlan(*plan);
        if (reuse)
        {
            plan->PassKeys.reserve(m_Passes.size());
            for (const auto& pass : m_Passes)
                plan->PassKeys.push_back({pass.Dependencies,
                                          pass.OrderPredecessor,
                                          pass.RecordingMode,
                                          pass.SideEffect,
                                          bool(pass.Commands)});
            plan->ResourceKeys.reserve(m_Resources.size());
            for (const auto& resource : m_Resources)
            {
                std::weak_ptr<const void> imported;
                if (resource.Imported)
                {
                    if (resource.IsBuffer)
                        imported = resource.Data;
                    else
                        imported = resource.Image;
                }
                plan->ResourceKeys.push_back({std::move(imported), resource.Exported});
            }
        }
        BindPlan(std::move(plan));
        if (cache)
        {
            ++cache->m_FullCompiles;
            cache->m_Plan           = reuse ? m_Plan : nullptr;
            cache->m_TextureImports = m_ImportedTextures.size();
            cache->m_BufferImports  = m_ImportedBuffers.size();
        }
    }
    void RenderGraph::CompilePlan(CompiledPlan& plan) const
    {
        const uint32_t                     count = uint32_t(m_Passes.size()), none = uint32_t(-1);
        std::vector<std::vector<GraphPass>> edges(count), inputs(count);
        std::vector<uint32_t>              latest(m_Resources.size(), none), firstWriter(m_Resources.size(), none);
        std::vector<std::vector<uint32_t>> readers(m_Resources.size());
        std::vector<uint32_t>               seen(m_Resources.size(), none);
        {
            KANS_PROFILE_SCOPE("FrameGraph validate uses and build dependencies");
            for (uint32_t p = 0; p < count; ++p)
            {
                for (auto use : m_Passes[p].Uses)
                {
                    if (use.Texture >= m_Resources.size())
                        throw std::invalid_argument("RenderGraph: invalid texture in pass '" + m_Passes[p].Name + "'");
                    if (seen[use.Texture] == p)
                        throw std::invalid_argument("RenderGraph: duplicate texture use in pass '" + m_Passes[p].Name +
                                                    "'");
                    seen[use.Texture]    = p;
                    const auto& resource = m_Resources[use.Texture];
                    if (use.IsBuffer != resource.IsBuffer)
                        throw std::invalid_argument("RenderGraph: resource handle type mismatch");
                    if (m_Passes[p].Kind != GraphPassKind::Graphics &&
                        (use.Access == GraphAccess::ColorWrite || use.Access == GraphAccess::ColorReadWrite ||
                         use.Access == GraphAccess::DepthWrite || use.Access == GraphAccess::DepthReadWrite))
                        throw std::invalid_argument("RenderGraph: attachment access requires graphics pass");
                    if (m_Passes[p].Kind == GraphPassKind::Transfer && use.Access != GraphAccess::TransferRead &&
                        use.Access != GraphAccess::TransferWrite)
                        throw std::invalid_argument("RenderGraph: transfer pass requires transfer access");
                    if (resource.IsBuffer)
                        Validate(resource.BufferDescription, use.Access, resource.Name);
                    else
                        Validate(resource.Description, use.Access, resource.Name);
                    if (Writes(use.Access) && firstWriter[use.Texture] == none)
                        firstWriter[use.Texture] = p;
                }
            }
            auto edge = [&](uint32_t from, uint32_t to) {
                if (from != none && from != to)
                    edges[from].push_back(to);
            };
            for (uint32_t p = 0; p < count; ++p)
            {
                edge(m_Passes[p].OrderPredecessor, p);
                for (auto dependency : m_Passes[p].Dependencies)
                {
                    if (dependency == p)
                        throw std::invalid_argument("RenderGraph: cycle at pass '" + m_Passes[p].Name + "'");
                    edge(dependency, p);
                    inputs[p].push_back(dependency);
                }
                for (auto use : m_Passes[p].Uses)
                {
                    const auto r = use.Texture;
                    if (Reads(use.Access))
                    {
                        uint32_t producer = latest[r];
                        if (producer == none && !m_Resources[r].Imported)
                        {
                            producer = firstWriter[r];
                            if (producer == none || producer == p || Writes(use.Access))
                                throw std::invalid_argument("RenderGraph: read before initialization of texture '" +
                                                            m_Resources[r].Name + "' in pass '" + m_Passes[p].Name +
                                                            "'");
                        }
                        if (producer != none)
                        {
                            edge(producer, p);
                            inputs[p].push_back(producer);
                        }
                        readers[r].push_back(p);
                    }
                    if (Writes(use.Access))
                    {
                        edge(latest[r], p); // WAW; pure overwrite does not keep the older producer alive.
                        for (auto reader : readers[r])
                            if (!(latest[r] == none && !m_Resources[r].Imported && firstWriter[r] == p))
                                edge(reader, p); // WAR, including imported initial contents.
                        readers[r].clear();
                        latest[r] = p;
                    }
                }
            }
        }
        std::vector<uint32_t> sorted;
        {
            KANS_PROFILE_SCOPE("FrameGraph order passes");
            // Validate the whole graph before culling, with deterministic declaration-order ties.
            std::vector<uint32_t> indegree(count, 0);
            for (const auto& successors : edges)
                for (auto p : successors)
                    ++indegree[p];
            std::priority_queue<GraphPass, std::vector<GraphPass>, std::greater<GraphPass>> available;
            sorted.reserve(count);
            for (uint32_t p = 0; p < count; ++p)
                if (!indegree[p])
                    available.push(p);
            while (!available.empty())
            {
                const auto p = available.top();
                available.pop();
                sorted.push_back(p);
                for (auto next : edges[p])
                    if (!--indegree[next])
                        available.push(next);
            }
            if (sorted.size() != count)
                throw std::invalid_argument("RenderGraph: dependency cycle");
        }
        std::vector<bool>             live(count, false);
        {
            KANS_PROFILE_SCOPE("FrameGraph cull passes");
            const auto keep = [&](auto&& self, GraphPass p) -> void {
                if (p == none || live[p])
                    return;
                live[p] = true;
                for (auto dependency : inputs[p])
                    self(self, dependency);
            };
            for (uint32_t p = 0; p < count; ++p)
                if (m_Passes[p].SideEffect)
                    keep(keep, p);
            for (uint32_t r = 0; r < m_Resources.size(); ++r)
                if (m_Resources[r].Exported)
                {
                    if (!m_Resources[r].Imported && latest[r] == none)
                        throw std::invalid_argument("RenderGraph: exported texture has no producer '" +
                                                    m_Resources[r].Name + "'");
                    keep(keep, latest[r]);
                }
            plan.Order.reserve(count);
            for (auto p : sorted)
                if (live[p])
                    plan.Order.push_back(p);
        }
        {
            KANS_PROFILE_SCOPE("FrameGraph build access sequences and debug metadata");
            plan.Resources.reserve(m_Resources.size());
            for (const auto& r : m_Resources)
            {
                plan.Resources.push_back({r.Name, r.Description, r.Imported, none, {}});
                plan.Resources.back().IsBuffer          = r.IsBuffer;
                plan.Resources.back().BufferDescription = r.BufferDescription;
            }
            plan.Passes.resize(count);
            for (uint32_t i = 0; i < plan.Order.size(); ++i)
            {
                const auto p                  = plan.Order[i];
                plan.Passes[p].ExecutionIndex = i;
                for (auto use : m_Passes[p].Uses)
                    plan.Resources[use.Texture].Accesses.push_back({p, i, use.Access});
            }
            std::unordered_map<std::string_view, uint32_t> occurrences;
            occurrences.reserve((std::max)(size_t(count), m_Resources.size()));
            for (uint32_t p = 0; p < count; ++p)
            {
                const auto& pass = m_Passes[p];
                auto&       info = plan.Passes[p];
                info.ID          = GraphNameID(pass.Name, false, occurrences[pass.Name]++);
                info.Name        = pass.Name;
                info.Culled      = !live[p];
                info.Uses        = pass.Uses;
                info.Kind        = pass.Kind;
                for (auto use : pass.Uses)
                    plan.Resources[use.Texture].DeclaredAccesses.push_back({p, info.ExecutionIndex, use.Access});
                for (auto successor : edges[p])
                {
                    auto& dependencies = plan.Passes[successor].Dependencies;
                    if (dependencies.empty() || dependencies.back() != p)
                        dependencies.push_back(p);
                }
            }
            occurrences.clear();
            for (auto& resource : plan.Resources)
                resource.ID = GraphNameID(resource.Name, true, occurrences[resource.Name]++);
        }
        {
            KANS_PROFILE_SCOPE("FrameGraph assign transient slots");
            // Exported transients remain live through output consumption at the end of execution.
            std::vector<uint32_t> resources, slotLast, bufferSlotLast;
            for (uint32_t r = 0; r < m_Resources.size(); ++r)
                if (!m_Resources[r].Imported && !plan.Resources[r].Accesses.empty())
                    resources.push_back(r);
            std::stable_sort(resources.begin(), resources.end(), [&](uint32_t a, uint32_t b) {
                return plan.Resources[a].Accesses.front().ExecutionIndex <
                       plan.Resources[b].Accesses.front().ExecutionIndex;
            });
            for (auto r : resources)
            {
                auto&        compiled = plan.Resources[r];
                uint32_t     slot = 0, start = compiled.Accesses.front().ExecutionIndex;
                auto&        last      = compiled.IsBuffer ? bufferSlotLast : slotLast;
                const size_t slotCount = compiled.IsBuffer ? plan.BufferSlots.size() : plan.TextureSlots.size();
                for (; slot < slotCount; ++slot)
                    if (last[slot] < start &&
                        (compiled.IsBuffer ? Equal(plan.BufferSlots[slot], compiled.BufferDescription) :
                                             Equal(plan.TextureSlots[slot], compiled.Description)))
                        break;
                const auto end =
                    m_Resources[r].Exported ? uint32_t(plan.Order.size()) : compiled.Accesses.back().ExecutionIndex;
                if (slot == slotCount)
                {
                    if (compiled.IsBuffer)
                        plan.BufferSlots.push_back(compiled.BufferDescription);
                    else
                        plan.TextureSlots.push_back(compiled.Description);
                    last.push_back(end);
                }
                else
                    last[slot] = end;
                compiled.PhysicalSlot = slot;
            }
        }
    }
    void RenderGraph::Allocate(TransientTexturePool& pool, const TransientTexturePool::Factory& create)
    {
        if (!m_Compiled)
            throw std::logic_error("RenderGraph: Compile required before allocation");
        auto textures = pool.Acquire(Plan().TextureSlots, create);
        for (uint32_t r = 0; r < m_Resources.size(); ++r)
            if (!m_Resources[r].Imported && !m_Resources[r].IsBuffer)
            {
                auto slot            = Resources()[r].PhysicalSlot;
                m_Resources[r].Image = slot == uint32_t(-1) ? nullptr : textures.at(slot);
            }
    }
    void RenderGraph::AllocateBuffers(TransientBufferPool& pool, const TransientBufferPool::Factory& create)
    {
        if (!m_Compiled)
            throw std::logic_error("RenderGraph: Compile required before allocation");
        const auto buffers = pool.Acquire(Plan().BufferSlots, create);
        for (uint32_t r = 0; r < m_Resources.size(); ++r)
            if (!m_Resources[r].Imported && m_Resources[r].IsBuffer)
            {
                const auto slot     = Resources()[r].PhysicalSlot;
                m_Resources[r].Data = slot == uint32_t(-1) ? nullptr : buffers.at(slot);
            }
    }
    void RenderGraph::GuardPipelineFailures(size_t                                  first,
                                            std::function<void(const std::string&)> failure,
                                            std::function<bool()>                   skip)
    {
        for (size_t i = first; i < m_Passes.size(); ++i)
        {
            // An emitter's more precise boundary takes priority over a feature's outer boundary.
            if (m_Passes[i].PipelineFailure)
                continue;
            m_Passes[i].PipelineFailure = failure;
            m_Passes[i].Skip            = skip;
        }
    }
    double RenderGraph::PassRecordMilliseconds() const
    {
        double total = m_ParallelRecordAdjustment;
        for (const auto& pass : m_Passes)
            total += pass.CpuRecordMilliseconds.value_or(0);
        return total;
    }

    RenderHardware::Handle<RenderHardware::CommandList>
    RenderGraph::RecordPass(RenderHardware::Device& device, GraphPass p, const Record* prepared)
    {
        auto& pass = m_Passes[p];
        KANS_PROFILE_SCOPE("FrameGraph record pass");
        KANS_PROFILE_TEXT(pass.Name.data(), pass.Name.size());
        const auto         start    = RenderClockMilliseconds();
        auto               commands = device.CreateCommandList();
        RenderGraphContext context {device, *commands, *this};
        try
        {
            const auto& recorder = prepared ? *prepared : pass.Recorder;
            if (recorder)
                recorder(context);
        }
        catch (...)
        {
            pass.CpuRecordMilliseconds = pass.CpuRecordMilliseconds.value_or(0) + RenderClockMilliseconds() - start;
            throw;
        }
        pass.CpuRecordMilliseconds = pass.CpuRecordMilliseconds.value_or(0) + RenderClockMilliseconds() - start;
        return commands;
    }

    RenderHardware::Handle<RenderHardware::CommandList>
    RenderGraph::PrepareSubmission(RenderHardware::Device&                             device,
                                   GraphPass                                           p,
                                   RenderHardware::Handle<RenderHardware::CommandList> commands,
                                   std::exception_ptr                                  recordingError,
                                   ParallelFor*                                        workers)
    {
        auto& pass = m_Passes[p];
        if (!commands)
            commands = pass.Commands;
        if (pass.Skip && pass.Skip())
        {
            // Eagerly recorded passes belong to the same optional feature boundary too.
            pass.Commands.reset();
            commands                   = device.CreateCommandList();
            pass.CpuRecordMilliseconds = 0;
        }
        else if (!commands)
        {
            try
            {
                if (recordingError)
                    std::rethrow_exception(recordingError);
                pass.CpuRecordMilliseconds = pass.PreparationMilliseconds;
                if (pass.PrepareRecording)
                {
                    const auto start = RenderClockMilliseconds();
                    pass.PrepareRecording(device);
                    *pass.CpuRecordMilliseconds += RenderClockMilliseconds() - start;
                }
                if (pass.OrderedPreparation)
                {
                    const auto start  = RenderClockMilliseconds();
                    const auto record = pass.OrderedPreparation(device, *this);
                    *pass.CpuRecordMilliseconds += RenderClockMilliseconds() - start;
                    if (workers)
                    {
                        struct Job
                        {
                            RenderGraph&                                        Graph;
                            RenderHardware::Device&                             Device;
                            GraphPass                                           Pass;
                            const Record&                                       Recorder;
                            RenderHardware::Handle<RenderHardware::CommandList> Commands;
                            std::exception_ptr                                  Error;
                        } job {*this, device, p, record, {}, {}};
                        workers->Run(1, &job, [](void* data, size_t) {
                            auto& job = *static_cast<Job*>(data);
                            try
                            {
                                RenderHardware::RecordGraphCommands(
                                    job.Device, ParallelFor::WorkerIndex(), &job, [](void* data) {
                                        auto& job    = *static_cast<Job*>(data);
                                        job.Commands = job.Graph.RecordPass(job.Device, job.Pass, &job.Recorder);
                                    });
                            }
                            catch (...)
                            {
                                job.Error = std::current_exception();
                            }
                        });
                        if (job.Error)
                            std::rethrow_exception(job.Error);
                        commands = std::move(job.Commands);
                    }
                    else
                        commands = RecordPass(device, p, &record);
                }
                else
                    commands = RecordPass(device, p);
            }
            catch (const RenderHardware::PipelineCreationError& error)
            {
                if (!pass.PipelineFailure)
                    throw;
                pass.PipelineFailure(error.what());
                // The failed recorder may be inside BeginRendering; never submit its partial work.
                commands = device.CreateCommandList();
            }
        }
        pass.Draws = commands->GetStatistics();
        if (pass.Draws && pass.Draws->IndirectDraws && pass.IndirectInstances)
        {
            pass.Draws->Triangles += pass.IndirectTriangles;
            KANS_FRAME_STAT(auto& auxiliary = pass.Draws->Categories[size_t(RenderHardware::DrawCategory::Auxiliary)];
                            auxiliary.Triangles += pass.IndirectTriangles;
                            auxiliary.Instances += pass.IndirectInstances;)
        }
#ifndef KS_DIST
        if (pass.Draws && pass.DrawCategory != RenderHardware::DrawCategory::Auxiliary)
        {
            auto& categories = pass.Draws->Categories;
            categories[size_t(pass.DrawCategory)] += categories[size_t(RenderHardware::DrawCategory::Auxiliary)];
            categories[size_t(RenderHardware::DrawCategory::Auxiliary)] = {};
        }
#endif
        auto& stats                 = m_Statistics.at(p);
        stats.CpuRecordMilliseconds = pass.CpuRecordMilliseconds;
        stats.Draws                 = pass.Draws;
        if (m_Queries)
        {
            commands->WriteTimestamp(m_Queries, (stats.ExecutionIndex - m_QueryBase) * 2, true);
            commands->WriteTimestamp(m_Queries, (stats.ExecutionIndex - m_QueryBase) * 2 + 1);
        }
        return commands;
    }
    void RenderGraph::BeginQueries(RenderHardware::Device& device)
    {
        m_QueryBase = uint32_t(m_Submitted.size());
        if (!m_Profiler)
            return;
        auto pending = m_Statistics;
        for (auto p : m_Submitted)
            pending[p].Culled = true;
        m_Queries = m_Profiler->Begin(device, m_Frame, pending);
    }

    void RenderGraph::ExecuteOrder(RenderHardware::Device& device, bool importedPrefix)
    {
        struct Job
        {
            GraphPass                                           Pass;
            RenderHardware::Handle<RenderHardware::CommandList> Commands;
            std::exception_ptr                                  Error;
            double                                              PreparationMilliseconds = 0;
            KANS_FRAME_STAT(std::vector<std::string> PipelineCompiles;)
        };
        std::vector<Job> jobs;
        const auto       workers = m_Capture || importedPrefix ? 1u : RecordingWorkerCount(m_RecordingWorkers);
        static thread_local std::unique_ptr<ParallelFor> pool;
        ParallelFor*                                     activePool = nullptr;
        if (workers > 1 && RenderHardware::SupportsGraphRecording(device))
        {
            if (!pool || pool->Workers() != workers)
                pool = std::make_unique<ParallelFor>(workers);
            activePool = pool.get();
            for (auto p : ExecutionOrder())
            {
                const auto& pass = m_Passes[p];
                if (pass.RecordingMode == Recording::Parallel && !pass.Submitted && !pass.Commands)
                    jobs.push_back({p, {}, {}});
            }
        }
        if (jobs.size() > 1)
        {
            for (auto& job : jobs)
            {
                auto&      pass  = m_Passes[job.Pass];
                const auto start = RenderClockMilliseconds();
                try
                {
                    if (pass.PrepareRecording)
                        pass.PrepareRecording(device);
                }
                catch (...)
                {
                    job.Error = std::current_exception();
                }
                job.PreparationMilliseconds = pass.PreparationMilliseconds + RenderClockMilliseconds() - start;
                pass.CpuRecordMilliseconds  = job.PreparationMilliseconds;
            }
            struct Batch
            {
                RenderGraph&            Graph;
                RenderHardware::Device& Device;
                std::vector<Job>&       Jobs;
                KANS_FRAME_STAT(bool CaptureCompiles;)
            } batch {*this, device, jobs KANS_FRAME_STAT(, ProfileCompileCapture != nullptr)};
            const auto start = RenderClockMilliseconds();
            pool->Run(jobs.size(), &batch, [](void* context, size_t index) {
                auto& work = *static_cast<Batch*>(context);
                auto& job  = work.Jobs[index];
                if (job.Error)
                    return;
                KANS_FRAME_STAT(if (work.CaptureCompiles) ProfileWorkerPipelineCompiles = &job.PipelineCompiles;)
                try
                {
                    KANS_PROFILE_SCOPE("FrameGraph worker");
                    struct RecordingJob
                    {
                        Batch& Work;
                        Job&   Result;
                    } recording {work, job};
                    RenderHardware::RecordGraphCommands(
                        work.Device, ParallelFor::WorkerIndex(), &recording, [](void* context) {
                            auto& current = *static_cast<RecordingJob*>(context);
                            current.Result.Commands =
                                current.Work.Graph.RecordPass(current.Work.Device, current.Result.Pass);
                        });
                }
                catch (...)
                {
                    job.Error = std::current_exception();
                }
                KANS_FRAME_STAT(ProfileWorkerPipelineCompiles = nullptr;)
            });
            m_ParallelRecordAdjustment += RenderClockMilliseconds() - start;
        }
        else
            jobs.clear();

        std::vector<RenderHardware::GraphCommandList> batch;
        std::vector<GraphPass>                        queued;
        m_Submitted.reserve(ExecutionOrder().size());
        auto submitted = [&](GraphPass p) {
            m_Passes[p].Submitted = true;
            m_Submitted.push_back(p);
        };
        auto flush = [&] {
            if (batch.empty())
                return;
            RenderHardware::QueueGraphCommands(device, batch, *activePool);
            for (auto p : queued)
                submitted(p);
            batch.clear();
            queued.clear();
        };
        size_t next = 0;
        for (auto p : ExecutionOrder())
        {
            auto& pass = m_Passes[p];
            if (importedPrefix)
                pass.SideEffect = true;
            if (pass.Submitted)
                continue;
            RenderHardware::Handle<RenderHardware::CommandList> commands;
            if (next < jobs.size() && jobs[next].Pass == p)
            {
                auto& job = jobs[next++];
                if (pass.Skip || job.Error)
                    flush();
                KANS_FRAME_STAT(for (const auto& name : job.PipelineCompiles) RecordProfileCompile(name, true);)
                commands = PrepareSubmission(device, p, std::move(job.Commands), job.Error, activePool);
                const auto recordedAfterSkip = pass.CpuRecordMilliseconds.value_or(0);
                m_ParallelRecordAdjustment += job.PreparationMilliseconds - recordedAfterSkip;
            }
            else
            {
                // Owner callbacks can write resources or submit work directly.
                if (!pass.Commands || pass.Skip)
                    flush();
                commands = PrepareSubmission(device, p, {}, {}, activePool);
            }
            if (activePool)
            {
                batch.push_back({std::move(commands), pass.Name.c_str()});
                queued.push_back(p);
            }
            else
            {
                KANS_PROFILE_SCOPE("FrameGraph encode pass");
                KANS_PROFILE_TEXT(pass.Name.data(), pass.Name.size());
                RenderHardware::QueueGraphCommands(device, commands, pass.Name.c_str());
                submitted(p);
            }
            if (m_Capture)
                m_Capture->AfterPass(*this, p);
        }
        flush();
    }
    void RenderGraph::Execute(RenderHardware::Device& device,
                              TransientTexturePool&   pool,
                              FrameProfiler*          profiler,
                              uint64_t                frame,
                              GraphCapture*           capture)
    {
        Execute(device, pool, m_BufferPool, profiler, frame, capture);
    }
    void RenderGraph::Execute(RenderHardware::Device& device,
                              TransientTexturePool&   pool,
                              TransientBufferPool&    buffers,
                              FrameProfiler*          profiler,
                              uint64_t                frame,
                              GraphCapture*           capture)
    {
        KANS_PROFILE_SCOPE("FrameGraph execute");
        {
            KANS_PROFILE_SCOPE("FrameGraph allocate transients");
            AllocateBuffers(buffers, [&](const RenderHardware::BufferDesc& desc) { return device.CreateBuffer(desc); });
            Allocate(pool, [&](const RenderHardware::TextureDesc& desc) { return device.CreateTexture(desc); });
        }
        if (profiler)
            m_Profiler = profiler;
        if (capture)
            m_Capture = capture;
        if (frame)
            m_Frame = frame;
        BeginQueries(device);
        ExecuteOrder(device, false);
        m_Queries.reset();
    }
    void RenderGraph::ExecuteImportedPrefix(RenderHardware::Device& device)
    {
        KANS_PROFILE_SCOPE("FrameGraph execute imported prefix");
        if (!m_Compiled)
            throw std::logic_error("RenderGraph: Compile required before prefix execution");
        for (auto p : ExecutionOrder())
            for (auto use : m_Passes[p].Uses)
                if (!m_Resources[use.Texture].Imported)
                    throw std::invalid_argument("RenderGraph: prefix execution cannot use transient textures");
        BeginQueries(device);
        ExecuteOrder(device, true);
        m_Queries.reset();
    }
    RenderHardware::Handle<RenderHardware::Buffer> RenderGraph::Buffer(GraphBuffer buffer) const
    {
        const auto& resource = m_Resources.at(buffer.Index);
        if (!resource.IsBuffer)
            throw std::invalid_argument("RenderGraph: buffer handle refers to texture");
        return resource.Data;
    }
    RenderHardware::Handle<RenderHardware::Buffer> RenderGraphContext::Buffer(GraphBuffer buffer) const
    {
        return Graph.Buffer(buffer);
    }
    RenderHardware::Handle<RenderHardware::Texture> RenderGraph::Texture(GraphTexture texture) const
    {
        const auto& resource = m_Resources.at(texture);
        if (resource.IsBuffer)
            throw std::invalid_argument("RenderGraph: texture handle refers to buffer");
        return resource.Image;
    }
    RenderHardware::Handle<RenderHardware::Texture> RenderGraphContext::Texture(GraphTexture texture) const
    {
        return Graph.Texture(texture);
    }
} // namespace Kans
