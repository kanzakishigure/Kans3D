// Included inside Commands. Captures own every resource until command retirement.
void ComputeOutside()
{
    Mutable();
    if (Rendering)
        throw std::logic_error("Compute/transfer requires no rendering scope");
}
std::vector<std::shared_ptr<VKTexture>> ComputeTextures;
void BindComputePipeline(const Handle<ComputePipeline>& pipeline) override
{
    ComputeOutside();
    BoundRay.reset();
    BoundCompute = Cast<VKComputePipeline>(pipeline, Owner);
    BoundPipeline.reset();
    RetainedBindings.push_back(pipeline);
}
std::shared_ptr<VKBuffer> IndirectBuffer(const Handle<Buffer>& handle, size_t offset, size_t bytes)
{
    auto buffer = Cast<VKBuffer>(handle, Owner);
    Require(Has(buffer->Desc.Usage, BufferUsage::Indirect), "Indirect buffer requires Indirect usage");
    Require(offset % 4 == 0 && offset < buffer->Desc.Bytes, "Indirect offset must be 4-byte aligned and inside buffer");
    Range(buffer->Desc.Bytes, offset, bytes);
    return buffer;
}
template<class PipelineType>
void PrepareDispatch(const std::shared_ptr<PipelineType>& pipeline, const std::vector<ShaderBinding>& bindings,
                     const std::shared_ptr<VKBuffer>& indirect, const std::shared_ptr<VKShaderTable>& table = {})
{
    constexpr bool ray = std::is_same_v<PipelineType, VKRayPipeline>;
    constexpr auto stage = ray ? VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    constexpr auto point = ray ? VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR : VK_PIPELINE_BIND_POINT_COMPUTE;
    auto uses = std::make_shared<ScopeUses>();
    for (const auto& layout : pipeline->Desc.GroupLayouts)
    {
        const auto& expected = layout->GetDesc();
        Require(Groups.count(expected.Group), "Missing dispatch bind group");
        const auto& actual = Groups.at(expected.Group)->Desc.Layout->GetDesc();
        Require(actual.Entries.size() == expected.Entries.size(), "Dispatch bind group layout mismatch");
        for (size_t i = 0; i < expected.Entries.size(); ++i)
            Require(actual.Entries[i].Slot == expected.Entries[i].Slot &&
                        actual.Entries[i].Type == expected.Entries[i].Type &&
                        actual.Entries[i].PartiallyBound == expected.Entries[i].PartiallyBound &&
                        actual.Entries[i].BindlessCount == expected.Entries[i].BindlessCount,
                    "Dispatch bind group layout mismatch");
    }
    for (const auto& binding : bindings)
    {
        if (binding.Bindless)
            continue;
        const auto& entries = Groups.at(binding.Group)->Desc.Entries;
        auto        entry =
            std::find_if(entries.begin(), entries.end(), [&](const auto& v) { return v.Slot == binding.Slot; });
        Require(entry != entries.end(), "Missing dispatch binding");
        if (entry->BufferResource)
        {
            auto b = Cast<VKBuffer>(entry->BufferResource, Owner);
            Require((entry->Bytes ? entry->Bytes : b->Desc.Bytes - entry->Offset) >= binding.Bytes,
                    "Dispatch binding range too small");
            VkAccessFlags2 mask = binding.Type == BindingType::UniformBuffer ? VK_ACCESS_2_UNIFORM_READ_BIT :
                                                                               VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
            if (binding.Type == BindingType::StorageBuffer)
                mask |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            uses->Buffer(b, {stage, mask});
        }
        if (entry->TextureResource)
        {
            auto t = Cast<VKTexture>(entry->TextureResource, Owner);
            Require((entry->Subresource && t->Desc.Dimension != TextureDimension::Texture3D ?
                         TextureDimension::Texture2D :
                         entry->As2DArray ? TextureDimension::Texture2DArray :
                         entry->AsCubeArray ? TextureDimension::CubeArray :
                         t->Desc.Dimension) == binding.Dimension,
                    "Compute image dimension mismatch");
            Require(binding.Multisampled == (t->Desc.Samples > 1), "Compute image sample count mismatch");
            Require(binding.Unsigned ==
                        (t->Desc.PixelFormat == Format::R32Uint || entry->Aspect == TextureAspect::Stencil),
                    "Compute image scalar type mismatch");
            if (binding.Type == BindingType::CombinedTextureSampler)
            {
                auto sampler = Cast<VKSampler>(entry->SamplerResource, Owner);
                Require(sampler->Comparison == binding.Comparison, "Compute sampler comparison mismatch");
            }
            const bool storage = binding.Type == BindingType::StorageTexture;
            if (storage)
                ValidateStorageFormat(binding, *t);
            Require(storage || entry->Subresource || t->Desc.Dimension == TextureDimension::Texture2DArray || t->Desc.Dimension == TextureDimension::CubeArray || t->Desc.ArrayLayers == 1,
                    "Array sampled image requires Subresource");
            const uint32_t firstMip = entry->Subresource ? entry->Subresource->Mip : 0;
            const uint32_t mipEnd   = storage ? firstMip + 1 : (entry->Subresource ? firstMip + 1 : t->Desc.MipLevels);
            const uint32_t face     = entry->Subresource ? entry->Subresource->Face : 0;
            const uint32_t faceEnd =
                !entry->Subresource && (!storage || t->Desc.Dimension == TextureDimension::Texture2DArray) ? (t->Desc.Dimension == TextureDimension::Cube ? 6 : t->Desc.ArrayLayers) : face + 1;
            for (uint32_t mip = firstMip; mip < mipEnd; ++mip)
                for (uint32_t layer = face; layer < faceEnd; ++layer)
                {
                    auto&        use = uses->StorageTextures[{t.get(), t->Index({mip, layer})}];
                    const Access access {
                        stage,
                        storage ? VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT :
                                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                        storage ? VK_IMAGE_LAYOUT_GENERAL :
                                  (Info(t->Desc.PixelFormat).Depth() && Has(t->Desc.Usage, TextureUsage::DepthStencil) ?
                                       VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL :
                                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)};
                    Require(!use.first || use.second.Layout == access.Layout,
                            "Cannot bind a subresource as both sampled and storage in one dispatch");
                    use.first = t;
                    use.second.Stage |= access.Stage;
                    use.second.Mask |= access.Mask;
                    use.second.Layout = access.Layout;
                }
        }
    }
    for (auto& texture : ComputeTextures)
        for (uint32_t mip = 0; mip < texture->Desc.MipLevels; ++mip)
        {
            auto& use = uses->StorageTextures[{texture.get(), texture->Index({mip, 0})}];
            Require(!use.first || use.second.Layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    "Cannot sample a storage image through a bindless descriptor");
            use = {texture, {stage, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        }
    ComputeTextures.clear();
    if (indirect)
        uses->Buffer(indirect, {VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT});
    if (table)
        uses->Buffer(table->Storage, {stage, VK_ACCESS_2_SHADER_READ_BIT});
    RecordBarrierCommand([pipeline, point, ray, groups = Groups, offsets = GroupOffsets, push = PushData, uses](
                             Execution& e) {
        if (!e.Planned)
            uses->Prepare(e, {});
        e.FlushBarriers();
        if (!e.Native)
            return;
        vkCmdBindPipeline(e.Native, point, pipeline->Native);
        KANS_FRAME_STAT(if (e.Owner->Native.ProfileFrames) {
            ++e.Counters.PipelineBinds;
            e.Counters.DescriptorSetBinds += pipeline->Desc.GroupLayouts.size();
        })
        for (const auto& l : pipeline->Desc.GroupLayouts)
        {
            const auto  slot = l->GetDesc().Group;
            const auto& g    = groups.at(slot);
            const auto& dynamic = offsets.count(slot) ? offsets.at(slot) : g->DynamicOffsets;
            vkCmdBindDescriptorSets(e.Native,
                                    point,
                                    pipeline->Layout,
                                    slot,
                                    1,
                                    &g->Set->Native,
                                    uint32_t(dynamic.size()),
                                    dynamic.data());
        }
        if (pipeline->Desc.PushConstantBytes)
            vkCmdPushConstants(e.Native,
                               pipeline->Layout,
                               ray ? RayStages : VkShaderStageFlags(VK_SHADER_STAGE_COMPUTE_BIT),
                               0,
                               pipeline->Desc.PushConstantBytes,
                               push.data());
    });
}
void PrepareCompute(const std::shared_ptr<VKBuffer>& indirect = {})
{
    Require(bool(BoundCompute), "Dispatch requires compute pipeline");
    PrepareDispatch(BoundCompute, Cast<VKShader>(BoundCompute->Desc.Program, Owner)->Bindings, indirect);
}
void ExportDispatchReadbacks()
{
    std::vector<std::shared_ptr<VKBuffer>> buffers;
    const auto& bindings = BoundRay ? BoundRay->Bindings : Cast<VKShader>(BoundCompute->Desc.Program, Owner)->Bindings;
    for (const auto& binding : bindings)
        if (binding.Type == BindingType::StorageBuffer)
        {
            const auto& entries = Groups.at(binding.Group)->Desc.Entries;
            const auto  entry   = std::find_if(
                entries.begin(), entries.end(), [&](const auto& value) { return value.Slot == binding.Slot; });
            auto b = Cast<VKBuffer>(entry->BufferResource, Owner);
            if (b->Desc.Memory == MemoryUsage::Readback &&
                std::find(buffers.begin(), buffers.end(), b) == buffers.end())
            {
                Mark(b);
                buffers.push_back(std::move(b));
            }
        }
    if (!buffers.empty())
        RecordBarrierCommand([buffers](Execution& e) {
            for (const auto& b : buffers)
            {
                if (e.Planned)
                {
                    e.FlushBarriers();
                    continue;
                }
                const auto producer = b->Last;
                e.Use(*b, HostRead);
                e.FlushBarriers();
                b->Last = producer;
            }
        });
}
void Dispatch(uint32_t x, uint32_t y, uint32_t z) override
{
    ComputeOutside();
    const auto& limits = Owner->Native.Properties.limits;
    Require(x <= limits.maxComputeWorkGroupCount[0] && y <= limits.maxComputeWorkGroupCount[1] &&
                z <= limits.maxComputeWorkGroupCount[2],
            "Dispatch group count exceeds device limits");
    PrepareCompute();
    Recorded.push_back([=](Execution& e) { vkCmdDispatch(e.Native, x, y, z); });
    ExportDispatchReadbacks();
}
void DispatchIndirect(const Handle<Buffer>& buffer, size_t offset) override
{
    ComputeOutside();
    auto args = IndirectBuffer(buffer, offset, sizeof(VkDispatchIndirectCommand));
    PrepareCompute(args);
    // GPU-produced group counts must obey GetComputeLimits(), as Vulkan cannot validate their values on the CPU.
    Recorded.push_back([args, offset](Execution& e) { vkCmdDispatchIndirect(e.Native, args->Native, offset); });
    ExportDispatchReadbacks();
}
void BindRayTracingPipeline(const Handle<RayTracingPipeline>& pipeline) override
{
    ComputeOutside();
    auto ray = Cast<VKRayPipeline>(pipeline, Owner);
    Require(!ray->Desc.Library, "Cannot bind a ray library");
    BoundRay = ray;
    BoundCompute.reset();
    BoundPipeline.reset();
    RetainedBindings.push_back(pipeline);
}
void RecordTrace(const Handle<ShaderBindingTable>& handle, uint32_t x, uint32_t y, uint32_t z,
                 const std::shared_ptr<VKBuffer>& args, size_t offset)
{
    ComputeOutside();
    auto table = Cast<VKShaderTable>(handle, Owner);
    Require(BoundRay == table->Pipeline, "Shader table must match bound ray pipeline");
    PrepareDispatch(BoundRay, BoundRay->Bindings, args, table);
    Recorded.push_back([=](Execution& e) {
        if (table->Pipeline->StackBytes)
            KANS_RT(*e.Owner, vkCmdSetRayTracingPipelineStackSizeKHR)(e.Native, *table->Pipeline->StackBytes);
        const auto* r = table->Native.data();
        if (args)
            KANS_RT(*e.Owner, vkCmdTraceRaysIndirectKHR)(e.Native, r, r+1, r+2, r+3, Address(*args) + offset);
        else
            KANS_RT(*e.Owner, vkCmdTraceRaysKHR)(e.Native, r, r+1, r+2, r+3, x, y, z);
    });
    ExportDispatchReadbacks();
}
void TraceRays(const Handle<ShaderBindingTable>& table, uint32_t x, uint32_t y, uint32_t z) override
{
    const auto& limits = Owner->Native.Properties.limits;
    uint64_t budget = Owner->Native.Rays.MaxRayDispatchInvocationCount;
    unsigned axis = 0;
    for (auto n : {x, y, z})
    {
        Require(n && n <= budget && n <= uint64_t(limits.maxComputeWorkGroupCount[axis]) * limits.maxComputeWorkGroupSize[axis],
                "Ray dispatch exceeds device limits");
        budget /= n;
        ++axis;
    }
    RecordTrace(table, x, y, z, {}, 0);
}
void TraceRaysIndirect(const Handle<ShaderBindingTable>& table, const Handle<Buffer>& buffer, size_t offset) override
{
    Require(Owner->Native.Rays.TraceRaysIndirect, "Indirect trace unavailable");
    RecordTrace(table, 0, 0, 0, IndirectBuffer(buffer, offset, sizeof(VkTraceRaysIndirectCommandKHR)), offset);
}
void RecordIndirect(const Handle<Buffer>& buffer,
                    size_t                offset,
                    uint32_t              count,
                    uint32_t              stride,
                    bool                  indexed,
                    const Handle<Buffer>& countBuffer = {},
                    size_t                countOffset = 0)
{
    Mutable();
    if (!Rendering)
        throw std::logic_error("Indirect draw requires a rendering scope");
    const auto size = indexed ? sizeof(VkDrawIndexedIndirectCommand) : sizeof(VkDrawIndirectCommand);
    Require(stride % 4 == 0 && stride >= size, "Invalid indirect stride");
    const auto& limits = Owner->Native.Properties.limits;
    Require(count <= limits.maxDrawIndirectCount && (count <= 1 || Owner->Native.MultiDrawIndirect),
            "Multi-draw indirect unavailable or count exceeds device limit");
    auto                      args = IndirectBuffer(buffer, offset, count ? size_t(count - 1) * stride + size : 0);
    std::shared_ptr<VKBuffer> counter;
    if (countBuffer)
    {
        if (!Owner->Native.DrawIndirectCount)
            throw std::runtime_error("Indirect count unavailable");
        counter = IndirectBuffer(countBuffer, countOffset, 4);
    }
    PrepareDraw(indexed);
    Uses->Buffer(args, {VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT});
    if (counter)
        Uses->Buffer(counter, {VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT});
    ++Statistics.DrawCalls;
    ++Statistics.IndirectDraws;
    KANS_FRAME_STAT(CountCategory(0, 0, true);)
    Recorded.push_back([args, offset, count, stride, indexed, counter, countOffset](Execution& e) {
        if (counter)
        {
            if (indexed)
                vkCmdDrawIndexedIndirectCount(
                    e.Native, args->Native, offset, counter->Native, countOffset, count, stride);
            else
                vkCmdDrawIndirectCount(e.Native, args->Native, offset, counter->Native, countOffset, count, stride);
        }
        else if (indexed)
            vkCmdDrawIndexedIndirect(e.Native, args->Native, offset, count, stride);
        else
            vkCmdDrawIndirect(e.Native, args->Native, offset, count, stride);
    });
}
void DrawIndirect(const Handle<Buffer>& b, size_t o, uint32_t n, uint32_t s) override
{
    RecordIndirect(b, o, n, s, false);
}
void DrawIndexedIndirect(const Handle<Buffer>& b, size_t o, uint32_t n, uint32_t s) override
{
    RecordIndirect(b, o, n, s, true);
}
void DrawIndirectCount(const Handle<Buffer>& b, size_t o, const Handle<Buffer>& c, size_t co, uint32_t n, uint32_t s)
    override
{
    Require(bool(c), "Null indirect count buffer");
    RecordIndirect(b, o, n, s, false, c, co);
}
void DrawIndexedIndirectCount(const Handle<Buffer>& b,
                              size_t                o,
                              const Handle<Buffer>& c,
                              size_t                co,
                              uint32_t              n,
                              uint32_t              s) override
{
    Require(bool(c), "Null indirect count buffer");
    RecordIndirect(b, o, n, s, true, c, co);
}
void FillBuffer(const Handle<Buffer>& handle, size_t offset, size_t bytes, uint32_t value) override
{
    ComputeOutside();
    auto b = Cast<VKBuffer>(handle, Owner);
    Require(Has(b->Desc.Usage, BufferUsage::CopyDestination) && offset % 4 == 0 && bytes && bytes % 4 == 0,
            "Invalid buffer fill usage/alignment");
    Range(b->Desc.Bytes, offset, bytes);
    Mark(b);
    RecordBarrierCommand([b, offset, bytes, value](Execution& e) {
        e.Use(*b, BufferClearWrite);
        e.FlushBarriers();
        if (e.Native)
            vkCmdFillBuffer(e.Native, b->Native, offset, bytes, value);
        if (b->Desc.Memory == MemoryUsage::Readback)
        {
            e.Use(*b, HostRead);
            e.FlushBarriers();
            if (!e.Planned)
                b->Last = BufferClearWrite;
        }
    });
}
void UpdateBuffer(const Handle<Buffer>& handle, size_t offset, const void* data, size_t bytes) override
{
    ComputeOutside();
    auto b = Cast<VKBuffer>(handle, Owner);
    Require(Has(b->Desc.Usage, BufferUsage::CopyDestination) && data && offset % 4 == 0 && bytes && bytes % 4 == 0 &&
                bytes <= 65536,
            "Invalid buffer update (4-byte alignment, maximum 64 KiB)");
    Range(b->Desc.Bytes, offset, bytes);
    CheckReadback(*b);
    Mark(b);
    std::vector<uint32_t> copy(bytes / 4);
    std::memcpy(copy.data(), data, bytes);
    if (Owner->BufferWrites)
    {
        if (std::this_thread::get_id() == Owner->Thread)
            Owner->BufferWrites(b->Desc, offset, data, bytes);
        else
            DeferredBufferWrites.emplace_back([owner = Owner, b, offset, copy] {
                if (owner->BufferWrites)
                    owner->BufferWrites(b->Desc, offset, copy.data(), copy.size() * sizeof(uint32_t));
            });
    }
    RecordBarrierCommand([b, offset, copy = std::move(copy)](Execution& e) {
        e.Use(*b, BufferClearWrite);
        e.FlushBarriers();
        if (e.Native)
            vkCmdUpdateBuffer(e.Native, b->Native, offset, copy.size() * 4, copy.data());
        if (b->Desc.Memory == MemoryUsage::Readback)
        {
            e.Use(*b, HostRead);
            e.FlushBarriers();
            if (!e.Planned)
                b->Last = BufferClearWrite;
        }
    });
}
void ClearStorageTexture(const Handle<Texture>& handle, const std::array<float, 4>& color, uint32_t integer) override
{
    ComputeOutside();
    auto t = Cast<VKTexture>(handle, Owner);
    Require(Has(t->Desc.Usage, TextureUsage::Storage) && !Info(t->Desc.PixelFormat).Depth(),
            "Clear requires a colour storage texture");
    RecordBarrierCommand([t, color, integer](Execution& e) {
        for (uint32_t face = 0; face < t->Desc.ArrayLayers * (t->Desc.Dimension == TextureDimension::Cube ? 6 : 1);
             ++face)
            for (uint32_t mip = 0; mip < t->Desc.MipLevels; ++mip)
                e.Use(*t,
                      {mip, face},
                      {VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL});
        e.FlushBarriers();
        VkClearColorValue value {};
        std::copy(color.begin(), color.end(), value.float32);
        if (t->Desc.PixelFormat == Format::R32Uint)
            value.uint32[0] = integer;
        VkImageSubresourceRange range {VK_IMAGE_ASPECT_COLOR_BIT,
                                       0,
                                       t->Desc.MipLevels,
                                       0,
                                       t->Desc.Dimension == TextureDimension::Cube ? 6 : t->Desc.ArrayLayers};
        if (e.Native)
            vkCmdClearColorImage(e.Native, t->Native, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
    });
}
