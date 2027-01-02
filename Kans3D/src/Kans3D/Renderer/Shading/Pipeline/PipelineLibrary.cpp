#include "kspch.h"
#include "PipelineLibrary.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFault.h"
#include "Kans3D/Renderer/Shading/Library/ShaderVariant.h"
#include <cmath>
#include <cstring>
#include <set>
#if __has_include(<spirv/unified1/spirv.hpp>)
#include <spirv/unified1/spirv.hpp>
#else
#include <spirv-headers/spirv.hpp>
#endif
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/RHI/RayTracing.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "../../Passes/AntiAliasing.h"
#include "../../Passes/Fsr3Upscaler.h"
#include "Kans3D/Renderer/Shading/Library/ShaderArchive.h"

namespace Kans
{
    void ShaderLibrary::RememberTrace(const std::shared_ptr<RenderHardware::RayTracingPipeline>& pipeline) const
    {
        auto launch = pipeline->GetDesc();
        launch.HitGroups.clear();
        launch.Libraries.clear();
        const std::lock_guard lock(m_Traces->Mutex);
        m_Traces->Pipelines[RenderHardware::Detail::RayPipelineKey(launch)] = pipeline;
    }

    std::shared_ptr<RenderHardware::RayTracingPipeline>
    ShaderLibrary::PreparedTrace(const RenderHardware::RayTracingPipelineDesc& launch) const
    {
        const std::lock_guard lock(m_Traces->Mutex);
        auto                  found = m_Traces->Pipelines.find(RenderHardware::Detail::RayPipelineKey(launch));
        return found == m_Traces->Pipelines.end() ? nullptr : found->second.lock();
    }

    std::optional<uint32_t> PreparedHitIndex(const RenderHardware::RayTracingPipelineDesc& pipeline,
                                             const RenderHardware::RayTracingHitGroup&     hit)
    {
        // Native groups start with ray generation and misses. Linked libraries follow local callables.
        uint32_t   index   = uint32_t(1 + pipeline.Miss.size());
        const auto matches = [&](const auto& candidate) {
            return candidate.ClosestHit == hit.ClosestHit && candidate.AnyHit == hit.AnyHit &&
                   candidate.Intersection == hit.Intersection;
        };
        for (const auto& candidate : pipeline.HitGroups)
        {
            if (matches(candidate))
                return index;
            ++index;
        }
        index += uint32_t(pipeline.Callable.size());
        for (const auto& library : pipeline.Libraries)
            for (const auto& candidate : library->GetDesc().HitGroups)
            {
                if (matches(candidate))
                    return index;
                ++index;
            }
        return {};
    }

    namespace
    {
        using namespace ShaderArchive;
        using namespace RenderHardware;
        using Stage = ShaderProductStage;
        struct Output
        {
            Writer Stream;
            void   Field(uint32_t value, uint32_t limit = UINT32_MAX)
            {
                Check(value <= limit, "Invalid pipeline field");
                Stream.Word(value);
            }
            void Field(const std::string& value) { Stream.Text(value); }
            template<class T, class F>
            void List(std::vector<T>& items, F write)
            {
                Stream.Count(items.size());
                for (auto& item : items)
                    write(item);
            }
        };

        struct Input
        {
            Reader& Stream;
            void    Field(uint32_t& value, uint32_t limit = UINT32_MAX)
            {
                value = Stream.Word();
                Check(value <= limit, "Invalid pipeline field");
            }
            void Field(std::string& value) { value = Stream.Text(); }
            template<class T, class F>
            void List(std::vector<T>& items, F read)
            {
                for (auto count = Stream.Count(); count; --count)
                    read(items.emplace_back());
            }
        };

        template<class Archive>
        void Fields(Archive& archive, PipelineRecipe& record, bool legacy = false)
        {
            auto bounded = [&](auto& value, auto last) {
                uint32_t number = uint32_t(value);
                archive.Field(number, uint32_t(last));
                value = static_cast<std::decay_t<decltype(value)>>(number);
            };
            auto flag = [&](bool& value) { bounded(value, 1u); };
            auto real = [&](float& value) {
                uint32_t bits;
                std::memcpy(&bits, &value, sizeof(bits));
                archive.Field(bits);
                std::memcpy(&value, &bits, sizeof(value));
                Check(std::isfinite(value), "Invalid depth bias");
            };
            bounded(record.Kind, PipelineKind::HitLibrary);
            archive.Field(record.Program);
            archive.Field(record.PushBytes, 128);
            Check(record.PushBytes % 4 == 0, "Unaligned push constants");
            if (!legacy)
                flag(record.SingleSampleView);
            flag(record.Fsr);
            flag(record.ExtendedStorage);
            flag(record.Bindless);
            flag(record.RayQuery);
            flag(record.InvocationReorder);
            std::set<uint32_t> groups;
            archive.List(record.Layouts, [&](BindGroupLayoutDesc& layout) {
                archive.Field(layout.Group, 3);
                Check(groups.insert(layout.Group).second, "Duplicate bind group");
                std::set<uint32_t> slots;
                bool               bindless = false;
                archive.List(layout.Entries, [&](BindGroupLayoutEntry& entry) {
                    archive.Field(entry.Slot);
                    bounded(entry.Type, BindingType::AccelerationStructure);
                    archive.Field(entry.BindlessCount);
                    flag(entry.PartiallyBound);
                    Check(slots.insert(entry.Slot).second, "Duplicate binding");
                    if (entry.BindlessCount || entry.PartiallyBound)
                        Check(entry.Type == BindingType::CombinedTextureSampler, "Invalid sampler array");
                    if (entry.BindlessCount)
                    {
                        Check(!bindless && layout.Group && record.Bindless, "Invalid bindless layout");
                        bindless = true;
                    }
                });
            });
            if (record.Kind == PipelineKind::Compute)
                return;
            if (record.Kind != PipelineKind::Graphics)
            {
                auto key = [&](std::string& value) { archive.Field(value); };
                archive.List(record.Miss, key);
                archive.List(record.Hits, [&](PipelineRecipe::Hit& hit) {
                    key(hit.Closest);
                    key(hit.Any);
                    key(hit.Intersection);
                });
                archive.List(record.Callable, key);
                archive.List(record.Libraries, key);
                archive.Field(record.Recursion);
                archive.Field(record.PayloadBytes);
                archive.Field(record.AttributeBytes);
                Check(record.Recursion && record.AttributeBytes >= 8, "Invalid ray pipeline sizes");
                return;
            }
            archive.Field(record.Vertex);
            archive.Field(record.Fragment);
            auto& p = record.Graphics;
            Check(!p.Program && p.GroupLayouts.empty() && p.PushConstantBytes == 0,
                  "Pass shader and layout references separately");
            std::map<uint32_t, uint32_t> strides;
            std::set<uint32_t>           locations;
            archive.List(p.VertexBindings, [&](VertexBinding& binding) {
                archive.Field(binding.Slot, 15);
                archive.Field(binding.Stride);
                flag(binding.PerInstance);
                Check(binding.Stride && strides.emplace(binding.Slot, binding.Stride).second, "Invalid vertex binding");
            });
            archive.List(p.Attributes, [&](VertexAttribute& attribute) {
                archive.Field(attribute.Location, 15);
                archive.Field(attribute.BufferSlot);
                archive.Field(attribute.Offset);
                bounded(attribute.Type, VertexFormat::Unorm8x4);
                const auto bytes =
                    attribute.Type == VertexFormat::Unorm8x4 ? 4u : 4u * (1 + uint32_t(attribute.Type) % 4);
                Check(locations.insert(attribute.Location).second &&
                          uint64_t(attribute.Offset) + bytes <= strides[attribute.BufferSlot],
                      "Invalid vertex attribute");
            });
            bounded(p.Primitive, Topology::PointList);
            bounded(p.Rasterizer.Cull, CullMode::Back);
            bounded(p.Rasterizer.Front, FrontFace::Clockwise);
            bounded(p.Rasterizer.Polygon, PolygonMode::Line);
            real(p.Rasterizer.DepthBiasConstant);
            real(p.Rasterizer.DepthBiasSlope);
            flag(p.DepthStencil.DepthTest);
            flag(p.DepthStencil.DepthWrite);
            bounded(p.DepthStencil.DepthCompare, CompareOp::Always);
            flag(p.DepthStencil.StencilTest);
            for (auto face : {&p.DepthStencil.Front, &p.DepthStencil.Back})
            {
                bounded(face->Compare, CompareOp::Always);
                bounded(face->Fail, StencilOp::DecrementWrap);
                bounded(face->DepthFail, StencilOp::DecrementWrap);
                bounded(face->Pass, StencilOp::DecrementWrap);
                archive.Field(face->Reference);
                archive.Field(face->ReadMask);
                archive.Field(face->WriteMask);
            }
            archive.List(p.Blends, [&](BlendState& blend) {
                flag(blend.Enabled);
                bounded(blend.SourceColor, BlendFactor::OneMinusDestinationAlpha);
                bounded(blend.DestinationColor, BlendFactor::OneMinusDestinationAlpha);
                bounded(blend.ColorOp, BlendOp::Max);
                bounded(blend.SourceAlpha, BlendFactor::OneMinusDestinationAlpha);
                bounded(blend.DestinationAlpha, BlendFactor::OneMinusDestinationAlpha);
                bounded(blend.AlphaOp, BlendOp::Max);
                bounded(blend.WriteMask, 15);
            });
            archive.List(p.ColorFormats, [&](Format& format) {
                bounded(format, Format::R16Float);
                Check(format != Format::Depth32Float && format != Format::Depth24Stencil8, "Invalid colour format");
            });
            flag(p.HasDepthStencil);
            bounded(p.DepthStencilFormat, Format::Depth24Stencil8);
            Check(!p.HasDepthStencil ||
                      (p.DepthStencilFormat == Format::Depth32Float || p.DepthStencilFormat == Format::Depth24Stencil8),
                  "Invalid depth format");
            archive.Field(p.Samples);
            flag(p.AlphaToCoverage);
            archive.Field(p.FragmentConstant);
            Check(p.Samples && p.Samples <= 8 && !(p.Samples & (p.Samples - 1)), "Invalid sample count");
            Check(p.Blends.size() == p.ColorFormats.size(), "Missing attachment blend state");
            Check(!p.DepthStencil.StencilTest || (p.HasDepthStencil && p.DepthStencilFormat == Format::Depth24Stencil8),
                  "Stencil requires a stencil attachment");
            for (size_t i = 0; i < p.ColorFormats.size(); ++i)
                Check(p.ColorFormats[i] != Format::R32Uint || !p.Blends[i].Enabled, "Invalid integer blending");
        }

        Bytes Serialize(PipelineRecipe recipe)
        {
            Output output;
            Fields(output, recipe);
            return std::move(output.Stream.Data);
        }
    } // namespace

    ShaderProgramCode PipelineRecipe::GraphicsProgram(const ShaderLibrary& shaders) const
    {
        ShaderProgramCode result;
        for (auto stage : {Stage::Vertex, Stage::Fragment})
        {
            const auto& replacement = stage == Stage::Vertex ? Vertex : Fragment;
            const auto* source      = shaders.Find(replacement.empty() ? Program : replacement);
            Check(source && Kind == PipelineKind::Graphics, "Missing graphics program");
            for (const auto& module : source->Modules)
                if (module.Stage == stage)
                    result.Modules.push_back(module);
            Check(!result.Modules.empty() && result.Modules.back().Stage == stage, "Missing graphics stage");
        }
        return result;
    }

    std::string PipelineLibrary::Add(PipelineRecipe recipe, const ShaderLibrary& shaders)
    {
        if (recipe.Kind == PipelineKind::Graphics || recipe.Kind == PipelineKind::Compute)
            Check(recipe.Hits.empty() && recipe.Miss.empty() && recipe.Callable.empty() && recipe.Libraries.empty(),
                  "Ray groups require a ray pipeline");
        Check(recipe.Kind == PipelineKind::Graphics || (recipe.Vertex.empty() && recipe.Fragment.empty()),
              "Graphics stages require a graphics pipeline");
        const auto inspect = [&](const std::string& name) {
            if (name.empty())
                return;
            const auto* program = shaders.Find(name);
            Check(program != nullptr, "Missing pipeline program");
            for (const auto& module : program->Modules)
            {
                if (module.Words.SourceDigest())
                    continue;
                const auto& words = module.Words;
                for (size_t pos = 5; pos < words.size() && (words[pos] & 65535) == spv::OpCapability; pos += 2)
                {
                    Check((words[pos] >> 16) == 2 && pos + 1 < words.size(), "Invalid shader capability");
                    if (words[pos + 1] == spv::CapabilityStorageImageExtendedFormats)
                        recipe.ExtendedStorage = true;
                }
            }
        };
        inspect(recipe.Program);
        inspect(recipe.Vertex);
        inspect(recipe.Fragment);
        for (const auto& miss : recipe.Miss)
            inspect(miss);
        for (const auto& callable : recipe.Callable)
            inspect(callable);
        for (const auto& hit : recipe.Hits)
        {
            inspect(hit.Any);
            inspect(hit.Closest);
            inspect(hit.Intersection);
        }
        const auto bytes   = Serialize(recipe);
        const auto key     = ComputeContentDigest(bytes);
        auto       require = [&](const std::string& reference, Stage stage) {
            auto program = shaders.Find(reference);
            Check(program && std::any_of(program->Modules.begin(),
                                         program->Modules.end(),
                                         [&](const auto& module) { return module.Stage == stage; }),
                  "Missing pipeline shader stage");
        };
        if (recipe.Kind == PipelineKind::Graphics)
        {
            require(recipe.Program, Stage::Vertex);
            if (!recipe.Vertex.empty())
                require(recipe.Vertex, Stage::Vertex);
            require(recipe.Fragment.empty() ? recipe.Program : recipe.Fragment, Stage::Fragment);
        }
        else if (recipe.Kind == PipelineKind::Compute)
            require(recipe.Program, Stage::Compute);
        else
        {
            if (recipe.Kind == PipelineKind::HitLibrary)
                Check(recipe.Program.empty() && recipe.Miss.empty() && recipe.Callable.empty() &&
                          recipe.Libraries.empty() && !recipe.Hits.empty(),
                      "Invalid ray library");
            else
                require(recipe.Program, Stage::RayGeneration);
            for (const auto& item : recipe.Miss)
                require(item, Stage::Miss);
            for (const auto& item : recipe.Callable)
                require(item, Stage::Callable);
            for (const auto& hit : recipe.Hits)
            {
                Check(!hit.Any.empty() || !hit.Closest.empty() || !hit.Intersection.empty(), "Empty ray hit group");
                if (!hit.Any.empty())
                    require(hit.Any, Stage::AnyHit);
                if (!hit.Closest.empty())
                    require(hit.Closest, Stage::ClosestHit);
                if (!hit.Intersection.empty())
                    require(hit.Intersection, Stage::Intersection);
            }
            for (const auto& dependency : recipe.Libraries)
            {
                const auto found = m_Records.find(dependency);
                Check(found != m_Records.end() && found->second.Kind == PipelineKind::HitLibrary &&
                          found->second.PayloadBytes == recipe.PayloadBytes &&
                          found->second.AttributeBytes == recipe.AttributeBytes &&
                          found->second.PushBytes == recipe.PushBytes && found->second.Bindless == recipe.Bindless &&
                          found->second.SingleSampleView == recipe.SingleSampleView &&
                          found->second.RayQuery == recipe.RayQuery &&
                          found->second.InvocationReorder == recipe.InvocationReorder,
                      "Incompatible ray library");
                auto layout    = found->second;
                layout.Layouts = recipe.Layouts;
                Check(Serialize(layout) == Serialize(found->second), "Ray library binding layout mismatch");
            }
        }
        const bool staged = recipe.StageSurface;
        const auto [found, inserted] = m_Records.emplace(key, std::move(recipe));
        Check(inserted || Serialize(found->second) == bytes, "Conflicting pipeline keys");
        found->second.StageSurface &= staged;
        return key;
    }

    std::vector<std::future<void>> PipelineLibrary::Prepare(Device&                                  device,
                                                            std::shared_ptr<const ShaderLibrary>     shaders,
                                                            std::shared_ptr<const std::atomic<bool>> cancelled,
                                                            std::vector<std::string>*                keys,
                                                            bool                                     stageGraphics,
                                                            std::vector<std::function<void()>>*      deferred) const
    {
        uint32_t selected = RequestedSamples & 1u;
        if (RequestedSamples > 1 && device.SupportsSampleRateShading())
        {
            TextureDesc color;
            color.Usage       = TextureUsage::RenderTarget | TextureUsage::Sampled | TextureUsage::CopySource |
                                TextureUsage::CopyDestination;
            color.PixelFormat = Format::RGBA8Unorm;
            auto supported    = device.GetSupportedSampleCounts(color);
            color.PixelFormat = Format::RGBA16Float;
            supported &= device.GetSupportedSampleCounts(color);
            TextureDesc depth;
            depth.PixelFormat = Format::Depth24Stencil8;
            depth.Usage       = TextureUsage::DepthStencil | TextureUsage::Sampled | TextureUsage::CopySource;
            supported &= device.GetSupportedSampleCounts(depth);
            for (auto mode : {AntiAliasing::MSAA2, AntiAliasing::MSAA4, AntiAliasing::MSAA8})
                if (RequestedSamples & AntiAliasingSamples(mode))
                    selected |= AntiAliasingSamples(EffectiveAntiAliasing(mode, supported));
        }
        if (!selected)
            selected = 1; // No multisample shading on this device.
        const bool  fsr = Fsr3Upscaler::Supported(device);
        TextureDesc storage;
        storage.PixelFormat                     = Format::R8Unorm;
        storage.Usage                           = TextureUsage::Storage;
        const bool                     extended = (device.GetSupportedSampleCounts(storage) & 1u) != 0;
        const auto                     rays     = device.GetRayTracingCapabilities();
        const auto                     limit    = device.GetBindlessTextureLimit();
        std::vector<std::future<void>> jobs;
        using LibraryJob = std::shared_future<Handle<RayTracingPipeline>>;
        std::map<std::string, LibraryJob> libraries;
        // Submit dependencies first. Start expensive material draws before short
        // post-processing jobs so they don't leave the other workers idle at the end.
        enum class Batch
        {
            Libraries,
            Materials,
            Other
        };
        auto resolveLayouts = [limit](auto layouts) {
            for (auto& layout : layouts)
                for (auto& binding : layout.Entries)
                {
                    if (binding.BindlessCount == UINT32_MAX)
                        binding.BindlessCount = limit;
                    if (!limit)
                        binding.PartiallyBound = false;
                }
            return layouts;
        };
        auto prepare = [&](const auto& records, Batch batch, bool registerOnly) {
            for (const auto& [key, recipe] : records)
            {
                const bool dependency = recipe.Kind == PipelineKind::HitLibrary;
                const bool material   = recipe.Kind == PipelineKind::Graphics && recipe.Layouts.size() > 1;
                if (batch != (dependency ? Batch::Libraries : material ? Batch::Materials : Batch::Other))
                    continue;
                if ((!registerOnly && recipe.SingleSampleView && !(selected & 1u)) || (recipe.ExtendedStorage && !extended) ||
                    (recipe.Fsr && !fsr) || (recipe.Bindless && !limit) || (recipe.RayQuery && !rays.RayQuery))
                    continue;
                if (recipe.Kind == PipelineKind::Ray || dependency)
                {
                    if (!rays.RayTracingPipeline || (dependency && !rays.PipelineLibrary) ||
                        (!dependency && rays.PipelineLibrary && recipe.Libraries.empty() && !recipe.Hits.empty()) ||
                        (recipe.InvocationReorder && !rays.InvocationReorderNV) ||
                        (!recipe.Libraries.empty() && !rays.PipelineLibrary))
                        continue;
                }
                if (recipe.Kind == PipelineKind::Graphics && recipe.Graphics.Samples > 1)
                {
                    if (!registerOnly && !(selected & recipe.Graphics.Samples))
                        continue;
                    TextureDesc target;
                    target.Usage       = TextureUsage::RenderTarget | TextureUsage::Sampled;
                    uint32_t supported = device.SupportsSampleRateShading() ? ~0u : 1u;
                    for (auto format : recipe.Graphics.ColorFormats)
                    {
                        target.PixelFormat = format;
                        supported &= device.GetSupportedSampleCounts(target);
                    }
                    if (recipe.Graphics.HasDepthStencil)
                    {
                        target.PixelFormat = recipe.Graphics.DepthStencilFormat;
                        target.Usage       = TextureUsage::DepthStencil | TextureUsage::Sampled;
                        supported &= device.GetSupportedSampleCounts(target);
                    }
                    if (!(supported & recipe.Graphics.Samples))
                        continue;
                }
                if (std::any_of(recipe.Libraries.begin(), recipe.Libraries.end(), [&](const auto& id) {
                        return !libraries.count(id);
                    }))
                    continue;
                // Compare a first-use draw against the packaged program and value fields
                // without creating native shaders, layouts or compilation jobs for it.
                if (registerOnly && (recipe.Kind == PipelineKind::Graphics || recipe.Kind == PipelineKind::Compute))
                {
                    auto desc = recipe.Graphics;
                    desc.PushConstantBytes = recipe.PushBytes;
                    const auto code = recipe.Kind == PipelineKind::Graphics ? recipe.GraphicsProgram(*shaders)
                                                                           : *shaders->Find(recipe.Program);
                    RegisterPlayerRecipe(device, desc, resolveLayouts(recipe.Layouts),
                                         ShaderVariantKey(code, {ShaderOperation::Original}));
                    continue;
                }
                std::vector<LibraryJob> inputs;
                for (const auto& id : recipe.Libraries)
                    inputs.push_back(libraries.at(id));
                auto output = std::make_shared<std::promise<Handle<RayTracingPipeline>>>();
                if (dependency && !registerOnly)
                    libraries.emplace(key, output->get_future().share());
                auto done = std::make_shared<std::promise<void>>();
                if (!registerOnly)
                    jobs.push_back(done->get_future());
                if (keys && !registerOnly)
                    keys->push_back(key);
                auto compile =
                    [&device, shaders, record = recipe, id = key, resolveLayouts, inputs, output, done, cancelled,
                     stageGraphics, background = deferred != nullptr] {
                        try
                        {
                            // Explicit preparation jobs are not missing draws, even after play starts.
                            ShaderCookingScope preparing;
                            if (cancelled && cancelled->load())
                                throw std::runtime_error("Pipeline preparation cancelled");
                            auto program = [&](const std::string& reference) -> Handle<Shader> {
                                if (reference.empty())
                                    return {};
                                ShaderData data;
                                data.DebugName = reference;
                                data.Code      = *shaders->Find(reference);
                                return device.CreateShader(data);
                            };
                            std::vector<Handle<BindGroupLayout>> layouts;
                            for (const auto& layout : resolveLayouts(record.Layouts))
                                layouts.push_back(device.CreateBindGroupLayout(layout));
                            if (record.Kind == PipelineKind::Graphics)
                            {
                                ShaderData data;
                                data.DebugName         = id;
                                data.Code              = record.GraphicsProgram(*shaders);
                                auto desc              = record.Graphics;
                                desc.Program           = device.CreateShader(data);
                                desc.GroupLayouts      = layouts;
                                desc.PushConstantBytes = record.PushBytes;
                                desc.DebugName         = id;
                                if (stageGraphics)
                                    RegisterPlayerGraphics(device, desc, record.StageSurface);
                                else
                                    device.CreatePipeline(desc);
                            }
                            else if (record.Kind == PipelineKind::Compute)
                                device.CreateComputePipeline({program(record.Program), layouts, record.PushBytes, id});
                            else
                            {
                                RayTracingPipelineDesc desc;
                                desc.Library           = record.Kind == PipelineKind::HitLibrary;
                                desc.RayGeneration     = program(record.Program);
                                desc.DebugName         = id;
                                desc.GroupLayouts      = layouts;
                                desc.PushConstantBytes = record.PushBytes;
                                desc.MaxRecursionDepth = record.Recursion;
                                desc.PayloadBytes      = record.PayloadBytes;
                                desc.AttributeBytes    = record.AttributeBytes;
                                for (const auto& miss : record.Miss)
                                    desc.Miss.push_back(program(miss));
                                for (const auto& call : record.Callable)
                                    desc.Callable.push_back(program(call));
                                for (const auto& hit : record.Hits)
                                    desc.HitGroups.push_back(
                                        {program(hit.Closest), program(hit.Any), program(hit.Intersection)});
                                for (const auto& input : inputs)
                                    desc.Libraries.push_back(input.get());
                                auto pipeline = device.CreateRayTracingPipeline(desc);
                                if (!desc.Library)
                                    shaders->RememberTrace(pipeline);
                                output->set_value(std::move(pipeline));
                            }
                            done->set_value();
                        }
                        catch (const std::exception& error)
                        {
                            if (background && !(cancelled && cancelled->load()))
                                ReportPipelineFailure(id, error.what());
                            auto failure =
                                std::make_exception_ptr(std::runtime_error("Pipeline " + id + ": " + error.what()));
                            output->set_exception(failure);
                            done->set_exception(failure);
                        }
                        catch (...)
                        {
                            if (background && !(cancelled && cancelled->load()))
                                ReportPipelineFailure(id, "Unknown compilation error");
                            output->set_exception(std::current_exception());
                            done->set_exception(std::current_exception());
                        }
                    };
                if (registerOnly)
                {
                    auto resolve = [compile = std::move(compile), output] {
                        compile();
                        return output->get_future().get();
                    };
                    if (dependency)
                    {
                        libraries.emplace(key, std::async(std::launch::deferred, std::move(resolve)).share());
                        continue;
                    }
                    auto digest = [&](const std::string& program) {
                        return ShaderVariantKey(*shaders->Find(program), {ShaderOperation::Original});
                    };
                    PlayerTraceLaunch launch {recipe.PushBytes, recipe.Recursion, recipe.PayloadBytes,
                                              recipe.AttributeBytes, resolveLayouts(recipe.Layouts), digest(recipe.Program)};
                    for (const auto& miss : recipe.Miss)
                        launch.Miss.push_back(digest(miss));
                    for (const auto& call : recipe.Callable)
                        launch.Callable.push_back(digest(call));
                    RegisterPlayerTrace(device, std::move(launch), std::move(resolve));
                }
                else if (deferred)
                    deferred->emplace_back(std::move(compile));
                else
                    device.QueueRayCompilation(std::move(compile));
            }
        };
        for (auto batch : {Batch::Libraries, Batch::Materials, Batch::Other})
        {
            prepare(m_Records, batch, false);
            if (stageGraphics)
                prepare(m_OnDemand, batch, true);
        }
        return jobs;
    }

    bool ScenePipelineJobs::Ready(const std::string& path) const
    {
        const auto found = Scenes.find(path);
        if (found == Scenes.end())
            throw std::runtime_error("No prepared scene " + path);
        if (Prioritize)
            Prioritize(path);
        bool ready = true;
        for (const auto& ticket : found->second)
            if (ticket.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                ticket.get();
            else
                ready = false;
        return ready;
    }

    void PipelineLibrary::RecordScene(const std::string& path, const PipelineLibrary& scene)
    {
        auto&                 keys = m_Scenes[path];
        // Only scenes without their own exact trace need the combined one.
        std::set<std::string> traces;
        for (const auto& [key, recipe] : scene.m_Records)
            if (recipe.Kind == PipelineKind::Ray && !m_Records.count(key))
                traces.insert(recipe.Program);
        for (const auto& [key, recipe] : m_Records)
        {
            // Startup surface recipes may still be in the background queue on a scene change.
            if (!m_Later.count(key) && !recipe.StageSurface &&
                !(m_StartupSamples && (recipe.SingleSampleView || recipe.Graphics.Samples > 1)) &&
                !(recipe.Kind == PipelineKind::Graphics && DeferPlayerGraphics(recipe.Graphics, recipe.Layouts.size())))
                continue;
            if (scene.m_Records.count(key) || (recipe.Kind == PipelineKind::Ray && traces.count(recipe.Program)))
            {
                keys.insert(key);
                for (const auto& dependency : recipe.Libraries)
                    keys.insert(dependency);
            }
        }
    }

    ScenePipelineJobs PipelineLibrary::PrepareScenes(Device&                                  device,
                                                     std::shared_ptr<const ShaderLibrary>     shaders,
                                                     std::shared_ptr<const std::atomic<bool>> cancelled) const
    {
        ScenePipelineJobs result;
        auto& keys = result.Selected;
        std::vector<std::function<void()>> work;
        auto jobs = Prepare(device, shaders, cancelled, &keys, false, &work);
        std::map<std::string, std::shared_future<void>> tickets;
        for (size_t i = 0; i < jobs.size(); ++i)
        {
            result.All.push_back(jobs[i].share());
            tickets.emplace(keys[i], result.All.back());
        }
        for (const auto& [path, dependencies] : m_Scenes)
        {
            auto& scene = result.Scenes[path];
            for (const auto& key : dependencies)
                if (auto it = tickets.find(key); it != tickets.end())
                    scene.push_back(it->second);
        }
        // Keep the compiler pool available for imminent draws. A switch promotes the requested
        // scene between jobs, preserving the ordering of hit libraries before their consumers.
        struct Priority
        {
            std::mutex Mutex;
            std::string Requested;
            std::vector<std::function<void()>> Work;
        };
        auto priority = std::make_shared<Priority>();
        priority->Work = std::move(work);
        result.Prioritize = [priority](const std::string& path) {
            std::lock_guard lock(priority->Mutex);
            priority->Requested = path;
        };
        // Once the check has rendered its final frame, use the entire pool. Unclaimed jobs
        // are still in dependency order, with hit libraries before their consumers.
        result.Drain = [priority, &device] {
            std::vector<std::function<void()>> pending;
            {
                std::lock_guard lock(priority->Mutex);
                pending.swap(priority->Work);
            }
            for (auto& job : pending)
                if (job)
                    device.QueueRayCompilation(std::move(job));
        };
        device.QueueRayCompilation([priority, scenes = m_Scenes, keys, cancelled] {
            std::vector<size_t> order;
            for (size_t i = 0; i < keys.size(); ++i)
                order.push_back(i);
            std::string current;
            for (auto it = order.begin(); it != order.end(); ++it)
            {
                if (cancelled && cancelled->load())
                    return;
                std::function<void()> job;
                {
                    std::lock_guard lock(priority->Mutex);
                    if (priority->Work.empty())
                        return;
                    if (current != priority->Requested)
                    {
                        current = priority->Requested;
                        const auto& wanted = scenes.at(current);
                        std::stable_partition(it, order.end(), [&](size_t i) { return wanted.count(keys[i]); });
                    }
                    job.swap(priority->Work[*it]);
                }
                job();
            }
        });
        return result;
    }

    void PipelineLibrary::Prioritize(const PipelineLibrary& startup)
    {
        // The same ray-generation program can launch different hit tables. Package
        // the first scene's exact linked and direct traces alongside the combined ones.
        for (const auto& [key, recipe] : startup.m_Records)
            if (recipe.Kind == PipelineKind::Ray || recipe.Kind == PipelineKind::HitLibrary)
                m_Records.try_emplace(key, recipe);
        m_StartupSamples = startup.RequestedSamples == RequestedSamples ? 0 : startup.RequestedSamples;
        m_Later.clear();
        for (auto& [key, recipe] : m_Records)
            if (auto it = startup.m_Records.find(key); it != startup.m_Records.end())
                recipe.StageSurface = it->second.StageSurface;
            else
                m_Later.insert(key);
    }

    PipelineLibrary PipelineLibrary::TakeLater()
    {
        PipelineLibrary later;
        later.RequestedSamples = RequestedSamples;
        later.m_Scenes         = std::move(m_Scenes);
        auto unassigned = m_Later;
        for (const auto& [path, scene] : later.m_Scenes)
            for (const auto& key : scene)
                unassigned.erase(key);
        // A dynamic call can also select a key shared with a later scene.
        if (!unassigned.empty())
            for (const auto& key : m_Later)
                m_OnDemand.emplace(key, m_Records.at(key));
        for (const auto& key : m_Later)
            later.m_Records.insert(m_Records.extract(key));
        m_Later.clear();
        if (m_StartupSamples)
            RequestedSamples = m_StartupSamples;
        if (!later.m_Scenes.empty())
            for (const auto& [key, recipe] : m_Records)
                if (recipe.StageSurface || (m_StartupSamples && (recipe.SingleSampleView || recipe.Graphics.Samples > 1)) ||
                    (recipe.Kind == PipelineKind::Graphics && DeferPlayerGraphics(recipe.Graphics, recipe.Layouts.size())))
                {
                    later.m_Records.emplace(key, recipe);
                    // The hardware may select this variant only with the broader sample mask.
                    if (m_StartupSamples && !unassigned.empty() &&
                        (recipe.SingleSampleView || recipe.Graphics.Samples > 1))
                        m_OnDemand.emplace(key, recipe);
                }
        m_StartupSamples = 0;
        // Both batches must have the libraries their traces link against.
        for (const auto& [key, recipe] : later.m_Records)
            for (const auto& dependency : recipe.Libraries)
                if (!later.m_Records.count(dependency))
                    later.m_Records.emplace(dependency, m_Records.at(dependency));
        return later;
    }

    std::vector<std::byte> PipelineLibrary::Encode() const
    {
        Writer writer;
        writer.Text("KansPipelines");
        const bool staged = std::any_of(m_Records.begin(), m_Records.end(),
                                        [](const auto& item) { return item.second.StageSurface; });
        const unsigned version = m_StartupSamples ? 8 : staged ? 7 : (m_Scenes.empty() && m_Later.empty() ? 5 : 6);
        writer.Word(version);
        writer.Word(RequestedSamples);
        if (version >= 8)
            writer.Word(m_StartupSamples);
        writer.Count(m_Records.size());
        for (bool libraries : {true, false})
            for (const auto& [key, recipe] : m_Records)
                if ((recipe.Kind == PipelineKind::HitLibrary) == libraries)
                {
                    writer.Text(key);
                    if (version >= 7)
                        writer.Word(recipe.StageSurface);
                    const auto bytes = Serialize(recipe);
                    writer.Data.insert(writer.Data.end(), bytes.begin(), bytes.end());
                }
        if (version >= 6)
        {
            writer.Count(m_Later.size());
            for (const auto& key : m_Later)
                writer.Text(key);
            writer.Count(m_Scenes.size());
            for (const auto& [path, keys] : m_Scenes)
            {
                writer.Text(path);
                writer.Count(keys.size());
                for (const auto& key : keys)
                    writer.Text(key);
            }
        }
        return writer.Finish();
    }

    PipelineLibrary PipelineLibrary::Decode(const std::vector<std::byte>& bytes, const ShaderLibrary& shaders)
    {
        Reader reader(bytes);
        Check(reader.Text() == "KansPipelines", "Incompatible pipeline library");
        const auto version = reader.Word();
        Check(version >= 4 && version <= 8, "Incompatible pipeline library");
        std::map<std::string, std::string> translated;
        PipelineLibrary result;
        result.RequestedSamples = reader.Word();
        Check(result.RequestedSamples <= 15 && result.RequestedSamples != 0 &&
                  (version != 4 || (result.RequestedSamples & 1u)),
              "Invalid view samples");
        if (version >= 8)
        {
            result.m_StartupSamples = reader.Word();
            Check(result.m_StartupSamples && result.m_StartupSamples <= 15, "Invalid startup samples");
        }
        Input           input {reader};
        for (auto count = reader.Count(68); count; --count)
        {
            const auto     key = reader.Text();
            PipelineRecipe recipe;
            if (version >= 7)
            {
                uint32_t staged = 0;
                input.Field(staged, 1);
                recipe.StageSurface = staged != 0;
            }
            Fields(input, recipe, version == 4);
            Check(!recipe.StageSurface || (recipe.Kind == PipelineKind::Graphics &&
                                           !recipe.Graphics.ColorFormats.empty() && recipe.Layouts.size() >= 2),
                  "Invalid staged surface");
            if (version == 4)
            {
                Output old;
                Fields(old, recipe, true);
                Check(!translated.count(key) && ComputeContentDigest(old.Stream.Data) == key, "Invalid pipeline key");
                for (auto& dependency : recipe.Libraries)
                {
                    const auto found = translated.find(dependency);
                    Check(found != translated.end(), "Missing ray library");
                    dependency = found->second;
                }
                translated.emplace(key, result.Add(std::move(recipe), shaders));
                continue;
            }
            Check(!result.m_Records.count(key) && result.Add(std::move(recipe), shaders) == key,
                  "Invalid pipeline key");
        }
        if (version >= 6)
            for (auto count = reader.Count(68); count; --count)
            {
                const auto key = reader.Text();
                Check(result.m_Records.count(key) && result.m_Later.insert(key).second, "Invalid later pipeline");
            }
        if (version >= 6)
            for (auto count = reader.Count(8); count; --count)
            {
                const auto path = reader.Text();
                Check(!path.empty() && !result.m_Scenes.count(path), "Invalid pipeline scene");
                auto& keys = result.m_Scenes[path];
                for (auto n = reader.Count(68); n; --n)
                {
                    auto key = reader.Text();
                    Check(result.m_Records.count(key) && keys.insert(key).second, "Invalid scene pipeline");
                }
            }
        reader.Finish();
        return result;
    }
} // namespace Kans
