#pragma once

#include "RenderGraph.h"

namespace Kans
{
    // Graph builders discover the resources and publish immutable draw inputs here.
    // Replay performs RHI validation and records the actual command list on its worker.
    class PreparedGraphicsCommands final : public RenderHardware::CommandList
    {
    public:
        GraphPass
        AddPass(RenderGraph& graph, std::string name, std::vector<GraphUse> uses, double preparationMilliseconds) &&
        {
            const auto pass = graph.AddPass(std::move(name),
                                            std::move(uses),
                                            std::move(*this).TakeRecorder(),
                                            false,
                                            GraphPassKind::Graphics,
                                            RenderGraph::Recording::Parallel);
            graph.SetPassPreparationMilliseconds(pass, preparationMilliseconds);
            graph.SetPassEstimatedDraws(pass, m_Draws);
            return pass;
        }

        static void PrepareInOrder(RenderGraph& graph, GraphPass pass, RenderGraph::Record prepare)
        {
            graph.SetOrderedPassPreparation(pass, [prepare = std::move(prepare)](auto& device, const auto& graph) {
                PreparedGraphicsCommands commands;
                RenderGraphContext       context {device, commands, graph};
                prepare(context);
                return std::move(commands).TakeRecorder();
            });
        }

        using CommandList::BindGroup;
        using CommandList::BindVertexBuffers;
        void SetDrawCategory(RenderHardware::DrawCategory category) override
        {
            Add(&CommandList::SetDrawCategory, category);
        }
        void BeginRendering(const RenderHardware::RenderingDesc& desc) override
        {
            Add(&CommandList::BeginRendering, desc);
        }
        void EndRendering() override { Add(&CommandList::EndRendering); }
        void SetViewport(const RenderHardware::Viewport& viewport) override
        {
            Add(&CommandList::SetViewport, viewport);
        }
        void SetScissor(const RenderHardware::Scissor& scissor) override { Add(&CommandList::SetScissor, scissor); }
        void BindPipeline(const RenderHardware::Handle<RenderHardware::Pipeline>& pipeline) override
        {
            Add(&CommandList::BindPipeline, pipeline);
        }
        void BindComputePipeline(const RenderHardware::Handle<RenderHardware::ComputePipeline>& pipeline) override
        {
            Add(&CommandList::BindComputePipeline, pipeline);
        }
        void BindGroup(const RenderHardware::Handle<RenderHardware::BindGroup>& group) override
        {
            m_Operations.emplace_back([group](CommandList& commands) { commands.BindGroup(group); });
        }
        void BindGroup(const RenderHardware::Handle<RenderHardware::BindGroup>& group,
                       const uint32_t*                                          offsets,
                       size_t                                                   count) override
        {
            if (!count)
            {
                BindGroup(group);
                return;
            }
            m_Operations.emplace_back([group, copy = std::vector(offsets, offsets + count)](CommandList& commands) {
                commands.BindGroup(group, copy);
            });
        }
        void Retain(const std::shared_ptr<void>& resource) override
        {
            if (m_Owners.empty() || m_Owners.back() != resource)
                m_Owners.push_back(resource);
        }
        void UseBindlessTexture(const RenderHardware::Handle<RenderHardware::Texture>& texture) override
        {
            Add(&CommandList::UseBindlessTexture, texture);
        }
        void PushConstants(uint32_t offset, const void* data, uint32_t bytes) override
        {
            const auto*            begin = static_cast<const std::byte*>(data);
            std::vector<std::byte> copy;
            if (bytes)
                copy.assign(begin, begin + bytes);
            m_Operations.emplace_back([offset, copy = std::move(copy)](CommandList& commands) {
                commands.PushConstants(offset, copy.data(), uint32_t(copy.size()));
            });
        }
        void BindVertexBuffers(const RenderHardware::VertexBufferView* views, size_t count) override
        {
            std::vector<RenderHardware::VertexBufferView> copy;
            if (count)
                copy.assign(views, views + count);
            m_Operations.emplace_back(
                [copy = std::move(copy)](CommandList& commands) { commands.BindVertexBuffers(copy); });
        }
        void BindIndexBuffer(const RenderHardware::Handle<RenderHardware::Buffer>& buffer,
                             RenderHardware::IndexType                             type,
                             size_t                                                offset = 0) override
        {
            Add(&CommandList::BindIndexBuffer, buffer, type, offset);
        }
        void Draw(uint32_t vertices, uint32_t instances = 1, uint32_t first = 0, uint32_t firstInstance = 0) override
        {
            ++m_Draws;
            Add(&CommandList::Draw, vertices, instances, first, firstInstance);
        }
        void DrawIndexed(uint32_t indices,
                         uint32_t instances     = 1,
                         uint32_t first         = 0,
                         int32_t  baseVertex    = 0,
                         uint32_t firstInstance = 0) override
        {
            ++m_Draws;
            Add(&CommandList::DrawIndexed, indices, instances, first, baseVertex, firstInstance);
        }
        void DrawIndirect(const RenderHardware::Handle<RenderHardware::Buffer>& buffer,
                          size_t                                                offset = 0,
                          uint32_t                                              count  = 1,
                          uint32_t                                              stride = 16) override
        {
            ++m_Draws;
            Add(&CommandList::DrawIndirect, buffer, offset, count, stride);
        }
        void DrawIndexedIndirect(const RenderHardware::Handle<RenderHardware::Buffer>& buffer,
                                 size_t                                                offset = 0,
                                 uint32_t                                              count  = 1,
                                 uint32_t                                              stride = 20) override
        {
            ++m_Draws;
            Add(&CommandList::DrawIndexedIndirect, buffer, offset, count, stride);
        }
        void DrawIndexedIndirectCount(const RenderHardware::Handle<RenderHardware::Buffer>& buffer,
                                      size_t                                                offset,
                                      const RenderHardware::Handle<RenderHardware::Buffer>& countBuffer,
                                      size_t                                                countOffset,
                                      uint32_t                                              count,
                                      uint32_t                                              stride = 20) override
        {
            ++m_Draws;
            Add(&CommandList::DrawIndexedIndirectCount, buffer, offset, countBuffer, countOffset, count, stride);
        }
        void Dispatch(uint32_t x, uint32_t y = 1, uint32_t z = 1) override { Add(&CommandList::Dispatch, x, y, z); }
        void CopyBuffer(const RenderHardware::Handle<RenderHardware::Buffer>& source,
                        size_t                                                from,
                        const RenderHardware::Handle<RenderHardware::Buffer>& destination,
                        size_t                                                to,
                        size_t                                                bytes) override
        {
            Add(&CommandList::CopyBuffer, source, from, destination, to, bytes);
        }
        void UpdateBuffer(const RenderHardware::Handle<RenderHardware::Buffer>& buffer,
                          size_t                                                offset,
                          const void*                                           data,
                          size_t                                                bytes) override
        {
            const auto*            begin = static_cast<const std::byte*>(data);
            std::vector<std::byte> copy;
            if (bytes)
                copy.assign(begin, begin + bytes);
            m_Operations.emplace_back([buffer, offset, copy = std::move(copy)](CommandList& commands) {
                commands.UpdateBuffer(buffer, offset, copy.data(), copy.size());
            });
        }
        void CopyBufferToTexture(const RenderHardware::Handle<RenderHardware::Buffer>&,
                                 size_t,
                                 const RenderHardware::Handle<RenderHardware::Texture>&,
                                 RenderHardware::TextureSubresource) override
        {
            UnsupportedTransfer();
        }
        void CopyTextureToBuffer(const RenderHardware::Handle<RenderHardware::Texture>&,
                                 RenderHardware::TextureSubresource,
                                 const RenderHardware::Handle<RenderHardware::Buffer>&,
                                 size_t) override
        {
            UnsupportedTransfer();
        }
        void GenerateMips(const RenderHardware::Handle<RenderHardware::Texture>&) override { UnsupportedTransfer(); }

    private:
        RenderGraph::Record TakeRecorder() &&
        {
            return [operations = std::move(m_Operations), owners = std::move(m_Owners)](RenderGraphContext& context) {
                for (const auto& owner : owners)
                    context.Commands.Retain(owner);
                for (const auto& operation : operations)
                    operation(context.Commands);
            };
        }

        static void UnsupportedTransfer() { throw std::logic_error("Unexpected transfer in prepared graphics pass"); }

        template<class Method, class... Args>
        void Add(Method method, const Args&... args)
        {
            m_Operations.emplace_back([method, args...](CommandList& commands) { (commands.*method)(args...); });
        }

        std::vector<std::function<void(CommandList&)>> m_Operations;
        std::vector<std::shared_ptr<void>>             m_Owners;
        uint64_t                                       m_Draws = 0;
    };
} // namespace Kans
