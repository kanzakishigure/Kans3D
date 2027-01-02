// Included after VKBuffer. The last structure releases the shared build workspace.
template<class T>
T RayFunction(State& state, const char* name)
{
    auto function = reinterpret_cast<T>(vkGetDeviceProcAddr(state.Native.Logical, name));
    Require(function != nullptr, "Acceleration structure command unavailable");
    return function;
}
#define KANS_RT(state, name) RayFunction<PFN_##name>(state, #name)

VkDeviceAddress Address(const VKBuffer& buffer)
{
    VkBufferDeviceAddressInfo info {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = buffer.Native;
    return vkGetBufferDeviceAddress(buffer.Memory.Owner->Native.Logical, &info);
}
struct BuildArena
{
    std::shared_ptr<VKBuffer> Scratch;
    struct Page
    {
        std::shared_ptr<VKBuffer> Buffer;
        uint64_t                  Serial = 0;
        size_t                    Cursor = 0;
    };
    std::vector<Page> Ring;
    VkDeviceAddress   Upload(const std::shared_ptr<State>&                          owner,
                             const std::vector<VkAccelerationStructureInstanceKHR>& instances)
    {
        size_t bytes = instances.size() * sizeof(VkAccelerationStructureInstanceKHR);
        for (auto& page : Ring)
        {
            if (page.Serial <= owner->CompletedSerial)
                page.Cursor = 0;
            else if (page.Serial != owner->NextSerial)
                continue;
            if (page.Cursor + bytes > page.Buffer->Desc.Bytes)
                continue;
            page.Serial   = owner->NextSerial;
            size_t offset = page.Cursor;
            const auto atom = owner->Native.Properties.limits.nonCoherentAtomSize;
            page.Cursor += (bytes + atom - 1) & ~(atom - 1);
            page.Buffer->Write(offset, instances.data(), bytes);
            return Address(*page.Buffer) + offset;
        }
        Ring.push_back({std::make_shared<VKBuffer>(owner,
                                                   BufferDesc {std::max<size_t>(65536, bytes),
                                                               BufferUsage::AccelerationStructureInput,
                                                               MemoryUsage::Upload})});
        return Upload(owner, instances);
    }
};

struct BuildInputs
{
    VkAccelerationStructureBuildGeometryInfoKHR Info {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    std::vector<VkAccelerationStructureGeometryKHR>       Geometry;
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> Ranges;
    std::vector<uint32_t>                                 Counts;
    std::vector<RayTracingGeometryDesc>                   Sources;
    uint64_t                                              Triangles = 0;

    BuildInputs(const std::shared_ptr<State>&              owner,
                const AccelerationStructureDesc&           desc,
                const std::vector<RayTracingGeometryDesc>& overrides = {})
    {
        const auto& limits = owner->Native.Rays;
        Require(limits.AccelerationStructures, "Acceleration structures unavailable");
        if (auto* top = std::get_if<TopLevelDesc>(&desc))
        {
            Require(top->MaxInstances && top->MaxInstances <= limits.MaxInstances, "Invalid instance capacity");
            Info.type  = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
            Info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
            if (top->AllowUpdate)
                Info.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
            VkAccelerationStructureGeometryKHR geometry {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
            geometry.geometryType       = VK_GEOMETRY_TYPE_INSTANCES_KHR;
            geometry.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
            Geometry.push_back(geometry);
            Counts.push_back(top->MaxInstances);
        }
        else
        {
            const auto& bottom = std::get<BottomLevelDesc>(desc);
            Info.type          = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            Info.flags         = bottom.PreferFastTrace ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR :
                                                          VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
            if (bottom.AllowCompaction)
                Info.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
            if (bottom.AllowUpdate)
                Info.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
            Sources = overrides.empty() ? bottom.Geometries : overrides;
            Require(!Sources.empty() && Sources.size() <= limits.MaxGeometries &&
                        Sources.size() == bottom.Geometries.size(),
                    "Changed or invalid geometry layout");
            for (const auto& src : Sources)
            {
                const auto& original = bottom.Geometries[Geometry.size()];
                Require(src.VertexStride == original.VertexStride && src.VertexCount == original.VertexCount &&
                            src.Type == original.Type && src.IndexCount == original.IndexCount &&
                            src.Opaque == original.Opaque,
                        "Changed bottom level geometry layout");
                auto   vertices = Cast<VKBuffer>(src.Vertices, owner);
                auto   indices  = Cast<VKBuffer>(src.Indices, owner);
                size_t width    = src.Type == IndexType::Uint32 ? 4 : 2;
                Require(Has(vertices->Desc.Usage, BufferUsage::AccelerationStructureInput) &&
                            Has(indices->Desc.Usage, BufferUsage::AccelerationStructureInput) && src.VertexCount &&
                            src.VertexStride >= 12 && !(src.VertexStride % 4) && !(src.VertexOffset % 4) &&
                            !(src.IndexOffset % width) && !(src.IndexCount % 3),
                        "Invalid acceleration structure triangle inputs");
                Range(vertices->Desc.Bytes, src.VertexOffset, size_t(src.VertexCount - 1) * src.VertexStride + 12);
                Range(indices->Desc.Bytes, src.IndexOffset, width * src.IndexCount);
                VkAccelerationStructureGeometryKHR geometry {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
                geometry.geometryType         = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
                geometry.flags                = src.Opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
                auto& data                    = geometry.geometry.triangles;
                data                          = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
                data.vertexFormat             = VK_FORMAT_R32G32B32_SFLOAT;
                data.vertexData.deviceAddress = Address(*vertices) + src.VertexOffset;
                data.vertexStride             = src.VertexStride;
                data.maxVertex                = src.VertexCount - 1;
                data.indexType                = width == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
                data.indexData.deviceAddress  = Address(*indices) + src.IndexOffset;
                Geometry.push_back(geometry);
                Counts.push_back(src.IndexCount / 3);
                Triangles += Counts.back();
            }
            Require(Triangles && Triangles <= limits.MaxPrimitives, "Invalid acceleration structure primitive count");
        }
        Info.geometryCount = uint32_t(Geometry.size());
        Info.pGeometries   = Geometry.data();
        for (auto count : Counts)
            Ranges.push_back({count, 0, 0, 0});
    }
};

struct VKStructure final : AccelerationStructure
{
    struct InstanceCache
    {
        RayTracingInstance Fields;
        std::weak_ptr<AccelerationStructure> Bottom;
    };
    std::vector<InstanceCache> PreviousInstances;
    std::vector<VkAccelerationStructureInstanceKHR> PackedInstances;
    std::shared_ptr<VKBuffer>                Storage;
    Allocation                               Memory;
    std::shared_ptr<BuildArena>              Arena;
    AccelerationStructureDesc                Desc;
    VkAccelerationStructureKHR               Native        = VK_NULL_HANDLE;
    VkQueryPool                              Query         = VK_NULL_HANDLE;
    uint64_t                                 Serial        = 0;
    uint32_t                                 InstanceCount = 0;
    VkAccelerationStructureBuildSizesInfoKHR Sizes {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    bool                                     Top() const { return std::holds_alternative<TopLevelDesc>(Desc); }
    const AccelerationStructureDesc&         GetDesc() const override { return Desc; }
    uint64_t                                 GetAllocationBytes() const override { return Storage->Desc.Bytes; }
    std::optional<uint64_t>                  GetCompactedBytes() const override
    {
        if (!Query || !Serial || Serial > Memory.Owner->CompletedSerial)
            return {};
        uint64_t bytes  = 0;
        auto     status = vkGetQueryPoolResults(
            Memory.Owner->Native.Logical, Query, 0, 1, sizeof(bytes), &bytes, sizeof(bytes), VK_QUERY_RESULT_64_BIT);
        if (status == VK_NOT_READY)
            return {};
        Check(status);
        return Memory.Owner->ReportEqualCompactSize ? GetAllocationBytes() : bytes;
    }
    VKStructure(const std::shared_ptr<State>& owner, const AccelerationStructureDesc& desc, uint64_t compact = 0) :
        Memory(owner), Desc(desc)
    {
        owner->CheckThread();
        BuildInputs inputs(owner, desc);
        Arena = owner->Arena.lock();
        if (!Arena)
            owner->Arena = Arena = std::make_shared<BuildArena>();
        auto device = owner->Native.Logical;
        KANS_RT(*owner, vkGetAccelerationStructureBuildSizesKHR)(
            device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &inputs.Info, inputs.Counts.data(), &Sizes);
        auto bytes = compact ? compact : Sizes.accelerationStructureSize;
        Storage    = std::make_shared<VKBuffer>(owner,
                                                BufferDesc {size_t(bytes),
                                                            BufferUsage::Storage,
                                                            MemoryUsage::DeviceLocal,
                                                            std::visit([](auto& d) { return d.DebugName; }, desc)},
                                                VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                                    VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        VkAccelerationStructureCreateInfoKHR info {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        info.buffer  = Storage->Native;
        info.size    = bytes;
        info.type    = inputs.Info.type;
        auto destroy = KANS_RT(*owner, vkDestroyAccelerationStructureKHR);
        Check(KANS_RT(*owner, vkCreateAccelerationStructureKHR)(device, &info, nullptr, &Native));
        Memory.Delete = [device, destroy, handle = Native] { destroy(device, handle, nullptr); };
        NameObject(*owner, VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, (uint64_t)Native, Storage->Desc.DebugName);
        if (!compact && !Top() && std::get<BottomLevelDesc>(desc).AllowCompaction)
        {
            VkQueryPoolCreateInfo pool {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            pool.queryType  = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
            pool.queryCount = 1;
            Check(vkCreateQueryPool(device, &pool, nullptr, &Query));
            Memory.Delete = [dispose = Memory.Delete, device, query = Query] {
                vkDestroyQueryPool(device, query, nullptr);
                dispose();
            };
        }
    }
};
