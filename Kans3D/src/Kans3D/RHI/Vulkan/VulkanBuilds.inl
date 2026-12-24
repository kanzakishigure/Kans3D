// Native replay happens in graph order on the graphics queue. A global dependency also
// covers scratch aliasing, previous traversal, and AS references inside instance data.
static void BuildBarrier(Execution& execution, bool before)
{
    VkMemoryBarrier2 barrier {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.dstStageMask  = before ? VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR :
                                     VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    if (!before && execution.Owner->Native.Rays.RayTracingPipeline)
        barrier.dstStageMask |= VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
    barrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    // A shader may also fetch the original vertex data by device address.
    barrier.dstAccessMask |= VK_ACCESS_2_SHADER_READ_BIT;
    if (before)
        barrier.dstAccessMask |= VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    VkDependencyInfo dependency {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers    = &barrier;
    if (execution.Owner->BuildBarriers)
        execution.Owner->BuildBarriers(barrier);
    vkCmdPipelineBarrier2(execution.Native, &dependency);
}

void RecordBuild(std::shared_ptr<VKStructure>    target,
                 std::shared_ptr<BuildInputs>    inputs,
                 bool                            update,
                 std::vector<RayTracingInstance> instances = {})
{
    auto& info = inputs->Info;
    Require(!update || (info.flags & VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR),
            "Update requires AllowUpdate");
    Require(!update || target->Serial, "Update requires a prior build");
    Require(update || target->GetAllocationBytes() >= target->Sizes.accelerationStructureSize,
            "Cannot rebuild in compact storage");
    info.mode =
        update ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    if (update)
        info.srcAccelerationStructure = target->Native;
    info.dstAccelerationStructure = target->Native;
    size_t alignment              = Owner->Native.Rays.ScratchAlignment;
    size_t bytes   = (update ? target->Sizes.updateScratchSize : target->Sizes.buildScratchSize) + alignment;
    auto&  scratch = target->Arena->Scratch;
    if (!scratch || scratch->Desc.Bytes < bytes)
        scratch = std::make_shared<VKBuffer>(
            Owner, BufferDesc {bytes, BufferUsage::Storage}, VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
    info.scratchData.deviceAddress = (Address(*scratch) + alignment - 1) & ~(alignment - 1);
    target->Serial                 = Owner->NextSerial;
    RecordBarrierCommand([target, inputs, scratch, instances = std::move(instances), update](Execution& e) {
        constexpr Access read {VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_SHADER_READ_BIT};
        for (const auto& source : inputs->Sources)
        {
            e.Use(static_cast<VKBuffer&>(*source.Vertices), read);
            e.Use(static_cast<VKBuffer&>(*source.Indices), read);
        }
        e.FlushBarriers();
        if (!e.Native)
            return;
        auto& state = *e.Owner;
        BuildBarrier(e, true);
        const auto* ranges = inputs->Ranges.data();
        KANS_RT(state, vkCmdBuildAccelerationStructuresKHR)(e.Native, 1, &inputs->Info, &ranges);
        if (target->Query)
        {
            BuildBarrier(e, true);
            vkCmdResetQueryPool(e.Native, target->Query, 0, 1);
            KANS_RT(state, vkCmdWriteAccelerationStructuresPropertiesKHR)(
                e.Native,
                1,
                &target->Native,
                VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
                target->Query,
                0);
        }
        BuildBarrier(e, false);
        KANS_FRAME_STAT(e.Counters.Builds += !update; e.Counters.Updates += update;
                        e.Counters.TrianglesBuilt += inputs->Triangles;)
    });
}

void BuildBottomLevel(const Handle<AccelerationStructure>&       handle,
                      bool                                       update,
                      const std::vector<RayTracingGeometryDesc>& overrides) override
{
    Outside();
    Owner->CheckThread();
    auto target = Cast<VKStructure>(handle, Owner);
    Require(!target->Top(), "Expected a bottom level");
    RecordBuild(target, std::make_shared<BuildInputs>(Owner, target->Desc, overrides), update);
}

void BuildTopLevel(const Handle<AccelerationStructure>&   handle,
                   const std::vector<RayTracingInstance>& instances,
                   bool                                   update) override
{
    Outside();
    Owner->CheckThread();
    auto target = Cast<VKStructure>(handle, Owner);
    Require(target->Top() && instances.size() <= std::get<TopLevelDesc>(target->Desc).MaxInstances,
            "Invalid top level or instance count");
    Require(!update || instances.size() == target->InstanceCount, "Changed instance layout");
    auto& data = target->PackedInstances;
    data.resize(instances.size());
    target->PreviousInstances.resize(instances.size());
    for (size_t i = 0; i < instances.size(); ++i)
    {
        const auto& instance = instances[i];
        auto& cached = target->PreviousInstances[i];
        auto& old = cached.Fields;
        if (instance.BottomLevel && cached.Bottom.lock() == instance.BottomLevel && old.CustomIndex == instance.CustomIndex &&
            old.Mask == instance.Mask && old.DisableTriangleCull == instance.DisableTriangleCull &&
            old.FlipFacing == instance.FlipFacing && old.ForceOpaque == instance.ForceOpaque &&
            old.ForceNoOpaque == instance.ForceNoOpaque &&
            old.ShaderBindingTableRecordOffset == instance.ShaderBindingTableRecordOffset &&
            !std::memcmp(old.Transform, instance.Transform, sizeof(instance.Transform)))
            continue;
        auto bottom = Cast<VKStructure>(instance.BottomLevel, Owner);
        Require(!bottom->Top() && bottom->Serial && instance.ShaderBindingTableRecordOffset < (1u << 24) &&
                    instance.CustomIndex < (1u << 24) &&
                    !(instance.ForceOpaque && instance.ForceNoOpaque),
                "Invalid ray tracing instance");
        VkAccelerationStructureInstanceKHR item {};
        std::memcpy(item.transform.matrix, instance.Transform, sizeof(instance.Transform));
        item.instanceShaderBindingTableRecordOffset = instance.ShaderBindingTableRecordOffset;
        item.instanceCustomIndex = instance.CustomIndex;
        item.mask                = instance.Mask;
        if (instance.DisableTriangleCull)
            item.flags |= VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        if (instance.FlipFacing)
            item.flags |= VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR;
        if (instance.ForceOpaque)
            item.flags |= VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
        if (instance.ForceNoOpaque)
            item.flags |= VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
        VkAccelerationStructureDeviceAddressInfoKHR address {
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        address.accelerationStructure = bottom->Native;
        item.accelerationStructureReference =
            KANS_RT(*Owner, vkGetAccelerationStructureDeviceAddressKHR)(Owner->Native.Logical, &address);
        data[i] = item;
        cached.Bottom = instance.BottomLevel;
        old = instance;
        old.BottomLevel.reset();
    }
    auto inputs                                               = std::make_shared<BuildInputs>(Owner, target->Desc);
    inputs->Geometry[0].geometry.instances.data.deviceAddress = target->Arena->Upload(Owner, data);
    inputs->Ranges[0].primitiveCount                          = uint32_t(data.size());
    RecordBuild(target, inputs, update, instances);
    target->InstanceCount = uint32_t(data.size());
}

Handle<AccelerationStructure> Compact(const Handle<AccelerationStructure>& handle) override
{
    Outside();
    auto source = Cast<VKStructure>(handle, Owner);
    auto bytes  = source->GetCompactedBytes();
    Require(bytes && *bytes, "Compaction size unavailable");
    auto target    = std::make_shared<VKStructure>(Owner, source->Desc, *bytes);
    target->Serial = Owner->NextSerial;
    Recorded.emplace_back(NativeCommand([source, target](Execution& e) {
        BuildBarrier(e, true);
        VkCopyAccelerationStructureInfoKHR copy {VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
        copy.src  = source->Native;
        copy.dst  = target->Native;
        copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
        KANS_RT(*e.Owner, vkCmdCopyAccelerationStructureKHR)(e.Native, &copy);
        BuildBarrier(e, false);
        KANS_FRAME_STAT(++e.Counters.Compactions;)
    }));
    return target;
}
#undef KANS_RT
