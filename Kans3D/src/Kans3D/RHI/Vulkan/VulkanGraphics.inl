// Backend-private graphics objects, included in VulkanDevice.cpp's implementation namespace.
VkDescriptorType DescriptorType(BindingType type)
{
    switch (type)
    {
        case BindingType::AccelerationStructure:
            return VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        case BindingType::UniformBuffer:
            return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        case BindingType::ReadOnlyStorageBuffer:
        case BindingType::StorageBuffer:
            return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        case BindingType::StorageTexture:
            return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        case BindingType::SampledTexture:
            return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        case BindingType::Sampler:
            return VK_DESCRIPTOR_TYPE_SAMPLER;
        case BindingType::CombinedTextureSampler:
            return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    }
    throw std::invalid_argument("Invalid binding type");
}
VkDescriptorType LayoutDescriptorType(uint32_t group, BindingType type)
{
    if (group == 0 && type == BindingType::UniformBuffer)
        return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    if (group == 0 && (type == BindingType::StorageBuffer || type == BindingType::ReadOnlyStorageBuffer))
        return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
    return DescriptorType(type);
}
struct ShaderBinding
{
    uint32_t         Group, Slot;
    BindingType      Type;
    size_t           Bytes;
    TextureDimension Dimension;
    bool             Comparison = false;
    bool             Unsigned   = false;
    bool             Multisampled = false;
    spv::ImageFormat StorageFormat = spv::ImageFormatUnknown;
    bool             Bindless = false;
};
// IDs and member names are deliberately excluded; compare the actual native byte layout.
std::string PushLayout(spirv_cross::Compiler& compiler, uint32_t id)
{
    const auto& type = compiler.get_type(id);
    std::string key;
    auto        add = [&](auto value) { key.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
    add(type.basetype);
    add(type.width);
    add(type.vecsize);
    add(type.columns);
    add(type.array.size());
    for (auto count : type.array)
        add(count);
    if (!type.array.empty())
        add(compiler.get_decoration(id, spv::DecorationArrayStride));
    add(type.member_types.size());
    for (uint32_t i = 0; i < type.member_types.size(); ++i)
    {
        add(compiler.type_struct_member_offset(type, i));
        add(compiler.get_member_decoration(id, i, spv::DecorationMatrixStride));
        add(compiler.has_member_decoration(id, i, spv::DecorationRowMajor));
        key += PushLayout(compiler, type.member_types[i]);
    }
    return key;
}
void NameObject(const State&, VkObjectType, uint64_t, const std::string&);
constexpr VkShaderStageFlags RayStages = VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR |
    VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR |
    VK_SHADER_STAGE_INTERSECTION_BIT_KHR | VK_SHADER_STAGE_CALLABLE_BIT_KHR;
struct StageMetadata
{
    std::vector<ShaderBinding> Bindings;
    std::string                PushLayout;
    uint32_t                   PushBytes = 0;
    std::array<uint32_t, 3>    Workgroup {};
};
struct VKShader final : Shader
{
    Allocation                         Memory;
    Kans::ShaderProgramCode                         DebugCode;
    std::map<Kans::ShaderProductStage, std::string> DebugSources;
    uint32_t                           PushBytes = 0;
    bool                               Compute   = false;
    std::array<uint32_t, 3>            Workgroup {};
    std::vector<ShaderBinding>         Bindings;
    std::vector<VkShaderModule>        Modules;
    std::vector<std::string>           EntryPoints;
    std::vector<VkShaderStageFlagBits> Stages;
    VKShader(std::shared_ptr<State> owner, const Kans::ShaderData& data) : Memory(std::move(owner))
    {
        VkPhysicalDeviceFeatures features {};
        vkGetPhysicalDeviceFeatures(Memory.Owner->Native.Physical, &features);
        DebugName    = data.DebugName;
        DebugCode    = data.Code;
        DebugSources = data.DebugSources;
        if (DebugName.empty())
        {
            uint64_t hash = 14695981039346656037ull;
            for (const auto& module : data.Code.Modules)
                for (auto word : module.Words)
                    hash = (hash ^ word) * 1099511628211ull;
            DebugName = "Shader-" + std::to_string(hash);
        }
        Compute = data.Code.Modules.size() == 1 && data.Code.Modules[0].Stage == Kans::ShaderProductStage::Compute;
        const bool ray = data.Code.Modules.size() == 1 &&
            data.Code.Modules.front().Stage >= Kans::ShaderProductStage::RayGeneration &&
            data.Code.Modules.front().Stage <= Kans::ShaderProductStage::Callable;
        Require(!ray || Memory.Owner->Native.Rays.RayTracingPipeline, "Ray tracing unavailable");
        Require(ray || Compute || (data.Code.Modules.size() == 2 &&
                            std::none_of(data.Code.Modules.begin(),
                                         data.Code.Modules.end(),
                                         [](const auto& m) { return m.Stage == Kans::ShaderProductStage::Compute; })),
                "Shader requires vertex+fragment, compute or one ray stage");
        const auto                         device = Memory.Owner->Native.Logical;
        std::set<Kans::ShaderProductStage> kinds;
        std::string                        pushLayout;
        std::vector<VkShaderModule>        owned;
        try
        {
            for (const auto& module : data.Code.Modules)
            {
                Require((ray || module.Stage == Kans::ShaderProductStage::Vertex ||
                         module.Stage == Kans::ShaderProductStage::Fragment ||
                         module.Stage == Kans::ShaderProductStage::Compute) &&
                            kinds.insert(module.Stage).second,
                        "Unsupported or duplicate shader stage");
                const auto*                    digest = module.Words.SourceDigest();
                auto& caches = Memory.Owner->PackagedModules;
                auto& cache  = caches[digest ? std::hash<std::string> {}(*digest) % caches.size() : 0];
                std::unique_lock moduleLock(cache.Mutex, std::defer_lock);
                std::shared_ptr<StageMetadata> info;
                std::string                    stageKey;
                if (digest)
                {
                    moduleLock.lock();
                    stageKey = *digest + "/" + std::to_string(uint32_t(module.Stage)) + "/" + module.EntryPoint;
                    info     = cache.Reflection[stageKey];
                }
                VkShaderModule native;
                if (!info)
                {
                    info = std::make_shared<StageMetadata>();
                    if (!digest)
                        ++Memory.Owner->ModuleValidations;
                    spvtools::SpirvTools validator(SPV_ENV_VULKAN_1_2);
                    std::string          diagnostic;
                    validator.SetMessageConsumer(
                        [&](spv_message_level_t, const char*, const spv_position_t&, const char* message) {
                            diagnostic = message;
                        });
                    if (!module.Words.SourceDigest() && !validator.Validate(module.Words))
                        throw std::invalid_argument("Invalid shader bytecode: " + diagnostic);
                    for (size_t cursor = 5; cursor < module.Words.size(); cursor += module.Words[cursor] >> 16)
                        if ((module.Words[cursor] & 65535) == spv::OpCapability &&
                            module.Words[cursor + 1] == spv::CapabilitySampleRateShading)
                        {
                            Require(features.sampleRateShading, "Sample rate shading is unavailable");
                        }
                    for (size_t cursor = 5; cursor < module.Words.size(); cursor += module.Words[cursor] >> 16)
                        if ((module.Words[cursor] & 65535) == spv::OpCapability)
                        {
                            const auto capability = module.Words[cursor + 1];
                            Require(capability != spv::CapabilityRayQueryKHR || Memory.Owner->Native.Rays.RayQuery,
                                    "Ray queries unavailable");
                            Require(capability != spv::CapabilityPhysicalStorageBufferAddresses ||
                                        Memory.Owner->Native.Rays.AccelerationStructures,
                                    "Device addresses unavailable");
                            Require(capability != spv::CapabilityStorageImageExtendedFormats ||
                                        Memory.Owner->Native.ExtendedStorageFormats,
                                    "Shader requires shaderStorageImageExtendedFormats");
                            Require(capability != spv::CapabilityStorageImageReadWithoutFormat ||
                                        features.shaderStorageImageReadWithoutFormat,
                                    "Shader requires shaderStorageImageReadWithoutFormat");
                            Require(capability != spv::CapabilityStorageImageWriteWithoutFormat ||
                                        features.shaderStorageImageWriteWithoutFormat,
                                    "Shader requires shaderStorageImageWriteWithoutFormat");
                        }
                    // SDK 1.3.243 SPIRV-Cross predates OpTypeHitObjectNV. The type
                    // is private to raygen, never a descriptor or push member.
                    // Substitute another two-word scalar declaration for reflection
                    // only. Vulkan receives the original shader module below.
                    auto words = module.Words.Read();
                    if (ray)
                        for (size_t i = 5; i < words.size(); i += words[i] >> 16)
                            if (words[i] == ((2u << 16) | 5281u)) // OpTypeHitObjectNV
                                words[i] = (2u << 16) | spv::OpTypeBool;
                    spirv_cross::Compiler reflection(std::move(words));
                    reflection.set_entry_point(module.EntryPoint, static_cast<spv::ExecutionModel>(module.Stage));
                    auto resources = reflection.get_shader_resources();
                    if (Compute)
                    {
                        for (uint32_t axis = 0; axis < 3; ++axis)
                            Workgroup[axis] = reflection.get_execution_mode_argument(spv::ExecutionModeLocalSize, axis);
                        const auto& limits      = Memory.Owner->Native.Properties.limits;
                        uint64_t    invocations = 1;
                        for (uint32_t axis = 0; axis < 3; ++axis)
                        {
                            Require(Workgroup[axis] && Workgroup[axis] <= limits.maxComputeWorkGroupSize[axis],
                                    "Compute local size exceeds device limits");
                            invocations *= Workgroup[axis];
                        }
                        Require(invocations <= limits.maxComputeWorkGroupInvocations,
                                "Compute local invocations exceed device limits");
                    }
                    Require(resources.subpass_inputs.empty() && resources.atomic_counters.empty(),
                            "Unsupported shader resource");
                    auto collect = [&](const auto& list, BindingType type) {
                        for (const auto& resource : list)
                        {
                            const auto& nativeType = reflection.get_type(resource.type_id);
                            const bool  bindless   = !nativeType.array.empty();
                            Require(!bindless || ((ray || module.Stage == Kans::ShaderProductStage::Fragment ||
                                                   module.Stage == Kans::ShaderProductStage::Compute) &&
                                                  Memory.Owner->Native.BindlessTextureLimit &&
                                                  type == BindingType::CombinedTextureSampler &&
                                                  nativeType.array.size() == 1 && nativeType.array.front() == 0),
                                    "Unsupported shader descriptor array");
                            ShaderBinding binding {reflection.get_decoration(resource.id, spv::DecorationDescriptorSet),
                                                   reflection.get_decoration(resource.id, spv::DecorationBinding),
                                                   type,
                                                   0,
                                                   TextureDimension::Texture2D};
                            binding.Bindless = bindless;
                            if (type == BindingType::StorageBuffer &&
                                reflection.get_buffer_block_flags(resource.id).get(spv::DecorationNonWritable))
                                binding.Type = BindingType::ReadOnlyStorageBuffer;
                            if ((binding.Type == BindingType::StorageBuffer ||
                                 binding.Type == BindingType::StorageTexture) &&
                                !Compute && !ray)
                            {
                                VkPhysicalDeviceFeatures features {};
                                vkGetPhysicalDeviceFeatures(Memory.Owner->Native.Physical, &features);
                                Require(module.Stage == Kans::ShaderProductStage::Vertex ?
                                            features.vertexPipelineStoresAndAtomics :
                                            features.fragmentStoresAndAtomics,
                                        "Storage writes unavailable in shader stage");
                            }
                            Require(binding.Group < 4, "Group exceeds backend capacity");
                            if (type == BindingType::UniformBuffer || type == BindingType::StorageBuffer)
                                binding.Bytes =
                                    reflection.get_declared_struct_size(reflection.get_type(resource.base_type_id));
                            if (type == BindingType::SampledTexture || type == BindingType::CombinedTextureSampler ||
                                type == BindingType::StorageTexture)
                            {
                                auto image = nativeType.image;
                                Require(
                                    (image.dim == spv::Dim2D || image.dim == spv::DimCube || image.dim == spv::Dim3D) &&
                                        (!image.arrayed || image.dim != spv::Dim3D),
                                    "Unsupported shader image dimension");
                                binding.Multisampled = image.ms;
                                if (type == BindingType::StorageTexture)
                                    binding.StorageFormat = image.format;
                                binding.Comparison = image.depth;
                                binding.Unsigned =
                                    reflection.get_type(image.type).basetype == spirv_cross::SPIRType::UInt;
                                binding.Dimension = image.dim == spv::Dim3D ? TextureDimension::Texture3D :
                                                    image.arrayed && image.dim == spv::Dim2D ?
                                                                              TextureDimension::Texture2DArray :
                                                    image.arrayed             ? TextureDimension::CubeArray :
                                                    image.dim == spv::DimCube ? TextureDimension::Cube :
                                                                                TextureDimension::Texture2D;
                            }
                            info->Bindings.push_back(binding);
                        }
                    };
                    collect(resources.acceleration_structures, BindingType::AccelerationStructure);
                    collect(resources.uniform_buffers, BindingType::UniformBuffer);
                    collect(resources.storage_buffers, BindingType::StorageBuffer);
                    collect(resources.storage_images, BindingType::StorageTexture);
                    collect(resources.sampled_images, BindingType::CombinedTextureSampler);
                    collect(resources.separate_images, BindingType::SampledTexture);
                    collect(resources.separate_samplers, BindingType::Sampler);
                    Require(resources.push_constant_buffers.size() <= 1, "Only one push constant block is supported");
                    for (const auto& resource : resources.push_constant_buffers)
                    {
                        auto bytes = reflection.get_declared_struct_size(reflection.get_type(resource.base_type_id));
                        Require(bytes <= 128, "Push constant block exceeds 128 bytes");
                        auto layout      = PushLayout(reflection, resource.base_type_id);
                        info->PushBytes  = uint32_t(bytes);
                        info->PushLayout = std::move(layout);
                    }
                    VkShaderModuleCreateInfo create {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
                    create.codeSize = module.Words.size() * sizeof(uint32_t);
                    create.pCode    = module.Words.data();
                    // On devices lacking imageCubeArray, a material's zero-count list makes its
                    // probe lookup unreachable. Bind a plain cube in its place. Explicit-LOD
                    // SPIR-V image samples allow unused trailing coordinate components.
                    std::vector<uint32_t> fallback;
                    if (!Memory.Owner->Native.CubeArrays &&
                        std::any_of(info->Bindings.begin(), info->Bindings.end(), [](const auto& b) {
                            return b.Dimension == TextureDimension::CubeArray;
                        }))
                    {
                        Require(!Compute, "Compute shader requires cube arrays");
                        auto words = module.Words.Read();
                        for (size_t i = 5; i < words.size();)
                        {
                            const auto op = words[i] & 65535;
                            if (op == spv::OpCapability && (words[i + 1] == spv::CapabilitySampledCubeArray ||
                                                            words[i + 1] == spv::CapabilityImageCubeArray))
                            {
                                words.erase(words.begin() + i, words.begin() + i + 2);
                                continue;
                            }
                            if (op == spv::OpTypeImage && words[i + 3] == spv::DimCube)
                                words[i + 5] = 0;
                            i += words[i] >> 16;
                        }
                        spvtools::Optimizer optimizer(SPV_ENV_VULKAN_1_2);
                        optimizer.RegisterPass(spvtools::CreateRemoveDuplicatesPass());
                        Require(
                            optimizer.Run(words.data(), words.size(), &fallback, spvtools::ValidatorOptions {}, true) &&
                                validator.Validate(fallback),
                            "Cannot lower material cube-array sampling");
                        create.codeSize = fallback.size() * sizeof(uint32_t);
                        create.pCode    = fallback.data();
                    }
                    info->Workgroup = Workgroup;
                    Check(vkCreateShaderModule(device, &create, nullptr, &native));
                    ++Memory.Owner->ModuleCreations;
                    if (digest)
                    {
                        cache.Modules[stageKey]  = native;
                        cache.Reflection[stageKey] = info;
                    }
                    else
                        owned.push_back(native);
                    NameObject(*Memory.Owner,
                               VK_OBJECT_TYPE_SHADER_MODULE,
                               (uint64_t)native,
                               DebugName + "/" + module.EntryPoint);
                }
                else
                    native = cache.Modules.at(stageKey);
                Workgroup = info->Workgroup;
                if (info->PushBytes)
                {
                    Require(!PushBytes || (PushBytes == info->PushBytes && pushLayout == info->PushLayout),
                            "Shader stages disagree about push layout");
                    PushBytes  = info->PushBytes;
                    pushLayout = info->PushLayout;
                }
                for (const auto& binding : info->Bindings)
                {
                    auto old = std::find_if(Bindings.begin(), Bindings.end(), [&](const auto& b) {
                        return b.Group == binding.Group && b.Slot == binding.Slot;
                    });
                    if (old == Bindings.end())
                        Bindings.push_back(binding);
                    else
                        Require(old->Type == binding.Type && old->Bytes == binding.Bytes &&
                                    old->Dimension == binding.Dimension && old->Comparison == binding.Comparison &&
                                    old->Unsigned == binding.Unsigned && old->Multisampled == binding.Multisampled &&
                                    old->StorageFormat == binding.StorageFormat && old->Bindless == binding.Bindless,
                                "Shader stages disagree about a binding");
                }
                Modules.push_back(native);
                EntryPoints.push_back(module.EntryPoint);
                constexpr VkShaderStageFlagBits rayBits[] = {VK_SHADER_STAGE_RAYGEN_BIT_KHR, VK_SHADER_STAGE_INTERSECTION_BIT_KHR,
                    VK_SHADER_STAGE_ANY_HIT_BIT_KHR, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR, VK_SHADER_STAGE_MISS_BIT_KHR,
                    VK_SHADER_STAGE_CALLABLE_BIT_KHR};
                Stages.push_back(ray ? rayBits[uint32_t(module.Stage) - uint32_t(Kans::ShaderProductStage::RayGeneration)] :
                                 module.Stage == Kans::ShaderProductStage::Vertex  ? VK_SHADER_STAGE_VERTEX_BIT :
                                 module.Stage == Kans::ShaderProductStage::Compute ? VK_SHADER_STAGE_COMPUTE_BIT :
                                                                                     VK_SHADER_STAGE_FRAGMENT_BIT);
            }
            for (const auto& stage : data.Reflection)
                for (const auto& binding : stage.Bindings)
                {
                    auto found = std::find_if(Bindings.begin(), Bindings.end(), [&](const auto& b) {
                        return b.Group == binding.Set && b.Slot == binding.Binding;
                    });
                    Require(found != Bindings.end() && binding.Count == (found->Bindless ? 0u : 1u) && found->Bytes == binding.BlockBytes &&
                                found->Type == (binding.Kind == Kans::ShaderBindingKind::UniformBuffer ?
                                                    BindingType::UniformBuffer :
                                                binding.Kind == Kans::ShaderBindingKind::StorageBuffer ?
                                                    BindingType::StorageBuffer :
                                                binding.Kind == Kans::ShaderBindingKind::ReadOnlyStorageBuffer ?
                                                    BindingType::ReadOnlyStorageBuffer :
                                                binding.Kind == Kans::ShaderBindingKind::StorageImage ?
                                                    BindingType::StorageTexture :
                                                binding.Kind == Kans::ShaderBindingKind::SampledImage ?
                                                    BindingType::SampledTexture :
                                                binding.Kind == Kans::ShaderBindingKind::AccelerationStructure ?
                                                    BindingType::AccelerationStructure :
                                                binding.Kind == Kans::ShaderBindingKind::Sampler ?
                                                    BindingType::Sampler :
                                                    BindingType::CombinedTextureSampler),
                            "Asset reflection disagrees with bytecode");
                    if (binding.Kind == Kans::ShaderBindingKind::CombinedImageSampler ||
                        binding.Kind == Kans::ShaderBindingKind::SampledImage ||
                        binding.Kind == Kans::ShaderBindingKind::StorageImage)
                        Require(found->Dimension == (binding.Dimension == Kans::ShaderImageDimension::Texture2DArray ? TextureDimension::Texture2DArray :
                                                     binding.Dimension == Kans::ShaderImageDimension::CubeArray ? TextureDimension::CubeArray :
                                                     binding.Dimension == Kans::ShaderImageDimension::Cube ?
                                                         TextureDimension::Cube :
                                                     binding.Dimension == Kans::ShaderImageDimension::Texture3D ?
                                                         TextureDimension::Texture3D :
                                                         TextureDimension::Texture2D),
                                "Asset image dimension disagrees with bytecode");
                }
            Memory.Delete = [device, modules = owned] {
                for (auto module : modules)
                    vkDestroyShaderModule(device, module, nullptr);
            };
        }
        catch (...)
        {
            for (auto module : owned)
                vkDestroyShaderModule(device, module, nullptr);
            throw;
        }
    }
    const Kans::ShaderProgramCode* GetProgramCode() const override { return &DebugCode; }
    uint32_t GetPushConstantBytes() const override { return PushBytes; }
    std::array<uint32_t, 3> GetWorkgroupSize() const override { return Workgroup; }
};
struct VKLayout final : BindGroupLayout
{
    Allocation            Memory;
    BindGroupLayoutDesc   Desc;
    VkDescriptorSetLayout Native = VK_NULL_HANDLE;
    uint32_t              BindlessCount = 0;
    VKLayout(std::shared_ptr<State> owner, BindGroupLayoutDesc desc) : Memory(std::move(owner)), Desc(std::move(desc))
    {
        Require(Desc.Group < 4, "Group exceeds backend capacity");
        std::sort(Desc.Entries.begin(), Desc.Entries.end(), [](auto a, auto b) { return a.Slot < b.Slot; });
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        std::vector<VkDescriptorBindingFlags> flags;
        const auto& limits = Memory.Owner->Native.Properties.limits;
        size_t dynamicUniforms = 0, dynamicStorage = 0;
        for (auto entry : Desc.Entries)
        {
            Require(entry.Type != BindingType::AccelerationStructure || Memory.Owner->Native.Rays.AccelerationStructures,
                    "Acceleration structures unavailable");
            Require(bindings.empty() || bindings.back().binding != entry.Slot, "Duplicate group slot");
            if (entry.BindlessCount)
            {
                Require(!BindlessCount && Desc.Group != 0 &&
                            entry.Type == BindingType::CombinedTextureSampler &&
                            entry.BindlessCount <= Memory.Owner->Native.BindlessTextureLimit,
                        "Invalid bindless texture layout");
                BindlessCount = entry.BindlessCount;
            }
            // Only group zero has dynamic descriptors, so it accounts for the whole pipeline.
            const auto type = LayoutDescriptorType(Desc.Group, entry.Type);
            if (type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC)
                Require(++dynamicUniforms <= limits.maxDescriptorSetUniformBuffersDynamic,
                        "Too many dynamic uniform buffers");
            if (type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)
                Require(++dynamicStorage <= limits.maxDescriptorSetStorageBuffersDynamic,
                        "Too many dynamic storage buffers");
            bindings.push_back(
                {entry.Slot,
                 type,
                 entry.BindlessCount ? entry.BindlessCount : 1,
                 VkShaderStageFlags(entry.BindlessCount ?
                     VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT |
                         (Memory.Owner->Native.Rays.RayTracingPipeline ? RayStages : 0) : VK_SHADER_STAGE_ALL),
                 nullptr});
            Require(!entry.PartiallyBound || (!entry.BindlessCount && Memory.Owner->Native.BindlessTextureLimit &&
                                              entry.Type == BindingType::CombinedTextureSampler),
                    "Optional texture descriptors unavailable");
            flags.push_back(entry.PartiallyBound ? VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT : entry.BindlessCount ?
                                VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                                    VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                                    VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT :
                                0);
        }
        VkDescriptorSetLayoutBindingFlagsCreateInfo bindingFlags {
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        bindingFlags.bindingCount = uint32_t(flags.size());
        bindingFlags.pBindingFlags = flags.data();
        VkDescriptorSetLayoutCreateInfo create {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        if (BindlessCount || std::any_of(flags.begin(), flags.end(), [](auto value) { return value != 0; }))
            create.pNext = &bindingFlags;
        if (BindlessCount)
            create.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        create.bindingCount = uint32_t(bindings.size());
        create.pBindings    = bindings.data();
        auto device         = Memory.Owner->Native.Logical;
        Check(vkCreateDescriptorSetLayout(device, &create, nullptr, &Native));
        Memory.Delete = [device, layout = Native] { vkDestroyDescriptorSetLayout(device, layout, nullptr); };
    }
    const BindGroupLayoutDesc& GetDesc() const override { return Desc; }
};
struct VKSet
{
    Allocation      Memory;
    BindGroupDesc   Resources;
    VkDescriptorSet Native;
    VKSet(std::shared_ptr<State> owner, BindGroupDesc resources, const VKLayout& layout) :
        Memory(std::move(owner)), Resources(std::move(resources))
    {
        auto device = Memory.Owner->Native.Logical;
        // Ordinary pools do not reserve any acceleration structure descriptors.
        if (layout.BindlessCount || std::any_of(Resources.Entries.begin(), Resources.Entries.end(),
                                                [](const auto& entry) { return bool(entry.Structure); }))
        {
            std::map<VkDescriptorType, uint32_t> counts;
            for (const auto& entry : layout.Desc.Entries)
                counts[LayoutDescriptorType(layout.Desc.Group, entry.Type)] +=
                    entry.BindlessCount ? entry.BindlessCount : 1;
            std::vector<VkDescriptorPoolSize> sizes;
            for (const auto& [type, count] : counts)
                sizes.push_back({type, count});
            VkDescriptorPoolCreateInfo poolInfo {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            poolInfo.flags = layout.BindlessCount ? VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT : 0;
            poolInfo.maxSets = 1;
            poolInfo.poolSizeCount = uint32_t(sizes.size());
            poolInfo.pPoolSizes = sizes.data();
            VkDescriptorPool pool;
            Check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool));
            Memory.Delete = [device, pool] { vkDestroyDescriptorPool(device, pool, nullptr); };
            VkDescriptorSetAllocateInfo allocation {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            allocation.descriptorPool = pool;
            allocation.descriptorSetCount = 1;
            allocation.pSetLayouts = &layout.Native;
            Check(vkAllocateDescriptorSets(device, &allocation, &Native));
            ++Memory.Owner->RecordingDescriptors().Allocations;
            return;
        }
        auto [pool, set] = Memory.Owner->AllocateSet(layout.Native);
        Native           = set;
        Memory.Delete    = [device, pool = pool, set = set] { Check(vkFreeDescriptorSets(device, pool, 1, &set)); };
    }
};
struct VKGroup final : BindGroup
{
    struct OwnerReference
    {
        std::shared_ptr<State> Owner;
    } Memory;
    BindGroupDesc          Desc;
    std::shared_ptr<VKSet> Set;
    std::vector<uint32_t>  DynamicOffsets;
    VKGroup(std::shared_ptr<State> owner, BindGroupDesc desc) : Memory {std::move(owner)}, Desc(std::move(desc))
    {
        auto  layout  = Cast<VKLayout>(Desc.Layout, Memory.Owner);
        if (layout->BindlessCount)
            Memory.Owner->CheckThread();
        auto& entries = Desc.Entries;
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.Slot < b.Slot; });
        Require(entries.size() + size_t(layout->BindlessCount != 0) == layout->Desc.Entries.size(),
                "Bind group entries do not match layout");
        std::string key;
        auto        add = [&](const auto& value) { key.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
        add(layout->Native);
        auto                                resources = Desc;
        std::vector<VkDescriptorBufferInfo> buffers(entries.size());
        std::vector<VkDescriptorImageInfo>  images(entries.size());
        std::vector<VkWriteDescriptorSet>   writes(entries.size());
        std::vector<VkWriteDescriptorSetAccelerationStructureKHR> structures;
        size_t layoutIndex = 0;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            auto&       entry    = entries[i];
            if (layout->Desc.Entries[layoutIndex].BindlessCount)
                ++layoutIndex;
            const auto& expected = layout->Desc.Entries[layoutIndex++];
            Require(entry.Slot == expected.Slot, "Bind group slot mismatch");
            bool buffer  = expected.Type == BindingType::UniformBuffer || expected.Type == BindingType::StorageBuffer ||
                           expected.Type == BindingType::ReadOnlyStorageBuffer;
            bool texture = expected.Type == BindingType::SampledTexture ||
                           expected.Type == BindingType::CombinedTextureSampler ||
                           expected.Type == BindingType::StorageTexture;
            bool sampler =
                expected.Type == BindingType::Sampler || expected.Type == BindingType::CombinedTextureSampler;
            if (expected.PartiallyBound && !entry.TextureResource && !entry.SamplerResource &&
                !entry.BufferResource && !entry.Structure)
            {
                // A zero-count shader path must not dynamically access this slot.
                add(VkImageView {});
                add(VkSampler {});
                continue;
            }
            Require(bool(entry.BufferResource) == buffer && bool(entry.TextureResource) == texture &&
                        bool(entry.SamplerResource) == sampler &&
                        bool(entry.Structure) == (expected.Type == BindingType::AccelerationStructure),
                    "Bind group resource type mismatch");
            if (buffer)
            {
                auto b = Cast<VKBuffer>(entry.BufferResource, Memory.Owner);
                Require(Has(b->Desc.Usage,
                            expected.Type == BindingType::UniformBuffer ? BufferUsage::Uniform : BufferUsage::Storage),
                        "Binding buffer usage mismatch");
                size_t bytes = entry.Bytes ? entry.Bytes : b->Desc.Bytes - std::min(entry.Offset, b->Desc.Bytes);
                Range(b->Desc.Bytes, entry.Offset, bytes);
                auto&  limits    = Memory.Owner->Native.Properties.limits;
                size_t alignment = expected.Type == BindingType::UniformBuffer ?
                                       limits.minUniformBufferOffsetAlignment :
                                       limits.minStorageBufferOffsetAlignment;
                size_t maxBytes  = expected.Type == BindingType::UniformBuffer ? limits.maxUniformBufferRange :
                                                                                 limits.maxStorageBufferRange;
                Require(bytes > 0 && bytes <= maxBytes && entry.Offset % alignment == 0,
                        "Invalid buffer binding range or alignment");
                size_t baseOffset = entry.Offset;
                if (layout->Desc.Group == 0)
                {
                    // Keep large offsets portable too: move an aligned multiple
                    // into the descriptor base when the dynamic uint32 range ends.
                    size_t span = (size_t(UINT32_MAX) / alignment) * alignment;
                    baseOffset  = entry.Offset / span * span;
                    DynamicOffsets.push_back(uint32_t(entry.Offset - baseOffset));
                }
                buffers[i]                  = {b->Native, baseOffset, bytes};
                resources.Entries[i].Offset = baseOffset;
                resources.Entries[i].Bytes  = bytes;
                add(b->Native);
                add(baseOffset);
                add(bytes);
            }
            if (texture)
            {
                auto t = Cast<VKTexture>(entry.TextureResource, Memory.Owner);
                const bool storage = expected.Type == BindingType::StorageTexture;
                Require(Has(t->Desc.Usage, storage ? TextureUsage::Storage : TextureUsage::Sampled),
                        "Binding texture usage mismatch");
                Require(!storage || entry.Aspect == TextureAspect::Default, "Storage image requires colour aspect");
                Require(!storage || entry.Subresource ||
                            ((t->Desc.Dimension == TextureDimension::Texture3D || t->Desc.Dimension == TextureDimension::Texture2DArray) && t->Desc.MipLevels == 1),
                        "Storage image requires a subresource or a single-mip array or volume");
                Require(entry.Aspect == TextureAspect::Default || entry.Subresource.has_value(),
                        "Stencil requires a subresource view");
                Require(!entry.As2DArray || (t->ArrayView && !storage && !entry.Subresource &&
                                              t->Desc.Dimension == TextureDimension::Texture2D),
                        "Single-layer 2D array view unavailable");
                Require(!entry.AsCubeArray || (t->ArrayView && !storage && !entry.Subresource),
                        "Single-slice cube array view unavailable");
                images[i].imageView = storage && !entry.Subresource && t->Desc.Dimension == TextureDimension::Texture2DArray ? t->SampledView :
                                      entry.As2DArray ? t->ArrayView :
                                      storage ? t->Views[t->Index(entry.Subresource.value_or(TextureSubresource {}))] :
                                      entry.Subresource ? t->SampleViewFor(*entry.Subresource, entry.Aspect) :
                                      entry.AsCubeArray ? t->ArrayView :
                                                          t->SampledView;
                add(images[i].imageView);
                images[i].imageLayout =
                    storage ? VK_IMAGE_LAYOUT_GENERAL :
                    Info(t->Desc.PixelFormat).Depth() && Has(t->Desc.Usage, TextureUsage::DepthStencil) ?
                              VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL :
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
            if (sampler)
            {
                images[i].sampler = Cast<VKSampler>(entry.SamplerResource, Memory.Owner)->Native;
                add(images[i].sampler);
            }
            writes[i]                 = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            if (entry.Structure)
            {
                auto structure = Cast<VKStructure>(entry.Structure, Memory.Owner);
                Require(structure->Top(), "Only top levels can be bound");
                if (structures.empty())
                    structures.resize(entries.size());
                structures[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, nullptr,
                                 1, &structure->Native};
                writes[i].pNext = &structures[i];
                add(structure->Native);
            }
            writes[i].dstBinding      = entry.Slot;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType  = LayoutDescriptorType(layout->Desc.Group, expected.Type);
            writes[i].pBufferInfo     = buffer ? &buffers[i] : nullptr;
            writes[i].pImageInfo      = texture || sampler ? &images[i] : nullptr;
        }
        auto& cache = Memory.Owner->RecordingDescriptors().Cache;
        if (layout->Desc.Group == 0)
            Set = cache[key].lock();
        if (!Set)
        {
            Set = std::make_shared<VKSet>(Memory.Owner, std::move(resources), *layout);
            writes.erase(std::remove_if(writes.begin(), writes.end(), [](const auto& write) {
                return !write.descriptorCount;
            }), writes.end());
            for (auto& write : writes)
                write.dstSet = Set->Native;
            vkUpdateDescriptorSets(Memory.Owner->Native.Logical, uint32_t(writes.size()), writes.data(), 0, nullptr);
            if (layout->Desc.Group == 0)
                cache[std::move(key)] = Set;
        }
    }
};
VkFormat AttributeFormat(VertexFormat type)
{
    static const VkFormat formats[] = {VK_FORMAT_R32_SFLOAT,
                                       VK_FORMAT_R32G32_SFLOAT,
                                       VK_FORMAT_R32G32B32_SFLOAT,
                                       VK_FORMAT_R32G32B32A32_SFLOAT,
                                       VK_FORMAT_R32_UINT,
                                       VK_FORMAT_R32G32_UINT,
                                       VK_FORMAT_R32G32B32_UINT,
                                       VK_FORMAT_R32G32B32A32_UINT,
                                       VK_FORMAT_R8G8B8A8_UNORM};
    Require(uint32_t(type) < 9, "Invalid vertex format");
    return formats[uint32_t(type)];
}
uint32_t AttributeBytes(VertexFormat type)
{
    AttributeFormat(type);
    return type == VertexFormat::Unorm8x4 ? 4 : (uint32_t(type) % 4 + 1) * 4;
}
VkCompareOp Compare(CompareOp op)
{
    Require(uint32_t(op) < 8, "Invalid compare operation");
    return VkCompareOp(op);
}
VkStencilOp Stencil(StencilOp op)
{
    Require(uint32_t(op) < 8, "Invalid stencil operation");
    return VkStencilOp(op);
}
VkBlendFactor Factor(BlendFactor factor)
{
    static const VkBlendFactor values[] = {VK_BLEND_FACTOR_ZERO,
                                           VK_BLEND_FACTOR_ONE,
                                           VK_BLEND_FACTOR_SRC_COLOR,
                                           VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
                                           VK_BLEND_FACTOR_SRC_ALPHA,
                                           VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                           VK_BLEND_FACTOR_DST_COLOR,
                                           VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
                                           VK_BLEND_FACTOR_DST_ALPHA,
                                           VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA};
    Require(uint32_t(factor) < 10, "Invalid blend factor");
    return values[uint32_t(factor)];
}
void ValidatePipeline(const std::shared_ptr<State>& owner, const PipelineDesc& desc)
{
    Require(desc.Samples == 1 || desc.Samples == 2 || desc.Samples == 4 || desc.Samples == 8,
            "Invalid pipeline sample count");
    for (auto format : desc.ColorFormats)
    {
        TextureDesc texture;
        texture.PixelFormat = format;
        texture.Usage       = TextureUsage::RenderTarget;
        Require(SupportedSamples(owner->Native, texture) & desc.Samples, "Unsupported pipeline color samples");
    }
    if (desc.HasDepthStencil)
    {
        TextureDesc texture;
        texture.PixelFormat = desc.DepthStencilFormat;
        texture.Usage       = TextureUsage::DepthStencil;
        Require(SupportedSamples(owner->Native, texture) & desc.Samples, "Unsupported pipeline depth samples");
    }
    auto shader = Cast<VKShader>(desc.Program, owner);
    Require(shader->Stages.size() == 2, "Graphics pipeline requires a graphics program");
    Require(desc.PushConstantBytes >= shader->PushBytes && desc.PushConstantBytes <= 128 &&
                desc.PushConstantBytes % 4 == 0,
            "Pipeline push constant range mismatch");
    Require(desc.ColorFormats.size() <= owner->Native.Properties.limits.maxColorAttachments &&
                desc.Blends.size() == desc.ColorFormats.size(),
            "Pipeline blend/target count mismatch");
    std::set<uint32_t> groups;
    for (const auto& layout : desc.GroupLayouts)
        Require(groups.insert(Cast<VKLayout>(layout, owner)->Desc.Group).second, "Duplicate pipeline group");
    for (auto binding : shader->Bindings)
    {
        bool found = false;
        for (const auto& layout : desc.GroupLayouts)
            if (layout->GetDesc().Group == binding.Group)
                for (auto entry : layout->GetDesc().Entries)
                    if (entry.Slot == binding.Slot && entry.Type == binding.Type &&
                        binding.Bindless == (entry.BindlessCount != 0))
                        found = true;
        Require(found, "Pipeline layout omits shader binding");
    }
    for (size_t i = 0; i < desc.ColorFormats.size(); ++i)
        Require(!Info(desc.ColorFormats[i]).Depth() &&
                    (desc.ColorFormats[i] != Format::R32Uint || !desc.Blends[i].Enabled),
                "Invalid color format or integer blending");
    if (desc.HasDepthStencil)
        Require(Info(desc.DepthStencilFormat).Depth(), "Invalid depth target format");
    Require(!desc.DepthStencil.StencilTest || (desc.HasDepthStencil && Info(desc.DepthStencilFormat).Stencil()),
            "Stencil needs a stencil format");
    std::set<uint32_t> slots, locations;
    for (auto b : desc.VertexBindings)
        Require(b.Stride && b.Slot < 16 && slots.insert(b.Slot).second, "Invalid vertex binding");
    for (auto a : desc.Attributes)
    {
        Require(a.Location < 16 && locations.insert(a.Location).second && slots.count(a.BufferSlot),
                "Invalid vertex attribute");
        auto b = std::find_if(desc.VertexBindings.begin(), desc.VertexBindings.end(), [&](auto binding) {
            return binding.Slot == a.BufferSlot;
        });
        Range(b->Stride, a.Offset, AttributeBytes(a.Type));
    }
}
// Names are diagnostic metadata; they deliberately do not participate in pipeline cache keys.
void NameObject(const State& state, VkObjectType type, uint64_t object, const std::string& name)
{
#ifndef KS_DIST
    if (state.Native.SetObjectName && !name.empty())
    {
        VkDebugUtilsObjectNameInfoEXT info {VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
        info.objectType   = type;
        info.objectHandle = object;
        info.pObjectName  = name.c_str();
        state.Native.SetObjectName(state.Native.Logical, &info);
    }
#endif
}
const char* PipelineResultName(VkResult result)
{
    switch (result)
    {
        case VK_ERROR_OUT_OF_HOST_MEMORY:
            return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY:
            return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED:
            return "VK_ERROR_INITIALIZATION_FAILED";
        case VK_ERROR_DEVICE_LOST:
            return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_MEMORY_MAP_FAILED:
            return "VK_ERROR_MEMORY_MAP_FAILED";
        case VK_ERROR_LAYER_NOT_PRESENT:
            return "VK_ERROR_LAYER_NOT_PRESENT";
        case VK_ERROR_EXTENSION_NOT_PRESENT:
            return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case VK_ERROR_FEATURE_NOT_PRESENT:
            return "VK_ERROR_FEATURE_NOT_PRESENT";
        case VK_ERROR_INCOMPATIBLE_DRIVER:
            return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case VK_ERROR_TOO_MANY_OBJECTS:
            return "VK_ERROR_TOO_MANY_OBJECTS";
        case VK_ERROR_FORMAT_NOT_SUPPORTED:
            return "VK_ERROR_FORMAT_NOT_SUPPORTED";
        case VK_ERROR_FRAGMENTED_POOL:
            return "VK_ERROR_FRAGMENTED_POOL";
        case VK_ERROR_OUT_OF_POOL_MEMORY:
            return "VK_ERROR_OUT_OF_POOL_MEMORY";
        case VK_ERROR_INVALID_EXTERNAL_HANDLE:
            return "VK_ERROR_INVALID_EXTERNAL_HANDLE";
        case VK_ERROR_FRAGMENTATION:
            return "VK_ERROR_FRAGMENTATION";
        case VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS:
            return "VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS";
        case VK_ERROR_VALIDATION_FAILED_EXT:
            return "VK_ERROR_VALIDATION_FAILED_EXT";
        case VK_ERROR_NOT_PERMITTED_KHR:
            return "VK_ERROR_NOT_PERMITTED_KHR";
        case VK_ERROR_INVALID_SHADER_NV:
            return "VK_ERROR_INVALID_SHADER_NV";
        case VK_PIPELINE_COMPILE_REQUIRED:
            return "VK_PIPELINE_COMPILE_REQUIRED";
        case VK_ERROR_UNKNOWN:
            return "VK_ERROR_UNKNOWN";
        default:
            return "VK_RESULT_UNRECOGNIZED";
    }
}
void CheckPipeline(VkResult result, const std::string& name, const VKShader& shader)
{
    if (result == VK_SUCCESS)
        return;
    std::string entries;
    for (const auto& entry : shader.EntryPoints)
        entries += (entries.empty() ? "" : ", ") + entry;
    const auto message = "Vulkan pipeline '" + name + "' (shader '" + shader.DebugName + "', entry point '" + entries +
                         "') failed: " + PipelineResultName(result) + " (" + std::to_string(result) + ")";
    if (result == VK_ERROR_DEVICE_LOST)
        throw DeviceLost(message);
    static std::mutex                 mutex;
    static std::set<std::string>      dumped;
    const std::lock_guard<std::mutex> lock(mutex);
    if (dumped.insert(name).second)
    {
        try
        {
            const auto  root      = KansFileSystem::GetProjectRoot();
            const auto  directory = root.empty() ? std::filesystem::current_path() / "FailedShaders" : root / "Cache/FailedShaders";
            std::string safe;
            for (unsigned char c : name)
                safe += ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                         c == '_') ?
                            char(c) :
                            '_';
            if (safe.size() > 160)
                safe.resize(160);
            // Preserve identity when punctuation or truncation produces the same basename.
            uint64_t hash = 14695981039346656037ull;
            for (unsigned char c : name)
                hash = (hash ^ c) * 1099511628211ull;
            safe += "-" + std::to_string(hash);
            if (!KansFileSystem::Exists(directory) && !KansFileSystem::CreateDirectories(directory))
                throw std::runtime_error("Cannot create shader dump directory");
            for (const auto& module : shader.DebugCode.Modules)
            {
                const std::string stage = module.Stage == Kans::ShaderProductStage::Compute ? "comp" :
                                          module.Stage == Kans::ShaderProductStage::Vertex  ? "vert" :
                                                                                              "frag";
                const auto        base  = directory / (safe + (shader.Compute ? "" : "." + stage));
                std::ofstream     binary;
                binary.exceptions(std::ios::badbit | std::ios::failbit);
                binary.open(base.string() + ".spv", std::ios::binary);
                binary.write(reinterpret_cast<const char*>(module.Words.data()),
                             module.Words.size() * sizeof(uint32_t));
                binary.close();
                if (auto source = shader.DebugSources.find(module.Stage); source != shader.DebugSources.end())
                {
                    std::ofstream text;
                    text.exceptions(std::ios::badbit | std::ios::failbit);
                    text.open((directory / (safe + "." + stage)).string(), std::ios::binary);
                    text << source->second;
                    text.close();
                }
            }
            if (Log::GetCoreLogger())
                CORE_ERROR("{}; shader dump: {}",
                              message,
                              (directory / (safe + (shader.Compute ? ".spv" : ".vert.spv"))).string());
        }
        catch (const std::exception& error)
        {
            if (Log::GetCoreLogger())
                CORE_ERROR("{}; shader dump failed: {}", message, error.what());
        }
    }
    throw PipelineCreationError(message);
}
bool InjectPipelineFailure(State& state, const std::string& name)
{
    ++state.PipelineAttempts;
    if (!s_PipelineDevice)
        ++state.InlinePipelineAttempts;
    std::lock_guard lock(state.PipelineDiagnostics);
    return !state.FailPipeline.empty() && name.find(state.FailPipeline) != std::string::npos;
}

struct VKPipeline final : Pipeline
{
    std::atomic<bool> PluginOnly {false};
    Allocation       Memory;
    PipelineDesc     Desc;
    VkPipeline       Native = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    Handle<VKLayout> EmptyLayout;
    bool               DynamicDepth = false;
    Handle<VKPipeline> Shared;
    VKPipeline(Handle<VKPipeline> source, const PipelineDesc& desc) :
        Memory(source->Memory.Owner), Desc(desc), Native(source->Native), Layout(source->Layout),
        DynamicDepth(true), Shared(std::move(source))
    {}
    VKPipeline(std::shared_ptr<State> owner, PipelineDesc desc, bool dynamicDepth = false) :
        Memory(std::move(owner)), Desc(std::move(desc)), DynamicDepth(dynamicDepth)
    {
        auto                               device = Memory.Owner->Native.Logical;
        auto                               shader = Cast<VKShader>(Desc.Program, Memory.Owner);
        std::vector<VkDescriptorSetLayout> layouts;
        for (const auto& layout : Desc.GroupLayouts)
        {
            auto l = Cast<VKLayout>(layout, Memory.Owner);
            if (layouts.size() <= l->Desc.Group)
                layouts.resize(l->Desc.Group + 1, VK_NULL_HANDLE);
            layouts[l->Desc.Group] = l->Native;
        }
        if (std::find(layouts.begin(), layouts.end(), VK_NULL_HANDLE) != layouts.end())
        {
            EmptyLayout = std::make_shared<VKLayout>(Memory.Owner, BindGroupLayoutDesc {});
            for (auto& layout : layouts)
                if (!layout)
                    layout = EmptyLayout->Native;
        }
        VkPushConstantRange        push {VK_SHADER_STAGE_ALL_GRAPHICS, 0, Desc.PushConstantBytes};
        VkPipelineLayoutCreateInfo layout {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layout.setLayoutCount         = uint32_t(layouts.size());
        layout.pSetLayouts            = layouts.data();
        layout.pushConstantRangeCount = Desc.PushConstantBytes ? 1 : 0;
        layout.pPushConstantRanges    = &push;
        Check(vkCreatePipelineLayout(device, &layout, nullptr, &Layout));
        try
        {
            const VkSpecializationMapEntry entry {0, 0, sizeof(uint32_t)};
            const VkSpecializationInfo specialization {1, &entry, sizeof(uint32_t), &Desc.FragmentConstant};
            std::vector<VkPipelineShaderStageCreateInfo> stages;
            for (size_t i = 0; i < shader->Modules.size(); ++i)
            {
                VkPipelineShaderStageCreateInfo stage {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
                stage.stage  = shader->Stages[i];
                stage.module = shader->Modules[i];
                stage.pName  = shader->EntryPoints[i].c_str();
                if (stage.stage == VK_SHADER_STAGE_FRAGMENT_BIT && Desc.FragmentConstant != UINT32_MAX)
                    stage.pSpecializationInfo = &specialization;
                stages.push_back(stage);
            }
            std::vector<VkVertexInputBindingDescription> bindings;
            for (auto b : Desc.VertexBindings)
                bindings.push_back(
                    {b.Slot, b.Stride, b.PerInstance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
            std::vector<VkVertexInputAttributeDescription> attributes;
            for (auto a : Desc.Attributes)
                attributes.push_back({a.Location, a.BufferSlot, AttributeFormat(a.Type), a.Offset});
            VkPipelineVertexInputStateCreateInfo vertex {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            vertex.vertexBindingDescriptionCount   = uint32_t(bindings.size());
            vertex.pVertexBindingDescriptions      = bindings.data();
            vertex.vertexAttributeDescriptionCount = uint32_t(attributes.size());
            vertex.pVertexAttributeDescriptions    = attributes.data();
            VkPipelineInputAssemblyStateCreateInfo assembly {
                VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            switch (Desc.Primitive)
            {
                case Topology::TriangleList:
                    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
                    break;
                case Topology::TriangleStrip:
                    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
                    break;
                case Topology::LineList:
                    assembly.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
                    break;
                case Topology::PointList:
                    assembly.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
                    break;
                default:
                    throw std::invalid_argument("Invalid topology");
            }
            VkPipelineViewportStateCreateInfo viewport {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            viewport.viewportCount = 1;
            viewport.scissorCount  = 1;
            VkPipelineRasterizationStateCreateInfo raster {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            VkPipelineRasterizationLineStateCreateInfoEXT line {
                VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT};
            if (Memory.Owner->Native.BresenhamLines && !Desc.AlphaToCoverage)
            {
                line.lineRasterizationMode = VK_LINE_RASTERIZATION_MODE_BRESENHAM_EXT;
                raster.pNext               = &line;
            }
            raster.polygonMode =
                Desc.Rasterizer.Polygon == PolygonMode::Line ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
            raster.cullMode  = Desc.Rasterizer.Cull == CullMode::None  ? VK_CULL_MODE_NONE :
                               Desc.Rasterizer.Cull == CullMode::Front ? VK_CULL_MODE_FRONT_BIT :
                                                                         VK_CULL_MODE_BACK_BIT;
            raster.frontFace = Desc.Rasterizer.Front == FrontFace::CounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE :
                                                                                      VK_FRONT_FACE_CLOCKWISE;
            raster.depthBiasEnable = DynamicDepth || Desc.Rasterizer.DepthBiasConstant != 0 || Desc.Rasterizer.DepthBiasSlope != 0;
            raster.depthBiasConstantFactor = Desc.Rasterizer.DepthBiasConstant;
            raster.depthBiasSlopeFactor    = Desc.Rasterizer.DepthBiasSlope;
            raster.lineWidth               = 1;
            VkPipelineMultisampleStateCreateInfo multisample {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            multisample.rasterizationSamples  = VkSampleCountFlagBits(desc.Samples);
            multisample.alphaToCoverageEnable = desc.AlphaToCoverage;
            auto stencil                     = [](const StencilFaceState& face) {
                return VkStencilOpState {Stencil(face.Fail),
                                         Stencil(face.Pass),
                                         Stencil(face.DepthFail),
                                         Compare(face.Compare),
                                         face.ReadMask,
                                         face.WriteMask,
                                         face.Reference};
            };
            VkPipelineDepthStencilStateCreateInfo depth {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            depth.depthTestEnable   = Desc.DepthStencil.DepthTest;
            depth.depthWriteEnable  = Desc.DepthStencil.DepthWrite;
            depth.depthCompareOp    = Compare(Desc.DepthStencil.DepthCompare);
            depth.stencilTestEnable = Desc.DepthStencil.StencilTest;
            depth.front             = stencil(Desc.DepthStencil.Front);
            depth.back              = stencil(Desc.DepthStencil.Back);
            std::vector<VkPipelineColorBlendAttachmentState> blends;
            for (auto b : Desc.Blends)
            {
                Require(uint32_t(b.ColorOp) < 5 && uint32_t(b.AlphaOp) < 5 && b.WriteMask <= 15,
                        "Invalid blend operation or mask");
                blends.push_back({b.Enabled,
                                  Factor(b.SourceColor),
                                  Factor(b.DestinationColor),
                                  VkBlendOp(b.ColorOp),
                                  Factor(b.SourceAlpha),
                                  Factor(b.DestinationAlpha),
                                  VkBlendOp(b.AlphaOp),
                                  b.WriteMask});
            }
            VkPipelineColorBlendStateCreateInfo blend {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            blend.attachmentCount                            = uint32_t(blends.size());
            blend.pAttachments                               = blends.data();
            VkDynamicState                   dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                                                  VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
            VkPipelineDynamicStateCreateInfo dynamic {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dynamic.dynamicStateCount = DynamicDepth ? 4 : 2;
            dynamic.pDynamicStates    = dynamicStates;
            std::vector<VkFormat> formats;
            for (auto format : Desc.ColorFormats)
                formats.push_back(Info(format).Native);
            VkPipelineRenderingCreateInfo rendering {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
            rendering.colorAttachmentCount    = uint32_t(formats.size());
            rendering.pColorAttachmentFormats = formats.data();
            if (Desc.HasDepthStencil)
            {
                rendering.depthAttachmentFormat = Info(Desc.DepthStencilFormat).Native;
                if (Info(Desc.DepthStencilFormat).Stencil())
                    rendering.stencilAttachmentFormat = rendering.depthAttachmentFormat;
            }
            VkGraphicsPipelineCreateInfo create {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            create.pNext               = &rendering;
            create.stageCount          = uint32_t(stages.size());
            create.pStages             = stages.data();
            create.pVertexInputState   = &vertex;
            create.pInputAssemblyState = &assembly;
            create.pViewportState      = &viewport;
            create.pRasterizationState = &raster;
            create.pMultisampleState   = &multisample;
            create.pDepthStencilState  = &depth;
            create.pColorBlendState    = &blend;
            create.pDynamicState       = &dynamic;
            create.layout              = Layout;
            if (Desc.DebugName.empty())
                Desc.DebugName = shader->DebugName;
            const bool capture = Memory.Owner->Native.CaptureRayStats &&
                                 Desc.DebugName.find("Standard") != std::string::npos;
            if (capture)
                create.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
            const auto result = InjectPipelineFailure(*Memory.Owner, Desc.DebugName) ? VK_ERROR_UNKNOWN : [&] {
                KANS_PROFILE_SCOPE("Compile graphics pipeline");
                KANS_PROFILE_TEXT(shader->DebugName.data(), shader->DebugName.size());
                KANS_FRAME_STAT(if (!s_PipelineDevice && Memory.Owner->Native.ProfileFrames) {
                    ++Memory.Owner->Native.FrameCounters.PipelineCompiles;
                    RecordProfileCompile(Desc.DebugName, true);
                })
                return vkCreateGraphicsPipelines(device, Memory.Owner->PipelineCache, 1, &create, nullptr, &Native);
            }();
            CheckPipeline(result, Desc.DebugName, *shader);
            if (capture)
            {
                VkPipelineInfoKHR request {VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, nullptr, Native};
                uint32_t count = 0;
                const auto query = KANS_RT(*Memory.Owner, vkGetPipelineExecutablePropertiesKHR);
                const auto stats = KANS_RT(*Memory.Owner, vkGetPipelineExecutableStatisticsKHR);
                if (query(device, &request, &count, nullptr) == VK_SUCCESS && count)
                {
                    std::vector<VkPipelineExecutablePropertiesKHR> props(count, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});
                    if (query(device, &request, &count, props.data()) == VK_SUCCESS)
                        for (uint32_t i = 0; i < count; ++i)
                        {
                            if (!(props[i].stages & VK_SHADER_STAGE_FRAGMENT_BIT)) continue;
                            VkPipelineExecutableInfoKHR item {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, nullptr, Native, i};
                            uint32_t n = 0;
                            if (stats(device, &item, &n, nullptr) != VK_SUCCESS || !n) continue;
                            std::vector<VkPipelineExecutableStatisticKHR> values(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
                            if (stats(device, &item, &n, values.data()) == VK_SUCCESS)
                                for (const auto& value : values)
                                    if (value.format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR)
                                        std::printf("Fragment %s %s %llu\n", Desc.DebugName.c_str(), value.name,
                                                    static_cast<unsigned long long>(value.value.u64));
                        }
                }
            }
            NameObject(*Memory.Owner, VK_OBJECT_TYPE_PIPELINE, (uint64_t)Native, Desc.DebugName);
            ++Memory.Owner->PipelineCreations;
            Memory.Delete = [device, pipeline = Native, nativeLayout = Layout] {
                vkDestroyPipeline(device, pipeline, nullptr);
                vkDestroyPipelineLayout(device, nativeLayout, nullptr);
            };
        }
        catch (...)
        {
            if (Native)
                vkDestroyPipeline(device, Native, nullptr);
            vkDestroyPipelineLayout(device, Layout, nullptr);
            throw;
        }
    }
    const PipelineDesc& GetDesc() const override { return Desc; }
};

struct VKComputePipeline final : ComputePipeline
{
    std::atomic<bool> PluginOnly {false};
    Allocation          Memory;
    ComputePipelineDesc Desc;
    VkPipeline          Native = VK_NULL_HANDLE;
    VkPipelineLayout    Layout = VK_NULL_HANDLE;
    Handle<VKLayout>    EmptyLayout;
    VKComputePipeline(std::shared_ptr<State> owner, ComputePipelineDesc desc) :
        Memory(std::move(owner)), Desc(std::move(desc))
    {
        auto shader = Cast<VKShader>(Desc.Program, Memory.Owner);
        Require(shader->Compute, "Compute pipeline requires a compute program");
        Require(Desc.PushConstantBytes >= shader->PushBytes && Desc.PushConstantBytes <= 128 &&
                    Desc.PushConstantBytes % 4 == 0,
                "Compute push constant range mismatch");
        std::vector<VkDescriptorSetLayout> layouts;
        for (const auto& handle : Desc.GroupLayouts)
        {
            auto l = Cast<VKLayout>(handle, Memory.Owner);
            if (layouts.size() <= l->Desc.Group)
                layouts.resize(l->Desc.Group + 1);
            Require(!layouts[l->Desc.Group], "Duplicate compute pipeline group");
            layouts[l->Desc.Group] = l->Native;
        }
        for (const auto& binding : shader->Bindings)
        {
            bool found = false;
            for (const auto& l : Desc.GroupLayouts)
                if (l->GetDesc().Group == binding.Group)
                    for (const auto& entry : l->GetDesc().Entries)
                        found |= entry.Slot == binding.Slot && entry.Type == binding.Type &&
                                 binding.Bindless == (entry.BindlessCount != 0);
            Require(found, "Compute pipeline layout disagrees with reflected binding");
        }
        if (std::find(layouts.begin(), layouts.end(), VK_NULL_HANDLE) != layouts.end())
        {
            EmptyLayout = std::make_shared<VKLayout>(Memory.Owner, BindGroupLayoutDesc {});
            for (auto& l : layouts)
                if (!l)
                    l = EmptyLayout->Native;
        }
        auto                       device = Memory.Owner->Native.Logical;
        VkPushConstantRange        push {VK_SHADER_STAGE_COMPUTE_BIT, 0, Desc.PushConstantBytes};
        VkPipelineLayoutCreateInfo layout {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layout.setLayoutCount         = uint32_t(layouts.size());
        layout.pSetLayouts            = layouts.data();
        layout.pushConstantRangeCount = Desc.PushConstantBytes ? 1 : 0;
        layout.pPushConstantRanges    = &push;
        Check(vkCreatePipelineLayout(device, &layout, nullptr, &Layout));
        try
        {
            VkComputePipelineCreateInfo create {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            create.layout       = Layout;
            create.stage        = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            create.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
            create.stage.module = shader->Modules[0];
            create.stage.pName  = shader->EntryPoints[0].c_str();
            if (Desc.DebugName.empty())
                Desc.DebugName = shader->DebugName;
            const auto result = InjectPipelineFailure(*Memory.Owner, Desc.DebugName) ? VK_ERROR_UNKNOWN : [&] {
                KANS_PROFILE_SCOPE("Compile compute pipeline");
                KANS_PROFILE_TEXT(shader->DebugName.data(), shader->DebugName.size());
                KANS_FRAME_STAT(if (!s_PipelineDevice && Memory.Owner->Native.ProfileFrames) {
                    ++Memory.Owner->Native.FrameCounters.PipelineCompiles;
                    RecordProfileCompile(Desc.DebugName, true);
                })
                return vkCreateComputePipelines(device, Memory.Owner->PipelineCache, 1, &create, nullptr, &Native);
            }();
            CheckPipeline(result, Desc.DebugName, *shader);
            NameObject(*Memory.Owner, VK_OBJECT_TYPE_PIPELINE, (uint64_t)Native, Desc.DebugName);
            ++Memory.Owner->PipelineCreations;
            Memory.Delete = [device, pipeline = Native, layout = Layout] {
                vkDestroyPipeline(device, pipeline, nullptr);
                vkDestroyPipelineLayout(device, layout, nullptr);
            };
        }
        catch (...)
        {
            if (Native)
                vkDestroyPipeline(device, Native, nullptr);
            vkDestroyPipelineLayout(device, Layout, nullptr);
            throw;
        }
    }
    const ComputePipelineDesc& GetDesc() const override { return Desc; }
};

void ValidateStorageFormat(const ShaderBinding& binding, const VKTexture& texture)
{
    const auto format = texture.Desc.PixelFormat;
    const bool match  = (binding.StorageFormat == spv::ImageFormatRgba16f && format == Format::RGBA16Float) ||
                        (binding.StorageFormat == spv::ImageFormatRgba32f && format == Format::RGBA32Float) ||
                        (binding.StorageFormat == spv::ImageFormatR32ui && format == Format::R32Uint) ||
                        (binding.StorageFormat == spv::ImageFormatR32f && format == Format::R32Float) ||
                        (binding.StorageFormat == spv::ImageFormatRg16f && format == Format::RG16Float) ||
                        (binding.StorageFormat == spv::ImageFormatRgba8 && format == Format::RGBA8Unorm) ||
                        (binding.StorageFormat == spv::ImageFormatR16f && format == Format::R16Float) ||
                        (binding.StorageFormat == spv::ImageFormatR8 && format == Format::R8Unorm) ||
                        // Formatless accesses are feature-checked when the shader is created.
                        binding.StorageFormat == spv::ImageFormatUnknown;
    Require(match, "Storage image format disagrees with shader binding");
}
