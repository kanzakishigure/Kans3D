// Native groups in linked libraries follow the executable's local groups.
struct VKRayPipeline final : RayTracingPipeline
{
    std::atomic<bool> PluginOnly {false};
    Allocation                    Memory;
    RayTracingPipelineDesc        Desc;
    std::optional<uint32_t>       StackBytes;
    VkPipeline                    Native {};
    VkPipelineLayout              Layout {};
    Handle<VKLayout>              EmptyLayout;
    std::vector<ShaderBinding>    Bindings;
    std::vector<unsigned>         Regions;
    const RayTracingPipelineDesc& GetDesc() const override { return Desc; }

    VKRayPipeline(std::shared_ptr<State> owner, const RayTracingPipelineDesc& d) : Memory(owner), Desc(d)
    {
        const auto& caps = owner->Native.Rays;
        Require(caps.RayTracingPipeline && d.MaxRecursionDepth && d.MaxRecursionDepth <= caps.MaxRecursionDepth &&
                    d.AttributeBytes <= caps.MaxRayHitAttributeSize && d.PushConstantBytes <= 128 &&
                    !(d.PushConstantBytes % 4),
                "Invalid ray pipeline limits");
        Require(d.Library ? caps.PipelineLibrary && !d.RayGeneration && d.Miss.empty() && d.Callable.empty() &&
                                !d.HitGroups.empty() && d.Libraries.empty() :
                            d.RayGeneration && (d.Libraries.empty() || caps.PipelineLibrary),
                "Invalid ray pipeline or library");
        std::vector<VkDescriptorSetLayout> layouts;
        for (auto& handle : d.GroupLayouts)
        {
            auto l = Cast<VKLayout>(handle, owner);
            if (layouts.size() <= l->Desc.Group)
                layouts.resize(l->Desc.Group + 1);
            Require(!layouts[l->Desc.Group], "Duplicate ray pipeline group");
            layouts[l->Desc.Group] = l->Native;
        }
        for (auto& l : layouts)
            if (!l)
            {
                if (!EmptyLayout)
                    EmptyLayout = std::make_shared<VKLayout>(owner, BindGroupLayoutDesc {});
                l = EmptyLayout->Native;
            }
        std::vector<VkPipelineShaderStageCreateInfo> stages;
        auto stage = [&](const Handle<Shader>& handle, VkShaderStageFlagBits kind) {
            auto shader = Cast<VKShader>(handle, owner);
            Require(shader->Stages.size() == 1 && shader->Stages.front() == kind &&
                        shader->PushBytes <= d.PushConstantBytes,
                    "Ray stage or push range mismatch");
            for (const auto& b : shader->Bindings)
            {
                bool found = false;
                for (auto& l : d.GroupLayouts)
                    if (l->GetDesc().Group == b.Group)
                        for (auto& entry : l->GetDesc().Entries)
                            found |=
                                entry.Slot == b.Slot && entry.Type == b.Type && b.Bindless == bool(entry.BindlessCount);
                Require(found, "Ray pipeline layout disagrees with reflected binding");
                Bindings.push_back(b);
            }
            stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                              nullptr,
                              0,
                              kind,
                              shader->Modules.front(),
                              shader->EntryPoints.front().c_str()});
            return uint32_t(stages.size() - 1);
        };
        std::vector<VkRayTracingShaderGroupCreateInfoKHR> groups;
        constexpr auto                                    unused = VK_SHADER_UNUSED_KHR;
        auto general = [&](const Handle<Shader>& handle, VkShaderStageFlagBits kind, unsigned region) {
            groups.push_back({VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
                              nullptr,
                              VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR,
                              stage(handle, kind),
                              unused,
                              unused,
                              unused});
            Regions.push_back(region);
        };
        if (d.RayGeneration)
            general(d.RayGeneration, VK_SHADER_STAGE_RAYGEN_BIT_KHR, 0);
        for (auto& miss : d.Miss)
            general(miss, VK_SHADER_STAGE_MISS_BIT_KHR, 1);
        for (auto& hit : d.HitGroups)
        {
            groups.push_back(
                {VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
                 nullptr,
                 hit.Intersection ? VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR :
                                    VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR,
                 unused,
                 stage(hit.ClosestHit, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR),
                 hit.AnyHit ? stage(hit.AnyHit, VK_SHADER_STAGE_ANY_HIT_BIT_KHR) : unused,
                 hit.Intersection ? stage(hit.Intersection, VK_SHADER_STAGE_INTERSECTION_BIT_KHR) : unused});
            Regions.push_back(2);
        }
        for (auto& callable : d.Callable)
            general(callable, VK_SHADER_STAGE_CALLABLE_BIT_KHR, 3);
        std::vector<VkPipeline> libraries;
        for (auto& handle : d.Libraries)
        {
            auto  lib = Cast<VKRayPipeline>(handle, owner);
            auto& l   = lib->Desc;
            Require(l.Library && l.MaxRecursionDepth == d.MaxRecursionDepth && l.AttributeBytes == d.AttributeBytes &&
                        l.PayloadBytes == d.PayloadBytes && l.PushConstantBytes == d.PushConstantBytes &&
                        l.GroupLayouts == d.GroupLayouts,
                    "Incompatible ray library");
            libraries.push_back(lib->Native);
            Regions.insert(Regions.end(), lib->Regions.begin(), lib->Regions.end());
            Bindings.insert(Bindings.end(), lib->Bindings.begin(), lib->Bindings.end());
        }
        auto                       device = owner->Native.Logical;
        VkPushConstantRange        push {RayStages, 0, d.PushConstantBytes};
        VkPipelineLayoutCreateInfo layout {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layout.setLayoutCount         = uint32_t(layouts.size());
        layout.pSetLayouts            = layouts.data();
        layout.pushConstantRangeCount = d.PushConstantBytes ? 1 : 0;
        layout.pPushConstantRanges    = &push;
        VkPipelineLibraryCreateInfoKHR links {
            VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, nullptr, uint32_t(libraries.size()), libraries.data()};
        VkRayTracingPipelineInterfaceCreateInfoKHR sizes {
            VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_INTERFACE_CREATE_INFO_KHR,
            nullptr,
            d.PayloadBytes,
            d.AttributeBytes};
        VkRayTracingPipelineCreateInfoKHR info {VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR};
        info.flags                        = d.Library ? VK_PIPELINE_CREATE_LIBRARY_BIT_KHR : 0;
        VkDynamicState stack = VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR;
        VkPipelineDynamicStateCreateInfo dynamic {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 1;
        dynamic.pDynamicStates = &stack;
        // One level with no callables needs raygen plus the largest possible
        // child. More general pipelines retain the driver calculation.
        const bool explicitStack = !d.Library && d.MaxRecursionDepth == 1 && d.Callable.empty();
        if (explicitStack) info.pDynamicState = &dynamic;
        if (owner->Native.CaptureRayStats) info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
        info.stageCount                   = uint32_t(stages.size());
        info.pStages                      = stages.data();
        info.groupCount                   = uint32_t(groups.size());
        info.pGroups                      = groups.data();
        info.maxPipelineRayRecursionDepth = d.MaxRecursionDepth;
        info.pLibraryInfo                 = libraries.empty() ? nullptr : &links;
        info.pLibraryInterface            = d.Library || !libraries.empty() ? &sizes : nullptr;
        auto create                       = KANS_RT(*owner, vkCreateRayTracingPipelinesKHR);
        Check(vkCreatePipelineLayout(device, &layout, nullptr, &Layout));
        info.layout = Layout;
        try
        {
            ++owner->PipelineAttempts;
            if (!s_PipelineDevice)
                ++owner->InlinePipelineAttempts;
            // Acceleration structures require KHR_deferred_host_operations.
            VkDeferredOperationKHR operation = VK_NULL_HANDLE;
            // Mesa llvmpipe 26.3.1 returns VK_SUCCESS for a non-null deferred
            // operation and crashes after linking. Keep compilation on the
            // same worker but use the immediate driver entry on llvmpipe.
            if (s_PipelineDevice == owner.get() &&
                !std::strstr(owner->Native.Properties.deviceName, "llvmpipe"))
                Check(KANS_RT(*owner, vkCreateDeferredOperationKHR)(device, nullptr, &operation));
            auto result = create(device, operation, owner->PipelineCache, 1, &info, nullptr, &Native);
            if (operation)
            {
                if (result == VK_OPERATION_DEFERRED_KHR)
                {
                    do
                    {
                        result = KANS_RT(*owner, vkDeferredOperationJoinKHR)(device, operation);
                    } while (result == VK_THREAD_IDLE_KHR);
                    if (result == VK_SUCCESS || result == VK_THREAD_DONE_KHR)
                        result = KANS_RT(*owner, vkGetDeferredOperationResultKHR)(device, operation);
                }
                KANS_RT(*owner, vkDestroyDeferredOperationKHR)(device, operation, nullptr);
            }
            if (result != VK_OPERATION_NOT_DEFERRED_KHR)
                Check(result);
            if (explicitStack)
            {
                auto size = KANS_RT(*owner, vkGetRayTracingShaderGroupStackSizeKHR);
                VkDeviceSize primary = size(device, Native, 0, VK_SHADER_GROUP_SHADER_GENERAL_KHR);
                VkDeviceSize child = 0;
                uint32_t index = 1;
                for (; index <= d.Miss.size(); ++index)
                    child = std::max(child, size(device, Native, index, VK_SHADER_GROUP_SHADER_GENERAL_KHR));
                auto append = [&](VkPipeline source, const auto& hits) {
                    for (const auto& hit : hits)
                    {
                        child = std::max(child, size(device, source, index, VK_SHADER_GROUP_SHADER_CLOSEST_HIT_KHR));
                        VkDeviceSize candidate = 0;
                        if (hit.AnyHit) candidate += size(device, source, index, VK_SHADER_GROUP_SHADER_ANY_HIT_KHR);
                        if (hit.Intersection) candidate += size(device, source, index, VK_SHADER_GROUP_SHADER_INTERSECTION_KHR);
                        child = std::max(child, candidate);
                        ++index;
                    }
                };
                append(Native, d.HitGroups);
                // Group indices are local to the pipeline that owns the stages.
                for (auto& lib : d.Libraries)
                {
                    index = 0;
                    append(Cast<VKRayPipeline>(lib, owner)->Native, lib->GetDesc().HitGroups);
                }
                StackBytes = uint32_t(primary + child);
                if (owner->Native.CaptureRayStats) std::printf("%s stack %u + %u bytes\n", d.DebugName.c_str(), unsigned(primary), unsigned(child));
            }
            if (!d.Library && owner->Native.CaptureRayStats)
            {
                VkPipelineInfoKHR request {VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, nullptr, Native};
                uint32_t count = 0;
                auto status = KANS_RT(*owner, vkGetPipelineExecutablePropertiesKHR)(device, &request, &count, nullptr);
                std::printf("%s executable query %d count %u\n", d.DebugName.c_str(), int(status), count);
                for (uint32_t i = 0; i < count; ++i)
                {
                    VkPipelineExecutableInfoKHR item {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, nullptr, Native, i};
                    uint32_t n = 0;
                    auto stats = KANS_RT(*owner, vkGetPipelineExecutableStatisticsKHR);
                    if (stats(device, &item, &n, nullptr) != VK_SUCCESS || !n) continue;
                    std::vector<VkPipelineExecutableStatisticKHR> values(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
                    if (stats(device, &item, &n, values.data()) == VK_SUCCESS)
                        for (auto& v : values)
                            std::printf("%u %s %llu\n", i, v.name, (unsigned long long)v.value.u64);
                }
            }
            NameObject(*owner, VK_OBJECT_TYPE_PIPELINE, (uint64_t)Native, d.DebugName);
            Memory.Delete = [device, pipeline = Native, layoutHandle = Layout, state = owner.get()] {
                vkDestroyPipeline(device, pipeline, nullptr);
                vkDestroyPipelineLayout(device, layoutHandle, nullptr);
                --state->LiveRayPipelines;
            };
            ++owner->LiveRayPipelines;
            ++owner->PipelineCreations;
            if (d.Library)
                ++owner->RayLibraryCompiles;
        }
        catch (...)
        {
            vkDestroyPipeline(device, Native, nullptr);
            vkDestroyPipelineLayout(device, Layout, nullptr);
            throw;
        }
    }
};

struct VKShaderTable final : ShaderBindingTable
{
    Allocation                                     Memory;
    Handle<VKRayPipeline>                          Pipeline;
    Handle<VKBuffer>                               Storage;
    std::array<ShaderTableRegion, 4>               Regions;
    std::array<VkStridedDeviceAddressRegionKHR, 4> Native {};
    const std::array<ShaderTableRegion, 4>&        GetRegions() const override { return Regions; }

    VKShaderTable(std::shared_ptr<State> owner, Handle<VKRayPipeline> pipeline, const ShaderBindingTableDesc& d) :
        Memory(owner), Pipeline(std::move(pipeline))
    {
        Require(!Pipeline->Desc.Library, "Cannot get group handles from a library");
        const auto& caps  = owner->Native.Rays;
        uint64_t    bytes = 0;
        for (auto r : ShaderTableLayout(caps, d))
            if (r.Size)
                bytes = r.Offset + r.Size;
        Storage = std::make_shared<VKBuffer>(
            owner,
            BufferDesc {bytes + caps.ShaderGroupBaseAlignment - 1, BufferUsage::CopySource, MemoryUsage::Upload},
            VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        auto address                    = Address(*Storage);
        Regions                         = ShaderTableLayout(caps, d, address);
        size_t               handleSize = caps.ShaderGroupHandleSize;
        std::vector<uint8_t> handles(handleSize * Pipeline->Regions.size()), upload(Storage->Desc.Bytes);
        Check(KANS_RT(*owner, vkGetRayTracingShaderGroupHandlesKHR)(owner->Native.Logical,
                                                                    Pipeline->Native,
                                                                    0,
                                                                    uint32_t(Pipeline->Regions.size()),
                                                                    handles.size(),
                                                                    handles.data()));
        auto fill = [&](unsigned index, const ShaderRecord* records, size_t count) {
            auto r = Regions[index];
            if (count)
                Native[index] = {address + r.Offset, r.Stride, r.Size};
            for (size_t i = 0; i < count; ++i)
            {
                auto& record = records[i];
                Require(record.Group < Pipeline->Regions.size() && Pipeline->Regions[record.Group] == index,
                        "Shader record group does not match region");
                auto dst = upload.data() + r.Offset + r.Stride * i;
                std::memcpy(dst, handles.data() + record.Group * handleSize, handleSize);
                std::copy(record.Data.begin(), record.Data.end(), dst + handleSize);
            }
        };
        fill(0, &d.RayGeneration, 1);
        fill(1, d.Miss.data(), d.Miss.size());
        fill(2, d.Hit.data(), d.Hit.size());
        fill(3, d.Callable.data(), d.Callable.size());
        Storage->Write(0, upload.data(), upload.size());
        Memory.Delete = [state = owner.get()] { --state->LiveShaderTables; };
        ++owner->LiveShaderTables;
    }
};
